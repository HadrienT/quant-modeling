// Independent credit oracles for WP 34 lot 13 (tests/testCreditLiterature.cpp).
//
// Nothing here calls the library's credit code: each formula is written from
// its paper so that the tests compare two derivations, not one code path
// with itself.
//
// - Merton 1974 (`merton-1974-pricing-corporate-debt-risk`), eqs. (14) and
//   (16): the term premium R - r as a function of the quasi debt ratio
//   d = B e^{-r tau} / V and T = sigma^2 tau only. The library writes the same
//   model with d1/d2 and the debt value; here it is Merton's own P[d, T].
// - Black-Cox 1976 (`black-cox-1976-valuing-corporate-securities-effects`),
//   eq. (7): survival to T of a firm whose assets follow a GBM with payout a
//   and an absorbing safety-covenant boundary C e^{-gamma (T - t)}, and the
//   stock (eq. (6)'s boundary problem with a = 0) by the method of images:
//   the killed density of ln V_T integrated against (V_T - P)^+. The library's
//   Reiner-Rubinstein barrier engine, and BlackCoxFirm built on it (#530,
//   tests/testBlackCoxStructural.cpp), are checked against this.
// - O'Kane 2008 (`o-kane-2008-modelling-single-name-multi`), section 3.9.3
//   and 3.10: flat hazard, flat rate, continuous premium: the protection
//   leg and the risky annuity in closed form, par spread = lambda (1 - R).
// - The integrals of one CDS piece (constant lambda and f on (0, Delta]):
//   protection and accrued on default by their Taylor series in long double,
//   the reference for the Markit 2012 numerical fix
//   (`isda-cds-standard-model-numerical-fix-2012`), where lambda + f -> 0.

#ifndef QM_TESTS_SUPPORT_CREDIT_ORACLE_HPP
#define QM_TESTS_SUPPORT_CREDIT_ORACLE_HPP

#include <algorithm>
#include <cmath>

namespace test_support::credit
{
    inline double norm_cdf(double x)
    {
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }

    // ── Merton 1974 ──────────────────────────────────────────────────────────

    /// Merton 1974 eq. (16): P[d, T] = N(h2) + N(h1) / d, the price of a risky
    /// promised dollar in riskless dollars, with T = sigma^2 tau and
    ///   h1 = -(T/2 - ln d) / sqrt(T),  h2 = -(T/2 + ln d) / sqrt(T)   (eq. 13).
    inline double merton_price_ratio(double d, double sigma2_tau)
    {
        const double sT = std::sqrt(sigma2_tau);
        const double h1 = -(0.5 * sigma2_tau - std::log(d)) / sT;
        const double h2 = -(0.5 * sigma2_tau + std::log(d)) / sT;
        return norm_cdf(h2) + norm_cdf(h1) / d;
    }

    /// Merton 1974 eq. (14): R(tau) - r = -ln(P[d, sigma^2 tau]) / tau.
    inline double merton_term_premium(double sigma2, double d, double tau)
    {
        return -std::log(merton_price_ratio(d, sigma2 * tau)) / tau;
    }

    // ── Black-Cox 1976 ───────────────────────────────────────────────────────

    /// The firm of Black-Cox section II: V follows dV = (r - a) V dt + sigma V dW
    /// under Q, and the bondholders take it over when V first touches
    /// C e^{-gamma (T - t)}. Work in X_t = V_t e^{gamma (T - t)}, whose boundary
    /// is the constant C and whose log drift is nu = r - a - gamma - sigma^2/2
    /// (d/dt e^{gamma (T - t)} = -gamma e^{gamma (T - t)}).
    struct BlackCoxFirm
    {
        double V, sigma, r, a, C, gamma;

        double log_x0(double T) const { return std::log(V) + gamma * T; }
        double nu() const { return r - a - gamma - 0.5 * sigma * sigma; }
    };

    /// Black-Cox eq. (7) with K at the boundary: Q(no takeover before T),
    /// the complementary first-passage distribution of a drifted Brownian
    /// motion, b = ln(C / X_0) < 0:
    ///   N((-b + nu T) / (sigma sqrt T)) - e^{2 nu b / sigma^2} N((b + nu T) / (sigma sqrt T)).
    inline double black_cox_survival(const BlackCoxFirm &f, double T)
    {
        const double b = std::log(f.C) - f.log_x0(T);
        if (b >= 0.0)
            return 0.0;
        const double s = f.sigma * std::sqrt(T), nu = f.nu();
        return norm_cdf((-b + nu * T) / s) -
               std::exp(2.0 * nu * b / (f.sigma * f.sigma)) * norm_cdf((b + nu * T) / s);
    }

    /// The stock of Black-Cox with no payout (a = 0): e^{-rT} E[(V_T - P)^+ ;
    /// boundary never touched]. By the method of images the killed density of
    /// y = ln X_T is phi(y; m, s^2) - (C/X_0)^{2 nu / sigma^2} phi(y; m', s^2),
    /// m = ln X_0 + nu T, m' = 2 ln C - ln X_0 + nu T, on y > ln C; each term
    /// integrated against (e^y - P) above k = max(ln P, ln C) is a lognormal
    /// partial expectation.
    inline double black_cox_stock(const BlackCoxFirm &f, double P, double T)
    {
        const double lx0 = f.log_x0(T), lc = std::log(f.C);
        if (lc >= lx0)
            return 0.0;
        const double s = f.sigma * std::sqrt(T), nu = f.nu();
        const double k = std::max(std::log(P), lc);
        auto partial = [&](double m) // ∫_k^∞ (e^y - P) phi(y; m, s^2) dy
        { return std::exp(m + 0.5 * s * s) * norm_cdf((m + s * s - k) / s) - P * norm_cdf((m - k) / s); };
        const double image_weight = std::exp(2.0 * nu / (f.sigma * f.sigma) * (lc - lx0));
        const double m = lx0 + nu * T, m_image = 2.0 * lc - lx0 + nu * T;
        return std::exp(-f.r * T) * (partial(m) - image_weight * partial(m_image));
    }

    // ── Flat hazard, continuous premium (O'Kane 2008, 3.9.3 and 3.10) ────────

    /// (1 - R) lambda / (lambda + r) (1 - e^{-(lambda + r) T}).
    inline double flat_protection(double lambda, double r, double R, double T)
    {
        const double k = lambda + r;
        return (1.0 - R) * lambda * (-std::expm1(-k * T)) / k;
    }

    /// The continuously paid risky annuity, (1 - e^{-(lambda + r) T}) / (lambda + r).
    inline double flat_continuous_annuity(double lambda, double r, double T)
    {
        const double k = lambda + r;
        return -std::expm1(-k * T) / k;
    }

    // ── One CDS piece by Taylor series (Markit 2012 numerical fix) ───────────

    /// ∫_0^Δ e^{-k s} ds = Δ Σ_{n>=0} (-kΔ)^n / (n+1)!, summed in long double
    /// until the terms vanish. Meant for |kΔ| < 1.
    inline long double piece_survival_integral(long double k, long double delta)
    {
        const long double x = -k * delta;
        long double term = 1.0L, sum = 0.0L;
        for (int n = 0; n < 60; ++n)
        {
            sum += term / static_cast<long double>(n + 1);
            term *= x / static_cast<long double>(n + 1);
        }
        return delta * sum;
    }

    /// ∫_0^Δ s e^{-k s} ds = Δ² Σ_{n>=0} (-kΔ)^n / (n! (n+2)), long double.
    inline long double piece_first_moment(long double k, long double delta)
    {
        const long double x = -k * delta;
        long double term = 1.0L, sum = 0.0L; // term = x^n / n!
        for (int n = 0; n < 60; ++n)
        {
            sum += term / static_cast<long double>(n + 2);
            term *= x / static_cast<long double>(n + 1);
        }
        return delta * delta * sum;
    }

} // namespace test_support::credit

#endif // QM_TESTS_SUPPORT_CREDIT_ORACLE_HPP
