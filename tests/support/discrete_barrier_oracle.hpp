#pragma once
// Test oracle for single barrier options monitored on m equally spaced dates
// t_k = k T / m, k = 1..m, under Black-Scholes with a dividend yield (WP 34,
// decision D4). Independent of every engine of the library: it carries the
// law of x = ln(S_t / S_0) from date to date (support/gaussian_walk.hpp),
// kills what is on or beyond the barrier on each date, and integrates the
// payoff against what is left.
//
// - The grid has a node on the barrier and one on x = 0 (h = |b| / n). The
//   barrier node's hat straddles the barrier: half its mass is alive.
// - The payoff is integrated against the piecewise-linear density of the
//   masses, a Gauss-Legendre rule on each half-hat split at the strike, so
//   that its kink does not spoil the O(h^2) error.
// - Two resolutions and Richardson. testBarrierLookbackLiterature.cpp checks
//   it against Fusai, Abrahams & Sgarra (2006), whose Wiener-Hopf prices
//   carry ten digits, and against Broadie, Glasserman & Kou (1997).
//
// Knock-ins follow from in + out = vanilla + rebate * DF (the out option pays
// the rebate when knocked out, the in option when never knocked in; both at T).

#include "gaussian_walk.hpp"

#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    struct DiscreteBarrierOracle
    {
        double S, r, q, sigma, T;
        int m;               ///< monitoring dates
        int resolution = 40; ///< grid steps per date deviation sigma sqrt(T / m) (and twice that)

        static double Phi(double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); }

        double vanilla(bool call, double K) const
        {
            const double sd = sigma * std::sqrt(T);
            const double d1 = (std::log(S / K) + (r - q) * T) / sd + 0.5 * sd;
            const double c = S * std::exp(-q * T) * Phi(d1) - K * std::exp(-r * T) * Phi(d1 - sd);
            return call ? c : c - S * std::exp(-q * T) + K * std::exp(-r * T);
        }

        /// Knock-out call or put, barrier H below the spot (down) or above
        /// it (up), rebate paid at T when knocked out.
        double knock_out(bool call, double K, double H, double rebate = 0.0) const
        {
            return richardson2(knock_out_at(call, K, H, rebate, resolution, 1),
                               knock_out_at(call, K, H, rebate, resolution, 2));
        }

        double knock_in(bool call, double K, double H, double rebate = 0.0) const
        {
            return vanilla(call, K) + rebate * std::exp(-r * T) - knock_out(call, K, H, rebate);
        }

        /// One grid, without extrapolation (the tests measure the O(h^2)
        /// behaviour on it): about n_per_dev steps per date deviation, the
        /// barrier on a node, then the step divided by `refine` exactly, so
        /// that Richardson sees h and h / 2.
        double knock_out_at(bool call, double K, double H, double rebate, int n_per_dev, int refine = 1) const
        {
            if (!(S > 0 && K > 0 && H > 0 && T > 0 && sigma > 0 && m >= 1 && H != S))
                throw std::invalid_argument("DiscreteBarrierOracle: bad inputs");
            const bool up = H > S;
            // Work in y = +-x so that the barrier is below: y > b alive.
            const double sgn = up ? -1.0 : 1.0;
            const double dt = T / m, s = sigma * std::sqrt(dt);
            const double mu = sgn * (r - q - 0.5 * sigma * sigma) * dt;
            const double b = sgn * std::log(H / S); // < 0
            const int nb = refine * std::max(1, static_cast<int>(std::ceil(-b / (s / n_per_dev))));
            const double h = -b / nb;
            const double top = std::abs(mu) * m + 12.0 * s * std::sqrt(static_cast<double>(m)) + 12.0 * s;
            const int nodes = nb + static_cast<int>(std::ceil(top / h)) + 2;
            if (nodes > 400000)
                throw std::invalid_argument("DiscreteBarrierOracle: barrier too far for the grid");

            std::vector<double> p(nodes, 0.0), next;
            p[nb] = 1.0; // y = 0
            const GaussianStep step(mu, s, h);
            for (int k = 0; k < m; ++k)
            {
                step.apply(p, next);
                next[0] *= 0.5; // the barrier node: half its hat is alive
                p.swap(next);
            }

            // The payoff in y: S e^{sgn y}.
            auto payoff = [&](double y)
            {
                const double spot = S * std::exp(sgn * y);
                return call ? std::max(spot - K, 0.0) : std::max(K - spot, 0.0);
            };
            const double ky = sgn * std::log(K / S); // the kink
            // 8-point Gauss-Legendre on [0, 1].
            static constexpr std::array<double, 8> gx = {0.0198550717512319, 0.1016667612931866, 0.2372337950418355,
                                                         0.4082826787521751, 0.5917173212478249, 0.7627662049581645,
                                                         0.8983332387068134, 0.9801449282487681};
            static constexpr std::array<double, 8> gw = {0.0506142681451881, 0.1111905172266872, 0.1568533229389436,
                                                         0.1813418916891810, 0.1813418916891810, 0.1568533229389436,
                                                         0.1111905172266872, 0.0506142681451881};
            // int_a^c hat(y) payoff(y) dy, hat linear on [a, c] from ha to hc.
            auto piece = [&](double a, double c, double ha, double hc)
            {
                double sum = 0.0;
                auto seg = [&](double u0, double u1)
                {
                    for (int i = 0; i < 8; ++i)
                    {
                        const double y = u0 + (u1 - u0) * gx[i];
                        const double hat = ha + (hc - ha) * (y - a) / (c - a);
                        sum += gw[i] * (u1 - u0) * hat * payoff(y);
                    }
                };
                if (ky > a && ky < c)
                {
                    seg(a, ky);
                    seg(ky, c);
                }
                else
                    seg(a, c);
                return sum;
            };

            double alive = 0.0, value = 0.0;
            for (int j = 0; j < nodes; ++j)
            {
                if (p[j] == 0.0)
                    continue;
                alive += p[j];
                const double y = b + j * h;
                // The density p_j / h on the hat; the barrier node's alive
                // half is its right half, which holds the whole alive mass.
                const double integral = j == 0 ? 2.0 * piece(y, y + h, 1.0, 0.0)
                                               : piece(y - h, y, 0.0, 1.0) + piece(y, y + h, 1.0, 0.0);
                value += p[j] / h * integral;
            }
            return std::exp(-r * T) * (value + rebate * (1.0 - alive));
        }
    };
} // namespace quantModeling::test_support
