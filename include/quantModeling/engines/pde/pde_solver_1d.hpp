#ifndef ENGINE_PDE_PDE_SOLVER_1D_HPP
#define ENGINE_PDE_PDE_SOLVER_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/core/time_stepping.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"

#include <cstddef>
#include <functional>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A product as a 1D PDE sees it (blueprint/wp/33-pde.md §4.1).
     *        P0 holds the terminal payoff only; events come with P1.
     */
    struct PdeProblem1D
    {
        Time maturity = 0.0;
        /// The payoff as a function of the spot at maturity.
        std::function<Real(Real)> payoff;
        /// Spots where the payoff is not smooth (strikes, digital levels):
        /// the cells around them take the payoff's cell average
        /// (Pooley, Vetzal & Forsyth 2003).
        std::vector<Real> kinks;
    };

    struct PdeSettings1D
    {
        std::size_t space_intervals = 400;
        std::size_t time_steps = 200;
        MarchSettings march;
        /// Half-width of the domain in standard deviations of x at
        /// maturity, beyond the spot and the kinks. 5 to 8 change the
        /// worst error above by under 25 %; 6 keeps margin for the fatter
        /// tails of a local-vol model.
        Real domain_stddevs = 6.0;
        /// The sinh map's alpha in standard deviations of x: smaller
        /// concentrates more nodes around the first kink. Measured on
        /// 2026-12-05 over seven vanillas (moneyness 0.77 to 1.3, T from
        /// 0.05 to 5 years, vol 0.2 to 0.5) at 400 x 200: the worst relative
        /// price error is 2.7e-4 at 0.1, 1.1e-4 at 0.5, 3.6e-5 at 1 and
        /// 4.9e-5 at 2.
        Real concentration = 1.0;
    };

    /// The solution at t = 0, with the grid's own Greeks at the spot.
    struct PdeSolution1D
    {
        Grid1D grid;
        std::vector<Real> u; ///< forward value U(0, x) on the grid
        Real value = 0.0;    ///< V(0, S0) = DF(T) U(0, 0)
        Real delta = 0.0;
        Real gamma = 0.0;
        Real theta = 0.0; ///< dV/dt at fixed S, per year
    };

    PdeSolution1D solve_pde_1d(const PdeProblem1D &problem, const IPdeModel1D &model,
                               const PdeSettings1D &settings);

} // namespace quantModeling::pde

#endif
