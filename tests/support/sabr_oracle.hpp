#pragma once
/**
 * @file sabr_oracle.hpp
 * @brief Exact prices for the SABR family, test oracles of WP 34 lot 8.
 *
 * Both oracles price the forward (undiscounted) call E[(F_T - K)^+] with the
 * forward absorbed at 0, the boundary SABR needs for beta < 1.
 *
 * CEV (dF = sigma F^beta dW, the nu -> 0 limit of SABR): Cox 1996 (kbase
 * `cox-1996-constant-elasticity-variance-option`, p. 3) and Schroder 1989
 * (`schroder-1989-computing-constant-elasticity-variance`, eqs. (2) and (5)),
 * whose elasticity is beta_Cox = 2 beta, at r = q = 0:
 *   m = 1 / (2 (1 - beta)),  k = 1 / (2 sigma^2 (1 - beta)^2 T),
 *   x = k F0^(2 (1 - beta)),  y = k K^(2 (1 - beta)),
 *   C = F0 sum_n Pois(n; x) Q(n + 1 + m, y)
 *       - K sum_n e^-x x^(n + m) / Gamma(n + 1 + m) Q(n + 1, y),
 * Q the regularized upper incomplete gamma function.
 *
 * SABR at rho = 0 (dF = alpha F^beta dW1, dalpha = nu alpha dW2): Antonov
 * and Spector 2012 (`antonov-spector-2012-advanced-analytics-sabr-model`,
 * eqs. (2.9) and (2.14)-(2.19)), an exact two-dimensional integral. With
 * t = nu^2 T, V0 = alpha / nu, eta = 1 / (2 (1 - beta)), q = K^(1-beta) /
 * (1 - beta), q0 = F0^(1-beta) / (1 - beta), s- = asinh(|q - q0| / V0) and
 * s+ = asinh((q + q0) / V0):
 *   C - (F0 - K)^+ = 2/pi sqrt(K F0) { int_{s-}^{s+} sin(eta phi(s)) / sinh s G(t, s) ds
 *                     + sin(eta pi) int_{s+}^inf e^{-eta psi(s)} / sinh s G(t, s) ds },
 *   G(t, s) = 2 sqrt 2 e^{-t/8} / (t sqrt(2 pi t)) int_s^inf u e^{-u^2 / 2t} sqrt(cosh u - cosh s) du,
 *   phi(s) = 2 atan sqrt((sinh^2 s - sinh^2 s-) / (sinh^2 s+ - sinh^2 s)),
 *   psi(s) = 2 atanh sqrt((sinh^2 s - sinh^2 s+) / (sinh^2 s - sinh^2 s-)).
 * The square-root endpoints are removed by substitution (s = s- + (s+ - s-)
 * (1 - cos theta) / 2 on the first integral, s = s+ + w^2 on the second,
 * u = s + w^2 in G), so adaptive Gauss-Kronrod converges to rounding.
 *
 * Checks (tests/testSABRLiterature.cpp): the CEV sums equal the reflection
 * price of an absorbed Brownian motion at beta = 0; Antonov-Spector
 * reproduces BENCHOP-SLV's Case I (computed there by another exact formula)
 * to 1e-15; Antonov-Spector tends to CEV at O(nu^2). A 40-digit mpmath
 * transcription of both formulas gave the same values.
 */
#include "lewis_fourier.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling::test_support
{
    /// a ln x - x - ln Gamma(a) in long double, the logarithm of the
    /// incomplete gammas' prefactor. Below a = 100 directly: the terms reach
    /// a ln a + x, which long double keeps to 5e-20 each. Above, through
    /// Stirling's series, as a (ln(1 + t) - t) + ln(a / 2 pi) / 2 - R(a) with
    /// t = (x - a) / a, where nothing of size a ln a cancels (#543).
    inline long double log_gamma_prefactor_ld(long double a, long double x)
    {
        if (a < 100.0L)
            return a * std::log(x) - x - std::lgamma(a);
        const long double ia = 1.0L / a, ia2 = ia * ia;
        // Stirling's remainder ln Gamma(a) - (a - 1/2) ln a + a - ln(2 pi) / 2,
        // B_2n / (2n (2n - 1) a^(2n-1)) up to n = 8: under 1e-26 at a = 100.
        const long double R =
            ia * (1.0L / 12 + ia2 * (-1.0L / 360 + ia2 * (1.0L / 1260 + ia2 * (-1.0L / 1680 +
                                                                               ia2 * (1.0L / 1188 + ia2 * (-691.0L / 360360 + ia2 * (1.0L / 156 + ia2 * (-3617.0L / 122400))))))));
        // ln(1 + t) by log1p near t = 0, by ln(x / a) away from it, where
        // 1 + t would round t's error into the logarithm (eps / (1 + t))
        const long double t = (x - a) / a;
        const long double ln1pt = std::abs(t) < 0.5L ? std::log1p(t) : std::log(x / a);
        constexpr long double two_pi = 6.283185307179586476925286766559005768L;
        return a * (ln1pt - t) + 0.5L * std::log(a / two_pi) - R;
    }

    /// Logarithms of the regularized incomplete gammas P(a, x) and Q(a, x) =
    /// 1 - P(a, x), in long double: the series of P below a + 1, Lentz's
    /// continued fraction of Q above, the other one by complement where it is
    /// >= ~1/2. Logarithms, so that a far tail does not underflow.
    inline void log_regularized_gamma_ld(long double a, long double x, long double &lnP, long double &lnQ)
    {
        if (x <= 0.0L)
        {
            lnP = -INFINITY;
            lnQ = 0.0L;
            return;
        }
        if (x < a + 1.0L)
        {
            long double term = 1.0L / a, sum = term;
            for (int n = 1; n < 10000000; ++n)
            {
                term *= x / (a + n);
                sum += term;
                if (term < 1e-21L * sum)
                    break;
            }
            lnP = log_gamma_prefactor_ld(a, x) + std::log(sum);
            lnQ = std::log1p(-std::exp(lnP));
            return;
        }
        const long double tiny = 1e-4000L;
        long double b = x + 1.0L - a, c = 1.0L / tiny, d = 1.0L / b, h = d;
        for (int n = 1; n < 10000000; ++n)
        {
            const long double an = -n * (n - a);
            b += 2.0L;
            d = an * d + b;
            if (std::abs(d) < tiny)
                d = tiny;
            c = b + an / c;
            if (std::abs(c) < tiny)
                c = tiny;
            d = 1.0L / d;
            const long double delta = d * c;
            h *= delta;
            if (std::abs(delta - 1.0L) < 1e-20L)
                break;
        }
        lnQ = log_gamma_prefactor_ld(a, x) + std::log(h);
        lnP = std::log1p(-std::exp(lnQ));
    }

    inline void regularized_gamma_ld(long double a, long double x, long double &P, long double &Q)
    {
        long double lnP, lnQ;
        log_regularized_gamma_ld(a, x, lnP, lnQ);
        P = std::exp(lnP);
        Q = std::exp(lnQ);
    }

    /// Regularized upper incomplete gamma Q(a, x) = Gamma(a, x) / Gamma(a).
    inline double regularized_gamma_q(double a, double x)
    {
        long double P, Q;
        regularized_gamma_ld(a, x, P, Q);
        return static_cast<double>(Q);
    }

    /// Undiscounted CEV call, forward absorbed at 0, beta in [0, 1).
    inline double cev_call(double F0, double K, double T, double sigma, double beta)
    {
        if (beta < 0.0 || beta >= 1.0)
            throw std::invalid_argument("cev_call: beta in [0, 1)");
        const double m = 0.5 / (1.0 - beta);
        const double k = 1.0 / (2.0 * sigma * sigma * (1.0 - beta) * (1.0 - beta) * T);
        const double x = k * std::pow(F0, 2.0 * (1.0 - beta));
        const double y = k * std::pow(K, 2.0 * (1.0 - beta));
        // in long double, as the gamma functions (#543)
        long double s1 = 0.0L, s2 = 0.0L, P, Q1, Q2;
        const long double lx = std::log(static_cast<long double>(x));
        const int n_max = static_cast<int>(x + 40.0 * std::sqrt(x) + 200.0);
        for (int n = 0; n < n_max; ++n)
        {
            const long double w1 = std::exp(n * lx - x - std::lgamma(n + 1.0L));
            const long double w2 = std::exp((n + m) * lx - x - std::lgamma(n + 1.0L + m));
            regularized_gamma_ld(n + 1.0L + m, y, P, Q1);
            regularized_gamma_ld(n + 1.0L, y, P, Q2);
            s1 += w1 * Q1;
            s2 += w2 * Q2;
            if (n > x && w1 < 1e-20L && w2 < 1e-20L)
                break;
        }
        return static_cast<double>(F0 * s1 - K * s2);
    }

    /// Antonov-Spector's heat kernel G(t, s) (eq. 2.14).
    inline double antonov_spector_kernel(double t, double s)
    {
        // u = s + w^2; cosh u - cosh s = 2 sinh((u + s) / 2) sinh((u - s) / 2).
        const auto f = [&](double w)
        {
            const double u = s + w * w;
            const double gap = 2.0 * std::sinh(0.5 * (u + s)) * std::sinh(0.5 * w * w);
            return 2.0 * w * u * std::exp(-u * u / (2.0 * t)) * std::sqrt(gap);
        };
        // The integrand decays like exp(-u^2 / 2t + u / 2): stop well past it.
        const double w_end = std::sqrt(std::max(1.0, 0.5 * t + std::sqrt(80.0 * t) + 1.0));
        double integral = 0.0;
        for (double a = 0.0; a < w_end * 4.0; a += w_end)
        {
            const double piece = gauss_kronrod(f, a, a + w_end);
            integral += piece;
            if (a > 0.0 && std::abs(piece) < 1e-18 * std::abs(integral))
                break;
        }
        return 2.0 * std::sqrt(2.0) * std::exp(-t / 8.0) / (t * std::sqrt(2.0 * M_PI * t)) * integral;
    }

    /// Exact undiscounted SABR call at rho = 0, forward absorbed at 0,
    /// beta in [0, 1), nu > 0 (Antonov-Spector 2012, eq. 2.15).
    inline double sabr_zero_correlation_call(double F0, double K, double T, double alpha, double beta,
                                             double nu)
    {
        if (beta < 0.0 || beta >= 1.0 || nu <= 0.0)
            throw std::invalid_argument("sabr_zero_correlation_call: beta in [0, 1), nu > 0");
        const double t = nu * nu * T, V0 = alpha / nu, eta = 0.5 / (1.0 - beta);
        const double q0 = std::pow(F0, 1.0 - beta) / (1.0 - beta);
        const double qK = std::pow(K, 1.0 - beta) / (1.0 - beta);
        const double s_lo = std::asinh(std::abs(qK - q0) / V0), s_hi = std::asinh((qK + q0) / V0);
        const double a = std::sinh(s_lo) * std::sinh(s_lo), b = std::sinh(s_hi) * std::sinh(s_hi);

        // First integral, s = s- + (s+ - s-) (1 - cos theta) / 2.
        const auto inner = [&](double theta)
        {
            const double half = 0.5 * (s_hi - s_lo);
            const double s = s_lo + half * (1.0 - std::cos(theta));
            const double sh2 = std::sinh(s) * std::sinh(s);
            const double phi = 2.0 * std::atan(std::sqrt(std::max(0.0, sh2 - a) / std::max(1e-300, b - sh2)));
            return std::sin(eta * phi) / std::sinh(s) * antonov_spector_kernel(t, s) * half * std::sin(theta);
        };
        const double i1 = gauss_kronrod(inner, 0.0, M_PI);

        // Second integral, s = s+ + w^2.
        const auto tail = [&](double w)
        {
            const double s = s_hi + w * w;
            const double sh2 = std::sinh(s) * std::sinh(s);
            const double psi = 2.0 * std::atanh(std::sqrt((sh2 - b) / (sh2 - a)));
            return std::exp(-eta * psi) / std::sinh(s) * antonov_spector_kernel(t, s) * 2.0 * w;
        };
        double i2 = 0.0;
        for (double w = 0.0; w < 40.0; w += 0.5)
        {
            const double piece = gauss_kronrod(tail, w, w + 0.5);
            i2 += piece;
            if (w > 0.0 && std::abs(piece) < 1e-18 * std::abs(i2))
                break;
        }
        return std::max(F0 - K, 0.0) + 2.0 / M_PI * std::sqrt(K * F0) * (i1 + std::sin(eta * M_PI) * i2);
    }
} // namespace quantModeling::test_support
