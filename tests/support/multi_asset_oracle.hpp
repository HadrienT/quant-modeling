#pragma once
/**
 * @file multi_asset_oracle.hpp
 * @brief Exact prices for European options on several lognormal assets, test
 *        oracles of WP 34 lot 9.
 *
 * Every asset is Black-Scholes with forward F_i = S_i e^{(r - q_i) T}, vol
 * sigma_i and correlation C; prices are discounted at r.
 *
 * - Margrabe 1978 (kbase `margrabe-1978-value-option-exchange-one`): the
 *   option to exchange asset 2 for asset 1.
 * - Stulz 1982 (`stulz-1982-options-minimum-or-maximum`): calls on the
 *   minimum and the maximum of two assets, through the bivariate normal
 *   M(a, b, rho) = int_{-inf}^{a} phi(x) N((b - rho x) / sqrt(1 - rho^2)) dx,
 *   integrated by adaptive Gauss-Kronrod. `stulz_by_integration` prices the
 *   same options by integrating the second asset out, with the first asset's
 *   conditional law in closed form: an independent route.
 * - `linear_call`: E[(sum_i w_i S_i(T) - K)^+] for any weights (spreads),
 *   conditioning on every asset but a pivot with w_p > 0, whose conditional
 *   law is lognormal (a Black price), the others integrated by nested
 *   adaptive Gauss-Kronrod. Up to three assets.
 * - `basket_call`: the same for positive weights and any number of assets,
 *   after Choi 2018 (`choi-2018-sum-all-black-scholes`, section 3): the
 *   log-returns are rotated so that the first factor carries the
 *   forward-weighted direction Sigma g / sqrt(g' Sigma g), g = w F. Given the
 *   other factors (tensor Gauss-Hermite, few nodes since their variance is
 *   small), the basket is sum_i a_i e^{v_i z} in the first factor z, a convex
 *   function: with its roots z1 <= z2 the conditional price is
 *   sum_i a_i e^{v_i^2 / 2} (N(z1 - v_i) + N(v_i - z2)) - K (N(z1) + N(-z2)),
 *   exact.
 * - `basket_comonotonic_upper` and `basket_conditional_lower`: Deelstra,
 *   Liinev and Vanmaele 2004's comonotonic upper bound and lower bound by
 *   conditioning on sum_i w_i F_i sigma_i W_i(T)
 *   (`deelstra-et-al-2004-pricing-arithmetic-basket-options`, sections 3-4),
 *   both a call on a sum of lognormals driven by one normal, in closed form.
 * - `trivariate_normal_cdf`: P(X1 < h1, X2 < h2, X3 < h3) by integrating
 *   X1 out, the bivariate CDF of (X2, X3) given X1 = x under the integral
 *   (nested adaptive Gauss-Kronrod): not Plackett's route the engine takes.
 * - `johnson_by_integration`: calls on the min or the max of three assets
 *   (Johnson 1987) by integrating the third asset out: given it, the first
 *   two are a bivariate lognormal pair, priced by `stulz_call` (the same
 *   reduction as `stulz_by_integration`, one dimension up).
 */
#include "lewis_fourier.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    inline double norm_cdf(double x)
    {
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }
    inline double norm_pdf(double x)
    {
        return std::exp(-0.5 * x * x) / std::sqrt(2.0 * M_PI);
    }

    /// Undiscounted Black call on a lognormal of mean F and total stdev v.
    inline double black_forward_call(double F, double K, double v)
    {
        if (K <= 0.0)
            return F - K;
        if (v <= 0.0)
            return std::max(F - K, 0.0);
        const double d1 = (std::log(F / K) + 0.5 * v * v) / v;
        return F * norm_cdf(d1) - K * norm_cdf(d1 - v);
    }

    /// int f(u) phi(u) du over the real line, on panels, adaptive Gauss-Kronrod.
    inline double gaussian_expectation(const std::function<double(double)> &f)
    {
        static const double edges[] = {-12.0, -8.0, -5.0, -3.0, -1.5, 0.0, 1.5, 3.0, 5.0, 8.0, 12.0};
        const auto g = [&](double u)
        { return f(u) * norm_pdf(u); };
        double sum = 0.0;
        for (int i = 0; i + 1 < 11; ++i)
            sum += gauss_kronrod(g, edges[i], edges[i + 1]);
        return sum;
    }

    /// Bivariate standard normal CDF, |rho| < 1.
    inline double bivariate_normal_cdf(double a, double b, double rho)
    {
        const double s = std::sqrt(1.0 - rho * rho);
        const auto g = [&](double x)
        { return norm_pdf(x) * norm_cdf((b - rho * x) / s); };
        const double lo = -12.0;
        if (a <= lo)
            return 0.0;
        double sum = 0.0, left = lo;
        for (const double edge : {-5.0, -2.0, 0.0, 2.0, 5.0, 12.0})
        {
            const double right = std::min(edge, a);
            if (right > left)
                sum += gauss_kronrod(g, left, right);
            left = std::max(left, right);
            if (right >= a)
                break;
        }
        return sum;
    }

    struct TwoAssets
    {
        double S1, S2, q1, q2, sigma1, sigma2, rho, r, T;
    };

    /// Margrabe: the right to receive asset 1 against delivery of asset 2.
    inline double margrabe_exchange(const TwoAssets &a)
    {
        const double sigma = std::sqrt(a.sigma1 * a.sigma1 + a.sigma2 * a.sigma2 - 2.0 * a.rho * a.sigma1 * a.sigma2);
        const double F1 = a.S1 * std::exp(-a.q1 * a.T), F2 = a.S2 * std::exp(-a.q2 * a.T);
        const double v = sigma * std::sqrt(a.T);
        const double d1 = (std::log(F1 / F2) + 0.5 * v * v) / v;
        return F1 * norm_cdf(d1) - F2 * norm_cdf(d1 - v);
    }

    /// Stulz 1982: call on min(S1, S2) (or on the max) with strike K > 0.
    inline double stulz_call(const TwoAssets &a, double K, bool on_max)
    {
        const double sT = std::sqrt(a.T);
        const double b1 = a.r - a.q1, b2 = a.r - a.q2;
        const double sigma = std::sqrt(a.sigma1 * a.sigma1 + a.sigma2 * a.sigma2 - 2.0 * a.rho * a.sigma1 * a.sigma2);
        const double d = (std::log(a.S1 / a.S2) + (b1 - b2 + 0.5 * sigma * sigma) * a.T) / (sigma * sT);
        const double y1 = (std::log(a.S1 / K) + (b1 + 0.5 * a.sigma1 * a.sigma1) * a.T) / (a.sigma1 * sT);
        const double y2 = (std::log(a.S2 / K) + (b2 + 0.5 * a.sigma2 * a.sigma2) * a.T) / (a.sigma2 * sT);
        const double rho1 = (a.sigma1 - a.rho * a.sigma2) / sigma, rho2 = (a.sigma2 - a.rho * a.sigma1) / sigma;
        const double D1 = a.S1 * std::exp(-a.q1 * a.T), D2 = a.S2 * std::exp(-a.q2 * a.T),
                     DK = K * std::exp(-a.r * a.T);
        const double M = bivariate_normal_cdf(y1 - a.sigma1 * sT, y2 - a.sigma2 * sT, a.rho);
        if (!on_max)
            return D1 * bivariate_normal_cdf(y1, -d, -rho1) +
                   D2 * bivariate_normal_cdf(y2, d - sigma * sT, -rho2) - DK * M;
        const double Mbar = bivariate_normal_cdf(-y1 + a.sigma1 * sT, -y2 + a.sigma2 * sT, a.rho);
        return D1 * bivariate_normal_cdf(y1, d, rho1) + D2 * bivariate_normal_cdf(y2, -d + sigma * sT, rho2) -
               DK * (1.0 - Mbar);
    }

    /// Puts on the min or the max by parity, P(K) = K e^{-rT} - C(0) + C(K),
    /// where C(0) is the value of the min or the max itself:
    /// min = S2 - (S2 - S1)^+ and max = S1 + (S2 - S1)^+ (Margrabe).
    inline double stulz_put(const TwoAssets &a, double K, bool on_max)
    {
        TwoAssets swapped{a.S2, a.S1, a.q2, a.q1, a.sigma2, a.sigma1, a.rho, a.r, a.T};
        const double receive2 = margrabe_exchange(swapped); // (S2 - S1)^+
        const double c0 = on_max ? a.S1 * std::exp(-a.q1 * a.T) + receive2 : a.S2 * std::exp(-a.q2 * a.T) - receive2;
        return K * std::exp(-a.r * a.T) - c0 + stulz_call(a, K, on_max);
    }

    /// The same calls by integrating asset 2 out: given z2, asset 1 is
    /// lognormal with mean m and total stdev v, and
    ///   min: E[(min(X1, x2) - K)^+] = 1{x2 > K} (C(K) - C(x2)),
    ///   max: E[(max(X1, x2) - K)^+] = (x2 - K)^+ + C(max(K, x2)),
    /// C the Black call on X1.
    inline double stulz_by_integration(const TwoAssets &a, double K, bool on_max)
    {
        const double sT = std::sqrt(a.T);
        const double F1 = a.S1 * std::exp((a.r - a.q1) * a.T), F2 = a.S2 * std::exp((a.r - a.q2) * a.T);
        const double v = a.sigma1 * sT * std::sqrt(1.0 - a.rho * a.rho);
        const auto f = [&](double z)
        {
            const double x2 = F2 * std::exp(a.sigma2 * sT * z - 0.5 * a.sigma2 * a.sigma2 * a.T);
            const double m = F1 * std::exp(a.sigma1 * sT * a.rho * z - 0.5 * a.sigma1 * a.sigma1 * a.T * a.rho * a.rho);
            if (on_max)
                return std::max(x2 - K, 0.0) + black_forward_call(m, std::max(K, x2), v);
            if (x2 <= K)
                return 0.0;
            return black_forward_call(m, K, v) - black_forward_call(m, x2, v);
        };
        return std::exp(-a.r * a.T) * gaussian_expectation(f);
    }

    struct Assets
    {
        std::vector<double> S, q, sigma;
        Eigen::MatrixXd corr;
        double r, T;
        std::vector<double> forwards() const
        {
            std::vector<double> F(S.size());
            for (std::size_t i = 0; i < S.size(); ++i)
                F[i] = S[i] * std::exp((r - q[i]) * T);
            return F;
        }
    };

    /// E[(sum w_i S_i(T) - K)^+] e^{-rT}, pivot = an asset with w > 0, n <= 3.
    inline double linear_call(const Assets &a, const std::vector<double> &w, double K, std::size_t pivot = 0)
    {
        const std::size_t n = a.S.size();
        if (n < 2 || n > 3 || w[pivot] <= 0.0)
            throw std::invalid_argument("linear_call: 2 or 3 assets, w[pivot] > 0");
        std::vector<std::size_t> o;
        for (std::size_t i = 0; i < n; ++i)
            if (i != pivot)
                o.push_back(i);
        const std::size_t m = o.size();
        Eigen::MatrixXd Coo(m, m);
        Eigen::VectorXd cpo(m);
        for (std::size_t i = 0; i < m; ++i)
        {
            cpo(i) = a.corr(pivot, o[i]);
            for (std::size_t j = 0; j < m; ++j)
                Coo(i, j) = a.corr(o[i], o[j]);
        }
        const Eigen::VectorXd beta = Coo.ldlt().solve(cpo);
        const double s2 = 1.0 - cpo.dot(beta);
        const Eigen::MatrixXd L = Coo.llt().matrixL();
        const auto F = a.forwards();
        const double sT = std::sqrt(a.T);
        const double sp = a.sigma[pivot];
        const auto conditional = [&](const Eigen::VectorXd &u)
        {
            const Eigen::VectorXd Z = L * u;
            double rest = 0.0;
            for (std::size_t i = 0; i < m; ++i)
                rest += w[o[i]] * F[o[i]] * std::exp(a.sigma[o[i]] * sT * Z(i) - 0.5 * a.sigma[o[i]] * a.sigma[o[i]] * a.T);
            const double mean = F[pivot] * std::exp(sp * sT * beta.dot(Z) - 0.5 * sp * sp * a.T * (1.0 - s2));
            return w[pivot] * black_forward_call(mean, (K - rest) / w[pivot], sp * sT * std::sqrt(s2));
        };
        double value;
        if (m == 1)
            value = gaussian_expectation([&](double u)
                                         { return conditional(Eigen::VectorXd::Constant(1, u)); });
        else
            value = gaussian_expectation(
                [&](double u1)
                {
                    return gaussian_expectation(
                        [&](double u2)
                        {
                            Eigen::VectorXd u(2);
                            u << u1, u2;
                            return conditional(u);
                        });
                });
        return std::exp(-a.r * a.T) * value;
    }

    /// Probabilists' Gauss-Hermite nodes and weights (weights sum to 1), by
    /// Golub-Welsch.
    inline void gauss_hermite(int m, std::vector<double> &x, std::vector<double> &wt)
    {
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
        for (int k = 1; k < m; ++k)
            J(k, k - 1) = J(k - 1, k) = std::sqrt(static_cast<double>(k));
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
        x.resize(m);
        wt.resize(m);
        for (int k = 0; k < m; ++k)
        {
            x[k] = es.eigenvalues()(k);
            wt[k] = es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
        }
    }

    /// Bisection-safeguarded root of a monotone function on [lo, hi].
    inline double monotone_root(const std::function<double(double)> &f, double lo, double hi)
    {
        double flo = f(lo);
        for (int it = 0; it < 200; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            const double fm = f(mid);
            if ((fm > 0.0) == (flo > 0.0))
            {
                lo = mid;
                flo = fm;
            }
            else
                hi = mid;
            if (hi - lo < 1e-15 * std::max(1.0, std::abs(lo)))
                break;
        }
        return 0.5 * (lo + hi);
    }

    /// Basket call e^{-rT} E[(sum w_i S_i(T) - K)^+], w_i > 0 (Choi 2018's
    /// rotation); `nodes[j]` Gauss-Hermite nodes on the j-th residual factor.
    inline double basket_call(const Assets &a, const std::vector<double> &w, double K, const std::vector<int> &nodes)
    {
        const int n = static_cast<int>(a.S.size());
        if (static_cast<int>(nodes.size()) != n - 1)
            throw std::invalid_argument("basket_call: one node count per residual factor");
        const auto F = a.forwards();
        Eigen::MatrixXd Sig(n, n);
        Eigen::VectorXd g(n);
        for (int i = 0; i < n; ++i)
        {
            if (w[i] <= 0.0)
                throw std::invalid_argument("basket_call: positive weights");
            g(i) = w[i] * F[i];
            for (int j = 0; j < n; ++j)
                Sig(i, j) = a.sigma[i] * a.sigma[j] * a.corr(i, j) * a.T;
        }
        const Eigen::VectorXd v1 = Sig * g / std::sqrt(g.dot(Sig * g));
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(Sig - v1 * v1.transpose());
        // Residual factors by decreasing variance (eigenvalues ascend).
        Eigen::MatrixXd V(n, n - 1);
        for (int j = 0; j < n - 1; ++j)
        {
            const int k = n - 1 - j;
            V.col(j) = es.eigenvectors().col(k) * std::sqrt(std::max(0.0, es.eigenvalues()(k)));
        }
        std::vector<std::vector<double>> x(n - 1), wt(n - 1);
        for (int j = 0; j < n - 1; ++j)
            gauss_hermite(nodes[j], x[j], wt[j]);

        std::vector<int> idx(n - 1, 0);
        Eigen::VectorXd u(n - 1), coef(n);
        double total = 0.0;
        for (;;)
        {
            double weight = 1.0;
            for (int j = 0; j < n - 1; ++j)
            {
                u(j) = x[j][idx[j]];
                weight *= wt[j][idx[j]];
            }
            const Eigen::VectorXd shift = V * u;
            for (int i = 0; i < n; ++i)
                coef(i) = w[i] * F[i] * std::exp(-0.5 * Sig(i, i) + shift(i));
            const auto f = [&](double z)
            {
                double s = -K;
                for (int i = 0; i < n; ++i)
                    s += coef(i) * std::exp(v1(i) * z);
                return s;
            };
            const auto df = [&](double z)
            {
                double s = 0.0;
                for (int i = 0; i < n; ++i)
                    s += coef(i) * v1(i) * std::exp(v1(i) * z);
                return s;
            };
            const double lo = -40.0, hi = 40.0;
            const double zm = df(lo) >= 0.0 ? lo : (df(hi) <= 0.0 ? hi : monotone_root(df, lo, hi));
            double value = 0.0;
            if (f(zm) >= 0.0) // the basket ends above K whatever z
            {
                for (int i = 0; i < n; ++i)
                    value += coef(i) * std::exp(0.5 * v1(i) * v1(i));
                value -= K;
            }
            else
            {
                const double z1 = f(lo) > 0.0 ? monotone_root(f, lo, zm) : -INFINITY;
                const double z2 = f(hi) > 0.0 ? monotone_root(f, zm, hi) : INFINITY;
                for (int i = 0; i < n; ++i)
                    value += coef(i) * std::exp(0.5 * v1(i) * v1(i)) * (norm_cdf(z1 - v1(i)) + norm_cdf(v1(i) - z2));
                value -= K * (norm_cdf(z1) + norm_cdf(-z2));
            }
            total += weight * value;
            int j = 0;
            while (j < n - 1 && ++idx[j] == nodes[j])
                idx[j++] = 0;
            if (j == n - 1)
                break;
        }
        return std::exp(-a.r * a.T) * total;
    }

    /// Undiscounted E[(sum_i c_i exp(-s_i^2 / 2 + s_i Z) - K)^+] for one
    /// standard normal Z, c_i > 0, s_i >= 0: the sum rises with Z, so it
    /// crosses K once at z*, and each term is a Black call struck at its own
    /// value at z* (Kaas-Dhaene-Goovaerts 2000's comonotonic decomposition).
    inline double comonotonic_call(const std::vector<double> &c, const std::vector<double> &s, double K)
    {
        const auto level = [&](double z)
        {
            double sum = 0.0;
            for (std::size_t i = 0; i < c.size(); ++i)
                sum += c[i] * std::exp(-0.5 * s[i] * s[i] + s[i] * z);
            return sum - K;
        };
        double total = 0.0;
        for (const double ci : c)
            total += ci;
        if (K <= 0.0)
            return total - K;
        double lo = -40.0, hi = 40.0;
        if (level(hi) <= 0.0)
            return 0.0;
        const double z = monotone_root(level, lo, hi);
        double value = 0.0;
        for (std::size_t i = 0; i < c.size(); ++i)
            value += c[i] * norm_cdf(s[i] - z);
        return value - K * norm_cdf(-z);
    }

    /// The comonotonic upper bound of a basket call, w_i > 0: every asset
    /// driven by the same normal, sum_i w_i C_i(K_i) with sum_i w_i K_i = K
    /// (Kaas-Dhaene-Goovaerts 2000; Deelstra-Liinev-Vanmaele 2004, eq. 9).
    /// It is the price when all correlations are 1.
    inline double basket_comonotonic_upper(const Assets &a, const std::vector<double> &w, double K)
    {
        const std::vector<double> F = a.forwards();
        std::vector<double> c(F.size()), s(F.size());
        for (std::size_t i = 0; i < F.size(); ++i)
        {
            c[i] = w[i] * F[i];
            s[i] = a.sigma[i] * std::sqrt(a.T);
        }
        return std::exp(-a.r * a.T) * comonotonic_call(c, s, K);
    }

    /// Deelstra-Liinev-Vanmaele 2004's lower bound E[(E[B | L] - K)^+] with
    /// L = sum_i w_i F_i sigma_i W_i(T): given L, asset i keeps a lognormal
    /// mean F_i and a log-sd r_i sigma_i sqrt(T), r_i = corr(W_i(T), L).
    /// Requires every r_i >= 0.
    inline double basket_conditional_lower(const Assets &a, const std::vector<double> &w, double K)
    {
        const std::vector<double> F = a.forwards();
        const int n = static_cast<int>(F.size());
        Eigen::VectorXd g(n);
        for (int i = 0; i < n; ++i)
            g(i) = w[i] * F[i] * a.sigma[i];
        const Eigen::VectorXd cg = a.corr * g;
        const double norm = std::sqrt(g.dot(cg));
        std::vector<double> c(n), s(n);
        for (int i = 0; i < n; ++i)
        {
            c[i] = w[i] * F[i];
            s[i] = cg(i) / norm * a.sigma[i] * std::sqrt(a.T);
            if (s[i] < 0.0)
                throw std::invalid_argument("basket_conditional_lower: negative r_i");
        }
        return std::exp(-a.r * a.T) * comonotonic_call(c, s, K);
    }
    /// P(X1 < h1, X2 < h2, X3 < h3), standard normals of a positive definite
    /// correlation, by integrating X1 out.
    inline double trivariate_normal_cdf(double h1, double h2, double h3, double r12, double r13, double r23)
    {
        const double s2 = std::sqrt(1.0 - r12 * r12), s3 = std::sqrt(1.0 - r13 * r13);
        const double r = (r23 - r12 * r13) / (s2 * s3);
        const auto g = [&](double x)
        { return norm_pdf(x) * bivariate_normal_cdf((h2 - r12 * x) / s2, (h3 - r13 * x) / s3, r); };
        const double lo = -12.0;
        if (h1 <= lo)
            return 0.0;
        double sum = 0.0, left = lo;
        for (const double edge : {-5.0, -2.0, 0.0, 2.0, 5.0, 12.0})
        {
            const double right = std::min(edge, h1);
            if (right > left)
                sum += gauss_kronrod(g, left, right);
            left = std::max(left, right);
            if (right >= h1)
                break;
        }
        return sum;
    }

    /// Call on min or max of three assets (forward measure, discounted at
    /// a.r), K > 0, by integrating asset 3 out: given z3, (S1, S2) is a
    /// bivariate lognormal pair, and
    ///   min: (min(m12, x3) - K)^+ = 1{x3 > K} ((m12 - K)^+ - (m12 - x3)^+),
    ///   max: (max(m12, x3) - K)^+ = (x3 - K)^+ + (m12 - max(K, x3))^+.
    inline double johnson_by_integration(const Assets &a, double K, bool on_max)
    {
        if (a.S.size() != 3)
            throw std::invalid_argument("johnson_by_integration: three assets");
        const auto F = a.forwards();
        const double sT = std::sqrt(a.T);
        const double r13 = a.corr(0, 2), r23 = a.corr(1, 2);
        const double v1 = a.sigma[0] * std::sqrt(1.0 - r13 * r13), v2 = a.sigma[1] * std::sqrt(1.0 - r23 * r23);
        const double rc = (a.corr(0, 1) - r13 * r23) / std::sqrt((1.0 - r13 * r13) * (1.0 - r23 * r23));
        const auto f = [&](double z)
        {
            const double x3 = F[2] * std::exp(a.sigma[2] * sT * z - 0.5 * a.sigma[2] * a.sigma[2] * a.T);
            // conditional forwards of assets 1 and 2
            const double m1 = F[0] * std::exp(a.sigma[0] * sT * r13 * z - 0.5 * a.sigma[0] * a.sigma[0] * a.T * r13 * r13);
            const double m2 = F[1] * std::exp(a.sigma[1] * sT * r23 * z - 0.5 * a.sigma[1] * a.sigma[1] * a.T * r23 * r23);
            const TwoAssets c{m1, m2, 0.0, 0.0, v1, v2, rc, 0.0, a.T};
            if (on_max)
                return std::max(x3 - K, 0.0) + stulz_call(c, std::max(K, x3), true);
            if (x3 <= K)
                return 0.0;
            return stulz_call(c, K, false) - stulz_call(c, x3, false);
        };
        // the panels of gaussian_expectation, split at the kink x3 = K
        const double kink = (std::log(K / F[2]) + 0.5 * a.sigma[2] * a.sigma[2] * a.T) / (a.sigma[2] * sT);
        std::vector<double> edges{-12.0, -8.0, -5.0, -3.0, -1.5, 0.0, 1.5, 3.0, 5.0, 8.0, 12.0};
        if (kink > -12.0 && kink < 12.0)
            edges.push_back(kink);
        std::sort(edges.begin(), edges.end());
        const auto g = [&](double u)
        { return f(u) * norm_pdf(u); };
        double sum = 0.0;
        for (std::size_t i = 0; i + 1 < edges.size(); ++i)
            if (edges[i + 1] > edges[i])
                sum += gauss_kronrod(g, edges[i], edges[i + 1]);
        return std::exp(-a.r * a.T) * sum;
    }
} // namespace quantModeling::test_support
