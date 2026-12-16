#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"

#include "../multi_asset_lv_fixtures.hpp"

// Local vol on several underlyings on the GPU (issue #644): the kernels
// generated from the script's IR step each asset on its own grid, the draws
// mixed by the correlation factor, and their per-path adjoint gives every
// risk the CPU tape gives, each grid's points included. The tape is the
// oracle: on the same Philox draws or the same Sobol points the GPU agrees
// within the maintainer's tolerances (1e-12 relative on prices, 1e-10 of
// the largest risk on risks, tests/support/cpu_gpu_tolerance.hpp's); the
// differences come from the device's FMAs and libm, not from the paths.

namespace quantModeling
{
    namespace
    {
        using multi_lv::kCtx;
        using multi_lv::library_script;
        using multi_lv::model;

        class GpuMultiAssetLocalVolTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };

        const std::vector<std::string> kScripts{"himalaya", "worst-of-call", "dispersion-swap"};
        constexpr std::size_t kPaths = 4096; // a multiple of the tape's batches of 64
        constexpr std::uint64_t kSeed = 23;

        void expect_same(const AADSimulResults &gpu, const AADSimulResults &cpu, const std::string &what)
        {
            ASSERT_EQ(gpu.risk_labels, cpu.risk_labels) << what;
            ASSERT_EQ(gpu.risks.size(), cpu.risks.size()) << what;
            EXPECT_NEAR(gpu.price, cpu.price, 1e-12 * std::max(1.0, std::abs(cpu.price))) << what;
            double scale = 1.0;
            for (Real r : cpu.risks)
                scale = std::max(scale, std::abs(r));
            double worst = 0.0;
            for (std::size_t i = 0; i < cpu.risks.size(); ++i)
            {
                worst = std::max(worst, std::abs(gpu.risks[i] - cpu.risks[i]) / scale);
                EXPECT_NEAR(gpu.risks[i], cpu.risks[i], 1e-10 * scale) << what << " " << cpu.risk_labels[i];
            }
            std::printf("%s: price %.17g (gpu) %.17g (tape), worst risk difference %.3g of the largest\n",
                        what.c_str(), gpu.price, cpu.price, worst);
        }
    } // namespace

    // The per-path adjoint on Philox paths: the tape's price and risks.
    TEST_F(GpuMultiAssetLocalVolTest, AdjointMatchesTheTape)
    {
        for (const std::string &name : kScripts)
        {
            const std::string source = library_script(name);
            const ScriptedProduct<Real> product(source, kCtx);
            auto m = model<Real>(product.n_underlyings());
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why);
            ASSERT_TRUE(gpu.has_value()) << name << ": " << why;
            EXPECT_NE(gpu->diagnostics.find("per-path adjoint on GPU"), std::string::npos) << gpu->diagnostics;

            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = model<aad::Number>(tape_product.n_underlyings());
            const AADSimulResults tape =
                simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff, RngKind::Philox);
            expect_same(*gpu, tape, name + " philox");
        }
    }

    // The page's sampler: Sobol RQMC with the Brownian bridge, the same
    // points and replicates on both.
    TEST_F(GpuMultiAssetLocalVolTest, SobolAdjointMatchesTheTape)
    {
        for (const std::string &name : kScripts)
        {
            const std::string source = library_script(name);
            const ScriptedProduct<Real> product(source, kCtx);
            auto m = model<Real>(product.n_underlyings());
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol);
            ASSERT_TRUE(gpu.has_value()) << name << ": " << why;

            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = model<aad::Number>(tape_product.n_underlyings());
            const AADSimulResults tape = simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff,
                                                      RngKind::Philox, SamplerKind::Sobol);
            EXPECT_EQ(gpu->n_paths, tape.n_paths) << name;
            expect_same(*gpu, tape, name + " sobol");
        }
    }

    // The price kernel: the CPU generic engine's price on the same Philox
    // units (antithetic pairs), and the same bits from one run to the next
    // and on one card or two.
    TEST_F(GpuMultiAssetLocalVolTest, PriceMatchesTheCpuAndIsReproducible)
    {
        for (const std::string &name : kScripts)
        {
            const ScriptedProduct<Real> product(library_script(name), kCtx);
            auto m = model<Real>(product.n_underlyings());
            PricingSettings set;
            set.mc_paths = 1 << 15;
            set.mc_seed = 11;
            set.mc_rng = RngKind::Philox;
            set.mc_device = ComputeDevice::Cpu;
            const SimulationMCResult cpu = simulate_script(product, *m, set);
            set.mc_device = ComputeDevice::Gpu;
            const SimulationMCResult gpu = simulate_script(product, *m, set);
            ASSERT_EQ(gpu.device, "gpu") << name << ": " << gpu.diagnostics;
            EXPECT_EQ(gpu.n_paths, cpu.n_paths) << name;
            const double scale = std::max(1.0, std::abs(cpu.npv()));
            EXPECT_NEAR(gpu.npv(), cpu.npv(), 1e-12 * scale) << name << " " << gpu.diagnostics;
            EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-9 * std::max(cpu.std_error(), 1e-12)) << name;
            const SimulationMCResult again = simulate_script(product, *m, set);
            EXPECT_EQ(again.npv(), gpu.npv()) << name;
            if (gpu::device_count() > 1)
            {
                set.mc_gpus = 1;
                const SimulationMCResult one = simulate_script(product, *m, set);
                EXPECT_EQ(one.npv(), gpu.npv()) << name << ": one card against " << gpu.gpus;
            }
        }
    }

    // The adjoint's bits do not depend on the run or the cards either.
    TEST_F(GpuMultiAssetLocalVolTest, AdjointIsReproducible)
    {
        const ScriptedProduct<Real> product(library_script("himalaya"), kCtx);
        auto m = model<Real>(product.n_underlyings());
        std::string why;
        const auto a = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol);
        ASSERT_TRUE(a.has_value()) << why;
        const auto b = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol, 1);
        ASSERT_TRUE(b.has_value()) << why;
        EXPECT_EQ(a->price, b->price);
        EXPECT_EQ(a->risks, b->risks);
    }

} // namespace quantModeling
