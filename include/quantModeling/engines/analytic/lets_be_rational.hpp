#ifndef ENGINE_ANALYTIC_LETS_BE_RATIONAL_HPP
#define ENGINE_ANALYTIC_LETS_BE_RATIONAL_HPP

/**
 * @file lets_be_rational.hpp
 * @brief Black's formula and its inverse to the precision of double
 *        arithmetic: Peter Jäckel, "Let's Be Rational", Wilmott 2015(75)
 *        (kbase `jaeckel-2015-lets-be-rational`), issue #483.
 *
 * A C++ port of Jäckel's reference code (2013-2014 version, through its
 * Python port py_lets_be_rational 1.1.2, MIT, Gammon Capital 2017), with
 * W. J. Cody's erfc / erfcx (Math. Comp. 1969), Wichura's AS241 inverse
 * normal and Delbourgo-Gregory's rational cubic interpolation, as that code
 * uses them. Two places where the Python port departs from Jäckel's C are
 * restored: the bisection fallback of the upper-branch Householder loop
 * (its reset ran on every iteration), and the finiteness test on the upper
 * map's second derivative.
 *
 * Original notice, preserved as it asks:
 *
 *   Copyright © 2013-2014 Peter Jäckel.
 *   Permission to use, copy, modify, and distribute this software is freely
 *   granted, provided that this notice is preserved.
 *   WARRANTY DISCLAIMER: The Software is provided "as is" without warranty
 *   of any kind, either express or implied, including without limitation
 *   any implied warranties of condition, uninterrupted use, merchantability,
 *   fitness for a particular purpose, or non-infringement.
 *
 * Prices are undiscounted (forward measure); q = +1 for a call, -1 for a
 * put. The normalised Black function is b(x, s) = B / sqrt(F K) with
 * x = ln(F / K) and s = sigma sqrt(T).
 */

namespace quantModeling::lets_be_rational
{
    /// erfcx(x) = exp(x^2) erfc(x), Cody's rational approximations.
    double erfcx(double x) noexcept;

    /// The normalised call b(x, s), accurate to a few ulps for every input,
    /// tiny values included (asymptotic and small-s expansions, erfcx).
    double normalised_black_call(double x, double s) noexcept;

    /// db / ds.
    double normalised_vega(double x, double s) noexcept;

    /// The undiscounted Black price of a call (q = +1) or put (q = -1).
    double black(double F, double K, double sigma, double T, double q) noexcept;

    /**
     * @brief The implied volatility of an undiscounted call (q = +1) or put
     *        (q = -1) price: Jäckel's rational guess and two Householder(3)
     *        steps, no other iteration.
     *
     * NaN when there is no time value to invert (price at or below the
     * intrinsic value, which includes a time value lost in the rounding of
     * the price), at or above the maximum (F for a call, K for a put), or
     * for non-positive F, K or T.
     */
    double implied_volatility(double price, double F, double K, double T, double q) noexcept;

} // namespace quantModeling::lets_be_rational

#endif // ENGINE_ANALYTIC_LETS_BE_RATIONAL_HPP
