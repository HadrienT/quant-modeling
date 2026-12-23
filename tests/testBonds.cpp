#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/bond_yield.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/bond_yield_oracle.hpp"

#include <cmath>
#include <limits>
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
    // The library's units: the rate is continuous; the four numbers are at the
    // bond's own yield y, the one that gives the price back, compounded
    // coupon_frequency times a year (once for a zero coupon). At a flat rate
    // 1 + y / f = e^{r / f}; on a curve y is solved from the price (#831).
    // The convexity is P'' / P, in years squared, with no factor 1/2; the DV01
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

    namespace
    {
        /// A curve given by its continuous zero rates at ten pillars.
        struct CurveCase
        {
            std::string name;
            std::vector<Real> zero_rates;

            static const std::vector<Time> &times()
            {
                static const std::vector<Time> t{0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 20.0, 30.0};
                return t;
            }
            std::vector<Real> factors(Real shift = 0.0) const
            {
                std::vector<Real> out;
                for (std::size_t i = 0; i < times().size(); ++i)
                    out.push_back(std::exp(-(zero_rates[i] + shift) * times()[i]));
                return out;
            }
        };

        const std::vector<CurveCase> &curve_cases()
        {
            static const std::vector<CurveCase> cases{
                {"steep", {0.010, 0.011, 0.013, 0.017, 0.021, 0.028, 0.033, 0.038, 0.044, 0.046}},
                {"inverted", {0.055, 0.054, 0.051, 0.046, 0.042, 0.038, 0.036, 0.035, 0.034, 0.033}},
                {"negative", {-0.0075, -0.0075, -0.0072, -0.0065, -0.0055, -0.0035, -0.0015, 0.0005, 0.002, 0.0025}}};
            return cases;
        }

        /// Every coupon and frequency at 0.25 to 30 years; 2.4 years is no
        /// whole number of periods. The rate field is far from every curve:
        /// the price ignores it, and so must the rest.
        std::vector<BondCase> curve_bonds()
        {
            std::vector<BondCase> out;
            for (const Real T : {0.25, 1.0, 2.0, 2.4, 10.0, 30.0})
            {
                out.push_back({true, T, 0.5, 0.0, 1});
                for (const Real c : {0.0, 0.03, 0.10})
                    for (const int f : {1, 2, 4})
                        out.push_back({false, T, 0.5, c, f});
            }
            return out;
        }

        Real yield_in(const BondAnalytics &a, int f)
        {
            return f * (*a.macaulay_duration / *a.modified_duration - 1.0);
        }
    } // namespace

    TEST(BondAnalytics, HullTable42AndItsBondYield)
    {
        // Hull 11e, section 4.6: 2 years, 6 % semiannual, on the zero rates of
        // Table 4.2. Printed: price 98.39 and yield 6.76 %, both continuous
        // rates; each within its last printed digit.
        const std::vector<Time> times{0.5, 1.0, 1.5, 2.0};
        const std::vector<Real> factors{std::exp(-0.05 * 0.5), std::exp(-0.058), std::exp(-0.064 * 1.5), std::exp(-0.068 * 2.0)};
        const PricingResult res = price_bond({false, 2.0, 0.0, 0.06, 2}, times, factors);
        EXPECT_NEAR(res.npv, 98.39, 5e-3);
        EXPECT_NEAR(2.0 * std::log1p(yield_in(res.bond_analytics, 2) / 2.0), 0.0676, 5e-5);
        EXPECT_NEAR(continuous_yield({{0.5, 3.0}, {1.0, 3.0}, {1.5, 3.0}, {2.0, 103.0}}, 98.39), 0.0676, 5e-5);
    }

    TEST(BondAnalytics, OnACurveAreTheDerivativesOfThePriceInTheBondsOwnYield)
    {
        for (const CurveCase &c : curve_cases())
        {
            const DiscountCurve curve(CurveCase::times(), c.factors());
            for (const BondCase &b : curve_bonds())
            {
                const std::string tag = c.name + " " + b.tag();
                const PricingResult res = price_bond(b, CurveCase::times(), c.factors());
                const BondAnalytics &a = res.bond_analytics;
                ASSERT_TRUE(a.macaulay_duration && a.modified_duration && a.convexity && a.dv01) << tag;
                const auto flows = bond_yield_oracle::payments(b.maturity, b.coupon, b.frequency, b.notional);
                const long double price = bond_yield_oracle::price_on(flows, [&](Real t)
                                                                      { return curve.discount(t); });
                EXPECT_NEAR(res.npv / static_cast<Real>(price), 1.0, 1e-14) << tag;

                // Five-point differences: 3e-10 of truncation, a third of it on
                // the convexity (the oracle's bound; 2.7e-10 and 1.0e-10 measured).
                const auto d = bond_yield_oracle::numbers(flows, b.frequency, price);
                EXPECT_NEAR(yield_in(a, b.frequency), d.yield, 2e-15 * std::max(1.0, 1.0 / b.maturity)) << tag;
                EXPECT_NEAR(*a.macaulay_duration / d.macaulay, 1.0, 5e-10) << tag;
                EXPECT_NEAR(*a.modified_duration / d.modified, 1.0, 5e-10) << tag;
                EXPECT_NEAR(*a.convexity / d.convexity, 1.0, 2e-10) << tag;
                EXPECT_NEAR(*a.dv01 / d.dv01, 1.0, 5e-10) << tag;

                // The weighted times at the oracle's yield: rounding only, 3e-15
                // at most as measured (5.6e-16 on the yield above).
                const auto w = bond_yield_oracle::weighted_times(flows, b.frequency, price);
                EXPECT_NEAR(*a.macaulay_duration / w.macaulay, 1.0, 1e-14) << tag;
                EXPECT_NEAR(*a.modified_duration / w.modified, 1.0, 1e-14) << tag;
                EXPECT_NEAR(*a.convexity / w.convexity, 1.0, 1e-14) << tag;
                EXPECT_NEAR(*a.dv01 / w.dv01, 1.0, 1e-14) << tag;
            }
        }
    }

    // Before #831 the Macaulay duration on a curve was to a parallel shift of
    // the continuous zero rates (Fisher-Weil), each flow at its own zero rate.
    // Hull's definition discounts every flow at the bond's yield (11e, section
    // 4.10), so that D / D* is 1 + y / f. The two agree on one flow and on a
    // flat curve. On a rising curve the zero rates take more off the late flows
    // than the yield does, so the yield's duration is the longer; on a falling
    // curve, the shorter (the ratio of the two weights crosses 1 once).
    TEST(BondAnalytics, OnACurveTheMacaulayDurationIsAtTheYieldNotToAParallelShift)
    {
        const CurveCase flat{"flat", std::vector<Real>(10, 0.035)};
        for (const CurveCase &c : {curve_cases()[0], curve_cases()[1], flat})
        {
            const DiscountCurve curve(CurveCase::times(), c.factors());
            for (const BondCase &b : {BondCase{true, 4.0, 0.5, 0.0, 1}, BondCase{false, 5.0, 0.5, 0.06, 2},
                                      BondCase{false, 10.0, 0.5, 0.04, 1}, BondCase{false, 30.0, 0.5, 0.04, 2}})
            {
                const std::string tag = c.name + " " + b.tag();
                const PricingResult res = price_bond(b, CurveCase::times(), c.factors());
                const Real parallel = bond_yield_oracle::parallel_shift_duration(
                    bond_yield_oracle::payments(b.maturity, b.coupon, b.frequency, b.notional), [&](Real t)
                    { return curve.discount(t); });
                const Real h = 1e-4; // truncation (h T)^2 / 6 = 1.5e-6 relative at 30 years
                const Real slope = (price_bond(b, CurveCase::times(), c.factors(h)).npv -
                                    price_bond(b, CurveCase::times(), c.factors(-h)).npv) /
                                   (2.0 * h);
                EXPECT_NEAR(parallel / (-slope / res.npv), 1.0, 2e-6) << tag;

                const Real ratio = *res.bond_analytics.macaulay_duration / parallel;
                if (b.zero_coupon || c.name == "flat")
                    EXPECT_NEAR(ratio, 1.0, 1e-14) << tag;
                else if (c.name == "steep")
                    EXPECT_GT(ratio, 1.001) << tag;
                else
                    EXPECT_LT(ratio, 0.999) << tag;
            }
        }
    }

    // A flat curve and the flat rate give one answer, the closed form of the
    // flat rate, 1 + y / f = e^{r / f}: what #822 holds without a curve.
    TEST(BondAnalytics, AFlatCurveGivesTheFlatRatesNumbers)
    {
        for (const BondCase &b : bond_cases())
        {
            std::vector<Real> factors;
            for (const Time t : CurveCase::times())
                factors.push_back(std::exp(-b.rate * t));
            BondCase other = b;
            other.rate = 0.5;
            const BondAnalytics on_rate = price_bond(b).bond_analytics;
            const BondAnalytics on_curve = price_bond(other, CurveCase::times(), factors).bond_analytics;

            const Real f = b.frequency, growth = std::exp(b.rate / f);
            Real value = 0.0, first = 0.0, second = 0.0;
            for (const auto &p : bond_yield_oracle::payments(b.maturity, b.coupon, b.frequency, b.notional))
            {
                const Real t = static_cast<Real>(p.t), pv = static_cast<Real>(p.amount) * std::exp(-b.rate * t);
                value += pv;
                first += t * pv;
                second += t * (t + 1.0 / f) * pv;
            }
            // Rounding only: 4.4e-15 at most as measured.
            for (const BondAnalytics &a : {on_rate, on_curve})
            {
                EXPECT_NEAR(*a.macaulay_duration / (first / value), 1.0, 1e-14) << b.tag();
                EXPECT_NEAR(*a.modified_duration / (first / value / growth), 1.0, 1e-14) << b.tag();
                EXPECT_NEAR(*a.convexity / (second / value / (growth * growth)), 1.0, 1e-14) << b.tag();
                EXPECT_NEAR(*a.dv01 / (first / growth * 1e-4), 1.0, 1e-14) << b.tag();
            }
        }
    }

    // A short position: the long one's durations and convexity, minus its DV01.
    TEST(BondAnalytics, AShortPositionHasTheLongOnesDurations)
    {
        for (const bool zero : {true, false})
            for (const bool on_curve : {false, true})
            {
                const std::vector<Time> times = on_curve ? CurveCase::times() : std::vector<Time>{};
                const std::vector<Real> factors = on_curve ? curve_cases()[0].factors() : std::vector<Real>{};
                BondCase b{zero, 3.0, 0.05, 0.04, 2};
                const BondAnalytics lng = price_bond(b, times, factors).bond_analytics;
                b.notional = -b.notional;
                const BondAnalytics sht = price_bond(b, times, factors).bond_analytics;
                EXPECT_DOUBLE_EQ(*sht.macaulay_duration, *lng.macaulay_duration);
                EXPECT_DOUBLE_EQ(*sht.modified_duration, *lng.modified_duration);
                EXPECT_DOUBLE_EQ(*sht.convexity, *lng.convexity);
                EXPECT_DOUBLE_EQ(*sht.dv01, -*lng.dv01);
                EXPECT_GT(*lng.dv01, 0.0);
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

    // ── The yield solver itself (#831) ──────────────────────────────────────

    namespace
    {
        /// n equal periods up to T, a coupon of `rate` a year, the principal
        /// of 1 at the end; its price at the continuous rate z, long double.
        std::vector<BondFlow> level_flows(Real T, int n, Real rate)
        {
            std::vector<BondFlow> flows;
            for (int i = 1; i <= n; ++i)
                flows.push_back({T * i / n, rate * T / n + (i == n ? 1.0 : 0.0)});
            return flows;
        }

        bool says(const std::string &message, const char *part)
        {
            return message.find(part) != std::string::npos;
        }

        Real value_at(const std::vector<BondFlow> &flows, Real z)
        {
            long double out = 0.0L;
            for (const BondFlow &flow : flows)
                out += flow.amount * std::exp(-static_cast<long double>(z) * flow.t);
            return static_cast<Real>(out);
        }
    } // namespace

    TEST(BondYield, GivesBackTheRateThatPricedTheFlows)
    {
        // A day to a century, one payment to 1200, -60 % to 300 % a year: from
        // a price of 1e-130 to one of 1e26 times the notional. The error on the
        // rate is the rounding of the price over the duration: 8e-15 at most
        // here, over the maturity when it is under a year (measured).
        for (const Real T : {1.0 / 365.0, 0.25, 2.4, 30.0, 100.0})
            for (const int n : {1, 2, 120, 1200})
                for (const Real rate : {0.0, 1e-6, 0.05, 1.0})
                    for (const Real z : {-0.6, -0.01, 0.0, 1e-9, 0.04, 0.5, 3.0})
                    {
                        const auto flows = level_flows(T, n, rate);
                        const Real price = value_at(flows, z);
                        const Real found = continuous_yield(flows, price);
                        EXPECT_NEAR(value_at(flows, found) / price, 1.0, 1e-12) << T << " " << n << " " << rate << " " << z;
                        EXPECT_NEAR(found, z, 2e-14 * std::max(1.0, 1.0 / T)) << T << " " << n << " " << rate << " " << z;
                    }
        // One flow: the closed form.
        EXPECT_NEAR(continuous_yield({{7.0, 1.0}}, 0.8), -std::log(0.8) / 7.0, 1e-16);
    }

    // A negative coupon: the price and the payments change sign once while the
    // price is positive, and the yield is still unique. Newton alone fails on
    // the last five: from a rate of 0 its first step, or 0 itself, is where the
    // flows are worth less than nothing (their sum at 0 is -0.5 in two of them).
    TEST(BondYield, ANegativeCouponIsSolvedWhileTheYieldIsUnique)
    {
        struct Case
        {
            Real maturity;
            int payments;
            Real rate, z;
        };
        for (const Case &c : {Case{10.0, 20, -0.001, -0.05}, Case{10.0, 20, -0.01, 0.01}, Case{10.0, 20, -0.09, 0.0},
                              Case{10.0, 20, -0.05, 0.1}, Case{10.0, 20, -0.09, 0.02}, Case{5.0, 5, -0.099, 0.3},
                              Case{10.0, 20, -0.15, -0.3}, Case{30.0, 60, -0.05, -0.05}})
        {
            const auto flows = level_flows(c.maturity, c.payments, c.rate);
            const Real price = value_at(flows, c.z);
            ASSERT_GT(price, 0.0) << c.rate << " " << c.z;
            EXPECT_NEAR(continuous_yield(flows, price), c.z, 1e-15) << c.rate << " " << c.z;
        }
    }

    TEST(BondYield, NoYieldOrSeveralAreRefused)
    {
        const auto refusal = [](const std::vector<BondFlow> &flows, Real price) -> std::string
        {
            try
            {
                return "solved: " + std::to_string(continuous_yield(flows, price));
            }
            catch (const NoBondYield &e)
            {
                return e.what();
            }
        };

        // -0.6, -0.6, 0.4 at 1, 2, 3 years: worth -0.5 at two rates...
        const std::vector<BondFlow> flows{{1.0, -0.6}, {2.0, -0.6}, {3.0, 0.4}};
        ASSERT_GT(value_at(flows, -1.0), -0.5);
        ASSERT_LT(value_at(flows, 0.0), -0.5);
        ASSERT_GT(value_at(flows, 1.0), -0.5);
        EXPECT_PRED2(says, refusal(flows, -0.5), "change sign 2 times");
        // ... and never worth -2; nor is a bond that only pays worth less than 0.
        EXPECT_PRED2(says, refusal(flows, -2.0), "change sign 2 times");
        const std::vector<BondFlow> plain{{1.0, 0.05}, {2.0, 1.05}};
        EXPECT_PRED2(says, refusal(plain, -0.5), "change sign 0 times");
        EXPECT_PRED2(says, refusal({}, 1.0), "change sign 0 times");
        // A price of zero has no duration, one that is not a number nothing; one
        // under 2.2e-308 has lost digits: 5e-324 is the price at any rate that
        // rounds to it.
        for (const Real price : {0.0, std::nan(""), std::numeric_limits<Real>::infinity(), 1e-310, 5e-324})
            EXPECT_PRED2(says, refusal(plain, price), "the price per unit of notional is") << price;
        // A payment today is worth itself at every rate.
        EXPECT_PRED2(says, refusal({{0.0, 1.0}}, 1.0), "not after today");
        EXPECT_PRED2(says, refusal({{-1.0, 1.0}}, 0.9), "not after today");
        EXPECT_PRED2(says, refusal({{std::nan(""), 1.0}}, 0.9), "not after today");
        // Two payments that all but cancel: the price is their rounding.
        EXPECT_PRED2(says, refusal({{1.0, -1.0}, {1.0 + 1e-9, 1.0}}, 1e-16), "cancel too much");
        // The smallest price with 53 bits and a payment in 1e-17 years: t x
        // price is under the smallest double, the rate is not.
        const Real z = continuous_yield({{1e-17, 1.0}}, 1e-307);
        EXPECT_NEAR(z * 1e-17 / -std::log(1e-307), 1.0, 1e-14);

        // A frequency of 0 is a wrong call, not a bond without a yield.
        PricingResult out;
        EXPECT_THROW(bond_analytics_at_own_yield({{1.0, 1.0}}, 0.9, 0, 1.0), InvalidInput);
        EXPECT_THROW(add_bond_analytics(out, {{1.0, 1.0}}, 0.9, 0, 1.0), InvalidInput);
    }

    // The price is right when its yield does not exist: it is returned, the
    // four numbers are empty, and the diagnostics say why.
    TEST(BondAnalytics, APriceWithoutAYieldIsReturnedWithoutThem)
    {
        const auto expect_none = [](const BondCase &b, Real npv, const char *why)
        {
            const PricingResult res = price_bond(b);
            EXPECT_EQ(res.npv, npv) << b.tag();
            const BondAnalytics &a = res.bond_analytics;
            EXPECT_FALSE(a.macaulay_duration || a.modified_duration || a.convexity || a.dv01) << b.tag();
            EXPECT_PRED2(says, res.diagnostics, "no duration, convexity or DV01") << b.tag();
            EXPECT_PRED2(says, res.diagnostics, why) << b.tag();
        };
        for (const bool zero : {true, false})
        {
            // e^{-900} is 0 in double precision
            expect_none({zero, 30.0, 30.0, 0.0, 1}, 0.0, "the price per unit of notional is 0");
            // e^{-744.25} is 1 % of rounding: these numbers were NaN
            expect_none({zero, 0.25, 2977.0, 0.0, 1}, 100.0 * std::exp(-0.25 * 2977.0), "the price per unit of notional is");
            // 1 + y = e^{-50000} is 0: the modified duration has no double
            expect_none({zero, 0.01, -5e4, 0.0, 1}, 100.0 * std::exp(500.0), "does not fit in a double");
        }
        // An ordinary bond has the four, and no such sentence.
        const PricingResult res = price_bond({false, 5.0, 0.03, 0.04, 2});
        EXPECT_TRUE(res.bond_analytics.dv01.has_value());
        EXPECT_FALSE(says(res.diagnostics, "no duration"));
    }

} // namespace quantModeling
