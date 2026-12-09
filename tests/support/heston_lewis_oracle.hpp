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
 * by adaptive Gauss-Kronrod (7, 15) to 1e-15 relative, until a panel adds
 * nothing. Against Lewis's 18-digit reference prices it agrees to about
 * 1e-12 (see the tests).
 */
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>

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
            const double k = std::log(S / K) + (r - q) * T;
            const auto f = [&](double u)
            {
                const std::complex<double> w =
                    std::exp(std::complex<double>(0.0, u * k)) * phi(std::complex<double>(u, -0.5));
                return w.real() / (u * u + 0.25);
            };
            double integral = integrate(f, 0.0, 1.0);
            for (double a = 1.0; a < 1e6; a *= 2.0)
            {
                const double piece = integrate(f, a, 2.0 * a);
                integral += piece;
                if (std::abs(piece) < 1e-17 * std::abs(integral))
                    break;
            }
            return S * std::exp(-q * T) - std::sqrt(S * K) * std::exp(-0.5 * (r + q) * T) / M_PI * integral;
        }

        double put(double K) const { return call(K) - S * std::exp(-q * T) + K * std::exp(-r * T); }

      private:
        static double integrate(const std::function<double(double)> &f, double a, double b, int depth = 0)
        {
            // Gauss-Kronrod (7, 15) nodes and weights on [-1, 1].
            static const double xk[8] = {0.991455371120812639, 0.949107912342758525, 0.864864423359769073,
                                         0.741531185599394440, 0.586087235467691130, 0.405845151377397167,
                                         0.207784955007898468, 0.000000000000000000};
            static const double wk[8] = {0.022935322010529225, 0.063092092629978553, 0.104790010322250184,
                                         0.140653259715525919, 0.169004726639267903, 0.190350578064785410,
                                         0.204432940075298892, 0.209482141084727828};
            static const double wg[4] = {0.129484966168869693, 0.279705391489276668, 0.381830050505118945,
                                         0.417959183673469388};
            const double c = 0.5 * (a + b), h = 0.5 * (b - a);
            double kronrod = wk[7] * f(c), gauss = wg[3] * f(c);
            for (int i = 0; i < 7; ++i)
            {
                const double s = f(c - h * xk[i]) + f(c + h * xk[i]);
                kronrod += wk[i] * s;
                if (i % 2 == 1)
                    gauss += wg[i / 2] * s;
            }
            kronrod *= h;
            gauss *= h;
            // The Kronrod estimate is far better than |K - G|: stopping at
            // 1e-13 leaves errors near rounding, and the absolute floor keeps
            // panels whose value is rounding noise from recursing forever.
            if (depth >= 20 || std::abs(kronrod - gauss) <= 1e-13 * std::abs(kronrod) ||
                std::abs(kronrod - gauss) < 1e-16 * (b - a))
                return kronrod;
            return integrate(f, a, c, depth + 1) + integrate(f, c, b, depth + 1);
        }
    };
} // namespace quantModeling::test_support
