#pragma once
/**
 * @file multi_asset.hpp
 * @brief European options on several correlated lognormal assets, exact or
 *        by a converged quadrature (#502).
 *
 * Every asset is Black-Scholes with forward F_i, vol sigma_i and the
 * correlation C of their Brownian motions; prices are discounted by `df`.
 *
 * - `linear_option`: E[(sum_i w_i S_i(T) - K)^+] (a call; a put by parity)
 *   for any weights: baskets, spreads. After Choi 2018 ("Sum of all
 *   Black-Scholes-Merton models", J. Futures Markets 38(6), section 3): the
 *   log-returns are split into the forward-weighted direction
 *   Sigma g / sqrt(g' Sigma g), g = w F, and residual factors of small
 *   variance. Given those, the payoff in the first factor z is
 *   (sum_i c_i e^{v_i z} - K)^+, priced exactly between its crossings of K,
 *   every real root of the exponential sum found by recursion on its
 *   derivative (an m-term sum has at most m - 1). The residual factors are
 *   integrated by tensor Gauss-Hermite, the nodes per factor in proportion
 *   to its standard deviation, refined until three levels in a row agree.
 * - `exchange_option`: Margrabe 1978, the right to receive asset 1 for
 *   asset 2.
 * - `min_max_option`: Stulz 1982, calls and puts on the minimum or the
 *   maximum of two assets, through `bivariate_normal_cdf`, Genz 2004's
 *   algorithm (Statistics and Computing 14, after Drezner-Wesolowsky 1990):
 *   double precision.
 * - `min_max_option` on `LognormalAssets`: Johnson 1987 ("Options on the
 *   maximum or the minimum of several assets", J. Financial Quant. Anal.
 *   22(3)), calls and puts on the min or the max of n <= 3 assets. Each
 *   asset's leg is its forward times the probability, under the measure of
 *   that asset as numeraire, that it ends above the strike and above
 *   (below) every other: an n-variate normal CDF, the trivariate one by
 *   `trivariate_normal_cdf`. At n = 2 it is Stulz. An asset that does not
 *   move is a floor (max) or a cap (min) on the option on the others.
 * - `trivariate_normal_cdf`: Plackett's 1954 reduction as in Genz 2004 and
 *   his TVPACK code: the angles (arc sines) of the two smaller correlations
 *   scaled from 0 to 1, the bivariate CDF times a normal at 0 plus the
 *   integral of Plackett's derivative. When the variance of one variable given
 *   the two others is under 0.1 of its own, the path starts from the singular
 *   matrix next to the given one instead, whose CDF is a sum of bivariate ones
 *   (derived here, see multi_asset.cpp): the first path then ends in a layer
 *   its quadrature may not see. Both by globally adaptive Gauss-Kronrod
 *   (utils/gauss_kronrod.hpp) until the sum of |Kronrod - Gauss| is under
 *   3e-15. The work is bounded: 100 panels, 2,985 evaluations of the
 *   integrand (#819). Should the estimate still be above
 *   kTrivariateWorstError there, it throws a PricingError.
 *
 * Cost (measured, one core): a four-asset basket in a few milliseconds,
 * Choi's seven-asset G-7 basket in 0.2 to 1 s (10 s at worst) at the default
 * tolerance, within its seven published decimals.
 *
 * The test oracles of WP 34 lot 9 (tests/support/multi_asset_oracle.hpp) are
 * a separate implementation, by adaptive Gauss-Kronrod; they hold these.
 */
#include "quantModeling/core/types.hpp"

#include <vector>

namespace quantModeling::analytic
{
    /// n lognormal assets at one maturity. `correlation` is n x n, row-major.
    struct LognormalAssets
    {
        std::vector<Real> forwards;
        std::vector<Real> vols;
        std::vector<Real> correlation;
        Time maturity = 1.0;
        Real discount = 1.0;
    };

    struct QuadraturePrice
    {
        Real value = 0.0;
        /// |last level - the one before| (linear_option) or the sum of the
        /// panels' |Kronrod - Gauss|: the quadrature's error estimate.
        Real error_estimate = 0.0;
        /// Integrand evaluations: at the last level (linear_option), or all.
        long evaluations = 0;
    };

    /// Discounted E[(sum w_i S_i(T) - K)^+] (call) or E[(K - sum w_i S_i(T))^+]
    /// (put). The quadrature stops when three levels in a row agree within
    /// `relative_tolerance` (sum |w_i| F_i + |K|), undiscounted.
    QuadraturePrice linear_option(const LognormalAssets &assets, const std::vector<Real> &weights, Real strike,
                                  bool call, Real relative_tolerance = 1e-9);

    /// Margrabe: discounted E[(S_1(T) - S_2(T))^+].
    Real exchange_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Time T, Real df);

    /// Stulz: discounted E[(m - K)^+] (call) or E[(K - m)^+] (put), m the min
    /// or the max of S_1(T), S_2(T). |rho| < 1, positive vols, a finite strike.
    Real min_max_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Real K, Time T, Real df, bool call,
                        bool on_max);

    /// Johnson 1987: discounted E[(m - K)^+] (call) or E[(K - m)^+] (put), m
    /// the min or the max of the n <= 3 assets at their maturity. Vols >= 0,
    /// a positive definite correlation, a finite strike. K <= 0: the call is E[m] - K.
    ///
    /// Rounding: when ln S_i, alone or given another asset, or ln(S_i / S_j)
    /// has a small standard deviation sd at the maturity (a low vol, a short
    /// maturity, a correlation near +-1), some of Johnson's correlations are
    /// within sd^2 of +-1, and their rounding moves the price by about 1.1e-16
    /// max(F, K) / sd. Largest seen when climbing on the error (#819): 0.70 of
    /// it for vols up to 80 %, 1.12 up to 300 %. A price smaller than that can
    /// come out slightly negative. An asset of vol sqrt(T) <= 1e-8 is taken at
    /// its forward, an error of at most vol sqrt(T) F.
    Real min_max_option(const LognormalAssets &assets, Real K, bool call, bool on_max);

    /// The same price with its quadratures' summed error estimate and
    /// evaluations: at most 4 x 2,985, none when an asset does not move.
    QuadraturePrice min_max_option_quadrature(const LognormalAssets &assets, Real K, bool call, bool on_max);

    /// P(X < a, Y < b) for standard normals of correlation rho in [-1, 1];
    /// a and b of any size, infinite included.
    Real bivariate_normal_cdf(Real a, Real b, Real rho);

    /// A trivariate CDF whose quadrature stops at its cap with an error
    /// estimate above this throws. No argument tried reached the cap.
    inline constexpr Real kTrivariateWorstError = 1e-10;

    /// P(X1 < h1, X2 < h2, X3 < h3) for standard normals of a positive
    /// definite correlation (r12, r13, r23); infinite bounds allowed.
    /// Largest error found: 1.9e-14, by hill climbing (#819).
    Real trivariate_normal_cdf(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23);

    /// The same with the quadrature's error estimate and evaluations.
    QuadraturePrice trivariate_normal_quadrature(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23);
} // namespace quantModeling::analytic
