#pragma once
/**
 * @file asian_vecer_oracle.hpp
 * @brief Arithmetic Asian options under Black-Scholes by Vecer's
 *        one-dimensional PDE (WP 34 lot 4), an oracle written apart from the
 *        library's Asian engines.
 *
 * Vecer (2001, 2002): the strategy holding
 *   Delta_t = sum_{t_i > t} w_i e^{-r(T - t_i)} e^{-delta(t_i - t)}
 * shares (dividends reinvested) and cash replicates A - K at T. In units of
 * the dividend-reinvested share, its value Z_t follows
 *   dZ = sigma (qt(t) - Z) dW*,   qt(t) = sum_{t_i > t} w_i e^{-r(T - t_i)} e^{-delta t_i},
 * and the price is S0 u(0, Z0), Z0 = qt(0) - e^{-rT} K / S0, where
 *   u_t + 1/2 sigma^2 (qt(t) - z)^2 u_zz = 0,   u(T, z) = z+ (call) or z- (put).
 * Above z = qt(t) the cash leg is positive whatever happens, so u = z (call)
 * or 0 (put) there; far below, u = 0 (call) or -z (put). The continuous
 * average is the limit qt(t) = e^{-rT} / T int_t^T e^{(r - delta)s} ds.
 *
 * Numerics: Crank-Nicolson on a uniform grid with 0 and the lower end on
 * nodes, Rannacher start (two implicit half steps), time steps aligned on
 * the fixing dates (qt is piecewise constant between them), cubic
 * interpolation at Z0 and Richardson on two grids whose space step halves
 * exactly. Against Linetsky (2004, ten decimals) it agrees to 1e-8, against
 * Cerny-Kyriakou (2011, seven decimals) to their rounding.
 */
#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    struct AsianVecerOracle
    {
        double S, r, q, sigma, T;
        int cells_per_dev = 200;   ///< space nodes per sigma sqrt(T) of z
        int steps_per_year = 8000; ///< time steps, at least 8 between two fixings
        double lower_devs = 8.0;   ///< the grid reaches -lower_devs sigma sqrt(T), capped

        /// Continuously averaged price over [0, T].
        double continuous(bool call, double K) const
        {
            const double a = r - q;
            const auto qt = [this, a](double t)
            {
                if (std::abs(a) < 1e-14)
                    return std::exp(-r * T) * (T - t) / T;
                return std::exp(-r * T) * (std::exp(a * T) - std::exp(a * t)) / (a * T);
            };
            return solve(call, K, qt, {0.0, T});
        }

        /// Equal weights on `times` (0 <= t_i <= T); a fixing at 0 is the spot.
        double discrete(bool call, double K, const std::vector<double> &times) const
        {
            const double w = 1.0 / static_cast<double>(times.size());
            double known = 0.0;
            std::vector<double> knots{0.0};
            for (double t : times)
            {
                if (t < 0.0 || t > T + 1e-12)
                    throw std::invalid_argument("AsianVecerOracle: fixing outside [0, T]");
                if (t <= 0.0)
                    known += w * S;
                else
                    knots.push_back(t);
            }
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
            if (knots.back() < T)
                knots.push_back(T);
            const auto qt = [this, w, times](double t)
            {
                double s = 0.0;
                for (double ti : times)
                    if (ti > t)
                        s += w * std::exp(-r * (T - ti)) * std::exp(-q * ti);
                return s;
            };
            return solve(call, K - known, qt, knots);
        }

        /// One grid; refine = 2 halves its space step exactly.
        double solve_at(bool call, double K, const std::function<double(double)> &qt,
                        const std::vector<double> &knots, int refine) const
        {
            const double dev = sigma * std::sqrt(T);
            const double q0 = qt(0.0);
            const double z0 = q0 - std::exp(-r * T) * K / S;
            if (z0 >= q0) // the cash leg is already non-negative: a forward
                return call ? S * z0 : 0.0;
            const double lower = std::clamp(lower_devs * dev, 0.5, 3.0);
            const int base = static_cast<int>(std::ceil(lower / (dev / cells_per_dev)));
            const int nneg = base * refine;
            const double h = lower / nneg;
            const int npos = static_cast<int>(std::ceil(q0 / h));
            const int n = nneg + npos;
            std::vector<double> z(n + 1), u(n + 1);
            for (int i = 0; i <= n; ++i)
            {
                z[i] = (i - nneg) * h;
                u[i] = call ? std::max(z[i], 0.0) : std::max(-z[i], 0.0);
            }

            std::vector<double> a(n + 1), lo(n + 1), di(n + 1), up(n + 1), rhs(n + 1), c(n + 1);
            bool first = true;
            for (std::size_t k = knots.size() - 1; k > 0; --k)
            {
                const double t0 = knots[k - 1], t1 = knots[k];
                const int m = std::max(8, static_cast<int>(std::ceil((t1 - t0) * steps_per_year)));
                const double dt = (t1 - t0) / m;
                const double top_call = z[n], bottom_put = -z[0];
                for (int s = m - 1; s >= 0; --s)
                {
                    // qt at the step's middle: constant between two fixings,
                    // varying with t for the continuous average.
                    const double qq = qt(t0 + (s + 0.5) * dt);
                    for (int i = 0; i <= n; ++i)
                        a[i] = 0.5 * sigma * sigma * (qq - z[i]) * (qq - z[i]) / (h * h);
                    const int sub = first ? 2 : 1;
                    const double theta = first ? 1.0 : 0.5;
                    const double d = dt / sub;
                    for (int j = 0; j < sub; ++j)
                    {
                        for (int i = 1; i < n; ++i)
                        {
                            lo[i] = -theta * d * a[i];
                            up[i] = -theta * d * a[i];
                            di[i] = 1.0 + 2.0 * theta * d * a[i];
                            rhs[i] = u[i] + (1.0 - theta) * d * a[i] * (u[i + 1] - 2.0 * u[i] + u[i - 1]);
                        }
                        // Dirichlet ends: u = 0 / -z below, z / 0 above.
                        rhs[0] = call ? 0.0 : bottom_put;
                        rhs[n] = call ? top_call : 0.0;
                        di[0] = di[n] = 1.0;
                        up[0] = lo[n] = 0.0;
                        // Thomas.
                        c[0] = up[0] / di[0];
                        rhs[0] /= di[0];
                        for (int i = 1; i <= n; ++i)
                        {
                            const double den = di[i] - lo[i] * c[i - 1];
                            c[i] = (i < n ? up[i] : 0.0) / den;
                            rhs[i] = (rhs[i] - lo[i] * rhs[i - 1]) / den;
                        }
                        u[n] = rhs[n];
                        for (int i = n - 1; i >= 0; --i)
                            u[i] = rhs[i] - c[i] * u[i + 1];
                    }
                    first = false;
                }
            }
            // Cubic Lagrange interpolation on the four nodes around z0.
            const int j = std::clamp(static_cast<int>(std::floor((z0 - z[0]) / h)) - 1, 0, n - 3);
            double v = 0.0;
            for (int i = j; i < j + 4; ++i)
            {
                double l = 1.0;
                for (int k = j; k < j + 4; ++k)
                    if (k != i)
                        l *= (z0 - z[k]) / (z[i] - z[k]);
                v += l * u[i];
            }
            return S * v;
        }

      private:
        double solve(bool call, double K, const std::function<double(double)> &qt,
                     const std::vector<double> &knots) const
        {
            const double coarse = solve_at(call, K, qt, knots, 1);
            const double fine = solve_at(call, K, qt, knots, 2);
            return (4.0 * fine - coarse) / 3.0;
        }
    };
} // namespace quantModeling::test_support
