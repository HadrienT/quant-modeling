#include <gtest/gtest.h>

#include "quantModeling/risk/simm.hpp"

#include <cmath>
#include <numeric>
#include <random>
#include <limits>

// Lot X5b of blueprint/wp/23-xva.md: ISDA SIMM for the interest rate risk
// class of one currency. Parameters of the default version, 2.8+2512, checked
// here against the values printed in the public document. The other version
// and the other risk classes: testSimmPortfolio.cpp.

namespace quantModeling
{
    using namespace simm;

    TEST(Simm, ParametersAreThoseOfVersion2_8_2512)
    {
        // The tables come from the data file of this version
        // (src/risk/simm_parameters/, item S6 of blueprint/wp/23-xva.md §20).
        // The default is what the site shows and what an xVA recorded before
        // versions were named was computed under: changing it moves both
        // (blueprint/wp/38-simm.md §7).
        EXPECT_STREQ(default_version, "2.8+2512");
        const ParameterSet &set = parameter_set();
        EXPECT_EQ(set.version, "2.8+2512");
        EXPECT_EQ(set.effective_date, "2026-07-11");
        EXPECT_FALSE(set.portfolio.has_value());

        // Table 1 (§33) and the thresholds of §74 and §81.
        const RatesParameters &p = set.rates;
        const auto group = [&p](CurrencyGroup g)
        { return p.groups[static_cast<std::size_t>(g)]; };
        const CurrencyParameters usd = group(CurrencyGroup::RegularWellTraded);
        const std::array<Real, vertices> table1 = {107, 101, 90, 69, 68, 69, 66, 61, 60, 58, 58, 66};
        EXPECT_EQ(usd.risk_weight, table1);
        EXPECT_EQ(usd.delta_concentration_threshold, 220e6);
        EXPECT_EQ(usd.vega_concentration_threshold, 3800e6);
        EXPECT_EQ(group(CurrencyGroup::RegularLessTraded).risk_weight, table1);
        EXPECT_EQ(group(CurrencyGroup::RegularLessTraded).delta_concentration_threshold, 110e6);
        EXPECT_EQ(group(CurrencyGroup::LowVolatility).risk_weight[8], 29.0);   // JPY, 10y (Table 2)
        EXPECT_EQ(group(CurrencyGroup::HighVolatility).risk_weight[0], 167.0); // 2w (Table 3)
        EXPECT_EQ(p.vega_risk_weight, 0.20);                                   // §35
        EXPECT_EQ(p.historical_volatility_ratio, 0.74);                        // §34
        EXPECT_EQ(p.group_of("EUR"), CurrencyGroup::RegularWellTraded);
        EXPECT_EQ(p.group_of("SEK"), CurrencyGroup::RegularLessTraded);
        EXPECT_EQ(p.group_of("JPY"), CurrencyGroup::LowVolatility);
        EXPECT_EQ(p.group_of("BRL"), CurrencyGroup::HighVolatility);

        // The correlation matrix of §36: symmetric, ones on the diagonal,
        // falling with the distance between vertices from 2y on.
        const auto &correlation = p.correlation;
        for (std::size_t k = 0; k < vertices; ++k)
        {
            EXPECT_EQ(correlation[k][k], 1.0);
            for (std::size_t l = 0; l < vertices; ++l)
                EXPECT_EQ(correlation[k][l], correlation[l][k]);
        }
        EXPECT_EQ(correlation[0][1], 0.74);  // 2w, 1m
        EXPECT_EQ(correlation[4][8], 0.73);  // 1y, 10y
        EXPECT_EQ(correlation[8][11], 0.95); // 10y, 30y
        EXPECT_EQ(correlation[9][11], 0.97); // 15y, 30y

        EXPECT_THROW(parameter_set("2.7"), InvalidInput);

        // The scaling function, against the example table of §11a.
        EXPECT_NEAR(scaling_function(14.0 / 365.0), 0.500, 1e-12);
        EXPECT_NEAR(scaling_function(1.0 / 12.0), 0.230, 5e-4);
        EXPECT_NEAR(scaling_function(0.25), 0.077, 5e-4);
        EXPECT_NEAR(scaling_function(1.0), 0.019, 5e-4);
        EXPECT_NEAR(scaling_function(5.0), 0.004, 5e-4);
        EXPECT_NEAR(scaling_function(10.0), 0.002, 5e-4);
    }

    TEST(Simm, DeltaMarginOfOneVertexIsItsRiskWeightTimesItsPv01)
    {
        Sensitivities s;
        s.delta[8] = -7800.0; // a 10-year payer swap of 10 M: about 7 800 a basis point
        const Margin m = interest_rate_margin(s);
        // 60 bp of move on 7 800 a bp, whatever the sign.
        EXPECT_NEAR(m.delta, 60.0 * 7800.0, 1e-9);
        EXPECT_EQ(m.vega, 0.0);
        EXPECT_EQ(m.curvature, 0.0);
        EXPECT_EQ(m.total(), m.delta);
        s.delta[8] = 7800.0;
        EXPECT_NEAR(interest_rate_margin(s).delta, 60.0 * 7800.0, 1e-9);
        // Homogeneous below the concentration threshold: twice the position,
        // twice the margin.
        s.delta[8] = 15600.0;
        EXPECT_NEAR(interest_rate_margin(s).delta, 2.0 * 60.0 * 7800.0, 1e-9);
    }

    TEST(Simm, TwoVerticesAggregateWithTheirCorrelation)
    {
        Sensitivities s;
        s.delta[7] = 1000.0; // 5y
        s.delta[8] = 2000.0; // 10y
        const Real a = 61.0 * 1000.0, b = 60.0 * 2000.0, rho = 0.96;
        EXPECT_NEAR(interest_rate_margin(s).delta, std::sqrt(a * a + b * b + 2.0 * rho * a * b), 1e-9);
        // A steepener: long one vertex, short the other. Less margin than
        // either leg added, more than nothing — the vertices are not the
        // same risk.
        s.delta[7] = -1000.0;
        const Real hedged = interest_rate_margin(s).delta;
        EXPECT_NEAR(hedged, std::sqrt(a * a + b * b - 2.0 * rho * a * b), 1e-9);
        EXPECT_LT(hedged, b);
        EXPECT_GT(hedged, b - a);
    }

    TEST(Simm, AConcentratedPositionPaysMoreThanItsShare)
    {
        // Net PV01 four times the threshold of 220 M per bp: CR = 2.
        Sensitivities s;
        s.delta[8] = 4.0 * 220e6;
        EXPECT_NEAR(interest_rate_margin(s).delta, 2.0 * 60.0 * 4.0 * 220e6, 1.0);
        // The same PV01 in a less traded currency: a lower threshold.
        EXPECT_GT(interest_rate_margin(s, CurrencyGroup::RegularLessTraded).delta,
                  interest_rate_margin(s).delta);
        // Offsetting vertices net out of the concentration measure.
        s.delta[7] = -4.0 * 220e6;
        Sensitivities small = s;
        small.delta[7] *= 1e-6;
        small.delta[8] *= 1e-6;
        EXPECT_NEAR(interest_rate_margin(s).delta, 1e6 * interest_rate_margin(small).delta, 1.0);
    }

    TEST(Simm, ACashFlowBetweenTwoVerticesIsSharedBetweenThem)
    {
        Sensitivities s;
        s.add_delta(7.0, 100.0); // between 5y and 10y: 60 % / 40 %
        EXPECT_NEAR(s.delta[7], 60.0, 1e-12);
        EXPECT_NEAR(s.delta[8], 40.0, 1e-12);
        s = {};
        s.add_delta(10.0, 100.0);
        EXPECT_NEAR(s.delta[8], 100.0, 1e-12);
        s = {};
        s.add_delta(45.0, 100.0); // beyond the last vertex
        EXPECT_EQ(s.delta[11], 100.0);
        s = {};
        s.add_delta(0.01, 100.0); // before the first
        EXPECT_EQ(s.delta[0], 100.0);
        // Whatever the time, nothing is lost.
        s = {};
        for (const Time t : {0.02, 0.3, 1.7, 4.0, 12.0, 26.0, 33.0})
            s.add_delta(t, 1.0);
        Real total = 0.0;
        for (const Real d : s.delta)
            total += d;
        EXPECT_NEAR(total, 7.0, 1e-12);
    }

    TEST(Simm, VegaAndCurvatureOfABoughtOption)
    {
        // A swaption expiring in one year, vega × vol of 50 000.
        Sensitivities s;
        s.add_vega(1.0, 50000.0);
        const Margin m = interest_rate_margin(s);
        EXPECT_NEAR(m.vega, 0.20 * 50000.0, 1e-9);
        // Curvature of a long option (CVR > 0): theta = 0, lambda =
        // Φ⁻¹(0.995)² - 1, and one vertex: (1 + lambda) CVR / HVR².
        const Real cvr = scaling_function(1.0) * 50000.0;
        const Real q = 2.5758293035489;
        EXPECT_NEAR(m.curvature, q * q * cvr / (0.74 * 0.74), 1e-6 * m.curvature);
        EXPECT_GT(m.curvature, 0.0);
        EXPECT_NEAR(m.total(), m.vega + m.curvature, 1e-12);

        // Sold: the same vega margin, and a curvature that is not charged —
        // theta = -1 makes lambda 1, and CVR + K = 0.
        Sensitivities sold;
        sold.add_vega(1.0, -50000.0);
        const Margin short_option = interest_rate_margin(sold);
        EXPECT_NEAR(short_option.vega, m.vega, 1e-9);
        EXPECT_NEAR(short_option.curvature, 0.0, 1e-9);

        // A short-dated option has more gamma for the same vega.
        Sensitivities near;
        near.add_vega(1.0 / 12.0, 50000.0);
        EXPECT_GT(interest_rate_margin(near).curvature, 5.0 * m.curvature);
    }

    TEST(Simm, TheFiguresOfABookUnderTheFirstVersion)
    {
        // Delta and vega: printed by the engine as it was before WP 38,
        // version 2.8+2512; the replay of the xVAs recorded then rests on
        // them. Curvature: a separate Python calculation of §11, which gives
        // the 5,190.09 of that engine when SF is taken at the options' own
        // expiries, and this when it is taken at the vertices (#825).
        Sensitivities s;
        s.add_delta(7.3, 7800.0);
        s.add_delta(1.2, -900.0);
        s.add_vega(1.7, 50000.0);
        s.add_vega(0.4, -8000.0);
        const Margin m = interest_rate_margin(s, margin_table(CurrencyGroup::RegularWellTraded, "2.8+2512"));
        EXPECT_DOUBLE_EQ(m.delta, 419542.65192850173);
        EXPECT_DOUBLE_EQ(m.vega, 8817.8183242795385);
        EXPECT_NEAR(m.curvature, 5756.386649589938, 1e-8);
    }

    // #824: the margin posted is the counterparty's own calculation.
    TEST(Simm, TheMarginPostedIsTheMarginReceivedOnTheOppositeSensitivities)
    {
        const MarginTable table = margin_table();
        const auto opposite = [](Sensitivities s)
        {
            for (std::size_t k = 0; k < vertices; ++k)
            {
                s.delta[k] = -s.delta[k];
                s.vega[k] = -s.vega[k];
                s.curvature[k] = -s.curvature[k];
            }
            return s;
        };
        std::mt19937_64 rng(824);
        std::uniform_real_distribution<Real> amount(-1.0, 1.0), expiry(0.02, 12.0);
        int differ = 0;
        for (int trial = 0; trial < 500; ++trial)
        {
            Sensitivities s;
            for (int j = 0; j < 4; ++j)
                s.add_delta(expiry(rng), 5e3 * amount(rng));
            // Long books, short books and mixed ones, some concentrated.
            const Real tilt = static_cast<Real>(trial % 3) - 1.0;
            for (int j = 0; j < trial % 5; ++j)
                s.add_vega(expiry(rng), (trial % 7 == 0 ? 1e9 : 1e5) * (tilt + amount(rng)));
            const TwoSidedMargin both = two_sided_interest_rate_margin(s, table);
            const Margin received = interest_rate_margin(s, table);
            const Margin theirs = interest_rate_margin(opposite(s), table);
            // To the bit: negation does not round.
            ASSERT_EQ(both.received.delta, received.delta);
            ASSERT_EQ(both.received.vega, received.vega);
            ASSERT_EQ(both.received.curvature, received.curvature);
            ASSERT_EQ(both.posted.delta, theirs.delta);
            ASSERT_EQ(both.posted.vega, theirs.vega);
            ASSERT_EQ(both.posted.curvature, theirs.curvature);
            // Only the curvature has a side, the larger for who is long.
            ASSERT_EQ(both.posted.delta, both.received.delta);
            ASSERT_EQ(both.posted.vega, both.received.vega);
            const Real net = std::accumulate(s.curvature.begin(), s.curvature.end(), 0.0);
            if (net > 0.0)
                ASSERT_GE(both.received.curvature, both.posted.curvature);
            else if (net < 0.0)
                ASSERT_LE(both.received.curvature, both.posted.curvature);
            else
                ASSERT_EQ(both.received.curvature, both.posted.curvature);
            differ += both.received.curvature != both.posted.curvature;
        }
        EXPECT_GT(differ, 300);
    }

    TEST(Simm, TheTwoCurvaturesOfAMixedBookByHand)
    {
        // CVR of 3 at one year and -1 at five: Σ = 2, Σ| | = 4.
        Sensitivities s;
        s.curvature[4] = 3.0;
        s.curvature[7] = -1.0;
        const MarginTable table = margin_table();
        const Real rho = table.correlation[4][7], k = std::sqrt(9.0 + 1.0 - 6.0 * rho * rho);
        const Real q2 = 2.5758293035489 * 2.5758293035489, hvr2 = 0.74 * 0.74;
        const TwoSidedMargin both = two_sided_interest_rate_margin(s, table);
        // Received: θ = 0. Posted: θ = -1/2, λ = (q² - 1)/2 + 1/2 = q²/2.
        EXPECT_NEAR(both.received.curvature, (2.0 + (q2 - 1.0) * k) / hvr2, 1e-9);
        EXPECT_NEAR(both.posted.curvature, (-2.0 + 0.5 * q2 * k) / hvr2, 1e-9);
    }

    TEST(Simm, RejectsASensitivityThatIsNotANumber)
    {
        Sensitivities s;
        s.delta[3] = std::numeric_limits<Real>::quiet_NaN();
        EXPECT_THROW(interest_rate_margin(s), InvalidInput);
        s = {};
        s.vega[3] = std::numeric_limits<Real>::infinity();
        EXPECT_THROW(interest_rate_margin(s), InvalidInput);
        // Nothing to margin: nothing.
        EXPECT_EQ(interest_rate_margin({}).total(), 0.0);
    }

} // namespace quantModeling
