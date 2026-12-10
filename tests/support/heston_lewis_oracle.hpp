#pragma once
/**
 * @file heston_lewis_oracle.hpp
 * @brief European options under Heston by Lewis's formula (WP 34 lot 5), an
 *        oracle written apart from the library's characteristic function and
 *        its COS, PDE and Monte Carlo engines.
 *
 * Lewis (2001), kbase `lewis-2001-simple-option-formula-general`:
 *   C = S e^{-qT} - sqrt(S K) e^{-(r+q)T/2} / pi
 *       * int_0^inf Re[e^{iuk} phi(u - i/2)] / (u^2 + 1/4) du,   k = ln(F/K),
 * with phi the characteristic function of ln(S_T / F). The "little trap" form
 * of Albrecher, Mayer, Schoutens & Tistaert (2007) keeps phi continuous in u
 * (no branch cut crossed), as Kahl & Jaeckel (2005) and Lord & Kahl (2010)
 * show. The integral runs on panels [0,1], [1,2], [2,4], ... each integrated
 * by adaptive Gauss-Kronrod (7, 15) to 1e-13 relative, until a panel adds
 * nothing (lewis_fourier.hpp). Against Lewis's 18-digit reference prices it agrees to about
 * 1e-12 (see the tests).
 */
#include "lewis_fourier.hpp"

#include <cmath>
#include <complex>

namespace quantModeling::test_support
{
    struct HestonLewisOracle
    {
        double S, r, q, T;
        double v0, kappa, theta, xi, rho;

        /// E[exp(i u ln(S_T / F))], little-trap form.
        std::complex<double> phi(std::complex<double> u) const
        {
            using C = std::complex<double>;
            const C iu = C(0.0, 1.0) * u;
            const C b = kappa - rho * xi * iu;
            const C d = std::sqrt(b * b + xi * xi * (iu + u * u));
            const C g = (b - d) / (b + d);
            const C e = std::exp(-d * T);
            const C c = kappa * theta / (xi * xi) * ((b - d) * T - 2.0 * std::log((1.0 - g * e) / (1.0 - g)));
            const C D = (b - d) / (xi * xi) * (1.0 - e) / (1.0 - g * e);
            return std::exp(c + D * v0);
        }

        double call(double K) const
        {
            return lewis_call([this](std::complex<double> u)
                              { return phi(u); }, S, K, r, q, T);
        }

        double put(double K) const { return call(K) - S * std::exp(-q * T) + K * std::exp(-r * T); }
    };
} // namespace quantModeling::test_support
