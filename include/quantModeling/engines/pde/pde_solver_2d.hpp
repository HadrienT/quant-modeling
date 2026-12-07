#ifndef ENGINE_PDE_PDE_SOLVER_2D_HPP
#define ENGINE_PDE_PDE_SOLVER_2D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A stochastic-volatility diffusion as the 2D PDE sees it
     *        (blueprint/wp/33-pde.md §4.1): Heston's variance, and a
     *        leverage L(t, S) on the spot's volatility (SLV, P4; 1 for
     *        Heston):
     *            dS/S = (r - q) dt + L(t, S) sqrt(v) dW1,
     *            dv   = kappa (theta - v) dt + xi sqrt(v) dW2,  d<W1,W2> = rho dt,
     *        the carry from the forward curve.
     */
    struct PdeModel2D
    {
        ForwardCurve curve = ForwardCurve::flat(100.0, 0.0, 0.0);
        HestonParams heston;
        /// L(t, S) on the spots S (sized as `out`); empty for L = 1. Read at
        /// each step's midpoint, so that a leverage piecewise constant in
        /// time (the SLV staircase) is exact between `breaks`.
        std::function<void(Time t, const std::vector<Real> &S, std::vector<Real> &out)> leverage;
        /// Times where the leverage jumps: the time grid lands on each.
        std::vector<Time> breaks;
    };

    /// The splitting schemes of in 't Hout & Foulon (2010) and in 't Hout &
    /// Welfert (2007), each with the theta they recommend.
    enum class AdiScheme
    {
        Douglas,            ///< theta = 1/2
        CraigSneyd,         ///< theta = 1/2
        ModifiedCraigSneyd, ///< theta = 1/3 (default)
        HundsdorferVerwer   ///< theta = 1/2 + sqrt(3)/6
    };

    struct PdeSettings2D
    {
        std::size_t x_intervals = 200;
        std::size_t v_intervals = 100;
        std::size_t time_steps = 100;
        AdiScheme scheme = AdiScheme::ModifiedCraigSneyd;
        /// Damping: the first steps (after maturity and after each event)
        /// replaced by two implicit Douglas (theta = 1) half steps each
        /// (Rannacher's idea for ADI, in 't Hout & Foulon 2010 §4).
        std::size_t damping_steps = 2;
        /// x's half-width in standard deviations of ln S at maturity, at the
        /// larger of v0 and theta; the sinh alpha in the same units.
        Real domain_stddevs = 6.0;
        Real x_concentration = 1.0;
        /// v's upper end: max(v_max_factor * max(v0, theta), v_max_floor).
        /// The floor is in 't Hout & Foulon (2010)'s V = 5: measured on
        /// 2026-12-08 with xi = 0.9 (Feller ratio 0.1), V = 1 cut the
        /// variance's tail and moved out-of-the-money prices by 0.4 %;
        /// V = 3 or 5 agree with COS (L = 20) within 1e-4.
        Real v_max_factor = 5.0;
        Real v_max_floor = 5.0;
        /// The v grid's sinh alpha as a share of v_max: in 't Hout & Foulon
        /// take V / 500.
        Real v_concentration = 1.0 / 500.0;
    };

    struct PdeSolution2D
    {
        Grid1D xgrid, vgrid; ///< xgrid on ln(S/F(t)) or ln(S/S0) (spot_frame)
        std::vector<Real> u; ///< U(0, x_i, v_j) at i + nx j
        Real value = 0.0;    ///< V(0, S0, v0)
        Real delta = 0.0;
        Real gamma = 0.0;
        Real dv0 = 0.0; ///< dV/dv0
        bool spot_frame = false;
    };

    /**
     * @brief The 2D backward solve of a PdeProblem1D's product under a
     *        stochastic-volatility model (blueprint/wp/33-pde.md lot P3,
     *        §4.3-§4.5): the payoff, early exercise (continuous or on dates,
     *        by Ikonen & Toivanen's splitting inside each ADI step, as
     *        Haentjens & in 't Hout 2015) and knock-outs (as in 1D, on the
     *        spot), all events landed on by the time grid.
     *
     * Operator, on U the forward value (units of the bond to T), with
     * x = ln(S/F(t)) (or ln(S/S0) with a knock-out, the carry then a drift):
     *   A1 = (1/2) L^2 v (U_xx - U_x)            x-lines, the 1D martingale operator
     *   A2 = (1/2) xi^2 v U_vv + kappa (theta - v) U_v     v-lines
     *   A0 = rho xi L v U_xv                       explicit (9-point stencil)
     * At v = 0 the PDE itself, kappa theta U_v (forward difference: Ekström
     * & Tysk 2010), which holds whether Feller does or not; at v_max,
     * U_v = 0; in x, linear in S (or the knock-out's rebate). The v drift
     * is upwinded where central differences would lose monotonicity.
     */
    PdeSolution2D solve_pde_2d(const PdeProblem1D &problem, const PdeModel2D &model, const PdeSettings2D &settings);

} // namespace quantModeling::pde

#endif
