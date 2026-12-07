#ifndef ENGINE_PDE_CORE_PAYOFF_HPP
#define ENGINE_PDE_CORE_PAYOFF_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"

#include <functional>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A payoff g(x) on the nodes. A cell that holds a kink takes the
     *        payoff's cell average (Pooley, Vetzal & Forsyth 2003), corrected
     *        so that it stays exact for any payoff linear in y = e^x:
     *          u_i = avg(g) + (y_i - avg(y)) (g(r) - g(l)) / (y_r - y_l),
     *        both averages by 4-point Gauss-Legendre split at the kinks.
     *        Without the correction, C - P would miss the forward by O(h^2)
     *        in that one cell; with it, parity holds to rounding.
     */
    std::vector<Real> cell_average_payoff(const Grid1D &grid, const std::function<Real(Real)> &g,
                                          const std::vector<Real> &x_kinks);

} // namespace quantModeling::pde

#endif
