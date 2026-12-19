#include <gtest/gtest.h>

#include "../support/cpu_gpu_tolerance.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"

#include "library_scripts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

// vol() on the GPU (issue #691, WP 16 §16): the IR binds it to the path's
// state as the CPU models fill Sample::inst_vol. Price and risks against the
// CPU (the bytecode, and the tape) on the same draws, within the project's
// CPU/GPU tolerances, under every model the kernels simulate: as a cash flow,
// where it carries derivatives, and as a regressor of exercise(), where the
// decision is held fixed.

namespace quantModeling
{
    namespace
    {
        using namespace gpu_test;
        using test_support::price_tolerance;
        using test_support::risk_tolerance;

        const std::string kFlows = "2026-12-01\n    v0 = vol()\n    pays 10 * vol() * spot() / 100\n"
                                   "2027-06-01\n    pays 100 * max(vol() - v0, 0)\n"
                                   "    pays max(spot() - 100, 0) * vol() * df(2027-09-01)\n";
        const std::string kPut = "2026-09-01 2026-12-01 2027-03-01 2027-06-01\n"
                                 "    if spot() < 100 and exercise(spot() / 100, vol()) then\n"
                                 "        pays 100 - spot()\n    endIf\n";

        /// The fixtures' model of `dyn`, in the number type T; under local
        /// vol on several assets one grid each.
        template <class T>
        std::unique_ptr<ISimulationModel<T>> model_of(Dyn dyn, std::size_t n = 1)
        {
            const auto grid = [](double level, double skew)
            {
                std::vector<T> g;
                for (Real v : skewed(level, skew))
                    g.emplace_back(v);
                return g;
            };
            if (n > 1)
            {
                Eigen::MatrixXd corr = Eigen::MatrixXd::Constant(2, 2, 0.4);
                corr.diagonal().setOnes();
                if (dyn == Dyn::LocalVol)
                    return std::make_unique<MultiAssetLocalVolSimModel<T>>(
                        std::vector<T>{T(100.0), T(96.0)}, T(0.03), std::vector<T>{T(0.01), T(0.01)},
                        std::vector<typename MultiAssetLocalVolSimModel<T>::Surface>{{kK, kT, grid(0.22, 0.3)},
                                                                                     {kK, kT, grid(0.3, 0.1)}},
                        corr, 1.0 / 24.0);
                return std::make_unique<MultiAssetBSSimModel<T>>(std::vector<T>{T(100.0), T(96.0)}, T(0.03),
                                                                 std::vector<T>{T(0.01), T(0.01)},
                                                                 std::vector<T>{T(0.2), T(0.24)}, corr);
            }
            switch (dyn)
            {
                case Dyn::LocalVol:
                    return std::make_unique<LocalVolSimModel<T>>(T(100.0), T(0.03), T(0.01), kK, kT, grid(0.22, 0.3));
                case Dyn::Heston:
                    return std::make_unique<BatesSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.04), T(1.5), T(0.05),
                                                              T(0.6), T(-0.7), T(0.0), T(0.0), T(0.0));
                case Dyn::SLV:
                    return std::make_unique<SLVSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.04), T(1.5), T(0.05),
                                                            T(0.6), T(-0.7), kK, kT, grid(1.0, 0.4));
                default:
                    return std::make_unique<BlackScholesSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.25));
            }
        }

        PricingSettings settings(ComputeDevice device, SamplerKind sampler)
        {
            PricingSettings s;
            s.mc_paths = 8192;
            s.mc_seed = 41;
            s.mc_antithetic = true;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_device = device;
            return s;
        }

        void expect_price_matches(const std::string &source, Dyn dyn, std::size_t n, SamplerKind sampler)
        {
            ScriptedProduct<Real> product(n > 1 ? source + "    pays 0 * spot(1)\n" : source, kCtx);
            if (product.has_exercise())
            {
                auto pilot = model_of<Real>(dyn, n);
                fit_exercise_policy(product, *pilot, 8192, 5);
            }
            ASSERT_FALSE(product.ir().empty()) << product.ir_refusal();
            ASSERT_TRUE(product.ir().has_vol);
            auto cpu_model = model_of<Real>(dyn, n), gpu_model = model_of<Real>(dyn, n);
            const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu, sampler));
            const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu, sampler));
            ASSERT_EQ(gpu.device, "gpu") << gpu.diagnostics;
            EXPECT_GT(cpu.npv(), 0.0);
            EXPECT_NEAR(gpu.npv(), cpu.npv(), price_tolerance(cpu.npv())) << gpu.diagnostics;
            // the spread of the batches: rounding relative to the price
            EXPECT_NEAR(gpu.std_error(), cpu.std_error(), price_tolerance(cpu.npv()));
        }

        void expect_risks_match(const std::string &source, Dyn dyn)
        {
            constexpr std::size_t kPaths = 4096; // a multiple of simulate_aad's batch of 64
            constexpr std::uint64_t kSeed = 23;
            ScriptedProduct<Real> product(source, kCtx);
            ScriptedProduct<aad::Number> tape_product(source, kCtx);
            if (product.has_exercise())
            {
                auto pilot = model_of<Real>(dyn);
                fit_exercise_policy(product, *pilot, 8192, 5);
                tape_product.set_exercise_policy(product.exercise_policy());
            }
            auto m = model_of<Real>(dyn);
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why);
            ASSERT_TRUE(gpu.has_value()) << why;
            auto tape_model = model_of<aad::Number>(dyn);
            const AADSimulResults cpu =
                simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff, RngKind::Philox);
            EXPECT_NEAR(gpu->price, cpu.price, price_tolerance(cpu.price));
            ASSERT_EQ(gpu->risk_labels, cpu.risk_labels);
            double largest = 0.0;
            for (double x : cpu.risks)
                largest = std::max(largest, std::abs(x));
            for (std::size_t i = 0; i < cpu.risks.size(); ++i)
                EXPECT_NEAR(gpu->risks[i], cpu.risks[i], risk_tolerance(largest)) << cpu.risk_labels[i];
        }
    } // namespace

    class GpuVolTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            if (gpu::device_count() == 0)
                GTEST_SKIP() << "no CUDA device";
        }
    };

    TEST_F(GpuVolTest, PricesUnderBlackScholesAreTheCpus)
    {
        expect_price_matches(kFlows, Dyn::BlackScholes, 1, SamplerKind::Sobol);
        expect_price_matches(kFlows, Dyn::BlackScholes, 1, SamplerKind::PseudoRandom);
        expect_price_matches(kPut, Dyn::BlackScholes, 1, SamplerKind::Sobol);
    }
    TEST_F(GpuVolTest, RisksUnderBlackScholesAreTheTapes)
    {
        expect_risks_match(kFlows, Dyn::BlackScholes);
        expect_risks_match(kPut, Dyn::BlackScholes);
    }
    TEST_F(GpuVolTest, PricesUnderLocalVolAreTheCpus)
    {
        expect_price_matches(kFlows, Dyn::LocalVol, 1, SamplerKind::Sobol);
        expect_price_matches(kFlows, Dyn::LocalVol, 1, SamplerKind::PseudoRandom);
        expect_price_matches(kPut, Dyn::LocalVol, 1, SamplerKind::Sobol);
    }
    TEST_F(GpuVolTest, RisksUnderLocalVolAreTheTapes)
    {
        expect_risks_match(kFlows, Dyn::LocalVol);
        expect_risks_match(kPut, Dyn::LocalVol);
    }
    TEST_F(GpuVolTest, PricesUnderHestonAreTheCpus)
    {
        expect_price_matches(kFlows, Dyn::Heston, 1, SamplerKind::Sobol);
        expect_price_matches(kFlows, Dyn::Heston, 1, SamplerKind::PseudoRandom);
        expect_price_matches(kPut, Dyn::Heston, 1, SamplerKind::Sobol);
    }
    TEST_F(GpuVolTest, RisksUnderHestonAreTheTapes)
    {
        expect_risks_match(kFlows, Dyn::Heston);
        expect_risks_match(kPut, Dyn::Heston);
    }
    TEST_F(GpuVolTest, PricesUnderSlvAreTheCpus)
    {
        expect_price_matches(kFlows, Dyn::SLV, 1, SamplerKind::Sobol);
        expect_price_matches(kFlows, Dyn::SLV, 1, SamplerKind::PseudoRandom);
        expect_price_matches(kPut, Dyn::SLV, 1, SamplerKind::Sobol);
    }
    TEST_F(GpuVolTest, RisksUnderSlvAreTheTapes)
    {
        expect_risks_match(kFlows, Dyn::SLV);
        expect_risks_match(kPut, Dyn::SLV);
    }
    // Two assets: spot(0)'s volatility, on its own grid.
    TEST_F(GpuVolTest, PricesOnTwoAssetsAreTheCpus)
    {
        expect_price_matches(kFlows, Dyn::BlackScholes, 2, SamplerKind::Sobol);
        expect_price_matches(kFlows, Dyn::LocalVol, 2, SamplerKind::Sobol);
    }

    // With compilation off the interpreted kernels would not read it: the
    // request says so instead of pricing.
    TEST_F(GpuVolTest, TheInterpreterRefusesVol)
    {
        setenv("QM_SCRIPT_JIT", "0", 1);
        const ScriptedProduct<Real> product(kFlows, kCtx);
        auto m = model_of<Real>(Dyn::Heston), m2 = model_of<Real>(Dyn::Heston);
        EXPECT_THROW(simulate_script(product, *m, settings(ComputeDevice::Gpu, SamplerKind::Sobol)), InvalidInput);
        const SimulationMCResult cpu =
            simulate_script(product, *m2, settings(ComputeDevice::Auto, SamplerKind::Sobol));
        EXPECT_NE(cpu.diagnostics.find("vol()"), std::string::npos) << cpu.diagnostics;
        unsetenv("QM_SCRIPT_JIT");
    }

} // namespace quantModeling
