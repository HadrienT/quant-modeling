// Rough Bergomi's page requests (issue #949): the hybrid scheme's direct sum
// on the CPU, the six exponential factors on the CPU, and their kernels
// generated from the script on the card -- price, then price and risks.
//
//     qm_gpu_rough_script_bench [paths = 50000] [repeats = 5]
//
// Sobol RQMC as the page asks. Each time is the median of `repeats` runs
// after one that compiles the kernels and warms the pools; the hybrid scheme's
// prices and the CPU's risks are one run after such a warm-up.

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace quantModeling;

namespace
{
    const ValuationContext kCtx{Date::from_iso("2026-12-04")};
    const std::map<Date, std::vector<double>> kFixings{{kCtx.valuation_date, {100.0}}};

    /// SPY on 2026-12-04, as benchmarks/gpu_rough_bergomi.cu reads it.
    template <class T>
    RoughBergomiSimModel<T> model(int terms)
    {
        RoughBergomiSimModel<T> m(T(100.0), T(0.037), T(0.011),
                                  ForwardVarianceCurve{{0.02, 0.08, 0.25, 1.0, 2.0}, {0.026, 0.031, 0.036, 0.042, 0.046}},
                                  T(1.9), T(-0.75), 0.1, 365);
        m.set_kernel_terms(terms);
        return m;
    }

    std::string phoenix(int years)
    {
        std::string dates, last;
        for (int m = 3; m <= 12 * years; m += 3)
        {
            char d[16];
            const int month = 12 + m;
            std::snprintf(d, sizeof d, "%04d-%02d-04", 2026 + (month - 1) / 12, (month - 1) % 12 + 1);
            dates += std::string(d) + " ";
            last = d;
        }
        return "2026-12-04\n    alive = 1\n" + dates +
               "\n    if spot() > 70 then pays alive * 2 endIf\n"
               "    if spot() > 100 then\n        pays alive * 100\n        alive = 0\n    endIf\n" +
               last + "\n    if spot() > 60 then pays alive * 100 else pays alive * spot() endIf\n";
    }

    template <class F>
    double median_ms(int repeats, F &&run)
    {
        std::vector<double> ms;
        for (int i = 0; i <= repeats; ++i)
        {
            const auto t0 = std::chrono::steady_clock::now();
            run();
            if (i > 0)
                ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(ms.begin(), ms.end());
        return ms[ms.size() / 2];
    }
} // namespace

int main(int argc, char **argv)
{
    const int paths = argc > 1 ? std::atoi(argv[1]) : 50000, repeats = argc > 2 ? std::atoi(argv[2]) : 5;
    const bool card = gpu::device_count() > 0;
    // The page's threads: 16 at most, the caller among them.
    const unsigned workers = std::min(16u, std::max(2u, std::thread::hardware_concurrency())) - 1;
    ThreadPool pool;
    pool.start_on_demand(workers);
    std::printf("%d Sobol paths, median of %d runs, %u CPU threads, %d card(s)\n", paths, repeats, workers + 1,
                gpu::device_count());
    const std::vector<std::pair<std::string, std::string>> scripts{
        {"vanilla 1y", "2027-12-04\n    pays max(spot() - 100, 0)\n"},
        {"vanilla 2y", "2028-12-04\n    pays max(spot() - 100, 0)\n"},
        {"digital 1y", "2027-12-04\n    pays 100 * lastStepDigital(100)\n"},
        {"phoenix 2y", phoenix(2)},
        {"phoenix 5y", phoenix(5)}};
    for (const auto &[name, source] : scripts)
    {
        const ScriptedProduct<Real> product(source, kCtx, {}, kFixings);
        const auto price = [&](const char *what, int terms, ComputeDevice device)
        {
            auto m = model<Real>(terms);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 7;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = SamplerKind::Sobol;
            s.mc_device = device;
            SimulationMCResult r;
            const double ms = median_ms(terms == 0 ? 1 : repeats, [&]
                                        { r = simulate_script(product, m, s, &pool); });
            std::printf("  %-10s price        %-13s %9.1f ms   %.5f +- %.5f\n", name.c_str(), what, ms, r.npv(),
                        r.std_error());
        };
        price("cpu hybrid", 0, ComputeDevice::Cpu);
        price("cpu factors", DeviceModel::Roughness::kFactors, ComputeDevice::Cpu);
        if (card)
            price("gpu factors", DeviceModel::Roughness::kFactors, ComputeDevice::Gpu);

        ScriptSettings smooth;
        smooth.fuzzy = name.rfind("phoenix", 0) == 0;
        const ScriptedProduct<Real> risky(source, kCtx, smooth, kFixings);
        const auto show = [&](const char *what, double ms, const AADSimulResults &r)
        {
            std::printf("  %-10s price+risks  %-13s %9.1f ms   %.5f +- %.5f, delta %.5f +- %.5f, eta %.4f, rho %.4f\n",
                        name.c_str(), what, ms, r.price, r.price_std_error, r.risks[0], r.risk_std_errors[0], r.risks[4],
                        r.risks[5]);
        };
        if (card)
        {
            auto m = model<Real>(DeviceModel::Roughness::kFactors);
            std::string why;
            std::optional<AADSimulResults> r;
            const double ms = median_ms(repeats, [&]
                                        { r = simulate_script_aad_gpu(risky, m, static_cast<std::size_t>(paths), 7, why,
                                                                      SamplerKind::Sobol); });
            if (r)
                show("gpu factors", ms, *r);
            else
                std::printf("  %-10s price+risks  gpu refused: %s\n", name.c_str(), why.c_str());
        }
        for (const int terms : {0, DeviceModel::Roughness::kFactors})
        {
            const ScriptedProduct<aad::Number> tape(source, kCtx, smooth, kFixings);
            auto m = model<aad::Number>(terms);
            AADSimulResults r;
            const double ms = median_ms(1, [&]
                                        { r = simulate_aad(tape, m, static_cast<std::size_t>(paths), 7, first_aad_payoff,
                                                           RngKind::Philox, SamplerKind::Sobol, nullptr, &pool); });
            show(terms == 0 ? "cpu hybrid" : "cpu factors", ms, r);
        }
    }
}
