#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "../support/cpu_gpu_tolerance.hpp"
#include "../support/sabr_oracle.hpp"
#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/engines/mc/sabr_path_distribution.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/sabr.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#include "quantModeling/utils/rng.hpp"

// Issue #600: SABR's exact absorbed-CEV scheme on the GPU (gpu/sabr.hpp),
// the CPU model (SABRSimModel, PR #597) its oracle. Three levels:
//  - fed the same draws, the GPU follows the CPU model's paths, to the
//    library's CPU/GPU tolerance (tests/support/cpu_gpu_tolerance.hpp);
//  - the /simulation route (simulate_sabr_path_distribution) gives the CPU's
//    numbers on the GPU;
//  - the GPU's prices meet the literature tests/testSABRLiterature.cpp holds
//    the CPU to: BENCHOP-SLV sets I and II, and Antonov-Spector's exact
//    price at rho = 0, here with far more paths, so tighter bounds.

namespace quantModeling
{
    namespace
    {
        using test_support::price_tolerance;
        using test_support::sabr_zero_correlation_call;

        struct Params
        {
            const char *name;
            double F0, alpha, beta, rho, nu, T;
        };

        // BENCHOP-SLV (tests/testSABRLiterature.cpp), the page's default, and
        // the scheme's edges: beta = 0 (absorbed Bachelier), beta = 1
        // (lognormal given the vol), |rho| = 1 (no orthogonal noise), nu = 0.
        const Params kSetI{"benchop-I", 0.5, 0.5, 0.5, 0.0, 0.4, 2.0};
        const Params kSetII{"benchop-II", 0.07, 0.4, 0.5, -0.6, 0.8, 10.0};
        const Params kPage{"page", 100.0, 0.2, 0.5, -0.4, 0.5, 1.0};
        const Params kEdges[] = {
            {"beta0", 0.05, 0.03, 0.0, 0.3, 0.6, 3.0},
            {"beta1", 1.0, 0.3, 1.0, -0.5, 0.7, 2.0},
            {"rho-1", 0.5, 0.5, 0.5, -1.0, 0.4, 2.0},
            {"nu0", 0.5, 0.5, 0.7, 0.2, 0.0, 2.0},
        };

        /// The model's step grid and its event indices for these dates.
        struct Grid
        {
            std::vector<Time> times;
            std::vector<int> events;
            std::size_t sim_dim = 0;
        };

        Grid grid_of(const SABRSimModel<Real> &m, const TimeLine &dates)
        {
            Grid g;
            g.times.assign(m.sim_timeline().begin(), m.sim_timeline().end());
            for (std::ptrdiff_t e : event_index_of_step(m.sim_timeline(), canonical_timeline(dates)))
                g.events.push_back(static_cast<int>(e));
            g.sim_dim = m.sim_dim();
            return g;
        }

        gpu::SabrPathRequest request_of(const Params &p, const Grid &g, std::size_t n_events, uint64_t n_paths,
                                        uint64_t seed)
        {
            gpu::SabrPathRequest req;
            req.f0 = p.F0;
            req.alpha0 = p.alpha;
            req.beta = p.beta;
            req.rho = p.rho;
            req.nu = p.nu;
            req.times = g.times;
            req.event_of_step = g.events;
            req.n_events = static_cast<int>(n_events);
            req.n_paths = n_paths;
            req.seed = seed;
            return req;
        }

        class GpuSabrTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };

        /// Every path's forward and instantaneous vol at every date, GPU
        /// against the CPU model on the same PCG32 draws.
        void expect_same_paths(const Params &p, double max_dt, uint32_t n_paths)
        {
            const TimeLine dates{p.T / 4, p.T / 2, p.T};
            std::vector<SampleDef> defline(dates.size());
            for (SampleDef &d : defline)
                d.inst_vol = true;
            SABRSimModel<Real> cpu(p.F0, 0.0, p.alpha, p.beta, p.rho, p.nu, max_dt);
            cpu.init(dates, defline);
            const Grid g = grid_of(cpu, dates);
            const uint64_t seed = 42;
            const gpu::SabrPaths gpu_paths = gpu::simulate_sabr_paths(request_of(p, g, dates.size(), n_paths, seed));

            Pcg32 rng = RngFactory(seed).make(0);
            NormalBoxMuller bm;
            std::vector<double> z(g.sim_dim);
            Scenario<Real> path;
            allocate_scenario(path, defline, 1);
            // The forward against the scale of its start: the quantile is
            // solved to rounding of max(sqrt(u), 1) in sqrt(s), so a forward
            // near its absorption at 0 is exact in absolute terms, not
            // relative ones (cev_transition.hpp, solve). The vol, which
            // alpha F^(beta - 1) blows up there, through alpha itself.
            double worst_f = 0.0, worst_alpha = 0.0;
            int absorbed = 0;
            for (uint32_t i = 0; i < n_paths; ++i)
            {
                for (double &x : z)
                    x = bm(rng);
                cpu.generate_path(z, path);
                for (std::size_t e = 0; e < dates.size(); ++e)
                {
                    const double c = path[e].spots[0], v = path[e].inst_vol;
                    const double gf = gpu_paths.forward[e * gpu_paths.stride + i], gv = gpu_paths.inst_vol[e * gpu_paths.stride + i];
                    ASSERT_NEAR(gf, c, price_tolerance(std::max(c, p.F0))) << p.name << " path " << i << " date " << e;
                    worst_f = std::max(worst_f, std::abs(gf - c) / std::max(c, p.F0));
                    if (c == 0.0 || gf == 0.0)
                    {
                        ASSERT_EQ(gf, c) << p.name << " path " << i << " date " << e << ": absorbed on one side only";
                        ASSERT_EQ(gv, 0.0);
                        ASSERT_EQ(v, 0.0);
                        absorbed += e + 1 == dates.size();
                        continue;
                    }
                    const double a_cpu = v * std::pow(c, 1.0 - p.beta), a_gpu = gv * std::pow(gf, 1.0 - p.beta);
                    ASSERT_NEAR(a_gpu, a_cpu, price_tolerance(a_cpu)) << p.name << " path " << i << " date " << e;
                    worst_alpha = std::max(worst_alpha, std::abs(a_gpu / a_cpu - 1.0));
                }
            }
            std::cout << "[measure] gpu_sabr_paths " << p.name << " worst_forward=" << worst_f
                      << " worst_alpha_rel=" << worst_alpha << " absorbed=" << absorbed << "/" << n_paths << "\n";
        }

        /// Calls on the terminal forward of n_paths GPU paths, with their
        /// standard errors. With `control`, F_T - F0 is the control variate
        /// (its coefficient estimated on the same paths, a bias of order
        /// 1/n): valid where the scheme keeps F a martingale exactly, at rho
        /// = 0 (the forward is then the absorbed CEV given the vol path).
        struct Strip
        {
            std::vector<double> price, se;
        };
        Strip gpu_calls(const Params &p, double max_dt, uint64_t n_paths, uint64_t seed,
                        const std::vector<double> &strikes, bool control)
        {
            const TimeLine dates{p.T};
            SABRSimModel<Real> m(p.F0, 0.0, p.alpha, p.beta, p.rho, p.nu, max_dt);
            m.init(dates, std::vector<SampleDef>(1));
            gpu::SabrPathRequest req = request_of(p, grid_of(m, dates), 1, n_paths, seed);
            req.inst_vol = false;
            const gpu::SabrPaths paths = gpu::simulate_sabr_paths(req);
            const std::vector<double> forward(paths.forward.begin(),
                                              paths.forward.begin() + static_cast<std::ptrdiff_t>(n_paths));
            const double n = static_cast<double>(n_paths);
            double sf = 0.0, sff = 0.0;
            for (double F : forward)
            {
                sf += F - p.F0;
                sff += (F - p.F0) * (F - p.F0);
            }
            const double mf = sf / n, vf = sff / n - mf * mf;
            Strip s;
            for (double K : strikes)
            {
                double sx = 0.0, sxx = 0.0, sxf = 0.0;
                for (double F : forward)
                {
                    const double x = std::max(F - K, 0.0);
                    sx += x;
                    sxx += x * x;
                    sxf += x * (F - p.F0);
                }
                const double mx = sx / n, vx = sxx / n - mx * mx, cxf = sxf / n - mx * mf;
                const double b = control && vf > 0.0 ? cxf / vf : 0.0;
                s.price.push_back(mx - b * mf);
                s.se.push_back(std::sqrt(std::max(vx - 2.0 * b * cxf + b * b * vf, 0.0) / (n - 1.0)));
            }
            return s;
        }

        double benchop_strike(const Params &p, int i)
        {
            return p.F0 * std::exp(0.1 * std::sqrt(p.T) * (i - 1));
        }
    } // namespace

    TEST_F(GpuSabrTest, PathsFollowTheCpuModel)
    {
        // The mixture evaluation (set II's low forward, the edges) and the
        // large-argument one (the page), absorbed paths included.
        expect_same_paths(kSetI, 1.0 / 50.0, 2048);
        expect_same_paths(kSetII, 1.0 / 50.0, 2048);
        expect_same_paths(kPage, 1.0 / 252.0, 1024);
        for (const Params &p : kEdges)
            expect_same_paths(p, 1.0 / 25.0, 1024);
    }

    TEST_F(GpuSabrTest, DistributionRouteGivesTheCpuNumbers)
    {
        // The /simulation route at the page's settings, both devices: the
        // same draws, the same step, the same host measures.
        for (const Params &p : {kPage, kSetII})
        {
            DistributionSettings s;
            s.n_steps = 24;
            s.n_paths = 4000;
            s.seed = 3;
            s.smile_dates = {6, 12, 24};
            for (int i = 0; i < 13; ++i)
                s.smile_moneyness.push_back(0.7 + 0.05 * i);
            s.forward_start = 12;
            s.barrier = 1.2;
            s.barrier_strike = 1.0;
            const SabrPathModel m{p.F0, 0.03, p.alpha, p.beta, p.rho, p.nu, 1.0 / 252.0};
            const double T = std::min(p.T, 2.0);
            const PathDistribution cpu = simulate_sabr_path_distribution(m, T, s, ComputeDevice::Cpu);
            const PathDistribution gpu = simulate_sabr_path_distribution(m, T, s, ComputeDevice::Gpu);
            EXPECT_EQ(cpu.device, "cpu");
            EXPECT_EQ(gpu.device.rfind("gpu", 0), 0u) << gpu.device;
            for (std::size_t i = 0; i < cpu.time_grid.size(); ++i)
            {
                EXPECT_NEAR(gpu.deflated_mean[i], cpu.deflated_mean[i], price_tolerance(p.F0));
                for (std::size_t q = 0; q < cpu.spot_quantiles.size(); ++q)
                {
                    EXPECT_NEAR(gpu.spot_quantiles[q][i], cpu.spot_quantiles[q][i], price_tolerance(p.F0));
                    if (i > 0) // no vol at t = 0
                    {
                        EXPECT_NEAR(gpu.vol_quantiles[q][i], cpu.vol_quantiles[q][i],
                                    price_tolerance(cpu.vol_quantiles[q][i]))
                            << p.name << " i=" << i;
                    }
                }
                if (std::isfinite(cpu.atm_vol[i]))
                {
                    EXPECT_NEAR(gpu.atm_vol[i], cpu.atm_vol[i], 1e-10 * cpu.atm_vol[i]) << p.name << " i=" << i;
                }
            }
            // An option's price against the forward's scale: (F - K)^+ keeps
            // F's absolute error, F / price times its relative one (130 for
            // the page's at-the-money call).
            for (std::size_t d = 0; d < cpu.smiles.size(); ++d)
                for (std::size_t j = 0; j < cpu.smiles[d].prices.size(); ++j)
                    EXPECT_NEAR(gpu.smiles[d].prices[j], cpu.smiles[d].prices[j], price_tolerance(p.F0))
                        << p.name << " d=" << d << " j=" << j;
            EXPECT_NEAR(gpu.barrier_price, cpu.barrier_price, price_tolerance(p.F0));
            EXPECT_NEAR(gpu.vanilla_price, cpu.vanilla_price, price_tolerance(p.F0));
            for (std::size_t p_ = 0; p_ < cpu.paths.size(); ++p_)
                for (std::size_t i = 0; i < cpu.paths[p_].size(); ++i)
                    EXPECT_NEAR(gpu.paths[p_][i], cpu.paths[p_][i], price_tolerance(p.F0));
        }
    }

    TEST_F(GpuSabrTest, AutoFallsBackOnTheCpuWhenTheCardFails)
    {
        // A card out of memory (shared with other services: #485's
        // simulation): Auto runs the CPU's oracle and says why; Gpu keeps
        // the error.
        DistributionSettings s;
        s.n_steps = 8;
        s.n_paths = 500;
        const SabrPathModel m{kSetI.F0, 0.0, kSetI.alpha, kSetI.beta, kSetI.rho, kSetI.nu, 1.0 / 50.0};
        const PathDistribution cpu = simulate_sabr_path_distribution(m, 1.0, s, ComputeDevice::Cpu);
        gpu::simulate_out_of_memory(true);
        PathDistribution autod;
        bool gpu_threw = false;
        try
        {
            autod = simulate_sabr_path_distribution(m, 1.0, s, ComputeDevice::Auto);
            simulate_sabr_path_distribution(m, 1.0, s, ComputeDevice::Gpu);
        }
        catch (const gpu::GpuUnavailable &)
        {
            gpu_threw = true;
        }
        gpu::simulate_out_of_memory(false);
        EXPECT_TRUE(gpu_threw);
        EXPECT_EQ(autod.device, "cpu");
        EXPECT_NE(autod.device_note.find("not on the GPU"), std::string::npos) << autod.device_note;
        EXPECT_EQ(autod.spot_quantiles, cpu.spot_quantiles);
        EXPECT_EQ(autod.deflated_mean, cpu.deflated_mean);
    }

    TEST_F(GpuSabrTest, SameBitsRunAfterRun)
    {
        const TimeLine dates{kSetII.T};
        SABRSimModel<Real> m(kSetII.F0, 0.0, kSetII.alpha, kSetII.beta, kSetII.rho, kSetII.nu, 1.0 / 50.0);
        m.init(dates, std::vector<SampleDef>(1));
        const gpu::SabrPathRequest req = request_of(kSetII, grid_of(m, dates), 1, 20000, 9);
        const gpu::SabrPaths a = gpu::simulate_sabr_paths(req), b = gpu::simulate_sabr_paths(req);
        EXPECT_EQ(a.forward, b.forward);
        EXPECT_EQ(a.inst_vol, b.inst_vol);
    }

    TEST_F(GpuSabrTest, MatchesBenchopSlvSetsIAndII)
    {
        // tests/testSABRLiterature.cpp's check of the CPU, at its default
        // step 1/50. Set I (rho = 0) on 1,000,000 paths with F_T as control
        // variate: within 3 standard errors of 1.3e-4 to 1.5e-4. Set II
        // (rho = -0.6) on 4,000,000 paths, no control (F is a martingale only
        // up to the scheme's bias): within 3 standard errors of 6e-5, with no
        // allowance for a bias since the symmetric split of the correlation
        // shift (issue #601; +1.6e-6 at the money, std error 1.6e-5, on 64
        // million paths; the Lie split before it was high by +1.9e-4). This
        // seed's draw is a low one, -1.7e-4 at the money (2.7 standard
        // errors): over seeds 1 to 12 on 4,000,000 paths each, the 48
        // million paths are within +6.9e-6 (std error 1.8e-5), seed 8 the
        // lowest of the twelve (2026-12-14). Kept, not swapped for a seed
        // that passes by more.
        const double values[2][3] = {{0.221383196830866, 0.193836689413803, 0.166240814653231},
                                     {0.052450313614407, 0.046585753491306, 0.039291470612989}};
        int k = 0;
        for (const Params *p : {&kSetI, &kSetII})
        {
            const std::vector<double> K{benchop_strike(*p, 0), benchop_strike(*p, 1), benchop_strike(*p, 2)};
            const Strip s = gpu_calls(*p, 1.0 / 50.0, k == 0 ? 1000000 : 4000000, static_cast<uint64_t>(7 + k), K, k == 0);
            for (int i = 0; i < 3; ++i)
            {
                const double err = s.price[static_cast<std::size_t>(i)] - values[k][i];
                const double se = s.se[static_cast<std::size_t>(i)];
                std::cout << "[measure] gpu_benchop_" << p->name << "_" << i << std::setprecision(10)
                          << " price=" << s.price[static_cast<std::size_t>(i)] << " error=" << err << " se=" << se
                          << "\n";
                EXPECT_LT(std::abs(err), 3.0 * se) << p->name << " i=" << i;
            }
            ++k;
        }
    }

    TEST_F(GpuSabrTest, ZeroCorrelationMeetsAntonovSpector)
    {
        // At rho = 0 the scheme is exact up to the mid-point clock on int
        // alpha^2 dt (second order, some 1e-6 on set I at 1/50, issue #601;
        // testSABRLiterature.cpp): against
        // Antonov-Spector's exact price, within 3 standard errors of
        // 2,000,000 paths with F_T as control variate, on set I and on set
        // II's parameters at rho = 0 and T = 3 (the low forward: paths
        // through the mixture evaluation and absorbed). Standard errors 8.5e-5 to 1.1e-4 (set I) and
        // 1.7e-5 to 2.4e-5 (set II); measured errors within 0.3 of them,
        // 2026-12-13.
        int seed = 21;
        for (Params p : {kSetI, kSetII})
        {
            p.rho = 0.0;
            p.T = std::min(p.T, 3.0);
            const std::vector<double> K{0.8 * p.F0, p.F0, 1.25 * p.F0};
            const Strip s = gpu_calls(p, 1.0 / 50.0, 2000000, static_cast<uint64_t>(seed++), K, true);
            for (std::size_t i = 0; i < K.size(); ++i)
            {
                const double exact = sabr_zero_correlation_call(p.F0, K[i], p.T, p.alpha, p.beta, p.nu);
                std::cout << "[measure] gpu_antonov_spector_" << p.name << "_" << i << std::setprecision(10)
                          << " price=" << s.price[i] << " exact=" << exact << " error=" << s.price[i] - exact
                          << " se=" << s.se[i] << "\n";
                EXPECT_NEAR(s.price[i], exact, 3.0 * s.se[i]) << p.name << " K=" << K[i];
            }
        }
    }

} // namespace quantModeling
