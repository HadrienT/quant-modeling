#include <gtest/gtest.h>

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

// #432 lot 3: the SLV leverage calibration's particles on the GPU. The host
// drives them as it drives the CPU's (market/slv_particle_backend.hpp), so
// what the GPU must show is that its particles are the CPU's: the same
// leverage until the Euler variance's own amplification of a few ulps sets
// in, a repricing that cannot tell the two apart, and the same bits run
// after run.

namespace quantModeling
{
    namespace
    {
        struct PutT final : ISimulatableProduct<Real>
        {
            Real K;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};
            PutT(Real k, Real maturity)
                : K(k), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
            {
                out.assign(1, std::max(K - p[0].spots[0], 0.0) / p[0].numeraire);
            }
        };

        /// A skew whose upper wing turns up, steeper at short maturities
        /// (testSLVSimModel's case of #431), Feller ratio 0.18.
        struct SkewCase
        {
            Real s0 = 100.0, r = 0.03, q = 0.01;
            HestonParams heston{0.03, 3.0, 0.05, 1.3, -0.7};
            std::vector<Real> K_grid, T_grid, sigma_loc;
            SkewCase()
            {
                for (int i = 0; i < 100; ++i)
                    K_grid.push_back(s0 * std::exp(-0.55 + 1.1 * static_cast<Real>(i) / 99.0));
                for (Real t : {0.02, 0.05, 0.1, 0.25, 0.5, 0.75, 1.0})
                    T_grid.push_back(t);
                for (Real K : K_grid)
                    for (Real t : T_grid)
                    {
                        const Real x = std::log(K / s0), c = 1.0 / std::sqrt(std::max(t, 0.02));
                        sigma_loc.push_back(std::clamp(0.2 - 0.25 * c * x + 1.2 * c * x * x, 0.08, 0.9));
                    }
            }
            SLVLeverageGrid calibrate(SLVCalibrationDevice device) const
            {
                SLVCalibrationSettings settings;
                settings.max_dt = 1.0 / 252;
                settings.threads = 4;
                settings.device = device;
                return calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
            }
            Real put(const SLVLeverageGrid &g, Real K) const
            {
                SLVSimModel<Real> model(s0, r, q, heston.v0, heston.kappa, heston.theta, heston.xi, heston.rho,
                                        g.K_grid, g.T_grid, g.leverage, 1.0 / 252);
                PutT product(K, 1.0);
                PricingSettings ps;
                ps.mc_paths = 1 << 15;
                ps.mc_seed = 5;
                return simulate<Real>(product, model, ps).npv();
            }
        };

        Real max_rel_diff(const SLVLeverageGrid &a, const SLVLeverageGrid &b, Time t_max)
        {
            const std::size_t nT = a.T_grid.size();
            Real m = 0.0;
            for (std::size_t i = 0; i < a.K_grid.size(); ++i)
                for (std::size_t j = 0; j < nT && a.T_grid[j] <= t_max; ++j)
                    m = std::max(m, std::abs(a.leverage[i * nT + j] - b.leverage[i * nT + j]) /
                                        std::abs(a.leverage[i * nT + j]));
            return m;
        }
    } // namespace

    TEST(GpuSlvCalibration, TheGpuParticlesAreTheCpus)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no CUDA device";
        const SkewCase c;
        const SLVLeverageGrid cpu = c.calibrate(SLVCalibrationDevice::cpu);
        const SLVLeverageGrid gpu = c.calibrate(SLVCalibrationDevice::gpu);
        EXPECT_FALSE(cpu.on_gpu);
        EXPECT_TRUE(gpu.on_gpu);
        ASSERT_EQ(cpu.T_grid, gpu.T_grid);
        ASSERT_EQ(cpu.leverage.size(), gpu.leverage.size());
        // Measured 1.1e-12 over the first quarter year; 4.3e-7 at worst over
        // the year, where particles a few ulps apart have parted ways near a
        // zero variance (the CPU's own v0 moved by 1e-14 does the same).
        EXPECT_LT(max_rel_diff(cpu, gpu, 0.25), 1e-10);
        EXPECT_LT(max_rel_diff(cpu, gpu, 2.0), 1e-4);
        // The same draws price the same: measured 5e-9 apart.
        for (Real K : {80.0, 100.0})
        {
            const Real p_cpu = c.put(cpu, K), p_gpu = c.put(gpu, K);
            EXPECT_NEAR(p_gpu, p_cpu, 1e-6 * p_cpu) << "strike " << K;
        }
    }

    TEST(GpuSlvCalibration, TheSameBitsRunAfterRun)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no CUDA device";
        const SkewCase c;
        EXPECT_EQ(c.calibrate(SLVCalibrationDevice::gpu).leverage, c.calibrate(SLVCalibrationDevice::gpu).leverage);
    }

    TEST(GpuSlvCalibration, AutomaticKeepsTheKernelEstimatorOnTheCpu)
    {
        const SkewCase c;
        SLVCalibrationSettings settings;
        settings.max_dt = 0.05;
        settings.device = SLVCalibrationDevice::automatic;
        settings.estimator = SLVConditionalEstimator::kernel;
        EXPECT_FALSE(calibrate_slv_leverage(c.s0, c.r, c.q, c.heston, c.K_grid, c.T_grid, c.sigma_loc, settings).on_gpu);
        settings.estimator = SLVConditionalEstimator::exact_gaussian;
        EXPECT_EQ(calibrate_slv_leverage(c.s0, c.r, c.q, c.heston, c.K_grid, c.T_grid, c.sigma_loc, settings).on_gpu,
                  gpu::device_count() > 0);
        settings.device = SLVCalibrationDevice::gpu;
        settings.estimator = SLVConditionalEstimator::kernel;
        EXPECT_THROW(calibrate_slv_leverage(c.s0, c.r, c.q, c.heston, c.K_grid, c.T_grid, c.sigma_loc, settings),
                     gpu::GpuUnavailable);
    }

} // namespace quantModeling
