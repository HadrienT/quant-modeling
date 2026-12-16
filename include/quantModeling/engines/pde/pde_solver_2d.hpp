#ifndef ENGINE_PDE_PDE_SOLVER_2D_HPP
#define ENGINE_PDE_PDE_SOLVER_2D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/volatility.hpp"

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
        /// The adjoint of `leverage` (#614), for the sensitivities to its own
        /// parameters: given L_bar = dV/dL on the spots S at time t, adds
        /// dV/d(parameter) to `params`, which it sizes. Empty: no leverage
        /// sensitivities (the curve's through the leverage are still taken,
        /// by a central difference of the hook in ln S).
        std::function<void(Time t, const std::vector<Real> &S, const std::vector<Real> &L_bar,
                           std::vector<Real> &params)>
            leverage_adjoint;
    };

    /**
     * @brief A level the Heston (CIR) variance exceeds with probability at
     *        most `tail` at any of the times T 2^-k, k = 0..7 (#681): the
     *        upper end of the 2D PDEs' v grid.
     *
     * v_t is c_t times a noncentral chi-square, c_t = xi^2 (1 - e^{-kappa
     * t}) / (4 kappa), whose moment generating function is closed:
     *   E[e^{u v_t}] = (1 - 2 c_t u)^{-2 kappa theta / xi^2}
     *                  exp(u v0 e^{-kappa t} / (1 - 2 c_t u)),  u < 1/(2 c_t).
     * The Chernoff bound P(v_t > x) <= E[e^{u v_t}] e^{-u x} gives, for each
     * u, the level x(u) = (ln E[e^{u v_t}] + ln(1/tail)) / u; the bound is
     * its minimum over u (golden-section search). Conservative: for NVDA's
     * Heston at one year and tail 1e-5 it gives 21.4, where the price has
     * converged from V = 10 on (benchmarks/slv_pde_vs_mc.cpp). Below a
     * small vol of vol it falls under the fixed floor of 5 and changes
     * nothing: SPY's production Heston gives 3.8 at four years.
     * Returns 0 for tail <= 0 or xi = 0.
     */
    Real heston_variance_tail_bound(const HestonParams &heston, Time T, Real tail);

    /**
     * @brief The SLV leverage of a grid of nodes, K-major (L[i nT + j] at
     *        K[i], T[j]), read as the Monte Carlo reads it
     *        (mc::leverage_staircase: linear in K, piecewise constant in t),
     *        set on `model` with its adjoint (dV/dL per node, K-major too)
     *        and its breaks.
     */
    void set_staircase_leverage(PdeModel2D &model, std::vector<Real> K, std::vector<Real> T, std::vector<Real> L);

    /**
     * @brief What one adjoint sweep of the 2D PDE returns (#614): the
     *        sensitivities of the discrete price, on its frozen grids and
     *        time steps, to the Heston parameters, the curve and the
     *        leverage's parameters.
     *
     * The curve's are held as time-weighted sums, as PdeSensitivities1D
     * holds them: a parallel shift of the rate or of the dividend yield
     * (ForwardCurve::shifted) reads them.
     */
    struct PdeSensitivities2D
    {
        Real v0 = 0.0, kappa = 0.0, theta = 0.0, xi = 0.0, rho = 0.0;
        /// sum over the uses of the curve of t dV/d ln F(t), and of DF(t).
        Real log_forward_time = 0.0, log_discount_time = 0.0;
        /// dV/d(parameter) of the leverage, as model.leverage_adjoint lays
        /// them out (empty without one).
        std::vector<Real> leverage;

        void add_log_forward(Time t, Real v) { log_forward_time += t * v; }
        void add_log_discount(Time t, Real v) { log_discount_time += t * v; }
        /// dV/dr, the forward moving with the rate (ForwardCurve::shifted(dr, 0)).
        Real rate_rho() const { return log_forward_time - log_discount_time; }
        /// dV/dq (ForwardCurve::shifted(0, dq)).
        Real dividend_rho() const { return -log_forward_time; }

        /// this += weight * other.
        void add(const PdeSensitivities2D &other, Real weight);
    };

    /// The grids of a 2D solve, to reprice on (the adjoint's oracle).
    struct PdeGrid2D
    {
        Grid1D x, v;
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
        /// larger of v0 and theta; the sinh alpha in the same units. A
        /// leverage above 1 on the body of the distribution (F(t) e^{+-1
        /// sd} at t = 0, T/2, T) widens the half-width by its largest value
        /// there, with cells added so that the spacing stays the same at
        /// every x (#497).
        Real domain_stddevs = 6.0;
        Real x_concentration = 1.0;
        /// v's upper end: max(v_max_factor * max(v0, theta), v_max_floor,
        /// heston_variance_tail_bound(heston, T, v_max_tail)).
        /// The floor is in 't Hout & Foulon (2010)'s V = 5: measured on
        /// 2026-12-08 with xi = 0.9 (Feller ratio 0.1), V = 1 cut the
        /// variance's tail and moved out-of-the-money prices by 0.4 %;
        /// V = 3 or 5 agree with COS (L = 20) within 1e-4. A fixed V does
        /// not hold for a large vol of vol (#681): NVDA's Heston (v0 0.83,
        /// kappa 4.71, theta 0.319, xi 4) has 0.4 % of its variance above 5
        /// at one year, and V = 5 priced the 1 y ATM call 0.39 % under COS;
        /// the tail bound (V = 21 there) puts it within 0.01 %.
        Real v_max_factor = 5.0;
        Real v_max_floor = 5.0;
        /// The probability the variance may exceed v_max at some time up to
        /// T, by heston_variance_tail_bound; 0 turns the bound off.
        Real v_max_tail = 1e-5;
        /// The v grid's sinh alpha as a share of v_max: in 't Hout & Foulon
        /// take V / 500. Below Feller the solver tightens it by
        /// min(1, 2 kappa theta / xi^2)^(3/2) (#498).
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
    /**
     * @param sensitivities  if set, one adjoint sweep of the discrete scheme
     *        after the solve (#614): every ADI stage reversed, its line
     *        solves transposed, the early-exercise split and projections on
     *        their frozen active sets, filling PdeSensitivities2D. It stores
     *        the values before each step (and the exercise multiplier).
     * @param frozen_grid  if set, the solve takes these grids instead of
     *        building them (x's anchor the spot at x = 0, v's anchor next to
     *        v0); the value is read at v0 by the quadratic through the v
     *        anchor and its two neighbours, which is the node's value when
     *        v0 is on it. What a bump on a frozen grid reprices on.
     */
    PdeSolution2D solve_pde_2d(const PdeProblem1D &problem, const PdeModel2D &model, const PdeSettings2D &settings,
                               PdeSensitivities2D *sensitivities = nullptr, const PdeGrid2D *frozen_grid = nullptr);

    struct SlvPdeSettings
    {
        std::size_t x_intervals = 200;
        std::size_t v_intervals = 100;
        /// Steps over [0, T]; the first two (after the Dirac) and the last
        /// two are each two implicit half steps (forward_plan).
        std::size_t time_steps = 200;
        std::size_t rannacher_steps = 2;
        Real domain_stddevs = 6.0;
        Real x_concentration = 1.0;
        Real v_max_factor = 5.0;
        Real v_max_floor = 5.0;
        Real v_max_tail = 1e-5; ///< as PdeSettings2D's (#681)
        Real v_concentration = 1.0 / 500.0;
        /// L is held in [floor, cap], as the particles' (slv_calibration.hpp).
        Real leverage_floor = 1e-3;
        Real leverage_cap = 5.0;
        /// E[v | x_i] = (sum_j v_j p_ij + eps vbar) / (sum_j p_ij + eps), eps
        /// this share of the largest node mass: where the density has no
        /// mass the conditional mean falls back on the unconditional one.
        Real mass_regularisation = 1e-6;
        /// 0: the leverage of a step from p(t_n) alone (the lag). k > 0:
        /// k corrections, each re-reading it from (p(t_n) + p(t_n+1)) / 2 of
        /// the previous pass and redoing the step (a fixed point, §4.9).
        std::size_t corrector_iterations = 0;
        /// The Douglas theta of the forward steps (the implicit half steps
        /// after the Dirac and before T take 1).
        Real douglas_theta = 0.5;
        /// Douglas, or modified Craig-Sneyd (theta 1/3), whose transpose is
        /// taken stage by stage: second order in time with the mixed term,
        /// where Douglas is first order.
        AdiScheme scheme = AdiScheme::ModifiedCraigSneyd;
        /// Step ends t_k = T (k / N)^time_power: 1 uniform, 2 the
        /// square-root time change of Reisinger & Whitley (2012), dense
        /// where the density is still near its Dirac.
        Real time_power = 1.0;
        /// The largest h sigma_loc^2 / (2 dx^2) a step may take, over the x
        /// nodes (dx^2 the product of a node's two spacings, sigma_loc at the
        /// step's midpoint): longer steps are split into equal substeps
        /// (#678). The leverage, read at each step's start, couples the
        /// density to itself explicitly, and that coupling is unstable past
        /// a bound: measured on SPY 2026-12-04 (4 y, 200 steps a year at
        /// power 2) stable at 51.5 and broken at 52.2 (0.45 % of the mass on
        /// the leverage's cap, +900 bp at 3 y once 1600 cells reach 205),
        /// on NVDA's Heston under a flat 55 % surface (3 m) stable at 236
        /// and broken near 350. 25 keeps half the lowest; the site's grids
        /// (400 cells, concentration 0.5) stay under it, 18.2 on SPY and
        /// 18.7 on NVDA, so their steps do not change. Refining x past it
        /// costs steps as 1 / dx^2. 0: no bound.
        Real max_diffusion_number = 25.0;
    };

    /**
     * @brief The forward (Fokker-Planck) solve of the 2D model as the exact
     *        adjoint of a Douglas ADI step (blueprint/wp/33-pde.md §4.8,
     *        §4.9), and the SLV leverage built on it step by step.
     *
     * A backward Douglas step is M = P2 P1 (I + h A - theta h A1)
     * - theta h P2 A2, P_k = (I - theta h A_k)^-1; the forward step applies
     * M^T to the node masses p, from a Dirac at (S0, v0). Every operator
     * annihilates 1 and e^x, so mass and forward are conserved to rounding,
     * whether Feller holds or not (the v = 0 boundary's adjoint keeps the
     * mass that reaches it).
     *
     * With a local vol, the leverage of step n, on (t_n, t_n+1], comes from
     * p(t_n) (the lag of Saporito, Yang & Zubelli 2017, appendix A):
     *   L^2(x_i) = sigma_Dupire^2(t_mid, S_i) sum_j p_ij / sum_j v_j p_ij.
     * Without one, the model's own leverage hook (or 1) is used: a plain
     * forward solve, the adjoint of backward_on_plan_2d.
     */
    struct SlvPdeCalibration
    {
        Grid1D xgrid, vgrid; ///< x = ln(S/F(t))
        std::vector<PdeStep> plan;
        /// leverage[n][i]: L on step n at x node i.
        std::vector<std::vector<Real>> leverage;
        /// The Douglas theta step n took, and whether it was a modified
        /// Craig-Sneyd step instead.
        std::vector<Real> theta;
        std::vector<char> mcs;
        std::vector<Real> p; ///< node masses at T, i + nx j
        Real mass = 0.0, forward_ratio = 0.0;
        /// Mass at T on nodes whose leverage sat on the floor or cap, summed
        /// over the steps and divided by their count.
        Real clamped_mass = 0.0;
        std::size_t anchor_x = 0, anchor_v = 0;
    };

    SlvPdeCalibration solve_forward_2d(const PdeModel2D &model, Time T, const IVolatility *local_vol,
                                       const SlvPdeSettings &settings = {});

    /// The backward Douglas solve of u_T over the calibration's plan and
    /// leverage: U(0) on its grid (units of the bond to T).
    std::vector<Real> backward_on_plan_2d(const PdeModel2D &model, const SlvPdeCalibration &cal, Time T,
                                          std::vector<Real> u_T);

    /// A strip of European options of one maturity under one constant
    /// operator (Heston, no leverage), on one grid concentrated at the spot:
    /// the batch the GPU lot (G, #463) runs, `on_gpu` or by the CPU's own
    /// steps on the same grid and plan. values[b] = V(0, S0, v0) of
    /// strikes[b].
    struct PdeStrip2D
    {
        Grid1D xgrid, vgrid;
        std::vector<Real> values;
        bool on_gpu = false;
    };

    PdeStrip2D solve_pde_2d_strip(const PdeModel2D &model, Time T, const std::vector<Real> &strikes, bool is_call,
                                  const PdeSettings2D &settings, bool on_gpu, int device = 0);

} // namespace quantModeling::pde

#endif
