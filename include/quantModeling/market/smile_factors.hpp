#ifndef MARKET_SMILE_FACTORS_HPP
#define MARKET_SMILE_FACTORS_HPP

#include "quantModeling/core/types.hpp"

#include <vector>

/**
 * @file
 * @brief An implied-vol surface reduced to a few risk factors: at each pillar
 *        maturity, the level, the skew and the curvature of the smile.
 *
 * This is the surface a risk system follows from one day to the next
 * (blueprint/wp/40-exotic-desk.md), not one to price from: a parabola is not
 * free of arbitrage and it does not fit every quote. What it misses is
 * precisely what a P&L explain has to show as unexplained.
 *
 * On one expiry T, with F its forward and x = ln(K / F) / sqrt(T):
 *
 *     sigma(K) = level + skew x + curvature x^2.
 *
 * The division by sqrt(T) makes one factor comparable across maturities. The
 * same parabola in log-moneyness is the ad hoc smile of Dumas, Fleming and
 * Whaley (1998), Implied volatility functions: empirical tests, Journal of
 * Finance 53(6), written there in the strike.
 */
namespace quantModeling
{
    struct SmileFactors
    {
        Real level = 0.0;     ///< the vol at the forward
        Real skew = 0.0;      ///< per unit of x
        Real curvature = 0.0; ///< per unit of x squared (half the second derivative)

        Real vol(Real x) const { return level + x * (skew + x * curvature); }
    };

    /// x = ln(K / F) / sqrt(T).
    Real smile_moneyness(Real strike, Real forward, Time expiry);

    /// The least-squares parabola through the quotes of one expiry, every
    /// quote with the same weight.
    /// @throws InvalidInput for fewer than three distinct strikes, or a
    ///         strike, forward, expiry or vol that is not finite and > 0.
    SmileFactors fit_smile_factors(const std::vector<Real> &strikes, const std::vector<Real> &vols, Real forward,
                                   Time expiry);

    /// The factors of a surface on increasing maturities. Between two of them
    /// the level is linear in total variance, the skew and the curvature are
    /// linear in time; outside, all three are flat.
    struct SmileFactorCurve
    {
        std::vector<Time> expiries;
        std::vector<SmileFactors> factors;

        SmileFactors at(Time t) const;

        /// The same surface seen on other maturities (the constant ones a risk
        /// system keeps, while listed expiries roll down).
        SmileFactorCurve on(const std::vector<Time> &pillars) const;

        /// @throws InvalidInput when empty, not increasing or not finite.
        void check() const;
    };
} // namespace quantModeling

#endif
