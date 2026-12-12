// Lookbacks as the site prices them: the product library's fixed- and
// floating-strike lookback calls (api/app/product_library), rendered on one
// year from 2026-06-01 (tests/library_cases), on the script route under
// Black-Scholes (blueprint WP 36, lot 6). The puts have no template, so no
// Monte Carlo of theirs is tested here (the maintainer's choice of
// 2026-12-12).

#include <gtest/gtest.h>

#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"

namespace quantModeling
{

    namespace
    {

        constexpr Real S0 = 100.0;
        constexpr Real K = 100.0; // ATM
        constexpr Real T = 1.0;
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real sigma = 0.20;

        PricingResult price_vanilla(bool is_call)
        {
            VanillaBSInput in{S0, K, T, r, q, sigma, is_call};
            PricingRequest request{InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                                   PricingInput{in}};
            return default_registry().price(request);
        }

        PricingResult price_case(const std::string &id, Real vol = sigma, int n_paths = 200000, int seed = 42,
                                 bool greeks = false)
        {
            const auto &c = library_test::rendered(id);
            EXPECT_DOUBLE_EQ(library_test::maturity(c), T) << id;
            PricingSettings s = library_test::paths(n_paths, seed);
            s.mc_device = ComputeDevice::Cpu;
            return price_by_script(library_test::route(c, library_test::black_scholes(S0, r, q, vol)), s, greeks);
        }

    } // namespace

    // ---- Sanity bounds -----------------------------------------------------

    // The fixed-strike call on the maximum pays at least the vanilla call of
    // the same strike, because max(S) >= S_T.
    TEST(LookbackMC, FixedStrikeCallMaxIsAboveVanillaCall)
    {
        const PricingResult vanilla = price_vanilla(true);
        const PricingResult lookback = price_case("fixed_lookback_call_k100_1y");
        EXPECT_GT(lookback.npv, vanilla.npv);
    }

    // The floating-strike call pays S_T - min(S) >= S_T - S0, and is never
    // negative: above the ATM vanilla call.
    TEST(LookbackMC, FloatingStrikeCallAboveVanillaCall)
    {
        const PricingResult vanilla = price_vanilla(true);
        const PricingResult lookback = price_case("floating_lookback_call_1y");
        EXPECT_GT(lookback.npv, vanilla.npv);
    }

    TEST(LookbackMC, GreeksArePopulated)
    {
        const PricingResult res = price_case("fixed_lookback_call_k100_1y", sigma, 50000, 42, true);
        ASSERT_TRUE(res.greeks.delta.has_value());
        ASSERT_TRUE(res.greeks.gamma.has_value());
        ASSERT_TRUE(res.greeks.vega.has_value());
        ASSERT_TRUE(res.greeks.rho.has_value());
        EXPECT_GT(*res.greeks.delta, 0.0);
        EXPECT_GT(*res.greeks.vega, 0.0);
        EXPECT_GE(*res.greeks.delta_std_error, 0.0);
        EXPECT_GE(*res.greeks.vega_std_error, 0.0);
        EXPECT_GE(*res.greeks.gamma_std_error, 0.0);
        EXPECT_GE(*res.greeks.rho_std_error, 0.0);
    }

    // Higher vol -> higher lookback price, fixed and floating alike.
    TEST(LookbackMC, PriceIncreasesWithVol)
    {
        for (const char *id : {"fixed_lookback_call_k100_1y", "floating_lookback_call_1y"})
        {
            const Real low = price_case(id, 0.10).npv, mid = price_case(id, 0.30).npv,
                       high = price_case(id, 0.50).npv;
            EXPECT_LT(low, mid) << id;
            EXPECT_LT(mid, high) << id;
        }
    }

    // ---- The script route's adjoint on the route's threads (#335) ----------
    // price_by_script hands its thread pool to the CPU tape: the batches fold
    // in batch order, so the greeks are the same bits on one thread or four.
    TEST(ScriptRouteThreads, AdjointGreeksAreTheSameBitsOnAnyNumberOfThreads)
    {
        ScriptRoute route =
            library_test::route(library_test::rendered("european_call_k100_1y"),
                                library_test::black_scholes(100.0, 0.03, 0.01, 0.2));
        route.name = "threads test";
        auto priced = [&](int threads)
        {
            PricingSettings settings;
            settings.mc_paths = 20000;
            settings.mc_seed = 3;
            settings.mc_threads = threads;
            settings.mc_device = ComputeDevice::Cpu;
            return price_by_script(route, settings, true);
        };
        const PricingResult one = priced(1), four = priced(4);
        EXPECT_EQ(one.npv, four.npv);
        ASSERT_TRUE(one.greeks.delta && four.greeks.delta);
        EXPECT_EQ(*one.greeks.delta, *four.greeks.delta);
        EXPECT_EQ(*one.greeks.vega, *four.greeks.vega);
        EXPECT_EQ(*one.greeks.rho, *four.greeks.rho);
        EXPECT_EQ(*one.greeks.delta_std_error, *four.greeks.delta_std_error);
    }

    // ---- Reproducibility ---------------------------------------------------

    TEST(LookbackMC, ReproducibleWithSeed)
    {
        const PricingResult p1 = price_case("fixed_lookback_call_k100_1y", sigma, 100000, 11);
        const PricingResult p2 = price_case("fixed_lookback_call_k100_1y", sigma, 100000, 11);
        EXPECT_EQ(p1.npv, p2.npv);
        EXPECT_EQ(p1.mc_std_error, p2.mc_std_error);
    }

    // ---- The script route's delta ------------------------------------------
    // Started today, the product's first event (its strike and running
    // maximum) is fixed on today's spot, and the bumped runs hold it fixed,
    // as the site does: the route's delta is the derivative of the price in
    // the model's spot alone, the fixing held. Against the central
    // difference of prices on common random numbers.
    TEST(LookbackMC, DeltaIsTheBumpOfTheSpotWithTheFixingHeld)
    {
        const auto &c = library_test::rendered("fixed_lookback_call_k100_1y");
        auto priced = [&](Real spot, bool greeks)
        {
            ScriptRoute route = library_test::route(c, library_test::black_scholes(spot, r, q, sigma));
            route.historical_fixings = {{c.valuation, {S0}}};
            PricingSettings s = library_test::paths(1 << 17, 9);
            s.mc_device = ComputeDevice::Cpu;
            return price_by_script(route, s, greeks);
        };
        const PricingResult base = priced(S0, true);
        const Real fd = (priced(S0 + 0.5, false).npv - priced(S0 - 0.5, false).npv) / 1.0;
        ASSERT_TRUE(base.greeks.delta.has_value());
        EXPECT_NEAR(*base.greeks.delta, fd, 4.0 * base.greeks.delta_std_error.value_or(0.0) + 2e-3) << "bump " << fd;
    }

} // namespace quantModeling
