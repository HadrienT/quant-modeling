#pragma once
/**
 * @file short_rate_oracle.hpp
 * @brief Rates and rate-hybrid oracles of WP 34 lot 11, written from the
 *        papers apart from the library's short-rate models and engines.
 *
 * - CIR (Cox, Ingersoll & Ross 1985, kbase `cox-et-al-1985-theory-term-
 *   structure-interest`; Brigo & Mercurio 2006 eq. 3.78): zero-coupon bond
 *   and its European options through the non-central chi-square CDF, summed
 *   as a Poisson mixture of regularised gamma functions from the Poisson mode
 *   outwards (so that a large non-centrality, short expiries, does not
 *   underflow); options on coupon bonds by Jamshidian's (1989) decomposition
 *   at the rate r* where the bond is worth the strike.
 * - Vasicek and Ho-Lee: the zero-coupon bond with ln A written through the
 *   series of g(x) = [(1 - e^-x) - x + (1 - e^-x)^2 / 2] / x, which the
 *   closed form evaluates by cancelling two terms of size sigma^2 tau^3 /
 *   (a tau) each: stable down to a = 0 (Ho-Lee, P = exp(-r0 T + sigma^2 T^3
 *   / 6)). European options on a zero-coupon bond in any one-factor Gaussian
 *   model (Jamshidian 1989), sigma_p by expm1.
 * - Henrard (2009, `henrard-2009-efficient-swaptions-price-hull`): the exact
 *   Hull-White swaption of Theorem 2 (one root kappa) and the corrector
 *   approximation of Theorem 4 specialised to Hull-White (section 3.2).
 * - Rabinovitch (1989, `rabinovitch-1989-pricing-stock-bond-options`) after
 *   Merton (1973): a Black-Scholes stock under Vasicek / Hull-White rates is
 *   Black on the forward S e^{-qT} / P(0, T) with the variance of ln(S / P).
 * - Heston-Hull-White with rho_{S,r} = rho_{v,r} = 0 (BENCHOP-SLV problem 3,
 *   von Sydow et al. 2019): under the T-forward measure the forward is a
 *   Heston martingale times an independent log-normal of variance
 *   int_0^T sigma_P(t, T)^2 dt, so its characteristic function is Heston's
 *   times a Gaussian one, priced by Lewis's integral (lewis_fourier.hpp).
 */
#include "heston_lewis_oracle.hpp"
#include "sabr_oracle.hpp"

#include <cmath>
#include <complex>
#include <functional>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support::rates
{
    inline double norm_cdf(double x)
    {
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }

    /// Regularised lower incomplete gamma P(a, x), to full relative precision
    /// when it is small (the series), 1 - Q above a + 1.
    inline double regularized_gamma_p(double a, double x)
    {
        if (x <= 0.0)
            return 0.0;
        if (x < a + 1.0)
        {
            double term = 1.0 / a, sum = term;
            for (int n = 1; n < 100000; ++n)
            {
                term *= x / (a + n);
                sum += term;
                if (std::abs(term) < 1e-17 * std::abs(sum))
                    break;
            }
            return sum * std::exp(a * std::log(x) - x - std::lgamma(a));
        }
        return 1.0 - regularized_gamma_q(a, x);
    }

    /// CDF of a non-central chi-square with k degrees of freedom and
    /// non-centrality lambda: sum_j Pois(j; lambda / 2) P(k / 2 + j, x / 2),
    /// from the mode of the Poisson weights in both directions.
    inline double noncentral_chi2_cdf(double x, double k, double lambda)
    {
        if (x <= 0.0)
            return 0.0;
        const double m = 0.5 * lambda;
        const int mode = static_cast<int>(std::floor(m));
        const auto log_weight = [m](int j)
        { return m > 0.0 ? j * std::log(m) - m - std::lgamma(j + 1.0) : (j == 0 ? 0.0 : -INFINITY); };
        double sum = 0.0;
        for (int j = mode; j >= 0; --j)
        {
            const double w = std::exp(log_weight(j));
            sum += w * regularized_gamma_p(0.5 * k + j, 0.5 * x);
            if (w < 1e-20 && j < mode - 5)
                break;
        }
        for (int j = mode + 1;; ++j)
        {
            const double w = std::exp(log_weight(j));
            sum += w * regularized_gamma_p(0.5 * k + j, 0.5 * x);
            if (w < 1e-20)
                break;
        }
        return sum;
    }

    /// dr = a (b - r) dt + sigma sqrt(r) dW.
    struct Cir
    {
        double a, b, sigma, r0;

        double h() const { return std::sqrt(a * a + 2.0 * sigma * sigma); }
        /// A(tau) and B(tau) of P(t, t + tau) = A exp(-B r(t)).
        void ab(double tau, double &A, double &B) const
        {
            const double g = h(), em1 = std::expm1(g * tau);
            const double den = 2.0 * g + (a + g) * em1;
            A = std::pow(2.0 * g * std::exp(0.5 * (a + g) * tau) / den, 2.0 * a * b / (sigma * sigma));
            B = 2.0 * em1 / den;
        }
        double zcb(double tau, double r) const
        {
            double A, B;
            ab(tau, A, B);
            return A * std::exp(-B * r);
        }
        double zcb(double T) const { return zcb(T, r0); }

        /// Call at T on the bond maturing at S, strike X (Brigo-Mercurio 3.78).
        double zcb_call(double T, double S, double X) const
        {
            const double g = h(), s2 = sigma * sigma;
            const double rho = 2.0 * g / (s2 * std::expm1(g * T));
            const double psi = (a + g) / s2;
            double A, B;
            ab(S - T, A, B);
            const double rbar = std::log(A / X) / B;
            const double k = 4.0 * a * b / s2;
            const double c = 2.0 * rho * rho * r0 * std::exp(g * T);
            return zcb(S) * noncentral_chi2_cdf(2.0 * rbar * (rho + psi + B), k, c / (rho + psi + B)) -
                   X * zcb(T) * noncentral_chi2_cdf(2.0 * rbar * (rho + psi), k, c / (rho + psi));
        }
        double zcb_put(double T, double S, double X) const
        {
            return zcb_call(T, S, X) - zcb(S) + X * zcb(T);
        }

        /// Option at T on cash flows `amounts` at `times` (all > T), strike K,
        /// by Jamshidian's decomposition.
        double coupon_bond_option(bool call, double T, const std::vector<double> &times,
                                  const std::vector<double> &amounts, double K) const
        {
            const auto value = [&](double r)
            {
                double v = 0.0;
                for (std::size_t i = 0; i < times.size(); ++i)
                    v += amounts[i] * zcb(times[i] - T, r);
                return v - K;
            };
            double lo = -0.5, hi = 5.0; // value decreases in r
            for (int it = 0; it < 200; ++it)
            {
                const double mid = 0.5 * (lo + hi);
                (value(mid) > 0.0 ? lo : hi) = mid;
            }
            const double rstar = 0.5 * (lo + hi);
            double total = 0.0;
            for (std::size_t i = 0; i < times.size(); ++i)
            {
                const double X = zcb(times[i] - T, rstar);
                total += amounts[i] * (call ? zcb_call(T, times[i], X) : zcb_put(T, times[i], X));
            }
            return total;
        }
    };

    /// (1 - e^-x) / x - 1 = sum_{n>=1} (-x)^n / (n + 1)!, by its series below x = 1.
    inline double b_minus_tau_over_tau(double x)
    {
        if (x > 1.0)
            return -std::expm1(-x) / x - 1.0;
        double term = 1.0, sum = 0.0;
        for (int n = 1; n < 60; ++n)
        {
            term *= -x / (n + 1);
            sum += term;
            if (std::abs(term) < 1e-18 * std::abs(sum))
                break;
        }
        return sum;
    }

    /// g(x) / x^2 = sum_{n>=3} (-1)^n (2^{n-1} - 2) x^{n-3} / n!, by its series
    /// below x = 1 (g(x) = [(1 - e^-x) - x + (1 - e^-x)^2 / 2] / x).
    inline double g_over_x2(double x)
    {
        if (x > 1.0)
        {
            const double u = -std::expm1(-x);
            return (u - x + 0.5 * u * u) / (x * x * x);
        }
        double sum = 0.0, fact = 2.0, xp = 1.0, pow2 = 2.0; // n = 2 before the loop
        for (int n = 3; n < 80; ++n)
        {
            fact *= n;
            pow2 *= 2.0; // 2^{n-1}
            const double term = ((n % 2) ? -1.0 : 1.0) * (pow2 - 2.0) * xp / fact;
            sum += term;
            if (n > 5 && std::abs(term) < 1e-18 * std::abs(sum))
                break;
            xp *= x;
        }
        return sum;
    }

    /// Vasicek P(0, tau | r) for dr = a (b - r) dt + sigma dW, a >= 0:
    /// ln A = b (B - tau) - sigma^2 tau^3 g(a tau) / (a tau)^2 / 2.
    inline double vasicek_zcb(double a, double b, double sigma, double r, double tau)
    {
        const double x = a * tau;
        const double B = tau * (1.0 + b_minus_tau_over_tau(x));
        const double lnA = b * tau * b_minus_tau_over_tau(x) - 0.5 * sigma * sigma * tau * tau * tau * g_over_x2(x);
        return std::exp(lnA - B * r);
    }

    /// Ho-Lee (a = 0, no drift): P(0, T) = exp(-r0 T + sigma^2 T^3 / 6).
    inline double ho_lee_zcb(double sigma, double r0, double T)
    {
        return std::exp(-r0 * T + sigma * sigma * T * T * T / 6.0);
    }

    /// Volatility of ln P(T, S) over [0, T] in a one-factor Gaussian model of
    /// mean reversion a >= 0: sigma B(S - T) sqrt((1 - e^{-2aT}) / (2a)).
    inline double gaussian_bond_vol(double a, double sigma, double T, double S)
    {
        const double B = a > 0.0 ? -std::expm1(-a * (S - T)) / a : S - T;
        const double v = a > 0.0 ? -std::expm1(-2.0 * a * T) / (2.0 * a) : T;
        return sigma * B * std::sqrt(v);
    }

    /// European option at T on the S-bond, strike K, from P(0, T), P(0, S)
    /// (Jamshidian 1989).
    inline double gaussian_zcb_option(bool call, double K, double P0T, double P0S, double sigma_p)
    {
        const double h = std::log(P0S / (K * P0T)) / sigma_p + 0.5 * sigma_p;
        return call ? P0S * norm_cdf(h) - K * P0T * norm_cdf(h - sigma_p)
                    : K * P0T * norm_cdf(-h + sigma_p) - P0S * norm_cdf(-h);
    }

    /// A swap as Henrard's cash-flow equivalent of a receiver: c_0 = -1 at
    /// t_0 (the start), c_i = delta_i K at the fixed dates, plus 1 at the end.
    struct CashFlows
    {
        std::vector<double> t, c;
    };
    inline CashFlows receiver_cash_flows(double start, double tenor, double K, int frequency)
    {
        CashFlows cf;
        cf.t.push_back(start);
        cf.c.push_back(-1.0);
        const int n = static_cast<int>(std::lround(tenor * frequency));
        for (int i = 1; i <= n; ++i)
        {
            cf.t.push_back(start + tenor * i / n);
            cf.c.push_back(K * tenor / n + (i == n ? 1.0 : 0.0));
        }
        return cf;
    }

    /// Henrard 2009 Theorem 2: European receiver (payer) swaption of expiry
    /// theta under Hull-White (a, eta) on the discount curve `P`.
    inline double henrard_swaption(bool payer, const CashFlows &cf, double theta, double a, double eta,
                                   const std::function<double(double)> &P)
    {
        const std::size_t n = cf.t.size();
        std::vector<double> alpha(n), pc(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            const double d = std::exp(-a * theta) - std::exp(-a * cf.t[i]);
            alpha[i] = std::sqrt(eta * eta / (2.0 * a * a * a) * d * d * std::expm1(2.0 * a * theta));
            pc[i] = cf.c[i] * P(cf.t[i]);
        }
        const auto f = [&](double kappa)
        {
            double s = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                s += pc[i] * std::exp(-0.5 * alpha[i] * alpha[i] - alpha[i] * kappa);
            return s;
        };
        double lo = -50.0, hi = 50.0; // f decreases in kappa
        for (int it = 0; it < 300; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            (f(mid) > 0.0 ? lo : hi) = mid;
        }
        const double kappa = 0.5 * (lo + hi);
        double v = 0.0;
        for (std::size_t i = 0; i < n; ++i)
            v += payer ? -pc[i] * norm_cdf(-kappa - alpha[i]) : pc[i] * norm_cdf(kappa + alpha[i]);
        return v;
    }

    /// Henrard 2009 Theorem 4 (initial freeze and corrector) in the
    /// Hull-White case of section 3.2, the exponential strike state.
    inline double henrard_corrector_swaption(bool payer, const CashFlows &cf, double theta, double a, double eta,
                                             const std::function<double(double)> &P)
    {
        const std::size_t n = cf.t.size();
        const double t0 = cf.t[0], K = -cf.c[0], P0 = P(t0);
        const double var_scale = eta * eta * std::expm1(2.0 * a * theta) / (2.0 * a * a * a);
        std::vector<double> d(n), P0i(n), tau(n);
        double B0 = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            d[i] = std::exp(-a * t0) - std::exp(-a * cf.t[i]);
            P0i[i] = P(cf.t[i]) / P0;
            tau[i] = std::sqrt(var_scale) * d[i];
            if (i > 0)
                B0 += cf.c[i] * P0i[i];
        }
        const auto f = [&](double x)
        {
            double s = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                s += cf.c[i] * P0i[i] * std::exp(-tau[i] * x - 0.5 * tau[i] * tau[i]);
            return s;
        };
        double lo = -50.0, hi = 50.0;
        for (int it = 0; it < 300; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            (f(mid) > 0.0 ? lo : hi) = mid;
        }
        const double xbar = 0.5 * (lo + hi);
        double s = 0.0; // 1/2 sum (alpha_0^i + alpha_K^i) d_i
        for (std::size_t i = 1; i < n; ++i)
        {
            const double PKi = P0i[i] * std::exp(-tau[i] * xbar - 0.5 * tau[i] * tau[i]);
            s += 0.5 * (cf.c[i] * P0i[i] / B0 + cf.c[i] * PKi / K) * d[i];
        }
        const double sig = std::sqrt(var_scale) * std::abs(s);
        const double kap = (std::log(B0 / K) - 0.5 * sig * sig) / sig;
        return payer ? P0 * (K * norm_cdf(-kap) - B0 * norm_cdf(-kap - sig))
                     : P0 * (B0 * norm_cdf(kap + sig) - K * norm_cdf(kap));
    }

    /// Variance of ln(S_T / P(T, T)) = ln(F_T) over [0, T] for a
    /// Black-Scholes stock (vol sigma_s) under Hull-White rates (a, sigma_r),
    /// rho = corr(dW_S, dW_r) (Rabinovitch 1989 eq. 8 with his rho = -rho:
    /// his formula subtracts 2 rho sigma delta, delta the bond's volatility).
    inline double hybrid_forward_variance(double sigma_s, double a, double sigma_r, double rho, double T)
    {
        const double B = -std::expm1(-a * T) / a;
        const double vr = (sigma_r / a) * (sigma_r / a) * (T - 2.0 * B - std::expm1(-2.0 * a * T) / (2.0 * a));
        return sigma_s * sigma_s * T + vr + 2.0 * rho * sigma_s * sigma_r * (T - B) / a;
    }

    /// Black on the forward S e^{-qT} / P(0, T) with total variance V.
    inline double black_forward_call(double S, double K, double q, double P0T, double T, double V)
    {
        const double F = S * std::exp(-q * T) / P0T, sd = std::sqrt(V);
        const double d1 = (std::log(F / K) + 0.5 * V) / sd;
        return P0T * (F * norm_cdf(d1) - K * norm_cdf(d1 - sd));
    }

    /// Heston-Hull-White, rho_{S,r} = rho_{v,r} = 0: Heston on the forward
    /// S / P(0, T) times an independent log-normal of variance Sigma2.
    struct HestonHullWhiteOracle
    {
        double S, T, P0T;
        double v0, kappa, theta, xi, rho;
        double a, sigma_r;

        double bond_variance() const
        {
            const double B = -std::expm1(-a * T) / a;
            return (sigma_r / a) * (sigma_r / a) * (T - 2.0 * B - std::expm1(-2.0 * a * T) / (2.0 * a));
        }
        double call(double K) const
        {
            const HestonLewisOracle h{S, 0.0, 0.0, T, v0, kappa, theta, xi, rho};
            const double s2 = bond_variance();
            const double r_eff = -std::log(P0T) / T;
            const auto phi = [&](std::complex<double> u)
            {
                const std::complex<double> iu = std::complex<double>(0.0, 1.0) * u;
                return h.phi(u) * std::exp(-0.5 * s2 * (iu + u * u));
            };
            return lewis_call(phi, S, K, r_eff, 0.0, T);
        }
    };
} // namespace quantModeling::test_support::rates
