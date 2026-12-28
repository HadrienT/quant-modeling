// Heston-Hull-White on the CPU and on the card (issue #751): a European and
// an Asian call and an American put, at one and five years, the same Sobol
// paths on both. The American's exercise rule is fitted on the CPU whatever
// prices it, so its time is given apart.
//
//     build-cuda/qm_heston_hull_white_gpu_bench [paths=50000] [steps/yr=52]
//         [CPU threads=2] [repeats=5]
//
// Pin it to as many cores as threads. A line per product: the median time of
// `repeats` runs after a first one, which compiles or reads the kernel and is
// given for the card; the prices, which must agree to 1e-12.

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    template <class F>
    double ms(F &&f)
    {
        const auto t0 = std::chrono::steady_clock::now();
        f();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    double median(std::vector<double> v)
    {
        std::sort(v.begin(), v.end());
        return v[v.size() / 2];
    }

    const Date kToday = Date::from_iso("2024-06-03");

    /// Every `every` days up to `years`.
    std::string dates(int every, int years)
    {
        std::string out;
        for (int d = every; d <= 365 * years; d += every)
            out += (kToday + d).to_iso() + " ";
        return out;
    }
} // namespace

int main(int argc, char **argv)
{
    const int paths = argc > 1 ? std::atoi(argv[1]) : 50000;
    const int steps = argc > 2 ? std::atoi(argv[2]) : 52;
    const int threads = argc > 3 ? std::atoi(argv[3]) : 2;
    const int repeats = argc > 4 ? std::atoi(argv[4]) : 5;
    const bool card = gpu::device_count() > 0;

    scripting::ScriptModelSpec spec;
    spec.model = "heston_hull_white";
    spec.spot = 100.0;
    spec.dividend = 0.012;
    spec.heston = HestonParams{0.03, 2.0, 0.05, 1.2, -0.75}; // an equity index's fit: Feller violated
    spec.hw_mean_reversion = 0.05;
    spec.hw_sigma = 0.01;
    spec.hw_rho = 0.2;
    spec.hw_rho_variance = -0.1;
    for (const double t : {0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0})
    {
        spec.curve_times.push_back(t);
        spec.curve_dfs.push_back(std::exp(-(0.04 - 0.0005 * t) * t));
    }
    spec.max_dt = 1.0 / steps;

    ThreadPool pool;
    pool.start(static_cast<std::size_t>(threads - 1));
    std::printf("%d paths, %d steps a year, %d CPU threads\n", paths, steps, threads);
    std::printf("%-18s %10s %10s %10s %12s %14s %14s\n", "product", "rule (ms)", "CPU (ms)", "GPU (ms)",
                "GPU 1st (ms)", "CPU price", "GPU price");
    for (const int years : {1, 5})
    {
        const std::string last = (kToday + 365 * years).to_iso();
        const std::vector<std::pair<std::string, std::string>> scripts{
            {"European call", last + "\n    pays max(spot() - 100, 0)\n"},
            {"Asian call", dates(30, years) + "\n    s = s + spot()\n    n = n + 1\n" + last +
                               "\n    pays max(s / n - 100, 0)\n"},
            {"American put", dates(7, years) +
                                 "\n    if spot() < 100 and exercise(spot() / 100, vol()) then\n"
                                 "        pays 100 - spot()\n    endIf\n"}};
        for (const auto &[name, script] : scripts)
        {
            ScriptedProduct<Real> product(script, ValuationContext{kToday});
            const auto model = scripting::make_script_model<Real>(spec);
            double rule = 0.0;
            if (product.has_exercise())
                rule = ms([&]
                          { fit_exercise_policy(product, *model, 50000, 7, {}, &pool); });
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 1;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = SamplerKind::Sobol;
            double price[2] = {}, time[2] = {}, first = 0.0;
            for (const int d : {0, 1})
            {
                if (d == 1 && !card)
                    break;
                s.mc_device = d == 0 ? ComputeDevice::Cpu : ComputeDevice::Gpu;
                const auto run = [&]
                { price[d] = simulate_script(product, *model, s, &pool).npv(); };
                const double t1 = ms(run);
                if (d == 1)
                    first = t1;
                std::vector<double> times;
                for (int i = 0; i < repeats; ++i)
                    times.push_back(ms(run));
                time[d] = median(times);
            }
            std::printf("%-14s %d y %10.0f %10.1f %10.1f %12.1f %14.10f %14.10f\n", name.c_str(), years, rule, time[0],
                        time[1], first, price[0], price[1]);
            std::fflush(stdout);
        }
    }
    return 0;
}
