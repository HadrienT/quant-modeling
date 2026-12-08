// The 2D ADI PDE on a GPU (blueprint/wp/33-pde.md lot G, issue #463): a
// strip of strikes under Heston priced by the batched kernels agrees with
// the CPU's own steps on the same grid and plan within the WP 26 price
// tolerance, gives the same bits twice and whatever the batch around it.
#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/gpu/device.hpp"
#include "../support/cpu_gpu_tolerance.hpp"

#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        pde::PdeModel2D spy_like()
        {
            pde::PdeModel2D m;
            m.curve = ForwardCurve::flat(100.0, 0.03, 0.01);
            // SPY's production Heston of 2026-12-04 (Feller ratio 0.18).
            m.heston = HestonParams{0.0406, 4.025, 0.0539, 1.569, -0.746};
            return m;
        }

        std::vector<Real> strip()
        {
            std::vector<Real> K;
            for (int i = 0; i < 24; ++i)
                K.push_back(70.0 + 2.5 * i);
            return K;
        }

        pde::PdeSettings2D grid()
        {
            pde::PdeSettings2D s;
            s.x_intervals = 160;
            s.v_intervals = 80;
            s.time_steps = 80;
            return s;
        }
    } // namespace

    TEST(GpuPdeAdi, StripMatchesTheCpu)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no GPU";
        const auto m = spy_like();
        const auto K = strip();
        for (bool call : {true, false})
        {
            const auto cpu = pde::solve_pde_2d_strip(m, 1.0, K, call, grid(), false);
            const auto gpu = pde::solve_pde_2d_strip(m, 1.0, K, call, grid(), true);
            for (std::size_t b = 0; b < K.size(); ++b)
                EXPECT_NEAR(gpu.values[b], cpu.values[b], test_support::price_tolerance(cpu.values[b]))
                    << "K=" << K[b] << " call=" << call;
        }
    }

    TEST(GpuPdeAdi, SameBitsTwiceAndWhateverTheBatch)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no GPU";
        const auto m = spy_like();
        const auto K = strip();
        const auto a = pde::solve_pde_2d_strip(m, 0.5, K, false, grid(), true);
        const auto b = pde::solve_pde_2d_strip(m, 0.5, K, false, grid(), true);
        EXPECT_EQ(a.values, b.values);
        // Strike 5 alone, on the same grid: the grid's x range holds every
        // strike of the strip, so pass the strip's ends too.
        const std::vector<Real> three = {K.front(), K[5], K.back()};
        const auto c = pde::solve_pde_2d_strip(m, 0.5, three, false, grid(), true);
        EXPECT_EQ(c.values[1], a.values[5]);
    }

    TEST(GpuPdeAdi, StripIsHestonsCos)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no GPU";
        const auto m = spy_like();
        const auto K = strip();
        pde::PdeSettings2D s = grid();
        s.x_intervals = 400;
        s.v_intervals = 200;
        s.time_steps = 200;
        const auto gpu = pde::solve_pde_2d_strip(m, 1.0, K, true, s, true);
        HestonCOSSettings cs;
        cs.n_terms = 2048;
        cs.truncation_L = 24.0;
        const Real F = m.curve.forward(1.0), DF = m.curve.discount(1.0);
        for (std::size_t b = 0; b < K.size(); ++b)
            EXPECT_NEAR(gpu.values[b], heston_cos_price(F, K[b], 1.0, DF, m.heston, true, cs), 2e-3) << K[b];
    }

} // namespace quantModeling
