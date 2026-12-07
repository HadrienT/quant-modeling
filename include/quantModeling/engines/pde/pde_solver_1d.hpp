#ifndef ENGINE_PDE_PDE_SOLVER_1D_HPP
#define ENGINE_PDE_PDE_SOLVER_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/core/lcp.hpp"
#include "quantModeling/engines/pde/core/time_stepping.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"

#include <cstddef>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief An early-exercise right: the holder may take value(S) instead
     *        of holding on, at every instant up to maturity (American) or on
     *        given dates (Bermudan).
     */
    struct PdeExercise
    {
        std::function<Real(Real)> value;
        /// Every instant of (0, T]: a complementarity problem on every step.
        bool continuous = false;
        /// Bermudan dates in [0, T) (a date at T is the payoff's own): the
        /// time grid lands on each, the values are floored there, and
        /// Crank-Nicolson restarts with Rannacher's half steps.
        std::vector<Time> dates;
    };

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

        bool has_lower() const { return lower > 0.0; }
        bool has_upper() const { return std::isfinite(upper); }
    };

    /**
     * @brief A product as a 1D PDE sees it (blueprint/wp/33-pde.md §4.1):
     *        a terminal payoff, events, and the points the grid must
     *        resolve. Built by the engine's visitor; the solver never sees an
     *        instrument.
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
        /// Early exercise, if any.
        std::optional<PdeExercise> exercise;
        /// A knock-out, if any (not with early exercise).
        std::optional<PdeKnockOut> knock_out;
    };

    /// A segment of the forward curve shorter than this (years) is a jump
    /// (a proportional dividend, WP 33 §4.6): about five minutes.
    inline constexpr Time kJumpSegment = 1e-5;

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
        /// The complementarity solver of an early exercise (§4.5).
        LcpMethod lcp = LcpMethod::Auto;
    };

    /// The solution at t = 0, with the grid's own Greeks at the spot.
    struct PdeSolution1D
    {
        Grid1D grid;
        std::vector<Real> u; ///< forward value U(0, x) on the grid
        Real value = 0.0;    ///< V(0, S0) = DF(T) U(0, 0)
        Real delta = 0.0;
        Real gamma = 0.0;
        Real theta = 0.0;                   ///< dV/dt at fixed S, per year
        PdeScheme scheme = PdeScheme::Auto; ///< the scheme Auto resolved to
        /// Whether the grid is x = ln(S/S0) (a knock-out) rather than
        /// ln(S/F(t)).
        bool spot_frame = false;
    };

    /**
     * @brief Solves the problem backward from maturity to today.
     *
     * Without a knock-out the grid is x = ln(S/F(t)): the carry is not a
     * coefficient, and a proportional dividend (a jump of F) needs no event.
     * With one, the grid is x = ln(S/S0), the carry d ln F/dt enters as a
     * drift, constant between the curve's pillars (the time grid lands on
     * each), and a jump of F (a segment of the curve shorter than
     * kJumpSegment) moves the values by interpolation:
     * U(t-, x) = U(t+, x + ln F(t+)/F(t-)).
     */
    PdeSolution1D solve_pde_1d(const PdeProblem1D &problem, const IPdeModel1D &model,
                               const PdeSettings1D &settings);

} // namespace quantModeling::pde

#endif
