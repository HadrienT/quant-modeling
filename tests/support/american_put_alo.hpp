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
//   (integral terms dropped, as the paper does in its tests).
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
        int n = 32;          ///< Chebyshev degree of the boundary (n + 1 nodes)
        double h = 1.0 / 32; ///< tanh-sinh step: about 2 * 3.2 / h nodes
        int max_iterations = 500;
        double boundary_tolerance = 1e-14; ///< relative change of B, above the rounding floor (~1e-15)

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

        Boundary solve_boundary(double tau_max) const
        {
            if (!(r > 0.0) || !(sigma > 0.0) || !(tau_max > 0.0))
                throw std::invalid_argument("AmericanPutAlo: needs r > 0, sigma > 0, tau_max > 0");
            const double X = q > 0.0 ? K * std::min(1.0, r / q) : K;
            const double st = std::sqrt(tau_max);
            std::vector<double> tau(n + 1), Bv(n + 1, X);
            for (int i = 0; i <= n; ++i)
            {
                const double x = 0.5 * st * (1.0 - std::cos(i * M_PI / n));
                tau[i] = x * x;
            }
            // First guess: the boundary of a 1-step flat start, B = X e^{-c sqrt tau},
            // close enough for the Jacobi-Newton iteration to converge.
            for (int i = 1; i <= n; ++i)
                Bv[i] = X * std::exp(-0.6 * sigma * std::sqrt(tau[i]));
            const Quadrature Q = quadrature();
            Boundary bd{X, st, {}};
            const auto fit = [&]
            {
                std::vector<double> Hn(n + 1);
                for (int i = 0; i <= n; ++i)
                {
                    const double g = std::log(std::min(Bv[i], X) / X);
                    Hn[i] = g * g;
                }
                // Interpolant through the n + 1 nodes z_i = -cos(i pi / n):
                // a_k = (2 / n) sum'' H_i T_k(z_i), endpoints halved, then a_0, a_n halved.
                bd.a.assign(n + 1, 0.0);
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
            };
            // eta of eq. (41): 1 is the full Jacobi-Newton step. System A can cycle when
            // r >> q (Section 3.3), and system B can cycle too: the step is halved when
            // three iterations in a row bring no new smallest change.
            double eta = 1.0, best_change = INFINITY;
            int stalled = 0;
            for (int it = 0; it < max_iterations; ++it)
            {
                fit();
                double change = 0.0;
                std::vector<double> next(Bv);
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
                        if (system == System::A)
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
                    if (system == System::A)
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
                    const double f = Kstar * N / D;
                    const double fd = Kstar * (Nd / D - Dd * N / (D * D));
                    double Bn = B + eta * (B - f) / (fd - 1.0);
                    if (!(Bn > 0.0) || !std::isfinite(Bn))
                        Bn = f;
                    Bn = std::min(Bn, X);
                    change = std::max(change, std::abs(Bn - B) / X);
                    next[i] = Bn;
                }
                Bv = next;
                if (change < best_change)
                {
                    best_change = change;
                    stalled = 0;
                }
                else if (++stalled >= 3)
                {
                    eta = std::max(0.5 * eta, 1.0 / 64.0);
                    stalled = 0;
                }
                if (change < boundary_tolerance)
                {
                    fit();
                    return bd;
                }
            }
            throw std::runtime_error("AmericanPutAlo: boundary iteration did not converge");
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
