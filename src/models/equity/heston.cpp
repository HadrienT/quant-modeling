#include "quantModeling/models/equity/heston.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    bool feller_condition_satisfied(const HestonParams &p) noexcept
    {
        return 2.0 * p.kappa * p.theta > p.xi * p.xi;
    }

    namespace
    {
        /// ln(Gamma(x + 1/2) / Gamma(x)): by tgamma below x = 50, past it by
        /// the expansion 1/2 ln x - 1/(8x) + 1/(192 x^3) - 1/(640 x^5) +
        /// 17/(14336 x^7), error below 1e-18 there (two lgamma would cancel
        /// to ~1e-14 of their size).
        Real log_gamma_half_ratio(Real x)
        {
            if (x < 50.0)
                return std::log(std::tgamma(x + 0.5) / std::tgamma(x));
            const Real y = 1.0 / x, y2 = y * y;
            return 0.5 * std::log(x) - y / 8.0 + y * y2 / 192.0 - y * y2 * y2 / 640.0 + 17.0 * y * y2 * y2 * y2 / 14336.0;
        }

        /// ln(hl^k e^{-hl} / k!), k >= 1, without the cancellation of
        /// k ln hl against ln k!: k ln(hl / k) + k - hl - S(k), S(k) = ln k! -
        /// k ln k + k by Stirling's series past k = 30.
        Real log_poisson(Real k, Real hl)
        {
            if (k < 30.0)
                return k * std::log(hl) - std::lgamma(k + 1.0) - hl;
            const Real y = 1.0 / k, y2 = y * y;
            const Real S = 0.5 * std::log(2.0 * 3.14159265358979323846 * k) + y / 12.0 - y * y2 / 360.0 +
                           y * y2 * y2 / 1260.0 - y * y2 * y2 * y2 / 1680.0;
            return k * std::log1p((hl - k) / k) + (k - hl) - S;
        }
        /// e^z - 1 for a complex z, accurate when z is small: the real part
        /// expm1(x) cos y - 2 sin^2(y / 2) has no cancellation.
        std::complex<Real> complex_expm1(std::complex<Real> z)
        {
            const Real x = z.real(), y = z.imag();
            const Real s = std::sin(0.5 * y);
            return {std::expm1(x) * std::cos(y) - 2.0 * s * s, std::exp(x) * std::sin(y)};
        }

        /// log(1 + w) on the principal branch, accurate when w is small:
        /// log|1 + w| = log1p(2 Re w + |w|^2) / 2, arg(1 + w) = atan2(Im w, 1 + Re w).
        std::complex<Real> complex_log1p(std::complex<Real> w)
        {
            const Real a = w.real(), b = w.imag();
            return {0.5 * std::log1p(a * (2.0 + a) + b * b), std::atan2(b, 1.0 + a)};
        }
    } // namespace

    Real heston_expected_sqrt_variance(Real v, Real kappa, Real theta, Real xi, Real t)
    {
        v = std::max(v, Real(0.0));
        if (!(t > 0.0))
            return std::sqrt(v);
        const Real one_m = -std::expm1(-kappa * t);
        const Real c = xi * xi * one_m / (4.0 * kappa);
        const Real d = 4.0 * kappa * theta / (xi * xi);
        const Real half_lambda = 2.0 * kappa * v * std::exp(-kappa * t) / (xi * xi * one_m);
        if (half_lambda > 2e4)
        {
            // E sqrt(X), X = chi'^2_d(lambda), by the Taylor expansion of
            // sqrt around the mean mu = d + lambda through the sixth central
            // moment (from the cumulants k_n = 2^{n-1} (n-1)! (d + n lambda)):
            // sqrt(mu) (1 - m2/(8 mu^2) + m3/(16 mu^3) - 5 m4/(128 mu^4)
            // + 7 m5/(256 mu^5) - 21 m6/(1024 mu^6)), O(lambda^-4) relative.
            const Real lambda = 2.0 * half_lambda, mu = d + lambda;
            const auto kum = [&](Real n, Real fact)
            { return std::pow(2.0, n - 1.0) * fact * (d + n * lambda); };
            const Real k2 = kum(2, 1), k3 = kum(3, 2), k4 = kum(4, 6), k5 = kum(5, 24), k6 = kum(6, 120);
            const Real m4 = k4 + 3.0 * k2 * k2, m5 = k5 + 10.0 * k2 * k3;
            const Real m6 = k6 + 15.0 * k2 * k4 + 10.0 * k3 * k3 + 15.0 * k2 * k2 * k2;
            const Real x = 1.0 / mu;
            return std::sqrt(c * mu) * (1.0 - k2 * x * x / 8.0 + k3 * x * x * x / 16.0 - 5.0 * m4 * std::pow(x, 4) / 128.0 +
                                        7.0 * m5 * std::pow(x, 5) / 256.0 - 21.0 * m6 * std::pow(x, 6) / 1024.0);
        }
        if (!(half_lambda > 0.0)) // from v = 0: the central chi-square's own mean
            return std::sqrt(2.0 * c) * std::exp(log_gamma_half_ratio(0.5 * d));
        // The terms w_k R_k, w_k = Poisson(half_lambda) weights and R_k =
        // Gamma((1 + d)/2 + k) / Gamma(d/2 + k), from the mode outwards by
        // their recurrences, until they no longer count.
        const Real km = std::floor(half_lambda);
        const Real log_mode = (km == 0.0 ? -half_lambda : log_poisson(km, half_lambda)) + log_gamma_half_ratio(0.5 * d + km);
        Real sum = 1.0, term = 1.0;
        for (Real k = km; term > 1e-18 * sum; ++k) // k -> k + 1
        {
            term *= half_lambda / (k + 1.0) * (k + 0.5 * (1.0 + d)) / (k + 0.5 * d);
            sum += term;
        }
        term = 1.0;
        for (Real k = km; k > 0.0 && term > 1e-18 * sum; --k) // k -> k - 1
        {
            term *= k / half_lambda * (k - 1.0 + 0.5 * d) / (k - 1.0 + 0.5 * (1.0 + d));
            sum += term;
        }
        return std::sqrt(2.0 * c) * std::exp(log_mode) * sum;
    }

    HestonSqrtVarianceMoments heston_sqrt_variance_moments(Real v, Real kappa, Real theta, Real xi, Real t)
    {
        v = std::max(v, Real(0.0));
        if (!(t > 0.0))
            return {std::sqrt(v), v * std::sqrt(v)};
        const Real one_m = -std::expm1(-kappa * t);
        const Real c = xi * xi * one_m / (4.0 * kappa);
        const Real d = 4.0 * kappa * theta / (xi * xi);
        const Real half_lambda = 2.0 * kappa * v * std::exp(-kappa * t) / (xi * xi * one_m);
        const Real c32 = c * std::sqrt(c);
        if (half_lambda > 2e4)
        {
            // E X^{3/2} by the expansion of x^{3/2} around mu = d + lambda,
            // binomial coefficients of (1 + y)^{3/2}, through the sixth
            // central moment (as heston_expected_sqrt_variance's sqrt).
            const Real lambda = 2.0 * half_lambda, mu = d + lambda;
            const auto kum = [&](Real n, Real fact)
            { return std::pow(2.0, n - 1.0) * fact * (d + n * lambda); };
            const Real k2 = kum(2, 1), k3 = kum(3, 2), k4 = kum(4, 6), k5 = kum(5, 24), k6 = kum(6, 120);
            const Real m4 = k4 + 3.0 * k2 * k2, m5 = k5 + 10.0 * k2 * k3;
            const Real m6 = k6 + 15.0 * k2 * k4 + 10.0 * k3 * k3 + 15.0 * k2 * k2 * k2;
            const Real x = 1.0 / mu;
            const Real e32 = mu * std::sqrt(mu) *
                             (1.0 + 3.0 * k2 * x * x / 8.0 - k3 * x * x * x / 16.0 + 3.0 * m4 * std::pow(x, 4) / 128.0 -
                              3.0 * m5 * std::pow(x, 5) / 256.0 + 7.0 * m6 * std::pow(x, 6) / 1024.0);
            return {heston_expected_sqrt_variance(v, kappa, theta, xi, t), c32 * e32};
        }
        // X = chi'^2_d(lambda) is a Poisson(lambda / 2) mixture of central
        // chi^2_{d + 2k}, whose moments are 2^p Gamma(d/2 + k + p) / Gamma(d/2 + k):
        //   E X^{1/2} = sqrt(2) sum_k w_k R_k,
        //   E X^{3/2} = 2 sqrt(2) sum_k w_k (d/2 + k + 1/2) R_k,
        // R_k = Gamma((1 + d)/2 + k) / Gamma(d/2 + k), the same terms as
        // heston_expected_sqrt_variance's, weighted by k for the second sum.
        if (!(half_lambda > 0.0))
        {
            const Real r0 = std::exp(log_gamma_half_ratio(0.5 * d));
            return {std::sqrt(2.0 * c) * r0, c32 * 2.0 * std::sqrt(2.0) * (0.5 * d + 0.5) * r0};
        }
        const Real km = std::floor(half_lambda);
        const Real log_mode = (km == 0.0 ? -half_lambda : log_poisson(km, half_lambda)) + log_gamma_half_ratio(0.5 * d + km);
        Real sum = 1.0, sum_k = km, term = 1.0;
        for (Real k = km; term > 1e-18 * sum; ++k) // k -> k + 1
        {
            term *= half_lambda / (k + 1.0) * (k + 0.5 * (1.0 + d)) / (k + 0.5 * d);
            sum += term;
            sum_k += (k + 1.0) * term;
        }
        term = 1.0;
        for (Real k = km; k > 0.0 && term > 1e-18 * sum; --k) // k -> k - 1
        {
            term *= k / half_lambda * (k - 1.0 + 0.5 * d) / (k - 1.0 + 0.5 * (1.0 + d));
            sum += term;
            sum_k += (k - 1.0) * term;
        }
        const Real scale = std::exp(log_mode);
        return {std::sqrt(2.0 * c) * scale * sum,
                c32 * 2.0 * std::sqrt(2.0) * scale * ((0.5 * d + 0.5) * sum + sum_k)};
    }

    std::complex<Real> heston_log_return_characteristic_function(
        Real u, Real ttm, const HestonParams &p) noexcept
    {
        using C = std::complex<Real>;
        constexpr C i(0.0, 1.0);

        const C beta = p.kappa - i * p.rho * p.xi * u; // shorthand, appears repeatedly below
        const C d_squared_minus_beta_squared = p.xi * p.xi * C(u * u, u);
        const C D = std::sqrt(beta * beta + d_squared_minus_beta_squared);
        const C beta_plus_D = beta + D;

        // beta - D is computed via beta^2 - D^2 = -d_squared_minus_beta_squared
        // rather than as a direct subtraction: for small xi, beta and D are
        // both within O(xi^2) of each other (D -> beta as xi -> 0), so a
        // direct subtraction loses precision catastrophically once xi drops
        // much below 1e-3 -- verified empirically (tests/testHestonCOS.cpp
        // hit prices off by 5+ orders of magnitude before this fix). This
        // form is a division of two well-scaled quantities instead, with no
        // cancellation.
        const C beta_minus_D = -d_squared_minus_beta_squared / beta_plus_D;
        const C G = beta_minus_D / beta_plus_D;

        const C exp_mDt = std::exp(-D * ttm);
        // 1 - e^{-D T} and log((1 - G e^{-D T}) / (1 - G)) = log1p(G (1 -
        // e^{-D T}) / (1 - G)) without cancellation (issue 635): G is
        // O(xi^2), so the log of a ratio within O(xi^2) of 1 kept only
        // ~16 + 2 log10(xi) digits, which the kappa theta / xi^2 in front then
        // multiplied back up: at xi = 1e-6 the price was off by 1e-5, not by
        // the O(xi) a vanishing vol of vol leaves.
        const C one_m_exp = -complex_expm1(-D * ttm);
        const C term_v0 = (p.v0 / (p.xi * p.xi)) * beta_minus_D * one_m_exp / (Real(1.0) - G * exp_mDt);
        const C term_theta = (p.kappa * p.theta / (p.xi * p.xi)) *
                             (ttm * beta_minus_D - Real(2.0) * complex_log1p(G * one_m_exp / (Real(1.0) - G)));

        return std::exp(term_v0 + term_theta);
    }

} // namespace quantModeling
