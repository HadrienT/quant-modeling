#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/cds.hpp"
#include "quantModeling/instruments/credit/standard_cds.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/models/credit/intensity.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace quantModeling
{
    namespace
    {
        /// An upward-sloping Treasury-like curve, bootstrapped from par yields,
        /// so the tests do not only run on a flat rate.
        DiscountCurve sloped_curve()
        {
            return bootstrap_curve({{0.25, 0.040}, {0.5, 0.041}},
                                   {make_semiannual_bond_quote(1.0, 0.042),
                                    make_semiannual_bond_quote(2.0, 0.043),
                                    make_semiannual_bond_quote(5.0, 0.045),
                                    make_semiannual_bond_quote(10.0, 0.047)});
        }

        /// Protection leg by brute force: Σ DF(mid) (S(t_k) - S(t_{k+1})) on a
        /// fine grid — independent of the closed-form piecewise integration.
        Real protection_by_quadrature(Time T, const DiscountCurve &dc, const CreditCurve &cc,
                                      Real recovery, int steps)
        {
            Real sum = 0.0;
            const Time h = T / steps;
            for (int k = 0; k < steps; ++k)
            {
                const Time a = k * h, b = a + h;
                sum += dc.discount(0.5 * (a + b)) * (cc.survival(a) - cc.survival(b));
            }
            return (1.0 - recovery) * sum;
        }
    } // namespace

    // ── CreditCurve ──────────────────────────────────────────────────────────

    TEST(CreditCurve, FlatHazardGivesExponentialSurvival)
    {
        const CreditCurve c(0.02);
        EXPECT_NEAR(c.survival(5.0), std::exp(-0.1), 1e-15);
        EXPECT_NEAR(c.survival(30.0), std::exp(-0.6), 1e-15);
        EXPECT_DOUBLE_EQ(c.survival(0.0), 1.0);
        EXPECT_DOUBLE_EQ(c.hazard(12.0), 0.02);
    }

    TEST(CreditCurve, PiecewiseSurvivalIsContinuousAndIntegratesTheHazard)
    {
        const CreditCurve c({1.0, 3.0, 5.0}, {0.01, 0.02, 0.04});
        EXPECT_NEAR(c.survival(1.0), std::exp(-0.01), 1e-15);
        EXPECT_NEAR(c.survival(3.0), std::exp(-0.01 - 0.04), 1e-15);
        EXPECT_NEAR(c.survival(4.0), std::exp(-0.05 - 0.04), 1e-15);
        EXPECT_NEAR(c.survival(7.0), std::exp(-0.05 - 0.08 - 0.08), 1e-15); // flat past 5Y
        EXPECT_NEAR(c.survival(3.0 - 1e-12), c.survival(3.0 + 1e-12), 1e-12);
        EXPECT_DOUBLE_EQ(c.hazard(3.0), 0.02); // right end belongs to its segment
        EXPECT_DOUBLE_EQ(c.hazard(3.5), 0.04);
        EXPECT_NEAR(c.conditional_default_probability(3.0, 5.0), 1.0 - std::exp(-0.08), 1e-14);
    }

    TEST(CreditCurve, RejectsNegativeHazardAndBadPillars)
    {
        EXPECT_THROW(CreditCurve({1.0, 2.0}, {0.01, -0.001}), InvalidInput);
        EXPECT_THROW(CreditCurve({1.0, 1.0}, {0.01, 0.01}), InvalidInput);
        EXPECT_THROW(CreditCurve({}, {}), InvalidInput);
    }

    // ── CDS legs ─────────────────────────────────────────────────────────────

    TEST(CDS, ScheduleRollsBackFromMaturityWithAShortFirstPeriod)
    {
        const CreditDefaultSwap cds = make_cds(1.1, 0.01, 4);
        ASSERT_EQ(cds.payment_times.size(), 5u);
        EXPECT_NEAR(cds.payment_times.front(), 0.1, 1e-12);
        EXPECT_NEAR(cds.accruals.front(), 0.1, 1e-12);
        EXPECT_NEAR(cds.payment_times.back(), 1.1, 1e-15);
        Real total = 0.0;
        for (Real a : cds.accruals)
            total += a;
        EXPECT_NEAR(total, 1.1, 1e-12);
    }

    TEST(CDS, NoDefaultRiskMeansNoProtectionAndARisklessAnnuity)
    {
        const DiscountCurve dc = sloped_curve();
        const CreditDefaultSwap cds = make_cds(5.0, 0.01);
        const CdsLegs legs = cds_legs(cds, dc, CreditCurve(0.0), 0.4);
        Real annuity = 0.0;
        for (std::size_t i = 0; i < cds.payment_times.size(); ++i)
            annuity += cds.accruals[i] * dc.discount(cds.payment_times[i]);
        EXPECT_DOUBLE_EQ(legs.protection, 0.0);
        EXPECT_NEAR(legs.risky_annuity, annuity, 1e-14);
    }

    // The credit triangle s = λ (1 - R) holds exactly for a flat hazard at a
    // zero rate, even with quarterly payments: with accrued-on-default the
    // premium leg of each period is ∫ S(t) dt (integration by parts).
    TEST(CDS, FlatHazardAtZeroRateParSpreadIsExactlyTheCreditTriangle)
    {
        const DiscountCurve dc(0.0);
        for (const Real lambda : {0.005, 0.02, 0.08})
        {
            const CdsLegs legs = cds_legs(make_cds(5.0, 0.0, 4), dc, CreditCurve(lambda), 0.4);
            EXPECT_NEAR(legs.par_spread(), lambda * 0.6, 1e-14) << lambda;
        }
    }

    // At a positive rate, premiums paid at the end of each period instead of
    // continuously lift the spread by ≈ r Δ / 2 relative: the error against
    // the triangle is first order in the payment period Δ, so going from
    // quarterly to weekly divides it by 13.
    TEST(CDS, CreditTriangleErrorIsFirstOrderInThePaymentPeriod)
    {
        const DiscountCurve dc = sloped_curve();
        for (const Real lambda : {0.005, 0.02, 0.08})
        {
            const Real target = lambda * 0.6;
            const Real quarterly =
                cds_legs(make_cds(5.0, 0.0, 4), dc, CreditCurve(lambda), 0.4).par_spread() - target;
            const Real weekly =
                cds_legs(make_cds(5.0, 0.0, 52), dc, CreditCurve(lambda), 0.4).par_spread() - target;
            EXPECT_GT(quarterly, 0.0);
            EXPECT_NEAR(quarterly / weekly, 13.0, 0.1) << lambda;
            EXPECT_LT(quarterly / target, 0.01); // under 1% of the spread
        }
    }

    TEST(CDS, ProtectionLegMatchesBruteForceQuadrature)
    {
        const DiscountCurve dc = sloped_curve();
        const CreditCurve cc({1.0, 3.0, 7.0}, {0.01, 0.025, 0.04});
        const CdsLegs legs = cds_legs(make_cds(7.0, 0.0), dc, cc, 0.35);
        EXPECT_NEAR(legs.protection, protection_by_quadrature(7.0, dc, cc, 0.35, 200000), 1e-9);
    }

    TEST(CDS, BuyerAndSellerAreMirrorImages)
    {
        const DiscountCurve dc(0.03);
        const CreditCurve cc(0.03);
        const CreditDefaultSwap buyer = make_cds(5.0, 0.01, 4, 1e7, true);
        const CreditDefaultSwap seller = make_cds(5.0, 0.01, 4, 1e7, false);
        const CdsLegs legs = cds_legs(buyer, dc, cc, 0.4);
        EXPECT_DOUBLE_EQ(cds_npv(buyer, legs), -cds_npv(seller, legs));
        EXPECT_GT(cds_npv(buyer, legs), 0.0); // 100bp paid for ~180bp of risk
    }

    TEST(CDS, EngineThroughTheVisitorMatchesTheLegs)
    {
        const DiscountCurve dc = sloped_curve();
        const CreditCurve cc({2.0, 5.0}, {0.015, 0.03});
        auto model = std::make_shared<IntensityModel>(dc, cc, 0.4);
        PricingContext ctx{MarketView{}, PricingSettings{}, model};
        CdsAnalyticEngine engine(ctx);
        const CreditDefaultSwap cds = make_cds(5.0, 0.012, 4, 1e6);
        cds.accept(engine);
        EXPECT_NEAR(engine.results().npv, cds_npv(cds, cds_legs(cds, dc, cc, 0.4)), 1e-9);
    }

    // ── Bootstrap ────────────────────────────────────────────────────────────

    // The defining property: every input CDS reprices to zero at its spread.
    TEST(CreditBootstrap, EveryQuoteRepricesAtPar)
    {
        const DiscountCurve dc = sloped_curve();
        const std::vector<CdsQuote> quotes = {
            {1.0, 0.0060}, {3.0, 0.0085}, {5.0, 0.0110}, {7.0, 0.0125}, {10.0, 0.0140}};
        const CreditCurve cc = bootstrap_credit_curve(quotes, dc, 0.4);
        ASSERT_EQ(cc.times().size(), quotes.size());
        for (const CdsQuote &q : quotes)
        {
            const CdsLegs legs = cds_legs(make_cds(q.maturity, q.spread), dc, cc, 0.4);
            EXPECT_NEAR(legs.par_spread(), q.spread, 1e-12) << q.maturity;
        }
        for (Real h : cc.hazards())
            EXPECT_GE(h, 0.0);
        EXPECT_GT(cc.survival(3.0), cc.survival(5.0));
    }

    TEST(CreditBootstrap, AFlatSpreadCurveGivesAFlatHazard)
    {
        const DiscountCurve dc(0.04);
        const CreditCurve cc =
            bootstrap_credit_curve({{1.0, 0.01}, {3.0, 0.01}, {5.0, 0.01}, {10.0, 0.01}}, dc, 0.4);
        for (Real h : cc.hazards())
            EXPECT_NEAR(h, cc.hazards().front(), 2e-6);
        EXPECT_NEAR(flat_hazard_from_spread(5.0, 0.01, dc, 0.4), 0.01 / 0.6, 1e-4);
    }

    TEST(CreditBootstrap, ASteeplyFallingCurveIsReportedNotFloored)
    {
        const DiscountCurve dc(0.04);
        EXPECT_THROW(bootstrap_credit_curve({{1.0, 0.05}, {2.0, 0.005}}, dc, 0.4), InvalidInput);
        EXPECT_THROW(bootstrap_credit_curve({{1.0, 0.01}, {1.0, 0.02}}, dc, 0.4), InvalidInput);
        EXPECT_THROW(bootstrap_credit_curve({}, dc, 0.4), InvalidInput);
    }

    // A higher recovery assumption must be compensated by more default risk
    // to produce the same spread: λ ≈ s / (1 - R).
    TEST(CreditBootstrap, HazardRisesWithTheRecoveryAssumption)
    {
        const DiscountCurve dc(0.04);
        const Real low = flat_hazard_from_spread(5.0, 0.012, dc, 0.2);
        const Real high = flat_hazard_from_spread(5.0, 0.012, dc, 0.6);
        EXPECT_GT(high, low);
        EXPECT_NEAR(high / low, 0.8 / 0.4, 0.01);
    }

    // ── Dated contracts (#528) ───────────────────────────────────────────────

    TEST(DatedCds, SeasonedStandardLegsMatchQuadrature)
    {
        // A seasoned standard contract (61 days accrued) on a sloped discount
        // curve and a stepped hazard curve: both legs against a midpoint
        // quadrature of their definitions, the premium accrued at default
        // counted from the first period's start (O'Kane 2008, section 6.5.1).
        const DatedCds cds = make_standard_cds(Date(2009, 2, 20), Date(2014, 3, 20), 0.01);
        const CreditDefaultSwap axis = to_time_axis(cds);
        ASSERT_LT(axis.accrual_start, 0.0);
        const DiscountCurve dc = sloped_curve();
        const CreditCurve cc({0.6, 1.5, 3.0, 6.0}, {0.010, 0.018, 0.025, 0.031});
        const Real R = 0.35;
        const CdsLegs legs = cds_legs(axis, dc, cc, R);

        Real protection = 0.0, premium = 0.0;
        Time start = axis.accrual_start;
        for (std::size_t i = 0; i < axis.payment_times.size(); ++i)
        {
            const Time end = axis.period_end(i);
            const Real rate = axis.accruals[i] / (end - start);
            premium += axis.accruals[i] * dc.discount(axis.payment_times[i]) * cc.survival(end);
            const Time from = std::max(start, axis.protection_start);
            const int steps = 20000;
            const Time h = (end - from) / steps;
            for (int k = 0; k < steps; ++k)
            {
                const Time a = from + k * h, b = a + h, mid = 0.5 * (a + b);
                const Real dq = dc.discount(mid) * (cc.survival(a) - cc.survival(b));
                protection += dq;
                premium += rate * (mid - start) * dq;
            }
            start = end;
        }
        EXPECT_NEAR(legs.protection, (1.0 - R) * protection, 1e-9);
        EXPECT_NEAR(legs.risky_annuity, premium, 1e-9);
        EXPECT_NEAR(legs.accrued, 61.0 / 360.0, 1e-15);
    }

    TEST(DatedCds, EngineValueIsTheFullValueAndSidesAreOpposite)
    {
        DatedCds cds = make_standard_cds(Date(2009, 2, 20), Date(2014, 3, 20), 0.05, NullCalendar::instance(), 1e7);
        const DiscountCurve dc = sloped_curve();
        const CreditCurve cc(0.03);
        auto model = std::make_shared<IntensityModel>(dc, cc, 0.40);
        PricingContext ctx{MarketView{}, PricingSettings{}, model};
        const DatedCdsValue buyer = value_dated_cds(cds, dc, cc, 0.40);
        CdsAnalyticEngine engine(ctx);
        to_time_axis(cds).accept(engine);
        EXPECT_NEAR(engine.results().npv, buyer.full_value, 1e-8);
        cds.protection_buyer = false;
        const DatedCdsValue seller = value_dated_cds(cds, dc, cc, 0.40);
        EXPECT_NEAR(seller.full_value, -buyer.full_value, 1e-8);
        EXPECT_NEAR(seller.clean, -buyer.clean, 1e-8);
        EXPECT_EQ(seller.points_upfront, buyer.points_upfront);
        // A 500bp coupon over a 3 % hazard at 40 % recovery (about 180bp
        // fair) is paid for by the seller: negative points.
        EXPECT_LT(buyer.points_upfront, 0.0);
    }

    // The period ends of a CDS whose coupons are paid after them (#822).
    TEST(Cds, PeriodEndsOutOfOrderAreRejected)
    {
        const auto legs = [](std::vector<Time> ends, Time protection_start = 0.0)
        {
            CreditDefaultSwap cds = make_cds(1.0, 0.01, 4);
            cds.period_ends = std::move(ends);
            cds.protection_start = protection_start;
            return cds_legs(cds, DiscountCurve(0.03), CreditCurve(0.02), 0.4);
        };
        EXPECT_NO_THROW(legs({0.2, 0.45, 0.7, 0.95}));
        EXPECT_THROW(legs({0.2, 0.7, 0.45, 0.95}), InvalidInput);      // out of order
        EXPECT_THROW(legs({0.2, 0.45, 0.45, 0.95}), InvalidInput);     // an empty period
        EXPECT_THROW(legs({0.2, 0.45, 0.7, 0.95}, 0.2), InvalidInput); // ends when protection starts
        EXPECT_THROW(legs({0.2, 0.45, 0.7}), InvalidInput);            // one missing
    }

    TEST(DatedCds, InvalidSchedulesAreRejected)
    {
        // Traded the day before the maturity: no coupon left after T+1.
        EXPECT_THROW(standard_cds_schedule(Date(2014, 3, 19), Date(2014, 3, 20)), InvalidInput);
        // Not a 20 Mar/Jun/Sep/Dec.
        EXPECT_THROW(make_standard_cds(Date(2009, 2, 20), Date(2014, 3, 15), 0.01), InvalidInput);
        DatedCds gap = make_standard_cds(Date(2009, 2, 20), Date(2010, 3, 20), 0.01);
        gap.periods[2].accrual_start = gap.periods[2].accrual_start + 1;
        EXPECT_THROW(to_time_axis(gap), InvalidInput);
        DatedCds early = make_standard_cds(Date(2009, 2, 20), Date(2010, 3, 20), 0.01);
        early.step_in = early.trade_date; // risk before the curves' origin
        EXPECT_THROW(to_time_axis(early), InvalidInput);
        // The year-fraction contract still validates as before.
        CreditDefaultSwap bad = make_cds(2.0, 0.01);
        bad.accrual_start = 0.1; // after the protection start
        EXPECT_THROW(cds_legs(bad, DiscountCurve(0.03), CreditCurve(0.02), 0.4), InvalidInput);
    }

} // namespace quantModeling
