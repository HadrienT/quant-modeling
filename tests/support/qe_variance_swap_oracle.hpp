#pragma once
/**
 * @file qe_variance_swap_oracle.hpp
 * @brief E[sum of squared log-returns] of the discrete Heston QE scheme the
 *        Monte Carlo engine runs, without Monte Carlo noise (issue #726).
 *
 * The scheme is Andersen's QE-M step as the library codes it
 * (path_steps.hpp's qe_variance_step; L. Andersen, "Efficient simulation of
 * the Heston stochastic volatility model", 2008, `andersen-2008-heston-qe`,
 * §3.2 and §4, eq. 33, Propositions 7 and 9): V' given V is a(b + Z)^2 when
 * psi <= 1.5, else an atom p at 0 and an exponential tail of rate beta, both
 * laws matching the CIR conditional mean m(V) and variance s2(V) exactly
 * (Choi and Kwok 2023, `arxiv-2301.02800`, §2.5, eq. 24); given (V, V') the
 * log-spot moves by mean(V, V') + sd(V, V') z_s, z_s independent.
 *
 * Backward recursion over the simulation steps on the observation schedule:
 * h(V) = E[log-return accrued since the last observation date still to come
 * | V], q(V) its second moment, R(V) the later intervals' E[squared return].
 * One step from V to V':
 *   h <- E[mean + h(V')],   q <- E[mean^2 + sd^2 + 2 mean h(V') + q(V')],
 *   R <- E[R(V')],
 * and at an observation date R <- R + q, h = q = 0. The answer is R(v0).
 *
 * - E[. | V] is a quadrature in V' that is exact for polynomials: Gauss-
 *   Hermite in Z on the quadratic branch (V' a quadratic in Z), the atom
 *   plus Gauss-Laguerre on the exponential tail. Each node's V' and its
 *   (mean, sd) come from the library's own qe_variance_step, fed with the
 *   draw z_v that produces the node (for the tail, z_v = -Phi^{-1}((1 - p)
 *   e^{-x}), refined by Newton on erfc): the oracle prices the step the
 *   engine runs, not a transcription of it.
 * - h, q, R live on a grid in V (denser near 0, where QE switches branch)
 *   and are read between nodes by cubic Lagrange interpolation on the four
 *   nearest nodes, exact for polynomials of degree 3 in V.
 *
 * A check of the machinery: replace the step's drift by its affine part,
 * -A m(V) - A^2 s2(V) / 2 - (K3 / 2) V + K2 V' + (r - q) dt (the first two
 * cumulants of the martingale correction's log E[e^{A V'} | V]), and h, q, R
 * stay polynomials of degree 2 in V, since the QE law's first two conditional
 * moments are CIR's, affine in V. That surrogate is computed both exactly
 * (coefficients) and by the same quadrature and interpolation; both must
 * agree to rounding (`surrogate_exact` against `surrogate_grid`). What is
 * left in the QE value is the higher cumulants of the correction, smooth in
 * V within a branch and discontinuous where psi = 1.5: their grid error is
 * measured by refining the grid (see the test).
 */
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "variance_swap_oracle.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    /// Nodes and weights of E[f(Z)], Z ~ N(0, 1) (Golub-Welsch, probabilists'
    /// Hermite: off-diagonal sqrt(k), total mass 1).
    inline void gauss_hermite_normal(int m, std::vector<double> &x, std::vector<double> &w)
    {
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
        for (int k = 1; k < m; ++k)
            J(k, k - 1) = J(k - 1, k) = std::sqrt(static_cast<double>(k));
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
        x.resize(m);
        w.resize(m);
        for (int k = 0; k < m; ++k)
        {
            x[k] = es.eigenvalues()(k);
            w[k] = es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
        }
    }

    /// Nodes and weights of E[f(X)], X ~ Exp(1) (Golub-Welsch, Laguerre:
    /// diagonal 2k + 1, off-diagonal k, total mass 1).
    inline void gauss_laguerre_exponential(int m, std::vector<double> &x, std::vector<double> &w)
    {
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
        for (int k = 0; k < m; ++k)
            J(k, k) = 2.0 * k + 1.0;
        for (int k = 1; k < m; ++k)
            J(k, k - 1) = J(k - 1, k) = static_cast<double>(k);
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
        x.resize(m);
        w.resize(m);
        for (int k = 0; k < m; ++k)
        {
            x[k] = es.eigenvalues()(k);
            w[k] = es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
        }
    }

    /// z with Phi(-z) = tail, to the last bits: the library's inverse normal,
    /// then Newton on ln(erfc(z / sqrt 2) / 2) - ln(tail).
    inline double upper_tail_quantile(double tail)
    {
        double z = -inverse_normal_cdf(tail);
        for (int it = 0; it < 4; ++it)
        {
            const double Q = 0.5 * std::erfc(z * 0.70710678118654752440);
            const double phi = 0.39894228040143267794 * std::exp(-0.5 * z * z);
            z += (std::log(Q) - std::log(tail)) * Q / phi;
        }
        return z;
    }

    struct QeOracleGrid
    {
        int n_v = 400;       ///< grid nodes in V
        int n_hermite = 48;  ///< Gauss-Hermite nodes, quadratic branch
        int n_laguerre = 32; ///< Gauss-Laguerre nodes, exponential tail
    };

    struct QeOracleResult
    {
        double qe;              ///< E[sum of squared log-returns], QE scheme
        double surrogate_grid;  ///< the affine surrogate by the same quadrature
        double surrogate_exact; ///< the affine surrogate in closed form
    };

    /**
     * @param p      Heston parameters
     * @param obs    observation dates t_1 < ... < t_n (t_0 = 0 implied)
     * @param steps  the simulation grid, increasing, every observation date
     *               among them (the engine's add_monitoring_steps(obs, max_dt))
     * @param r, q   flat rate and dividend yield
     */
    inline QeOracleResult qe_sum_squared_returns(const HestonSV &p, const std::vector<double> &obs,
                                                 const std::vector<double> &steps, double r, double q,
                                                 const QeOracleGrid &g = {})
    {
        const double k = p.kappa, th = p.theta, xi = p.xi, rho = p.rho;
        const mc::HestonParamsT<double> hp{p.v0, k, th, xi, rho};
        std::vector<double> grid_t{0.0};
        for (double t : steps)
            if (t > 1e-14)
                grid_t.push_back(t);
        auto is_obs = [&](double t)
        {
            for (double o : obs)
                if (std::abs(o - t) < 1e-12)
                    return true;
            return false;
        };
        for (double o : obs)
            if (!std::any_of(grid_t.begin(), grid_t.end(), [&](double t)
                             { return std::abs(t - o) < 1e-12; }))
                throw std::invalid_argument("qe_sum_squared_returns: an observation date is not a step");

        // V grid: v_i = v_max (i / (n - 1))^2, dense near 0. v_max: well past
        // the stationary law's tail (gamma, sd sqrt(theta xi^2 / (2 kappa))).
        const int n = g.n_v;
        const double v_max = std::max(p.v0, th) + 30.0 * std::sqrt(th * xi * xi / (2.0 * k));
        std::vector<double> V(n);
        for (int i = 0; i < n; ++i)
        {
            const double u = static_cast<double>(i) / (n - 1);
            V[i] = v_max * u * u;
        }
        auto interp = [&](const std::vector<double> &f, double v)
        {
            // the four nodes around v (clamped at the ends: extrapolation by
            // the end cubic, exact for the polynomial part)
            const double u = std::sqrt(std::max(v, 0.0) / v_max) * (n - 1);
            int i0 = static_cast<int>(std::floor(u)) - 1;
            i0 = std::clamp(i0, 0, n - 4);
            double s = 0.0;
            for (int a = 0; a < 4; ++a)
            {
                double l = 1.0;
                for (int b = 0; b < 4; ++b)
                    if (b != a)
                        l *= (v - V[i0 + b]) / (V[i0 + a] - V[i0 + b]);
                s += l * f[i0 + a];
            }
            return s;
        };

        std::vector<double> zh, wh, xl, wl;
        gauss_hermite_normal(g.n_hermite, zh, wh);
        gauss_laguerre_exponential(g.n_laguerre, xl, wl);

        // Andersen's eq. 33 coefficients, gamma1 = gamma2 = 1/2 (surrogate only).
        struct Coef
        {
            double e, K2, K3, A;
        };
        auto coef = [&](double dt)
        {
            const double c = 0.5 * dt * (k * rho / xi - 0.5);
            const double K3 = 0.5 * dt * (1.0 - rho * rho);
            const double K2 = c + rho / xi;
            return Coef{std::exp(-k * dt), K2, K3, K2 + 0.5 * K3};
        };

        // One quadrature node of V' given V: V', its weight, the library's
        // (mean, sd) and the surrogate's.
        struct Node
        {
            double vn, w, mean, sd2, mean_s, sd2_s;
        };
        std::vector<Node> nodes;
        auto build_nodes = [&](double v, double dt, const Coef &cf)
        {
            nodes.clear();
            const double one_m = 1.0 - cf.e;
            const double m = th + (v - th) * cf.e;
            const double s2 = v * xi * xi * cf.e * one_m / k + th * xi * xi * one_m * one_m / (2.0 * k);
            const double psi = s2 / (m * m);
            const double drift_s = (r - q) * dt - cf.A * m - 0.5 * cf.A * cf.A * s2 - 0.5 * cf.K3 * v;
            auto push = [&](double z, double w)
            {
                double vn = v, mean, sd;
                mc::qe_variance_step(hp, 1.0, r, q, vn, dt, z, mean, sd);
                nodes.push_back({vn, w, mean, sd * sd, drift_s + cf.K2 * vn, cf.K3 * v + cf.K3 * vn});
            };
            if (psi <= mc::qe_psi_c())
            {
                for (std::size_t i = 0; i < zh.size(); ++i)
                    push(zh[i], wh[i]);
            }
            else
            {
                const double pz = (psi - 1.0) / (psi + 1.0), beta = (1.0 - pz) / m;
                push(-40.0, pz); // the atom: Phi(-40) = 1 - U <= 1 - p
                for (std::size_t i = 0; i < xl.size(); ++i)
                {
                    push(upper_tail_quantile((1.0 - pz) * std::exp(-xl[i])), (1.0 - pz) * wl[i]);
                    const double want = xl[i] / beta, got = nodes.back().vn;
                    if (std::abs(got - want) > 1e-9 * want)
                        throw std::runtime_error("qe_sum_squared_returns: tail node off the exponential law");
                }
            }
        };

        // The grid recursion, both schemes; the exact surrogate's quadratics.
        std::vector<double> h(n, 0.0), qq(n, 0.0), R(n, 0.0), hs(n, 0.0), qs(n, 0.0), Rs(n, 0.0);
        std::vector<double> h2(n), q2(n), R2(n), hs2(n), qs2(n), Rs2(n);
        std::array<double, 3> H{0, 0, 0}, Q{0, 0, 0}, RR{0, 0, 0}; // c0 + c1 V + c2 V^2
        auto pe = [](const std::array<double, 3> &c, double v)
        { return c[0] + v * (c[1] + v * c[2]); };

        struct Values
        {
            double h, q, R, hs, qs, Rs;
        };
        auto step_at = [&](double v, double dt, const Coef &cf)
        {
            build_nodes(v, dt, cf);
            Values o{0, 0, 0, 0, 0, 0};
            for (const Node &nd : nodes)
            {
                const double hn = interp(h, nd.vn), hsn = interp(hs, nd.vn);
                o.h += nd.w * (nd.mean + hn);
                o.q += nd.w * (nd.mean * nd.mean + nd.sd2 + 2.0 * nd.mean * hn + interp(qq, nd.vn));
                o.R += nd.w * interp(R, nd.vn);
                o.hs += nd.w * (nd.mean_s + hsn);
                o.qs += nd.w * (nd.mean_s * nd.mean_s + nd.sd2_s + 2.0 * nd.mean_s * hsn + interp(qs, nd.vn));
                o.Rs += nd.w * interp(Rs, nd.vn);
            }
            return o;
        };

        // Exact surrogate step on quadratics. With m = m0 + m1 V,
        // E[V'^2 | V] = s2 + m^2 = n0 + n1 V + n2 V^2; mean_s = d0 + d1 V + K2 V'.
        auto exact_step = [&](double dt, const Coef &cf)
        {
            const double one_m = 1.0 - cf.e;
            const double m0 = th * one_m, m1 = cf.e;
            const double sv = xi * xi * cf.e * one_m / k, sc = th * xi * xi * one_m * one_m / (2.0 * k);
            const double n0 = sc + m0 * m0, n1 = sv + 2.0 * m0 * m1, n2 = m1 * m1;
            const double d0 = (r - q) * dt - cf.A * m0 - 0.5 * cf.A * cf.A * sc;
            const double d1 = -cf.A * m1 - 0.5 * cf.A * cf.A * sv - 0.5 * cf.K3;
            const double K2 = cf.K2, K3 = cf.K3;
            // E[f0 + f1 V' + f2 V'^2 | V] as a quadratic in V, f_i quadratics in V
            auto expect = [&](const std::array<double, 3> &f0, const std::array<double, 3> &f1,
                              const std::array<double, 3> &f2)
            {
                // f_i of degree <= 2 - i in V by construction
                std::array<double, 3> o{f0[0], f0[1], f0[2]};
                o[0] += f1[0] * m0;
                o[1] += f1[0] * m1 + f1[1] * m0;
                o[2] += f1[1] * m1;
                o[0] += f2[0] * n0;
                o[1] += f2[0] * n1;
                o[2] += f2[0] * n2;
                return o;
            };
            // h(V') = H0 + H1 V' (H2 = 0), q(V') and R(V') quadratics in V'.
            const std::array<double, 3> Hn = expect({d0 + H[0], d1, 0}, {K2 + H[1], 0, 0}, {H[2], 0, 0});
            // mean_s^2 + sd2_s + 2 mean_s h(V') + q(V'), with mean_s = D + K2 V', D = d0 + d1 V
            // mean_s^2 = D^2 + 2 D K2 V' + K2^2 V'^2; 2 mean_s h = 2 (D + K2 V')(H0 + H1 V' + H2 V'^2)
            if (H[2] != 0.0)
                throw std::logic_error("qe_sum_squared_returns: h must stay affine");
            const std::array<double, 3> f0{d0 * d0 + 2.0 * d0 * H[0] + Q[0], 2.0 * d0 * d1 + K3 + 2.0 * d1 * H[0],
                                           d1 * d1};
            const std::array<double, 3> f1{2.0 * d0 * K2 + K3 + 2.0 * (d0 * H[1] + K2 * H[0]) + Q[1],
                                           2.0 * d1 * K2 + 2.0 * d1 * H[1], 0};
            const std::array<double, 3> f2{K2 * K2 + 2.0 * K2 * H[1] + Q[2], 0, 0};
            const std::array<double, 3> Qn = expect(f0, f1, f2);
            const std::array<double, 3> Rn = expect({RR[0], 0, 0}, {RR[1], 0, 0}, {RR[2], 0, 0});
            H = Hn;
            Q = Qn;
            RR = Rn;
        };

        double result_qe = 0.0, result_sg = 0.0;
        for (int s = static_cast<int>(grid_t.size()) - 2; s >= 0; --s)
        {
            const double dt = grid_t[s + 1] - grid_t[s];
            const Coef cf = coef(dt);
            if (s == 0)
            {
                const Values o = step_at(p.v0, dt, cf); // the start, at v0 itself
                result_qe = o.R + o.q;
                result_sg = o.Rs + o.qs;
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    const Values o = step_at(V[i], dt, cf);
                    h2[i] = o.h;
                    q2[i] = o.q;
                    R2[i] = o.R;
                    hs2[i] = o.hs;
                    qs2[i] = o.qs;
                    Rs2[i] = o.Rs;
                }
                h.swap(h2);
                qq.swap(q2);
                R.swap(R2);
                hs.swap(hs2);
                qs.swap(qs2);
                Rs.swap(Rs2);
            }
            exact_step(dt, cf);
            if (s > 0 && is_obs(grid_t[s]))
            {
                for (int i = 0; i < n; ++i)
                {
                    R[i] += qq[i];
                    Rs[i] += qs[i];
                    h[i] = qq[i] = hs[i] = qs[i] = 0.0;
                }
                for (int c = 0; c < 3; ++c)
                {
                    RR[c] += Q[c];
                    H[c] = Q[c] = 0.0;
                }
            }
        }
        return {result_qe, result_sg, pe(RR, p.v0) + pe(Q, p.v0)};
    }
} // namespace quantModeling::test_support
