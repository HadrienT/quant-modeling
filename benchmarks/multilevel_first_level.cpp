// Issue #950: the steps a year of level 0 of the page's multilevel QMC run
// under local vol -- 252 today (DEFAULT_STEPS_PER_YEAR, chosen for the plain
// run, WP 26 §9.3) against 52 and 12 -- at the page's rule: 0.2 % of the
// price (half the mean square for the variance, half for the bias), 32
// replicates, levels 0..2 at least, Milstein on the steps that reach no date
// and log-Euler into the dates (§26.5), a step ending at every maturity of
// the Dupire grid.
//
//   qm_multilevel_first_level <fixture> <cpu|gpu> [seeds] [relative target]
//                             [reference target]
//
// fixture: benchmarks/data/slv_spy_2026-12-04.txt (benchmarks/slv_market.hpp).
// The products are the library's one-year vanilla and digital and its two-year
// phoenix, struck on the fixture's day. For each first level, `seeds` runs:
// the median time of the engine's call (the first run, which may compile a
// kernel, printed apart), the price against a reference run at 252 steps on
// another seed, the root mean square of the errors, the mean of the run's own
// standard error and bias estimate, and the levels and points of the first
// seed. On the GPU the same for the price with its risks (the page's
// "Greeks: AAD"): the spot's delta, its error, and the parallel vega.
//
// QM_BENCH_LEVELS=<finest>: instead of the runs, each first level's own
// levels 0..finest at 1024 points a replicate: what the corrections are, and so the bias a run that
// stops at level L leaves.
//
// QM_BENCH_ONLY: a substring of the products' names. One card on the GPU;
// at most 4 threads on the CPU. Results: WP 41 section 2, "A coarser level 0".

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include "slv_market.hpp"

namespace qm = quantModeling;

namespace
{
    using Clock = std::chrono::steady_clock;

    double seconds_since(Clock::time_point t0)
    {
        return std::chrono::duration<double>(Clock::now() - t0).count();
    }

    double median(std::vector<double> x)
    {
        std::sort(x.begin(), x.end());
        const std::size_t n = x.size();
        return n % 2 == 1 ? x[n / 2] : 0.5 * (x[n / 2 - 1] + x[n / 2]);
    }

    double mean(const std::vector<double> &x)
    {
        double s = 0.0;
        for (const double v : x)
            s += v;
        return s / static_cast<double>(x.size());
    }

    /// Root mean square of x - centre.
    double rms(const std::vector<double> &x, double centre)
    {
        double s = 0.0;
        for (const double v : x)
            s += (v - centre) * (v - centre);
        return std::sqrt(s / static_cast<double>(x.size()));
    }

    struct Case
    {
        const char *name;
        const char *script;
    };

    // api/app/product_library's scripts at their default terms, struck on
    // 2026-12-04, the fixture's day.
    constexpr Case kCases[] = {
        {"vanilla 1y ATM", "2026-12-04\n    s0 = spot()\n2027-12-03\n    pays max(spot() - s0, 0)\n"},
        {"digital 1y ATM, lastStepDigital",
         "2026-12-04\n    s0 = spot()\n2027-12-03\n    pays 100 * lastStepDigital(s0)\n"},
        {"phoenix 2y, semi-annual",
         "2026-12-04\n    notional = 1000\n    coupon = 0.05\n    s0 = spot()\n    miss = 0\n"
         "2027-06-04  2027-12-03  2028-06-05\n"
         "    knockOutAbove(s0, notional * (1 + coupon * (miss + 1)))\n"
         "    if spot() >= 0.7 * s0 then\n        pays notional * coupon * (miss + 1)\n        miss = 0\n"
         "    else\n        miss = miss + 1\n    endIf\n"
         "2028-12-04\n"
         "    pays notional * (1 + coupon * (miss + 1)) * lastStepDigital(0.7 * s0)"
         " + notional * (lastStepDigital(0.6 * s0) - lastStepDigital(0.7 * s0))"
         " + notional / s0 * (0.6 * s0 * (1 - lastStepDigital(0.6 * s0)) - lastStepPut(0.6 * s0))\n"},
    };

    qm::scripting::ScriptModelSpec local_vol(const qm_bench::Market &m, int steps_per_year)
    {
        qm::scripting::ScriptModelSpec s;
        s.model = "local_vol";
        s.spot = m.spot;
        s.rate = m.rate;
        s.dividend = m.dividend;
        s.forward_curve = m.curve;
        s.K_grid = m.K_grid;
        s.T_grid = m.T_grid;
        s.sigma_loc_flat = m.sigma_loc;
        s.max_dt = 1.0 / steps_per_year;
        s.milstein_before_dates = true;
        return s;
    }

    /// What one configuration's runs over the seeds gave.
    struct Runs
    {
        std::vector<double> secs, price, std_error, bias, delta, delta_error, vega;
        double first = 0.0; ///< the run before the timed ones
        std::string diagnostics;
    };

    void print_price(const char *what, int steps, const Runs &r, double reference)
    {
        std::printf("  %-6s level 0 at %3d steps/y  %7.1f ms (first %7.1f)  price %.4f  rms error %.3f %%  "
                    "std error %.3f %%  bias est. %.3f %%\n",
                    what, steps, 1e3 * median(r.secs), 1e3 * r.first, mean(r.price),
                    100.0 * rms(r.price, reference) / std::fabs(reference),
                    100.0 * mean(r.std_error) / std::fabs(reference), 100.0 * mean(r.bias) / std::fabs(reference));
    }

    /// The levels of one first level at fixed points: E[P_0], then each
    /// correction with its standard error, and the running sum.
    void print_levels(const qm::ScriptedProduct<qm::Real> &product, const qm::ISimulationModel<qm::Real> &model,
                      int steps, int finest, bool gpu)
    {
        qm::MlqmcSettings s;
        s.seed = 7;
        const std::vector<qm::QmcLevelStats> levels = qm::mlqmc_fixed_levels(product, model, finest, 1024, s, gpu);
        std::printf("  level 0 at %3d steps/y (%.0f steps a path)\n", steps, levels.front().cost);
        double sum = 0.0;
        for (std::size_t l = 0; l < levels.size(); ++l)
        {
            sum += levels[l].mean;
            std::printf("    level %zu  %+.4f +- %.4f   sum %.4f\n", l, levels[l].mean,
                        std::sqrt(levels[l].estimator_variance), sum);
        }
        std::fflush(stdout);
    }

    /// The part of the diagnostics that says what ran: levels and points.
    std::string levels_of(const std::string &diagnostics)
    {
        const std::size_t from = diagnostics.find("levels 0.."), to = diagnostics.find("; target");
        return from == std::string::npos ? diagnostics : diagnostics.substr(from, to - from);
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <fixture> <cpu|gpu> [seeds] [relative target] [reference target]\n", argv[0]);
        return 2;
    }
    const bool gpu = std::string(argv[2]) == "gpu";
    const int seeds = argc > 3 ? std::atoi(argv[3]) : 8;
    const double target = argc > 4 ? std::atof(argv[4]) : 2e-3;
    const double reference_target = argc > 5 ? std::atof(argv[5]) : target / 10.0;
    if (gpu && qm::gpu::device_count() == 0)
    {
        std::fprintf(stderr, "no CUDA device\n");
        return 1;
    }
    const qm_bench::Market market = qm_bench::read_fixture(argv[1]);
    const qm::ValuationContext ctx{qm::Date::from_iso("2026-12-04")};
    qm::ThreadPool pool;
    if (!gpu)
        pool.start_on_demand(3);
    const char *only = std::getenv("QM_BENCH_ONLY"), *levels = std::getenv("QM_BENCH_LEVELS");

    qm::PricingSettings settings;
    settings.mc_device = gpu ? qm::ComputeDevice::Gpu : qm::ComputeDevice::Cpu;
    settings.mc_gpus = 1;
    settings.mc_mlmc_eps = 1e-5 * market.spot;
    const auto price = [&](const qm::ScriptedProduct<qm::Real> &product, int steps, double rel, int seed)
    {
        settings.mc_mlmc_rel_eps = rel;
        settings.mc_seed = seed;
        const auto model = qm::scripting::make_script_model<qm::Real>(local_vol(market, steps));
        return qm::simulate_script(product, *model, settings, gpu ? nullptr : &pool);
    };

    std::printf("%s, multilevel QMC on the %s, target %.3f %% of the price, %d seeds\n", market.name.c_str(),
                gpu ? "GPU (one card)" : "CPU (4 threads)", 100.0 * target, seeds);
    for (const Case &c : kCases)
    {
        if (only && std::string(c.name).find(only) == std::string::npos)
            continue;
        qm::ScriptSettings script_settings;
        script_settings.terms_as_parameters = true; // as the page prices its library products
        const qm::ScriptedProduct<qm::Real> product(c.script, ctx, script_settings, {{ctx.valuation_date, {market.spot}}});
        if (levels != nullptr)
        {
            std::printf("\n%s\n", c.name);
            for (const int steps : {252, 52, 12})
            {
                const auto model = qm::scripting::make_script_model<qm::Real>(local_vol(market, steps));
                print_levels(product, *model, steps, std::atoi(levels), gpu);
            }
            continue;
        }
        const qm::SimulationMCResult ref = price(product, 252, reference_target, 1000);
        const double reference = ref.npv();
        std::printf("\n%s\n  reference %.5f +- %.5f, bias %.5f (%s)\n", c.name, reference, ref.std_error(),
                    ref.discretisation_bias.value_or(0.0), levels_of(ref.diagnostics).c_str());
        std::fflush(stdout);
        for (const int steps : {252, 52, 12})
        {
            Runs r;
            for (int seed = 0; seed <= seeds; ++seed)
            {
                const auto t0 = Clock::now();
                const qm::SimulationMCResult x = price(product, steps, target, std::max(seed, 1));
                const double secs = seconds_since(t0);
                if (seed == 0) // the run that may compile
                {
                    r.first = secs;
                    r.diagnostics = levels_of(x.diagnostics);
                    continue;
                }
                r.secs.push_back(secs);
                r.price.push_back(x.npv());
                r.std_error.push_back(x.std_error());
                r.bias.push_back(x.discretisation_bias.value_or(0.0));
            }
            print_price("price", steps, r, reference);
            std::printf("         %s\n", r.diagnostics.c_str());
            std::fflush(stdout);
        }
        if (!gpu)
            continue;
        for (const int steps : {252, 52, 12})
        {
            Runs r;
            std::string why;
            for (int seed = 0; seed <= seeds; ++seed)
            {
                const auto t0 = Clock::now();
                const auto model = qm::scripting::make_script_model<qm::Real>(local_vol(market, steps));
                const auto x = qm::simulate_script_aad_mlqmc_gpu(product, *model, settings.mc_mlmc_eps, target,
                                                                 static_cast<std::uint64_t>(std::max(seed, 1)), why, 1);
                const double secs = seconds_since(t0);
                if (!x)
                    break;
                if (seed == 0)
                {
                    r.first = secs;
                    continue;
                }
                r.secs.push_back(secs);
                r.price.push_back(x->price);
                r.std_error.push_back(x->price_std_error);
                r.bias.push_back(x->discretisation_bias.value_or(0.0));
                double vega = 0.0;
                for (std::size_t p = 0; p < x->risks.size(); ++p)
                    if (x->risk_labels[p].rfind("lvol", 0) == 0)
                        vega += x->risks[p];
                    else if (x->risk_labels[p] == "spot")
                    {
                        r.delta.push_back(x->risks[p]);
                        r.delta_error.push_back(x->risk_std_errors[p]);
                    }
                r.vega.push_back(vega);
            }
            if (r.delta.empty())
            {
                std::printf("  risks: not run (%s)\n", why.c_str());
                break;
            }
            print_price("risks", steps, r, reference);
            std::printf("         delta %.5f, spread %.5f, own error %.5f; parallel vega %.3f, spread %.3f\n",
                        mean(r.delta), rms(r.delta, mean(r.delta)), mean(r.delta_error), mean(r.vega),
                        rms(r.vega, mean(r.vega)));
            std::fflush(stdout);
        }
    }
    return 0;
}
