#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/black_scholes.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

// Issue #485: a card that fails during the run -- out of memory, the cards
// being shared with other services -- is no error of the request under
// ComputeDevice::Auto: the CPU prices it, and says so. ComputeDevice::Gpu
// keeps the error. The failure is simulated (gpu::simulate_out_of_memory):
// filling a real card would starve the services that share it.

namespace quantModeling
{
    namespace
    {
        const ValuationContext kCtx{Date::from_iso("2026-01-01")};
        const std::string kCall = "2027-01-01\n    pays max(spot() - 95, 0)\n";

        /// The card out of memory for the life of the guard.
        struct OutOfMemory
        {
            OutOfMemory()
            {
                gpu::simulate_out_of_memory(true);
            }
            ~OutOfMemory()
            {
                gpu::simulate_out_of_memory(false);
            }
            OutOfMemory(const OutOfMemory &) = delete;
            OutOfMemory &operator=(const OutOfMemory &) = delete;
        };

        bool says(const std::string &diagnostics, const char *what)
        {
            return diagnostics.find(what) != std::string::npos;
        }

        class GpuOutOfMemoryTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };

        PricingResult vanilla(PricingSettings s)
        {
            VanillaOption option(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 100.0),
                                 std::make_shared<EuropeanExercise>(1.0));
            PricingContext ctx;
            ctx.model = std::make_shared<BlackScholesModel>(100.0, 0.05, 0.02, 0.20);
            ctx.settings = s;
            BSEuroVanillaMCEngine engine(ctx);
            option.accept(engine);
            return engine.results();
        }
    } // namespace

    TEST_F(GpuOutOfMemoryTest, TheVanillaUnderAutoIsPricedOnTheCpu)
    {
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
        {
            PricingSettings s;
            s.mc_paths = 1 << 16;
            s.mc_seed = 5;
            s.mc_sampler = sampler;
            s.mc_device = ComputeDevice::Auto;
            const PricingResult on_card = vanilla(s);
            ASSERT_EQ(on_card.device, "gpu") << on_card.diagnostics;
            PricingResult fell_back;
            {
                const OutOfMemory full;
                fell_back = vanilla(s);
                s.mc_device = ComputeDevice::Gpu;
                EXPECT_THROW(vanilla(s), gpu::GpuUnavailable);
            }
            EXPECT_EQ(fell_back.device, "cpu");
            EXPECT_EQ(fell_back.gpus, 0);
            EXPECT_TRUE(says(fell_back.diagnostics, "on the CPU: CUDA error")) << fell_back.diagnostics;
            EXPECT_TRUE(says(fell_back.diagnostics, "out of memory")) << fell_back.diagnostics;
            // the CPU draws the card's points: the same price within the
            // CPU/GPU tolerance
            EXPECT_NEAR(fell_back.npv, on_card.npv, 1e-12 * on_card.npv);
            EXPECT_NEAR(*fell_back.greeks.delta, *on_card.greeks.delta, 1e-10);
        }
    }

    TEST_F(GpuOutOfMemoryTest, AScriptUnderAutoIsPricedOnTheCpu)
    {
        const ScriptedProduct<Real> product(kCall, kCtx);
        BlackScholesSimModel<Real> bs(100.0, 0.03, 0.01, 0.25);
        PricingSettings s;
        s.mc_paths = 8192;
        s.mc_seed = 31;
        s.mc_rng = RngKind::Philox;
        s.mc_device = ComputeDevice::Auto;
        const SimulationMCResult on_card = simulate_script(product, bs, s);
        ASSERT_EQ(on_card.device, "gpu") << on_card.diagnostics;
        SimulationMCResult fell_back;
        {
            const OutOfMemory full;
            fell_back = simulate_script(product, bs, s);
            s.mc_device = ComputeDevice::Gpu;
            EXPECT_THROW(simulate_script(product, bs, s), gpu::GpuUnavailable);
            s.mc_device = ComputeDevice::Auto;
        }
        s.mc_device = ComputeDevice::Cpu;
        const SimulationMCResult cpu = simulate_script(product, bs, s);
        EXPECT_EQ(fell_back.device, "cpu");
        EXPECT_TRUE(says(fell_back.diagnostics, "on the CPU: the GPU failed")) << fell_back.diagnostics;
        EXPECT_EQ(fell_back.npv(), cpu.npv());
        EXPECT_NEAR(fell_back.npv(), on_card.npv(), 1e-12 * on_card.npv());
    }

    TEST_F(GpuOutOfMemoryTest, MultilevelQmcUnderAutoStartsOverOnTheCpu)
    {
        scripting::ScriptModelSpec spec;
        spec.model = "local_vol";
        spec.spot = 100.0;
        spec.rate = 0.05;
        spec.dividend = 0.02;
        spec.K_grid = {50.0, 80.0, 100.0, 120.0, 200.0};
        spec.T_grid = {0.0, 0.5, 2.0};
        spec.sigma_loc_flat = {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24,
                               0.22, 0.16, 0.15, 0.14, 0.10, 0.10, 0.10};
        spec.max_dt = 1.0 / 12.0;
        ScriptedProduct<Real> product(kCall, kCtx);
        auto model = scripting::make_script_model<Real>(spec);
        PricingSettings s;
        s.mc_mlmc_eps = 0.02;
        s.mc_seed = 37;
        s.mc_device = ComputeDevice::Auto;
        SimulationMCResult fell_back;
        {
            const OutOfMemory full;
            fell_back = simulate_script(product, *model, s);
            s.mc_device = ComputeDevice::Gpu;
            EXPECT_THROW(simulate_script(product, *model, s), gpu::GpuUnavailable);
        }
        s.mc_device = ComputeDevice::Cpu;
        const SimulationMCResult cpu = simulate_script(product, *model, s);
        EXPECT_EQ(fell_back.device, "cpu");
        EXPECT_TRUE(says(fell_back.diagnostics, "the GPU failed")) << fell_back.diagnostics;
        EXPECT_EQ(fell_back.npv(), cpu.npv());
    }

    // The two runs of a bias estimate go side by side on two cards. When the
    // cards fail they start over on the CPU one after the other: together
    // they would share the product's per-path buffers.
    TEST_F(GpuOutOfMemoryTest, ABiasEstimateUnderAutoIsTheCpusOwn)
    {
        scripting::ScriptModelSpec spec;
        spec.model = "local_vol";
        spec.spot = 100.0;
        spec.rate = 0.05;
        spec.dividend = 0.02;
        spec.K_grid = {50.0, 80.0, 100.0, 120.0, 200.0};
        spec.T_grid = {0.0, 0.5, 2.0};
        spec.sigma_loc_flat = {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24,
                               0.22, 0.16, 0.15, 0.14, 0.10, 0.10, 0.10};
        spec.max_dt = 1.0 / 12.0;
        const ScriptedProduct<Real> product(kCall, kCtx);
        PricingSettings s;
        s.mc_paths = 8192;
        s.mc_seed = 41;
        s.mc_rng = RngKind::Philox;
        s.mc_bias_estimate = true;
        s.mc_device = ComputeDevice::Auto;
        SimulationMCResult fell_back;
        {
            const OutOfMemory full;
            auto model = scripting::make_script_model<Real>(spec);
            fell_back = simulate_script(product, *model, s);
            s.mc_device = ComputeDevice::Gpu;
            auto refused = scripting::make_script_model<Real>(spec);
            EXPECT_THROW(simulate_script(product, *refused, s), gpu::GpuUnavailable);
        }
        s.mc_device = ComputeDevice::Cpu;
        auto model = scripting::make_script_model<Real>(spec);
        const SimulationMCResult cpu = simulate_script(product, *model, s);
        EXPECT_EQ(fell_back.device, "cpu");
        EXPECT_TRUE(says(fell_back.diagnostics, "on the CPU: the GPU failed")) << fell_back.diagnostics;
        EXPECT_FALSE(says(fell_back.diagnostics, "side by side")) << fell_back.diagnostics;
        EXPECT_EQ(fell_back.npv(), cpu.npv());
        ASSERT_TRUE(fell_back.discretisation_bias.has_value());
        ASSERT_TRUE(cpu.discretisation_bias.has_value());
        EXPECT_EQ(*fell_back.discretisation_bias, *cpu.discretisation_bias);
    }

    TEST_F(GpuOutOfMemoryTest, AdjointRisksDeclineTheCardAndSayWhy)
    {
        const ScriptedProduct<Real> product(kCall, kCtx);
        BlackScholesSimModel<Real> bs(100.0, 0.03, 0.01, 0.25);
        std::string why;
        const OutOfMemory full;
        EXPECT_FALSE(simulate_script_aad_gpu(product, bs, 8192, 31, why).has_value());
        EXPECT_TRUE(says(why, "out of memory")) << why;
    }

} // namespace quantModeling
