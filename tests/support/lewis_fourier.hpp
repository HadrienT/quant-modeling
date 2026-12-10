#pragma once
/**
 * @file lewis_fourier.hpp
 * @brief Lewis's single-integral price of a European call from the
 *        characteristic function of ln(S_T / F), shared by the test oracles of
 *        WP 34 (Heston in lot 5, Merton, Kou and Bates in lot 6).
 *
 * Lewis (2001), kbase `lewis-2001-simple-option-formula-general`, eq. (3.10)
 * with the contour at Im z = 1/2:
 *   C = S e^{-qT} - sqrt(S K) e^{-(r+q)T/2} / pi
 *       * int_0^inf Re[e^{iuk} phi(u - i/2)] / (u^2 + 1/4) du,   k = ln(F/K).
 * The integral runs on panels [0,1], [1,2], [2,4], ... each integrated by
 * adaptive Gauss-Kronrod (7, 15) to 1e-13 relative, until a panel adds
 * nothing.
 */
#include <cmath>
#include <complex>
#include <functional>

namespace quantModeling::test_support
{
    /// Adaptive Gauss-Kronrod (7, 15) of f on [a, b].
    inline double gauss_kronrod(const std::function<double(double)> &f, double a, double b, int depth = 0)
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
        return gauss_kronrod(f, a, c, depth + 1) + gauss_kronrod(f, c, b, depth + 1);
    }

    /// Lewis's call price; phi(u) = E[exp(i u ln(S_T / F))] for complex u.
    template <class Phi>
    double lewis_call(const Phi &phi, double S, double K, double r, double q, double T)
    {
        const double k = std::log(S / K) + (r - q) * T;
        const auto f = [&](double u)
        {
            const std::complex<double> w =
                std::exp(std::complex<double>(0.0, u * k)) * phi(std::complex<double>(u, -0.5));
            return w.real() / (u * u + 0.25);
        };
        double integral = gauss_kronrod(f, 0.0, 1.0);
        for (double a = 1.0; a < 1e6; a *= 2.0)
        {
            const double piece = gauss_kronrod(f, a, 2.0 * a);
            integral += piece;
            if (std::abs(piece) < 1e-17 * std::abs(integral))
                break;
        }
        return S * std::exp(-q * T) - std::sqrt(S * K) * std::exp(-0.5 * (r + q) * T) / M_PI * integral;
    }
} // namespace quantModeling::test_support
