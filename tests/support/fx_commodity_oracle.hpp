#pragma once
/**
 * @file fx_commodity_oracle.hpp
 * @brief FX quoting conventions and Schwartz-Smith commodity prices, test
 *        oracles of WP 34 lot 12. Written from the papers, sharing no code
 *        with the library.
 *
 * FX (domestic per foreign, continuous rates r_d, r_f, time tau):
 * - Garman-Kohlhagen 1983 (kbase `garman-kohlhagen-1983-foreign-currency-
 *   option-values`) prices, written on the forward f = S e^{(r_d - r_f) tau}.
 * - The four delta types of Reiswich-Wystup 2010 (`reiswich-wystup-2010-
 *   guide-fx-options-quoting`), equations (10)-(17), and Clark 2011
 *   (`clark-2011-foreign-exchange-option-pricing`) section 3.2: spot and
 *   forward, pips and premium-adjusted (percentage).
 * - Strike from delta: in closed form for the pips deltas (Reiswich-Wystup
 *   2010 equations (18)-(19)); by bisection for the premium-adjusted ones,
 *   on the right of the call delta's maximum (their Exhibit 7, the side the
 *   market uses).
 * - Delta-neutral straddle strikes: f e^{+sigma^2 tau / 2} with pips deltas,
 *   f e^{-sigma^2 tau / 2} with premium-adjusted ones (Clark 3.5.3,
 *   Reiswich-Wystup 2010 Exhibit 6).
 * - Hagan's lognormal SABR implied vol at beta = 1, with the first-order
 *   time term, as Clark 2011 equation (3.23) writes it.
 *
 * Commodity:
 * - Schwartz-Smith 2000 (`schwartz-smith-2000-short-term-variations-long`):
 *   ln S = chi + xi; risk-neutral dchi = (-kappa chi - lambda_chi) dt +
 *   sigma_chi dW, dxi = mu*_xi dt + sigma_xi dZ, dW dZ = rho dt. Futures
 *   prices are equation (9); European options on a futures contract maturing
 *   at T and expiring at t <= T follow section 3.2.
 * - Gibson-Schwartz 1990 / Schwartz 1997 model 2 (`schwartz-1997-stochastic-
 *   behavior-commodity-prices`, equations (14)-(20)): spot S and convenience
 *   yield delta, futures price in closed form. Schwartz-Smith's Table 1 maps
 *   one model onto the other, so the two futures formulas are independent
 *   routes to the same number.
 */
#include <cmath>
#include <stdexcept>

namespace quantModeling::test_support::fxc
{
    inline double ncdf(double x)
    {
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }
    inline double npdf(double x)
    {
        return std::exp(-0.5 * x * x) / std::sqrt(2.0 * M_PI);
    }

    /// Inverse of the standard normal CDF: Acklam's rational guess, polished by
    /// three Newton steps on erfc (relative error ~1e-15 in (1e-300, 1 - 1e-16)).
    inline double ninv(double p)
    {
        if (!(p > 0.0 && p < 1.0))
            throw std::domain_error("ninv: p outside (0, 1)");
        static const double a[] = {-3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
                                   1.383577518672690e+02, -3.066479806614716e+01, 2.506628277459239e+00};
        static const double b[] = {-5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
                                   6.680131188771972e+01, -1.328068155288572e+01};
        static const double c[] = {-7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
                                   -2.549732539343734e+00, 4.374664141464968e+00, 2.938163982698783e+00};
        static const double d[] = {7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
                                   3.754408661907416e+00};
        double x;
        if (p < 0.02425)
        {
            const double q = std::sqrt(-2.0 * std::log(p));
            x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
                ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
        }
        else if (p > 1.0 - 0.02425)
        {
            const double q = std::sqrt(-2.0 * std::log(1.0 - p));
            x = -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
                ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
        }
        else
        {
            const double q = p - 0.5, r = q * q;
            x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
                (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
        }
        for (int i = 0; i < 3; ++i)
            x -= (ncdf(x) - p) / npdf(x);
        return x;
    }

    enum class DeltaType
    {
        SpotPips,
        ForwardPips,
        SpotPremiumAdjusted,
        ForwardPremiumAdjusted
    };

    /// One FX market: spot, continuous domestic and foreign rates, time.
    struct Fx
    {
        double S, rd, rf, tau;

        double df_d() const { return std::exp(-rd * tau); }
        double df_f() const { return std::exp(-rf * tau); }
        double fwd() const { return S * df_f() / df_d(); }
        double d_plus(double K, double sigma) const
        {
            return (std::log(fwd() / K) + 0.5 * sigma * sigma * tau) / (sigma * std::sqrt(tau));
        }
        double d_minus(double K, double sigma) const { return d_plus(K, sigma) - sigma * std::sqrt(tau); }

        /// Domestic price per unit of foreign notional; phi = +1 call, -1 put.
        double price(double K, double sigma, int phi) const
        {
            return phi * df_d() * (fwd() * ncdf(phi * d_plus(K, sigma)) - K * ncdf(phi * d_minus(K, sigma)));
        }

        /// Reiswich-Wystup 2010 equations (10), (12), (14), (16).
        double delta(DeltaType t, double K, double sigma, int phi) const
        {
            switch (t)
            {
                case DeltaType::SpotPips:
                    return phi * df_f() * ncdf(phi * d_plus(K, sigma));
                case DeltaType::ForwardPips:
                    return phi * ncdf(phi * d_plus(K, sigma));
                case DeltaType::SpotPremiumAdjusted:
                    return phi * df_f() * K / fwd() * ncdf(phi * d_minus(K, sigma));
                case DeltaType::ForwardPremiumAdjusted:
                    return phi * K / fwd() * ncdf(phi * d_minus(K, sigma));
            }
            return 0.0;
        }

        /// The strike whose delta of type t is `target` at volatility sigma.
        double strike_from_delta(DeltaType t, double target, double sigma, int phi) const
        {
            const double sq = sigma * std::sqrt(tau);
            const auto pips = [&](double fwd_delta)
            { return fwd() * std::exp(-phi * sq * ninv(phi * fwd_delta) + 0.5 * sigma * sigma * tau); };
            switch (t)
            {
                case DeltaType::SpotPips:
                    return pips(target / df_f());
                case DeltaType::ForwardPips:
                    return pips(target);
                default:
                    break;
            }
            // Premium-adjusted: no closed form. Delta_pa = Delta - v / S is
            // below the pips delta at the same strike (for a put too: more
            // negative), so the pips strike of the same delta bounds the root
            // from above (Reiswich-Wystup 2010, "Conversion of a premium-
            // adjusted ... to a strike"). Step left from there until the delta
            // exceeds the target: for a call that keeps the bracket on the
            // right of the delta's maximum; the put's delta is monotone.
            const DeltaType pips_type =
                t == DeltaType::SpotPremiumAdjusted ? DeltaType::SpotPips : DeltaType::ForwardPips;
            const double k_pips = strike_from_delta(pips_type, target, sigma, phi);
            const auto g = [&](double K)
            { return delta(t, K, sigma, phi) - target; };
            double hi = k_pips, lo = k_pips;
            for (int i = 0; i < 400 && g(lo) <= 0.0; ++i)
                lo *= 0.99;
            if (g(lo) * g(hi) > 0.0)
                throw std::runtime_error("strike_from_delta: no bracket");
            for (int i = 0; i < 300; ++i)
            {
                const double mid = 0.5 * (lo + hi);
                if ((g(mid) > 0.0) == (g(lo) > 0.0))
                    lo = mid;
                else
                    hi = mid;
            }
            return 0.5 * (lo + hi);
        }

        double atm_dns_pips(double sigma) const { return fwd() * std::exp(0.5 * sigma * sigma * tau); }
        double atm_dns_premium_adjusted(double sigma) const
        {
            return fwd() * std::exp(-0.5 * sigma * sigma * tau);
        }
    };

    /// Clark 2011 equation (3.23) at beta = 1: Hagan's lognormal SABR
    /// implied volatility with its first-order time term.
    inline double hagan_lognormal_vol(double F, double K, double T, double alpha, double rho, double nu)
    {
        const double z = nu / alpha * std::log(F / K);
        double z_over_chi = 1.0;
        if (std::abs(z) > 1e-12)
            z_over_chi = z / std::log((std::sqrt(1.0 - 2.0 * rho * z + z * z) + z - rho) / (1.0 - rho));
        return alpha * z_over_chi * (1.0 + (0.25 * rho * nu * alpha + (2.0 - 3.0 * rho * rho) / 24.0 * nu * nu) * T);
    }

    /// Schwartz-Smith 2000 parameters (risk-neutral drift mu_star = mu*_xi).
    struct SchwartzSmith
    {
        double kappa, sigma_chi, lambda_chi, mu_star, sigma_xi, rho;

        /// A(T) of equation (9).
        double A(double T) const
        {
            const double e1 = 1.0 - std::exp(-kappa * T), e2 = 1.0 - std::exp(-2.0 * kappa * T);
            return mu_star * T - e1 * lambda_chi / kappa +
                   0.5 * (e2 * sigma_chi * sigma_chi / (2.0 * kappa) + sigma_xi * sigma_xi * T +
                          2.0 * e1 * rho * sigma_chi * sigma_xi / kappa);
        }
        /// ln F_{T,0}, equation (9).
        double log_futures(double chi0, double xi0, double T) const
        {
            return std::exp(-kappa * T) * chi0 + xi0 + A(T);
        }
        /// sigma_X^2(t, T): variance of ln F_{T,t}, section 3.2.
        double var_log_futures(double t, double T) const
        {
            const double a = std::exp(-kappa * (T - t));
            return a * a * (1.0 - std::exp(-2.0 * kappa * t)) * sigma_chi * sigma_chi / (2.0 * kappa) +
                   sigma_xi * sigma_xi * t +
                   2.0 * a * (1.0 - std::exp(-kappa * t)) * rho * sigma_chi * sigma_xi / kappa;
        }
        /// European option expiring at t on the futures maturing at T,
        /// discounted at r: section 3.2's closed form.
        double futures_option(double chi0, double xi0, double r, double t, double T, double K, int phi) const
        {
            const double F = std::exp(log_futures(chi0, xi0, T));
            const double s = std::sqrt(var_log_futures(t, T));
            const double d = std::log(F / K) / s + 0.5 * s;
            return std::exp(-r * t) * phi * (F * ncdf(phi * d) - K * ncdf(phi * (d - s)));
        }
    };

    /// Gibson-Schwartz (Schwartz 1997 model 2): risk-neutral
    /// dS = (r - delta) S dt + s1 S dz1, ddelta = [kappa (alpha - delta) - lambda] dt + s2 dz2.
    struct GibsonSchwartz
    {
        double kappa, alpha, lambda, sigma1, sigma2, rho, r;

        /// Schwartz 1997 equations (18) and (20).
        double futures(double S, double delta, double T) const
        {
            const double ah = alpha - lambda / kappa;
            const double k = kappa, s1 = sigma1, s2 = sigma2;
            const double A = (r - ah + 0.5 * s2 * s2 / (k * k) - s1 * s2 * rho / k) * T +
                             0.25 * s2 * s2 * (1.0 - std::exp(-2.0 * k * T)) / (k * k * k) +
                             (ah * k + s1 * s2 * rho - s2 * s2 / k) * (1.0 - std::exp(-k * T)) / (k * k);
            return S * std::exp(-delta * (1.0 - std::exp(-k * T)) / k + A);
        }

        /// Schwartz-Smith Table 1: the same model in (chi, xi) form. The
        /// state maps by equations (12)-(13): chi = (delta - alpha) / kappa,
        /// xi = ln S - chi.
        SchwartzSmith as_schwartz_smith() const
        {
            const double s2k = sigma2 / kappa;
            const double sxi = std::sqrt(sigma1 * sigma1 + s2k * s2k - 2.0 * rho * sigma1 * s2k);
            // Risk-neutral drifts: chi's is -kappa chi - lambda / kappa; xi's is
            // r - alpha - sigma1^2 / 2 (Table 1: mu_xi - lambda_xi with
            // lambda_xi = mu - r - lambda / kappa, mu_xi = mu - alpha - s1^2 / 2,
            // plus lambda / kappa moved into chi's drift).
            return SchwartzSmith{kappa,
                                 s2k,
                                 lambda / kappa,
                                 r - alpha - 0.5 * sigma1 * sigma1 + lambda / kappa,
                                 sxi,
                                 (rho * sigma1 - s2k) / sxi};
        }
    };
} // namespace quantModeling::test_support::fxc
