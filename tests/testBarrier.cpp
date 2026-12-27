// Barriers by Monte Carlo as the site prices them: the product library's
// up-and-out call and down-and-in put (api/app/product_library, checked at
// every close), rendered on one year from 2026-06-01 (tests/library_cases),
// on the script route under Black-Scholes (blueprint WP 36 lot 6; the other
// single barriers and rebates have no template, so no Monte Carlo of theirs
// is tested here, the maintainer's choice of 2026-12-12). The oracle of the
// discrete contract is the PDE on the same closes.

#include <gtest/gtest.h>

#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"

#include <cmath>

namespace quantModeling
{
    namespace
    {
        constexpr Real S0 = 100.0;
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real sigma = 0.20;

        PricingResult price_case(const std::string &id, int n_paths = 200000, int seed = 42, bool greeks = false)
        {
            const auto c = library_test::rendered(id);
            EXPECT_DOUBLE_EQ(library_test::maturity(c), 1.0) << id;
            PricingSettings s = library_test::paths(n_paths, seed);
            s.mc_device = ComputeDevice::Cpu;
            return price_by_script(library_test::route(c, library_test::black_scholes(S0, r, q, sigma)), s, greeks);
        }

        Real vanilla(bool is_call)
        {
            VanillaBSInput in{S0, 100.0, 1.0, r, q, sigma, is_call};
            return default_registry()
                .price({InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                        PricingInput{in}})
                .npv;
        }

        /// The discrete contract by the PDE: a flat local vol, monitored on
        /// the template's closes (every event after today's).
        PricingResult pde_on_closes(const std::string &id, Real upper, Real lower, bool knock_in, bool is_call)
        {
            const auto c = library_test::rendered(id);
            std::vector<Time> closes = library_test::event_times(c.script, c.valuation);
            closes.erase(closes.begin());
            PdeLocalVolInput in;
            in.spot = S0;
            in.rate = r;
            in.dividend = q;
            in.surface = {{20.0, 500.0}, {0.01, 2.0}, {sigma, sigma, sigma, sigma}};
            in.is_call = is_call;
            in.strike = 100.0;
            in.maturity = closes.back();
            in.upper_barrier = upper;
            in.lower_barrier = lower;
            in.knock_in = knock_in;
            in.monitoring_dates = closes;
            in.space_steps = 800;
            in.time_steps = 400;
            in.compute_greeks = true;
            return price_pde_local_vol(in);
        }
    } // namespace

    TEST(BarrierMC, UpAndOutCallIsTheDiscreteContract)
    {
        const PricingResult mc = price_case("up_and_out_call_k100_b130_1y", 200000, 3);
        const PricingResult pde = pde_on_closes("up_and_out_call_k100_b130_1y", 130.0, 0.0, false, true);
        EXPECT_NEAR(mc.npv, pde.npv, 4.0 * mc.mc_std_error + 2e-3) << mc.diagnostics;
    }

    TEST(BarrierMC, UpAndOutCallGreeksAreThePdes)
    {
        // The knock-outs conditioned on (knockOutAbove): the adjoint delta
        // is the PDE's.
        const PricingResult mc = price_case("up_and_out_call_k100_b130_1y", 50000, 7, true);
        const PricingResult pde = pde_on_closes("up_and_out_call_k100_b130_1y", 130.0, 0.0, false, true);
        ASSERT_TRUE(mc.greeks.delta && pde.greeks.delta);
        ASSERT_TRUE(mc.greeks.gamma && mc.greeks.vega && mc.greeks.rho);
        EXPECT_NEAR(*mc.greeks.delta, *pde.greeks.delta, 4.0 * mc.greeks.delta_std_error.value_or(0.0) + 2e-3);
    }

    TEST(BarrierMC, DownAndInPutIsTheDiscreteContract)
    {
        const PricingResult mc = price_case("down_and_in_put_k100_b70_1y", 200000, 5);
        const PricingResult pde = pde_on_closes("down_and_in_put_k100_b70_1y", 0.0, 70.0, true, false);
        EXPECT_GT(mc.npv, 0.0);
        EXPECT_NEAR(mc.npv, pde.npv, 4.0 * mc.mc_std_error + 2e-3) << mc.diagnostics;
    }

    TEST(BarrierMC, BarrierPriceLessThanVanilla)
    {
        EXPECT_LT(price_case("up_and_out_call_k100_b130_1y").npv, vanilla(true));
        EXPECT_LT(price_case("down_and_in_put_k100_b70_1y").npv, vanilla(false));
    }

    TEST(BarrierMC, FarBarriersApproachTheirLimits)
    {
        // A knock-out ten times the spot is never touched: the vanilla. A
        // knock-in at a hundredth of it never happens: nothing.
        const PricingResult out = price_case("up_and_out_call_k100_b1000_1y");
        EXPECT_NEAR(out.npv, vanilla(true), 4.0 * out.mc_std_error);
        EXPECT_LT(price_case("down_and_in_put_k100_b1_1y").npv, 1e-8);
    }

    TEST(BarrierMC, Reproducibility)
    {
        const PricingResult a = price_case("up_and_out_call_k100_b130_1y", 50000, 7);
        const PricingResult b = price_case("up_and_out_call_k100_b130_1y", 50000, 7);
        EXPECT_EQ(a.npv, b.npv);
        EXPECT_EQ(a.mc_std_error, b.mc_std_error);
    }

} // namespace quantModeling
