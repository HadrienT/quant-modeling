#ifndef UTILS_INCOMPLETE_GAMMA_HPP
#define UTILS_INCOMPLETE_GAMMA_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"

#include <cmath>

/**
 * @file incomplete_gamma.hpp
 * @brief The regularised incomplete gamma functions, host and device.
 *
 * The arithmetic of utils/special_functions.cpp (which calls these and adds
 * its argument checks and exceptions), moved to a header so that a GPU
 * kernel can call it: the absorbed CEV transition takes its atom at 0 from
 * Q(nu, u) on both sides (models/equity/cev_transition.hpp, issue #600).
 * Nothing here throws: a series or a fraction that does not converge returns
 * NaN, and the host caller turns it into its error.
 */
namespace quantModeling::gamma_detail
{
    constexpr int kMaxIterations = 100000;

    /// log(1 + t) - t, by its series where the two cancel.
    QM_HOST_DEVICE inline Real log1pmx(Real t)
    {
        using std::fabs;
        using std::log1p;
        if (fabs(t) > 0.5)
            return log1p(t) - t;
        Real term = t, sum = 0.0; // the n = 1 term of log(1 + t); n >= 2 below
        for (int n = 2; n < 200; ++n)
        {
            term *= -t;
            const Real add = term / n;
            sum += add;
            if (fabs(add) <= 1e-17 * fabs(sum))
                break;
        }
        return sum;
    }

    /// ln Gamma(a) - [(a - 1/2) ln a - a + ln(2 pi) / 2], Stirling's series,
    /// to double precision for a >= 10.
    QM_HOST_DEVICE inline Real stirling_remainder(Real a)
    {
        const Real ia = 1.0 / a, ia2 = ia * ia;
        return ia * (1.0 / 12.0 +
                     ia2 * (-1.0 / 360.0 +
                            ia2 * (1.0 / 1260.0 +
                                   ia2 * (-1.0 / 1680.0 +
                                          ia2 * (1.0 / 1188.0 + ia2 * (-691.0 / 360360.0 + ia2 / 156.0))))));
    }

    /// e^{a ln x - x - ln Gamma(a)}, the common prefactor. Written directly,
    /// its exponent cancels terms of size a ln a and loses eps a ln a of
    /// relative precision (1e-13 at a = 120); for a >= 10 it is
    /// a (log(1 + t) - t) + ln(a / 2 pi) / 2 - Stirling's remainder, with
    /// t = (x - a) / a, where nothing large cancels.
    QM_HOST_DEVICE inline Real gamma_prefactor(Real a, Real x)
    {
        using std::exp;
        using std::lgamma;
        using std::log;
        if (a < 10.0)
            return exp(a * log(x) - x - lgamma(a));
        constexpr Real two_pi = 6.283185307179586476925286766559;
        return exp(a * log1pmx((x - a) / a) + 0.5 * log(a / two_pi) - stirling_remainder(a));
    }

    /// P(a, x) by its series, accurate for x < a + 1; NaN if it does not converge.
    QM_HOST_DEVICE inline Real gamma_p_series(Real a, Real x)
    {
        using std::fabs;
        Real term = 1.0 / a, sum = term;
        for (int n = 1; n < kMaxIterations; ++n)
        {
            term *= x / (a + n);
            sum += term;
            if (fabs(term) < 1e-17 * fabs(sum))
                return sum * gamma_prefactor(a, x);
        }
        return NAN;
    }

    /// Q(a, x) by Legendre's continued fraction (modified Lentz), accurate
    /// for x >= a + 1; NaN if it does not converge.
    QM_HOST_DEVICE inline Real gamma_q_fraction(Real a, Real x)
    {
        using std::fabs;
        constexpr Real tiny = 1e-300;
        Real b = x + 1.0 - a, c = 1.0 / tiny, d = 1.0 / b, h = d;
        for (int n = 1; n < kMaxIterations; ++n)
        {
            const Real an = -n * (n - a);
            b += 2.0;
            d = an * d + b;
            if (fabs(d) < tiny)
                d = tiny;
            c = b + an / c;
            if (fabs(c) < tiny)
                c = tiny;
            d = 1.0 / d;
            const Real delta = d * c;
            h *= delta;
            if (fabs(delta - 1.0) < 1e-16)
                return h * gamma_prefactor(a, x);
        }
        return NAN;
    }

    /// P(a, x), a > 0, x >= 0 (unchecked).
    QM_HOST_DEVICE inline Real gamma_p(Real a, Real x)
    {
        if (x == 0.0)
            return 0.0;
        return x < a + 1.0 ? gamma_p_series(a, x) : 1.0 - gamma_q_fraction(a, x);
    }

    /// Q(a, x) = 1 - P(a, x), a > 0, x >= 0 (unchecked).
    QM_HOST_DEVICE inline Real gamma_q(Real a, Real x)
    {
        if (x == 0.0)
            return 1.0;
        return x < a + 1.0 ? 1.0 - gamma_p_series(a, x) : gamma_q_fraction(a, x);
    }
} // namespace quantModeling::gamma_detail

#endif // UTILS_INCOMPLETE_GAMMA_HPP
