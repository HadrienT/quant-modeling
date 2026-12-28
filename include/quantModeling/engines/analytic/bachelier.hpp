#ifndef ENGINE_ANALYTIC_BACHELIER_HPP
#define ENGINE_ANALYTIC_BACHELIER_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"

#include <cmath>
#include <limits>

/**
 * @file bachelier.hpp
 * @brief The normal model's vega and implied volatility, written once for the
 *        host and the device: engines/analytic/swap.hpp's functions call
 *        these, and so does the SIMM kernel (blueprint/wp/23-xva.md §20,
 *        lot G5), whose vega is taken to the normal volatility a price
 *        implies.
 */

namespace quantModeling::bachelier
{
    QM_HOST_DEVICE inline Real pdf(Real x)
    {
        using std::exp;
        return 0.39894228040143267793994605993438 * exp(-0.5 * x * x);
    }

    QM_HOST_DEVICE inline Real cdf(Real x)
    {
        using std::erfc;
        return 0.5 * erfc(-x / 1.4142135623730951);
    }

    /// annuity · √T · φ((F − K) / (σ √T)); 0 without a volatility or a time.
    QM_HOST_DEVICE inline Real vega(Real forward, Real strike, Time expiry, Real normal_vol, Real annuity)
    {
        using std::sqrt;
        if (!(expiry > 0.0) || !(normal_vol > 0.0))
            return 0.0;
        const Real sd = normal_vol * sqrt(expiry);
        return annuity * sqrt(expiry) * pdf((forward - strike) / sd);
    }

    /// annuity · (sd φ(m / sd) − m Φ(−m / sd)), m = |F − K|: what an option
    /// is worth above its intrinsic value.
    QM_HOST_DEVICE inline Real time_value(Real m, Real sigma, Real sqrt_expiry, Real annuity)
    {
        const Real sd = sigma * sqrt_expiry;
        return annuity * (sd * pdf(m / sd) - m * cdf(-m / sd));
    }

    /// The normal volatility `price` implies; NaN when it implies none (at or
    /// below the intrinsic value, or above σ = 1).
    QM_HOST_DEVICE inline Real implied_vol(bool payer, Real price, Real forward, Real strike, Time expiry,
                                           Real annuity)
    {
        using std::fabs;
        using std::sqrt;
        const Real nan = std::numeric_limits<Real>::quiet_NaN();
        if (!(expiry > 0.0) || !(annuity > 0.0))
            return nan;
        const Real moneyness = (payer ? 1.0 : -1.0) * (forward - strike);
        const Real intrinsic = annuity * (moneyness > 0.0 ? moneyness : 0.0);
        // Invert the time value: the same for payer and receiver, and free of
        // the cancellation the in-the-money formula carries.
        const Real target = price - intrinsic;
        if (!(target > 0.0))
            return nan;
        const Real m = fabs(forward - strike), sqrtT = sqrt(expiry);
        // σ → 0 has no time value; σ = 1 (10 000bp) is past any real quote.
        Real lo = 0.0, hi = 1.0;
        if (time_value(m, hi, sqrtT, annuity) < target)
            return nan;
        // ATM start: time value = A σ √(T / 2π).
        Real sigma = target / (annuity * sqrtT / sqrt(2.0 * 3.14159265358979323846));
        sigma = sigma < 1e-8 ? 1e-8 : (hi < sigma ? hi : sigma);
        for (int iter = 0; iter < 200; ++iter)
        {
            const Real diff = time_value(m, sigma, sqrtT, annuity) - target;
            if (diff == 0.0)
                return sigma;
            (diff > 0.0 ? hi : lo) = sigma;
            const Real slope = annuity * sqrtT * pdf(m / (sigma * sqrtT));
            Real next = slope > 0.0 ? sigma - diff / slope : 0.5 * (lo + hi);
            if (!(next > lo && next < hi))
                next = 0.5 * (lo + hi);
            if (fabs(next - sigma) <= 1e-14 * sigma)
                return next;
            sigma = next;
        }
        return hi - lo <= 1e-10 * hi ? sigma : nan;
    }
} // namespace quantModeling::bachelier

#endif // ENGINE_ANALYTIC_BACHELIER_HPP
