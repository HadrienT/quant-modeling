#pragma once
/**
 * @file short_rate_oracle.hpp
 * @brief Rates and rate-hybrid oracles of WP 34 lot 11, written from the
 *        papers apart from the library's short-rate models and engines.
 *
 * - CIR (Cox, Ingersoll & Ross 1985, kbase `cox-et-al-1985-theory-term-
 *   structure-interest`; Brigo & Mercurio 2006 eq. 3.78): zero-coupon bond
 *   and its European options through the non-central chi-square CDF and its
 *   complement, a Poisson mixture of regularised gamma functions run by
 *   their recurrence in k (noncentral_chi2_ld), the whole closed form in long
 *   double and the put from the complementary CDFs, not by parity: within
 *   ~1e-16 of a 50-digit mpmath evaluation on the CDFs, 1e-14 on the option
 *   prices above 1e-30, Feller-violating k < 2 included (#543, #544);
 *   options on coupon bonds by Jamshidian's (1989) decomposition at the rate
 *   r* where the bond is worth the strike.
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

#include <algorithm>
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

    /// Regularised lower incomplete gamma P(a, x), long double inside.
    inline double regularized_gamma_p(double a, double x)
    {
        long double P, Q;
        regularized_gamma_ld(a, x, P, Q);
        return static_cast<double>(P);
    }

    /// CDF (upper = false) or complementary CDF (upper = true) of a
    /// non-central chi-square with k degrees of freedom and non-centrality
    /// lambda, in long double: sum_j w_j f(k / 2 + j) / sum_j w_j with
    /// w_j = Pois(j; lambda / 2) and f = P(., x / 2) or Q(., x / 2), each side
    /// from its own gamma function, never 1 - the other (#543).
    ///
    /// The library evaluates every f(k / 2 + j) in double on its own. The
    /// oracle evaluates one in `stride` directly, in long double, and reaches
    /// the others by the recurrences
    ///   P(a - 1, y) = P(a, y) + G(a - 1),  Q(a + 1, y) = Q(a, y) + G(a),
    ///   G(a) = y^a e^-y / Gamma(a + 1),
    /// each run in the direction where it only adds: P downwards from
    /// j_hi = mode + 12 sqrt(m) + 60, Q upwards from j_lo = mode - 12 sqrt(m)
    /// - 60. It carries the ratio r = G / f in place of G (r' = r c / (1 + r),
    /// which damps its own rounding); the direct evaluations renew f and r,
    /// so that no term carries the rounding of a distant one's exponent. The
    /// Poisson weights come by recurrence and are normalised by their own
    /// total; beyond j_hi or below j_lo they add up to under e^-72 of it. The
    /// sweep stops on a bound of what it leaves out, relative to the sum
    /// itself: past the mode the weights fall at least geometrically (ratio
    /// rho) and f <= f_max (1 for Q, P(k / 2, y) for P), so the rest is under
    /// f_max w rho / (1 - rho); in a far tail the terms themselves fall
    /// geometrically sooner (below). Within 2e-16 of a 60-digit mpmath sum
    /// for k in [0.5, 40], lambda up to 5e4, both tails.
    inline long double noncentral_chi2_ld(long double x, long double k, long double lambda, bool upper)
    {
        if (x <= 0.0L)
            return upper ? 1.0L : 0.0L;
        const long double y = 0.5L * x, a0 = 0.5L * k, m = 0.5L * lambda, ln_y = std::log(y);
        long double lnP, lnQ;
        if (m == 0.0L)
        {
            log_regularized_gamma_ld(a0, y, lnP, lnQ);
            return std::exp(upper ? lnQ : lnP);
        }
        constexpr long double eps = 1e-22L;
        const long mode = static_cast<long>(std::floor(m));
        const long span = static_cast<long>(std::ceil(12.0L * std::sqrt(m) + 60.0L));
        const long stride = std::max(4L, span / 64);
        const long start = upper ? std::max(0L, mode - span) : mode + span;
        // f's largest value along the sweep: Q <= 1, P(a, y) <= P(k / 2, y)
        long double f_max = 1.0L;
        if (!upper)
        {
            log_regularized_gamma_ld(a0, y, lnP, lnQ);
            f_max = std::exp(lnP);
        }
        // while f underflows long double, its logarithm is carried instead,
        // and a direct evaluation takes over as soon as f is representable
        constexpr long double ln_tiny = -11000.0L;
        long double f = 0.0L, ln_f = 0.0L, r = 0.0L, w = 1.0L, sum = 0.0L, weights = 0.0L;
        bool renew = true;
        for (long j = start, n = 0;; j += upper ? 1 : -1, ++n)
        {
            if (renew || n % stride == 0) // f and r from a direct evaluation
            {
                const long double a = a0 + j;
                log_regularized_gamma_ld(a, y, lnP, lnQ);
                ln_f = upper ? lnQ : lnP;
                f = ln_f > ln_tiny ? std::exp(ln_f) : 0.0L;
                // r = G(a) / Q(a) upwards, G(a - 1) / P(a) downwards
                r = std::exp(log_gamma_prefactor_ld(a, y) - (upper ? std::log(a) : ln_y) - ln_f);
                renew = false;
            }
            sum += w * f;
            weights += w;
            if (!upper && j == 0)
                break;
            // the next weight, f and r, and the ratio rho of the weights after
            const long double w_next = upper ? w * m / (j + 1) : w * j / m;
            const long double f_next = f * (1.0L + r);
            const long double r_next = r * (upper ? y / (a0 + j + 1) : (a0 + j - 1) / y) / (1.0L + r);
            const long double rho = upper ? m / (j + 2) : (j - 1) / m;
            if ((upper ? j > mode : j < mode) && rho < 1.0L)
            {
                if (w_next == 0.0L)
                    break;
                // the weights left out, and the terms: under them times f_max
                const long double rest = w_next / (1.0L - rho);
                bool terms_done = rest * f_max <= eps * sum;
                // or, in a far tail where f is tiny, geometric: the factor c of
                // r' = r c / (1 + r) falls along the sweep, so once r' <= r the
                // ratios rho (1 + r) of the terms only fall from tau on
                const long double tau = rho * (1.0L + r_next);
                if (!terms_done && r_next <= r && tau < 1.0L)
                    terms_done = w_next * f_next / (1.0L - tau) <= eps * sum;
                if (rest <= eps * weights && terms_done)
                    break;
                // a result under double's smallest denormal, whatever is left
                if (sum + rest * f_max < 1e-340L * weights)
                    break;
            }
            w = w_next;
            if (f == 0.0L)
            {
                ln_f += std::log1p(r);
                renew = ln_f > ln_tiny;
            }
            f = f_next;
            r = r_next;
        }
        return sum / weights;
    }

    inline double noncentral_chi2_cdf(double x, double k, double lambda)
    {
        return static_cast<double>(noncentral_chi2_ld(x, k, lambda, false));
    }
    inline double noncentral_chi2_ccdf(double x, double k, double lambda)
    {
        return static_cast<double>(noncentral_chi2_ld(x, k, lambda, true));
    }

    /// dr = a (b - r) dt + sigma sqrt(r) dW, evaluated in long double: an
    /// at-the-money option is the difference of two terms some hundred times
    /// its size, which double would leave at 1e-13.
    struct Cir
    {
        double a, b, sigma, r0;

        long double h() const
        {
            const long double A = a, s = sigma;
            return std::sqrt(A * A + 2.0L * s * s);
        }
        /// A(tau) and B(tau) of P(t, t + tau) = A exp(-B r(t)).
        void ab(long double tau, long double &A, long double &B) const
        {
            const long double g = h(), em1 = std::expm1(g * tau), s2 = (long double)sigma * sigma;
            const long double den = 2.0L * g + (a + g) * em1;
            A = std::pow(2.0L * g * std::exp(0.5L * (a + g) * tau) / den, 2.0L * a * b / s2);
            B = 2.0L * em1 / den;
        }
        long double zcb_ld(long double tau, long double r) const
        {
            long double A, B;
            ab(tau, A, B);
            return A * std::exp(-B * r);
        }
        double zcb(double tau, double r) const { return static_cast<double>(zcb_ld(tau, r)); }
        double zcb(double T) const { return zcb(T, r0); }

        /// Call and put at T on the bond maturing at S, strike X
        /// (Brigo-Mercurio 3.78), the put from the complementary CDFs.
        /// `legs`, if given, receives the sum of the two terms' sizes, the
        /// scale a double evaluation of the same difference rounds at.
        long double zcb_option_ld(bool call, double T, double S, double X, long double *legs = nullptr) const
        {
            const long double g = h(), s2 = (long double)sigma * sigma;
            const long double rho = 2.0L * g / (s2 * std::expm1(g * T));
            const long double psi = (a + g) / s2;
            long double A, B;
            ab((long double)S - T, A, B);
            const long double P0S = zcb_ld(S, r0), XP0T = X * zcb_ld(T, r0);
            if (!(X < A)) // the bond never reaches the strike
            {
                if (legs)
                    *legs = call ? 0.0L : XP0T + P0S;
                return call ? 0.0L : XP0T - P0S;
            }
            const long double rbar = std::log(A / X) / B;
            const long double k = 4.0L * a * b / s2;
            const long double c = 2.0L * rho * rho * r0 * std::exp(g * T);
            const long double x1 = 2.0L * rbar * (rho + psi + B), l1 = c / (rho + psi + B);
            const long double x2 = 2.0L * rbar * (rho + psi), l2 = c / (rho + psi);
            const long double bond_leg = P0S * noncentral_chi2_ld(x1, k, l1, !call);
            const long double cash_leg = XP0T * noncentral_chi2_ld(x2, k, l2, !call);
            if (legs)
                *legs = bond_leg + cash_leg;
            return call ? bond_leg - cash_leg : cash_leg - bond_leg;
        }
        double zcb_call(double T, double S, double X) const { return static_cast<double>(zcb_option_ld(true, T, S, X)); }
        double zcb_put(double T, double S, double X) const { return static_cast<double>(zcb_option_ld(false, T, S, X)); }
        /// The legs of zcb_option_ld, the size its difference cancels from.
        double zcb_option_legs(bool call, double T, double S, double X) const
        {
            long double legs = 0.0L;
            zcb_option_ld(call, T, S, X, &legs);
            return static_cast<double>(legs);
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
