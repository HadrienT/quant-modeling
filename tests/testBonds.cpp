#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"

#include <cmath>
#include <string>
#include <vector>

namespace quantModeling
{

    TEST(Bonds, ZeroCouponFlatRate)
    {
        ZeroCouponBondInput in{};
        in.maturity = 2.0;
        in.rate = 0.03;
        in.notional = 1000.0;

        PricingRequest request{
            InstrumentKind::ZeroCouponBond,
            ModelKind::FlatRate,
            EngineKind::Analytic,
            PricingInput{in}};

        const PricingResult res = default_registry().price(request);
        const Real expected = in.notional * std::exp(-in.rate * in.maturity);

        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(Bonds, ZeroCouponCurveLogLinear)
    {
        ZeroCouponBondInput in{};
        in.maturity = 2.0;
        in.rate = 0.02;
        in.notional = 1000.0;
        in.discount_times = {1.0, 3.0};
        in.discount_factors = {0.97, 0.90};

        PricingRequest request{
            InstrumentKind::ZeroCouponBond,
            ModelKind::FlatRate,
            EngineKind::Analytic,
            PricingInput{in}};

        const PricingResult res = default_registry().price(request);

        const Real log_df = 0.5 * (std::log(0.97) + std::log(0.90));
        const Real df = std::exp(log_df);
        const Real expected = in.notional * df;

        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(Bonds, FixedRateCurveSinglePoint)
    {
        FixedRateBondInput in{};
        in.maturity = 1.0;
        in.rate = 0.02;
        in.coupon_rate = 0.05;
        in.coupon_frequency = 1;
        in.notional = 100.0;
        in.discount_times = {1.0};
        in.discount_factors = {0.96};

        PricingRequest request{
            InstrumentKind::FixedRateBond,
            ModelKind::FlatRate,
            EngineKind::Analytic,
            PricingInput{in}};

        const PricingResult res = default_registry().price(request);

        const Real coupon = in.notional * in.coupon_rate * 1.0;
        const Real expected = (coupon + in.notional) * in.discount_factors.front();

        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    // ── Duration, convexity and DV01 (#822) ─────────────────────────────────
    //
    // The library's units: the rate is continuous; the modified duration, the
    // convexity and the DV01 are to the yield y compounded as often as the
    // coupon is paid (once a year for a zero coupon), 1 + y / f = e^{r / f};
    // the convexity is P'' / P, in years squared, with no factor 1/2; the DV01
    // is the money lost when y rises by one basis point.

    namespace
    {
        struct BondCase
        {
            bool zero_coupon;
            Real maturity, rate, coupon;
            int frequency;
            Real notional = 100.0;

            std::string tag() const
            {
                return std::string(zero_coupon ? "zero coupon" : "fixed") + " T=" + std::to_string(maturity) +
                       " r=" + std::to_string(rate) + " c=" + std::to_string(coupon) +
                       " f=" + std::to_string(frequency);
            }
        };

        PricingResult price_bond(const BondCase &b, const std::vector<Time> &times = {},
                                 const std::vector<Real> &factors = {})
        {
            if (b.zero_coupon)
                return default_registry().price(
                    {InstrumentKind::ZeroCouponBond, ModelKind::FlatRate, EngineKind::Analytic,
                     PricingInput{ZeroCouponBondInput{b.maturity, b.rate, b.notional, times, factors}}});
            return default_registry().price(
                {InstrumentKind::FixedRateBond, ModelKind::FlatRate, EngineKind::Analytic,
                 PricingInput{FixedRateBondInput{b.maturity, b.rate, b.coupon, b.frequency, b.notional, times, factors}}});
        }

        std::vector<BondCase> bond_cases()
        {
            std::vector<BondCase> out;
            for (const Real T : {0.25, 1.0, 2.0, 10.0, 30.0})
                for (const Real r : {-0.01, 0.0, 0.05, 0.12})
                {
                    out.push_back({true, T, r, 0.0, 1});
                    for (const Real c : {0.0, 0.03, 0.10})
                        for (const int f : {1, 2, 4})
                            out.push_back({false, T, r, c, f});
                }
            return out;
        }
    } // namespace

    TEST(BondAnalytics, HullTable46AndExample45)
    {
        // Hull 11e, section 4.10: 3 years, 10 % semiannual, 12 % continuous.
        // Printed: price 94.213, duration 2.653, the yield compounded
        // semiannually 12.3673 %, modified duration 2.499, and 93.978 once
        // that yield is up by 10 bp. Each within its last printed digit.
        const PricingResult res = price_bond({false, 3.0, 0.12, 0.10, 2});
        const BondAnalytics &a = res.bond_analytics;
        EXPECT_NEAR(res.npv, 94.213, 5e-4);
        EXPECT_NEAR(*a.macaulay_duration, 2.653, 5e-4);
        EXPECT_NEAR(*a.modified_duration, 2.499, 6e-4); // 2.49853: the book divides its rounded 2.653
        EXPECT_NEAR(res.npv - 10.0 * *a.dv01, 93.978, 6e-4);
        // y itself, from the ratio of the two durations.
        EXPECT_NEAR(2.0 * (*a.macaulay_duration / *a.modified_duration - 1.0), 0.123673, 5e-7);
    }

    TEST(BondAnalytics, AreTheDerivativesOfThePriceInItsYield)
    {
        for (const BondCase &b : bond_cases())
        {
            const PricingResult res = price_bond(b);
            const BondAnalytics &a = res.bond_analytics;
            ASSERT_TRUE(a.macaulay_duration && a.modified_duration && a.convexity && a.dv01) << b.tag();
            const Real f = b.frequency;
            const Real y = f * std::expm1(b.rate / f);
            const auto at_yield = [&](Real yield)
            {
                BondCase x = b;
                x.rate = f * std::log1p(yield / f);
                return price_bond(x).npv;
            };
            const auto at_rate = [&](Real rate)
            {
                BondCase x = b;
                x.rate = rate;
                return price_bond(x).npv;
            };
            // Five-point differences at h = 0.01 / (T + 4): truncation at most
            // (h (T + 4))^4 / 30 = 3e-10 relative on the slope, a third of it
            // on the curvature, whose rounding is 5 eps / (h^2 convexity), 6e-10
            // at T = 0.25.
            const Real h = 0.01 / (b.maturity + 4.0);
            const auto slope = [h](auto &&p, Real x)
            { return (8.0 * (p(x + h) - p(x - h)) - (p(x + 2.0 * h) - p(x - 2.0 * h))) / (12.0 * h); };
            const auto curvature = [h](auto &&p, Real x)
            {
                return (16.0 * (p(x + h) + p(x - h)) - (p(x + 2.0 * h) + p(x - 2.0 * h)) - 30.0 * p(x)) /
                       (12.0 * h * h);
            };
            const Real dy = slope(at_yield, y);
            EXPECT_NEAR(*a.macaulay_duration / (-slope(at_rate, b.rate) / res.npv), 1.0, 5e-10) << b.tag();
            EXPECT_NEAR(*a.modified_duration / (-dy / res.npv), 1.0, 5e-10) << b.tag();
            EXPECT_NEAR(*a.dv01 / (-dy * 1e-4), 1.0, 5e-10) << b.tag();
            EXPECT_NEAR(*a.convexity / (curvature(at_yield, y) / res.npv), 1.0, 1e-9) << b.tag();
        }
    }

    TEST(BondAnalytics, ZeroCouponAndZeroRateLimits)
    {
        for (const Real T : {0.25, 2.0, 30.0})
            for (const Real r : {-0.01, 0.0, 0.05})
            {
                // One flow: the duration is the maturity, whichever route.
                const BondAnalytics z = price_bond({true, T, r, 0.0, 1}).bond_analytics;
                const BondAnalytics c = price_bond({false, T, r, 0.0, 1}).bond_analytics;
                EXPECT_DOUBLE_EQ(*z.macaulay_duration, T);
                EXPECT_NEAR(*c.macaulay_duration, T, 1e-14 * T);
                EXPECT_NEAR(*c.dv01, *z.dv01, 1e-14 * *z.dv01);
                EXPECT_NEAR(*c.convexity, *z.convexity, 1e-14 * *z.convexity);
            }
        // Nothing discounted: 2 years, 6 % a year, flows 6 and 106 by hand.
        const BondAnalytics a = price_bond({false, 2.0, 0.0, 0.06, 1}).bond_analytics;
        EXPECT_NEAR(*a.macaulay_duration, (6.0 + 2.0 * 106.0) / 112.0, 1e-15);
        EXPECT_NEAR(*a.dv01, 218.0 * 1e-4, 1e-16);
        EXPECT_NEAR(*a.convexity, (2.0 * 6.0 + 6.0 * 106.0) / 112.0, 1e-14);
    }

    // On a curve the Macaulay duration is to a parallel shift of the
    // continuous zero rates (Fisher-Weil). The other three divide by the flat
    // rate's e^{r / f}, which is not this bond's yield: issue #831.
    TEST(BondAnalytics, MacaulayDurationOnACurveIsToAParallelShift)
    {
        const std::vector<Time> times{0.5, 1.0, 2.0, 5.0};
        const std::vector<Real> factors{0.985, 0.968, 0.925, 0.79};
        const auto shifted = [&](const BondCase &b, Real h)
        {
            std::vector<Real> f = factors;
            for (std::size_t i = 0; i < f.size(); ++i)
                f[i] *= std::exp(-h * times[i]);
            return price_bond(b, times, f);
        };
        for (const BondCase &b : {BondCase{true, 4.0, 0.03, 0.0, 1}, BondCase{false, 5.0, 0.03, 0.06, 2}})
        {
            const PricingResult res = shifted(b, 0.0);
            const Real h = 1e-4; // truncation (hT)^2 / 6 = 4e-8 relative
            const Real slope = (shifted(b, h).npv - shifted(b, -h).npv) / (2.0 * h);
            EXPECT_NEAR(*res.bond_analytics.macaulay_duration / (-slope / res.npv), 1.0, 5e-8) << b.tag();
        }
    }

    // A short position: the long one's durations and convexity, minus its DV01.
    TEST(BondAnalytics, AShortPositionHasTheLongOnesDurations)
    {
        for (const bool zero : {true, false})
        {
            BondCase b{zero, 3.0, 0.05, 0.04, 2};
            const BondAnalytics lng = price_bond(b).bond_analytics;
            b.notional = -b.notional;
            const BondAnalytics sht = price_bond(b).bond_analytics;
            EXPECT_DOUBLE_EQ(*sht.macaulay_duration, *lng.macaulay_duration);
            EXPECT_DOUBLE_EQ(*sht.modified_duration, *lng.modified_duration);
            EXPECT_DOUBLE_EQ(*sht.convexity, *lng.convexity);
            EXPECT_DOUBLE_EQ(*sht.dv01, -*lng.dv01);
        }
    }

    TEST(Bonds, InvalidContractsAreRefused)
    {
        for (const Real T : {-1.0, 0.0, std::nan("")})
        {
            EXPECT_THROW(price_bond({true, T, 0.03, 0.0, 1}), InvalidInput) << T;
            EXPECT_THROW(price_bond({false, T, 0.03, 0.05, 1}), InvalidInput) << T;
        }
        EXPECT_THROW(price_bond({true, 1.0, 0.03, 0.0, 1, 0.0}), InvalidInput);
        EXPECT_THROW(price_bond({false, 1.0, 0.03, 0.05, 1, 0.0}), InvalidInput);
        EXPECT_THROW(price_bond({false, 1.0, 0.03, -0.01, 1}), InvalidInput);
        EXPECT_THROW(price_bond({false, 1.0, 0.03, 0.05, 0}), InvalidInput);
    }

} // namespace quantModeling
