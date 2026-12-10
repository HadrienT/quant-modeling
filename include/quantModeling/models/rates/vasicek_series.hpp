#ifndef MODELS_RATES_VASICEK_SERIES_HPP
#define MODELS_RATES_VASICEK_SERIES_HPP

#include "quantModeling/aad/number.hpp"

#include <cmath>

/**
 * @file vasicek_series.hpp
 * @brief The functions of x = a tau behind the Vasicek / constant-theta
 *        Hull-White bond and transition formulas, without cancellation as
 *        a -> 0 (#516).
 *
 * Written directly, ln A(tau) = (B - tau)(a^2 b - sigma^2 / 2) / a^2
 * - sigma^2 B^2 / (4a) cancels two terms of size sigma^2 tau^2 / (4a) and
 * loses digits as 1 / a^2 (P(0, 10) wrong by 2.9e-4 at a = 1e-6, not finite at
 * 1e-8), and the variance of the integrated rate over one step,
 * sigma^2 (dt - 2 B + h) / a^2, loses them as 1 / (a dt)^2 (1.5 % off at
 * a = 0.01 on a daily step). Each function below is a power series below
 * |x| = 1 and its closed form above, where the closed form loses at most a
 * digit. The series' limits at x = 0 are Ho-Lee's.
 *
 * Templated on the scalar so that the AAD simulation models share them;
 * the branch and the truncation read the value only.
 */
namespace quantModeling::vasicek_series
{
    namespace detail
    {
        /// sum_{n >= n0} coef(n) x^{n - n0}, stopped when a term no longer
        /// moves the sum at double precision.
        template <class T, class Coef>
        T power_series(const T &x, int n0, Coef coef)
        {
            T sum(0.0);
            T xp(1.0);
            for (int n = n0; n < n0 + 60; ++n)
            {
                const double c = coef(n);
                const T term = c * xp;
                sum = sum + term;
                if (n > n0 + 2 && std::abs(to_double(term)) <= 1e-17 * std::abs(to_double(sum)))
                    break;
                xp = xp * x;
            }
            return sum;
        }

        inline double factorial(int n)
        {
            double f = 1.0;
            for (int k = 2; k <= n; ++k)
                f *= k;
            return f;
        }
    } // namespace detail

    /// c1(x) = ((1 - e^{-x}) / x - 1) / x = sum_{n >= 1} (-1)^n x^{n-1} / (n+1)!,
    /// so that B(tau) - tau = tau x c1(x); c1(0) = -1/2.
    template <class T>
    T c1(const T &x)
    {
        using std::exp;
        if (std::abs(to_double(x)) > 1.0)
            return ((T(1.0) - exp(-x)) / x - T(1.0)) / x;
        return detail::power_series(x, 1, [](int n)
                                    { return ((n % 2) ? -1.0 : 1.0) / detail::factorial(n + 1); });
    }

    /// phi(x) = (1 - e^{-x}) / x, so that B(tau) = tau phi(a tau); phi(0) = 1.
    template <class T>
    T phi(const T &x)
    {
        return T(1.0) + x * c1(x);
    }

    /// g2(x) = [(1 - e^{-x}) - x + (1 - e^{-x})^2 / 2] / x^3
    ///       = sum_{n >= 3} (-1)^n (2^{n-1} - 2) x^{n-3} / n!; g2(0) = -1/3.
    /// The Vasicek convexity term: ln A = b (B - tau) - sigma^2 tau^3 g2(a tau) / 2.
    template <class T>
    T g2(const T &x)
    {
        using std::exp;
        if (std::abs(to_double(x)) > 1.0)
        {
            const T u = T(1.0) - exp(-x);
            return (u - x + T(0.5) * u * u) / (x * x * x);
        }
        return detail::power_series(x, 3,
                                    [](int n)
                                    { return ((n % 2) ? -1.0 : 1.0) * (std::ldexp(1.0, n - 1) - 2.0) / detail::factorial(n); });
    }

    /// k(x) = (c1(2x) - c1(x)) / x = sum_{n >= 2} (-1)^n (2^{n-1} - 1) x^{n-2} / (n+1)!;
    /// k(0) = 1/6. The variance of the integrated rate over a step dt is
    /// sigma^2 (dt - 2 B(dt) + (1 - e^{-2 a dt}) / (2a)) / a^2 = 2 sigma^2 dt^3 k(a dt).
    template <class T>
    T k(const T &x)
    {
        if (std::abs(to_double(x)) > 1.0)
        {
            const T two_x = T(2.0) * x;
            return (c1(two_x) - c1(x)) / x;
        }
        return detail::power_series(x, 2,
                                    [](int n)
                                    { return ((n % 2) ? -1.0 : 1.0) * (std::ldexp(1.0, n - 1) - 1.0) / detail::factorial(n + 1); });
    }

    /// Vasicek ln A(tau) for dr = a (b - r) dt + sigma dW.
    template <class T>
    T vasicek_ln_a(const T &a, const T &b, const T &sigma, double tau)
    {
        const T x = a * tau;
        return b * T(tau) * x * c1(x) - T(0.5) * sigma * sigma * T(tau * tau * tau) * g2(x);
    }

} // namespace quantModeling::vasicek_series

#endif
