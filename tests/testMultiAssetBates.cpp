#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/jump_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/model_advice.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <cmath>
#include <string>
#include <vector>

// Several underlyings under Bates (blueprint/wp/43-jumps.md, lot 2): each one
// keeps its single-name law, and what the common jumps add has a closed form.

namespace quantModeling
{
    namespace
    {
        constexpr double kRate = 0.03;
        const Date kToday = Date::from_iso("2026-06-01");
        const std::string kPays = "2027-06-01\n    pays "; // one year

        scripting::ScriptModelSpec two_assets(double share)
        {
            scripting::ScriptModelSpec s;
            s.model = "bates";
            s.rate = kRate;
            s.spots = {100.0, 100.0};
            s.dividends = {0.01, 0.0};
            s.correlation = {1.0, 0.5, 0.5, 1.0};
            s.hestons = {{0.03, 2.0, 0.04, 0.5, -0.6}, {0.06, 1.5, 0.05, 0.6, -0.4}};
            s.asset_jumps = {{0.8, -0.12, 0.1}, {0.5, -0.15, 0.12}};
            s.common_jump_share = share;
            s.max_dt = 1.0 / 64.0;
            s.variance_scheme = mc::VarianceScheme::QE;
            return s;
        }

        PricingSettings settings(SamplerKind sampler = SamplerKind::PseudoRandom, int paths = 1 << 16)
        {
            PricingSettings p;
            p.mc_paths = paths;
            p.mc_seed = 11;
            p.mc_sampler = sampler;
            return p;
        }

        SimulationMCResult price(const std::string &payoff, const scripting::ScriptModelSpec &spec,
                                 const PricingSettings &p = settings())
        {
            const ScriptedProduct<Real> product(kPays + payoff + "\n", ValuationContext{kToday});
            const auto model = scripting::make_script_model<Real>(spec);
            return simulate<Real>(product, *model, p);
        }

        /// Almost constant variances, so that E[S_0 S_1] has a closed form.
        scripting::ScriptModelSpec flat_variances(double share)
        {
            scripting::ScriptModelSpec s = two_assets(share);
            s.hestons = {{0.04, 2.0, 0.04, 1e-4, -0.6}, {0.05, 1.5, 0.05, 1e-4, -0.4}};
            return s;
        }

        /// What one common jump adds to E[Y_0 Y_1] beyond each asset's own compensator.
        double common_jump_term(const scripting::ScriptModelSpec &s)
        {
            const LogNormalJumps a = s.asset_jumps[0], b = s.asset_jumps[1];
            const double rho = s.correlation[1];
            const double joint =
                std::exp(a.mean + b.mean + 0.5 * (a.vol * a.vol + b.vol * b.vol + 2.0 * rho * a.vol * b.vol));
            return joint - std::exp(a.mean + 0.5 * a.vol * a.vol) - std::exp(b.mean + 0.5 * b.vol * b.vol) + 1.0;
        }

        /// The price of spot(0) * spot(1) / 100 paid in one year.
        double product_price(const scripting::ScriptModelSpec &s)
        {
            const double common = s.common_jump_share * 0.5; // the slowest clock's intensity
            const double diffusion = s.correlation[1] * std::sqrt(s.hestons[0].v0 * s.hestons[1].v0);
            return 100.0 * std::exp(kRate - s.dividends[0] - s.dividends[1] + diffusion + common * common_jump_term(s));
        }
    } // namespace

    TEST(MultiAssetBates, EachAssetKeepsItsSingleNameLaw)
    {
        for (const double share : {0.0, 0.6, 1.0})
            for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
                for (std::size_t i = 0; i < 2; ++i)
                {
                    const scripting::ScriptModelSpec s = two_assets(share);
                    const HestonParams &h = s.hestons[i];
                    const LogNormalJumps &j = s.asset_jumps[i];
                    const Real exact =
                        jump_cos_prices(JumpModel::Bates, {h.v0, h.kappa, h.theta, h.xi, h.rho, j.intensity, j.mean, j.vol},
                                        100.0 * std::exp(kRate - s.dividends[i]), {90.0}, 1.0, std::exp(-kRate), false)
                            .front();
                    const auto r = price("max(90 - spot(" + std::to_string(i) + "), 0) + 0 * spot(1)", s,
                                         settings(sampler, 1 << 15));
                    EXPECT_NEAR(r.npv(), exact, 4.0 * r.std_error() + 2e-3) << i << " share " << share;
                }
    }

    TEST(MultiAssetBates, TheProductOfTheSpotsHasItsClosedForm)
    {
        for (const double share : {0.0, 0.5, 1.0})
        {
            const auto r = price("spot(0) * spot(1) / 100", flat_variances(share));
            EXPECT_NEAR(r.npv(), product_price(flat_variances(share)), 4.0 * r.std_error()) << share;
        }
        // A seasoned grid of dates draws the same law: the jumps are summed between dates.
        const ScriptedProduct<Real> dated("2026-09-01\n    x = spot(0)\n2026-12-01\n    x = spot(1)\n" + kPays +
                                              "spot(0) * spot(1) / 100\n",
                                          ValuationContext{kToday});
        const auto r = simulate<Real>(dated, *scripting::make_script_model<Real>(flat_variances(1.0)), settings());
        EXPECT_NEAR(r.npv(), product_price(flat_variances(1.0)), 4.0 * r.std_error());
    }

    TEST(MultiAssetBates, CommonJumpsMakeJointCrashesMoreLikely)
    {
        const std::string both = "if spot(0) < 75 and spot(1) < 75 then pays 1 endIf";
        const auto joint = [&](double share)
        {
            const ScriptedProduct<Real> product("2027-06-01\n    " + both + "\n", ValuationContext{kToday});
            return simulate<Real>(product, *scripting::make_script_model<Real>(two_assets(share)), settings());
        };
        const auto none = joint(0.0), half = joint(0.5), all = joint(1.0);
        EXPECT_GT(half.npv(), none.npv() + 3.0 * std::hypot(half.std_error(), none.std_error()));
        EXPECT_GT(all.npv(), half.npv() + 3.0 * std::hypot(half.std_error(), all.std_error()));
    }

    TEST(MultiAssetBates, TheIntensitiesRisksAreThoseOfTheClosedForm)
    {
        for (const double share : {0.5, 1.0})
        {
            scripting::ScriptModelSpec s = flat_variances(share);
            s.variance_scheme = mc::VarianceScheme::Euler;
            const ScriptedProduct<aad::Number> product(kPays + "spot(0) * spot(1) / 100\n", ValuationContext{kToday});
            const auto model = scripting::make_script_model<aad::Number>(s);
            const AADSimulResults r = simulate_aad(product, *model, 40000, 5);
            const double value = product_price(s);
            // labels: rate, then ten per asset (spot, div, v0, ..., jump_intensity eighth)
            ASSERT_EQ(r.risk_labels[8], "jump_intensity[0]");
            ASSERT_EQ(r.risk_labels[18], "jump_intensity[1]");
            EXPECT_NEAR(r.price, value, 4.0 * r.price_std_error);
            EXPECT_NEAR(r.risks[1], value / 100.0, 4.0 * r.risk_std_errors[1]);
            EXPECT_NEAR(r.risks[8], 0.0, 4.0 * r.risk_std_errors[8]) << share;
            EXPECT_NEAR(r.risks[18], value * share * common_jump_term(s), 4.0 * r.risk_std_errors[18]) << share;
        }
    }

    TEST(MultiAssetBates, VarianceRisksBelowFellerAreWithheldAssetByAsset)
    {
        RiskReport risks;
        risks.labels = {"rate", "v0[0]", "xi[0]", "v0[1]", "jump_intensity[1]"};
        risks.values = risks.std_errors = {1.0, 2.0, 3.0, 4.0, 5.0};
        // 2 kappa theta / xi^2: 4 and 0.5
        const auto advice =
            scripting::withhold_asset_variance_risks(risks, {{0.04, 2.0, 0.04, 0.2, -0.5}, {0.04, 1.0, 0.04, 0.4, -0.5}});
        ASSERT_TRUE(advice.has_value());
        EXPECT_EQ(risks.labels, (std::vector<std::string>{"rate", "v0[0]", "xi[0]", "jump_intensity[1]"}));
        EXPECT_EQ(risks.values, (std::vector<double>{1.0, 2.0, 3.0, 5.0}));
        EXPECT_FALSE(scripting::withhold_asset_variance_risks(risks, {{0.04, 2.0, 0.04, 0.2, -0.5}}).has_value());
    }

    TEST(MultiAssetBates, WhatItCannotSimulateIsRefused)
    {
        scripting::ScriptModelSpec s = two_assets(1.5);
        EXPECT_THROW(scripting::make_script_model<Real>(s), InvalidInput);
        s = two_assets(0.5);
        s.asset_jumps.pop_back();
        EXPECT_THROW(scripting::make_script_model<Real>(s), InvalidInput);
    }
} // namespace quantModeling
