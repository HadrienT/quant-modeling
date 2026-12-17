#include <gtest/gtest.h>

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_bs_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"

#include "library_scripts.hpp"
#include "../support/cpu_gpu_tolerance.hpp"

// Lot G2 of blueprint/wp/19-gpu.md: the 42 library scripts priced on the GPU
// give the CPU's price -- same units, same Philox draws, same reduction tree
// -- up to the last ulps of exp and sqrt.

namespace quantModeling
{
    namespace
    {
        using namespace gpu_test;

        PricingSettings settings(ComputeDevice device)
        {
            PricingSettings s;
            s.mc_paths = 8192;
            s.mc_seed = 31;
            s.mc_antithetic = true;
            s.mc_rng = RngKind::Philox;
            s.mc_device = device;
            return s;
        }

        void expect_gpu_equals_cpu(Dyn dyn, bool fuzzy, bool single_asset_only,
                                   mc::VarianceScheme scheme = mc::VarianceScheme::Euler)
        {
            double worst = 0.0;
            for (const auto &s : library())
            {
                ScriptSettings ss;
                ss.fuzzy = fuzzy;
                const ScriptedProduct<Real> product(s.source, kCtx, ss);
                if (single_asset_only && product.n_underlyings() > 1)
                    continue;
                auto cpu_model = model(dyn, product.n_underlyings());
                auto gpu_model = model(dyn, product.n_underlyings());
                cpu_model->set_variance_scheme(scheme);
                gpu_model->set_variance_scheme(scheme);
                const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu));
                const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu));
                ASSERT_EQ(gpu.device, "gpu") << s.name << ": " << gpu.diagnostics;
                EXPECT_EQ(gpu.n_paths, cpu.n_paths) << s.name;
                const double scale = std::max(1.0, std::abs(cpu.npv()));
                // The CPU/GPU tolerance of the same draws (cpu_gpu_tolerance.hpp),
                // not the file's older 1e-9 (#725; the gaps measured are printed).
                EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv()))
                    << s.name << (fuzzy ? " fuzzy" : "");
                worst = std::max(worst, std::abs(gpu.npv() - cpu.npv()) / scale);
                // A payoff that is the same on every path has no error on the
                // CPU and the FMAs' rounding on the device (issue #361, lot
                // 1): the floor is the prices' tolerance.
                EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-7 * cpu.std_error() + 1e-12 * scale) << s.name;
            }
            std::printf("model %d%s: worst |gpu - cpu| / max(1, |cpu|) = %.3g\n", static_cast<int>(dyn),
                        fuzzy ? " fuzzy" : "", worst);
        }
    } // namespace

    class GpuScriptsTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            if (gpu::device_count() == 0)
                GTEST_SKIP() << "no CUDA device";
        }
    };

    TEST_F(GpuScriptsTest, LibraryUnderBlackScholesHard)
    {
        expect_gpu_equals_cpu(Dyn::BlackScholes, false, false);
    }
    TEST_F(GpuScriptsTest, LibraryUnderBlackScholesFuzzy)
    {
        expect_gpu_equals_cpu(Dyn::BlackScholes, true, false);
    }
    TEST_F(GpuScriptsTest, LibraryUnderLocalVol)
    {
        expect_gpu_equals_cpu(Dyn::LocalVol, false, true);
    }
    TEST_F(GpuScriptsTest, LibraryUnderHeston)
    {
        expect_gpu_equals_cpu(Dyn::Heston, false, true);
    }
    TEST_F(GpuScriptsTest, LibraryUnderSlv)
    {
        expect_gpu_equals_cpu(Dyn::SLV, true, true);
    }

    // What the GPU does not run: Auto falls back and says why, Gpu refuses.
    // #317: the price runs step the variance by QE -- the CPU model's
    // mc::qe_step, the interpreted kernel's and the IR's compiled one give
    // the same numbers on the same draws (the fit's Feller ratio is 0.42:
    // both of QE's branches are taken).
    TEST_F(GpuScriptsTest, LibraryUnderHestonByQE)
    {
        expect_gpu_equals_cpu(Dyn::Heston, false, true, mc::VarianceScheme::QE);
    }
    TEST_F(GpuScriptsTest, LibraryUnderSlvByQE)
    {
        expect_gpu_equals_cpu(Dyn::SLV, true, true, mc::VarianceScheme::QE);
    }

    TEST_F(GpuScriptsTest, UnsupportedRequestsFallBackOrAreRefused)
    {
        const ScriptedProduct<Real> product(library().front().source, kCtx);
        BatesSimModel<Real> jumps(100.0, 0.03, 0.01, 0.04, 1.5, 0.05, 0.6, -0.7, 0.3, -0.1, 0.2);

        PricingSettings s = settings(ComputeDevice::Auto);
        const SimulationMCResult r = simulate_script(product, jumps, s);
        EXPECT_EQ(r.device, "cpu");
        EXPECT_NE(r.diagnostics.find("runs on the CPU only"), std::string::npos) << r.diagnostics;

        s.mc_device = ComputeDevice::Gpu;
        EXPECT_THROW(simulate_script(product, jumps, s), InvalidInput);

        // Sobol, refused here until the GPU got its points and bridge (issue
        // #102), now runs on the device.
        BlackScholesSimModel<Real> bs(100.0, 0.03, 0.01, 0.25);
        s.mc_sampler = SamplerKind::Sobol;
        EXPECT_EQ(simulate_script(product, bs, s).device, "gpu");
    }

    // WP 27 §14.9: the last-step expectations run in the kernels compiled
    // from the IR -- the CPU models' numbers, on the same draws, under every
    // model the GPU steps.
    TEST_F(GpuScriptsTest, LastStepExpectationsGiveTheCpuNumbers)
    {
        const std::string mid = "2026-12-01\n    a = spot()\n";
        const std::vector<std::string> scripts = {
            mid + "2027-06-01\n    pays lastStepCall(100)\n",
            mid + "2027-06-01\n    pays lastStepPut(95) + 0.5 * lastStepDigital(105) * a / 100\n",
            "2026-12-01\n    pays lastStepCall(100)\n2027-06-01\n    pays lastStepCall(110)\n",
            mid + "2027-06-01\n    pays lastStepCall(a) + 100 * lastStepDigital(1.05 * a) + lastStepPut(0.95 * a)\n",
        };
        double worst = 0.0;
        for (const Dyn dyn : {Dyn::BlackScholes, Dyn::LocalVol, Dyn::Heston, Dyn::SLV})
            for (const std::string &source : scripts)
                for (const auto scheme : {mc::VarianceScheme::Euler, mc::VarianceScheme::QE})
                {
                    const ScriptedProduct<Real> product(source, kCtx);
                    auto cpu_model = model(dyn, 1);
                    auto gpu_model = model(dyn, 1);
                    cpu_model->set_variance_scheme(scheme);
                    gpu_model->set_variance_scheme(scheme);
                    const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu));
                    const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu));
                    ASSERT_EQ(gpu.device, "gpu") << source << ": " << gpu.diagnostics;
                    const double scale = std::max(1.0, std::abs(cpu.npv()));
                    EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv())) << source;
                    worst = std::max(worst, std::abs(gpu.npv() - cpu.npv()) / scale);
                    EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-7 * std::max(1e-12, cpu.std_error())) << source;
                }
        std::printf("last-step expectations: worst |gpu - cpu| / max(1, |cpu|) = %.3g\n", worst);
    }

    // WP 26 P2: the bridge survivals in the kernels compiled from the IR --
    // the CPU's numbers on the same draws, under Black-Scholes and local vol.
    TEST_F(GpuScriptsTest, BridgeSurvivalsGiveTheCpuNumbers)
    {
        const std::vector<std::string> scripts = {
            "2027-06-01\n    pays survivalAbove(85) * max(spot() - 100, 0)\n",
            "2027-06-01\n    pays survivalAbove(80) * survivalBelow(140) * max(spot() - 100, 0)\n",
            "2026-12-01\n    a = survivalBelow(130)\n2027-06-01\n    pays a * survivalBelow(125) * max(spot() - 100, 0)\n",
        };
        double worst = 0.0;
        for (const Dyn dyn : {Dyn::BlackScholes, Dyn::LocalVol})
            for (const std::string &source : scripts)
            {
                const ScriptedProduct<Real> product(source, kCtx);
                auto cpu_model = model(dyn, 1);
                auto gpu_model = model(dyn, 1);
                const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu));
                const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu));
                ASSERT_EQ(gpu.device, "gpu") << source << ": " << gpu.diagnostics;
                EXPECT_GT(cpu.npv(), 0.0) << source;
                const double scale = std::max(1.0, std::abs(cpu.npv()));
                EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv())) << source;
                worst = std::max(worst, std::abs(gpu.npv() - cpu.npv()) / scale);
                EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-7 * std::max(1e-12, cpu.std_error())) << source;
            }
        std::printf("bridge survivals: worst |gpu - cpu| / max(1, |cpu|) = %.3g\n", worst);
    }

    // #369 L4: the knock-outs in the kernels compiled from the IR -- the
    // CPU models' numbers on the same draws, under every model the GPU
    // steps, the variance by Euler and by QE.
    TEST_F(GpuScriptsTest, KnockOutsGiveTheCpuNumbers)
    {
        const std::vector<std::string> scripts = {
            "2027-06-01\n    knockOutAbove(130)\n    pays max(spot() - 100, 0)\n",
            "2026-09-01\n    knockOutAbove(125)\n    knockOutBelow(75)\n"
            "2026-12-01\n    knockOutAbove(125)\n    knockOutBelow(75)\n"
            "2027-03-01\n    knockOutAbove(125)\n    pays 2\n"
            "2027-06-01\n    knockOutAbove(125)\n    pays max(spot() - 100, 0)\n",
            "2026-12-01\n    knockOutBelow(80)\n    a = spot()\n2027-06-01\n    pays lastStepCall(100) + a / 1000\n",
            // an autocall: the redemption as the rebate (#370)
            "2026-12-01\n    knockOutAbove(105, 1050)\n    m = 1\n"
            "2027-03-01\n    knockOutAbove(105, 1000 + 50 * (m + 1))\n2027-06-01\n    pays 900 + lastStepCall(100)\n",
            // levels on a fixing still to come, both sides (#370 L2)
            "2026-09-01\n    s1 = spot()\n2026-12-01\n    knockOutAbove(1.15 * s1, 1100)\n"
            "2027-03-01\n    knockOutAbove(1.15 * s1)\n    knockOutBelow(0.7 * s1)\n2027-06-01\n    pays max(spot() - s1, 0)\n",
        };
        double worst = 0.0;
        for (const Dyn dyn : {Dyn::BlackScholes, Dyn::LocalVol, Dyn::Heston, Dyn::SLV})
            for (const std::string &source : scripts)
                for (const auto scheme : {mc::VarianceScheme::Euler, mc::VarianceScheme::QE})
                {
                    const ScriptedProduct<Real> product(source, kCtx);
                    auto cpu_model = model(dyn, 1);
                    auto gpu_model = model(dyn, 1);
                    cpu_model->set_variance_scheme(scheme);
                    gpu_model->set_variance_scheme(scheme);
                    const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu));
                    const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu));
                    ASSERT_EQ(gpu.device, "gpu") << source << ": " << gpu.diagnostics;
                    EXPECT_GT(cpu.npv(), 0.0) << source;
                    const double scale = std::max(1.0, std::abs(cpu.npv()));
                    EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv()))
                        << static_cast<int>(dyn) << " " << static_cast<int>(scheme) << "\n"
                        << source;
                    worst = std::max(worst, std::abs(gpu.npv() - cpu.npv()) / scale);
                    EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-7 * std::max(1e-12, cpu.std_error())) << source;
                }
        std::printf("knock-outs: worst |gpu - cpu| / max(1, |cpu|) = %.3g\n", worst);
    }

    // #371 M1: local vol with Milstein on every step that reaches no date,
    // in the price kernels compiled from the IR -- the CPU model's numbers
    // on the same draws, with a last-step expectation and knock-outs (their
    // steps into a date stay log-Euler).
    TEST_F(GpuScriptsTest, MilsteinBeforeTheDatesGivesTheCpuNumbers)
    {
        const std::vector<std::string> scripts = {
            "2027-06-01\n    pays max(spot() - 100, 0)\n",
            "2026-12-01\n    a = spot()\n2027-06-01\n    pays 100 * lastStepDigital(105) + a / 100\n",
            "2026-09-01\n    knockOutAbove(125)\n2026-12-01\n    knockOutAbove(125)\n"
            "2027-06-01\n    knockOutAbove(125)\n    pays max(spot() - 100, 0)\n",
        };
        for (const std::string &source : scripts)
        {
            const ScriptedProduct<Real> product(source, kCtx);
            auto cpu_model = model(Dyn::LocalVol, 1);
            auto gpu_model = model(Dyn::LocalVol, 1);
            dynamic_cast<LocalVolSimModel<Real> &>(*cpu_model).set_milstein_before_dates(true);
            dynamic_cast<LocalVolSimModel<Real> &>(*gpu_model).set_milstein_before_dates(true);
            const SimulationMCResult cpu = simulate_script(product, *cpu_model, settings(ComputeDevice::Cpu));
            const SimulationMCResult gpu = simulate_script(product, *gpu_model, settings(ComputeDevice::Gpu));
            ASSERT_EQ(gpu.device, "gpu") << source << ": " << gpu.diagnostics;
            EXPECT_GT(cpu.npv(), 0.0) << source;
            // The CPU/GPU tolerance of the same draws (cpu_gpu_tolerance.hpp),
            // not the file's older 1e-9: measured on a V100, 2026-12-17, the
            // three scripts' relative gaps are 0, 1.5e-16 and 0.
            EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv())) << source;
            // and Milstein moved the price off log-Euler's (the step matters)
            auto euler = model(Dyn::LocalVol, 1);
            const SimulationMCResult e = simulate_script(product, *euler, settings(ComputeDevice::Cpu));
            EXPECT_NE(e.npv(), cpu.npv()) << source;
        }
    }

    // #371 (b): on a grid whose sigma_loc jumps in T (build_local_vol_grid's
    // two columns at a slice, T and T (1 + 1e-9)), Milstein before the dates
    // ends a step at the jump; the device steps on the model's timeline,
    // so it prices the same numbers.
    TEST_F(GpuScriptsTest, MilsteinBeforeTheDatesStepsOnTheGridsMaturityJumps)
    {
        const std::vector<std::string> scripts = {
            "2027-06-01\n    pays max(spot() - 100, 0)\n",
            "2026-12-01\n    a = spot()\n2027-06-01\n    pays 100 * lastStepDigital(105) + a / 100\n",
        };
        for (const std::string &source : scripts)
        {
            const ScriptedProduct<Real> product(source, kCtx);
            // A jump at 0.5, then (#725 item 3) one half an hour before the
            // last date: its own step, shorter than TIMELINE_EPS, and the
            // step into the date with it (lastStepDigital over half an hour).
            for (const Real left : {0.5, product.timeline().back() - 0.5 * TIMELINE_EPS})
            {
                const Real jump = left * (1.0 + 1e-9);
                const std::vector<Real> T{0.25, left, jump, 2.0, 5.0};
                std::vector<Real> grid;
                for (Real k : kK)
                    for (Real t : T)
                        grid.push_back(0.22 + 0.3 * (100.0 - k) / 100.0 + (t >= jump ? 0.08 : 0.0));
                LocalVolSimModel<Real> cpu_model(100.0, 0.03, 0.01, kK, T, grid), gpu_model = cpu_model;
                cpu_model.set_milstein_before_dates(true);
                gpu_model.set_milstein_before_dates(true);
                const SimulationMCResult cpu = simulate_script(product, cpu_model, settings(ComputeDevice::Cpu));
                const SimulationMCResult gpu = simulate_script(product, gpu_model, settings(ComputeDevice::Gpu));
                ASSERT_EQ(gpu.device, "gpu") << source << ": " << gpu.diagnostics;
                EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv())) << source << left;
                cpu_model.init(product.timeline(), product.defline());
                const TimeLine &t = cpu_model.sim_timeline();
                EXPECT_TRUE(std::find(t.begin(), t.end(), left) != t.end()) << source << left;
                EXPECT_EQ(t.back(), product.timeline().back()) << source << left;
            }
        }
    }

} // namespace quantModeling
