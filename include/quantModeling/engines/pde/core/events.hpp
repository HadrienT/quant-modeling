#ifndef ENGINE_PDE_CORE_EVENTS_HPP
#define ENGINE_PDE_CORE_EVENTS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"

#include <cmath>
#include <limits>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A knock-out: the product dies when the spot leaves
     *        (lower, upper), and the rebate is paid at maturity instead.
     *
     * Continuous monitoring puts each barrier at an end of the domain, on a
     * node, with the rebate as a Dirichlet value (blueprint/wp/33-pde.md
     * §4.3). Discrete monitoring projects the values beyond a barrier onto
     * the rebate on each date; the barrier is a node, which takes the mean of
     * its two sides (it holds half a cell on each). Either way the grid is
     * in the spot's frame, x = ln(S/S0), where a barrier stands still.
     */
    struct PdeKnockOut
    {
        Real lower = 0.0;                                   ///< none at 0
        Real upper = std::numeric_limits<Real>::infinity(); ///< none at +inf
        Real rebate = 0.0;                                  ///< paid at maturity
        bool continuous = true;
        /// Monitoring dates in [0, T] when not continuous.
        std::vector<Time> dates;
        /// One per date instead of `rebate`, for an autocallable, which pays
        /// more the later it is recalled; also counted at maturity T: an
        /// amount c paid on the date t itself is c DF(t) / DF(T). Dates only,
        /// under the 1D PDE.
        std::vector<Real> rebates;

        bool has_lower() const { return lower > 0.0; }
        bool has_upper() const { return std::isfinite(upper); }
    };

    /// U(x) <- U(x + c) on the grid, linear in y = e^x (exact for the
    /// linear-in-S tails): a jump of the spot by e^c (a proportional
    /// dividend, in the spot's frame). Beyond a continuous knock-out's end
    /// the value is the rebate; beyond a free end, the last cell's line
    /// extended. `u` may be one line of a 2D array: `stride` apart.
    void shift_values(const Grid1D &grid, std::vector<Real> &u, Real c, const PdeKnockOut *ko,
                      std::size_t offset = 0, std::size_t stride = 1);

    /// The adjoint of shift_values on one line (issue #568): `old` the values
    /// before the shift; u_bar holds dV/du after it on entry, dV/d(old) on
    /// return, and dV/dc is added to c_bar.
    void shift_values_adjoint(const Grid1D &grid, const std::vector<Real> &old, Real c, const PdeKnockOut *ko,
                              std::vector<Real> &u_bar, Real &c_bar);

    /// The adjoint of knock_out: u_bar holds dV/du after it on entry, before
    /// it on return (the rebate is a constant).
    void knock_out_adjoint(const Grid1D &grid, std::vector<Real> &u_bar, const PdeKnockOut &ko, Real S0);

    /// A cash dividend on a grid x = ln(S/F(t)): the values just before the
    /// ex-date, U(t-, x), from those just after, U(t+, x'), where the spot
    /// drops by D = F(t-) - F(t+) whatever its level:
    /// F(t+) e^{x'} = max(F(t-) e^x - D, 0). Cubic in y = e^x (Lagrange
    /// on the four nodes around the image) inside the grid, so that the
    /// interpolation error, fourth order in the cell, stays below the
    /// scheme's second order on every grid (#613; linear, it decayed as
    /// h^2 only once the cells were well below D, which threw the
    /// discretisation bias off by a factor 3 to 8); linear on the end cells,
    /// their lines extended beyond the grid (exact for the linear-in-S
    /// tails), as shift_values.
    void cash_dividend_values(const Grid1D &grid, std::vector<Real> &u, Real forward_before, Real forward_after);

    /// The adjoint of cash_dividend_values (issue #568): `old` the values
    /// after the ex-date (its input); u_bar holds dV/du before it on entry,
    /// dV/d(old) on return, and dV/d ln F(t-), dV/d ln F(t+) are added to
    /// lnF_before_bar and lnF_after_bar.
    void cash_dividend_values_adjoint(const Grid1D &grid, const std::vector<Real> &old, Real forward_before,
                                      Real forward_after, std::vector<Real> &u_bar, Real &lnF_before_bar,
                                      Real &lnF_after_bar);

    /// A discrete knock-out's date on one line (x = ln(S/S0)): beyond a
    /// barrier, the rebate; on it, the mean of both sides.
    void knock_out(const Grid1D &grid, std::vector<Real> &u, const PdeKnockOut &ko, Real S0,
                   std::size_t offset = 0, std::size_t stride = 1);

} // namespace quantModeling::pde

#endif
