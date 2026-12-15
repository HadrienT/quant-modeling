// The knock-ins' European part in closed form: the first measurement of
// issue #380, item 2.
//
// A knock-in is E[f] - E[1{alive} f]. Priced as two Monte-Carlo runs it loses
// (WP 26 §26.4, L2b), so the four knock-ins of the library -- one-touch,
// down-and-in put, barrier reverse convertible, bonus certificate -- stay on
// their hard script. Their E[f] is European in every case, so it has a closed
// form: the Black-Scholes formula, Heston's (COS), and for local vol and SLV
// the surface they were calibrated to. A knock-in priced as that closed form
// less the knock-out's Monte Carlo would carry the knock-out's error -- plus
// the gap between the closed form and the discretised model's own E[f], a
// bias that no path count removes. This bench measures that gap.
//
//     build-cuda/qm_knock_in_european_part [case=flat|<fixture>] [key=value...]
//
// case=flat         flat 25 % surface and slv_repricing's Heston (Feller 0.17)
// case=<fixture>    a market frozen by benchmarks/slv_freeze_market.py
//                   (benchmarks/data/slv_spy_2026-12-04.txt); the maturity is
//                   the SVI slice nearest one year, the products' tenor.
//
// Keys (defaults in brackets): paths [262144] seed [7] threads [16]
// particles [50000] cseed [1] max_dt [1/504] (SLV calibration's step) and
// slv_dt [1/504] (SLV pricing's step): production's, stochastic_vol.py's
// SLV_STEPS_PER_YEAR, the step the leverage is calibrated on and priced at
// (#432) -- calibrating at 0.02 and pricing at 1/252 instead puts the SLV
// 20 to 60 bp off its surface, a step mismatch, not the calibration's error;
// price_dt [1/252] (the closes, and the step of local vol and Heston), scheme [qe] (Heston and SLV variance, euler or
// qe; the API prices both with QE), models [bs,lv,heston,slv], calibrator
// [particles] (SLV's leverage: particles, or pde, the forward Fokker-Planck
// PDE of WP 33 P4 at its default grid).
//
// Products (the library's, api/app/product_library/*.qms), s0 the spot, daily
// closes to T, f their European part and H the knock-in barrier:
//   one-touch     100 if touched,            H 0.8 s0, f = 100
//   di-put        (s0 - S_T)+ if touched,    H 0.7 s0, f = the put at s0
//   brc           what the barrier reverse convertible loses if knocked in,
//                 1000 / s0 (s0 - S_T)+,     H 0.6 s0, f = 1000 / s0 put at s0
//                 (the note is coupons + notional less this)
//   bonus         what it loses if touched, 1000 / s0 (1.2 s0 - S_T)+,
//                 H 0.7 s0, f = 1000 / s0 put at 1.2 s0 (the certificate is
//                 1000 S_T / s0 + its bonus put while alive less this)
//
// For each model and product: the knock-in's hard Monte Carlo (the route the
// site uses) and its standard error, the hard knock-out part's, the closed form
// of f and the model's Monte Carlo of f; the gap MC(f) - closed form with its
// standard error, in price and in implied-vol bp, against the knock-in's error
// and price; and N*, the paths at which the knock-in's hard standard error
// would fall to the gap -- beyond it, the closed form's bias dominates. All
// runs are Sobol RQMC, 32 replicates; the errors are at the run's path count.

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace quantModeling;
using qm_bench::Market;
using qm_bench::Slice;

namespace
{
    struct KnockIn
    {
        const char *name;
        Real barrier; ///< fraction of s0
        Real strike;  ///< of the put f, fraction of s0; 0: f is the constant `scale`
        Real scale;   ///< the one-touch's payout; else 1 (f = the put) or a notional (f = notional / s0 put)
    };

    const KnockIn kProducts[] = {
        {"one-touch", 0.8, 0.0, 100.0},
        {"di-put", 0.7, 1.0, 1.0},
        {"brc", 0.6, 1.0, 1000.0},
        {"bonus", 0.7, 1.2, 1000.0},
    };
    constexpr std::size_t kN = sizeof(kProducts) / sizeof(kProducts[0]);

    Real f_scale(const KnockIn &p, Real s0)
    {
        return p.strike == 0.0 || p.scale == 1.0 ? p.scale : p.scale / s0;
    }

    /// Per path, for each product: the knock-in 1{hit} f, the knock-out part
    /// 1{alive} f and f itself, discounted; then S_T / N_T (the martingale).
    struct Payoffs final : ISimulatableProduct<Real>
    {
        Real s0;
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> labels_;

        Payoffs(Real spot, Time T, Time dt)
            : s0(spot)
        {
            const int n = std::max(1, static_cast<int>(std::lround(T / dt)));
            for (int i = 1; i <= n; ++i)
                tl_.push_back(T * static_cast<Real>(i) / static_cast<Real>(n));
            dl_.resize(tl_.size());
            for (const KnockIn &p : kProducts)
                for (const char *part : {"ki", "ko", "f"})
                    labels_.push_back(std::string(p.name) + "." + part);
            labels_.push_back("fwd");
        }
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return labels_; }
        std::size_t n_underlyings() const override { return 1; }
        std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<PayoffState>(); }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            out.resize(labels_.size());
            Real lo = s0;
            for (std::size_t d = 0; d < tl_.size(); ++d)
                lo = std::min(lo, p[d].spots[0]);
            const Real S = p[tl_.size() - 1].spots[0], N = p[tl_.size() - 1].numeraire;
            for (std::size_t j = 0; j < kN; ++j)
            {
                const KnockIn &k = kProducts[j];
                const Real f =
                    (k.strike == 0.0 ? k.scale : f_scale(k, s0) * std::max(k.strike * s0 - S, 0.0)) / N;
                const bool hit = lo <= k.barrier * s0;
                out[3 * j] = hit ? f : 0.0;
                out[3 * j + 1] = hit ? 0.0 : f;
                out[3 * j + 2] = f;
            }
            out[3 * kN] = S / N;
        }
    };

    struct Run
    {
        std::string model;
        std::vector<Real> value, se;
        double seconds = 0;
        std::vector<Real> closed; ///< E[f], per product
        std::vector<Real> vega;   ///< of f's put at the closed form's implied vol, 0 for the one-touch
    };

    Run price(const char *name, const Payoffs &product, ISimulationModel<Real> &model, const PricingSettings &s,
              ThreadPool &pool)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const SimulationMCResult r = simulate(product, model, s, &pool);
        Run out;
        out.model = name;
        out.value = r.values;
        out.se = r.std_errors;
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return out;
    }
} // namespace

int main(int argc, char **argv)
{
    std::map<std::string, std::string> kv{{"case", "flat"}, {"paths", "262144"}, {"seed", "7"}, {"threads", "16"}, {"particles", "50000"}, {"cseed", "1"}, {"max_dt", "0.001984126984126984"}, {"price_dt", "0.003968253968253968"}, {"slv_dt", "0.001984126984126984"}, {"scheme", "qe"}, {"models", "bs,lv,heston,slv"}, {"calibrator", "particles"}};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s (see the header comment)\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    if (kv["scheme"] != "euler" && kv["scheme"] != "qe")
    {
        std::fprintf(stderr, "scheme=%s: euler or qe\n", kv["scheme"].c_str());
        return 2;
    }
    const auto wants = [&](const char *m)
    { return ("," + kv["models"] + ",").find(std::string(",") + m + ",") != std::string::npos; };
    const Market m = kv["case"] == "flat" ? qm_bench::flat_market(1.6) : qm_bench::read_fixture(kv["case"]);

    // The maturity: one year on the flat surface, the slice nearest it on a
    // fixture (the surface is read at the slices' own maturities).
    const Slice *slice = nullptr;
    Time T = 1.0;
    for (const Slice &s : m.slices)
        if (!slice || std::abs(s.ttm - 1.0) < std::abs(slice->ttm - 1.0))
            slice = &s;
    if (slice)
        T = slice->ttm;
    const Real s0 = m.spot, F = m.forward(T), df = m.discount(T);
    const Real atm_vol = m.implied_vol(0.0, slice);
    const Time price_dt = std::stod(kv["price_dt"]);
    const Payoffs product(s0, T, price_dt);
    const mc::VarianceScheme scheme = kv["scheme"] == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler;

    PricingSettings ps;
    ps.mc_paths = std::stoi(kv["paths"]);
    ps.mc_seed = std::stoi(kv["seed"]);
    ps.mc_rqmc_batches = 32;
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(1, std::stoi(kv["threads"]) - 1)));

    const HestonParams &h = m.heston;
    std::printf("%s: spot %.2f, T %.4f (%zu closes), F %.4f, DF %.6f, ATM vol %.2f %%\n", m.name.c_str(), s0, T,
                product.timeline().size(), F, df, 100 * atm_vol);
    std::printf("Heston v0 %.4f kappa %.3f theta %.4f xi %.3f rho %.3f (Feller ratio %.3f); %d paths, Sobol RQMC x 32, "
                "variance %s\n\n",
                h.v0, h.kappa, h.theta, h.xi, h.rho, 2 * h.kappa * h.theta / (h.xi * h.xi), ps.mc_paths,
                kv["scheme"].c_str());

    // The closed form of f: Black-Scholes at the ATM vol, Heston by COS, the
    // surface for local vol and SLV.
    const auto closed = [&](const char *model)
    {
        std::vector<Real> c(kN), vega(kN, 0.0);
        for (std::size_t j = 0; j < kN; ++j)
        {
            const KnockIn &k = kProducts[j];
            if (k.strike == 0.0)
            {
                c[j] = k.scale * df;
                continue;
            }
            const Real K = k.strike * s0, kk = std::log(K / F);
            Real put = 0, iv = atm_vol;
            if (std::string(model) == "heston")
            {
                put = heston_cos_price(F, K, T, df, h, false);
                // its implied vol, for the vega that converts to bp
                Real lo = 0.01, hi = 2.0;
                for (int it = 0; it < 100; ++it)
                {
                    const Real mid = 0.5 * (lo + hi);
                    const Real p = black76_call_price(F, K, T, mid, df) - df * (F - K);
                    (p < put ? lo : hi) = mid;
                }
                iv = 0.5 * (lo + hi);
            }
            else
            {
                if (std::string(model) != "bs")
                    iv = m.implied_vol(kk, slice);
                put = black76_call_price(F, K, T, iv, df) - df * (F - K);
            }
            c[j] = f_scale(k, s0) * put;
            vega[j] = f_scale(k, s0) * black76_vega(F, K, T, iv, df);
        }
        return std::make_pair(c, vega);
    };

    // As scripting/script_model_factory.hpp: a flat curve is its scalars; on
    // another one, the models' rate and dividend are parallel shifts, zero.
    const bool on_curve = !m.curve->is_flat();
    const Real r_model = on_curve ? 0.0 : m.rate, q_model = on_curve ? 0.0 : m.dividend;
    std::vector<Run> runs;
    const auto add = [&](const char *name, ISimulationModel<Real> &model)
    {
        if (on_curve)
            model.set_forward_curve(*m.curve);
        Run r = price(name, product, model, ps, pool);
        std::tie(r.closed, r.vega) = closed(name);
        runs.push_back(std::move(r));
    };
    if (wants("bs"))
    {
        BlackScholesSimModel<Real> bs{s0, r_model, q_model, atm_vol};
        add("bs", bs);
    }
    if (wants("lv"))
    {
        LocalVolSimModel<Real> lv{s0, r_model, q_model, m.K_grid, m.T_grid, m.sigma_loc, price_dt};
        add("lv", lv);
    }
    if (wants("heston"))
    {
        BatesSimModel<Real> hs{s0, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho, 0.0, 0.0, 0.0, price_dt};
        hs.set_variance_scheme(scheme);
        add("heston", hs);
    }
    if (wants("slv"))
    {
        SLVCalibrationSettings cal;
        cal.n_particles = std::stoul(kv["particles"]);
        cal.seed = std::stoull(kv["cseed"]);
        cal.max_dt = std::stod(kv["max_dt"]);
        cal.estimator = SLVConditionalEstimator::exact_gaussian;
        const auto t0 = std::chrono::steady_clock::now();
        const bool pde = kv["calibrator"] == "pde";
        const SLVLeverageGrid g =
            pde ? calibrate_slv_leverage_pde(s0, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc,
                                             SLVPdeCalibrationSettings{}, &*m.curve)
                : calibrate_slv_leverage(s0, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc, cal, &*m.curve);
        std::printf("SLV leverage (%s): %.1f s, clamped mass %.4f\n", pde ? "forward PDE" : "particles",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), g.clamped_mass);
        SLVSimModel<Real> slv{s0, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho,
                              g.K_grid, g.T_grid, g.leverage, std::stod(kv["slv_dt"])};
        slv.set_variance_scheme(scheme);
        add("slv", slv);
    }

    std::printf("\n%-7s %-9s | %10s %8s | %8s | %10s | %10s %8s | %9s %8s %7s | %6s %7s | %9s\n", "model", "product",
                "knock-in", "se", "ko se", "closed f", "MC f", "se", "gap", "se", "bp", "gap/se", "gap/ki", "N*");
    for (const Run &r : runs)
    {
        const Real fwd_bp = 1e4 * (r.value[3 * kN] / (df * F) - 1.0);
        for (std::size_t j = 0; j < kN; ++j)
        {
            const Real ki = r.value[3 * j], ki_se = r.se[3 * j], ko_se = r.se[3 * j + 1];
            const Real f = r.value[3 * j + 2], f_se = r.se[3 * j + 2];
            const Real gap = f - r.closed[j];
            const Real bp = r.vega[j] > 0 ? 1e4 * gap / r.vega[j] : 0.0;
            // the paths at which the hard knock-in's error equals |gap|
            // f constant (the one-touch): the Monte Carlo is the closed form
            char n_star[16] = "exact";
            if (std::abs(gap) > 1e-12 * std::abs(r.closed[j]))
                std::snprintf(n_star, sizeof n_star, "%.3g", ps.mc_paths * (ki_se / gap) * (ki_se / gap));
            std::printf("%-7s %-9s | %10.5f %8.5f | %8.5f | %10.5f | %10.5f %8.5f | %+9.5f %8.5f %+7.1f | %+6.1f %+6.2f%% | %9s\n",
                        r.model.c_str(), kProducts[j].name, ki, ki_se, ko_se, r.closed[j], f, f_se, gap, f_se, bp,
                        ki_se > 0 ? gap / ki_se : 0.0, ki != 0 ? 100 * gap / ki : 0.0, n_star);
        }
        std::printf("%-7s martingale E[S_T / N_T] / DF F - 1: %+.2f bp; %.1f s\n\n", r.model.c_str(), fwd_bp, r.seconds);
    }
    return 0;
}
