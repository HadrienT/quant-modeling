#pragma once
/**
 * @file xva_oracle.hpp
 * @brief Continuous-time xVA integrals and exposure closed forms, test
 *        oracles of WP 34 lot 14.
 *
 * - `integrate`: composite Gauss-Legendre (16 nodes a panel) in long double,
 *   for the smooth integrands of the adjustments: the reference the
 *   library's discrete sums (right endpoints, order one) converge to.
 * - `burgard_kjaer_u`: Burgard and Kjaer 2011's eq. (50), the adjustment U
 *   of a derivative whose close-out is its risk-free value (M = V), with
 *   constant intensities and funding spread
 *   (kbase `burgard-kjaer-2011-pde-funding`, section 5):
 *
 *     U = -(1 - R_B) λ_B ∫ D_{r+λB+λC}(0, u) E[V⁻(u)] du
 *         -(1 - R_C) λ_C ∫ D_{r+λB+λC}(0, u) E[V⁺(u)] du
 *         - s_F ∫ D_{r+λB+λC}(0, u) E[V⁺(u)] du,
 *
 *   V⁺ = max(V, 0), V⁻ = min(V, 0). With deterministic r,
 *   D_{r+λB+λC}(0, u) E[V±(u)] = e^{-(λB+λC)u} × (discounted EE or ENE).
 * - `black_call`, `black_put`: undiscounted Black on a lognormal of mean F
 *   and total variance w (own copies: an oracle does not borrow the
 *   library's).
 * - `fx_forward_variance`: the variance accumulated over [0, t] by
 *   ln F(·, T), the forward exchange rate to T of two Hull-White currencies
 *   and a lognormal spot, from the model's stated dynamics (Brigo and
 *   Mercurio 2006 §14.3, Amin and Jarrow 1991):
 *
 *     dF/F = σ_S dW_S − σ_f G_f(u, T) dW_f + σ_d G_d(u, T) dW_d,
 *     G(u, T) = (1 − e^{−a(T−u)}) / a,
 *
 *   integrated by `integrate`. F(·, T) is a martingale under the domestic
 *   T-forward measure, so the discounted EE of a forward bought at K for
 *   delivery T is N P_d(0, T) Black(F(0, T), K, w(t)), the analogue for an
 *   FX forward of the swaption strip of a swap (Sorensen and Bollier 1994,
 *   Brigo and Masetti 2005 section 5).
 */
#include <array>
#include <cmath>
#include <functional>

namespace quantModeling::test_support::xva
{
    /// The positive nodes and their weights of the 16-point Gauss-Legendre
    /// rule on [-1, 1], by Newton's method on P_16 in long double.
    struct GaussLegendre16
    {
        std::array<long double, 8> x{}, w{};
        GaussLegendre16()
        {
            constexpr int n = 16;
            const long double pi = std::acos(-1.0L);
            for (int i = 0; i < n / 2; ++i)
            {
                // Descending roots: start from Tricomi's estimate.
                long double z = std::cos(pi * (i + 0.75L) / (n + 0.5L)), dp = 0.0L;
                for (int it = 0; it < 100; ++it)
                {
                    long double p0 = 1.0L, p1 = z;
                    for (int k = 2; k <= n; ++k)
                    {
                        const long double p2 = ((2 * k - 1) * z * p1 - (k - 1) * p0) / k;
                        p0 = p1;
                        p1 = p2;
                    }
                    dp = n * (z * p1 - p0) / (z * z - 1.0L);
                    const long double step = p1 / dp;
                    z -= step;
                    if (std::abs(step) < 1e-19L)
                        break;
                }
                x[i] = z;
                w[i] = 2.0L / ((1.0L - z * z) * dp * dp);
            }
        }
    };

    /// ∫_a^b f by composite 16-point Gauss-Legendre on `panels` panels, in
    /// long double.
    inline double integrate(const std::function<long double(long double)> &f, long double a,
                            long double b, int panels = 64)
    {
        static const GaussLegendre16 rule;
        const auto &x = rule.x;
        const auto &w = rule.w;
        const long double h = (b - a) / panels;
        long double sum = 0.0L;
        for (int p = 0; p < panels; ++p)
        {
            const long double mid = a + (p + 0.5L) * h, half = 0.5L * h;
            for (std::size_t k = 0; k < x.size(); ++k)
                sum += w[k] * half * (f(mid - half * x[k]) + f(mid + half * x[k]));
        }
        return static_cast<double>(sum);
    }

    inline long double ncdf(long double z)
    {
        return 0.5L * std::erfc(-z / std::sqrt(2.0L));
    }

    /// E[(X - K)^+] for X lognormal with mean F and Var(ln X) = w.
    inline long double black_call(long double F, long double K, long double w)
    {
        if (w <= 0.0L)
            return F > K ? F - K : 0.0L;
        const long double s = std::sqrt(w);
        const long double d1 = (std::log(F / K) + 0.5L * w) / s;
        return F * ncdf(d1) - K * ncdf(d1 - s);
    }

    inline long double black_put(long double F, long double K, long double w)
    {
        return black_call(F, K, w) - (F - K);
    }

    /// The two parties and the funding spread of Burgard-Kjaer section 5.
    struct BurgardKjaerParties
    {
        double lambda_b = 0.0; ///< the bank (the "seller" B)
        double recovery_b = 0.4;
        double lambda_c = 0.0; ///< the counterparty C
        double recovery_c = 0.4;
        double funding_spread = 0.0; ///< s_F = r_F - r
    };

    /// Burgard-Kjaer eq. (50) on [0, T], given the discounted EE and ENE.
    inline double burgard_kjaer_u(const std::function<long double(long double)> &discounted_ee,
                                  const std::function<long double(long double)> &discounted_ene,
                                  const BurgardKjaerParties &p, double T, int panels = 64)
    {
        const long double lambda = static_cast<long double>(p.lambda_b) + p.lambda_c;
        const auto integrand = [&](long double u)
        {
            const long double survival = std::exp(-lambda * u);
            return survival * (-(1.0L - p.recovery_b) * p.lambda_b * discounted_ene(u) -
                               ((1.0L - p.recovery_c) * p.lambda_c + p.funding_spread) * discounted_ee(u));
        };
        return integrate(integrand, 0.0L, T, panels);
    }

    /// ∫_0^T e^{-λ u} du, with its λ -> 0 limit.
    inline long double survival_integral(long double lambda, long double T)
    {
        return std::abs(lambda * T) < 1e-12L ? T : -std::expm1(-lambda * T) / lambda;
    }

    /// One Hull-White currency, as the variance of a forward sees it.
    struct HullWhiteRate
    {
        double a;
        double sigma;
        long double G(long double u, long double T) const
        {
            return -std::expm1(-a * (T - u)) / a;
        }
    };

    /// Var(ln F(t, T) / F(0, T)) for the two-currency Hull-White model.
    inline double fx_forward_variance(double t, double T, const HullWhiteRate &domestic,
                                      const HullWhiteRate &foreign, double fx_vol,
                                      double rho_domestic_foreign, double rho_domestic_fx,
                                      double rho_foreign_fx)
    {
        const auto rate = [&](long double u)
        {
            // The volatility vector (σ_S, −σ_f G_f, σ_d G_d) on (W_S, W_f, W_d).
            const long double s = fx_vol;
            const long double f = -foreign.sigma * foreign.G(u, T);
            const long double d = domestic.sigma * domestic.G(u, T);
            return s * s + f * f + d * d + 2.0L * rho_foreign_fx * s * f + 2.0L * rho_domestic_fx * s * d +
                   2.0L * rho_domestic_foreign * f * d;
        };
        return integrate(rate, 0.0L, t, 32);
    }
} // namespace quantModeling::test_support::xva
