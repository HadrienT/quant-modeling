#include "quantModeling/engines/pde/core/grid.hpp"

#include "quantModeling/core/types.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    Grid1D make_sinh_grid(Real lo, Real hi, Real center, Real alpha,
                          std::size_t intervals, Real anchor)
    {
        if (!(hi > lo))
            throw std::invalid_argument("make_sinh_grid: needs hi > lo");
        if (!(alpha > 0.0))
            throw std::invalid_argument("make_sinh_grid: needs alpha > 0");
        if (intervals < 4)
            throw std::invalid_argument("make_sinh_grid: needs at least 4 intervals");
        if (!(anchor > lo && anchor < hi))
            throw std::invalid_argument("make_sinh_grid: the anchor must lie inside (lo, hi)");

        const Real xi_lo = std::asinh((lo - center) / alpha);
        const Real xi_hi = std::asinh((hi - center) / alpha);
        const Real dxi = (xi_hi - xi_lo) / static_cast<Real>(intervals);
        const Real xi_anchor = std::asinh((anchor - center) / alpha);

        // Shift the xi grid so that one node is the anchor. The anchor lies
        // strictly inside, so its index is in [1, intervals - 1] once rounded
        // away from the ends.
        long j_anchor = std::lround((xi_anchor - xi_lo) / dxi);
        if (j_anchor < 1)
            j_anchor = 1;
        if (j_anchor > static_cast<long>(intervals) - 1)
            j_anchor = static_cast<long>(intervals) - 1;
        const Real xi_start = xi_anchor - static_cast<Real>(j_anchor) * dxi;

        Grid1D g;
        g.x.resize(intervals + 1);
        for (std::size_t j = 0; j <= intervals; ++j)
            g.x[j] = center + alpha * std::sinh(xi_start + static_cast<Real>(j) * dxi);
        g.anchor = static_cast<std::size_t>(j_anchor);
        g.x[g.anchor] = anchor; // exact, not up to the sinh's rounding
        return g;
    }

    Grid1D make_anchored_grid(Real lo, Real hi, const std::vector<Real> &centers, Real alpha,
                              std::size_t intervals, std::vector<Real> anchors, Real spot)
    {
        if (!(hi > lo))
            throw std::invalid_argument("make_anchored_grid: needs hi > lo");
        if (!(alpha > 0.0))
            throw std::invalid_argument("make_anchored_grid: needs alpha > 0");
        if (centers.empty())
            throw std::invalid_argument("make_anchored_grid: needs a center");
        if (!(spot > lo && spot < hi))
            throw std::invalid_argument("make_anchored_grid: the spot must lie inside (lo, hi)");

        anchors.push_back(spot);
        std::vector<Real> cuts{lo};
        std::sort(anchors.begin(), anchors.end());
        for (Real a : anchors)
            if (a > lo && a < hi && a != cuts.back())
                cuts.push_back(a);
        cuts.push_back(hi);
        const std::size_t pieces = cuts.size() - 1;
        if (intervals < 2 * pieces)
            throw std::invalid_argument("make_anchored_grid: too few intervals for the anchors");

        const auto J = [&](Real x)
        {
            Real s = 0.0;
            for (Real c : centers)
                s += alpha * std::asinh((x - c) / alpha);
            return s;
        };
        const auto rho = [&](Real x)
        {
            Real s = 0.0;
            for (Real c : centers)
            {
                const Real z = (x - c) / alpha;
                s += 1.0 / std::sqrt(1.0 + z * z);
            }
            return s;
        };

        // Intervals per piece: proportional to the J-length, at least one,
        // by largest remainders.
        std::vector<Real> len(pieces);
        Real total = 0.0;
        for (std::size_t k = 0; k < pieces; ++k)
            total += (len[k] = J(cuts[k + 1]) - J(cuts[k]));
        std::vector<std::size_t> n(pieces, 1);
        std::size_t left = intervals - pieces;
        std::vector<Real> want(pieces);
        std::size_t given = 0;
        for (std::size_t k = 0; k < pieces; ++k)
        {
            want[k] = static_cast<Real>(left) * len[k] / total;
            const auto f = static_cast<std::size_t>(std::floor(want[k]));
            n[k] += f;
            given += f;
            want[k] -= static_cast<Real>(f);
        }
        std::vector<std::size_t> order(pieces);
        for (std::size_t k = 0; k < pieces; ++k)
            order[k] = k;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
                  { return want[a] > want[b]; });
        for (std::size_t r = 0; given < left; ++r, ++given)
            ++n[order[r % pieces]];

        Grid1D g;
        g.x.reserve(intervals + 1);
        g.x.push_back(lo);
        for (std::size_t k = 0; k < pieces; ++k)
        {
            const Real a = cuts[k], b = cuts[k + 1];
            const Real Ja = J(a), Jb = J(b);
            Real x = a;
            for (std::size_t j = 1; j < n[k]; ++j)
            {
                const Real target = Ja + (Jb - Ja) * static_cast<Real>(j) / static_cast<Real>(n[k]);
                // Newton from the previous node, kept inside [x, b] by
                // bisection: J is increasing and smooth.
                Real l = x, r = b, xn = x + (target - J(x)) / rho(x);
                for (int it = 0; it < 100; ++it)
                {
                    if (!(xn > l && xn < r))
                        xn = 0.5 * (l + r);
                    const Real f = J(xn) - target;
                    if (f > 0.0)
                        r = xn;
                    else
                        l = xn;
                    if (std::abs(f) <= 1e-15 * (1.0 + std::abs(target)) || r - l <= 1e-15 * (1.0 + std::abs(xn)))
                        break;
                    xn -= f / rho(xn);
                }
                x = xn;
                g.x.push_back(x);
            }
            g.x.push_back(b);
            if (b == spot)
                g.anchor = g.x.size() - 1;
        }
        return g;
    }

} // namespace quantModeling::pde
