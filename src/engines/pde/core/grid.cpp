#include "quantModeling/engines/pde/core/grid.hpp"

#include "quantModeling/core/types.hpp"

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

} // namespace quantModeling::pde
