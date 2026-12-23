#include <gtest/gtest.h>

#include "quantModeling/instruments/base.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <cmath>

namespace quantModeling
{
    namespace
    {

        constexpr Real S0 = 100.0;
        constexpr Real K = 100.0;
        constexpr Real T = 1.0;
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real sigma = 0.20;
        constexpr int STEPS = 200;

        // ── Helpers ─────────────────────────────────────────────────────────
        PricingResult priceTrinomial(bool is_call, int steps = STEPS,
                                     Real strike = K, Real maturity = T)
        {
            VanillaBSInput in{S0, strike, maturity, r, q, sigma, is_call};
            in.tree_steps = steps;

            PricingRequest request{
                InstrumentKind::EquityVanillaOption,
                ModelKind::BlackScholes,
                EngineKind::TrinomialTree,
                PricingInput{in}};
            return default_registry().price(request);
        }

        PricingResult priceAnalytic(bool is_call)
        {
            VanillaBSInput in{S0, K, T, r, q, sigma, is_call};
            PricingRequest request{
                InstrumentKind::EquityVanillaOption,
                ModelKind::BlackScholes,
                EngineKind::Analytic,
                PricingInput{in}};
            return default_registry().price(request);
        }

        PricingResult priceAmericanTrinomial(bool is_call, int steps = STEPS,
                                             Real strike = K, Real maturity = T)
        {
            AmericanVanillaBSInput in{S0, strike, maturity, r, q, sigma, is_call};
            in.tree_steps = steps;

            PricingRequest request{
                InstrumentKind::EquityAmericanVanillaOption,
                ModelKind::BlackScholes,
                EngineKind::TrinomialTree,
                PricingInput{in}};
            return default_registry().price(request);
        }

    } // namespace

    // ─────────────────────────────────────────────────────────────────────────
    //  Convergence to BS analytic
    // ─────────────────────────────────────────────────────────────────────────

    // Measured on 2026-12-08 after the fix of issue #410 (in-place backward
    // sweep): ATM call error 4.7e-3, 2.4e-3, 1.2e-3, 5.9e-4 at 400 ... 3200
    // steps, first order with a ratio of 2.00.
    TEST(TrinomialTree, EuroCallConvergesToBS)
    {
        const Real ana = priceAnalytic(true).npv;
        EXPECT_NEAR(priceTrinomial(true, 800).npv, ana, 3e-3);
    }

    TEST(TrinomialTree, EuroPutConvergesToBS)
    {
        const Real ana = priceAnalytic(false).npv;
        EXPECT_NEAR(priceTrinomial(false, 800).npv, ana, 3e-3);
    }

    TEST(TrinomialTree, FirstOrderConvergenceMeasuredLogLog)
    {
        const Real ana = priceAnalytic(true).npv;
        const Real e1 = std::abs(priceTrinomial(true, 400).npv - ana);
        const Real e2 = std::abs(priceTrinomial(true, 800).npv - ana);
        const Real e3 = std::abs(priceTrinomial(true, 1600).npv - ana);
        EXPECT_NEAR(std::log2(e1 / e2), 1.0, 0.1);
        EXPECT_NEAR(std::log2(e2 / e3), 1.0, 0.1);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Call-put parity
    // ─────────────────────────────────────────────────────────────────────────

    TEST(TrinomialTree, EuroCallPutParity)
    {
        const Real C = priceTrinomial(true, 800).npv;
        const Real P = priceTrinomial(false, 800).npv;
        const Real rhs = S0 * std::exp(-q * T) - K * std::exp(-r * T);
        EXPECT_NEAR(C - P, rhs, 1e-3);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Greeks
    // ─────────────────────────────────────────────────────────────────────────

    TEST(TrinomialTree, GreeksPopulated)
    {
        const auto res = priceTrinomial(true, 200);
        EXPECT_TRUE(res.greeks.delta.has_value());
        EXPECT_TRUE(res.greeks.gamma.has_value());
        EXPECT_TRUE(res.greeks.vega.has_value());
        EXPECT_TRUE(res.greeks.theta.has_value());
        EXPECT_TRUE(res.greeks.rho.has_value());
    }

    TEST(TrinomialTree, CallDeltaInBounds)
    {
        const auto res = priceTrinomial(true, 200);
        EXPECT_GT(*res.greeks.delta, 0.0);
        EXPECT_LT(*res.greeks.delta, 1.0);
    }

    TEST(TrinomialTree, PutDeltaInBounds)
    {
        const auto res = priceTrinomial(false, 200);
        EXPECT_LT(*res.greeks.delta, 0.0);
        EXPECT_GT(*res.greeks.delta, -1.0);
    }

    TEST(TrinomialTree, GammaPositive)
    {
        EXPECT_GT(*priceTrinomial(true, 200).greeks.gamma, 0.0);
    }

    TEST(TrinomialTree, VegaPositive)
    {
        EXPECT_GT(*priceTrinomial(true, 200).greeks.vega, 0.0);
    }

    TEST(TrinomialTree, DeltaConvergesToBS)
    {
        const Real ana_delta = *priceAnalytic(true).greeks.delta;
        const Real tree_delta = *priceTrinomial(true, 500).greeks.delta;
        EXPECT_NEAR(tree_delta, ana_delta, 0.01);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Trinomial vs Binomial consistency
    // ─────────────────────────────────────────────────────────────────────────

    TEST(TrinomialTree, MatchesBinomialApprox)
    {
        // Both trees should converge to the same BS price
        VanillaBSInput in_bi{S0, K, T, r, q, sigma, true};
        in_bi.tree_steps = 300;
        PricingRequest req_bi{InstrumentKind::EquityVanillaOption,
                              ModelKind::BlackScholes, EngineKind::BinomialTree,
                              PricingInput{in_bi}};
        const Real binomial = default_registry().price(req_bi).npv;
        const Real trinomial = priceTrinomial(true, 300).npv;

        EXPECT_NEAR(binomial, trinomial, 5e-3);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  American options
    // ─────────────────────────────────────────────────────────────────────────

    TEST(TrinomialTree, AmericanPutGEEuropeanPut)
    {
        const Real american = priceAmericanTrinomial(false, 200).npv;
        const Real european = priceTrinomial(false, 200).npv;
        EXPECT_GE(american, european - 0.01);
    }

    TEST(TrinomialTree, AmericanPutDeepITM)
    {
        const Real american = priceAmericanTrinomial(false, 200, 150.0).npv;
        EXPECT_GE(american, 50.0 - 0.1) << "Deep ITM American put should be >= intrinsic";
    }

    // Issue #410's cases: K = 40, r = 6 %, q = 0, sigma = 20 %, T = 1, S = 36
    // (Longstaff & Schwartz 2001, Table 1; Hull 11e §11.5).
    namespace
    {
        Real issue410(EngineKind engine, bool american, bool is_call, int steps)
        {
            if (american)
            {
                AmericanVanillaBSInput in{36.0, 40.0, 1.0, 0.06, 0.0, 0.2, is_call};
                in.tree_steps = steps;
                return default_registry()
                    .price({InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, engine,
                            PricingInput{in}})
                    .npv;
            }
            VanillaBSInput in{36.0, 40.0, 1.0, 0.06, 0.0, 0.2, is_call};
            in.tree_steps = steps;
            return default_registry()
                .price({InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, engine, PricingInput{in}})
                .npv;
        }
    } // namespace

    // Without dividends a call is never exercised early: the American call is
    // the European one (it was 20 % above it before the fix).
    TEST(TrinomialTree, AmericanCallWithoutDividendsIsEuropean)
    {
        const Real american = issue410(EngineKind::TrinomialTree, true, true, 1600);
        EXPECT_NEAR(american, issue410(EngineKind::TrinomialTree, false, true, 1600), 1e-10);
        EXPECT_NEAR(american, issue410(EngineKind::Analytic, false, true, 1), 2e-4);
    }

    TEST(TrinomialTree, EuropeanPutOffGridStrike)
    {
        EXPECT_NEAR(issue410(EngineKind::TrinomialTree, false, false, 1600),
                    issue410(EngineKind::Analytic, false, false, 1), 2e-4);
    }

    // The American put against the CRR binomial at 3200 steps (4.48664;
    // Longstaff & Schwartz's own finite-difference figure, 4.478, is a coarser
    // grid). The error must shrink as the tree refines: it grew before the fix.
    TEST(TrinomialTree, AmericanPutConvergesToTheBinomial)
    {
        const Real reference = issue410(EngineKind::BinomialTree, true, false, 3200);
        const Real e200 = std::abs(issue410(EngineKind::TrinomialTree, true, false, 200) - reference);
        const Real e1600 = std::abs(issue410(EngineKind::TrinomialTree, true, false, 1600) - reference);
        EXPECT_LT(e1600, 5e-4);
        EXPECT_LT(e1600, 0.25 * e200);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Diagnostics
    // ─────────────────────────────────────────────────────────────────────────

    TEST(TrinomialTree, DiagnosticsContainBoyle)
    {
        const auto res = priceTrinomial(true, 100);
        EXPECT_NE(res.diagnostics.find("Trinomial tree"), std::string::npos);
        EXPECT_NE(res.diagnostics.find("Boyle"), std::string::npos);
    }

} // namespace quantModeling
