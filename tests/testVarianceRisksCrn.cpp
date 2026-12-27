// Issue #311: Heston / SLV risks to v0, kappa, theta, xi, rho by central
// differences with common random numbers when Feller fails, where the
// pathwise (adjoint) estimator has infinite variance.
#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/model_advice.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "support/heston_lewis_oracle.hpp"
#include "support/rqmc_tolerance.hpp"

#include <cmath>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr double kS = 100.0, kK = 100.0, kR = 0.02, kT = 1.0;

        /// 2 kappa theta / xi^2 = 0.42: the flat SLV of #311's comment.
        const HestonParams kBelowFeller{/*v0=*/0.04, /*kappa=*/1.5, /*theta=*/0.05, /*xi=*/0.6, /*rho=*/-0.7};

        const char *const kNames[] = {"v0", "kappa", "theta", "xi", "rho"};
        double HestonParams::*const kFields[] = {&HestonParams::v0, &HestonParams::kappa, &HestonParams::theta,
                                                 &HestonParams::xi, &HestonParams::rho};

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2024-06-03")};
        }

        const std::string kCall = "2025-06-03\n    pays max(spot() - 100, 0)\n";

        scripting::ScriptModelSpec heston_spec(const HestonParams &h, int steps_per_year)
        {
            scripting::ScriptModelSpec s;
            s.model = "heston";
            s.spot = kS;
            s.rate = kR;
            s.heston = h;
            s.max_dt = 1.0 / steps_per_year;
            return s;
        }

        PricingSettings sobol(int paths, int seed = 1)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = seed;
            s.mc_sampler = SamplerKind::Sobol;
            s.mc_device = ComputeDevice::Cpu;
            return s;
        }

        double lewis_call(const HestonParams &h)
        {
            const test_support::HestonLewisOracle o{kS, kR, 0.0, kT, h.v0, h.kappa, h.theta, h.xi, h.rho};
            return o.call(kK);
        }

        /// The exact derivative: a central difference of Lewis's price at a
        /// step of 1e-5 (Lewis is good to ~1e-12, so this is to ~1e-6).
        double lewis_derivative(const HestonParams &h, double HestonParams::*f)
        {
            const double x = h.*f;
            const double step = 1e-5 * std::max(std::fabs(x), 0.1);
            HestonParams up = h, dn = h;
            up.*f = x + step;
            dn.*f = x - step;
            return (lewis_call(up) - lewis_call(dn)) / (2.0 * step);
        }
    } // namespace

    TEST(VarianceRisksCrn, BracketsTheSemiAnalyticDerivativeAsTheBumpShrinks)
    {
        // Below Feller, every parameter's CRN difference agrees with the
        // derivative of Lewis's price within four of its own reported
        // errors, for every bump from 10 % down to 0.1 %: the central
        // difference's bias (h^2, under a tenth of the error at 10 %) is
        // covered, and so is the noise, which grows as the bump shrinks (the
        // other side of the trade-off, benchmarks/heston_crn_bumps.cpp).
        const ScriptedProduct<Real> product(kCall, ctx());
        const auto spec = heston_spec(kBelowFeller, 100);
        double exact[5];
        for (int i = 0; i < 5; ++i)
            exact[i] = lewis_derivative(kBelowFeller, kFields[i]);

        std::vector<double> previous_errors;
        for (double rel : {0.1, 0.01, 0.001})
        {
            std::string why;
            const auto res =
                variance_parameter_risks_crn(product, spec, sobol(16384), nullptr, why, {rel, rel, rel, rel, rel});
            ASSERT_TRUE(res) << why;
            ASSERT_EQ(res->labels.size(), 5u);
            EXPECT_EQ(res->pricings, 10);
            EXPECT_EQ(res->device, "cpu");
            for (int i = 0; i < 5; ++i)
            {
                EXPECT_EQ(res->labels[i], kNames[i]);
                EXPECT_GT(res->std_errors[i], 0.0);
                // the s.e. comes from 16 paired Sobol replicates: 4 s.e. at
                // the t(15) quantile with a Gaussian 4's tail, 5.48 (#494)
                EXPECT_NEAR(res->values[i], exact[i], test_support::rqmc_z(4.0) * res->std_errors[i])
                    << kNames[i] << " at a relative bump of " << rel;
                if (!previous_errors.empty())
                {
                    EXPECT_GT(res->std_errors[i], previous_errors[static_cast<std::size_t>(i)]) << kNames[i];
                }
            }
            previous_errors = res->std_errors;
        }
    }

    TEST(VarianceRisksCrn, QeBumpsHoldAtAStepWhereEulerDoesNot)
    {
        // Issue #888: SPY's fit of 2026-12-04 (2 kappa theta / xi^2 = 0.18)
        // at 32 steps a year. The bumped prices step by the spec's scheme:
        // QE's five risks are Lewis's within their noise, where Euler's risk
        // to xi is a third too small.
        const HestonParams spy{/*v0=*/0.0406, /*kappa=*/4.025, /*theta=*/0.0539, /*xi=*/1.569, /*rho=*/-0.746};
        const ScriptedProduct<Real> product(kCall, ctx());
        auto spec = heston_spec(spy, 32);
        std::string why;
        const auto euler = variance_parameter_risks_crn(product, spec, sobol(65536), nullptr, why);
        ASSERT_TRUE(euler) << why;
        spec.variance_scheme = mc::VarianceScheme::QE;
        const auto qe = variance_parameter_risks_crn(product, spec, sobol(65536), nullptr, why);
        ASSERT_TRUE(qe) << why;
        for (int i = 0; i < 5; ++i)
        {
            const double exact = lewis_derivative(spy, kFields[i]);
            // 16 paired Sobol replicates: the t(15) threshold (#494)
            EXPECT_NEAR(qe->values[i], exact, test_support::rqmc_z(4.0) * qe->std_errors[i]) << kNames[i];
        }
        const double xi = lewis_derivative(spy, &HestonParams::xi);
        EXPECT_NEAR(qe->values[3], xi, 0.05 * std::fabs(xi));
        EXPECT_GT(std::fabs(euler->values[3] - xi), 0.2 * std::fabs(xi));
    }

    TEST(VarianceRisksCrn, PairingTheReplicatesIsWhatMakesTheErrorSmall)
    {
        // The same bumps on two seeds: the unpaired difference's error,
        // sqrt(se_up^2 + se_down^2) / 2h, against the paired one. Common
        // random numbers cut it 7 times or more on every parameter at a 1 %
        // bump (2 to 6 times at the default 10 %, whose unpaired error is
        // ten times smaller to begin with).
        const ScriptedProduct<Real> product(kCall, ctx());
        const auto spec = heston_spec(kBelowFeller, 100);
        std::string why;
        const auto paired = variance_parameter_risks_crn(product, spec, sobol(16384), nullptr, why,
                                                         {0.01, 0.01, 0.01, 0.01, 0.01});
        ASSERT_TRUE(paired) << why;
        for (int i = 0; i < 5; ++i)
        {
            const double h = paired->bumps[i];
            auto bumped = [&](double sign, int seed)
            {
                auto s = spec;
                s.heston.*kFields[i] += sign * h;
                auto m = scripting::make_script_model<Real>(s);
                return simulate_script(product, *m, sobol(16384, seed));
            };
            const SimulationMCResult up = bumped(+1.0, 1), down = bumped(-1.0, 2);
            const double unpaired = std::hypot(up.std_error(), down.std_error()) / (2.0 * h);
            EXPECT_LT(5.0 * paired->std_errors[i], unpaired) << kNames[i];
        }
    }

    TEST(VarianceRisksCrn, SlvWithUnitLeverageMatchesHeston)
    {
        // SLV with its leverage held at 1 is Heston: the bumped risks bracket
        // the same semi-analytic derivatives.
        const ScriptedProduct<Real> product(kCall, ctx());
        auto spec = heston_spec(kBelowFeller, 100);
        spec.model = "slv";
        spec.K_grid = {50.0, 100.0, 150.0};
        spec.T_grid = {0.5, 1.0, 2.0};
        spec.leverage_flat.assign(9, 1.0);
        std::string why;
        const auto res = variance_parameter_risks_crn(product, spec, sobol(16384), nullptr, why);
        ASSERT_TRUE(res) << why;
        for (int i = 0; i < 5; ++i)
        {
            const double exact = lewis_derivative(kBelowFeller, kFields[i]);
            // 16 paired Sobol replicates: the t(15) threshold (#494)
            EXPECT_NEAR(res->values[i], exact, test_support::rqmc_z(4.0) * res->std_errors[i]) << kNames[i];
        }
    }

    TEST(VarianceRisksCrn, TheSameSeedGivesTheSameBits)
    {
        const ScriptedProduct<Real> product(kCall, ctx());
        const auto spec = heston_spec(kBelowFeller, 50);
        std::string why;
        const auto a = variance_parameter_risks_crn(product, spec, sobol(4096), nullptr, why);
        const auto b = variance_parameter_risks_crn(product, spec, sobol(4096), nullptr, why);
        ASSERT_TRUE(a && b) << why;
        EXPECT_EQ(a->values, b->values);
        EXPECT_EQ(a->std_errors, b->std_errors);
    }

    TEST(VarianceRisksCrn, OtherModelsAreRefusedWithAReason)
    {
        const ScriptedProduct<Real> product(kCall, ctx());
        scripting::ScriptModelSpec bs;
        bs.spot = kS;
        bs.rate = kR;
        bs.vol = 0.2;
        std::string why;
        EXPECT_FALSE(variance_parameter_risks_crn(product, bs, sobol(4096), nullptr, why));
        EXPECT_NE(why.find("Heston"), std::string::npos);
    }

    TEST(VarianceRisksCrn, ReplacesOnlyTheVarianceParametersAndSaysSo)
    {
        using scripting::ModelKind;
        RiskReport risks{{"spot", "rate", "v0", "kappa", "theta", "xi", "rho"},
                         {0.6, 50.0, -5e8, 1.0, 2.0, 3.0, 4.0},
                         {0.01, 0.1, 6e8, 1.0, 1.0, 1.0, 1.0}};
        EXPECT_TRUE(scripting::variance_parameter_risks_unreliable(risks, kBelowFeller, ModelKind::Heston));
        EXPECT_TRUE(
            scripting::variance_parameter_risks_unreliable(risks, kBelowFeller, ModelKind::StochasticLocalVol));
        EXPECT_FALSE(scripting::variance_parameter_risks_unreliable(risks, kBelowFeller, ModelKind::LocalVolSurface));
        HestonParams above = kBelowFeller;
        above.xi = 0.3; // ratio 1.67
        EXPECT_FALSE(scripting::variance_parameter_risks_unreliable(risks, above, ModelKind::Heston));
        // The check leaves the report as it is.
        EXPECT_EQ(risks.labels.size(), 7u);

        const scripting::Advice a = scripting::replace_variance_parameter_risks(
            risks, kBelowFeller, {"v0", "kappa", "theta", "xi", "rho"}, {44.7, 0.59, 47.5, -2.36, 0.48},
            {0.9, 0.03, 0.9, 0.1, 0.09}, 0.01, 0.01);
        EXPECT_EQ(risks.labels.size(), 7u);
        EXPECT_EQ(risks.values[0], 0.6);
        EXPECT_EQ(risks.values[1], 50.0);
        EXPECT_EQ(risks.values[2], 44.7);
        EXPECT_EQ(risks.std_errors[2], 0.9);
        EXPECT_EQ(risks.values[6], 0.48);
        EXPECT_EQ(a.code, "variance_parameter_risks_by_finite_differences");
        EXPECT_EQ(a.severity, "info");
        EXPECT_NE(a.message.find("finite differences"), std::string::npos);
        EXPECT_NE(a.message.find("0.42"), std::string::npos);
    }

} // namespace quantModeling
