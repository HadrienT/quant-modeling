#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

// Rough Bergomi by exponential factors on the GPU (issue #949): the price
// and per-path adjoint kernels generated from the IR against the CPU's
// model and tape on the same Philox draws or Sobol points, within the
// maintainer's tolerances (1e-12 relative on prices, 1e-10 of the largest
// risk on risks), on a flat rate and on a forward curve with its pillars.

namespace quantModeling
{
    namespace
    {
        const ValuationContext kCtx{Date::from_iso("2026-06-01")};
        constexpr std::size_t kPaths = 4096; // a multiple of the tape's batches of 64
        constexpr std::uint64_t kSeed = 23;

        struct NamedScript
        {
            std::string name, source;
        };

        const std::vector<NamedScript> kScripts{
            {"vanilla", "2027-06-01\n    pays max(spot() - 100, 0)\n"},
            {"digital", "2027-06-01\n    pays 100 * lastStepDigital(100)\n"},
            {"barrier", "2026-09-01 2026-12-01 2027-03-01 2027-06-01\n    if spot() > 115 then hit = 1 endIf\n"
                        "2027-06-01\n    pays (1 - hit) * max(spot() - 95, 0)\n"},
            {"vol and forward", "2026-12-01\n    v = vol()\n    f = fwd(2027-06-01)\n2027-06-01\n"
                                "    pays 100 * max(vol() - v, 0) + max(spot() - f, 0)\n"}};

        ForwardCurve curve()
        {
            const std::vector<Time> t{0.1, 0.25, 0.5, 1.0, 2.0};
            std::vector<Real> forward, discount;
            for (const Time x : t)
            {
                forward.push_back(100.0 * std::exp(0.02 * x + 0.01 * x * x));
                discount.push_back(std::exp(-0.035 * x - 0.002 * x * x));
            }
            return ForwardCurve::from_pillars(100.0, t, forward, discount);
        }

        template <class T>
        RoughBergomiSimModel<T> rough(bool on_curve)
        {
            RoughBergomiSimModel<T> m(T(100.0), T(on_curve ? 0.0 : 0.03), T(on_curve ? 0.0 : 0.01),
                                      ForwardVarianceCurve{{0.25, 1.0}, {0.04, 0.05}}, T(1.7), T(-0.75), 0.08, 365);
            m.set_kernel_terms(DeviceModel::Roughness::kFactors);
            if (on_curve)
                m.set_forward_curve(curve());
            return m;
        }

        class GpuRoughBergomiTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };
    } // namespace

    TEST_F(GpuRoughBergomiTest, PriceMatchesTheCpuAndIsReproducible)
    {
        for (const bool on_curve : {false, true})
            for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
                for (const NamedScript &script : kScripts)
                {
                    const std::string what =
                        script.name + (sampler == SamplerKind::Sobol ? " sobol" : " philox") + (on_curve ? " curve" : "");
                    const ScriptedProduct<Real> product(script.source, kCtx);
                    auto m = rough<Real>(on_curve);
                    PricingSettings set;
                    set.mc_paths = 1 << 14;
                    set.mc_seed = 11;
                    set.mc_rng = RngKind::Philox;
                    set.mc_sampler = sampler;
                    set.mc_device = ComputeDevice::Cpu;
                    const SimulationMCResult cpu = simulate_script(product, m, set);
                    set.mc_device = ComputeDevice::Gpu;
                    const SimulationMCResult gpu = simulate_script(product, m, set);
                    ASSERT_EQ(gpu.device, "gpu") << what << ": " << gpu.diagnostics;
                    EXPECT_EQ(gpu.n_paths, cpu.n_paths) << what;
                    EXPECT_NEAR(gpu.npv(), cpu.npv(), 1e-12 * std::max(1.0, std::abs(cpu.npv())))
                        << what << " " << gpu.diagnostics;
                    EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-9 * std::max(cpu.std_error(), 1e-12)) << what;
                    EXPECT_EQ(simulate_script(product, m, set).npv(), gpu.npv()) << what;
                }
    }

    TEST_F(GpuRoughBergomiTest, AdjointMatchesTheTape)
    {
        for (const bool on_curve : {false, true})
            for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
                for (const NamedScript &script : kScripts)
                {
                    const std::string what =
                        script.name + (sampler == SamplerKind::Sobol ? " sobol" : " philox") + (on_curve ? " curve" : "");
                    const ScriptedProduct<Real> product(script.source, kCtx);
                    auto m = rough<Real>(on_curve);
                    std::string why;
                    const auto gpu = simulate_script_aad_gpu(product, m, kPaths, kSeed, why, sampler);
                    ASSERT_TRUE(gpu.has_value()) << what << ": " << why;
                    EXPECT_NE(gpu->diagnostics.find("per-path adjoint on GPU"), std::string::npos) << gpu->diagnostics;

                    const ScriptedProduct<aad::Number> tape_product(script.source, kCtx);
                    auto tape_model = rough<aad::Number>(on_curve);
                    const AADSimulResults tape = simulate_aad(tape_product, tape_model, kPaths, kSeed, first_aad_payoff,
                                                              RngKind::Philox, sampler);
                    ASSERT_EQ(gpu->risk_labels, tape.risk_labels) << what;
                    ASSERT_EQ(gpu->risks.size(), tape.risks.size()) << what;
                    EXPECT_NEAR(gpu->price, tape.price, 1e-12 * std::max(1.0, std::abs(tape.price))) << what;
                    double scale = 1.0, worst = 0.0;
                    for (const Real r : tape.risks)
                        scale = std::max(scale, std::abs(r));
                    for (std::size_t i = 0; i < tape.risks.size(); ++i)
                    {
                        worst = std::max(worst, std::abs(gpu->risks[i] - tape.risks[i]) / scale);
                        EXPECT_NEAR(gpu->risks[i], tape.risks[i], 1e-10 * scale) << what << " " << tape.risk_labels[i];
                    }
                    std::printf("%s: price %.17g (gpu) %.17g (tape), worst risk difference %.3g of the largest\n",
                                what.c_str(), gpu->price, tape.price, worst);
                }
    }

    // The hybrid scheme's direct sum has no kernel: under Auto it stays on
    // the CPU and says so.
    TEST_F(GpuRoughBergomiTest, TheHybridSchemeStaysOnTheCpu)
    {
        const ScriptedProduct<Real> product(kScripts.front().source, kCtx);
        auto m = rough<Real>(false);
        m.set_kernel_terms(0);
        PricingSettings set;
        set.mc_paths = 1024;
        set.mc_device = ComputeDevice::Auto;
        EXPECT_NE(simulate_script(product, m, set).device, "gpu");
    }
} // namespace quantModeling
