#include <gtest/gtest.h>

#include "quantModeling/market/raw_vol_surface.hpp"
#include "quantModeling/market/svi_calibration.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace quantModeling
{
    namespace
    {

        SVIParams nice_params()
        {
            SVIParams p;
            p.a = 0.04;
            p.b = 0.10;
            p.rho = -0.40;
            p.m = 0.0;
            p.sigma = 0.30;
            return p;
        }

        Real bs_call_price(Real S, Real K, Real T, Real r, Real sigma)
        {
            const Real vol_sqrt_t = sigma * std::sqrt(T);
            const Real d1 = (std::log(S / K) + (r + 0.5 * sigma * sigma) * T) / vol_sqrt_t;
            const Real d2 = d1 - vol_sqrt_t;
            return S * norm_cdf(d1) - K * std::exp(-r * T) * norm_cdf(d2);
        }

        /// A synthetic, arbitrage-free option chain generated from a known
        /// SVI slice: every quote's implied vol and price agree exactly with
        /// `true_params`, so nothing should be dropped by RawVolSurface's
        /// cleaning stage and SVI calibration should recover the slice.
        std::vector<RawOptionQuote> synthetic_chain(Real spot, Real ttm, const SVIParams &true_params)
        {
            std::vector<RawOptionQuote> raw;
            for (Real strike = 75.0; strike <= 130.0; strike += 2.5)
            {
                const Real k = std::log(strike / spot); // r = q = 0, so F = spot
                const Real iv = svi_implied_vol(k, ttm, true_params);
                const Real price = bs_call_price(spot, strike, ttm, 0.0, iv);

                RawOptionQuote q;
                q.strike = strike;
                q.ttm = ttm;
                q.is_call = true;
                q.bid = price - 0.001;
                q.ask = price + 0.001;
                q.last = price;
                q.volume = 500;
                q.open_interest = 1000;
                q.implied_vol = iv;
                q.has_iv = true;
                raw.push_back(q);
            }
            return raw;
        }

    } // namespace

    // ── svi_quotes_from_raw_surface ─────────────────────────────────────────

    TEST(SVICalibration, ExtractsQuotesOnlyAtTheRequestedMaturity)
    {
        // Two full, independently uniform strike grids at two maturities --
        // deliberately not a single grid with one point plucked out, which
        // would leave a gap that the (spacing-sensitive, by design) discrete
        // butterfly check legitimately flags. The 1y slice uses a distinctly
        // larger `a` so its total variance is unambiguously larger at every
        // strike (not merely equal up to floating-point round-trip), keeping
        // the calendar-arbitrage stage from touching either grid.
        SVIParams params_1y = nice_params();
        params_1y.a += 0.05;

        std::vector<RawOptionQuote> raw = synthetic_chain(100.0, 0.5, nice_params());
        const std::vector<RawOptionQuote> raw_1y = synthetic_chain(100.0, 1.0, params_1y);
        const std::size_t n_at_05 = raw.size();
        const std::size_t n_at_10 = raw_1y.size();
        raw.insert(raw.end(), raw_1y.begin(), raw_1y.end());

        RawVolSurface surface(raw, 100.0, 0.0, 0.0);
        const auto quotes_05 = svi_quotes_from_raw_surface(surface, 0.5);
        const auto quotes_10 = svi_quotes_from_raw_surface(surface, 1.0);

        EXPECT_EQ(quotes_05.size(), n_at_05);
        EXPECT_EQ(quotes_10.size(), n_at_10);
    }

    TEST(SVICalibration, ExtractedLogMoneynessMatchesTheSurfaceCoordinate)
    {
        std::vector<RawOptionQuote> raw = synthetic_chain(100.0, 0.5, nice_params());
        RawVolSurface surface(raw, 100.0, 0.02, 0.0);
        const auto quotes = svi_quotes_from_raw_surface(surface, 0.5);

        std::vector<RawOptionQuote> raw_at_05;
        for (const auto &q : surface.quotes())
            if (q.has_iv && q.ttm == 0.5)
                raw_at_05.push_back(q);

        ASSERT_FALSE(quotes.empty());
        ASSERT_EQ(quotes.size(), raw_at_05.size());
        for (std::size_t i = 0; i < quotes.size(); ++i)
        {
            EXPECT_NEAR(quotes[i].log_moneyness, surface.log_moneyness(raw_at_05[i].strike, 0.5), 1e-9);
            EXPECT_DOUBLE_EQ(quotes[i].market_iv, raw_at_05[i].implied_vol);
            EXPECT_GT(quotes[i].weight, 0.0);
        }
    }

    // ── calibrate_svi_slice ──────────────────────────────────────────────────

    TEST(SVICalibration, EmptyQuotesDoNotCrashAndAreNotArbitrageFree)
    {
        const auto result = calibrate_svi_slice({}, 0.5);
        EXPECT_FALSE(result.butterfly_arbitrage_free);
    }

    TEST(SVICalibration, EnforcesASigmaFloorAndABCeilingRegardlessOfDataScale)
    {
        // A narrow-k-range, high-implied-vol slice: exactly the shape that,
        // against a real GOOGL chain, let the optimizer collapse sigma
        // toward 0 (b's old ceiling scaled with w_max/k_span, so a narrow
        // range with sizeable vol let it reach the teens) paired with rho
        // pinned at +-0.999 -- a genuine local optimum, not a starting-point
        // problem: multi-start converged to the same point from every
        // tested start. Bounding sigma away from 0 and b away from
        // implausibly large values is the fix; this checks the bounds
        // themselves are actually set that way, independent of what any
        // particular optimizer run converges to.
        std::vector<SVISliceQuote> quotes;
        for (const Real k : {-0.02, -0.01, 0.0, 0.01, 0.02})
        {
            SVISliceQuote q;
            q.log_moneyness = k;
            q.market_iv = 0.6; // large iv -> large w_max, which used to inflate b's ceiling
            q.weight = 1.0;
            quotes.push_back(q);
        }

        const SVISliceObjective objective(quotes, 1.0);
        EXPECT_GE(objective.lower_bounds()[4], 0.02 - 1e-12); // sigma floor
        EXPECT_LE(objective.upper_bounds()[1], 5.0 + 1e-12);  // b ceiling
    }

    TEST(SVICalibration, RecoversTheSmileFunctionallyFromNoiselessSyntheticQuotes)
    {
        const Real spot = 100.0, ttm = 0.5;
        const SVIParams truth = nice_params();

        std::vector<RawOptionQuote> raw = synthetic_chain(spot, ttm, truth);
        RawVolSurface surface(raw, spot, 0.0, 0.0);
        const auto quotes = svi_quotes_from_raw_surface(surface, ttm);
        ASSERT_GE(quotes.size(), 10u);

        const auto result = calibrate_svi_slice(quotes, ttm);

        EXPECT_TRUE(result.report.converged);
        // SVI's parameters are not always individually identifiable from a
        // bounded strike range (several (a,b,rho,m,sigma) can trace nearly the
        // same curve), so the property that must hold is the *fit*, not
        // parameter equality: the calibrated curve must reproduce the true
        // smile at every quoted point.
        for (const auto &sq : quotes)
        {
            const Real fitted_iv = svi_implied_vol(sq.log_moneyness, ttm, result.params);
            // The quotes are the truth's own vols, so the fit is exact up to
            // the search's tolerance (#794: 2e-3 before, when the
            // five-parameter Levenberg-Marquardt stopped short of it).
            EXPECT_NEAR(fitted_iv, sq.market_iv, 1e-6);
        }
        EXPECT_LT(result.report.rmse, 1e-6);
        EXPECT_TRUE(result.butterfly_arbitrage_free);
    }

    // ── Calendar-arbitrage check between calibrated slices ──────────────────

    TEST(SVICalibration, DetectsCalendarArbitrageBetweenTwoCalibratedSlices)
    {
        SVISliceCalibration shorter;
        shorter.ttm = 0.25;
        shorter.params = nice_params();
        shorter.params.a = 0.08; // deliberately large total variance for the short maturity

        SVISliceCalibration longer;
        longer.ttm = 0.50;
        longer.params = nice_params();
        longer.params.a = 0.04; // and small for the long one: total variance must decrease -- arbitrage

        EXPECT_FALSE(svi_slices_are_calendar_arbitrage_free(shorter, longer, -1.0, 1.0));
    }

    TEST(SVICalibration, AcceptsATrulyIncreasingCalendarPair)
    {
        SVISliceCalibration shorter;
        shorter.ttm = 0.25;
        shorter.params = nice_params();
        shorter.params.a = 0.02;

        SVISliceCalibration longer;
        longer.ttm = 0.50;
        longer.params = nice_params();
        longer.params.a = 0.06; // strictly more total variance everywhere on the grid

        EXPECT_TRUE(svi_slices_are_calendar_arbitrage_free(shorter, longer, -1.0, 1.0));
    }

    TEST(SVICalibration, RejectsSlicesPassedOutOfMaturityOrder)
    {
        SVISliceCalibration a;
        a.ttm = 0.5;
        a.params = nice_params();
        SVISliceCalibration b;
        b.ttm = 0.25;
        b.params = nice_params();

        EXPECT_FALSE(svi_slices_are_calendar_arbitrage_free(a, b, -1.0, 1.0));
    }

    // ── Quasi-explicit reduction (#794) ─────────────────────────────────────

    namespace
    {
        /// A slice with little curvature over its quoted range (large sigma,
        /// negative a, narrow k): the flat valley of a, b and sigma where the
        /// five-parameter Levenberg-Marquardt stopped at its iteration cap on
        /// most stored TSLA slices. A deterministic wiggle of 0.3 vol point
        /// stands for the quotes' noise, so no parameter set fits exactly.
        std::vector<SVISliceQuote> flat_valley_quotes(Real ttm)
        {
            SVIParams p;
            p.a = -0.15;
            p.b = 0.35;
            p.rho = -0.5;
            p.m = 0.05;
            p.sigma = 1.4;
            std::vector<SVISliceQuote> quotes;
            for (int i = 0; i < 21; ++i)
            {
                SVISliceQuote q;
                q.log_moneyness = -0.25 + 0.025 * i;
                q.market_iv = svi_implied_vol(q.log_moneyness, ttm, p) + 0.003 * std::sin(1.7 * i + 0.3);
                q.weight = 1.0 + 0.5 * std::cos(0.9 * i);
                quotes.push_back(q);
            }
            return quotes;
        }

        Real weighted_cost(const std::vector<SVISliceQuote> &quotes, Real ttm, const SVIParams &p)
        {
            Real c = 0.0;
            for (const auto &q : quotes)
            {
                const Real e = svi_implied_vol(q.log_moneyness, ttm, p) - q.market_iv;
                c += q.weight * e * e;
            }
            return c;
        }
    } // namespace

    TEST(SVIQuasiExplicit, TheLinearFitIsTheMinimumOverItsPolytope)
    {
        // Property: no feasible (a, c, d) has a lower cost than the
        // enumerated face minimisers, here against 200,000 feasible points
        // drawn over the box, and the fit itself is feasible.
        std::vector<Real> y, z, u;
        for (int i = 0; i < 15; ++i)
        {
            y.push_back(-2.0 + 0.3 * i);
            z.push_back(0.05 + 0.02 * std::sin(0.8 * i) - 0.015 * (-2.0 + 0.3 * i));
            u.push_back(1.0 + 0.4 * std::cos(1.3 * i));
        }
        detail::SviLinearBounds box;
        box.a_lo = -0.1;
        box.a_hi = 0.2;
        box.c_hi = 0.02; // binds: the unconstrained fit wants a larger c
        box.rho_max = 0.999;
        const detail::SviLinearFit fit = detail::svi_linear_fit(y, z, u, box);
        EXPECT_GE(fit.a, box.a_lo - 1e-14);
        EXPECT_LE(fit.a, box.a_hi + 1e-14);
        EXPECT_GE(fit.c, -1e-14);
        EXPECT_LE(fit.c, box.c_hi + 1e-14);
        EXPECT_LE(std::fabs(fit.d), box.rho_max * fit.c + 1e-14);

        auto cost = [&](Real a, Real c, Real d)
        {
            Real acc = 0.0;
            for (std::size_t i = 0; i < y.size(); ++i)
            {
                const Real e = a + d * y[i] + c * std::sqrt(y[i] * y[i] + 1.0) - z[i];
                acc += u[i] * e * e;
            }
            return acc;
        };
        EXPECT_NEAR(cost(fit.a, fit.c, fit.d), fit.cost, 1e-15);
        std::uint64_t state = 12345;
        auto uniform = [&]
        {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            return static_cast<Real>(state >> 11) * 0x1.0p-53;
        };
        for (int n = 0; n < 200000; ++n)
        {
            const Real a = box.a_lo + (box.a_hi - box.a_lo) * uniform();
            const Real c = box.c_hi * uniform();
            const Real d = box.rho_max * c * (2.0 * uniform() - 1.0);
            ASSERT_GE(cost(a, c, d), fit.cost * (1.0 - 1e-12)) << a << " " << c << " " << d;
        }
    }

    TEST(SVIQuasiExplicit, AFlatValleyConvergesToAFirstOrderMinimum)
    {
        const Real ttm = 0.4;
        const auto quotes = flat_valley_quotes(ttm);
        const auto result = calibrate_svi_slice(quotes, ttm);
        EXPECT_TRUE(result.report.converged);
        const Real cost = weighted_cost(quotes, ttm, result.params);

        // Five-parameter Levenberg-Marquardt started at the result has no
        // descent left to take: the profile's minimum is the full problem's
        // (up to the search's tolerance, 1e-9 of the cost).
        const SVISliceObjective objective(quotes, ttm);
        const auto polish = calibration::levenberg_marquardt(objective, SVISliceObjective::pack(result.params));
        const Real polished = weighted_cost(quotes, ttm, SVISliceObjective::unpack(polish.params));
        EXPECT_GE(polished, cost * (1.0 - 1e-9));

        // And no start of the former multi-start search finds a lower cost.
        for (const auto &start : objective.initial_guess_candidates())
        {
            const auto lm = calibration::levenberg_marquardt(objective, start);
            const Real c = weighted_cost(quotes, ttm, SVISliceObjective::unpack(lm.params));
            EXPECT_GE(c, cost * (1.0 - 1e-9));
        }
    }

    TEST(SVIQuasiExplicit, TheFitDoesNotDependOnTheQuotesOrder)
    {
        // The slice is a function of the quotes, not of a path: reversing
        // them gives the same smile to the search's tolerance.
        const Real ttm = 0.4;
        auto quotes = flat_valley_quotes(ttm);
        const auto forward = calibrate_svi_slice(quotes, ttm);
        std::reverse(quotes.begin(), quotes.end());
        const auto backward = calibrate_svi_slice(quotes, ttm);
        for (const auto &q : quotes)
            EXPECT_NEAR(svi_implied_vol(q.log_moneyness, ttm, forward.params),
                        svi_implied_vol(q.log_moneyness, ttm, backward.params), 1e-7);
    }

} // namespace quantModeling
