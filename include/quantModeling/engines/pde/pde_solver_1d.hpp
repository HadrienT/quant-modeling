#ifndef ENGINE_PDE_PDE_SOLVER_1D_HPP
#define ENGINE_PDE_PDE_SOLVER_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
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
        /// Ex-dates of cash dividends (blueprint/wp/33-pde.md §4.6, the
        /// cash-dividend lot): the model's forward curve jumps at each, two
        /// pillars less than kJumpSegment apart, the first at the ex-date,
        /// and the spot drops by the jump's amount D = F(t-) - F(t+)
        /// whatever its level, V(t-, S) = V(t+, max(S - D, 0)), interpolated
        /// linearly in S on the grid (Vellekoop & Nieuwenhuis 2006; Haug,
        /// Haug & Lewis 2003). A jump not listed here stays a proportional
        /// dividend. Not with a knock-out.
        std::vector<Time> cash_dividend_times;
    };

    /// A segment of the forward curve shorter than this (years) is a jump
    /// (a proportional dividend, WP 33 §4.6): about five minutes.
    inline constexpr Time kJumpSegment = 1e-5;

    struct PdeSettings1D
    {
        std::size_t space_intervals = 400;
        /// Steps over [0, T], spread in proportion to the length of the
        /// segments between events.
        std::size_t time_steps = 200;
        /// The fewest steps an interval between two events (monitoring or
        /// exercise dates) takes, whatever time_steps gives it: each date
        /// leaves a jump or a kink that Rannacher's restart smooths, and the
        /// time error is second order in the steps of the interval (#489).
        /// Measured on Fusai-Abrahams-Sgarra's down-and-out call (S = K =
        /// 100, H = 99, T = 0.2, 800 cells, the concentration below): at
        /// m = 100, 3.7e-4 at 16 a date, 9.3e-5 at 32, 2.5e-5 at 64; with
        /// 400 steps for 1000 dates, as the registry gave, 2.8e-2.
        std::size_t min_steps_per_event_interval = 32;
        /// The same floor in proportion to the cells, so that refining the
        /// space grid refines the steps after each date with it: the time
        /// error after a date is second order in that interval's step, the
        /// space error second order in the cell, and a fixed floor left the
        /// first (7.4e-5 on a 52-date down-and-out call at H = 99.5, vol 0.03)
        /// whatever the cells (#603). 0.08 gives 32 at the default 400 cells;
        /// the floor is the larger of the two.
        Real event_steps_per_cell = 0.08;
        /// The same two floors after an exercise date that is no other
        /// event (no monitoring date, no cash dividend): the projection onto
        /// the payoff leaves a kink, not a jump, and the time error after it
        /// is second order in the steps of the interval (#686). Measured on
        /// the Price page's daily American put and call on SPY (248 dates,
        /// 800 cells, benchmarks/pde_exercise_floor.cpp, 2026-12-16): the
        /// time error against 256 steps a date is, at 16 / 32 / 64 steps a
        /// date, 2.4e-4 / 5.9e-5 / 1.4e-5 for the put under Black-Scholes
        /// (whose space error is 2.2e-4) and 1.4e-4 / 3.9e-5 / 1.1e-5 under
        /// the local vol (space error 1.2e-3); the call 1.4e-4 / 3.6e-5 /
        /// 8.5e-6 and 5.6e-5 / 1.7e-5 / 5.5e-6. 32 a date at 800 cells
        /// (0.04 a cell) adds at most a quarter of the space error, at half
        /// the barrier floor's cost; 16 would double the error under
        /// Black-Scholes.
        std::size_t min_steps_per_exercise_interval = 16;
        Real exercise_steps_per_cell = 0.04;
        /// The sinh map's alpha around a discretely monitored barrier, as a
        /// fraction of concentration x sd (#489). On the same down-and-out
        /// call at 800 cells, m = 5, H from 90 to 99.9, and m = 25 to 1000 at
        /// H = 99: worst error 3.3e-3 at 1 (H = 99.9), 7.1e-4 at 0.25,
        /// 1.3e-4 at 0.1, with 32 steps a date.
        Real discrete_barrier_concentration = 0.1;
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
     *
     * @param sensitivities  if set, one adjoint sweep of the discrete scheme
     *        after the solve (issue #568) fills it with the sensitivities of
     *        `value` to the volatility (parallel, and per node of a
     *        GridLocalVol) and to the curve (PdeSensitivities1D), the grid
     *        and the time steps frozen. It costs about one more solve, and
     *        stores the march's values (one vector per implicit solve).
     * @param frozen_grid  if set, the solve takes this grid instead of
     *        building one (its anchor the spot, at x = 0): what a bump on a
     *        frozen grid, the adjoint's oracle, reprices on.
     */
    PdeSolution1D solve_pde_1d(const PdeProblem1D &problem, const IPdeModel1D &model,
                               const PdeSettings1D &settings, PdeSensitivities1D *sensitivities = nullptr,
                               const Grid1D *frozen_grid = nullptr);

} // namespace quantModeling::pde

#endif
