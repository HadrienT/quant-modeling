// Issue #600: the /simulation page's SABR distribution, CPU against GPU.
//
// The route's work (engines/mc/sabr_path_distribution.hpp): the paths of
// SABRSimModel's exact absorbed-CEV scheme on its 1/252 steps, then the
// page's measures (quantiles, histograms, smiles, forward smile, barrier).
// Two cases: the page's defaults (T = 1, 60 dates, 10,000 paths) and the
// form's maximum (T = 5, 250 dates, 20,000 paths), on the page's default
// SABR (F = 100, alpha = 0.2, beta = 0.5, rho = -0.4, nu = 0.5, r = 5 %)
// and on BENCHOP-SLV set II (F = 0.07, alpha = 0.4, nu = 0.8, rho = -0.6),
// whose paths reach the mixture evaluation near the boundary.
//
//   qm_sabr_distribution_bench [repeats=3] [device=both|cpu|gpu]
//
// Prints the median wall time of each and the results the page shows, to
// 17 digits, so that two builds can be compared value for value.

#include "quantModeling/engines/mc/path_distribution.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#ifdef QM_BENCH_SABR_DEVICE
#include "quantModeling/engines/mc/sabr_path_distribution.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    struct Case
    {
        const char *name;
        double F, r, alpha, beta, rho, nu, T;
        std::size_t n_steps;
        long long n_paths;
    };

    DistributionSettings page_settings(const Case &c)
    {
        DistributionSettings s;
        s.n_steps = c.n_steps;
        s.n_paths = c.n_paths;
        s.n_display = 30;
        s.seed = 1;
        auto index = [&](double t)
        {
            const long i = std::lround(t / c.T * static_cast<double>(c.n_steps));
            return static_cast<std::size_t>(std::clamp<long>(i, 1, static_cast<long>(c.n_steps)));
        };
        s.smile_dates = {index(c.T / 4), index(c.T / 2), index(c.T)};
        for (int i = 0; i < 13; ++i)
            s.smile_moneyness.push_back(0.7 + 0.05 * i);
        s.forward_start = std::min(index(c.T / 2), c.n_steps - 1);
        s.barrier = 1.2;
        s.barrier_strike = 1.0;
        return s;
    }

    void print(const char *label, const PathDistribution &d)
    {
        const std::size_t n = d.time_grid.size() - 1;
        std::printf("  %s deflated_mean[T]=%.17g atm_vol[T]=%.17g q50[T]=%.17g vol_q50[T]=%.17g\n", label,
                    d.deflated_mean[n], d.atm_vol[n], d.spot_quantiles[2][n],
                    d.vol_quantiles.empty() ? 0.0 : d.vol_quantiles[2][n]);
        std::printf("  %s smile[T] p0=%.17g p6=%.17g p12=%.17g fwd p6=%.17g barrier=%.17g vanilla=%.17g\n", label,
                    d.smiles.back().prices[0], d.smiles.back().prices[6], d.smiles.back().prices[12],
                    d.forward_smile.prices[6], d.barrier_price, d.vanilla_price);
    }

    template <class F>
    double median_ms(int repeats, F &&run)
    {
        std::vector<double> ms;
        for (int k = 0; k < repeats; ++k)
        {
            const auto t0 = std::chrono::steady_clock::now();
            run();
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(ms.begin(), ms.end());
        return ms[ms.size() / 2];
    }
} // namespace

int main(int argc, char **argv)
{
    const int repeats = argc > 1 ? std::max(1, std::atoi(argv[1])) : 3;
    const std::string which = argc > 2 ? argv[2] : "both";
    const double max_dt = 1.0 / 252.0;
    const Case cases[] = {
        {"page-default", 100.0, 0.05, 0.2, 0.5, -0.4, 0.5, 1.0, 60, 10000},
        {"page-max", 100.0, 0.05, 0.2, 0.5, -0.4, 0.5, 5.0, 250, 20000},
        {"benchop-II-default", 0.07, 0.0, 0.4, 0.5, -0.6, 0.8, 1.0, 60, 10000},
        {"benchop-II-max", 0.07, 0.0, 0.4, 0.5, -0.6, 0.8, 5.0, 250, 20000},
    };
    for (const Case &c : cases)
    {
        const DistributionSettings s = page_settings(c);
        std::printf("%s (T=%g, %zu dates, %lld paths, %d repeats)\n", c.name, c.T, c.n_steps, c.n_paths, repeats);
        if (which != "gpu")
        {
            PathDistribution d;
            const double ms = median_ms(repeats, [&]
                                        {
#ifdef QM_BENCH_SABR_DEVICE
                                            d = simulate_sabr_path_distribution({c.F, c.r, c.alpha, c.beta, c.rho, c.nu, max_dt}, c.T, s,
                                                                                ComputeDevice::Cpu);
#else
                                            SABRSimModel<Real> m(c.F, c.r, c.alpha, c.beta, c.rho, c.nu, max_dt);
                                            d = simulate_path_distribution(m, c.F, c.r, c.r, c.T, s);
#endif
                                        });
            std::printf("  cpu %.1f ms\n", ms);
            print("cpu", d);
        }
#ifdef QM_BENCH_SABR_DEVICE
        if (which != "cpu")
        {
            PathDistribution d;
            const double ms = median_ms(repeats, [&]
                                        { d = simulate_sabr_path_distribution({c.F, c.r, c.alpha, c.beta, c.rho, c.nu, max_dt},
                                                                              c.T, s, ComputeDevice::Gpu); });
            std::printf("  gpu %.1f ms (%s)\n", ms, d.device.c_str());
            print("gpu", d);
        }
#endif
    }
    return 0;
}
