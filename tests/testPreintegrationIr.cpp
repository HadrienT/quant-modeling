#include <gtest/gtest.h>

#include "support/preintegration_cases.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/scripting/cuda_codegen.hpp"
#include "quantModeling/scripting/ir_ad.hpp"
#include "quantModeling/scripting/ir_path.hpp"
#include "quantModeling/scripting/ir_preintegration.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

// The analytic preintegration as a path program (issue #747,
// scripting/ir_preintegration.hpp), what the GPU's generated kernels run.
// Its oracle is the CPU's Preintegrator, path by path on the same draws.

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        namespace ir = scripting::ir;

        using namespace test_support::preintegration;

        std::vector<double> draws(std::size_t n, std::uint64_t path)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                z[j] = inverse_normal_cdf(philox_uniform(747, path, static_cast<std::uint32_t>(j)));
            return z;
        }

        /// A preintegrated script on a model, as the engine hands it to the kernels.
        struct Kernel
        {
            ScriptedProduct<Real> product;
            std::unique_ptr<ISimulationModel<Real>> model;
            DeviceModel dm;
            ir::Script script;
            std::vector<std::vector<Time>> mats;

            Kernel(const std::string &source, std::unique_ptr<ISimulationModel<Real>> m, bool terms = false)
                : product(quantModeling::product<Real>(source, terms)), model(std::move(m))
            {
                if (!preintegrates(product, *model))
                    throw InvalidInput("not preintegrated: " + product.preintegration_refusal());
                if (!model->describe_device(dm))
                    throw InvalidInput("no device description");
                std::string why;
                script = ir::preintegrated_script(product.ir(), *product.preintegration_plan(), why);
                if (!why.empty())
                    throw InvalidInput(why);
                dm = ir::with_piece_steps(dm, script);
                for (const SampleDef &d : product.defline())
                    mats.push_back(d.discount_mats);
                mats = ir::with_piece_events(mats, script);
            }
            ir::PathProgram program(bool risk) const
            {
                return ir::path_program(script, dm.kind, 1, risk, false, dm.variance_scheme == mc::VarianceScheme::QE,
                                        false, false, dm.curve.has_value());
            }
            ir::PathData data(const ir::PathProgram &p) const
            {
                return ir::path_data(p.layout, dm, script, mats, product.baseline());
            }
            mc::PathDraws given(const std::vector<double> &z) const
            {
                mc::PathDraws d;
                d.stride = dm.stride;
                d.given = z.data();
                return d;
            }
        };

        double scale(const std::vector<double> &x)
        {
            double m = 0.0;
            for (const double v : x)
                m = std::max(m, std::fabs(v));
            return m;
        }
    } // namespace

    TEST(PreintegrationIr, APathIsTheCpusIntegral)
    {
        for (const Case &c : cases())
            for (const Law law : {Law::BlackScholes, Law::Euler, Law::QE})
                for (const bool terms : {false, true})
                {
                    const Kernel k(c.script, make<Real>(law), terms);
                    const ir::PathProgram p = k.program(false);
                    const ir::PathData data = k.data(p);
                    ir::PathScratch scratch(p);
                    Preintegrator<Real> cpu(k.product, *k.model, nullptr);
                    std::vector<double> paid;
                    double worst = 0.0;
                    for (std::uint64_t path = 0; path < 300; ++path)
                    {
                        const std::vector<double> z = draws(k.model->sim_dim(), path);
                        mc::PathDraws d = k.given(z);
                        const double x = ir::run_path(p, data, k.dm, k.script, d, 1.0, scratch);
                        paid.push_back(cpu(z));
                        worst = std::max(worst, std::fabs(x - paid.back()));
                    }
                    EXPECT_GT(scale(paid), 0.0) << c.name;
                    EXPECT_LT(worst, 1e-11 * scale(paid)) << c.name << ", law " << static_cast<int>(law);
                }
    }

    TEST(PreintegrationIr, TheAdjointAndTheTangentAreTheTapes)
    {
        for (const Case &c : cases())
            for (const Law law : {Law::BlackScholes, Law::Euler})
            {
                const Kernel k(c.script, make<Real>(law));
                const ir::PathProgram p = k.program(true), back = ir::adjoint(p);
                const auto n = static_cast<std::size_t>(p.layout.n_risks);
                std::vector<std::int32_t> all(n);
                std::iota(all.begin(), all.end(), 0);
                const ir::PathProgram forward = ir::tangent(p, all);
                const ir::PathData data = k.data(p);
                ir::DerivativeScratch scratch;

                aad::Tape &tape = *Number::tape;
                tape.clear();
                const ScriptedProduct<Number> q = product<Number>(c.script);
                const auto m = make<Number>(law);
                ASSERT_TRUE(preintegrates(q, *m));
                Preintegrator<Number> cpu(q, *m, nullptr);
                tape.mark();
                std::vector<double> largest(n, 0.0), worst(n, 0.0), worst_tangent(n, 0.0);
                double value = 0.0, value_error = 0.0;
                for (std::uint64_t path = 0; path < 200; ++path)
                {
                    const std::vector<double> z = draws(k.model->sim_dim(), path);
                    tape.rewind_to_mark();
                    Number v = cpu(z);
                    v.propagate_to_mark();
                    Number::propagate_mark_to_start();
                    std::vector<double> g(n, 0.0), t(n, 0.0);
                    mc::PathDraws d = k.given(z);
                    const double x = ir::run_path_adjoint(p, back, data, k.dm, k.script, d, 1.0, 1.0, scratch, g.data());
                    d = k.given(z);
                    ir::run_path_tangent(forward, static_cast<int>(n), data, k.dm, k.script, d, 1.0, scratch, t.data());
                    value = std::max(value, std::fabs(v.value()));
                    value_error = std::max(value_error, std::fabs(x - v.value()));
                    for (std::size_t j = 0; j < n; ++j)
                    {
                        const double exact = m->parameters()[j]->adjoint();
                        largest[j] = std::max(largest[j], std::fabs(exact));
                        worst[j] = std::max(worst[j], std::fabs(g[j] - exact));
                        worst_tangent[j] = std::max(worst_tangent[j], std::fabs(t[j] - exact));
                    }
                    tape.reset_adjoints_before_mark();
                }
                EXPECT_LT(value_error, 1e-11 * value) << c.name;
                for (std::size_t j = 0; j < n; ++j)
                {
                    EXPECT_GT(largest[j], 0.0) << c.name << ", " << m->parameter_labels()[j];
                    EXPECT_LT(worst[j], 1e-8 * largest[j]) << c.name << ", adjoint to " << m->parameter_labels()[j];
                    EXPECT_LT(worst_tangent[j], 1e-8 * largest[j]) << c.name << ", tangent to " << m->parameter_labels()[j];
                }
            }
    }

    /// The engine's run: a flat curve and a forward curve, whose pillars the
    /// adjoint differentiates too. The batches and draws are the tape's.
    TEST(PreintegrationIr, TheEnginesAdjointIsTheTapes)
    {
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        const std::string discounted = "2027-07-06\n    knockOutAbove(120, 3 * df(2028-01-04))\n"
                                       "    if spot() > 95 then pays 0.05 * fwd(2028-01-04) endIf\n"
                                       "2028-01-04\n    if spot() > 100 then pays 10 endIf\n";
        for (const std::string &script : {library("digital-call"), library("phoenix-autocall"), discounted})
            for (const Law law : {Law::BlackScholes, Law::Euler})
                for (const bool on_curve : {false, true})
                {
                    auto m = make<Real>(law);
                    auto t = make<Number>(law);
                    if (on_curve)
                    {
                        ASSERT_TRUE(m->set_forward_curve(curve) && t->set_forward_curve(curve));
                    }
                    std::string why;
                    const auto got = simulate_script_aad_ir(product<Real>(script), *m, 640, 5, why);
                    ASSERT_TRUE(got.has_value()) << why;
                    EXPECT_NE(got->diagnostics.find("analytic preintegration"), std::string::npos) << got->diagnostics;
                    const AADSimulResults tape =
                        simulate_aad(product<Number>(script), *t, 640, 5, first_aad_payoff, RngKind::Philox);
                    ASSERT_NE(tape.diagnostics.find("analytic preintegration"), std::string::npos);
                    EXPECT_NEAR(got->price, tape.price, 1e-12 * std::fabs(tape.price));
                    ASSERT_EQ(got->risk_labels, tape.risk_labels);
                    for (std::size_t j = 0; j < tape.risks.size(); ++j)
                        EXPECT_NEAR(got->risks[j], tape.risks[j], 1e-10 * scale(tape.risks)) << tape.risk_labels[j];
                }
    }

    TEST(PreintegrationIr, WhatItDoesNotCoverSaysWhy)
    {
        const std::string power = "2027-07-06\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n";
        std::string why;
        const auto m = make<Real>(Law::Euler);
        EXPECT_FALSE(simulate_script_aad_ir(product<Real>(power), *m, 64, 1, why).has_value());
        EXPECT_NE(why.find("affine"), std::string::npos) << why;
        const ScriptedProduct<Real> p = product<Real>(library("digital-call"));
        const ir::Script script = ir::preintegrated_script(p.ir(), *p.preintegration_plan(), why);
        ASSERT_TRUE(why.empty()) << why;
        for (const auto kind : {DeviceModel::Kind::LocalVol, DeviceModel::Kind::SLV, DeviceModel::Kind::HestonHullWhite,
                                DeviceModel::Kind::RoughBergomi})
        {
            EXPECT_FALSE(ir::path_program_unsupported(script, kind, 1).empty());
            EXPECT_THROW((void)ir::path_program(script, kind, 1, true), InvalidInput);
        }
        EXPECT_FALSE(ir::path_program_unsupported(script, DeviceModel::Kind::BlackScholes, 2).empty());
        // Rough Bergomi by its six factors has a path program, not preintegrated.
        const ScriptedProduct<Real> digital = product<Real>(library("digital-call"));
        RoughBergomiSimModel<Real> rough(100.0, 0.03, 0.01, ForwardVarianceCurve{{0.25, 1.0}, {0.04, 0.05}}, 1.7, -0.75,
                                         0.08, 50);
        rough.set_kernel_terms(DeviceModel::Roughness::kFactors);
        EXPECT_FALSE(simulate_script_aad_ir(digital, rough, 64, 1, why).has_value());
        EXPECT_NE(why.find("Black-Scholes and Heston only"), std::string::npos) << why;
        // A path with no step has none to put the pieces on.
        EXPECT_THROW((void)ir::with_piece_steps(DeviceModel{}, script), InvalidInput);
    }

    /// The generated CUDA of the three kernels exists, and is not the plain payoff's.
    TEST(PreintegrationIr, TheKernelsHaveASource)
    {
        using scripting::PathKernel;
        for (const Case &c : cases())
        {
            const Kernel k(c.script, make<Real>(Law::Euler));
            for (const PathKernel kernel : {PathKernel::Price, PathKernel::Tangent, PathKernel::Adjoint})
            {
                const auto source = [&](const ir::Script &s)
                { return scripting::cuda_path_source(s, static_cast<int>(k.dm.kind), 1, kernel); };
                const scripting::CudaSource pre = source(k.script);
                EXPECT_FALSE(pre.source.empty()) << c.name << ": " << pre.why;
                EXPECT_NE(pre.source, source(k.product.ir()).source) << c.name;
            }
        }
    }
} // namespace quantModeling
