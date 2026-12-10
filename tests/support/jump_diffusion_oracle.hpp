#pragma once
/**
 * @file jump_diffusion_oracle.hpp
 * @brief European options under Merton, Kou and Bates jump diffusions (WP 34
 *        lot 6), oracles written from the papers apart from the library's
 *        simulation models.
 *
 * Every model is risk neutral with the compensated drift the library uses,
 *   dS/S = (r - q - lambda k) dt + sigma dW + (Y - 1) dN,   k = E[Y - 1],
 * and ln Y the log-jump.
 *
 * - Merton (1976), kbase `merton-1976-option-pricing-when-underlying`: ln Y ~
 *   N(mu, delta^2). Two routes. The Poisson series conditions on the number of
 *   jumps: each term is a Black-Scholes price at sigma_n^2 = sigma^2 +
 *   n delta^2 / T and r_n = r - lambda k + n ln(1 + k) / T, weighted by the
 *   Poisson probabilities of lambda' T, lambda' = lambda (1 + k) (Glasserman
 *   2003 §3.5.1; Hull 11e §27.1). Lewis's Fourier integral is the second.
 * - Kou (2002), kbase `kou-2002-jump-diffusion-model-option`: ln Y has the
 *   asymmetric double-exponential density p eta1 e^{-eta1 y} (y >= 0),
 *   (1 - p) eta2 e^{eta2 y} (y < 0); k = p eta1/(eta1 - 1) + (1 - p)
 *   eta2/(eta2 + 1) - 1. Priced by Lewis's integral.
 * - Bates (1996), kbase `bates-1996-jumps-stochastic-volatility-exchange`:
 *   Heston's variance and Merton's jumps, independent, so the characteristic
 *   function is Heston's times the jump part.
 */
#include "heston_lewis_oracle.hpp"
#include "lewis_fourier.hpp"

#include <cmath>
#include <complex>

namespace quantModeling::test_support
{
    namespace jump_detail
    {
        inline double ncdf(double x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }
        inline double npdf(double x)
        {
            return std::exp(-0.5 * x * x) / std::sqrt(2.0 * M_PI);
        }

        /// Black-Scholes price, delta and gamma of a call or put.
        struct Bs
        {
            double price, delta, gamma;
        };
        inline Bs black_scholes(bool call, double S, double K, double r, double q, double vol, double T)
        {
            const double sd = vol * std::sqrt(T);
            const double d1 = (std::log(S / K) + (r - q + 0.5 * vol * vol) * T) / sd, d2 = d1 - sd;
            const double dq = std::exp(-q * T), dr = std::exp(-r * T);
            const double gamma = dq * npdf(d1) / (S * sd);
            if (call)
                return {S * dq * ncdf(d1) - K * dr * ncdf(d2), dq * ncdf(d1), gamma};
            return {K * dr * ncdf(-d2) - S * dq * ncdf(-d1), -dq * ncdf(-d1), gamma};
        }

        /// The jump part of E[exp(i u ln(S_T / F))]: exp(T lambda (E[Y^{iu}] - 1 - i u k)).
        inline std::complex<double> jump_phi(std::complex<double> u, double T, double lambda,
                                             std::complex<double> mgf_iu, double k)
        {
            const std::complex<double> iu(-u.imag(), u.real());
            return std::exp(T * lambda * (mgf_iu - 1.0 - iu * k));
        }
    } // namespace jump_detail

    struct MertonOracle
    {
        double S, r, q, T;
        double sigma, lambda, mu, delta; ///< ln Y ~ N(mu, delta^2)

        double k() const { return std::exp(mu + 0.5 * delta * delta) - 1.0; }

        /// Price, delta and gamma by the Poisson series (terms until they stop counting).
        jump_detail::Bs series(bool call, double K) const
        {
            const double kk = k(), lt = lambda * (1.0 + kk) * T;
            jump_detail::Bs out{0.0, 0.0, 0.0};
            double w = std::exp(-lt);
            for (int n = 0; n < 400; ++n)
            {
                const double vol = std::sqrt(sigma * sigma + n * delta * delta / T);
                const double rn = r - lambda * kk + n * std::log1p(kk) / T;
                const auto b = jump_detail::black_scholes(call, S, K, rn, q, vol, T);
                out.price += w * b.price;
                out.delta += w * b.delta;
                out.gamma += w * b.gamma;
                w *= lt / (n + 1.0);
                if (n > lt && w < 1e-18)
                    break;
            }
            return out;
        }
        double call(double K) const { return series(true, K).price; }
        double put(double K) const { return series(false, K).price; }

        /// e^{-rT} P(S_T < K): conditional on n jumps ln S_T is Gaussian.
        double digital_put(double K) const
        {
            const double kk = k(), lt = lambda * T;
            double w = std::exp(-lt), out = 0.0;
            for (int n = 0; n < 400; ++n)
            {
                const double m = std::log(S) + (r - q - lambda * kk - 0.5 * sigma * sigma) * T + n * mu;
                const double s = std::sqrt(sigma * sigma * T + n * delta * delta);
                out += w * jump_detail::ncdf((std::log(K) - m) / s);
                w *= lt / (n + 1.0);
                if (n > lt && w < 1e-18)
                    break;
            }
            return std::exp(-r * T) * out;
        }

        std::complex<double> phi(std::complex<double> u) const
        {
            const std::complex<double> iu(-u.imag(), u.real());
            const std::complex<double> diffusion = std::exp(-0.5 * sigma * sigma * T * (iu + u * u));
            const std::complex<double> mgf = std::exp(iu * mu - 0.5 * delta * delta * u * u);
            return diffusion * jump_detail::jump_phi(u, T, lambda, mgf, k());
        }
        double call_fourier(double K) const
        {
            return lewis_call([this](std::complex<double> u)
                              { return phi(u); }, S, K, r, q, T);
        }
    };

    struct KouOracle
    {
        double S, r, q, T;
        double sigma, lambda, p, eta1, eta2;

        double k() const { return p * eta1 / (eta1 - 1.0) + (1.0 - p) * eta2 / (eta2 + 1.0) - 1.0; }

        std::complex<double> phi(std::complex<double> u) const
        {
            const std::complex<double> iu(-u.imag(), u.real());
            const std::complex<double> diffusion = std::exp(-0.5 * sigma * sigma * T * (iu + u * u));
            const std::complex<double> mgf = p * eta1 / (eta1 - iu) + (1.0 - p) * eta2 / (eta2 + iu);
            return diffusion * jump_detail::jump_phi(u, T, lambda, mgf, k());
        }
        double call(double K) const
        {
            return lewis_call([this](std::complex<double> u)
                              { return phi(u); }, S, K, r, q, T);
        }
        double put(double K) const { return call(K) - S * std::exp(-q * T) + K * std::exp(-r * T); }
    };

    struct BatesOracle
    {
        HestonLewisOracle heston; ///< S, r, q, T and the variance process
        double lambda, mu, delta; ///< Merton's jumps

        std::complex<double> phi(std::complex<double> u) const
        {
            const std::complex<double> iu(-u.imag(), u.real());
            const double kk = std::exp(mu + 0.5 * delta * delta) - 1.0;
            const std::complex<double> mgf = std::exp(iu * mu - 0.5 * delta * delta * u * u);
            return heston.phi(u) * jump_detail::jump_phi(u, heston.T, lambda, mgf, kk);
        }
        double call(double K) const
        {
            return lewis_call([this](std::complex<double> u)
                              { return phi(u); }, heston.S, K, heston.r, heston.q,
                              heston.T);
        }
        double put(double K) const
        {
            return call(K) - heston.S * std::exp(-heston.q * heston.T) + K * std::exp(-heston.r * heston.T);
        }
    };
} // namespace quantModeling::test_support
