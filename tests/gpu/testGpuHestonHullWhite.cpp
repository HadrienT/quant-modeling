#include <gtest/gtest.h>

#include "../support/cpu_gpu_tolerance.hpp"
#include "../support/hhw_cases.hpp"

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"

#include <cmath>
#include <string>

// Heston-Hull-White on the GPU (issue #751): prices against the CPU model on
// the same draws, within the project's CPU/GPU tolerance, on every branch of
// the step (support/hhw_cases.hpp).

namespace quantModeling
{
    namespace
    {
        using namespace test_support::hhw;
        using test_support::price_tolerance;

        PricingSettings settings(ComputeDevice device, SamplerKind sampler, bool control)
        {
            PricingSettings s;
            s.mc_paths = 16384;
            s.mc_seed = 41;
            s.mc_antithetic = true;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_spot_control = control;
            s.mc_device = device;
            return s;
        }

        void expect_same_price(ScriptedProduct<Real> &product, const Market &market, SamplerKind sampler, bool control)
        {
            auto cpu_model = scripting::make_script_model<Real>(market.spec);
            auto gpu_model = scripting::make_script_model<Real>(market.spec);
            const SimulationMCResult cpu =
                simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu, sampler, control));
            const SimulationMCResult gpu =
                simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu, sampler, control));
            ASSERT_EQ(gpu.device, "gpu") << gpu.diagnostics;
            for (const SimulationMCResult *r : {&cpu, &gpu})
                EXPECT_EQ(r->diagnostics.find(" + spot control") != std::string::npos, control) << r->diagnostics;
            EXPECT_GT(cpu.npv(), 0.0);
            EXPECT_NEAR(gpu.npv(), cpu.npv(), price_tolerance(cpu.npv())) << gpu.diagnostics;
            EXPECT_NEAR(gpu.std_error(), cpu.std_error(), price_tolerance(cpu.npv()));
        }
    } // namespace

    class GpuHestonHullWhite : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            if (gpu::device_count() == 0)
                GTEST_SKIP() << "no CUDA device";
        }
    };

    TEST_F(GpuHestonHullWhite, PricesTheCpuModelsPaths)
    {
        for (const Market &market : markets())
            for (const Product &p : products())
                for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
                {
                    SCOPED_TRACE(market.name + ", " + p.name + (sampler == SamplerKind::Sobol ? ", Sobol" : ", Philox"));
                    ScriptedProduct<Real> product(p.script, ValuationContext{kToday});
                    expect_same_price(product, market, sampler, false);
                }
    }

    // The spot control reads the path's deflated spot (state slot 0 over the
    // date's row): it must be the CPU's, or the control's coefficient differs.
    TEST_F(GpuHestonHullWhite, TheSpotControlIsTheCpus)
    {
        for (const Market &market : markets())
        {
            SCOPED_TRACE(market.name);
            ScriptedProduct<Real> product(products()[1].script, ValuationContext{kToday});
            expect_same_price(product, market, SamplerKind::PseudoRandom, true);
        }
    }

    TEST_F(GpuHestonHullWhite, AmericanPutUnderAFittedRule)
    {
        const std::string put = "2024-12-02 2025-06-02 2025-12-01 2026-06-01\n"
                                "    if spot() < 100 and exercise(spot() / 100, vol()) then\n"
                                "        pays 100 - spot()\n    endIf\n";
        const std::vector<Market> all = markets();
        for (std::size_t i = 0; i < 2; ++i)
        {
            SCOPED_TRACE(all[i].name);
            ScriptedProduct<Real> product(put, ValuationContext{kToday});
            auto pilot = scripting::make_script_model<Real>(all[i].spec);
            fit_exercise_policy(product, *pilot, 8192, 5);
            expect_same_price(product, all[i], SamplerKind::PseudoRandom, false);
        }
    }
} // namespace quantModeling
