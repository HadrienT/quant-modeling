#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/models/equity/sabr.hpp" // black76_call_price, for the Black-Scholes reduction test

#include <cmath>

namespace quantModeling
{
    namespace
    {
        constexpr Real kForward = 100.0;
        constexpr Real kTtm = 0.75;
        constexpr Real kDiscount = 0.96;
    } // namespace

    // ── Degenerate case: vanishing vol-of-vol reduces to Black-Scholes ──────
    // rho = 0 is deliberate: with v0 = theta and xi -> 0, the limiting
    // process no longer depends on rho (there is no variance-of-variance
    // left to correlate with), and by direct series expansion of D and G in
    // xi, term_v0 + term_theta -> -0.5*theta*ttm*u^2 - i*0.5*theta*ttm*u,
    // exactly the forward-measure GBM log-return characteristic function,
    // when rho = 0.
    //
    // xi = 1e-5 is deliberately extreme: an earlier, more direct
    // formulation of heston_log_return_characteristic_function computed
    // (beta - D) as an explicit subtraction of two O(1) complex numbers
    // whose true difference is O(xi^2), then divided by xi^2 -- a
    // catastrophic-cancellation amplifier that produced prices off by 5+
    // orders of magnitude at this xi (caught by this exact test before the
    // fix). The current implementation instead derives (beta - D) from the
    // identity beta^2 - D^2 = -xi^2*(u^2+iu), a division of two well-scaled
    // quantities with no cancellation -- this test's tight tolerance at an
    // extreme xi is what pins that fix in place.

    TEST(HestonCOS, ReducesToBlackScholesWhenVolOfVolVanishes)
    {
        const Real sigma = 0.25;
        const HestonParams p{/*v0=*/sigma * sigma, /*kappa=*/1.5, /*theta=*/sigma * sigma, /*xi=*/1e-5, /*rho=*/0.0};

        for (const Real strike : {70.0, 90.0, 100.0, 110.0, 135.0})
        {
            const Real heston_price = heston_cos_price(kForward, strike, kTtm, kDiscount, p, /*is_call=*/true);
            const Real bs_price = black76_call_price(kForward, strike, kTtm, sigma, kDiscount);
            EXPECT_NEAR(heston_price, bs_price, 1e-8) << "strike=" << strike; // O(xi^2): ~2e-10 (6e-7 before #635)
        }
    }

    TEST(HestonCOS, ConvergesToBlackScholesAtTheIntegratedVarianceAsVolOfVolVanishes)
    {
        // Issue 635: with xi -> 0 the variance follows its mean path, so the
        // price tends to Black's at the integrated variance theta T + (v0 -
        // theta)(1 - e^{-kappa T}) / kappa; the gap is O(xi rho) + O(xi^2).
        // Before, log((1 - G e^{-DT}) / (1 - G)) of a ratio within O(xi^2)
        // of 1, times kappa theta / xi^2, lost the digits: 6e-7 off at xi =
        // 1e-5, 5e-5 at 1e-6, 0.25 at 1e-8 and 1.25 at 1e-10 (v0 = 0.05,
        // theta = 0.04, T = 1). Now: with rho = 0 the gap is below 1e-10 from
        // xi = 1e-6 down; with rho != 0 the gap over xi converges to its
        // first-order coefficient, without a jump anywhere in between (the
        // old form drifted from xi ~ 1e-4).
        const Real T = 1.0, df = std::exp(-0.03);
        for (const Real rho : {0.0, -0.7, 0.5})
        {
            double first_order[3] = {0.0, 0.0, 0.0};
            int s = 0;
            for (const Real strike : {80.0, 100.0, 120.0})
            {
                double prev = 0.0;
                bool have_prev = false;
                for (Real xi = 1e-4; xi > 5e-13; xi /= std::sqrt(10.0))
                {
                    const HestonParams p{0.05, 1.5, 0.04, xi, rho};
                    const Real V = p.theta * T + (p.v0 - p.theta) * -std::expm1(-p.kappa * T) / p.kappa;
                    const Real gap = heston_cos_price(kForward, strike, T, df, p, true) -
                                     black76_call_price(kForward, strike, T, std::sqrt(V / T), df);
                    if (rho == 0.0)
                    {
                        // O(xi^2): below 1e-10 from 1e-6, 2e-14 at the end.
                        if (xi < 1.1e-6)
                        {
                            EXPECT_LT(std::abs(gap), 1e-10) << "xi=" << xi << " K=" << strike;
                        }
                        continue;
                    }
                    const double slope = gap / xi;
                    // gap / xi settles: from one xi to the next it moves by
                    // the O(xi) second-order term (1.2 % from 1e-4 to 3e-5)
                    // plus the rounding of the gap (3e-14 on a price of 10) over xi.
                    if (have_prev)
                    {
                        EXPECT_NEAR(slope, prev, 200.0 * xi * std::sqrt(10.0) * std::abs(prev) + 1e-13 / xi)
                            << "rho=" << rho << " xi=" << xi;
                    }
                    prev = slope, have_prev = true;
                    if (xi < 1e-11)
                    {
                        EXPECT_LT(std::abs(gap), 1e-10) << "rho=" << rho << " K=" << strike;
                    }
                    first_order[s] = slope;
                }
                ++s;
            }
            if (rho != 0.0) // the first-order term is O(rho): not zero
            {
                EXPECT_GT(std::abs(first_order[1]), 1e-3) << rho;
            }
        }
    }

    // ── Put-call parity ──────────────────────────────────────────────────────

    TEST(HestonCOS, SatisfiesPutCallParity)
    {
        const HestonParams p{0.04, 1.5, 0.045, 0.4, -0.6};
        for (const Real strike : {80.0, 100.0, 120.0})
        {
            const Real call = heston_cos_price(kForward, strike, kTtm, kDiscount, p, /*is_call=*/true);
            const Real put = heston_cos_price(kForward, strike, kTtm, kDiscount, p, /*is_call=*/false);
            EXPECT_NEAR(call - put, kDiscount * (kForward - strike), 1e-8);
        }
    }

    // ── No-arbitrage bounds ───────────────────────────────────────────────────

    TEST(HestonCOS, CallPriceRespectsNoArbitrageBounds)
    {
        const HestonParams p{0.05, 1.2, 0.05, 0.5, -0.7};
        for (const Real strike : {60.0, 100.0, 140.0})
        {
            const Real call = heston_cos_price(kForward, strike, kTtm, kDiscount, p, /*is_call=*/true);
            const Real intrinsic = kDiscount * std::max(kForward - strike, 0.0);
            EXPECT_GE(call, intrinsic - 1e-8);
            EXPECT_LE(call, kDiscount * kForward + 1e-8);
        }
    }

    TEST(HestonCOS, PutPriceRespectsNoArbitrageBounds)
    {
        const HestonParams p{0.05, 1.2, 0.05, 0.5, -0.7};
        for (const Real strike : {60.0, 100.0, 140.0})
        {
            const Real put = heston_cos_price(kForward, strike, kTtm, kDiscount, p, /*is_call=*/false);
            const Real intrinsic = kDiscount * std::max(strike - kForward, 0.0);
            EXPECT_GE(put, intrinsic - 1e-8);
            EXPECT_LE(put, kDiscount * strike + 1e-8);
        }
    }

    // ── Strike outside the truncation range ──────────────────────────────────
    // A short maturity or a low variance makes the distribution narrow next
    // to |ln(F/K)|: the range [a,b] no longer contains the strike. The price
    // is then the intrinsic value to machine precision, not a number that
    // only looks like a price (issue #168, whose cases these are).

    TEST(HestonCOS, IsTheIntrinsicValueWhenTheStrikeIsFarOutsideTheRange)
    {
        struct Case
        {
            Real ttm, v0, forward;
        };
        for (const Case c : {Case{0.02, 0.0005, 80.0}, Case{0.02, 0.0005, 120.0},
                             Case{1.0 / 126.0, 0.005, 80.0}, Case{1.0 / 252.0, 0.04, 80.0},
                             Case{1.0 / 252.0, 0.0005, 105.0}})
        {
            const HestonParams p{c.v0, 2.0, 0.04, 0.5, -0.7};
            const Real call = heston_cos_price(c.forward, 100.0, c.ttm, 1.0, p, /*is_call=*/true);
            const Real put = heston_cos_price(c.forward, 100.0, c.ttm, 1.0, p, /*is_call=*/false);
            EXPECT_NEAR(call, std::max(c.forward - 100.0, 0.0), 1e-8)
                << "ttm=" << c.ttm << " v0=" << c.v0 << " forward=" << c.forward;
            EXPECT_NEAR(put, std::max(100.0 - c.forward, 0.0), 1e-8)
                << "ttm=" << c.ttm << " v0=" << c.v0 << " forward=" << c.forward;
        }
    }

    TEST(HestonCOS, StaysWithinBoundsAndMonotoneAsTheForwardCrossesTheRange)
    {
        // One day to expiry: the range is about +-13 % around the forward,
        // so this sweep starts with the strike above the range, crosses it,
        // and ends with the strike below it.
        const HestonParams p{0.04, 2.0, 0.04, 0.5, -0.7};
        const Real ttm = 1.0 / 252.0;
        const Real strike = 100.0;
        Real previous_call = 0.0;
        Real previous_put = kDiscount * strike;
        for (Real forward = 50.0; forward <= 200.0; forward += 0.5)
        {
            const Real call = heston_cos_price(forward, strike, ttm, kDiscount, p, /*is_call=*/true);
            const Real put = heston_cos_price(forward, strike, ttm, kDiscount, p, /*is_call=*/false);
            EXPECT_GE(call, kDiscount * std::max(forward - strike, 0.0) - 1e-8) << "forward=" << forward;
            EXPECT_LE(call, kDiscount * forward + 1e-8) << "forward=" << forward;
            EXPECT_GE(put, kDiscount * std::max(strike - forward, 0.0) - 1e-8) << "forward=" << forward;
            EXPECT_LE(put, kDiscount * strike + 1e-8) << "forward=" << forward;
            EXPECT_GE(call, previous_call - 1e-8) << "forward=" << forward;
            EXPECT_LE(put, previous_put + 1e-8) << "forward=" << forward;
            previous_call = call;
            previous_put = put;
        }
    }

    // ── Monotonicity ──────────────────────────────────────────────────────────

    TEST(HestonCOS, CallPriceIsDecreasingInStrike)
    {
        const HestonParams p{0.04, 1.5, 0.045, 0.4, -0.6};
        Real previous = heston_cos_price(kForward, 60.0, kTtm, kDiscount, p, true);
        for (const Real strike : {70.0, 85.0, 100.0, 115.0, 130.0, 150.0})
        {
            const Real price = heston_cos_price(kForward, strike, kTtm, kDiscount, p, true);
            EXPECT_LT(price, previous);
            previous = price;
        }
    }

    // ── Convergence in the number of cosine terms ────────────────────────────

    TEST(HestonCOS, PriceStabilizesAsTermCountIncreases)
    {
        const HestonParams p{0.04, 1.5, 0.045, 0.4, -0.6};
        HestonCOSSettings coarse;
        coarse.n_terms = 32;
        HestonCOSSettings fine;
        fine.n_terms = 256;

        for (const Real strike : {80.0, 100.0, 120.0})
        {
            const Real coarse_price = heston_cos_price(kForward, strike, kTtm, kDiscount, p, true, coarse);
            const Real fine_price = heston_cos_price(kForward, strike, kTtm, kDiscount, p, true, fine);
            EXPECT_NEAR(coarse_price, fine_price, 1e-2) << "strike=" << strike;
        }
    }

    TEST(HestonCOS, FellerViolatingParamsStillProduceAFiniteSaneCallPrice)
    {
        // Feller's condition being violated (variance can touch zero) is a
        // modeling caveat, not a reason the characteristic function or the
        // pricing formula should misbehave -- see feller_condition_satisfied's
        // doc comment.
        const HestonParams p{0.04, 0.5, 0.04, 0.9, -0.7}; // 2*0.5*0.04=0.04 < 0.81
        ASSERT_FALSE(feller_condition_satisfied(p));

        const Real call = heston_cos_price(kForward, 100.0, kTtm, kDiscount, p, true);
        EXPECT_TRUE(std::isfinite(call));
        EXPECT_GT(call, 0.0);
        EXPECT_LT(call, kDiscount * kForward);
    }

    TEST(HestonCOS, DefaultsHoldAFatTailWhereTheFellerBoundIsBrokenTenfold)
    {
        // Issue #471: SPY-like parameters, 2 kappa theta / xi^2 = 0.1. The old
        // range c1 +- 10 sqrt(c2) cut the tail: 0.4 % low on the 80 put and
        // 1.4 % on the 120 call whatever N. The defaults now match a range
        // three times wider with 8192 terms, and the 2D PDE (#461, 800 x 400
        // x 400, v_max 3) to its own error.
        const HestonParams p{0.03, 1.0, 0.04, 0.9, -0.7};
        const Real T = 1.0, F = 100.0 * std::exp(0.02 * T), df = std::exp(-0.03 * T);
        HestonCOSSettings wide;
        wide.truncation_L = 40.0;
        wide.n_terms = 8192;
        wide.max_terms = 8192;
        const Real put = heston_cos_price(F, 80.0, T, df, p, false);
        const Real call = heston_cos_price(F, 120.0, T, df, p, true);
        EXPECT_NEAR(put, heston_cos_price(F, 80.0, T, df, p, false, wide), 1e-10);
        EXPECT_NEAR(call, heston_cos_price(F, 120.0, T, df, p, true, wide), 1e-10);
        EXPECT_NEAR(put, 1.426435, 1.5e-4);
        EXPECT_NEAR(call, 0.385312, 1.5e-4);
    }

} // namespace quantModeling
