#pragma once
// Test oracles for lookback options under Black-Scholes with a dividend yield
// (WP 34, decision D4), written from the papers for the tests only.
//
// Continuous monitoring, closed forms, with an extremum already observed
// (`extremum`: the running minimum for a floating call, the maximum for a
// floating put; S itself at inception):
// - floating strike: Goldman, Sosin & Gatto (1979), kbase
//   `goldman-et-al-1979-path-dependent-options-buy`, in the form of
//   Conze & Viswanathan (1991) eqs. (13)-(14) with a carry b = r - q;
// - fixed strike: by the identities
//     max(M_T, K) - K = max(M_T, K) - S_T + S_T - K,
//     K - min(m_T, K) = S_T - min(m_T, K) - S_T + K,
//   a call on the maximum is a floating put whose extremum is max(M, K),
//   plus S e^{-qT} - K e^{-rT}; a put on the minimum is a floating call
//   whose extremum is min(m, K), minus S e^{-qT} - K e^{-rT}
//   (Conze & Viswanathan 1991, Table II, checks them).
//
// Discrete monitoring on m equally spaced dates t_k = k T / m plus S at 0:
// - with Z_k the log-returns under the share measure (mean
//   (b + sigma^2 / 2) dt), the drawdown D_k = ln(max_{j<=k} S_j / S_k) and
//   the run-up U_k = ln(S_k / min_{j<=k} S_j) are Lindley recursions,
//     D_{k+1} = max(D_k - Z, 0),   U_{k+1} = max(U_k + Z, 0),
//   started at ln(extremum / S) and ln(S / extremum), and
//     floating put  = S e^{-qT} E[e^{D_m} - 1],
//     floating call = S e^{-qT} E[1 - e^{-U_m}];
// - their laws are carried on a grid with a node at 0 and one at the start
//   (support/gaussian_walk.hpp), two resolutions and Richardson;
// - fixed strikes by the identities above, which hold date by date.
// testBarrierLookbackLiterature.cpp checks them against Broadie, Glasserman &
// Kou (1999), Tables 2-4.

#include "gaussian_walk.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    struct LookbackOracle
    {
        double S, r, q, sigma, T;
        int resolution = 40; ///< grid steps per date deviation (and twice that)

        static double Phi(double x) { return 0.5 * std::erfc(-x / std::sqrt(2.0)); }

        // ── Continuous monitoring ───────────────────────────────────────

        /// Floating strike: a call pays S_T - min, a put max - S_T.
        double floating_continuous(bool call, double extremum) const
        {
            const double b = r - q, v2 = sigma * sigma, sd = sigma * std::sqrt(T);
            if (std::abs(b) < 1e-9)
                throw std::invalid_argument("LookbackOracle: the closed form needs r != q");
            const double a1 = (std::log(S / extremum) + (b + 0.5 * v2) * T) / sd;
            const double a2 = a1 - sd;
            const double carry = S * std::exp(-q * T), df = std::exp(-r * T);
            const double ratio = std::pow(S / extremum, -2.0 * b / v2);
            const double shift = 2.0 * b * std::sqrt(T) / sigma;
            if (call)
                return carry * Phi(a1) - extremum * df * Phi(a2) +
                       S * df * v2 / (2.0 * b) * (ratio * Phi(-a1 + shift) - std::exp(b * T) * Phi(-a1));
            return extremum * df * Phi(-a2) - carry * Phi(-a1) +
                   S * df * v2 / (2.0 * b) * (-ratio * Phi(a1 - shift) + std::exp(b * T) * Phi(a1));
        }

        /// Fixed strike: a call pays max(M_T - K, 0), a put max(K - m_T, 0);
        /// `extremum` is the maximum (call) or minimum (put) so far.
        double fixed_continuous(bool call, double K, double extremum) const
        {
            return call ? floating_continuous(false, std::max(extremum, K)) + forward_gap(K)
                        : floating_continuous(true, std::min(extremum, K)) - forward_gap(K);
        }

        // ── Discrete monitoring ─────────────────────────────────────────

        double floating_discrete(bool call, double extremum, int m) const
        {
            return richardson2(floating_discrete_at(call, extremum, m, resolution, 1),
                               floating_discrete_at(call, extremum, m, resolution, 2));
        }

        double fixed_discrete(bool call, double K, double extremum, int m) const
        {
            return call ? floating_discrete(false, std::max(extremum, K), m) + forward_gap(K)
                        : floating_discrete(true, std::min(extremum, K), m) - forward_gap(K);
        }

        /// One grid: about n_per_dev steps per date deviation, the start on a
        /// node, then the step divided by `refine` exactly.
        double floating_discrete_at(bool call, double extremum, int m, int n_per_dev, int refine = 1) const
        {
            if (!(S > 0 && extremum > 0 && T > 0 && sigma > 0 && m >= 1))
                throw std::invalid_argument("LookbackOracle: bad inputs");
            if (call ? extremum > S : extremum < S)
                throw std::invalid_argument("LookbackOracle: the extremum is on the wrong side of the spot");
            const double dt = T / m, s = sigma * std::sqrt(dt);
            const double z_mean = (r - q + 0.5 * sigma * sigma) * dt; // share measure
            const double mu = call ? z_mean : -z_mean;                // U steps by +Z, D by -Z
            const double y0 = std::abs(std::log(extremum / S));
            double h = s / n_per_dev;
            int n0 = 0;
            if (y0 > 0.0)
            {
                n0 = static_cast<int>(std::ceil(y0 / h));
                h = y0 / n0;
            }
            h /= refine;
            n0 *= refine;
            const double top = y0 + std::max(mu, 0.0) * m + 12.0 * s * std::sqrt(static_cast<double>(m)) + 12.0 * s;
            const int nodes = static_cast<int>(std::ceil(top / h)) + 2;
            if (nodes > 400000)
                throw std::invalid_argument("LookbackOracle: grid too large");

            std::vector<double> p(nodes, 0.0), next;
            p[n0] = 1.0;
            const GaussianStep step(mu, s, h);
            for (int k = 0; k < m; ++k)
            {
                step.apply(p, next);
                // Everything that lands at or below 0 is reflected to 0.
                double rest = 0.0;
                for (int j = 1; j < nodes; ++j)
                    rest += next[j];
                next[0] = 1.0 - rest;
                p.swap(next);
            }
            double e = 0.0;
            for (int j = 0; j < nodes; ++j)
                e += p[j] * (call ? 1.0 - std::exp(-j * h) : std::exp(j * h) - 1.0);
            return S * std::exp(-q * T) * e;
        }

      private:
        double forward_gap(double K) const { return S * std::exp(-q * T) - K * std::exp(-r * T); }
    };
} // namespace quantModeling::test_support
