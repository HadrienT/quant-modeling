#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/equity/simulatable_asian.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/utils/stats.hpp"

#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include <Eigen/Core>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        double bs_call(double S, double K, double r, double q, double v, double T)
        {
            const double sd = v * std::sqrt(T);
            const double d1 = (std::log(S / K) + (r - q + 0.5 * v * v) * T) / sd;
            return S * std::exp(-q * T) * norm_cdf(d1) -
                   K * std::exp(-r * T) * norm_cdf(d1 - sd);
        }

        PricingSettings mc_settings()
        {
            PricingSettings s;
            s.mc_paths = 200000;
            s.mc_seed = 20240603;
            s.mc_antithetic = true;
            return s;
        }

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2024-06-03")};
        }
    } // namespace

    // ── 1. a scripted European call vs the closed form ──────────────────────

    TEST(ScriptParity, EuropeanCallMatchesBlackScholes)
    {
        const double S0 = 100, K = 105, r = 0.03, q = 0.01, v = 0.2;
        ScriptedProduct<Real> prod("2025-06-03\n    pays max(spot() - 105, 0)\n",
                                   ctx());
        BlackScholesSimModel<Real> model(S0, r, q, v);
        const auto res = simulate<Real>(prod, model, mc_settings());

        const double T = prod.timeline().front();
        EXPECT_NEAR(res.npv(), bs_call(S0, K, r, q, v, T), 4.0 * res.std_error());
        EXPECT_GT(res.std_error(), 0.0);
    }

    // ── 2. a scripted arithmetic Asian vs SimulatableAsian, same paths ──────

    TEST(ScriptParity, ArithmeticAsianMatchesSimulatableAsianPathForPath)
    {
        const double S0 = 100, K = 100, r = 0.05, q = 0.0, v = 0.25;
        const std::string src =
            "2024-09-01\n    acc = spot()\n"
            "2024-12-01\n    acc = acc + spot()\n"
            "2025-03-01\n    acc = acc + spot()\n"
            "2025-06-01\n    acc = acc + spot()\n"
            "2025-09-01\n    acc = acc + spot()\n    pays max(acc / 5 - 100, 0)\n";

        ScriptedProduct<Real> script(src, ctx());
        const TimeLine &tl = script.timeline();
        ASSERT_EQ(tl.size(), 5u);

        SimulatableAsian<Real> ref(std::vector<Time>(tl.begin(), tl.end()), K,
                                   /*is_call=*/true, /*geometric=*/false);

        BlackScholesSimModel<Real> m1(S0, r, q, v), m2(S0, r, q, v);
        const auto a = simulate<Real>(script, m1, mc_settings());
        const auto b = simulate<Real>(ref, m2, mc_settings());

        // identical model, settings and timeline -> identical paths and payoffs
        EXPECT_NEAR(a.npv(), b.npv(), 1e-9 + 1e-10 * std::abs(b.npv()));
        EXPECT_NEAR(a.std_error(), b.std_error(), 1e-12);
    }

    TEST(ScriptParity, DfMatchesFlatRateDiscountFactor)
    {
        // A fixed cash flow, paid via df() to a maturity strictly after the
        // event's own date -- no spot() at all, so every path gives exactly
        // the same value: an exact-precision oracle, not an MC-noise-bounded
        // one. NodePays deflates by that EVENT's own numeraire, and df()
        // then re-discounts from there to the later maturity -- the two
        // exponentials collapse to plain notional * exp(-r * T_maturity),
        // independent of which event date the flow happens to be observed
        // from.
        const double S0 = 100, r = 0.03, q = 0.0, v = 0.2;
        ScriptedProduct<Real> prod(
            "2025-06-03\n    pays 1000 * df(2026-06-03)\n", ctx());
        BlackScholesSimModel<Real> model(S0, r, q, v);

        PricingSettings s;
        s.mc_paths = 100;
        s.mc_seed = 1;
        const auto res = simulate<Real>(prod, model, s);

        const Time T_mat = ctx().t(Date::from_iso("2026-06-03"));
        const double expected = 1000.0 * std::exp(-r * T_mat);
        EXPECT_NEAR(res.npv(), expected, 1e-6);
        EXPECT_NEAR(res.std_error(), 0.0, 1e-12);
    }

    TEST(ScriptParity, DfDiscountsADeferredSettlementPayoff)
    {
        // A European call observed at T_obs but cash-settled a year later,
        // at T_settle: PV = (ordinary BS call PV observed at T_obs) times
        // the extra period's discount factor -- df() is deterministic given
        // a flat r, so it factors straight out of the expectation.
        const double S0 = 100, K = 105, r = 0.03, q = 0.01, v = 0.2;
        ScriptedProduct<Real> prod(
            "2025-06-03\n    pays max(spot() - 105, 0) * df(2026-06-03)\n",
            ctx());
        BlackScholesSimModel<Real> model(S0, r, q, v);
        const auto res = simulate<Real>(prod, model, mc_settings());

        const Time T_obs = prod.timeline().front();
        const Time T_settle = ctx().t(Date::from_iso("2026-06-03"));
        const double extra_df = std::exp(-r * (T_settle - T_obs));
        const double expected = bs_call(S0, K, r, q, v, T_obs) * extra_df;
        EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error());
    }

    // ── historical fixings: an event on or before the valuation date is
    // replayed once, against a caller-supplied fixing, and only its
    // variable state carries into the future (WP 16e) ───────────────────────

    TEST(ScriptParity, HistoricalFixingSeedsAVariableTheFuturePayoffReads)
    {
        // A call whose strike was fixed before today, at a historical spot
        // of 90 -- struck below today's S0 = 100, so this is exactly
        // bs_call(S0, K=90, ...) with K sourced from a fixing instead of a
        // script literal.
        const double S0 = 100, r = 0.03, q = 0.01, v = 0.2;
        const std::string src = "2024-01-03\n    k = spot()\n"
                                "2025-06-03\n    pays max(spot() - k, 0)\n";
        const std::map<Date, std::vector<double>> fixings{
            {Date::from_iso("2024-01-03"), {90.0}}};

        ScriptedProduct<Real> prod(src, ctx(), {}, fixings);
        ASSERT_EQ(prod.timeline().size(), 1u); // the historical event isn't simulated

        BlackScholesSimModel<Real> model(S0, r, q, v);
        const auto res = simulate<Real>(prod, model, mc_settings());

        const double T = prod.timeline().front();
        EXPECT_NEAR(res.npv(), bs_call(S0, 90.0, r, q, v, T),
                    4.0 * res.std_error());
    }

    TEST(ScriptParity, MissingHistoricalFixingThrows)
    {
        const std::string src =
            "2024-01-03\n    k = spot()\n2025-06-03\n    pays max(spot() - k, 0)\n";
        EXPECT_THROW((ScriptedProduct<Real>(src, ctx(), {}, {})), InvalidInput);
    }

    TEST(ScriptParity, DfInsideAHistoricalEventThrowsAtConstruction)
    {
        const std::string src =
            "2024-01-03\n    x = df(2025-01-01)\n2025-06-03\n    pays x\n";
        EXPECT_THROW((ScriptedProduct<Real>(src, ctx(), {}, {})), InvalidInput);
    }

    TEST(ScriptParity, HistoricalPaysIsASunkCostNotCountedToday)
    {
        // The 500 paid before the valuation date already happened; only the
        // 1000 paid in the future is part of today's price.
        const std::string src = "2024-01-03\n    pays 500\n2025-06-03\n    pays 1000\n";
        const std::map<Date, std::vector<double>> fixings{
            {Date::from_iso("2024-01-03"), {}}};

        ScriptedProduct<Real> prod(src, ctx(), {}, fixings);
        BlackScholesSimModel<Real> model(100.0, 0.03, 0.0, 0.2);

        PricingSettings s;
        s.mc_paths = 100;
        s.mc_seed = 1;
        const auto res = simulate<Real>(prod, model, s);

        const double T = prod.timeline().front();
        EXPECT_NEAR(res.npv(), 1000.0 * std::exp(-0.03 * T), 1e-6);
    }

} // namespace quantModeling
