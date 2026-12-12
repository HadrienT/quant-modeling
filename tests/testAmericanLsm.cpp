#include <gtest/gtest.h>

#include "quantModeling/core/types.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"

#include <cmath>
#include <string>

// The American option by Longstaff-Schwartz on a script (#313): the product
// library's american-put and american-call, a Bermudan exercised every week,
// rendered on one year from 2026-06-01 (tests/library_cases) and priced on
// the script route, as the site prices them (WP 36 lot 6). The binomial tree stays as its
// oracle. An estimated exercise rule can only lose value against the optimal
// one (a lower bound), and a Bermudan is worth less than the American: the
// price must lie between the European and the tree, close to the tree.

namespace quantModeling
{
    namespace
    {
        constexpr Real S0 = 100.0, K = 100.0, T = 1.0, r = 0.05, sigma = 0.20;
        constexpr int kPaths = 100000, kSeed = 3;

        AmericanVanillaBSInput american(bool is_call, Real q)
        {
            AmericanVanillaBSInput in{S0, K, T, r, q, sigma, is_call};
            in.tree_steps = 2000;
            return in;
        }

        /// The tree through the registry, or Monte Carlo on the library's
        /// template (kPaths paths, kSeed), its greeks when asked.
        PricingResult price(const AmericanVanillaBSInput &in, EngineKind engine, bool greeks = false)
        {
            if (engine == EngineKind::MonteCarlo)
            {
                const auto &c = library_test::rendered(in.is_call ? "american_call_k100_1y" : "american_put_k100_1y");
                EXPECT_DOUBLE_EQ(library_test::maturity(c), in.maturity);
                PricingSettings s = library_test::paths(kPaths, kSeed);
                s.mc_device = ComputeDevice::Cpu;
                return price_by_script(
                    library_test::route(c, library_test::black_scholes(in.spot, in.rate, in.dividend, in.vol)), s,
                    greeks);
            }
            return default_registry().price(PricingRequest{InstrumentKind::EquityAmericanVanillaOption,
                                                           ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        Real european(bool is_call, Real q)
        {
            VanillaBSInput in{S0, K, T, r, q, sigma, is_call};
            return default_registry()
                .price(PricingRequest{InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes,
                                      EngineKind::Analytic, PricingInput{in}})
                .npv;
        }

        void expect_between_european_and_tree(bool is_call, Real q)
        {
            const AmericanVanillaBSInput in = american(is_call, q);
            const PricingResult mc = price(in, EngineKind::MonteCarlo);
            const Real tree = price(in, EngineKind::BinomialTree).npv;
            const Real se = mc.mc_std_error;
            const Real euro = european(is_call, q);
            ASSERT_GT(tree - euro, 0.05) << "the case must have an early-exercise premium to test";
            EXPECT_GT(mc.npv, euro + 4.0 * se) << "the rule must capture the early-exercise premium";
            EXPECT_LT(mc.npv, tree + 3.0 * se) << "a lower bound cannot exceed the American";
            // The Bermudan gap and the estimated rule: a few tenths of a
            // percent (the pull request and WP 26 §7 give the figures).
            EXPECT_GT(mc.npv, 0.99 * tree);
            EXPECT_NE(mc.diagnostics.find("LSMC exercise rule"), std::string::npos) << mc.diagnostics;
        }
    } // namespace

    TEST(AmericanLsm, PutLiesBetweenTheEuropeanAndTheTree)
    {
        expect_between_european_and_tree(false, 0.0);
    }

    TEST(AmericanLsm, PutWithDividendLiesBetweenTheEuropeanAndTheTree)
    {
        expect_between_european_and_tree(false, 0.04);
    }

    TEST(AmericanLsm, CallWithDividendLiesBetweenTheEuropeanAndTheTree)
    {
        expect_between_european_and_tree(true, 0.08);
    }

    // A call whose early-exercise premium is tiny (r 5 %, q 4 %: 0.015 on
    // 8.10): exercising is optimal only far above the strike (S > rK/q near
    // the expiry), and the estimated rule, without the gate on the forward,
    // exercised below it and priced under the European (8.081).
    TEST(AmericanLsm, CallWithASmallPremiumIsNotBelowTheEuropean)
    {
        const AmericanVanillaBSInput in = american(true, 0.04);
        const PricingResult mc = price(in, EngineKind::MonteCarlo);
        const Real tree = price(in, EngineKind::BinomialTree).npv;
        EXPECT_GT(mc.npv, european(true, 0.04) - 2.0 * mc.mc_std_error);
        EXPECT_LT(mc.npv, tree + 3.0 * mc.mc_std_error);
    }

    // Merton (1973): with no dividend and r > 0 the call is never exercised
    // early. The template's gate (in the money and above the forward held to
    // the expiry) never opens, so it prices the European, to its error.
    TEST(AmericanLsm, CallWithoutDividendIsTheEuropean)
    {
        const PricingResult mc = price(american(true, 0.0), EngineKind::MonteCarlo);
        EXPECT_NEAR(mc.npv, european(true, 0.0), 4.0 * mc.mc_std_error);
    }

    // The greeks under the fitted rule (held fixed, the envelope argument):
    // delta from the adjoint, as the tree's within 2 %.
    TEST(AmericanLsm, DeltaMatchesTheTree)
    {
        const AmericanVanillaBSInput in = american(false, 0.0);
        const PricingResult mc = price(in, EngineKind::MonteCarlo, true);
        const PricingResult tree = price(in, EngineKind::BinomialTree);
        ASSERT_TRUE(mc.greeks.delta && tree.greeks.delta);
        EXPECT_NEAR(*mc.greeks.delta, *tree.greeks.delta, 0.02 * std::abs(*tree.greeks.delta));
        EXPECT_LT(*mc.greeks.delta, 0.0);
        ASSERT_TRUE(mc.greeks.vega && tree.greeks.vega);
        EXPECT_NEAR(*mc.greeks.vega, *tree.greeks.vega, 0.02 * *tree.greeks.vega);
    }

} // namespace quantModeling
