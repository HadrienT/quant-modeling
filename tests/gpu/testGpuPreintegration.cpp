#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"

#include "../support/cpu_gpu_tolerance.hpp"
#include "../support/preintegration_cases.hpp"
#include "../support/preintegration_slv.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

// The analytic preintegration of digitals and knock-outs (issue #747) in the
// kernels generated from the script's IR: the CPU's prices and the tape's
// risks on the same draws. Path by path, the same program is checked on the
// CPU (testPreintegrationIr.cpp).

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        using namespace test_support::preintegration;

        class GpuPreintegrationTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };

        const ForwardCurve kCurve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});

        template <class T>
        std::unique_ptr<ISimulationModel<T>> make(Law law, bool on_curve)
        {
            auto m = test_support::preintegration::make<T>(law);
            if (on_curve && !m->set_forward_curve(kCurve))
                throw InvalidInput("the model takes no forward curve");
            return m;
        }

        PricingSettings settings(SamplerKind sampler, ComputeDevice device)
        {
            PricingSettings s;
            s.mc_paths = 16384;
            s.mc_seed = 747;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_antithetic = sampler == SamplerKind::PseudoRandom;
            s.mc_spot_control = true; // refused by both devices
            s.mc_device = device;
            return s;
        }

        void expect_same_risks(const AADSimulResults &gpu, const AADSimulResults &cpu, const std::string &what)
        {
            EXPECT_NE(gpu.diagnostics.find("analytic preintegration"), std::string::npos) << gpu.diagnostics;
            EXPECT_NEAR(gpu.price, cpu.price, test_support::price_tolerance(cpu.price)) << what;
            ASSERT_EQ(gpu.risk_labels, cpu.risk_labels) << what;
            double largest = 0.0;
            for (const Real r : cpu.risks)
                largest = std::max(largest, std::fabs(r));
            for (std::size_t i = 0; i < cpu.risks.size(); ++i)
                EXPECT_NEAR(gpu.risks[i], cpu.risks[i], test_support::risk_tolerance(largest))
                    << what << " " << cpu.risk_labels[i];
        }
    } // namespace

    TEST_F(GpuPreintegrationTest, PricesAreTheCpus)
    {
        for (const Case &c : cases())
            for (const Law law : {Law::BlackScholes, Law::Euler, Law::QE})
            {
                const ScriptedProduct<Real> p = product<Real>(c.script, true);
                for (const SamplerKind sampler : {SamplerKind::Sobol, SamplerKind::PseudoRandom})
                {
                    const std::string what = c.name + ", law " + std::to_string(static_cast<int>(law));
                    const auto on_cpu = make<Real>(law, false), on_gpu = make<Real>(law, false);
                    const SimulationMCResult cpu =
                        simulate_script(p, *on_cpu, settings(sampler, ComputeDevice::Cpu));
                    const SimulationMCResult gpu =
                        simulate_script(p, *on_gpu, settings(sampler, ComputeDevice::Gpu));
                    ASSERT_EQ(gpu.device, "gpu") << gpu.diagnostics;
                    EXPECT_NE(gpu.diagnostics.find("analytic preintegration"), std::string::npos) << gpu.diagnostics;
                    EXPECT_EQ(gpu.n_paths, cpu.n_paths) << what;
                    EXPECT_NEAR(gpu.npv(), cpu.npv(), test_support::price_tolerance(cpu.npv())) << what;
                    EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-8 * cpu.std_error() + 1e-14) << what;
                }
            }
    }

    /// The tangent kernel under Black-Scholes on a flat rate, the adjoint's
    /// under Heston; on a forward curve the adjoint's, the curve's pillars
    /// among its risks.
    TEST_F(GpuPreintegrationTest, RisksAreTheTapes)
    {
        for (const Case &c : cases())
            for (const Law law : {Law::BlackScholes, Law::Euler})
                for (const bool on_curve : {false, true})
                {
                    // the curve's adjoint kernels compile for seconds each: two of the cases
                    if (on_curve && c.name != "digital" && c.name != "rebates by side")
                        continue;
                    const std::string what =
                        c.name + ", law " + std::to_string(static_cast<int>(law)) + (on_curve ? ", curve" : "");
                    const auto m = make<Real>(law, on_curve);
                    std::string why;
                    const auto gpu = simulate_script_aad_gpu(product<Real>(c.script), *m, 4096, 23, why);
                    ASSERT_TRUE(gpu.has_value()) << what << ": " << why;
                    const auto t = make<Number>(law, on_curve);
                    expect_same_risks(*gpu,
                                      simulate_aad(product<Number>(c.script), *t, 4096, 23, first_aad_payoff,
                                                   RngKind::Philox),
                                      what);
                }
    }

    /// The page's sampler; and the same bits on one card and on all.
    TEST_F(GpuPreintegrationTest, SobolRisksAreTheTapesOnAnyNumberOfCards)
    {
        const std::string script = library("phoenix-autocall");
        const auto run = [&](int cards)
        {
            const auto m = make<Real>(Law::Euler, false);
            std::string why;
            auto r = simulate_script_aad_gpu(product<Real>(script), *m, 1 << 16, 23, why, SamplerKind::Sobol, cards);
            if (!r)
                throw InvalidInput(why);
            return *r;
        };
        const AADSimulResults one = run(1), all = run(0);
        EXPECT_EQ(one.price, all.price);
        EXPECT_EQ(one.risks, all.risks);
        // every label in every replicate: what the bumps of the adjoint pair up
        EXPECT_EQ(one.replicate_risks.size(), one.risks.size() * static_cast<std::size_t>(kAadRqmcReplicates));
        const auto t = make<Number>(Law::Euler, false);
        expect_same_risks(one,
                          simulate_aad(product<Number>(script), *t, 1 << 16, 23, first_aad_payoff, RngKind::Philox,
                                       SamplerKind::Sobol),
                          "phoenix");
    }

    /// SLV, on a line: the CPU's run of the same program, whose roots are not
    /// the tape's to the last digit (testPreintegrationSlvIr.cpp). At
    /// Feller's limit to the rounding. Far below it the two machines' paths
    /// part near v = 0 (issue #894; PreintegrationSlvIr.
    /// OneUlpMovesTheRisksBelowFellerOnly shows it on one machine): there the
    /// risks agree to a thousandth of their errors.
    TEST_F(GpuPreintegrationTest, SlvRisksAreTheProgramsOnTheCpu)
    {
        namespace on_line = test_support::preintegration_slv;
        for (const on_line::Named &c : on_line::products())
            for (const bool on_curve : {false, true})
            {
                if (on_curve && std::string(c.name) != "up-and-out")
                    continue;
                const std::string what = std::string(c.name) + (on_curve ? ", curve" : "");
                for (const auto &[steep, xi] : {std::pair{false, on_line::kXiAtFeller}, std::pair{true, on_line::kXiAtFeller},
                                                std::pair{false, on_line::kXi}})
                {
                    SLVSimModel<Real> m = on_line::slv<Real>(steep, xi), h = on_line::slv<Real>(steep, xi);
                    if (on_curve)
                    {
                        ASSERT_TRUE(m.set_forward_curve(kCurve) && h.set_forward_curve(kCurve));
                    }
                    std::string why;
                    const auto gpu = simulate_script_aad_gpu(on_line::product<Real>(c.script), m, 4096, 23, why);
                    ASSERT_TRUE(gpu.has_value()) << what << ": " << why;
                    const auto cpu = simulate_script_aad_ir(on_line::product<Real>(c.script), h, 4096, 23, why);
                    ASSERT_TRUE(cpu.has_value()) << what << ": " << why;
                    if (xi == on_line::kXiAtFeller)
                    {
                        expect_same_risks(*gpu, *cpu, what + (steep ? ", steep, at Feller's limit" : ", at Feller's limit"));
                        continue;
                    }
                    EXPECT_NEAR(gpu->price, cpu->price, test_support::price_tolerance(cpu->price)) << what;
                    ASSERT_EQ(gpu->risk_labels, cpu->risk_labels) << what;
                    double largest = 0.0;
                    for (const Real r : cpu->risks)
                        largest = std::max(largest, std::fabs(r));
                    for (std::size_t i = 0; i < cpu->risks.size(); ++i)
                        EXPECT_NEAR(gpu->risks[i], cpu->risks[i],
                                    1e-3 * cpu->risk_std_errors[i] + test_support::risk_tolerance(largest))
                            << what << " " << cpu->risk_labels[i];
                }
            }
    }

    /// The page's sampler: the tape's figures within their errors, and the
    /// same bits on one card and on all.
    TEST_F(GpuPreintegrationTest, SlvSobolRisksOnAnyNumberOfCards)
    {
        namespace on_line = test_support::preintegration_slv;
        const std::string script = on_line::products()[1].script;
        const auto run = [&](int cards)
        {
            SLVSimModel<Real> m = on_line::slv<Real>();
            std::string why;
            auto r = simulate_script_aad_gpu(on_line::product<Real>(script), m, 1 << 16, 23, why, SamplerKind::Sobol, cards);
            if (!r)
                throw InvalidInput(why);
            return *r;
        };
        const AADSimulResults one = run(1), all = run(0);
        EXPECT_EQ(one.price, all.price);
        EXPECT_EQ(one.risks, all.risks);
        SLVSimModel<Number> t = on_line::slv<Number>();
        const AADSimulResults tape = simulate_aad(on_line::product<Number>(script), t, 1 << 16, 23, first_aad_payoff,
                                                  RngKind::Philox, SamplerKind::Sobol);
        EXPECT_NEAR(one.price, tape.price, 4.0 * tape.price_std_error);
        EXPECT_NEAR(one.risks[0], tape.risks[0], 4.0 * tape.risk_std_errors[0]);
    }

    /// The page's second order: the bump on the preintegrated adjoint, where a
    /// hard payoff has none and Vibrato no finite variance.
    TEST_F(GpuPreintegrationTest, SlvGammaIsTheBumpOfThePreintegratedDelta)
    {
        namespace on_line = test_support::preintegration_slv;
        const std::string script = on_line::products()[0].script;
        const ScriptedProduct<Real> p = on_line::product<Real>(script);
        const SLVSimModel<Real> m = on_line::slv<Real>();
        std::string why;
        const auto so = simulate_script_second_order(p, m, 1 << 16, 23, why);
        ASSERT_TRUE(so.has_value()) << why;
        const auto delta = [&](Real spot)
        {
            SLVSimModel<Real> bumped = on_line::slv<Real>();
            *bumped.parameters()[0] = spot;
            const auto r = simulate_script_aad_gpu(p, bumped, 1 << 16, 23, why, SamplerKind::Sobol);
            if (!r)
                throw InvalidInput(why);
            return r->risks[0];
        };
        EXPECT_NEAR(so->gamma, (delta(101.0) - delta(99.0)) / 2.0, 1e-9 + 1e-3 * so->gamma_std_error);
        EXPECT_GT(so->gamma_std_error, 0.0);
    }

    TEST_F(GpuPreintegrationTest, WhatTheKernelsDoNotCoverStaysOnTheCpu)
    {
        const std::string power = "2027-07-06\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n";
        const ScriptedProduct<Real> p = product<Real>(power);
        const auto m = make<Real>(Law::Euler, false);
        EXPECT_THROW((void)simulate_script(p, *m, settings(SamplerKind::Sobol, ComputeDevice::Gpu)), InvalidInput);
        const SimulationMCResult r = simulate_script(p, *m, settings(SamplerKind::Sobol, ComputeDevice::Auto));
        EXPECT_EQ(r.device, "cpu");
        EXPECT_NE(r.diagnostics.find("on the CPU: analytic preintegration"), std::string::npos) << r.diagnostics;
        std::string why;
        EXPECT_FALSE(simulate_script_aad_gpu(p, *m, 64, 1, why).has_value());
        EXPECT_NE(why.find("affine"), std::string::npos) << why;
        EXPECT_EQ(preintegrated_risks_refusal(p, *m, false), "");
        EXPECT_NE(preintegrated_risks_refusal(p, *m, true).find("affine"), std::string::npos);
        // Rough Bergomi by its six factors runs there, not preintegrated.
        const ScriptedProduct<Real> digital = product<Real>(library("digital-call"));
        RoughBergomiSimModel<Real> rough(100.0, 0.03, 0.01, ForwardVarianceCurve{{0.25, 1.0}, {0.04, 0.05}}, 1.7, -0.75,
                                         0.08, 50);
        rough.set_kernel_terms(DeviceModel::Roughness::kFactors);
        EXPECT_THROW((void)simulate_script(digital, rough, settings(SamplerKind::Sobol, ComputeDevice::Gpu)), InvalidInput);
        const SimulationMCResult s = simulate_script(digital, rough, settings(SamplerKind::Sobol, ComputeDevice::Auto));
        EXPECT_EQ(s.device, "cpu");
        EXPECT_NE(s.diagnostics.find("Black-Scholes and Heston only"), std::string::npos) << s.diagnostics;
        EXPECT_FALSE(simulate_script_aad_gpu(digital, rough, 64, 1, why).has_value());
        EXPECT_NE(why.find("Black-Scholes and Heston only"), std::string::npos) << why;
    }
} // namespace quantModeling
