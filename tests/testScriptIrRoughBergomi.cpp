#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_parallel_aad.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"

#include "ir_fixtures.hpp"

#include <cmath>
#include <string>
#include <vector>

// Rough Bergomi by exponential factors in the script IR (issue #949), which
// the GPU's price and adjoint kernels are generated from: a path is the CPU
// model's, the adjoint the tape's gradient.

namespace quantModeling
{
    namespace
    {
        using namespace ir_test;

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
        std::unique_ptr<ISimulationModel<T>> rough(bool on_curve, int terms = DeviceModel::Roughness::kFactors)
        {
            auto m = std::make_unique<RoughBergomiSimModel<T>>(T(100.0), T(on_curve ? 0.001 : 0.03), T(0.01),
                                                               ForwardVarianceCurve{{0.25, 1.0}, {0.04, 0.05}}, T(1.7),
                                                               T(-0.75), 0.08, 365);
            m->set_kernel_terms(terms);
            if (on_curve)
                m->set_forward_curve(curve());
            return m;
        }

        // Beyond the library: vol(), fwd(), both last-step forms, an
        // average from the first days on.
        const std::vector<LibraryScript> &extra()
        {
            static const std::vector<LibraryScript> scripts{
                {"vol", "2026-09-01\n    x = vol()\n2027-06-01\n    pays 100 * max(vol() - x, 0) + spot() * vol()\n"},
                {"fwd", "2026-09-01\n    x = fwd(2027-06-01)\n2027-06-01\n    pays max(spot() - x, 0)\n"},
                {"last step", "2026-09-01\n    k = spot()\n2027-06-01\n    pays 100 * lastStepDigital(103) + "
                              "lastStepCall(0.9 * k)\n"},
                {"asian", "2026-06-02 2026-06-03 2026-08-01 2027-01-15\n    a = a + spot()\n2027-06-01\n    "
                          "pays max(spot() - a / 4, 0)\n"}};
            return scripts;
        }

        void expect_the_models_paths(bool on_curve, bool risk)
        {
            std::vector<LibraryScript> scripts = library();
            scripts.insert(scripts.end(), extra().begin(), extra().end());
            int cases = 0;
            for (const LibraryScript &script : scripts)
            {
                const ScriptedProduct<Real> product(script.source, kCtx);
                if (product.n_underlyings() != 1 || product.program().code.empty())
                    continue;
                auto model = rough<Real>(on_curve);
                std::string why;
                DeviceModel dm;
                try
                {
                    model->init(product.timeline(), product.defline());
                }
                catch (const InvalidInput &)
                {
                    // What the model refuses the IR refuses too.
                    EXPECT_NE(scripting::ir::path_program_unsupported(product.ir(), DeviceModel::Kind::RoughBergomi, 1), "")
                        << script.name;
                    continue;
                }
                ASSERT_TRUE(model->describe_device(dm));
                const auto program = scripting::ir::path_program(product.ir(), dm.kind, 1, risk, false, false, false,
                                                                 false, on_curve);
                const auto data = scripting::ir::path_data(program.layout, dm, product.ir(), discount_mats(product),
                                                           product.baseline());
                scripting::ir::PathScratch scratch(program);
                Scenario<Real> path;
                allocate_scenario(path, product.defline(), 1);
                std::vector<double> z(model->sim_dim());
                std::vector<Real> payoff;
                mc::PathDraws draws;
                draws.seed = 23, draws.stride = 3;
                for (int p = 0; p < 32; ++p)
                    for (const double sign : {1.0, -1.0})
                    {
                        draws.begin(static_cast<std::uint64_t>(p));
                        for (std::size_t i = 0; i < z.size(); ++i)
                            z[i] = draws.draw(static_cast<int>(i / 3), static_cast<int>(i % 3), sign);
                        model->generate_path(z, path);
                        product.payoffs(path, payoff);
                        draws.begin(static_cast<std::uint64_t>(p));
                        const double got = scripting::ir::run_path(program, data, dm, product.ir(), draws, sign, scratch);
                        ASSERT_NEAR(got, payoff.at(0), 1e-11 * std::max(1.0, std::abs(payoff[0])))
                            << script.name << ", path " << p << (on_curve ? ", on a curve" : "");
                    }
                ++cases;
            }
            EXPECT_GT(cases, 10);
        }
    } // namespace

    TEST(ScriptIrRoughBergomi, ThePricesPathIsTheModels)
    {
        expect_the_models_paths(false, false);
        expect_the_models_paths(true, false);
    }

    TEST(ScriptIrRoughBergomi, TheRisksPathIsTheModels)
    {
        expect_the_models_paths(false, true);
        expect_the_models_paths(true, true);
    }

    // The rate's, the dividend's, eta's, rho's risks and every pillar's of a
    // forward curve; xi0's is 0, the variance curve being data.
    TEST(ScriptIrRoughBergomi, TheAdjointIsTheTapesGradient)
    {
        std::vector<LibraryScript> scripts = extra();
        scripts.push_back({"barrier", "2026-12-01 2027-06-01\n    if spot() > 105 then hit = 1 endIf\n"
                                      "2027-06-01\n    pays (1 - hit) * max(spot() - 100, 0)\n"});
        for (const bool on_curve : {false, true})
            for (const LibraryScript &script : scripts)
            {
                const ScriptedProduct<Real> product(script.source, kCtx);
                auto model = rough<Real>(on_curve);
                std::string why;
                const auto got = simulate_script_aad_ir(product, *model, 256, 5, why);
                ASSERT_TRUE(got.has_value()) << script.name << ": " << why;
                const ScriptedProduct<aad::Number> tape_product(script.source, kCtx);
                auto tape_model = rough<aad::Number>(on_curve);
                const AADSimulResults tape =
                    simulate_aad(tape_product, *tape_model, 256, 5, first_aad_payoff, RngKind::Philox);
                EXPECT_EQ(got->risk_labels, tape.risk_labels);
                EXPECT_NEAR(got->price, tape.price, 1e-11 * std::max(1.0, std::abs(tape.price)));
                ASSERT_EQ(got->risks.size(), tape.risks.size());
                Real scale = 1.0;
                for (const Real r : tape.risks)
                    scale = std::max(scale, std::abs(r));
                for (std::size_t i = 0; i < tape.risks.size(); ++i)
                    EXPECT_NEAR(got->risks[i], tape.risks[i], 1e-10 * scale)
                        << script.name << ", " << tape.risk_labels[i] << (on_curve ? ", on a curve" : "");
                EXPECT_EQ(got->risks[3], 0.0);
                EXPECT_NE(got->risks[4], 0.0);
                EXPECT_NE(got->risks[5], 0.0);
            }
    }

    // The factors and the Gaussian are functions of the draws: the backward
    // step neither reads a factor nor writes an adjoint of theirs.
    TEST(ScriptIrRoughBergomi, NoAdjointEntersTheFactors)
    {
        const ScriptedProduct<Real> product(extra()[0].source, kCtx);
        const auto primal = scripting::ir::path_program(product.ir(), DeviceModel::Kind::RoughBergomi, 1, true);
        const auto adjoint = scripting::ir::adjoint(primal);
        const scripting::ir::PathLayout &l = primal.layout;
        EXPECT_EQ(l.n_slots(), l.n_state() + DeviceModel::Roughness::kFactors);
        for (const scripting::ir::Inst &in : adjoint.step.code)
            if (in.op == scripting::ir::Op::State)
            {
                EXPECT_LT(in.a, l.rough0());
                EXPECT_TRUE(in.c == scripting::ir::kPrimal || !l.driven_by_draws_alone(in.a));
            }
        for (const scripting::ir::Out &o : adjoint.step.outs)
            if (o.cls == scripting::ir::Op::State)
            {
                EXPECT_FALSE(l.driven_by_draws_alone(o.index));
            }
        EXPECT_THROW(scripting::ir::tangent(primal, {0}), InvalidInput);
    }

    // Two dates nearest the same grid date: one step, the second event
    // without a draw, each at its own date.
    TEST(ScriptIrRoughBergomi, DatesThatShareAGridStepAreReadThereWithOneDraw)
    {
        auto model = rough<Real>(false);
        const TimeLine dates{0.5, 0.5004, 1.0};
        model->init(dates, std::vector<SampleDef>(3));
        DeviceModel dm;
        ASSERT_TRUE(model->describe_device(dm));
        ASSERT_EQ(dm.t.size(), 366u);
        EXPECT_EQ(std::accumulate(dm.draws.begin(), dm.draws.end(), 0), 365);
        std::vector<Time> seen;
        for (std::size_t s = 0; s < dm.t.size(); ++s)
            if (dm.event[s] >= 0)
            {
                EXPECT_EQ(dm.event[s], static_cast<int>(seen.size()));
                seen.push_back(dm.t[s]);
            }
        EXPECT_EQ(seen, dates);
    }

    TEST(ScriptIrRoughBergomi, TheHybridSchemeStaysOnTheCpu)
    {
        const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot() - 100, 0)\n", kCtx);
        auto model = rough<Real>(false, 0);
        model->init(product.timeline(), product.defline());
        DeviceModel dm;
        EXPECT_FALSE(model->describe_device(dm));
        const ScriptedProduct<Real> bridge("2027-06-01\n    pays survivalAbove(80)\n", kCtx);
        EXPECT_NE(scripting::ir::path_program_unsupported(bridge.ir(), DeviceModel::Kind::RoughBergomi, 1), "");
    }
} // namespace quantModeling
