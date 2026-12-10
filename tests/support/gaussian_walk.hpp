#pragma once
// The distribution of a Gaussian random walk on a uniform grid, for the test
// oracles of discretely monitored options (WP 34, decision D4): discrete
// barriers (support/discrete_barrier_oracle.hpp) and discrete lookbacks
// (support/lookback_oracle.hpp). Independent of every engine of the library.
//
// A distribution is held as masses p_j on the nodes x_j = x_0 + j h: the
// projection on the hat functions hat_j(x) = max(0, 1 - |x - x_j| / h), that
// is p_j = E[hat_j(X)]. A step X -> X + Z with Z ~ N(mu, s^2) maps a mass at
// x_i to node j with the weight E[hat_j(x_i + Z)], which depends on j - i
// only and has a closed form: with I(x) = int_{-inf}^x Phi((t - mu) / s) dt,
//     w(d) = (I(d h + h) - 2 I(d h) + I(d h - h)) / h,   d = j - i.
// The projection keeps the mass and the mean exactly, and its error on a
// smooth expectation is O(h^2): the oracles extrapolate two resolutions
// (Richardson), and their tests measure what is left.

#include <cmath>
#include <stdexcept>
#include <vector>

namespace quantModeling::test_support
{
    struct GaussianStep
    {
        int half = 0;          ///< weights for offsets -half .. half
        std::vector<double> w; ///< w[d + half]

        /// A step of mean mu and deviation s on a grid of step h, the
        /// weights kept out to `width` deviations.
        GaussianStep(double mu, double s, double h, double width = 12.0)
        {
            if (!(s > 0.0 && h > 0.0))
                throw std::invalid_argument("GaussianStep: needs s > 0 and h > 0");
            half = static_cast<int>(std::ceil((width * s + std::abs(mu)) / h)) + 1;
            w.resize(2 * half + 1);
            auto I = [&](double x)
            {
                const double z = (x - mu) / s;
                return s * (z * 0.5 * std::erfc(-z / std::sqrt(2.0)) + std::exp(-0.5 * z * z) / std::sqrt(2.0 * M_PI));
            };
            for (int d = -half; d <= half; ++d)
            {
                const double x = d * h;
                w[d + half] = std::max(0.0, (I(x + h) - 2.0 * I(x) + I(x - h)) / h);
            }
        }

        /// out_j = sum_i p_i w(j - i), for the nodes of p only: the mass
        /// that leaves the grid is dropped (the caller decides what it is).
        void apply(const std::vector<double> &p, std::vector<double> &out) const
        {
            const int n = static_cast<int>(p.size());
            out.assign(n, 0.0);
            for (int i = 0; i < n; ++i)
            {
                const double pi = p[i];
                if (pi == 0.0)
                    continue;
                const int lo = std::max(0, i - half), hi = std::min(n - 1, i + half);
                const double *wi = w.data() + half - i;
                for (int j = lo; j <= hi; ++j)
                    out[j] += pi * wi[j];
            }
        }
    };

    /// Richardson extrapolation of an O(h^2) value computed at resolution n
    /// and 2n.
    inline double richardson2(double coarse, double fine)
    {
        return (4.0 * fine - coarse) / 3.0;
    }
} // namespace quantModeling::test_support
