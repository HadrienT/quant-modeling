// How well the calibrated SLV reprices the surface it was calibrated to
// (issue #432, lot 0), with the error split by source:
//
//   LV  - surface   the Dupire grid itself, priced by Monte Carlo on the same
//                   time step: grid, fill outside the quoted band, Euler bias.
//                   No SLV calibration can do better than this.
//   SLV - LV        what the leverage calibration adds: the particle method's
//                   estimator, its time lag, the regularisation, the cap.
//   SLV - surface   the total, what a user of the SLV model sees.
//
//     build-cuda/qm_slv_repricing [case=flat|<fixture>] [key=value...]
//
// case=flat         flat 25 % surface, Heston of testSLVSimModel's
//                   KernelCalibrationSmoothsTheLeverageAndTheDelta (Feller
//                   ratio 0.17): the surface is Black-Scholes, LV is exact up
//                   to its Euler step.
// case=<fixture>    a market frozen by benchmarks/slv_freeze_market.py
//                   (benchmarks/data/slv_spy_2026-12-04.txt): its curve, its
//                   Dupire grid, its production Heston fit; the surface is
//                   its SVI slices, read at their own maturities and inside
//                   the band their quotes covered.
//
// Keys (defaults in brackets): paths [1048576] seed [7] threads [16]
// particles [50000] cseed [1] tau [0.5] kernel [1.5]
// estimator [exact]   E[v | S] by kernel regression, or exact (Muguruza 2019,
//                     SLVConditionalEstimator::exact_gaussian)
// min_sd [0.004]      exact: the conditional Gaussians' least log-spot sd
// cdevice [cpu]       where the calibration's particles run, cpu or gpu
// calibrator [particles]  particles, or pde: the forward Fokker-Planck PDE
//                     (calibrate_slv_leverage_pde, WP 33 P4, #456) on
//                     pde_nx [200] x pde_nv [100] cells, pde_steps [200] a year,
//                     pde_power [1] (2: steps dense at the start, t ~ (k/N)^2)
// dump [none]         a file the leverage is written to, one value a line
// flat_dk [1.6]       case=flat: the strike grid's spacing, from 40 to 200
// max_dt [0.02]       the calibration's Euler substep and leverage spacing
//                     (SLVCalibrationSettings, what production calibrates on)
// price_dt [1/252]    the pricing's Euler step, LV and SLV alike (the API's
//                     DEFAULT_STEPS_PER_YEAR)
// cthreads [1]        the calibration's threads (0: the hardware's, at most 16)
// scheme [qe]         the SLV pricing's variance scheme, euler or qe (the
//                     API prices SLV with QE, pricing_service.py)
// lv [1] (0 skips the LV run) csv [none] (one row per option, appended:
// market, particles, cseed, max_dt, price_dt, kernel, estimator, tau, T, z, k, iv,
// LV-surface bp, SLV-LV bp, its se, SLV-surface bp, clamped mass).
//
// Out-of-the-money options (puts below the forward, calls above) at
// z = ln(K/F) / (sigma_ATM sqrt(T)) in {-2, -1.5, -1, -0.5, 0, 0.5, 1}. Errors
// are in implied-vol basis points, (MC price - surface price) / Black vega,
// with the Monte Carlo standard error in the same unit; Sobol RQMC.

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/market/svi.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    struct Slice
    {
        Real ttm;
        SVIParams p;
        Real k_lo, k_hi;
    };

    struct Market
    {
        std::string name;
        Real spot = 0, rate = 0, dividend = 0;
        HestonParams heston;
        std::optional<ForwardCurve> curve;
        std::vector<Real> K_grid, T_grid, sigma_loc;
        std::vector<Slice> slices; ///< empty: the flat surface below
        Real flat_vol = 0;

        Real forward(Time t) const { return curve->forward(t); }
        Real discount(Time t) const { return curve->discount(t); }
        Real implied_vol(Real k, const Slice *s) const
        {
            return s ? svi_implied_vol(k, s->ttm, s->p) : flat_vol;
        }
    };

    Market flat_market(Real dK)
    {
        Market m;
        m.name = "flat 25 %, Feller 0.17";
        m.spot = 100.0;
        m.rate = 0.03;
        m.dividend = 0.01;
        m.flat_vol = 0.25;
        m.heston = HestonParams{0.06, 2.0, 0.06, 1.2, -0.5};
        m.curve = ForwardCurve::flat(m.spot, m.rate, m.dividend);
        for (Real K = 40.0; K <= 200.0 + 1e-9; K += dK)
            m.K_grid.push_back(K);
        for (int j = 1; j <= 20; ++j)
            m.T_grid.push_back(0.05 * static_cast<Real>(j));
        m.sigma_loc.assign(m.K_grid.size() * m.T_grid.size(), m.flat_vol);
        return m;
    }

    std::vector<Real> numbers(std::istringstream &in)
    {
        std::vector<Real> out;
        Real x;
        while (in >> x)
            out.push_back(x);
        return out;
    }

    Market read_fixture(const std::string &path)
    {
        std::ifstream f(path);
        if (!f)
            throw std::runtime_error("cannot open " + path);
        Market m;
        std::vector<Real> ct, cf, cd;
        std::string line, ticker, snapshot;
        while (std::getline(f, line))
        {
            if (line.empty() || line[0] == '#')
                continue;
            std::istringstream in(line);
            std::string key;
            in >> key;
            if (key == "ticker")
                in >> ticker;
            else if (key == "snapshot")
                in >> snapshot;
            else if (key == "spot")
                in >> m.spot;
            else if (key == "rate")
                in >> m.rate;
            else if (key == "dividend")
                in >> m.dividend;
            else if (key == "heston")
            {
                const auto h = numbers(in);
                m.heston = HestonParams{h.at(0), h.at(1), h.at(2), h.at(3), h.at(4)};
            }
            else if (key == "curve_times")
                ct = numbers(in);
            else if (key == "curve_forwards")
                cf = numbers(in);
            else if (key == "curve_dfs")
                cd = numbers(in);
            else if (key == "K_grid")
                m.K_grid = numbers(in);
            else if (key == "T_grid")
                m.T_grid = numbers(in);
            else if (key == "sigma_loc")
                m.sigma_loc = numbers(in);
            else if (key == "slice")
            {
                const auto s = numbers(in);
                m.slices.push_back(Slice{s.at(0), SVIParams{s.at(1), s.at(2), s.at(3), s.at(4), s.at(5)}, s.at(6),
                                         s.at(7)});
            }
        }
        m.name = ticker + " " + snapshot;
        m.curve = ct.empty() ? ForwardCurve::flat(m.spot, m.rate, m.dividend)
                             : ForwardCurve::from_pillars(m.spot, ct, cf, cd);
        if (m.sigma_loc.size() != m.K_grid.size() * m.T_grid.size() || m.slices.empty())
            throw std::runtime_error(path + ": incomplete fixture");
        return m;
    }

    struct Option
    {
        Time T;
        Real K, F, df, z, k;
        bool call;
        Real price, vega, iv; ///< on the surface
        std::size_t date;     ///< index in the product's timeline
    };

    std::vector<Option> options_of(const Market &m)
    {
        const Real zs[] = {-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0};
        std::vector<std::pair<Time, const Slice *>> mats;
        if (m.slices.empty())
            for (Time t : {0.25, 0.5, 1.0})
                mats.emplace_back(t, nullptr);
        else
            for (const Slice &s : m.slices)
                if (s.ttm >= 0.05 && s.ttm <= m.T_grid.back())
                    mats.emplace_back(s.ttm, &s);
        const Real lnK_lo = std::log(m.K_grid.front()), lnK_hi = std::log(m.K_grid.back());
        std::vector<Option> out;
        for (std::size_t d = 0; d < mats.size(); ++d)
        {
            const auto [T, s] = mats[d];
            const Real F = m.forward(T), df = m.discount(T);
            const Real atm = m.implied_vol(0.0, s);
            for (Real z : zs)
            {
                const Real k = z * atm * std::sqrt(T);
                if (s && (k < s->k_lo || k > s->k_hi))
                    continue; // outside what the slice's quotes covered
                const Real K = F * std::exp(k);
                if (std::log(K) < lnK_lo || std::log(K) > lnK_hi)
                    continue;
                Option o{T, K, F, df, z, k, k >= 0.0, 0, 0, 0, d};
                o.iv = m.implied_vol(k, s);
                const Real call = black76_call_price(F, K, T, o.iv, df);
                o.price = o.call ? call : call - df * (F - K);
                o.vega = black76_vega(F, K, T, o.iv, df);
                out.push_back(o);
            }
        }
        return out;
    }

    struct Vanillas final : ISimulatableProduct<Real>
    {
        const std::vector<Option> &opts;
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> labels_;

        explicit Vanillas(const std::vector<Option> &o)
            : opts(o)
        {
            for (const Option &x : o)
                if (tl_.empty() || tl_.back() != x.T)
                    tl_.push_back(x.T);
            dl_.resize(tl_.size());
            for (std::size_t i = 0; i < o.size(); ++i)
                labels_.push_back("o" + std::to_string(i));
            for (std::size_t d = 0; d < tl_.size(); ++d)
                labels_.push_back("fwd" + std::to_string(d)); // S_T / N_T: DF(T) F(T)
        }
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return labels_; }
        std::size_t n_underlyings() const override { return 1; }
        /// payoffs() keeps no state: safe on every thread of the pool.
        std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<PayoffState>(); }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            out.resize(labels_.size());
            for (std::size_t i = 0; i < opts.size(); ++i)
            {
                const Option &o = opts[i];
                const Real S = p[o.date].spots[0];
                out[i] = (o.call ? std::max(S - o.K, 0.0) : std::max(o.K - S, 0.0)) / p[o.date].numeraire;
            }
            for (std::size_t d = 0; d < tl_.size(); ++d)
                out[opts.size() + d] = p[d].spots[0] / p[d].numeraire;
        }
    };

    struct Priced
    {
        std::vector<Real> value, se;
        double seconds;
        std::string diagnostics;
    };

    Priced price(const Vanillas &product, ISimulationModel<Real> &model, const PricingSettings &s,
                 ThreadPool &pool)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const SimulationMCResult r = simulate(product, model, s, &pool);
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return Priced{r.values, r.std_errors, sec, r.diagnostics};
    }

    struct Stats
    {
        double sum = 0, sum2 = 0, worst = 0;
        int n = 0, beyond3 = 0;
        void add(double bp, double se_bp)
        {
            sum += bp;
            sum2 += bp * bp;
            worst = std::max(worst, std::abs(bp));
            beyond3 += std::abs(bp) > 3.0 * se_bp;
            ++n;
        }
        void print(const char *what) const
        {
            if (n == 0)
                return;
            std::printf("  %-14s mean %+8.1f  rms %7.1f  worst %7.1f bp   beyond 3 se: %d/%d\n", what, sum / n,
                        std::sqrt(sum2 / n), worst, beyond3, n);
        }
    };
} // namespace

int main(int argc, char **argv)
{
    std::map<std::string, std::string> kv{{"case", "flat"}, {"paths", "1048576"}, {"seed", "7"}, {"threads", "16"}, {"particles", "50000"}, {"cseed", "1"}, {"tau", "0.5"}, {"kernel", "1.5"}, {"estimator", "exact"}, {"min_sd", "0.004"}, {"flat_dk", "1.6"}, {"cdevice", "cpu"}, {"dump", ""}, {"max_dt", "0.02"}, {"price_dt", "0.003968253968253968"}, {"scheme", "qe"}, {"cthreads", "1"}, {"lv", "1"}, {"csv", ""}, {"calibrator", "particles"}, {"pde_nx", "200"}, {"pde_nv", "100"}, {"pde_steps", "200"}, {"pde_power", "1"}};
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
    const Market m = kv["case"] == "flat" ? flat_market(std::stod(kv["flat_dk"])) : read_fixture(kv["case"]);
    const std::vector<Option> opts = options_of(m);
    const Vanillas product(opts);

    SLVCalibrationSettings cal;
    cal.n_particles = std::stoul(kv["particles"]);
    cal.seed = std::stoull(kv["cseed"]);
    cal.tikhonov_tau = std::stod(kv["tau"]);
    cal.kernel_scale = std::stod(kv["kernel"]);
    if (kv["estimator"] != "kernel" && kv["estimator"] != "exact")
    {
        std::fprintf(stderr, "estimator=%s: kernel or exact\n", kv["estimator"].c_str());
        return 2;
    }
    cal.exact_min_sd = std::stod(kv["min_sd"]);
    if (kv["cdevice"] != "cpu" && kv["cdevice"] != "gpu")
    {
        std::fprintf(stderr, "cdevice=%s: cpu or gpu\n", kv["cdevice"].c_str());
        return 2;
    }
    cal.device = kv["cdevice"] == "gpu" ? SLVCalibrationDevice::gpu : SLVCalibrationDevice::cpu;
    cal.estimator = kv["estimator"] == "exact" ? SLVConditionalEstimator::exact_gaussian : SLVConditionalEstimator::kernel;
    cal.max_dt = std::stod(kv["max_dt"]);
    cal.threads = static_cast<std::size_t>(std::stoul(kv["cthreads"]));
    const Time price_dt = std::stod(kv["price_dt"]);
    if (kv["scheme"] != "euler" && kv["scheme"] != "qe")
    {
        std::fprintf(stderr, "scheme=%s: euler or qe\n", kv["scheme"].c_str());
        return 2;
    }

    PricingSettings ps;
    ps.mc_paths = std::stoi(kv["paths"]);
    ps.mc_seed = std::stoi(kv["seed"]);
    ps.mc_rqmc_batches = 32;
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(1, std::stoi(kv["threads"]) - 1)));

    const HestonParams &h = m.heston;
    std::printf("%s: spot %.2f, Heston v0 %.4f kappa %.3f theta %.4f xi %.3f rho %.3f (Feller ratio %.3f)\n",
                m.name.c_str(), m.spot, h.v0, h.kappa, h.theta, h.xi, h.rho, 2 * h.kappa * h.theta / (h.xi * h.xi));
    std::printf("calibration: %zu particles, seed %llu, max_dt %.4f, kernel %.2f, estimator %s, tau %.2f; pricing: %d paths, "
                "step %.5f, SLV variance %s, Sobol RQMC, %zu options\n",
                cal.n_particles, static_cast<unsigned long long>(cal.seed), cal.max_dt, cal.kernel_scale, kv["estimator"].c_str(), cal.tikhonov_tau, ps.mc_paths, price_dt, kv["scheme"].c_str(), opts.size());

    const auto t0 = std::chrono::steady_clock::now();
    if (kv["calibrator"] != "particles" && kv["calibrator"] != "pde")
    {
        std::fprintf(stderr, "calibrator=%s: particles or pde\n", kv["calibrator"].c_str());
        return 2;
    }
    SLVPdeCalibrationSettings pde_cal;
    pde_cal.x_intervals = std::stoul(kv["pde_nx"]);
    pde_cal.v_intervals = std::stoul(kv["pde_nv"]);
    pde_cal.steps_per_year = std::stod(kv["pde_steps"]);
    pde_cal.time_power = std::stod(kv["pde_power"]);
    if (kv["calibrator"] == "pde")
        std::printf("calibrator: the forward PDE, %zu x %zu cells, %g steps a year\n", pde_cal.x_intervals,
                    pde_cal.v_intervals, pde_cal.steps_per_year);
    const SLVLeverageGrid g =
        kv["calibrator"] == "pde"
            ? calibrate_slv_leverage_pde(m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc, pde_cal,
                                         &*m.curve)
            : calibrate_slv_leverage(m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc, cal, &*m.curve);
    const double cal_sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::size_t at_bound = 0;
    for (Real L : g.leverage)
        at_bound += L <= cal.leverage_floor * (1 + 1e-12) || L >= cal.leverage_cap * (1 - 1e-12);
    std::printf("leverage: %.2f s%s, clamped mass %.4f, points at floor/cap %.4f\n", cal_sec, g.on_gpu ? " (GPU)" : "",
                g.clamped_mass, static_cast<double>(at_bound) / static_cast<double>(g.leverage.size()));
    if (!kv["dump"].empty())
    {
        FILE *f = std::fopen(kv["dump"].c_str(), "w");
        for (Real L : g.leverage)
            std::fprintf(f, "%.17g\n", L);
        std::fclose(f);
    }

    // As scripting/script_model_factory.hpp: a flat curve is its scalars; on
    // another one, the models' rate and dividend are parallel shifts, zero.
    const bool on_curve = !m.curve->is_flat();
    const Real r_model = on_curve ? 0.0 : m.rate, q_model = on_curve ? 0.0 : m.dividend;
    SLVSimModel<Real> slv{m.spot, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho,
                          g.K_grid, g.T_grid, g.leverage, price_dt};
    if (on_curve)
        slv.set_forward_curve(*m.curve);
    slv.set_variance_scheme(kv["scheme"] == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
    const Priced ps_slv = price(product, slv, ps, pool);
    std::optional<Priced> ps_lv;
    if (kv["lv"] != "0")
    {
        LocalVolSimModel<Real> lv{m.spot, r_model, q_model, m.K_grid, m.T_grid, m.sigma_loc, price_dt};
        if (on_curve)
            lv.set_forward_curve(*m.curve);
        ps_lv = price(product, lv, ps, pool);
    }
    std::printf("pricing: SLV %.2f s%s\n  engine: %s\n", ps_slv.seconds,
                ps_lv ? (", LV " + std::to_string(ps_lv->seconds).substr(0, 5) + " s").c_str() : "",
                ps_slv.diagnostics.c_str());
    // The martingale check: E[S_T / N_T] = DF(T) F(T) on every date, in bp
    // of the forward. A miss here is the bench's, not the calibration's.
    for (std::size_t d = 0; d < product.timeline().size(); ++d)
    {
        const Time T = product.timeline()[d];
        const Real target = m.discount(T) * m.forward(T), idx = static_cast<Real>(opts.size() + d);
        const auto bp = [&](const Priced &x)
        { return 1e4 * (x.value[static_cast<std::size_t>(idx)] / target - 1.0); };
        std::printf("  martingale T = %.3f: SLV %+.2f bp%s\n", T, bp(ps_slv),
                    ps_lv ? (", LV " + std::to_string(bp(*ps_lv)).substr(0, 6) + " bp").c_str() : "");
    }
    std::printf("\n");

    std::FILE *csv = kv["csv"].empty() ? nullptr : std::fopen(kv["csv"].c_str(), "a");
    std::printf("%7s %5s %9s %6s %7s | %15s | %15s | %15s\n", "T", "z", "K", "k", "iv %", "LV-surf bp",
                "SLV-LV bp", "SLV-surf bp");
    Stats lv_s, cal_s, tot_s;
    std::map<Time, Stats> cal_by_T, tot_by_T;
    for (std::size_t i = 0; i < opts.size(); ++i)
    {
        const Option &o = opts[i];
        const double tot = (ps_slv.value[i] - o.price) / o.vega * 1e4, tot_se = ps_slv.se[i] / o.vega * 1e4;
        tot_s.add(tot, tot_se);
        tot_by_T[o.T].add(tot, tot_se);
        char lv_col[32] = "", cal_col[32] = "";
        double lv_bp = NAN, cal_bp = NAN, cal_se = NAN;
        if (ps_lv)
        {
            lv_bp = (ps_lv->value[i] - o.price) / o.vega * 1e4;
            const double lv_se = ps_lv->se[i] / o.vega * 1e4;
            cal_bp = (ps_slv.value[i] - ps_lv->value[i]) / o.vega * 1e4;
            cal_se = std::hypot(lv_se, tot_se);
            lv_s.add(lv_bp, lv_se);
            cal_s.add(cal_bp, cal_se);
            cal_by_T[o.T].add(cal_bp, cal_se);
            std::snprintf(lv_col, sizeof lv_col, "%+7.1f (%4.1f)", lv_bp, lv_se);
            std::snprintf(cal_col, sizeof cal_col, "%+7.1f (%4.1f)", cal_bp, cal_se);
        }
        std::printf("%7.3f %+5.1f %9.2f %+6.3f %7.2f | %15s | %15s | %+7.1f (%4.1f)\n", o.T, o.z, o.K, o.k,
                    100 * o.iv, lv_col, cal_col, tot, tot_se);
        if (csv)
            std::fprintf(csv, "%s,%zu,%llu,%g,%g,%g,%s,%g,%.6f,%.2f,%.6f,%.6f,%.3f,%.3f,%.3f,%.3f,%.6f\n", m.name.c_str(),
                         cal.n_particles, static_cast<unsigned long long>(cal.seed), cal.max_dt, price_dt,
                         cal.kernel_scale, kv["estimator"].c_str(), cal.tikhonov_tau, o.T, o.z, o.k, o.iv, lv_bp, cal_bp, cal_se, tot, g.clamped_mass);
    }
    if (csv)
        std::fclose(csv);

    std::printf("\nsummary, implied-vol bp (1 bp = 0.01 vol point):\n");
    lv_s.print("LV - surface");
    cal_s.print("SLV - LV");
    tot_s.print("SLV - surface");
    std::printf("\nper maturity, SLV - LV (calibration) and SLV - surface (total):\n");
    for (const auto &[T, s] : tot_by_T)
    {
        std::printf(" T = %.3f\n", T);
        if (cal_by_T.count(T))
            cal_by_T[T].print("SLV - LV");
        s.print("SLV - surface");
    }
    return 0;
}
