// The knock-ins' two routes at equal time: issue #380, item 2, the condition
// the maintainer set on 2026-12-15 before moving them.
//
// The four knock-ins of the library (one-touch, down-and-in put, barrier
// reverse convertible, bonus certificate) price today as one hard script. The
// proposal: the European part in closed form, less the knock-out part priced
// with the step conditioned on survival (WP 26 §26.4). The closed form costs
// nothing and has no error, so the new route's error is the knock-out part's.
// It is adopted only if, on every product, its error at equal time is smaller:
//
//     gain = (se_hard^2 * t_hard) / (se_ko^2 * t_ko)  > 1
//
// (the variance per unit of time; the error at equal time falls by sqrt(gain)).
//
//     build-cuda/qm_knock_in_equal_time [case=flat|<fixture>] [key=value...]
//
// case=<fixture> as qm_knock_in_european_part (benchmarks/data/
// slv_spy_2026-12-04.txt); keys (defaults in brackets): paths [50000] (the
// Pricing page's default, api/app/page_requests.json) seed [1] device
// [cpu|gpu, cpu] repeats [8] (seeds seed.. seed + repeats - 1: the values and
// the reported variances averaged, the fastest time kept) threads [16]
// particles [50000] models [bs,lv,heston,slv]; production's steps: local vol
// and Heston at the closes (1/252), SLV calibrated and priced at 1/504, QE for
// Heston and SLV; Sobol RQMC (the page's sampler) with Philox (its rng).
//
// Scripts, on 2026-12-04 to 2027-12-20 with US daily closes, s0 the spot:
//   one-touch  hard: 100 if a close <= 0.8 s0.   new: 100 DF - KO(100)
//   di-put     hard: put(s0) if a close <= 0.7 s0. new: put(s0) - KO(put(s0))
//   brc        hard: the note (coupons, notional less 1000/s0 put(s0) if a
//              close <= 0.6 s0).                 new: coupons + notional DF
//              - 1000/s0 (put(s0) - KO(put(s0)))
//   bonus      hard: 1000 S/s0, at least 1200 if no close <= 0.7 s0.
//              new: 1000 F DF/s0 + KO(1000/s0 put(1.2 s0))
// KO(f) pays f at maturity where every close stayed above the barrier, by
// knockOutBelow (the conditioned step); its error is the new route's.

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace quantModeling;
using qm_bench::Market;

namespace
{
    const char *const kStart = "2026-12-04";

    std::string script(const std::string &head, const std::string &close, const std::string &last)
    {
        return std::string(kStart) + "\n    s0 = spot()\n" + head + "\nschedule(2026-12-07, 2027-12-17, 1D, US, F)\n" +
               close + "\n2027-12-20\n" + close + "\n" + last + "\n";
    }

    struct Product
    {
        const char *name;
        std::string hard, ko;
    };

    std::vector<Product> products()
    {
        return {
            {"one-touch",
             script("    touched = 0", "    if spot() <= 0.8 * s0 then touched = 1 endIf",
                    "    if touched = 1 then pays 100 endIf"),
             script("", "    knockOutBelow(0.8 * s0)", "    pays 100")},
            {"di-put",
             script("    ki = 0", "    if spot() <= 0.7 * s0 then ki = 1 endIf",
                    "    if ki = 1 then pays max(s0 - spot(), 0) endIf"),
             script("", "    knockOutBelow(0.7 * s0)", "    pays max(s0 - spot(), 0)")},
            {"brc",
             // the coupons are sure payments: the same in both routes, left out
             script("    ki = 0", "    if spot() <= 0.6 * s0 then ki = 1 endIf",
                    "    if ki = 1 and spot() < s0 then pays 1000 * spot() / s0 else pays 1000 endIf"),
             script("", "    knockOutBelow(0.6 * s0)", "    pays 1000 / s0 * max(s0 - spot(), 0)")},
            {"bonus",
             script("    hit = 0", "    if spot() <= 0.7 * s0 then hit = 1 endIf",
                    "    if hit = 0 then pays 1000 * max(spot() / s0, 1.2) else pays 1000 * spot() / s0 endIf"),
             script("", "    knockOutBelow(0.7 * s0)", "    pays 1000 / s0 * max(1.2 * s0 - spot(), 0)")},
        };
    }

    struct Timed
    {
        double value = 0, se = 0, seconds = 1e300;
        std::string diagnostics;
    };

    Timed run(const ScriptedProduct<Real> &p, ISimulationModel<Real> &model, const PricingSettings &s, int repeats,
              ThreadPool &pool)
    {
        // one seed per repeat: the variance is the mean of the reported
        // variances (each from 16 replicates, +-36 % alone), the time the
        // fastest run
        Timed out;
        double var = 0;
        for (int i = 0; i < repeats; ++i)
        {
            PricingSettings si = s;
            si.mc_seed = s.mc_seed + i;
            const auto t0 = std::chrono::steady_clock::now();
            const SimulationMCResult r = simulate_script(p, model, si, &pool);
            const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            out.value += r.values[0] / repeats;
            var += r.std_errors[0] * r.std_errors[0] / repeats;
            out.diagnostics = r.diagnostics;
            out.seconds = std::min(out.seconds, dt);
        }
        out.se = std::sqrt(var);
        return out;
    }
} // namespace

int main(int argc, char **argv)
{
    std::map<std::string, std::string> kv{{"case", "flat"}, {"paths", "50000"}, {"seed", "1"}, {"device", "cpu"}, {"repeats", "8"}, {"threads", "16"}, {"particles", "50000"}, {"models", "bs,lv,heston,slv"}};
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
    const auto wants = [&](const char *m)
    { return ("," + kv["models"] + ",").find(std::string(",") + m + ",") != std::string::npos; };
    const Market m = kv["case"] == "flat" ? qm_bench::flat_market(1.6) : qm_bench::read_fixture(kv["case"]);
    const Real s0 = m.spot;
    const Real atm_vol = m.slices.empty() ? m.flat_vol : m.implied_vol(0.0, &m.slices.front());

    PricingSettings ps;
    ps.mc_paths = std::stoi(kv["paths"]);
    ps.mc_seed = std::stoi(kv["seed"]);
    ps.mc_sampler = SamplerKind::Sobol;
    ps.mc_rng = RngKind::Philox;
    ps.mc_device = kv["device"] == "gpu" ? ComputeDevice::Gpu : ComputeDevice::Cpu;
    const int repeats = std::stoi(kv["repeats"]);
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(1, std::stoi(kv["threads"]) - 1)));

    // the day before the first event: an event on the valuation date is a
    // historical fixing (ScriptedProduct::replay_historical)
    const ValuationContext ctx{Date::from_iso("2026-12-03")};
    const auto list = products();

    const bool on_curve = !m.curve->is_flat();
    const Real r_model = on_curve ? 0.0 : m.rate, q_model = on_curve ? 0.0 : m.dividend;
    const Time closes = 1.0 / 252, slv_dt = 1.0 / 504;

    std::printf("%s: spot %.2f; %d paths, Sobol RQMC + Philox, %s, %d seeds\n\n", m.name.c_str(), s0,
                ps.mc_paths, kv["device"].c_str(), repeats);
    std::printf("%-7s %-9s | %11s %9s %8s | %11s %9s %8s | %8s %7s\n", "model", "product", "hard", "se", "s", "KO part",
                "se", "s", "gain", "sqrt");
    const auto measure = [&](const char *name, ISimulationModel<Real> &model)
    {
        if (on_curve)
            model.set_forward_curve(*m.curve);
        for (const Product &p : list)
        {
            const ScriptedProduct<Real> h(p.hard, ctx), k(p.ko, ctx);
            const Timed a = run(h, model, ps, repeats, pool), b = run(k, model, ps, repeats, pool);
            const double gain = (a.se * a.se * a.seconds) / (b.se * b.se * b.seconds);
            std::printf("%-7s %-9s | %11.5f %9.5f %8.3f | %11.5f %9.5f %8.3f | %8.2f %7.2f\n", name, p.name, a.value,
                        a.se, a.seconds, b.value, b.se, b.seconds, gain, std::sqrt(gain));
            if (std::string(p.name) == "one-touch")
                std::printf("        diagnostics: hard [%s]\n                     KO [%s]\n", a.diagnostics.c_str(),
                            b.diagnostics.c_str());
        }
    };
    if (wants("bs"))
    {
        BlackScholesSimModel<Real> bs{s0, r_model, q_model, atm_vol};
        measure("bs", bs);
    }
    if (wants("lv"))
    {
        LocalVolSimModel<Real> lv{s0, r_model, q_model, m.K_grid, m.T_grid, m.sigma_loc, closes};
        measure("lv", lv);
    }
    const HestonParams &h = m.heston;
    if (wants("heston"))
    {
        BatesSimModel<Real> hs{s0, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho, 0.0, 0.0, 0.0, closes};
        hs.set_variance_scheme(mc::VarianceScheme::QE);
        measure("heston", hs);
    }
    if (wants("slv"))
    {
        SLVCalibrationSettings cal;
        cal.n_particles = std::stoul(kv["particles"]);
        cal.max_dt = slv_dt;
        cal.estimator = SLVConditionalEstimator::exact_gaussian;
        const SLVLeverageGrid g =
            calibrate_slv_leverage(s0, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc, cal, &*m.curve);
        SLVSimModel<Real> slv{s0, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho,
                              g.K_grid, g.T_grid, g.leverage, slv_dt};
        slv.set_variance_scheme(mc::VarianceScheme::QE);
        measure("slv", slv);
    }
    return 0;
}
