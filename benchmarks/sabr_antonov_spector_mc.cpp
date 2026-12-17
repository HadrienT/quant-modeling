// Issue #632 item 2: Antonov & Spector 2012's Monte Carlo tables (section 7,
// tables 1-18: F0 = 1, alpha0 = 0.25, nu = 0.3, K = 0.4, 1.0, 1.6) against
// our own Monte Carlo with enough paths to resolve a few bp of vol, and the
// 2D PDE (sabr_pde_2d_prices) on its default grid and a finer one. The
// paper states no error for its Monte Carlo; tests/testSABRLiterature.cpp
// (SABRPde2D.MatchesAntonovSpectorMonteCarloTables*) holds the PDE to it
// within 10 bp. This settles whose the residuals are.
//
// Our Monte Carlo is SABRSimModel's scheme on the GPU (gpu/sabr.hpp, issue
// #600): the vol's exact lognormal step, the forward by the exact absorbed
// squared-Bessel transition given the vol path, the correlation shift
// split around it (issue #601). Its bias is second order in the step
// (+1.6e-6 at 1/50 on BENCHOP-SLV set II at 10 years); the run at half the
// steps per year measures it here. The paths are drawn in batches of
// `batch` paths on consecutive seeds, so the batches are independent.
//
// Before the tables, two rows at rho = 0, where Antonov-Spector's formula
// is exact (tests/support/sabr_oracle.hpp): the Monte Carlo must meet it
// within its own error.
//
//   qm_sabr_antonov_spector_mc_bench [paths per table=1e7] [T=20|10|0 for both]
//                                    [steps per year=50] [batch=2e6] [device=0]
//                                    [first seed=1] [tables, e.g. 10,11,12: all]
//
// The same seeds serve every table, so the tables' Monte Carlo errors are
// correlated; another first seed gives an independent run.

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/sabr.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/sabr_pde_2d.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#include "support/sabr_oracle.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    struct Table
    {
        int table;
        double beta, rho, T;
        double mc[3]; // Antonov-Spector's Monte Carlo, implied vol in %
    };

    // tests/testSABRLiterature.cpp's kAntonovSpector (the same values).
    const Table kTables[] = {
        {1, 0.3, -0.8, 10, {38.14, 23.04, 15.33}},
        {2, 0.6, -0.8, 10, {34.63, 22.29, 16.07}},
        {3, 0.9, -0.8, 10, {30.98, 21.6, 16.84}},
        {4, 0.3, -0.5, 10, {37.48, 24.08, 18.8}},
        {5, 0.6, -0.5, 10, {34.24, 23.61, 19.73}},
        {6, 0.9, -0.5, 10, {30.81, 23.13, 20.68}},
        {7, 0.3, -0.2, 10, {36.62, 25.02, 21.49}},
        {8, 0.6, -0.2, 10, {33.6, 24.84, 22.73}},
        {9, 0.9, -0.2, 10, {30.39, 24.63, 24.01}},
        {10, 0.3, -0.8, 20, {32.13, 20.37, 13.92}},
        {11, 0.6, -0.8, 20, {29.58, 19.58, 14.33}},
        {12, 0.9, -0.8, 20, {26.59, 18.8, 14.77}},
        {13, 0.3, -0.5, 20, {31.92, 21.52, 17.15}},
        {14, 0.6, -0.5, 20, {29.72, 21.15, 17.88}},
        {15, 0.9, -0.5, 20, {27.04, 20.67, 18.58}},
        {16, 0.3, -0.2, 20, {31.68, 22.68, 19.78}},
        {17, 0.6, -0.2, 20, {29.76, 22.74, 20.96}},
        {18, 0.9, -0.2, 20, {27.39, 22.66, 22.12}},
    };
    const double kStrikes[3] = {0.4, 1.0, 1.6};
    constexpr double kF0 = 1.0, kAlpha = 0.25, kNu = 0.3;

    struct Mc
    {
        double price[3], se[3], plain_z[3], fwd_mean, fwd_se, absorbed, seconds;
    };

    /// Calls on the terminal forward through the put and the parity C = P +
    /// F0 - K: the model's forward is a martingale (absorbed at 0), and the
    /// put's payoff is bounded by K, while the call's variance at beta =
    /// 0.9, T = 20 is so large that 2e6 paths left 60 bp of vol of standard
    /// error at K = 0.4 (the put: a few bp). The parity uses E[F_T] = F0,
    /// which the scheme meets up to its own bias (issue #601: second order
    /// in the step); the run at another step measures what is left. The
    /// plain call estimator's distance to the parity one is printed too
    /// (in its own standard errors).
    Mc run_mc(double beta, double rho, double T, double steps_per_year, unsigned long long paths,
              unsigned long long batch, int device, unsigned long long seed0)
    {
        const TimeLine dates{T};
        SABRSimModel<Real> m(kF0, 0.0, kAlpha, beta, rho, kNu, 1.0 / steps_per_year);
        m.init(dates, std::vector<SampleDef>(1));
        gpu::SabrPathRequest req;
        req.f0 = kF0;
        req.alpha0 = kAlpha;
        req.beta = beta;
        req.rho = rho;
        req.nu = kNu;
        req.times.assign(m.sim_timeline().begin(), m.sim_timeline().end());
        for (std::ptrdiff_t e : event_index_of_step(m.sim_timeline(), canonical_timeline(dates)))
            req.event_of_step.push_back(static_cast<int>(e));
        req.n_events = 1;
        req.inst_vol = false;
        req.device = device;
        double sx[3] = {}, sxx[3] = {}, sc[3] = {}, scc[3] = {}, sf = 0.0, sff = 0.0, s0 = 0.0;
        const auto t0 = std::chrono::steady_clock::now();
        unsigned long long done = 0;
        for (unsigned long long seed = seed0; done < paths; ++seed)
        {
            req.n_paths = std::min(batch, paths - done);
            req.seed = seed;
            const gpu::SabrPaths p = gpu::simulate_sabr_paths(req);
            for (unsigned long long i = 0; i < req.n_paths; ++i)
            {
                const double F = p.forward[i];
                sf += F - kF0;
                sff += (F - kF0) * (F - kF0);
                s0 += F > 0.0 ? 0.0 : 1.0;
                for (int k = 0; k < 3; ++k)
                {
                    const double x = std::max(kStrikes[k] - F, 0.0), c = std::max(F - kStrikes[k], 0.0);
                    sx[k] += x;
                    sxx[k] += x * x;
                    sc[k] += c;
                    scc[k] += c * c;
                }
            }
            done += req.n_paths;
        }
        Mc r{};
        r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double n = static_cast<double>(paths);
        for (int k = 0; k < 3; ++k)
        {
            const double put = sx[k] / n, call = sc[k] / n;
            r.price[k] = put + kF0 - kStrikes[k];
            r.se[k] = std::sqrt(std::max(sxx[k] / n - put * put, 0.0) / (n - 1.0));
            r.plain_z[k] = (call - r.price[k]) / std::sqrt(std::max(scc[k] / n - call * call, 0.0) / (n - 1.0));
        }
        r.fwd_mean = kF0 + sf / n;
        r.absorbed = s0 / n;
        r.fwd_se = std::sqrt(std::max(sff / n - (sf / n) * (sf / n), 0.0) / (n - 1.0));
        return r;
    }

    double vol_pct(double price, double K, double T)
    {
        return 100.0 * black76_implied_vol(price, kF0, K, T, 1.0);
    }

    /// The vol's standard error from the price's, through the Black vega.
    double vol_se_bp(double price, double se, double K, double T)
    {
        const double v = black76_implied_vol(price, kF0, K, T, 1.0);
        const double d1 = (std::log(kF0 / K) + 0.5 * v * v * T) / (v * std::sqrt(T));
        const double vega = kF0 * std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * M_PI) * std::sqrt(T);
        return 1e4 * se / vega;
    }
} // namespace

int main(int argc, char **argv)
{
    const unsigned long long paths = argc > 1 ? static_cast<unsigned long long>(std::atof(argv[1])) : 10000000ULL;
    const double only_T = argc > 2 ? std::atof(argv[2]) : 20.0;
    const double spy = argc > 3 ? std::atof(argv[3]) : 50.0;
    const unsigned long long batch = argc > 4 ? static_cast<unsigned long long>(std::atof(argv[4])) : 2000000ULL;
    const int device = argc > 5 ? std::atoi(argv[5]) : 0;
    const unsigned long long seed0 = argc > 6 ? std::strtoull(argv[6], nullptr, 10) : 1ULL;
    const std::string only_tables = argc > 7 ? std::string(",") + argv[7] + "," : std::string();
    if (gpu::device_count() == 0)
    {
        std::fprintf(stderr, "no CUDA device\n");
        return 1;
    }
    std::printf("paths=%llu steps/year=%g batch=%llu device=%d first seed=%llu\n", paths, spy, batch, device, seed0);
    SABRPDE2DSettings fine;
    fine.x_intervals = 600;
    fine.y_intervals = 240;
    fine.time_steps = 160;

    // rho = 0: the exact price checks the Monte Carlo itself.
    std::printf("\n# rho = 0, exact (Antonov-Spector eq. 2.15) against MC and PDE, vol in %%; z = (MC - exact) / se\n");
    std::printf("%5s %4s %4s %10s %10s %7s %6s %10s %10s\n", "beta", "T", "K", "exact", "MC", "se_bp", "z", "PDE",
                "PDE_fine");
    for (const double beta : {0.3, 0.9})
    {
        if (!only_tables.empty())
            break;
        const double T = only_T > 0.0 ? only_T : 20.0;
        const Mc mc = run_mc(beta, 0.0, T, spy, paths, batch, device, seed0);
        const SABRParams p{kAlpha, beta, 0.0, kNu};
        const std::vector<double> ks(kStrikes, kStrikes + 3);
        const auto pde = sabr_pde_2d_prices(kF0, T, p, ks);
        const auto pdef = sabr_pde_2d_prices(kF0, T, p, ks, fine);
        for (int k = 0; k < 3; ++k)
        {
            const double ex = test_support::sabr_zero_correlation_call(kF0, kStrikes[k], T, kAlpha, beta, kNu);
            std::printf("%5.1f %4.0f %4.1f %10.4f %10.4f %7.2f %6.2f %10.4f %10.4f\n", beta, T, kStrikes[k],
                        vol_pct(ex, kStrikes[k], T), vol_pct(mc.price[k], kStrikes[k], T),
                        vol_se_bp(mc.price[k], mc.se[k], kStrikes[k], T), (mc.price[k] - ex) / mc.se[k],
                        vol_pct(pde.call_prices[k], kStrikes[k], T), vol_pct(pdef.call_prices[k], kStrikes[k], T));
        }
        std::printf("      E[F_T] - F0 = %.3e (se %.1e), plain call - parity: %.2f %.2f %.2f se, %.1f s\n",
                    mc.fwd_mean - kF0, mc.fwd_se, mc.plain_z[0], mc.plain_z[1], mc.plain_z[2], mc.seconds);
    }

    std::printf("\n# Antonov-Spector tables, vol in %%; differences in bp of vol against our MC\n");
    std::printf("%3s %4s %5s %3s %4s %8s %8s %6s %8s %8s %7s %7s %7s\n", "tab", "beta", "rho", "T", "K", "AS_MC",
                "our_MC", "se_bp", "PDE", "PDE_fine", "AS-MC", "PDE-MC", "fine-MC");
    for (const Table &t : kTables)
    {
        if (only_T > 0.0 && t.T != only_T)
            continue;
        if (!only_tables.empty() && only_tables.find("," + std::to_string(t.table) + ",") == std::string::npos)
            continue;
        const Mc mc = run_mc(t.beta, t.rho, t.T, spy, paths, batch, device, seed0);
        const SABRParams p{kAlpha, t.beta, t.rho, kNu};
        const std::vector<double> ks(kStrikes, kStrikes + 3);
        const auto pde = sabr_pde_2d_prices(kF0, t.T, p, ks);
        const auto pdef = sabr_pde_2d_prices(kF0, t.T, p, ks, fine);
        for (int k = 0; k < 3; ++k)
        {
            const double v = vol_pct(mc.price[k], kStrikes[k], t.T);
            const double vp = vol_pct(pde.call_prices[k], kStrikes[k], t.T);
            const double vf = vol_pct(pdef.call_prices[k], kStrikes[k], t.T);
            std::printf("%3d %4.1f %5.1f %3.0f %4.1f %8.2f %8.4f %6.2f %8.4f %8.4f %7.1f %7.1f %7.1f\n", t.table, t.beta,
                        t.rho, t.T, kStrikes[k], t.mc[k], v, vol_se_bp(mc.price[k], mc.se[k], kStrikes[k], t.T), vp,
                        vf, 100.0 * (t.mc[k] - v), 100.0 * (vp - v), 100.0 * (vf - v));
        }
        std::printf("    E[F_T] - F0 = %.3e (se %.1e), P(F_T = 0) = %.5f, plain call - parity: %.2f %.2f %.2f se, MC "
                    "%.1f s\n",
                    mc.fwd_mean - kF0, mc.fwd_se, mc.absorbed, mc.plain_z[0], mc.plain_z[1], mc.plain_z[2], mc.seconds);
        std::fflush(stdout);
    }
    return 0;
}
