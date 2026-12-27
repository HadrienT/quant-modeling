#include <gtest/gtest.h>

#include "quantModeling/risk/regulatory/sa_cva.hpp"

#include <cmath>
#include <limits>

// SA-CVA, the foreign-exchange and equity risk classes (MAR50.59 to 50.62,
// 50.70 to 50.73; issue #173), and a second currency in the interest-rate
// class (MAR50.54 to 50.58). Each figure is worked by hand from the text:
// one risk factor per bucket, K_b = sqrt(WS² + R WS_hdg²), then the
// cross-bucket sum with γ_bc (MAR50.53).

namespace quantModeling
{
    namespace
    {
        sa_cva::Sensitivities fx_only(std::initializer_list<sa_cva::FxSensitivity> fx)
        {
            sa_cva::Sensitivities s;
            s.fx = fx;
            return s;
        }

        sa_cva::Sensitivities equity_only(std::initializer_list<sa_cva::EquitySensitivity> eq)
        {
            sa_cva::Sensitivities s;
            s.equity = eq;
            return s;
        }
    } // namespace

    TEST(SaCvaFx, OneCurrencyIsTheRiskWeightTimesTheSensitivity)
    {
        const sa_cva::Capital k = sa_cva::capital(fx_only({{"EUR", 1e6, -2e5}}));
        EXPECT_DOUBLE_EQ(k.fx_delta, 0.11 * 1e6); // MAR50.61(3)
        EXPECT_DOUBLE_EQ(k.fx_vega, 1.00 * 2e5);  // MAR50.62(3)
        EXPECT_DOUBLE_EQ(k.total(), 110000.0 + 200000.0);
        // The other classes are untouched.
        EXPECT_EQ(k.interest_rate_delta, 0.0);
        EXPECT_EQ(k.credit_spread_delta, 0.0);
        EXPECT_EQ(k.equity_delta, 0.0);
    }

    TEST(SaCvaFx, TwoCurrenciesAggregateWithSixtyPercent)
    {
        const sa_cva::Capital k = sa_cva::capital(fx_only({{"EUR", 1e6}, {"GBP", -5e5}}));
        const Real a = 0.11 * 1e6, b = 0.11 * -5e5;
        // MAR50.60: γ = 0.6 between any two currencies.
        EXPECT_NEAR(k.fx_delta, std::sqrt(a * a + b * b + 2.0 * 0.6 * a * b), 1e-9);
        EXPECT_LT(k.fx_delta, std::abs(a) + std::abs(b));
        // Same signs diversify less than opposite signs.
        const sa_cva::Capital same = sa_cva::capital(fx_only({{"EUR", 1e6}, {"GBP", 5e5}}));
        EXPECT_GT(same.fx_delta, k.fx_delta);
        EXPECT_NEAR(same.fx_delta, std::sqrt(a * a + b * b + 2.0 * 0.6 * a * -b), 1e-9);
    }

    TEST(SaCvaFx, APerfectHedgeLeavesTheDisallowance)
    {
        // CVA delta offset exactly by the hedge's: WS = 0, K_b = sqrt(R) |WS_hdg|.
        sa_cva::FxSensitivity f{"EUR", 1e6, 0.0, 1e6, 0.0};
        const sa_cva::Capital k = sa_cva::capital(fx_only({f}));
        EXPECT_NEAR(k.fx_delta, std::sqrt(sa_cva::hedging_disallowance) * 0.11 * 1e6, 1e-9);
        EXPECT_NEAR(k.fx_delta, 11000.0, 1e-9);
        // A half hedge: WS = 0.11 * 5e5, plus R (0.11 * 5e5)².
        f.delta_hedge = 5e5;
        const Real ws = 0.11 * 5e5;
        EXPECT_NEAR(sa_cva::capital(fx_only({f})).fx_delta, std::sqrt(ws * ws + 0.01 * ws * ws), 1e-9);
        // An unhedged position is dearer than a hedged one.
        f.delta_hedge = 0.0;
        EXPECT_GT(sa_cva::capital(fx_only({f})).fx_delta, sa_cva::capital(fx_only({{"EUR", 1e6, 0.0, 5e5}})).fx_delta);
    }

    TEST(SaCvaFx, EntriesOfOneCurrencyAddUp)
    {
        const Real merged = sa_cva::capital(fx_only({{"EUR", 3e5}, {"EUR", 7e5}, {"GBP", 2e5}})).fx_delta;
        const Real single = sa_cva::capital(fx_only({{"EUR", 1e6}, {"GBP", 2e5}})).fx_delta;
        EXPECT_NEAR(merged, single, 1e-9);
        EXPECT_THROW(sa_cva::capital(fx_only({{"", 1e6}})), InvalidInput);
    }

    TEST(SaCvaEquity, TheTablesAreThoseOfTheText)
    {
        // Table 12 of MAR50.72.
        EXPECT_DOUBLE_EQ(sa_cva::equity_delta_risk_weights[0], 0.55);
        EXPECT_DOUBLE_EQ(sa_cva::equity_delta_risk_weights[4], 0.30);
        EXPECT_DOUBLE_EQ(sa_cva::equity_delta_risk_weights[10], 0.70);
        EXPECT_DOUBLE_EQ(sa_cva::equity_delta_risk_weights[11], 0.15);
        EXPECT_DOUBLE_EQ(sa_cva::equity_delta_risk_weights[12], 0.25);
        // MAR50.73(3).
        for (int b = 1; b <= 8; ++b)
            EXPECT_DOUBLE_EQ(sa_cva::equity_vega_risk_weight(b), 0.78) << b;
        EXPECT_DOUBLE_EQ(sa_cva::equity_vega_risk_weight(12), 0.78);
        for (int b : {9, 10, 11, 13})
            EXPECT_DOUBLE_EQ(sa_cva::equity_vega_risk_weight(b), 1.0) << b;
        // MAR50.71, and the matrix is symmetric with a unit diagonal.
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(1, 10), 0.15);
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(12, 13), 0.75);
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(3, 12), 0.45);
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(13, 7), 0.45);
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(11, 12), 0.0);
        EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(4, 11), 0.0);
        for (int b = 1; b <= 13; ++b)
        {
            EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(b, b), 1.0);
            for (int c = 1; c <= 13; ++c)
                EXPECT_DOUBLE_EQ(sa_cva::equity_cross_bucket_correlation(b, c),
                                 sa_cva::equity_cross_bucket_correlation(c, b));
        }
        EXPECT_THROW(sa_cva::equity_vega_risk_weight(0), InvalidInput);
        EXPECT_THROW(sa_cva::equity_cross_bucket_correlation(1, 14), InvalidInput);
    }

    TEST(SaCvaEquity, ATwoBucketPortfolioIsTheOneWorkedByHand)
    {
        // Bucket 5 (large cap, advanced, consumer) and bucket 12 (large-cap index).
        const sa_cva::Capital k = sa_cva::capital(equity_only({{5, 2e6, 1e5}, {12, -1e6, 3e5}}));
        const Real a = 0.30 * 2e6, b = 0.15 * -1e6;
        EXPECT_NEAR(k.equity_delta, std::sqrt(a * a + b * b + 2.0 * 0.45 * a * b), 1e-9);
        const Real va = 0.78 * 1e5, vb = 0.78 * 3e5;
        EXPECT_NEAR(k.equity_vega, std::sqrt(va * va + vb * vb + 2.0 * 0.45 * va * vb), 1e-9);
        EXPECT_NEAR(k.total(), k.equity_delta + k.equity_vega, 1e-9);

        // Bucket 11 does not diversify with anything: the squares add.
        const Real other = sa_cva::capital(equity_only({{5, 2e6}, {11, -1e6}})).equity_delta;
        EXPECT_NEAR(other, std::hypot(0.30 * 2e6, 0.70 * 1e6), 1e-9);
    }

    TEST(SaCvaEquity, TheHedgeNetsAndLeavesTheDisallowance)
    {
        const Real k = sa_cva::capital(equity_only({{8, 1e6, 0.0, 1e6, 0.0}})).equity_delta;
        EXPECT_NEAR(k, 0.1 * 0.50 * 1e6, 1e-9);
        const Real v = sa_cva::capital(equity_only({{9, 0.0, 4e5, 0.0, 4e5}})).equity_vega;
        EXPECT_NEAR(v, 0.1 * 1.0 * 4e5, 1e-9);
    }

    TEST(SaCvaFxEquity, PropertiesOfTheAggregation)
    {
        sa_cva::Sensitivities s;
        s.fx = {{"EUR", 1e6, 2e5, 1e5, 0.0}, {"JPY", -4e5, 1e5}};
        s.equity = {{1, 5e5, -3e5}, {9, -2e5, 1e5, 0.0, 5e4}, {13, 3e5, 0.0}};
        const sa_cva::Capital base = sa_cva::capital(s);

        // Zero sensitivities give zero capital.
        const sa_cva::Capital zero = sa_cva::capital(sa_cva::Sensitivities{});
        EXPECT_EQ(zero.total(), 0.0);

        // Flipping every sign (CVA and hedges) leaves the capital unchanged;
        // scaling by λ scales it by |λ|.
        for (Real lambda : {-1.0, 2.5, -0.3})
        {
            sa_cva::Sensitivities t = s;
            for (auto &f : t.fx)
                f.delta *= lambda, f.vega *= lambda, f.delta_hedge *= lambda, f.vega_hedge *= lambda;
            for (auto &e : t.equity)
                e.delta *= lambda, e.vega *= lambda, e.delta_hedge *= lambda, e.vega_hedge *= lambda;
            const sa_cva::Capital k = sa_cva::capital(t);
            const Real tol = 1e-9 * base.total();
            EXPECT_NEAR(k.fx_delta, std::abs(lambda) * base.fx_delta, tol);
            EXPECT_NEAR(k.fx_vega, std::abs(lambda) * base.fx_vega, tol);
            EXPECT_NEAR(k.equity_delta, std::abs(lambda) * base.equity_delta, tol);
            EXPECT_NEAR(k.equity_vega, std::abs(lambda) * base.equity_vega, tol);
        }

        // The order of the entries does not matter.
        sa_cva::Sensitivities r = s;
        std::swap(r.fx[0], r.fx[1]);
        std::swap(r.equity[0], r.equity[2]);
        EXPECT_NEAR(sa_cva::capital(r).total(), base.total(), 1e-9 * base.total());

        // With γ = 0.6 the capital of two currencies lies between
        // sqrt((1 - γ)(K_1² + K_2²)) and K_1 + K_2.
        const Real eur = sa_cva::capital(fx_only({s.fx[0]})).fx_delta;
        const Real jpy = sa_cva::capital(fx_only({s.fx[1]})).fx_delta;
        EXPECT_GE(base.fx_delta, std::sqrt(0.4 * (eur * eur + jpy * jpy)));
        EXPECT_LE(base.fx_delta, eur + jpy + 1e-9);

        // Monotone in the size of an unhedged exposure.
        Real previous = 0.0;
        for (Real d : {1e5, 2e5, 5e5, 1e6})
        {
            const Real k = sa_cva::capital(equity_only({{6, d}})).equity_delta;
            EXPECT_GT(k, previous);
            previous = k;
        }

        // The multiplier scales every class.
        const sa_cva::Capital m = sa_cva::capital(s, 1.25);
        EXPECT_NEAR(m.total(), 1.25 * base.total(), 1e-9 * base.total());
    }

    TEST(SaCvaRates, ASecondCurrencyIsASecondBucket)
    {
        // One tenor each: a dollar 10Y and a euro 5Y, both at 0.74 %, of
        // opposite signs, then of the same one; γ = 50 % (MAR50.55).
        sa_cva::Sensitivities s;
        s.interest_rate_delta = {0.0, 0.0, 0.0, 3e6, 0.0};
        s.interest_rate_vega = 4e4;
        for (const Real sign : {-1.0, 1.0})
        {
            s.foreign_interest_rate = {{"EUR", {0.0, 0.0, sign * 1e6, 0.0, 0.0}, sign * 1e4}};
            const sa_cva::Capital k = sa_cva::capital(s);
            const Real a = 0.0074 * 3e6, b = sign * 0.0074 * 1e6;
            EXPECT_NEAR(k.interest_rate_delta, std::sqrt(a * a + b * b + 2.0 * 0.5 * a * b), 1e-8);
            const Real va = 4e4, vb = sign * 1e4;
            EXPECT_NEAR(k.interest_rate_vega, std::sqrt(va * va + vb * vb + 2.0 * 0.5 * va * vb), 1e-8);
            EXPECT_EQ(k.total(), k.interest_rate_delta + k.interest_rate_vega);
        }
        // Two entries of one currency are one bucket.
        const sa_cva::Capital whole = sa_cva::capital(s);
        s.foreign_interest_rate = {{"EUR", {0.0, 0.0, 4e5, 0.0, 0.0}, 2e3}, {"EUR", {0.0, 0.0, 6e5, 0.0, 0.0}, 8e3}};
        EXPECT_NEAR(sa_cva::capital(s).total(), whole.total(), 1e-8);
    }

    TEST(SaCvaRates, TheCrossBucketSumTakesTheNetOfABucketWithinItsCapital)
    {
        // A steepener in dollars: ΣWS = 0, so S_b = 0 and the euro bucket
        // adds in squares although K_b is not zero (MAR50.53(3)).
        sa_cva::Sensitivities s;
        s.interest_rate_delta = {1e6 / 0.0111, 0.0, 0.0, -1e6 / 0.0074, 0.0};
        s.foreign_interest_rate = {{"EUR", {0.0, 0.0, 1e6 / 0.0074, 0.0, 0.0}, 0.0}};
        EXPECT_NEAR(sa_cva::capital(s).interest_rate_delta, 1e6 * std::sqrt(2.0 - 2.0 * 0.55 + 1.0), 1e-6);
        // Two tenors of one sign: ΣWS = 2e6 is above K_b, which caps it.
        s.interest_rate_delta = {1e6 / 0.0111, 0.0, 0.0, 1e6 / 0.0074, 0.0};
        const Real k = 1e6 * std::sqrt(2.0 + 2.0 * 0.55);
        EXPECT_NEAR(sa_cva::capital(s).interest_rate_delta, std::sqrt(k * k + 1e12 + k * 1e6), 1e-6);
    }

    TEST(SaCvaRates, ACurrencyThatIsNotSpecifiedHasAParallelShift)
    {
        // MAR50.57: one factor, 1.58 %, on the sum of the tenors.
        sa_cva::Sensitivities s;
        s.foreign_interest_rate = {{"CHF", {1e5, -3e5, 2e6, 0.0, 1e5}, -7e3}};
        const sa_cva::Capital k = sa_cva::capital(s);
        EXPECT_NEAR(k.interest_rate_delta, 0.0158 * 1.9e6, 1e-9);
        EXPECT_NEAR(k.interest_rate_vega, 7e3, 1e-9);
        for (const char *c : {"USD", "EUR", "GBP", "AUD", "CAD", "SEK", "JPY"})
            EXPECT_TRUE(sa_cva::is_specified_currency(c)) << c;
        EXPECT_FALSE(sa_cva::is_specified_currency("CHF"));
    }

    TEST(SaCvaRates, OneCurrencyKeepsItsCapitalToTheBit)
    {
        // The formula of one bucket, written out as it was before a second
        // currency could be given.
        sa_cva::Sensitivities s;
        s.interest_rate_delta = {38440.9, 243361.0, 982560.0, -2964280.0, -15348.2};
        s.interest_rate_vega = -24437.7;
        Real sum = 0.0;
        for (std::size_t k = 0; k < 5; ++k)
            for (std::size_t l = 0; l < 5; ++l)
                sum += sa_cva::interest_rate_correlations[k][l] *
                       (sa_cva::interest_rate_risk_weights[k] * s.interest_rate_delta[k]) *
                       (sa_cva::interest_rate_risk_weights[l] * s.interest_rate_delta[l]);
        const sa_cva::Capital k = sa_cva::capital(s, 1.25);
        EXPECT_EQ(k.interest_rate_delta, 1.25 * std::sqrt(sum));
        EXPECT_EQ(k.interest_rate_vega, 1.25 * 24437.7);
    }

    TEST(SaCvaFxEquity, BadInputsAreRefused)
    {
        sa_cva::Sensitivities s;
        s.foreign_interest_rate = {{"", {}, 1.0}};
        EXPECT_THROW(sa_cva::capital(s), InvalidInput);
        s.foreign_interest_rate = {{"EUR", {0.0, std::numeric_limits<Real>::quiet_NaN()}, 0.0}};
        EXPECT_THROW(sa_cva::capital(s), InvalidInput);
        EXPECT_THROW(sa_cva::capital(equity_only({{0, 1e6}})), InvalidInput);
        EXPECT_THROW(sa_cva::capital(equity_only({{14, 1e6}})), InvalidInput);
        EXPECT_THROW(sa_cva::capital(fx_only({{"EUR", std::numeric_limits<Real>::quiet_NaN()}})), InvalidInput);
        EXPECT_THROW(sa_cva::capital(equity_only({{3, 0.0, std::numeric_limits<Real>::infinity()}})),
                     InvalidInput);
    }

} // namespace quantModeling
