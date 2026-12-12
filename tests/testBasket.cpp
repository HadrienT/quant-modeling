// The basket by Monte Carlo as the site prices it: the product library's
// basket-call (an equal-weight basket of three performances, api/app/
// product_library), rendered on one year from 2026-06-01 (tests/
// library_cases), under correlated Black-Scholes (blueprint WP 36 lot 6;
// weighted, level and put baskets have no template, so no Monte Carlo of
// theirs is tested here, the maintainer's choice of 2026-12-12).

#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"

#include <cmath>

namespace quantModeling
{
    namespace
    {
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real kNotional = 1000.0; // the template's default

        scripting::ScriptModelSpec three_assets(double rho, std::vector<double> vols = {0.20, 0.25, 0.30})
        {
            scripting::ScriptModelSpec m = library_test::black_scholes(100.0, r, q, 0.0);
            m.spots = {100.0, 80.0, 120.0};
            m.vols = std::move(vols);
            m.dividends = {q, q, q};
            m.correlation = {1.0, rho, rho, rho, 1.0, rho, rho, rho, 1.0};
            return m;
        }

        PricingResult price_basket(const scripting::ScriptModelSpec &spec, int n_paths = 200000, int seed = 42,
                                   bool greeks = false)
        {
            const auto c = library_test::rendered("basket_call_k100_1y");
            EXPECT_DOUBLE_EQ(library_test::maturity(c), 1.0);
            PricingSettings s = library_test::paths(n_paths, seed);
            s.mc_device = ComputeDevice::Cpu;
            return price_by_script(library_test::route(c, spec), s, greeks);
        }

        /// The notional times an at-the-money call on one performance (S0 = K = 1).
        Real vanilla_on_performance(double vol)
        {
            VanillaBSInput in{100.0, 100.0, 1.0, r, q, vol, true};
            return kNotional / 100.0 *
                   default_registry()
                       .price({InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                               PricingInput{in}})
                       .npv;
        }
    } // namespace

    TEST(BasketMC, CallIsPositive)
    {
        EXPECT_GT(price_basket(three_assets(0.5)).npv, 0.0);
    }

    TEST(BasketMC, CallPriceIncreasesWithCorrelation)
    {
        const PricingResult low = price_basket(three_assets(0.0));
        const PricingResult high = price_basket(three_assets(0.9));
        EXPECT_GT(high.npv, low.npv + 4.0 * std::hypot(low.mc_std_error, high.mc_std_error));
    }

    TEST(BasketMC, PerfectlyCorrelatedEqualAssetsAreTheVanilla)
    {
        // Three performances that move as one: the basket is one of them.
        // rho = 1 - 1e-10 keeps the Cholesky factor defined; its effect on
        // the price is of order sigma^2 (1 - rho), far below the error.
        const PricingResult basket = price_basket(three_assets(1.0 - 1e-10, {0.2, 0.2, 0.2}), 300000, 1);
        EXPECT_NEAR(basket.npv, vanilla_on_performance(0.2), 4.0 * basket.mc_std_error);
    }

    TEST(BasketMC, ZeroCorrelationCheaperThanTheVanillaOnTheLowestVol)
    {
        // Averaging uncorrelated performances lowers the basket's volatility
        // below each one's: cheaper than the call on the least volatile.
        const PricingResult basket = price_basket(three_assets(0.0));
        EXPECT_LT(basket.npv, vanilla_on_performance(0.20));
    }

    TEST(BasketMC, GreeksPopulated)
    {
        const PricingResult res = price_basket(three_assets(0.5), 50000, 7, true);
        ASSERT_TRUE(res.greeks.delta.has_value());
        ASSERT_TRUE(res.greeks.vega.has_value());
        EXPECT_GT(*res.greeks.delta, 0.0);
        EXPECT_GT(*res.greeks.vega, 0.0);
    }

    TEST(BasketMC, Reproducibility)
    {
        const PricingResult a = price_basket(three_assets(0.5), 50000, 11);
        const PricingResult b = price_basket(three_assets(0.5), 50000, 11);
        EXPECT_EQ(a.npv, b.npv);
        EXPECT_EQ(a.mc_std_error, b.mc_std_error);
    }

    TEST(BasketMC, WrongCorrelationSizeThrows)
    {
        scripting::ScriptModelSpec spec = three_assets(0.5);
        spec.correlation = {1.0, 0.5, 0.5, 1.0};
        EXPECT_ANY_THROW(price_basket(spec, 1000));
    }

} // namespace quantModeling
