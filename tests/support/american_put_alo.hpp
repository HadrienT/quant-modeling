#pragma once
// Test oracle for the American put under Black-Scholes with a dividend yield:
// the spectral collocation scheme of Andersen, Lake and Offengenden, "High
// Performance American Option Pricing" (2016), kbase
// `andersen-lake-offengenden-2016-american-option-pricing`, written from the
// paper for the tests only (WP 34, decision D4). It is independent of every
// engine of the library: no tree, grid or simulation, only the integral
// equation for the exercise boundary.
//
// - The boundary B(tau) solves B = K e^{-(r-q) tau} N / D, eq. (17), with
//   fixed point system A, eqs. (18)-(22), or system B, eqs. (23)-(24).
// - Jacobi-Newton iteration (41) with the partial derivative of (38)-(40)
//   (integral terms dropped, as the paper does in its tests); when it cycles
//   or stalls (system A when r - q >> sigma^2, Section 6.2; system B's slow
//   contraction), full Newton on the collocation system finishes the solve.
//   A boundary is accepted only on the residual of eq. (17), and refused
//   (std::runtime_error) otherwise: issue #610.
// - H(sqrt tau) = ln(B / X)^2, X = K min(1, r/q), interpolated on Chebyshev
//   extrema in sqrt(tau), eqs. (48)-(54); Clenshaw evaluation (53).
// - Integrals mapped by z = sqrt(tau - u), y = 2 z / sqrt(tau) - 1, eqs.
//   (42)-(46), and computed by tanh-sinh quadrature, the paper's choice for
//   high precision (Section 5.6).
// - Price from the boundary by eq. (55).
//
// Checked against the paper's own values in testAmericanOracle.cpp (Tables 2
// and 3), and the two fixed point systems against each other.

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantModeling::test_support
{
    struct AmericanPutAlo
    {
        double K, r, q, sigma;

        enum class System
        {
            A,
            B
        };

        System system = System::A;
        int n = 32;                        ///< Chebyshev degree of the boundary (n + 1 nodes)
        double h = 1.0 / 32;               ///< tanh-sinh step: about 2 * 3.2 / h nodes
        int max_iterations = 200;          ///< Jacobi-Newton iterations, at most
        int max_newton_iterations = 30;    ///< full Newton iterations after them, at most
        double boundary_tolerance = 1e-13; ///< max_i |B_i - f_i(B)| / X accepted, above the rounding floor (~1e-15)

        static double Phi(double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); }
        static double phi(double x) { return std::exp(-0.5 * x * x) / std::sqrt(2.0 * M_PI); }

        double d_plus(double t, double z) const
        {
            return (std::log(z) + (r - q) * t + 0.5 * sigma * sigma * t) / (sigma * std::sqrt(t));
        }
        double d_minus(double t, double z) const { return d_plus(t, z) - sigma * std::sqrt(t); }

        double european_put(double tau, double S) const
        {
            return K * std::exp(-r * tau) * Phi(-d_minus(tau, S / K)) - S * std::exp(-q * tau) * Phi(-d_plus(tau, S / K));
        }

        // The boundary, once solved, on [0, tau_max].
        struct Boundary
        {
            double X, sqrt_tau_max;
            std::vector<double> a; ///< Chebyshev coefficients of H

            double H(double sqrt_tau) const
            {
                const double z = 2.0 * sqrt_tau / sqrt_tau_max - 1.0;
                const int n = static_cast<int>(a.size()) - 1;
                double b1 = 0.0, b2 = 0.0;
                for (int k = n; k >= 1; --k)
                {
                    const double b = a[k] + 2.0 * z * b1 - b2;
                    b2 = b1;
                    b1 = b;
                }
                return a[0] + z * b1 - b2;
            }
            double residual = 0.0;     ///< max_i |B_i - f_i(B)| / X at the nodes, once solved
            int jacobi_iterations = 0; ///< Jacobi-Newton iterations (41) run
            int newton_iterations = 0; ///< full Newton iterations run after them (0: not needed)

            double operator()(double tau) const
            {
                if (tau <= 0.0)
                    return X;
                return X * std::exp(-std::sqrt(std::max(H(std::sqrt(tau)), 0.0)));
            }
        };

        // tanh-sinh nodes on (-1, 1), with 1 + y carried exactly (y near -1 is
        // where tau - u -> 0).
        struct Quadrature
        {
            std::vector<double> one_plus_y, w;
        };

        Quadrature quadrature() const
        {
            Quadrature Q;
            for (int k = -static_cast<int>(std::ceil(3.2 / h)); k <= static_cast<int>(std::ceil(3.2 / h)); ++k)
            {
                const double t = k * h;
                const double s = 0.5 * M_PI * std::sinh(t);
                const double w = h * 0.5 * M_PI * std::cosh(t) / (std::cosh(s) * std::cosh(s));
                if (w < 1e-300)
                    continue;
                Q.one_plus_y.push_back(2.0 / (1.0 + std::exp(-2.0 * s)));
                Q.w.push_back(w);
            }
            return Q;
        }

        // The collocation nodes tau_i = (sqrt(tau_max) (1 - cos(i pi / n)) / 2)^2, i = 0..n.
        std::vector<double> nodes(double tau_max) const
        {
            std::vector<double> tau(n + 1);
            for (int i = 0; i <= n; ++i)
            {
                const double x = 0.5 * std::sqrt(tau_max) * (1.0 - std::cos(i * M_PI / n));
                tau[i] = x * x;
            }
            return tau;
        }

        // Chebyshev interpolant of H = ln(B / X)^2 through the n + 1 nodes
        // z_i = -cos(i pi / n): a_k = (2 / n) sum'' H_i T_k(z_i), endpoints
        // halved, then a_0 and a_n halved.
        Boundary fit(const std::vector<double> &Bv, double X, double sqrt_tau_max) const
        {
            Boundary bd{X, sqrt_tau_max, std::vector<double>(n + 1, 0.0)};
            std::vector<double> Hn(n + 1);
            for (int i = 0; i <= n; ++i)
            {
                const double g = std::log(std::min(Bv[i], X) / X);
                Hn[i] = g * g;
            }
            for (int k = 0; k <= n; ++k)
            {
                double s = 0.0;
                for (int i = 0; i <= n; ++i)
                {
                    const double Tk = std::cos(k * (M_PI - i * M_PI / n)); // T_k(-cos(i pi / n))
                    s += (i == 0 || i == n ? 0.5 : 1.0) * Hn[i] * Tk;
                }
                bd.a[k] = s * 2.0 / n;
            }
            bd.a[0] *= 0.5;
            bd.a[n] *= 0.5;
            return bd;
        }

        // The right-hand side f_i = K e^{-(r-q) tau_i} N / D of eq. (17) at the
        // nodes i = 1..n, for the boundary interpolated through Bv, in the chosen
        // fixed point system; with fd, also the partial derivative of f_i in B_i
        // of eqs. (38)-(40) (integral terms dropped), for the Jacobi-Newton step (41).
        std::vector<double> rhs(System sys, const std::vector<double> &tau, const std::vector<double> &Bv,
                                const Boundary &bd, const Quadrature &Q, std::vector<double> *fd = nullptr) const
        {
            std::vector<double> f(n + 1, bd.X);
            if (fd)
                fd->assign(n + 1, 0.0);
            for (int i = 1; i <= n; ++i)
            {
                const double t = tau[i], B = Bv[i], sq = std::sqrt(t);
                // Integrals over u in [0, t], mapped to y in (-1, 1).
                double I1 = 0.0, I2 = 0.0, I3 = 0.0, IB_n = 0.0, IB_d = 0.0;
                for (std::size_t k = 0; k < Q.w.size(); ++k)
                {
                    const double opy = Q.one_plus_y[k];
                    const double s = t * opy * opy / 4.0; // tau - u
                    const double u = t - s;
                    if (s <= 0.0)
                        continue;
                    const double ratio = B / bd(u);
                    const double dp = d_plus(s, ratio), dm = dp - sigma * std::sqrt(s);
                    if (sys == System::A)
                    {
                        I1 += Q.w[k] * std::exp(q * u) * 0.5 * t * opy * Phi(dp);
                        I2 += Q.w[k] * std::exp(q * u) * sq / sigma * phi(dp);
                        I3 += Q.w[k] * std::exp(r * u) * sq / sigma * phi(dm);
                    }
                    else
                    {
                        IB_n += Q.w[k] * std::exp(r * u) * 0.5 * t * opy * Phi(dm);
                        IB_d += Q.w[k] * std::exp(q * u) * 0.5 * t * opy * Phi(dp);
                    }
                }
                const double dp0 = d_plus(t, B / K), dm0 = dp0 - sigma * sq;
                const double Kstar = K * std::exp(-(r - q) * t);
                double N, D, Nd, Dd;
                if (sys == System::A)
                {
                    N = phi(dm0) / (sigma * sq) + r * I3;
                    D = phi(dp0) / (sigma * sq) + Phi(dp0) + q * (I1 + I2);
                    Nd = -dm0 * phi(dm0) / (B * sigma * sigma * t);
                    Dd = -Kstar / B * dm0 * phi(dm0) / (B * sigma * sigma * t);
                }
                else
                {
                    N = Phi(dm0) + r * IB_n;
                    D = Phi(dp0) + q * IB_d;
                    Nd = phi(dm0) / (B * sigma * sq);
                    Dd = phi(dp0) / (B * sigma * sq);
                }
                f[i] = Kstar * N / D;
                if (fd)
                    (*fd)[i] = Kstar * (Nd / D - Dd * N / (D * D));
            }
            return f;
        }

        // Solves the collocation system B_i = f_i(B), i = 1..n.
        //
        // Convergence is decided by the residual of eq. (17), never by the size of
        // the last step: a damped or cycling iteration can take small steps far from
        // the root, which is how the drift-dominated regime (r - q >> sigma^2, where
        // ALO Section 6.2 find system A oscillating) once returned a wrong boundary
        // without warning (issue #610).
        //
        // 1. Jacobi-Newton (41) with eta = 1, the paper's iteration: it converges in a
        //    few steps in the ordinary regime. It stops when the residual is below
        //    boundary_tolerance, or after 10 iterations without a new smallest residual
        //    (a cycle, or the slow contraction of system B, Section 6.1.3).
        // 2. Otherwise, full Newton on the n equations, from the best Jacobi iterate:
        //    a forward difference Jacobian of the whole collocation system (the
        //    integral terms included, through the interpolant), kept while the
        //    residual falls fast, and a backtracking line search on the residual.
        // A boundary whose residual is still above boundary_tolerance is refused.
        Boundary solve_boundary(double tau_max) const
        {
            if (!(r > 0.0) || !(sigma > 0.0) || !(tau_max > 0.0))
                throw std::invalid_argument("AmericanPutAlo: needs r > 0, sigma > 0, tau_max > 0");
            const double X = q > 0.0 ? K * std::min(1.0, r / q) : K;
            const double st = std::sqrt(tau_max);
            const std::vector<double> tau = nodes(tau_max);
            // First guess: B = X e^{-c sqrt tau}, the short-maturity shape of the boundary.
            std::vector<double> guess(n + 1, X);
            for (int i = 1; i <= n; ++i)
                guess[i] = X * std::exp(-0.6 * sigma * std::sqrt(tau[i]));
            const Quadrature Q = quadrature();
            const auto accept = [&](const std::vector<double> &Bv, double res, int jacobi, int newton)
            {
                Boundary bd = fit(Bv, X, st);
                bd.residual = res;
                bd.jacobi_iterations = jacobi;
                bd.newton_iterations = newton;
                return bd;
            };

            // 1. Jacobi-Newton.
            std::vector<double> Bv = guess, best = guess, fd;
            double best_res = INFINITY;
            int it = 0;
            for (int since_best = 0; it < max_iterations && since_best < 10; ++it, ++since_best)
            {
                const std::vector<double> f = rhs(system, tau, Bv, fit(Bv, X, st), Q, &fd);
                double res = 0.0;
                std::vector<double> next(Bv);
                for (int i = 1; i <= n; ++i)
                {
                    const double B = Bv[i];
                    const double e = std::abs(B - f[i]) / X;
                    res = std::isfinite(e) ? std::max(res, e) : INFINITY; // std::max would drop a NaN
                    double Bn = B + (B - f[i]) / (fd[i] - 1.0);
                    if (!(Bn > 0.0) || !std::isfinite(Bn))
                        Bn = f[i];
                    next[i] = std::min(Bn, X);
                }
                if (res < best_res)
                {
                    best_res = res;
                    best = Bv;
                    since_best = -1;
                }
                if (res < boundary_tolerance)
                    return accept(Bv, res, it, 0);
                if (!std::isfinite(res))
                    break;
                Bv = next;
            }

            // 2. Newton on the whole system, F(B) = B - f(B) = 0, from the best
            //    Jacobi iterate, then from the first guess if that start fails.
            const auto F = [&](const std::vector<double> &b)
            {
                std::vector<double> f = rhs(system, tau, b, fit(b, X, st), Q);
                for (int i = 1; i <= n; ++i)
                    f[i] = b[i] - f[i];
                return f;
            };
            const auto norm = [&](const std::vector<double> &Fv) -> double
            {
                double m = 0.0;
                for (int i = 1; i <= n; ++i)
                {
                    if (!std::isfinite(Fv[i]))
                        return INFINITY;
                    m = std::max(m, std::abs(Fv[i]) / X);
                }
                return m;
            };
            const std::size_t m = static_cast<std::size_t>(n);
            std::vector<double> LU(m * m);
            std::vector<std::size_t> perm(m);
            // J_ij = dF_i / dB_j, j = 1..n, by forward differences, LU-factorised
            // with partial pivoting. It is reused while the residual falls by 4 or
            // more per iteration (chord steps), and rebuilt otherwise.
            const auto factorise = [&](const std::vector<double> &b, const std::vector<double> &Fb)
            {
                for (std::size_t j = 0; j < m; ++j)
                {
                    std::vector<double> up(b);
                    // Downwards at the cap B = X, where an upward step would be clipped.
                    const double hj = b[j + 1] + 1e-7 * X <= X ? 1e-7 * X : -1e-7 * X;
                    up[j + 1] += hj;
                    const std::vector<double> Fu = F(up);
                    for (std::size_t i = 0; i < m; ++i)
                        LU[i * m + j] = (Fu[i + 1] - Fb[i + 1]) / hj;
                }
                for (std::size_t i = 0; i < m; ++i)
                    perm[i] = i;
                for (std::size_t c = 0; c < m; ++c)
                {
                    std::size_t p = c;
                    for (std::size_t i = c + 1; i < m; ++i)
                        if (std::abs(LU[i * m + c]) > std::abs(LU[p * m + c]))
                            p = i;
                    if (!(std::abs(LU[p * m + c]) > 0.0))
                        return false; // singular (or not finite): this start fails
                    if (p != c)
                    {
                        for (std::size_t j = 0; j < m; ++j)
                            std::swap(LU[c * m + j], LU[p * m + j]);
                        std::swap(perm[c], perm[p]);
                    }
                    for (std::size_t i = c + 1; i < m; ++i)
                    {
                        const double l = LU[i * m + c] /= LU[c * m + c];
                        for (std::size_t j = c + 1; j < m; ++j)
                            LU[i * m + j] -= l * LU[c * m + j];
                    }
                }
                return true;
            };
            const auto newton_step = [&](const std::vector<double> &Fb)
            {
                std::vector<double> d(m);
                for (std::size_t i = 0; i < m; ++i)
                {
                    double s = -Fb[perm[i] + 1];
                    for (std::size_t j = 0; j < i; ++j)
                        s -= LU[i * m + j] * d[j];
                    d[i] = s;
                }
                for (std::size_t i = m; i-- > 0;)
                {
                    double s = d[i];
                    for (std::size_t j = i + 1; j < m; ++j)
                        s -= LU[i * m + j] * d[j];
                    d[i] = s / LU[i * m + i];
                }
                return d;
            };
            double res = best_res;
            int k = 0;
            for (const std::vector<double> *start : {&best, &guess})
            {
                Bv = *start;
                std::vector<double> Fv = F(Bv);
                res = norm(Fv);
                bool have_jacobian = false, jacobian_is_current = false;
                for (k = 0; k < max_newton_iterations && std::isfinite(res) && !(res < boundary_tolerance); ++k)
                {
                    if (!have_jacobian)
                    {
                        if (!factorise(Bv, Fv))
                            break;
                        have_jacobian = jacobian_is_current = true;
                    }
                    const std::vector<double> delta = newton_step(Fv);
                    // Backtracking: the first of 1, 1/2, 1/4, ... that lowers the residual.
                    bool moved = false;
                    for (double lambda = 1.0; lambda > 1e-4 && !moved; lambda *= 0.5)
                    {
                        std::vector<double> trial(Bv);
                        for (int i = 1; i <= n; ++i)
                            trial[i] =
                                std::clamp(Bv[i] + lambda * delta[static_cast<std::size_t>(i - 1)], 1e-12 * X, X);
                        std::vector<double> Ft = F(trial);
                        const double rt = norm(Ft);
                        if (rt < res)
                        {
                            have_jacobian = rt <= 0.25 * res; // a slow fall rebuilds the Jacobian
                            jacobian_is_current = false;
                            Bv = std::move(trial);
                            Fv = std::move(Ft);
                            res = rt;
                            moved = true;
                        }
                    }
                    if (!moved)
                    {
                        if (jacobian_is_current)
                            break; // no descent even along the Newton direction of this iterate
                        have_jacobian = false;
                    }
                }
                if (res < boundary_tolerance)
                    return accept(Bv, res, it, k);
            }
            throw std::runtime_error("AmericanPutAlo: boundary equation not solved, residual " + std::to_string(res) +
                                     " above " + std::to_string(boundary_tolerance));
        }

        // Eq. (55): the American put from its boundary.
        double price(double S, double tau) const
        {
            const Boundary bd = solve_boundary(tau);
            if (S <= bd(tau))
                return K - S; // exercise now
            const Quadrature Q = quadrature();
            const double sq = std::sqrt(tau);
            double Ir = 0.0, Iq = 0.0;
            for (std::size_t k = 0; k < Q.w.size(); ++k)
            {
                const double z = 0.5 * sq * Q.one_plus_y[k];
                const double s = z * z;
                if (s <= 0.0)
                    continue;
                const double ratio = S / bd(tau - s);
                const double dp = d_plus(s, ratio), dm = dp - sigma * z;
                // dz = sqrt(tau) / 2 dy
                Ir += Q.w[k] * 0.5 * sq * z * std::exp(-r * s) * Phi(-dm);
                Iq += Q.w[k] * 0.5 * sq * z * std::exp(-q * s) * Phi(-dp);
            }
            return european_put(tau, S) + 2.0 * r * K * Ir - 2.0 * q * S * Iq;
        }
    };
} // namespace quantModeling::test_support
