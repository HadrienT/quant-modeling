#include "quantModeling/engines/mc/black_scholes.hpp"
#include "quantModeling/engines/mc/kernels/vanilla_bs.hpp"
#include "quantModeling/engines/mc/logical_blocks.hpp"
#include "quantModeling/gpu/vanilla_bs.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/utils/gaussian_source.hpp"
#include "quantModeling/engines/mc/greeks.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/sobol.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>

namespace quantModeling
{

    namespace
    {
        /// Compile-time dispatch (payoff type × antithetic × IS) into the
        /// templated kernel — the only runtime branches left are per *request*,
        /// not per path.
        template <GaussianSource Source>
        mc::VanillaStats run_vanilla_kernel(const mc::VanillaTerminalSpec &spec,
                                            OptionType optType, bool antithetic,
                                            int n_paths, Source &gauss,
                                            Real is_shift = Real(0))
        {
            using mc::simulate_vanilla_terminal;
            const bool is = (is_shift != Real(0));
            if (optType == OptionType::Call)
            {
                if (is)
                    return antithetic
                               ? simulate_vanilla_terminal<OptionType::Call, true, true>(spec, n_paths, gauss, is_shift)
                               : simulate_vanilla_terminal<OptionType::Call, false, true>(spec, n_paths, gauss, is_shift);
                return antithetic
                           ? simulate_vanilla_terminal<OptionType::Call, true>(spec, n_paths, gauss)
                           : simulate_vanilla_terminal<OptionType::Call, false>(spec, n_paths, gauss);
            }
            if (is)
                return antithetic
                           ? simulate_vanilla_terminal<OptionType::Put, true, true>(spec, n_paths, gauss, is_shift)
                           : simulate_vanilla_terminal<OptionType::Put, false, true>(spec, n_paths, gauss, is_shift);
            return antithetic
                       ? simulate_vanilla_terminal<OptionType::Put, true>(spec, n_paths, gauss)
                       : simulate_vanilla_terminal<OptionType::Put, false>(spec, n_paths, gauss);
        }

        template <OptionType CP, bool Antithetic, bool IS>
        mc::VanillaStats run_vanilla_philox_cpu(const mc::VanillaTerminalSpec &spec,
                                                uint64_t n_units, uint64_t seed, Real is_shift)
        {
            const mc::VanillaPhiloxUnit<CP, Antithetic, IS> unit{spec, seed, is_shift};
            return mc::reduce_logical_blocks<mc::VanillaStats>(n_units, unit);
        }

        /// Counter-based run on the CPU: the GPU's units, draws and reduction
        /// tree, replayed on the host (blueprint/wp/19-gpu.md §7).
        mc::VanillaStats vanilla_philox_cpu(const mc::VanillaTerminalSpec &spec, OptionType optType,
                                            bool antithetic, uint64_t n_units, uint64_t seed,
                                            Real is_shift)
        {
            const bool is = (is_shift != Real(0));
            if (optType == OptionType::Call)
            {
                if (antithetic)
                    return is ? run_vanilla_philox_cpu<OptionType::Call, true, true>(spec, n_units, seed, is_shift)
                              : run_vanilla_philox_cpu<OptionType::Call, true, false>(spec, n_units, seed, is_shift);
                return is ? run_vanilla_philox_cpu<OptionType::Call, false, true>(spec, n_units, seed, is_shift)
                          : run_vanilla_philox_cpu<OptionType::Call, false, false>(spec, n_units, seed, is_shift);
            }
            if (antithetic)
                return is ? run_vanilla_philox_cpu<OptionType::Put, true, true>(spec, n_units, seed, is_shift)
                          : run_vanilla_philox_cpu<OptionType::Put, true, false>(spec, n_units, seed, is_shift);
            return is ? run_vanilla_philox_cpu<OptionType::Put, false, true>(spec, n_units, seed, is_shift)
                      : run_vanilla_philox_cpu<OptionType::Put, false, false>(spec, n_units, seed, is_shift);
        }
    } // namespace

    void BSEuroVanillaMCEngine::visit(const VanillaOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BSEuroVanillaMCEngine");
        const PricingSettings &settings = ctx_.settings;

        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real v = m.vol_sigma();

        const Real T = opt.exercise->dates().front();
        const OptionType optType = opt.payoff->type();
        const Real K = opt.payoff->strike();

        // ---- Precompute all constants into the kernel spec
        const GreeksBumps bumps;
        const Real itoCorrection = -0.5 * v * v;
        const Real dS = S0 * bumps.delta_bump;
        const Real T_up = T + bumps.theta_bump;
        const Real T_dn = std::max(1e-8, T - bumps.theta_bump);

        mc::VanillaTerminalSpec spec;
        spec.S0 = S0;
        spec.K = K;
        spec.sigma = v;
        spec.T = T;
        spec.sqrtT = std::sqrt(T);
        spec.movedSpot = S0 * std::exp((r - q + itoCorrection) * T);
        spec.rootVariance = v * spec.sqrtT;
        spec.df = m.discount_curve().discount(T);
        spec.dS = dS;
        spec.factor_up = (S0 + dS) / S0;
        spec.factor_dn = (S0 - dS) / S0;
        spec.theta_bump = bumps.theta_bump;
        spec.movedSpot_upT = S0 * std::exp((r - q + itoCorrection) * T_up);
        spec.movedSpot_dnT = S0 * std::exp((r - q + itoCorrection) * T_dn);
        spec.rootVariance_upT = v * std::sqrt(T_up);
        spec.rootVariance_dnT = v * std::sqrt(T_dn);
        spec.df_upT = m.discount_curve().discount(T_up);
        spec.df_dnT = m.discount_curve().discount(T_dn);

        // ---- Run the paths
        const Real is_shift = settings.mc_importance_sampling
                                  ? mc::optimal_is_shift(spec)
                                  : Real(0);

        mc::VanillaStats stats;
        std::string diag;
        const bool pseudo = (settings.mc_sampler == SamplerKind::PseudoRandom);
        const bool gpu_capable = (settings.mc_sampler != SamplerKind::Stratified);
        if (settings.mc_device == ComputeDevice::Gpu && !gpu_capable)
            throw InvalidInput("BSEuroVanillaMCEngine: stratified sampling runs on the CPU only");
        bool use_gpu = gpu_capable && (settings.mc_device == ComputeDevice::Gpu ||
                                       (settings.mc_device == ComputeDevice::Auto && gpu::device_count() > 0));
        // Auto on a card that fails during the run (out of memory: the cards
        // are shared) prices on the CPU, which draws the same points; Gpu
        // keeps the error (#485).
        std::string gpu_off;
        auto fall_back = [&](const gpu::GpuUnavailable &e)
        {
            if (settings.mc_device == ComputeDevice::Gpu)
                throw;
            use_gpu = false;
            gpu_off = std::string(" (on the CPU: ") + e.what() + ")";
        };
        const uint64_t seed = static_cast<uint64_t>(static_cast<uint32_t>(settings.mc_seed));
        // Every usable card by default (lot G4): the result is the same bits.
        const std::vector<int> devices = use_gpu ? gpu::devices_for(settings.mc_gpus) : std::vector<int>{};
        int gpus_used = 0; // the cards the blocks actually went to
        auto used_label = [&](uint64_t units)
        {
            gpus_used = static_cast<int>(gpu::devices_used(devices.size(), mc::LogicalBlocks::count(units)));
            return gpu::devices_label(std::vector<int>(devices.begin(), devices.begin() + gpus_used));
        };

        if (pseudo && (use_gpu || settings.mc_rng == RngKind::Philox))
        {
            const uint64_t n_units = mc::vanilla_units(settings.mc_paths, settings.mc_antithetic);
            if (use_gpu)
            {
                gpu::VanillaGpuRequest req;
                req.spec = spec;
                req.type = optType;
                req.antithetic = settings.mc_antithetic;
                req.is_shift = is_shift;
                req.n_units = n_units;
                req.seed = seed;
                req.devices = devices;
                try
                {
                    stats = gpu::simulate_vanilla_terminal(req);
                    diag = "BS MC European vanilla (flat r,q,sigma) on GPU (" + used_label(n_units) +
                           ") + Philox";
                }
                catch (const gpu::GpuUnavailable &e)
                {
                    fall_back(e);
                }
            }
            if (!use_gpu)
            {
                stats = vanilla_philox_cpu(spec, optType, settings.mc_antithetic, n_units, seed, is_shift);
                diag = "BS MC European vanilla (flat r,q,sigma) + Philox";
            }
            if (settings.mc_antithetic)
                diag += " + antithetic";
        }
        else if (settings.mc_sampler == SamplerKind::Sobol ||
                 settings.mc_sampler == SamplerKind::Stratified)
        {
            // Batched estimators (RQMC digital shifts / stratified jitter seeds):
            // draws within a batch are not i.i.d., but batch means are, so the
            // Welford accumulators over batch means give the grand mean and an
            // unbiased standard error. Antithetic is redundant here and ignored.
            const bool sobol = (settings.mc_sampler == SamplerKind::Sobol);
            const int B = std::max(2, settings.mc_rqmc_batches);
            const int per_batch = sobol ? static_cast<int>(sobol_points_per_replicate(
                                              static_cast<std::size_t>(settings.mc_paths), static_cast<std::size_t>(B)))
                                        : std::max(1, settings.mc_paths / B);
            for (int b = 0; b < B; ++b)
            {
                const uint64_t batch_seed =
                    (static_cast<uint64_t>(static_cast<uint32_t>(settings.mc_seed)) << 32) |
                    static_cast<uint64_t>(b);
                mc::VanillaStats batch;
                if (sobol && use_gpu)
                {
                    // The replicate's own directions and shift: the GPU draws
                    // the CPU's points (blueprint/wp/19-gpu.md §2.2).
                    const SobolSequence seq(/*dimension=*/1, batch_seed);
                    gpu::VanillaSobolGpuRequest req;
                    req.spec = spec;
                    req.type = optType;
                    req.is_shift = is_shift;
                    std::copy_n(seq.directions().begin(), 32, req.directions);
                    req.shift = seq.shifts()[0];
                    req.n_points = static_cast<uint64_t>(per_batch);
                    req.devices = devices;
                    try
                    {
                        batch = gpu::simulate_vanilla_sobol(req);
                    }
                    catch (const gpu::GpuUnavailable &e)
                    {
                        fall_back(e);
                    }
                }
                if (sobol && !use_gpu)
                {
                    SobolGaussianSource gauss(/*dimension=*/1, batch_seed);
                    batch = run_vanilla_kernel(spec, optType, /*antithetic=*/false,
                                               per_batch, gauss, is_shift);
                }
                else if (!sobol)
                {
                    StratifiedGaussianSource gauss(Pcg32(batch_seed, 0x5717a7ull), per_batch);
                    batch = run_vanilla_kernel(spec, optType, /*antithetic=*/false,
                                               per_batch, gauss, is_shift);
                }
                stats.payoff.add(batch.payoff.mean);
                stats.delta.add(batch.delta.mean);
                stats.vega.add(batch.vega.mean);
                stats.rho.add(batch.rho.mean);
                stats.gamma.add(batch.gamma.mean);
                stats.theta.add(batch.theta.mean);
            }
            diag = std::string("BS MC European vanilla (flat r,q,sigma) + ") +
                   (sobol ? "Sobol RQMC" : "stratified sampling") + " (" +
                   std::to_string(B) + " batches)" +
                   (use_gpu ? " on GPU (" + used_label(static_cast<uint64_t>(per_batch)) + ")" : "");
        }
        else
        {
            RngFactory rngFact(static_cast<uint64_t>(settings.mc_seed));
            if (settings.mc_gaussian == GaussianKind::InverseNormal)
            {
                InverseNormalSource gauss(rngFact.make(0));
                stats = run_vanilla_kernel(spec, optType, settings.mc_antithetic,
                                           settings.mc_paths, gauss, is_shift);
            }
            else
            {
                BoxMullerSource gauss(rngFact.make(0));
                stats = run_vanilla_kernel(spec, optType, settings.mc_antithetic,
                                           settings.mc_paths, gauss, is_shift);
            }
            diag = settings.mc_antithetic
                       ? "BS MC European vanilla (flat r,q,sigma) + antithetic"
                       : "BS MC European vanilla (flat r,q,sigma)";
        }
        if (is_shift != Real(0))
            diag += " + importance sampling (drift shift to strike)";
        diag += gpu_off;

        // ---- Assemble result
        const Real disc = spec.df;
        const Real N = opt.notional;

        PricingResult out;
        out.diagnostics = diag;
        out.device = use_gpu ? "gpu" : "cpu";
        out.gpus = use_gpu ? gpus_used : 0;
        out.npv = N * disc * stats.payoff.mean;
        out.mc_std_error = N * disc * stats.payoff.std_error();

        out.greeks.delta = N * stats.delta.mean;
        out.greeks.delta_std_error = N * stats.delta.std_error();

        out.greeks.vega = N * disc * stats.vega.mean;
        out.greeks.vega_std_error = N * disc * stats.vega.std_error();

        out.greeks.rho = N * disc * stats.rho.mean;
        out.greeks.rho_std_error = N * disc * stats.rho.std_error();

        out.greeks.gamma = N * stats.gamma.mean;
        out.greeks.gamma_std_error = N * stats.gamma.std_error();

        out.greeks.theta = N * stats.theta.mean;
        out.greeks.theta_std_error = N * stats.theta.std_error();

        res_ = out;
    }

    void BSEuroVanillaMCEngine::validate(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt, "Non-European exercise is not supported by this engine");
    }

    void BSEuroVanillaMCEngine::visit(const AsianOption &)
    {
        throw UnsupportedInstrument(
            "BSEuroVanillaMCEngine does not support Asian options. "
            "They are priced as scripts (WP 26 P3).");
    }

    void BSEuroVanillaMCEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("BSEuroVanillaMCEngine does not support equity futures.");
    }

    void BSEuroVanillaMCEngine::visit(const ZeroCouponBond &)
    {
        throw UnsupportedInstrument("BSEuroVanillaMCEngine does not support bonds.");
    }

    void BSEuroVanillaMCEngine::visit(const FixedRateBond &)
    {
        throw UnsupportedInstrument("BSEuroVanillaMCEngine does not support bonds.");
    }

    void BSEuroVanillaMCEngine::visit(const BarrierOption &)
    {
        throw UnsupportedInstrument(
            "BSEuroVanillaMCEngine does not support barrier options. "
            "They are priced as scripts (WP 26 P3).");
    }

    void BSEuroVanillaMCEngine::visit(const DigitalOption &opt)
    {
        if (!opt.payoff)
            throw InvalidInput("DigitalOption: payoff is null");
        if (!opt.exercise || opt.exercise->dates().empty())
            throw InvalidInput("DigitalOption: exercise is null or has no dates");
        const auto &m = require_model<ILocalVolModel>("BSEuroVanillaMCEngine");
        const PricingSettings &settings = ctx_.settings;

        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real v = m.vol_sigma();
        const Real T = opt.exercise->dates().front();
        const Real K = opt.payoff->strike();
        const bool is_call = (opt.payoff->type() == OptionType::Call);
        const bool cash = (opt.payoff_type == DigitalPayoffType::CashOrNothing);
        const Real df = m.discount_curve().discount(T);
        const Real mu = r - q - 0.5 * v * v;

        WelfordAccumulator pay, del;

        if (settings.mc_cmc)
        {
            // Conditional Monte Carlo: simulate only S(t*) with t* = T/2, then
            // close the remaining leg with the exact conditional expectation
            //   E[payoff | S(t*)] = Phi(+-d)  (cash)  or  S* e^{(r-q)d} Phi(+-d1) (asset).
            // The indicator is replaced by a smooth function of S(t*):
            // Var(E[f|X]) <= Var(f) guarantees a variance reduction, and the
            // smoothed payoff admits an exact pathwise delta (impossible for the
            // raw 0/1 indicator). In path-dependent products t* would be the last
            // monitoring date; here any t* in (0,T) gives an unbiased estimator.
            const Real ts = 0.5 * T;
            const Real dlt = T - ts;
            const Real sq_ts = std::sqrt(ts);
            const Real sq_dlt = std::sqrt(dlt);
            const Real vol_dlt = v * sq_dlt;
            const Real growth = std::exp((r - q) * dlt);
            const Real sgn = is_call ? 1.0 : -1.0;

            auto run = [&](auto &src)
            {
                for (int i = 0; i < settings.mc_paths; ++i)
                {
                    const Real z = src.next();
                    const Real Sstar = S0 * std::exp(mu * ts + v * sq_ts * z);
                    const Real d2 = (std::log(Sstar / K) + mu * dlt) / vol_dlt;
                    const Real d1 = d2 + vol_dlt;

                    Real pv, dpv;
                    if (cash)
                    {
                        pv = opt.cash_amount * norm_cdf(sgn * d2);
                        dpv = sgn * opt.cash_amount * norm_pdf(d2) / (S0 * vol_dlt);
                    }
                    else if (is_call)
                    {
                        pv = Sstar * growth * norm_cdf(d1);
                        dpv = growth * (norm_cdf(d1) + norm_pdf(d1) / vol_dlt) * (Sstar / S0);
                    }
                    else
                    {
                        pv = Sstar * growth * norm_cdf(-d1);
                        dpv = growth * (norm_cdf(-d1) - norm_pdf(d1) / vol_dlt) * (Sstar / S0);
                    }
                    pay.add(pv);
                    del.add(dpv);
                }
            };

            RngFactory f(static_cast<uint64_t>(settings.mc_seed));
            if (settings.mc_gaussian == GaussianKind::InverseNormal)
            {
                InverseNormalSource src(f.make(0));
                run(src);
            }
            else
            {
                BoxMullerSource src(f.make(0));
                run(src);
            }
        }
        else
        {
            // Plain indicator MC (baseline; no pathwise greeks possible).
            const Real sqT = std::sqrt(T);
            auto run = [&](auto &src)
            {
                for (int i = 0; i < settings.mc_paths; ++i)
                {
                    const Real ST = S0 * std::exp(mu * T + v * sqT * src.next());
                    const bool itm = is_call ? (ST > K) : (ST < K);
                    pay.add(itm ? (cash ? opt.cash_amount : ST) : Real(0));
                }
            };

            RngFactory f(static_cast<uint64_t>(settings.mc_seed));
            if (settings.mc_gaussian == GaussianKind::InverseNormal)
            {
                InverseNormalSource src(f.make(0));
                run(src);
            }
            else
            {
                BoxMullerSource src(f.make(0));
                run(src);
            }
        }

        PricingResult out;
        out.npv = opt.notional * df * pay.mean;
        out.mc_std_error = opt.notional * df * pay.std_error();
        if (settings.mc_cmc)
        {
            out.greeks.delta = opt.notional * df * del.mean;
            out.greeks.delta_std_error = opt.notional * df * del.std_error();
        }
        out.diagnostics = std::string("BS MC digital ") +
                          (cash ? "cash-or-nothing " : "asset-or-nothing ") +
                          (is_call ? "call" : "put") +
                          (settings.mc_cmc
                               ? " + conditional MC (last leg closed analytically)"
                               : " (raw indicator)");
        res_ = out;
    }

}; // namespace quantModeling
