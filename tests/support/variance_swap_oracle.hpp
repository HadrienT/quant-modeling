#pragma once
/**
 * @file variance_swap_oracle.hpp
 * @brief Fair strikes of variance and volatility swaps, test oracles of WP 34
 *        lot 10.
 *
 * Realised variance is scale * sum_i ln(S(t_i) / S(t_{i-1}))^2 on the dates
 * 0 = t_0 < t_1 < ... < t_n: scale = 1 / T is the library's convention,
 * AF / m = n / (T m) Broadie and Jain 2008's eq. (1.1) with m = n - 1 or n
 * (`broadie-jain-2008-effect-jumps-discrete-sampling`). Log-jumps are
 * N(a, b^2) at rate lambda, the drift compensated by lambda (e^{a + b^2/2} - 1).
 *
 * - Fair variance strikes: E[ln-return^2] interval by interval. Black-Scholes
 *   and Merton in closed form; Heston (and Bates, Heston plus the jumps) from
 *   the first two moments of v, E[v_u] and Cov(v_u, v_w), integrated by
 *   Gauss-Legendre on [s, t] and on the triangle u <= w (the covariance has a
 *   kink on the diagonal): an independent route from Choi and Kwok 2023's
 *   closed form (`arxiv-2301.02800`, eq. 49), which `heston_discrete_strike
 *   _choi_kwok` codes as printed. The two agree to 1e-17.
 * - Fair volatility strikes E[sqrt(V)] by the Laplace transform,
 *   E[sqrt(V)] = (1 / (2 sqrt(pi))) int_0^inf (1 - E[e^{-sV}]) s^{-3/2} ds
 *   (Broadie-Jain eq. 3.4), with s = u^2 and an analytic tail: discrete
 *   Black-Scholes and Merton (a product of Gaussian-square transforms, a
 *   Poisson mixture for the jumps), and continuous Heston, Merton and Bates
 *   (the integrated-variance transform of Heston times the jumps').
 */
#include <Eigen/Dense>

#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace quantModeling::test_support
{
    struct HestonSV
    {
        double v0, kappa, theta, xi, rho;
    };

    struct LogJumps
    {
        double lambda = 0.0, a = 0.0, b = 0.0;
        double compensator() const { return lambda * (std::exp(a + 0.5 * b * b) - 1.0); }
        double mean(double dt) const { return lambda * dt * a; }
        /// E[J^2] over dt: Var + mean^2 of a compound Poisson sum.
        double second_moment(double dt) const
        {
            const double m = mean(dt);
            return lambda * dt * (a * a + b * b) + m * m;
        }
    };

    /// Gauss-Legendre nodes and weights on [-1, 1] (Golub-Welsch).
    inline void gauss_legendre(int m, std::vector<double> &x, std::vector<double> &w)
    {
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
        for (int k = 1; k < m; ++k)
            J(k, k - 1) = J(k - 1, k) = k / std::sqrt(4.0 * k * k - 1.0);
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
        x.resize(m);
        w.resize(m);
        for (int k = 0; k < m; ++k)
        {
            x[k] = es.eigenvalues()(k);
            w[k] = 2.0 * es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
        }
    }

    /// E[X] and E[X^2] of the Heston log-increment X = ln S(t) / S(s) with
    /// drift mu: X = mu (t - s) - I / 2 + M, I = int_s^t v, M = int sqrt(v) dW,
    /// E[M^2] = E[I] and E[I M] = (rho / xi) E[I (v_t - v_s - kappa theta
    /// (t - s) + kappa I)].
    inline std::pair<double, double> heston_log_moments(const HestonSV &p, double s, double t, double mu)
    {
        static std::vector<double> xg, wg;
        if (xg.empty())
            gauss_legendre(40, xg, wg);
        const double k = p.kappa;
        const auto m = [&](double u)
        { return p.theta + (p.v0 - p.theta) * std::exp(-k * u); };
        const auto var = [&](double u)
        {
            return p.v0 * p.xi * p.xi / k * (std::exp(-k * u) - std::exp(-2.0 * k * u)) +
                   p.theta * p.xi * p.xi / (2.0 * k) * std::pow(1.0 - std::exp(-k * u), 2);
        };
        // Cov(v_u, v_w) for u <= w.
        const auto cov = [&](double u, double w)
        { return std::exp(-k * (w - u)) * var(u); };
        const double D = t - s;
        double EI = 0.0, cross = 0.0, with_t = 0.0, with_s = 0.0;
        for (std::size_t i = 0; i < xg.size(); ++i)
        {
            const double u = s + 0.5 * (xg[i] + 1.0) * D, wu = 0.5 * wg[i] * D;
            EI += wu * m(u);
            with_t += wu * cov(u, t);
            with_s += wu * cov(s, u);
            const double span = t - u;
            for (std::size_t j = 0; j < xg.size(); ++j)
                cross += wu * 0.5 * wg[j] * span * cov(u, u + 0.5 * (xg[j] + 1.0) * span);
        }
        const double EI2 = EI * EI + 2.0 * cross;
        const double EIvt = EI * m(t) + with_t, EIvs = EI * m(s) + with_s;
        const double EIM = p.rho / p.xi * (EIvt - EIvs - k * p.theta * D * EI + k * EI2);
        const double first = mu * D - 0.5 * EI;
        const double second = mu * mu * D * D - mu * D * EI + 0.25 * EI2 + EI - EIM;
        return {first, second};
    }

    /// sum_i E[ln(S(t_i) / S(t_{i-1}))^2] under Heston (Bates with jumps).
    inline double heston_sum_squared_returns(const HestonSV &p, const std::vector<double> &times, double r,
                                             double q, const LogJumps &j = {})
    {
        const double mu = r - q - j.compensator();
        double total = 0.0, prev = 0.0;
        for (const double t : times)
        {
            const auto [EX, EX2] = heston_log_moments(p, prev, t, mu);
            total += EX2 + 2.0 * EX * j.mean(t - prev) + j.second_moment(t - prev);
            prev = t;
        }
        return total;
    }

    /// The same under Black-Scholes (Merton with jumps), in closed form.
    inline double bs_sum_squared_returns(double sigma, const std::vector<double> &times, double r, double q,
                                         const LogJumps &j = {})
    {
        const double mu = r - q - 0.5 * sigma * sigma - j.compensator();
        double total = 0.0, prev = 0.0;
        for (const double t : times)
        {
            const double dt = t - prev;
            total += sigma * sigma * dt + mu * mu * dt * dt + 2.0 * mu * dt * j.mean(dt) + j.second_moment(dt);
            prev = t;
        }
        return total;
    }

    /// Choi-Kwok 2023, eq. (49): the fair strike of (1 / T) sum ln-return^2
    /// on n equal steps h = T / n under Heston, as printed.
    inline double heston_discrete_strike_choi_kwok(const HestonSV &p, double T, int n, double r, double q)
    {
        const double k = p.kappa, th = p.theta, xi = p.xi, v0 = p.v0, rho = p.rho, h = T / n;
        const double A = (1.0 - std::exp(-k * T)) / (k * T);
        const double a = th + 2.0 * q - 2.0 * r;
        double d = h * a / 4.0 * (a + 2.0 * (v0 - th) * A);
        d += th * xi / k * (xi / (4.0 * k) - rho) * (1.0 - (1.0 - std::exp(-k * h)) / (k * h));
        d += (v0 - th) * xi / k * (xi / (2.0 * k) - rho) * A * (1.0 + k * h / (1.0 - std::exp(k * h)));
        d += (xi * xi / (k * k) * (th - 2.0 * v0) + 2.0 / k * (v0 - th) * (v0 - th)) *
             (1.0 - std::exp(-2.0 * k * T)) / (8.0 * k * T) * (1.0 - std::exp(-k * h)) / (1.0 + std::exp(-k * h));
        return th + (v0 - th) * A + d;
    }

    /// (1 / T) E[int_0^T v] plus the jumps' lambda (a^2 + b^2).
    inline double continuous_variance_strike(const HestonSV &p, double T, const LogJumps &j = {})
    {
        return p.theta + (p.v0 - p.theta) * (1.0 - std::exp(-p.kappa * T)) / (p.kappa * T) +
               j.lambda * (j.a * j.a + j.b * j.b);
    }

    /// E[sqrt(V)] from log L(s), L(s) = E[e^{-sV}]: with s = u^2 the
    /// integrand 2 (1 - L(u^2)) / u^2 is smooth and bounded (2 E[V] at 0);
    /// fixed Gauss-Legendre panels on [0, 1e-3], then geometric ones up to
    /// u = 1e4, then the tail of 1 / s^{3/2} exactly (L must have vanished
    /// there). 1 - L is -expm1(log L), exact near s = 0.
    inline double expected_sqrt(const std::function<double(double)> &log_laplace, int nodes = 48)
    {
        const double u_max = 1e4;
        if (log_laplace(u_max * u_max) > -30.0)
            throw std::invalid_argument("expected_sqrt: the transform has not decayed at s = 1e8");
        std::vector<double> x, w;
        gauss_legendre(nodes, x, w);
        double total = 0.0, lo = 0.0;
        for (double hi = 1e-3; lo < u_max; hi *= 2.0)
        {
            hi = std::min(hi, u_max);
            for (int i = 0; i < nodes; ++i)
            {
                const double u = lo + 0.5 * (x[i] + 1.0) * (hi - lo);
                total += 0.5 * w[i] * (hi - lo) * 2.0 * -std::expm1(log_laplace(u * u)) / (u * u);
            }
            lo = hi;
        }
        total += 2.0 / u_max;
        return total / (2.0 * std::sqrt(M_PI));
    }

    /// log E[exp(-c X^2)] for X ~ N(m, sd^2).
    inline double gaussian_square_log_laplace(double m, double sd, double c)
    {
        const double d = 1.0 + 2.0 * c * sd * sd;
        return -c * m * m / d - 0.5 * std::log1p(2.0 * c * sd * sd);
    }

    /// log E[exp(-s int_0^T v)] under Heston = A - B v0, with A written so
    /// that it does not cancel as s -> 0 (g - k = 2 xi^2 s / (g + k)).
    inline double heston_integrated_variance_log_laplace(const HestonSV &p, double T, double s)
    {
        const double k = p.kappa, g = std::sqrt(k * k + 2.0 * p.xi * p.xi * s);
        const double gmk = 2.0 * p.xi * p.xi * s / (g + k), e = std::expm1(g * T);
        const double B = 2.0 * s / ((g + k) + 2.0 * g / e); // e may overflow to inf
        // den e^{-(k+g)T/2} / (2g) = 1 + eps
        const double eps = (-gmk + (g + k) * std::expm1(0.5 * gmk * T) + gmk * std::exp(-0.5 * (g + k) * T)) / (2.0 * g);
        const double A = -2.0 * k * p.theta / (p.xi * p.xi) * std::log1p(eps);
        return A - B * p.v0;
    }

    /// log E[exp(-c sum_{jumps in [0, T]} J^2)] for log-jumps N(a, b^2).
    inline double jump_square_log_laplace(const LogJumps &j, double T, double c)
    {
        return j.lambda * T * std::expm1(gaussian_square_log_laplace(j.a, j.b, c));
    }

    /// Fair volatility strike E[sqrt(scale sum ln-return^2)] under
    /// Black-Scholes (Merton with jumps): each return is a Poisson mixture of
    /// normals N(mu dt + k a, sigma^2 dt + k b^2).
    inline double bs_discrete_volatility_strike(double sigma, const std::vector<double> &times, double r, double q,
                                                double scale, const LogJumps &j = {})
    {
        const double mu = r - q - 0.5 * sigma * sigma - j.compensator();
        return expected_sqrt(
            [&](double s)
            {
                const double c = s * scale;
                double total = 0.0, prev = 0.0;
                for (const double t : times)
                {
                    const double dt = t - prev;
                    // 1 - mixture, term by term, so that it keeps its digits:
                    // sum_k p_k (1 - E_k), never 1 - sum_k p_k, whose rounding
                    // (1e-16) over the transform's O(s) near s = 0 cost 1.5e-9
                    // of a volatility strike at lambda dt = 0.5 (found by the
                    // Merton engine of #506, checked at 40 digits)
                    double one_minus = 0.0, pk = std::exp(-j.lambda * dt);
                    for (int k = 0; k < 40; ++k)
                    {
                        one_minus += pk * -std::expm1(gaussian_square_log_laplace(
                                              mu * dt + k * j.a, std::sqrt(sigma * sigma * dt + k * j.b * j.b), c));
                        pk *= j.lambda * dt / (k + 1);
                        if (j.lambda == 0.0 || pk < 1e-18)
                            break;
                    }
                    total += std::log1p(-one_minus);
                    prev = t;
                }
                return total;
            });
    }

    /// Fair volatility strike of continuous sampling, E[sqrt((1 / T) (int v
    /// + sum J^2))], under Heston and Bates; Merton is the constant-variance
    /// case, done apart as e^{-s sigma^2}.
    inline double heston_continuous_volatility_strike(const HestonSV &p, double T, const LogJumps &j = {})
    {
        return expected_sqrt([&](double s)
                             { return heston_integrated_variance_log_laplace(p, T, s / T) + jump_square_log_laplace(j, T, s / T); });
    }
    inline double merton_continuous_volatility_strike(double sigma, double T, const LogJumps &j)
    {
        return expected_sqrt([&](double s)
                             { return -s * sigma * sigma + jump_square_log_laplace(j, T, s / T); });
    }
} // namespace quantModeling::test_support
