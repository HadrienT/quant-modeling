#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/scripting/ir_path.hpp"
#include "quantModeling/scripting/ir_preintegration.hpp"
#include "support/preintegration_slv.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// The risks preintegrated on a line (SLV, issue #747) as a path program
// (scripting/ir_preintegration.hpp), the one the kernels run: against the
// tape's (engines/mc/line_preintegration.hpp) on the same draws. The two do not
// find the roots alike -- three Newton steps here, a search to 1e-5 there -- so
// they agree within the noise of their difference, a small part of either's.

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        namespace ir = scripting::ir;
        using namespace test_support::preintegration_slv;

        /// The price, the spot's, rho's and the whole leverage's.
        std::vector<double> figures(const AADSimulResults &r)
        {
            double rho = 0.0, leverage = 0.0;
            for (std::size_t j = 0; j < r.risks.size(); ++j)
                if (r.risk_labels[j] == "rho")
                    rho = r.risks[j];
                else if (r.risk_labels[j].starts_with("leverage"))
                    leverage += r.risks[j];
            return {r.price, r.risks[0], rho, leverage};
        }
    } // namespace

    TEST(PreintegrationSlvIr, TheRisksAreTheTapesWithinTheRoots)
    {
        const std::vector<std::string> names{"price", "spot", "rho", "leverage"};
        constexpr std::uint64_t kSeeds = 6;
        for (const Named &c : products())
        {
            std::vector<double> s1(4, 0.0), s2(4, 0.0), error(4, 0.0), size(4, 0.0);
            for (std::uint64_t seed = 1; seed <= kSeeds; ++seed)
            {
                SLVSimModel<Real> m = slv<Real>();
                SLVSimModel<Number> t = slv<Number>();
                std::string why;
                const auto ir = simulate_script_aad_ir(product<Real>(c.script), m, 1024, seed, why);
                ASSERT_TRUE(ir.has_value()) << c.name << ": " << why;
                EXPECT_NE(ir->diagnostics.find("analytic preintegration"), std::string::npos) << ir->diagnostics;
                const AADSimulResults tape =
                    simulate_aad(product<Number>(c.script), t, 1024, seed, first_aad_payoff, RngKind::Philox);
                ASSERT_NE(tape.diagnostics.find("Newton"), std::string::npos) << tape.diagnostics;
                ASSERT_EQ(ir->risk_labels, tape.risk_labels);
                const std::vector<double> a = figures(*ir), b = figures(tape);
                for (std::size_t i = 0; i < 4; ++i)
                {
                    s1[i] += a[i] - b[i], s2[i] += (a[i] - b[i]) * (a[i] - b[i]);
                    size[i] = std::max(size[i], std::fabs(b[i]));
                }
                error[0] += tape.price_std_error, error[1] += tape.risk_std_errors[0];
                // Two roots a rounding apart must not leave a sample of their own.
                EXPECT_LT(ir->risk_std_errors[0], 1.25 * tape.risk_std_errors[0]) << c.name << ", seed " << seed;
            }
            for (std::size_t i = 0; i < 4; ++i)
            {
                const double mean = s1[i] / kSeeds, sd = std::sqrt(std::max(0.0, s2[i] / kSeeds - mean * mean) / (kSeeds - 1));
                EXPECT_LT(std::fabs(mean), 5.0 * sd + 1e-4 * size[i]) << c.name << ", " << names[i];
                if (i < 2)
                {
                    EXPECT_LT(std::fabs(mean), 0.35 * error[i] / kSeeds) << c.name << ", " << names[i];
                }
            }
        }
    }

    /// Levels no path within reach crosses, and a tangent that would run past
    /// them: the integrand's own jumps must not enter the risks, nor its
    /// tails the value.
    TEST(PreintegrationSlvIr, ASteepLeverageLeavesPriceAndDeltaUnbiased)
    {
        const std::string far = "2027-01-01\n    knockOutAbove(150)\n    pays max(spot() - 100, 0)\n";
        const std::string two = "2026-07-01\n    knockOutBelow(80)\n    knockOutAbove(130)\n"
                                "2027-01-01\n    knockOutBelow(80)\n    knockOutAbove(130)\n    pays 100\n";
        for (const std::string &script : {far, two, products()[2].script})
        {
            double gap[2] = {}, error[2] = {};
            constexpr std::uint64_t kSeeds = 6;
            for (std::uint64_t seed = 1; seed <= kSeeds; ++seed)
            {
                SLVSimModel<Real> m = slv<Real>(true);
                SLVSimModel<Number> t = slv<Number>(true);
                std::string why;
                const auto ir = simulate_script_aad_ir(product<Real>(script), m, 1024, seed, why);
                ASSERT_TRUE(ir.has_value()) << why;
                const AADSimulResults tape =
                    simulate_aad(product<Number>(script), t, 1024, seed, first_aad_payoff, RngKind::Philox);
                gap[0] += ir->price - tape.price, gap[1] += ir->risks[0] - tape.risks[0];
                error[0] += tape.price_std_error, error[1] += tape.risk_std_errors[0];
            }
            // On average less than one seed's standard error.
            EXPECT_LT(std::fabs(gap[0]), error[0]) << script;
            EXPECT_LT(std::fabs(gap[1]), error[1]) << script;
        }
    }

    /// An uncapped payoff on that leverage: its last root is often six standard
    /// deviations from the draws, and the line beyond it must stay bounded.
    TEST(PreintegrationSlvIr, AnUncappedCallOnASteepLeverageKeepsItsErrorBounded)
    {
        const std::string script = "2027-01-01\n    pays max(spot() - 100, 0)\n";
        double error[4] = {};
        for (std::uint64_t seed = 1; seed <= 6; ++seed)
        {
            SLVSimModel<Real> m = slv<Real>(true);
            SLVSimModel<Number> t = slv<Number>(true);
            std::string why;
            const auto ir = simulate_script_aad_ir(product<Real>(script), m, 1024, seed, why);
            ASSERT_TRUE(ir.has_value()) << why;
            const AADSimulResults tape =
                simulate_aad(product<Number>(script), t, 1024, seed, first_aad_payoff, RngKind::Philox);
            EXPECT_NEAR(ir->price, tape.price, 4.0 * ir->price_std_error) << seed;
            EXPECT_NEAR(ir->risks[0], tape.risks[0], 4.0 * ir->risk_std_errors[0]) << seed;
            error[0] += ir->price_std_error, error[1] += tape.price_std_error;
            error[2] += ir->risk_std_errors[0], error[3] += tape.risk_std_errors[0];
        }
        EXPECT_LT(error[0], 2.5 * error[1]);
        EXPECT_LT(error[2], 4.0 * error[3]);
    }

    /// The step takes sqrt(max(v, 1e-10)): far below Feller a rounding error on
    /// v is multiplied each time a path comes back near 0 (issue #894), so two
    /// machines' risks part by more than the rounding. One ulp on v0 shows it
    /// on one; at Feller's limit it does not.
    /// (An ulp on the spot would, anywhere: 100 is a strike node, and the first
    /// step would read another cell of the leverage.)
    TEST(PreintegrationSlvIr, OneUlpMovesTheRisksBelowFellerOnly)
    {
        const std::string script = products()[1].script;
        const auto moved = [&](double xi)
        {
            SLVSimModel<Real> m = slv<Real>(false, xi), up = slv<Real>(false, xi, std::nextafter(kV0, 1.0));
            std::string why;
            const auto a = simulate_script_aad_ir(product<Real>(script), m, 4096, 23, why);
            const auto b = simulate_script_aad_ir(product<Real>(script), up, 4096, 23, why);
            double largest = 0.0, gap = 0.0;
            for (std::size_t i = 0; i < a->risks.size(); ++i)
            {
                largest = std::max(largest, std::fabs(a->risks[i]));
                gap = std::max(gap, std::fabs(a->risks[i] - b->risks[i]));
                EXPECT_LE(std::fabs(a->risks[i] - b->risks[i]), 1e-3 * a->risk_std_errors[i] + 1e-10 * largest);
            }
            return gap / largest;
        };
        EXPECT_GT(moved(kXi), 1e-11);
        EXPECT_LT(moved(kXiAtFeller), 1e-12);
    }

    /// The pillars among the risks: moving every forward by 1 % is moving the spot.
    TEST(PreintegrationSlvIr, OnAForwardCurveThePillarsAreRisksToo)
    {
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        SLVSimModel<Real> m = slv<Real>();
        SLVSimModel<Number> t = slv<Number>();
        ASSERT_TRUE(m.set_forward_curve(curve) && t.set_forward_curve(curve));
        const std::string script = products()[1].script;
        std::string why;
        const auto ir = simulate_script_aad_ir(product<Real>(script), m, 2048, 3, why);
        ASSERT_TRUE(ir.has_value()) << why;
        const AADSimulResults tape = simulate_aad(product<Number>(script), t, 2048, 3, first_aad_payoff, RngKind::Philox);
        ASSERT_EQ(ir->risk_labels, tape.risk_labels);
        for (std::size_t j = 0; j < tape.risks.size(); ++j)
            if (!tape.risk_labels[j].starts_with("leverage"))
            {
                EXPECT_NEAR(ir->risks[j], tape.risks[j], tape.risk_std_errors[j] + 1e-9) << tape.risk_labels[j];
            }
    }

    TEST(PreintegrationSlvIr, WhatItDoesNotCoverSaysWhy)
    {
        std::string why;
        // More roots than kMaxLanes.
        std::string many = "2027-01-01\n";
        for (int i = 0; i < 9; ++i)
            many += "    if spot() > " + std::to_string(80 + 5 * i) + " then pays 1 endIf\n";
        SLVSimModel<Real> m = slv<Real>();
        EXPECT_FALSE(simulate_script_aad_ir(product<Real>(many), m, 64, 1, why).has_value());
        EXPECT_FALSE(why.empty());
        // The risks' program only.
        const ScriptedProduct<Real> p = product<Real>(products()[0].script);
        const ir::Script on_line = ir::preintegrated_script(p.ir(), *p.preintegration_plan(), why, true);
        ASSERT_TRUE(why.empty()) << why;
        EXPECT_NO_THROW((void)ir::path_program(on_line, DeviceModel::Kind::SLV, 1, true));
        EXPECT_THROW((void)ir::path_program(on_line, DeviceModel::Kind::SLV, 1, false), InvalidInput);
        EXPECT_FALSE(ir::path_program_unsupported(on_line, DeviceModel::Kind::Heston, 1).empty());
    }
} // namespace quantModeling
