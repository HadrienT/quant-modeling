// Issue #691: the American put's exercise rule under stochastic volatility,
// with and without the volatility as a regressor (vol(), WP 16 §16), against
// the 2D PDE of the same Bermudan.
//
//     build-cuda/qm_lsm_vol_bench [paths=1048576] [seeds=3] [pilots=20000]
//                                 [degrees=3] [device=gpu] [pde=1] [regressors]
//
// `pilots` and `degrees` take comma-separated lists. The setting is the
// issue's: SPY's page request of 2026-12-15 (Heston calibrated on the page,
// flat rate and dividend), the put at the money, one year, exercisable every
// week or every business day until four days before the expiry.
//
// A price is compared with the PDE through its premium over the European put
// priced on the same paths: the European's error, common to both, leaves the
// difference. `se` is the replicates' of that premium.
//
// QM_LSM_THREADS (default 4): the threads of the pilot and the CPU pricing.
// QM_LSM_FIT_ONLY=1: time the fits and price nothing. QM_LSM_GROUPS=1: also
// fit the groups' rules of the greeks' errors, as a page request does.
// QM_LSM_MODEL=slv: SLV, a skewed leverage on that Heston (default heston).
// QM_LSM_CONTROL=0: the regressions without their hedge (LsmSettings::martingale_control).
// QM_LSM_STRIKE (default 1): the strike over the spot.
// QM_LSM_VOL_ONLY=1: skip the rows of the spot alone.

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/lsm_dual.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    constexpr double kSpot = 688.57, kRate = 0.05013, kDividend = 0.013399;
    const Date kToday = Date::from_iso("2026-12-15");
    const char *const kExpiry = "2027-12-15";

    ValuationContext ctx()
    {
        return ValuationContext{kToday};
    }

    /// QM_LSM_MODEL=slv: the same Heston under a skewed leverage.
    scripting::ScriptModelSpec heston()
    {
        scripting::ScriptModelSpec s;
        s.model = "heston";
        s.spot = kSpot;
        s.rate = kRate;
        s.dividend = kDividend;
        s.max_dt = 1.0 / 252.0; // the page's: daily steps, the variance by QE
        s.variance_scheme = mc::VarianceScheme::QE;
        s.heston = HestonParams{0.05592444, 3.27534265, 0.05943444, 1.19057180, -0.75353287};
        const char *model = std::getenv("QM_LSM_MODEL");
        if (model && std::string(model) == "slv")
        {
            s.model = "slv";
            s.max_dt = 1.0 / 504.0; // the page's SLV steps (#432)
            s.K_grid = {0.5 * kSpot, 0.75 * kSpot, kSpot, 1.25 * kSpot, 1.75 * kSpot};
            s.T_grid = {0.25, 0.5, 1.0, 2.0};
            for (const double k : s.K_grid)
                s.leverage_flat.insert(s.leverage_flat.end(), s.T_grid.size(), 1.0 + 0.4 * (1.0 - k / kSpot));
        }
        return s;
    }

    double strike()
    {
        const char *env = std::getenv("QM_LSM_STRIKE");
        return kSpot * (env ? std::atof(env) : 1.0);
    }

    std::string put(const std::string &tenor, const std::string &regressors)
    {
        std::ostringstream s;
        s.precision(17);
        if (!tenor.empty())
        {
            // QM_LSM_PRELUDE: statements run on each exercise date before the
            // decision (variables a regressor reads), ';' for a new line.
            std::string prelude = std::getenv("QM_LSM_PRELUDE") ? std::getenv("QM_LSM_PRELUDE") : "";
            for (char &c : prelude)
                if (c == ';')
                    c = '\n';
            s << "schedule(2026-12-16, 2027-12-11, " << tenor << ", US, F)\n";
            if (!prelude.empty())
                s << prelude << "\n";
            s << "    if spot() < " << strike()
              << " and exercise(" << regressors << ") then\n        pays " << strike()
              << " - spot()\n        done = 1\n    endIf\n";
        }
        s << kExpiry << "\n    if done = 0 then\n        pays max(" << strike() << " - spot(), 0)\n    endIf\n";
        return s.str();
    }

    int threads()
    {
        const char *env = std::getenv("QM_LSM_THREADS");
        return env ? std::max(1, std::atoi(env)) : 4;
    }

    bool flag(const char *name, bool otherwise = false)
    {
        const char *env = std::getenv(name);
        return env ? std::atoi(env) != 0 : otherwise;
    }

    std::vector<int> list(const char *text)
    {
        std::vector<int> out;
        std::stringstream s(text);
        for (std::string item; std::getline(s, item, ',');)
            out.push_back(std::atoi(item.c_str()));
        return out;
    }

    PricingSettings settings(int paths, int seed, ComputeDevice device)
    {
        PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = seed;
        s.mc_sampler = SamplerKind::Sobol;
        s.mc_device = device;
        s.mc_threads = threads();
        return s;
    }
} // namespace

int main(int argc, char **argv)
{
    const int paths = argc > 1 ? std::atoi(argv[1]) : 1 << 20;
    const int seeds = argc > 2 ? std::atoi(argv[2]) : 3;
    const std::vector<int> pilots = list(argc > 3 ? argv[3] : "20000");
    const std::vector<int> degrees = list(argc > 4 ? argv[4] : "3");
    const ComputeDevice device = argc > 5 && std::string(argv[5]) == "cpu" ? ComputeDevice::Cpu : ComputeDevice::Gpu;
    const bool pde = argc <= 6 || std::atoi(argv[6]) != 0;
    const std::string s_only = "spot() / 688.57";
    // argv[7]: the regressors of the second rule (default "spot() / 688.57, sqrt(vol())").
    const std::string with_vol = argc > 7 ? std::string(argv[7]) : s_only + ", sqrt(vol())";

    const auto reference = [&](const std::string &tenor, int nx, int nv, int nt)
    {
        PdeStochVolInput in;
        const scripting::ScriptModelSpec spec = heston();
        const HestonParams h = spec.heston;
        in.lev_K_grid = spec.K_grid, in.lev_T_grid = spec.T_grid, in.leverage_flat = spec.leverage_flat;
        in.v0 = h.v0, in.kappa = h.kappa, in.theta = h.theta, in.xi = h.xi, in.rho = h.rho;
        in.x_steps = nx, in.v_steps = nv, in.t_steps = nt;
        in.product.spot = kSpot, in.product.strike = strike();
        in.product.rate = kRate, in.product.dividend = kDividend;
        in.product.is_call = false;
        in.product.compute_greeks = false;
        const ScriptedProduct<Real> product(put(tenor, s_only), ctx());
        in.product.maturity = product.timeline().back();
        if (!tenor.empty())
        {
            in.product.exercise = "bermudan";
            in.product.exercise_dates.assign(product.timeline().begin(), product.timeline().end() - 1);
        }
        return price_pde_stoch_vol(in).npv;
    };
    // The page steps on its forward curve; the flat rates here leave the
    // European at 44.7198 (Heston's characteristic function), the check of
    // both the PDE and the simulation.
    if (pde)
    {
        // QM_LSM_PDE_SCALE (default 1): the grid's sizes times this, to read the
        // PDE's own convergence.
        const char *scale_env = std::getenv("QM_LSM_PDE_SCALE");
        const double scale = scale_env ? std::atof(scale_env) : 1.0;
        const int nx = static_cast<int>(400 * scale), nv = static_cast<int>(200 * scale),
                  nt = static_cast<int>(400 * scale);
        const double eu = reference("", nx, nv, nt);
        std::printf("PDE %dx%dx%d: European %.4f", nx, nv, nt, eu);
        for (const char *tenor : {"1W", "1D"})
        {
            const double v = reference(tenor, nx, nv, nt);
            std::printf(", %s %.4f (premium %.4f)", tenor, v, v - eu);
        }
        std::printf("\n");
        std::fflush(stdout);
    }

    ThreadPool pool;
    // QM_LSM_DUAL="outer,inner[,threads]": instead of the table, Andersen &
    // Broadie's dual bound of the `vol()` rule (degree degrees[0], pilot
    // pilots[0], seed 1) on each tenor, against the PDE above (issue #782).
    if (const char *dual = std::getenv("QM_LSM_DUAL"))
    {
        const std::vector<int> d = list(dual);
        const int threads = d.size() > 2 ? d[2] : 8;
        pool.start(static_cast<std::size_t>(threads));
        std::printf("%-6s %10s %8s %10s %8s %10s %8s %8s\n", "dates", "primal", "se", "gap", "se", "dual", "se",
                    "seconds");
        for (const char *tenor : {"1W", "1D"})
        {
            ScriptedProduct<Real> product(put(tenor, with_vol), ctx());
            auto model = scripting::make_script_model<Real>(heston());
            LsmSettings ls;
            ls.degree = degrees.front();
            ls.pilot_paths = pilots.front();
            ls.martingale_control = flag("QM_LSM_CONTROL", true);
            fit_exercise_policy(product, *model, paths, 1, ls, &pool);
            LsmDualSettings ds;
            ds.outer_paths = d.at(0);
            ds.inner_paths = d.at(1);
            const LsmDualBound b = lsm_dual_bound(product, *model, ds, 1, &pool);
            std::printf("%-6s %10.4f %8.4f %10.4f %8.4f %10.4f %8.4f %8.1f\n", tenor, b.primal, b.primal_std_error,
                        b.gap, b.gap_std_error, b.dual, b.dual_std_error, b.seconds);
            std::fflush(stdout);
        }
        return 0;
    }
    if (threads() > 1)
        pool.start(static_cast<std::size_t>(threads() - 1));
    const bool fit_only = flag("QM_LSM_FIT_ONLY"), with_groups = flag("QM_LSM_GROUPS"),
               vol_only = flag("QM_LSM_VOL_ONLY");
    std::printf("%-6s %-9s %3s %7s %4s %10s %10s %8s %8s %9s %9s\n", "dates", "rule", "deg", "pilot", "seed", "price",
                "premium", "se", "ex@mid", "fit cpu", "fit wall");
    for (int seed = 1; seed <= seeds; ++seed)
    {
        ScriptedProduct<Real> european(put("", ""), ctx());
        auto eu_model = scripting::make_script_model<Real>(heston());
        const SimulationMCResult eu = simulate_script(european, *eu_model, settings(fit_only ? 1024 : paths, seed, device), &pool);
        std::printf("European, seed %d: %.4f, se %.4f\n", seed, eu.npv(), eu.std_error());
        for (const char *tenor : {"1W", "1D"})
            for (const bool vol : {false, true})
            {
                if (!vol && vol_only)
                    continue;
                for (const int degree : degrees)
                    for (const int pilot : pilots)
                    {
                        // the spot alone, the rule before #691: one row to compare with
                        if (!vol && degree != 3 && degrees.size() > 1)
                            continue;
                        ScriptedProduct<Real> product(put(tenor, vol ? with_vol : s_only), ctx());
                        auto model = scripting::make_script_model<Real>(heston());
                        LsmSettings ls;
                        ls.degree = degree;
                        ls.pilot_paths = pilot;
                        ls.martingale_control = flag("QM_LSM_CONTROL", true);
                        const std::clock_t start = std::clock(); // CPU seconds, every thread's
                        const auto wall_start = std::chrono::steady_clock::now();
                        std::vector<scripting::ExercisePolicy> groups;
                        const LsmReport rep =
                            fit_exercise_policy(product, *model, paths, static_cast<std::uint64_t>(seed), ls, &pool,
                                                with_groups ? &groups : nullptr);
                        const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - wall_start;
                        const double pilot_cpu = static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
                        const SimulationMCResult r = simulate_script(product, *model, settings(fit_only ? 1024 : paths, seed, device), &pool);
                        double mean = 0.0, sq = 0.0;
                        const std::size_t B = std::min(r.replicates.size(), eu.replicates.size());
                        for (std::size_t b = 0; b < B; ++b)
                            mean += (r.replicates[b] - eu.replicates[b]) / static_cast<double>(B);
                        for (std::size_t b = 0; b < B; ++b)
                            sq += std::pow(r.replicates[b] - eu.replicates[b] - mean, 2);
                        const double se = B > 1 ? std::sqrt(sq / static_cast<double>(B * (B - 1))) : 0.0;
                        std::printf("%-6s %-9s %3d %7d %4d %10.4f %10.4f %8.4f %8.4f %9.2f %9.2f  %s\n", tenor,
                                    vol ? "S, vol" : "S", rep.degree, pilot, seed, r.npv(), r.npv() - eu.npv(), se,
                                    rep.dates[rep.dates.size() / 2].exercised, pilot_cpu, wall.count(), r.device.c_str());
                        std::fflush(stdout);
                    }
            }
    }
    return 0;
}
