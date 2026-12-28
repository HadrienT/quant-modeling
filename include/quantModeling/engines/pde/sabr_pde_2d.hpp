#ifndef ENGINE_PDE_SABR_PDE_2D_HPP
#define ENGINE_PDE_SABR_PDE_2D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/engines/pde/sabr_pde.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling
{

    /**
     * SABR priced by its own two-dimensional backward PDE in (F, alpha), the
     * method of BENCHOP-SLV's reference for its problem 1 (von Sydow et al.
     * 2019, appendix A.1: modified Craig-Sneyd ADI, theta = 1/3; kbase
     * `von-sydow-et-al-2019-benchopslv-article`). Unlike Hagan 2002
     * (sabr_implied_vol) and the arbitrage-free PDE of Hagan et al. 2014
     * (sabr_arbitrage_free_prices), both right to O(nu^4 T^2) in implied vol
     * only, nothing is expanded: the error is the grid's, and it converges
     * to the model's price at any maturity, vol-of-vol and correlation
     * (issue #500).
     *
     * On x = F and y = ln alpha, the undiscounted call u(tau, x, y), tau the
     * time to maturity, solves
     *   u_tau = (1/2) e^(2y) x^(2 beta) u_xx                    A1, x-lines
     *         + (1/2) nu^2 (u_yy - u_y)                         A2, y-lines
     *         + rho nu e^y x^beta u_xy                          A0, explicit
     * (d ln alpha = nu dW2 - nu^2 / 2 dt), u(0) = (x - K)^+. Boundaries:
     * u = 0 at F = 0, the forward absorbed there (the convention of the
     * exact rho = 0 price and of BENCHOP for beta < 1); u = F - K at the
     * upper end, where the put is worth nothing; u_y = 0 at both ends of
     * ln alpha, where the price no longer depends on alpha (intrinsic as
     * alpha -> 0, the forward as alpha -> infinity). Second-order central
     * differences on sinh-stretched grids (the strike and the forward on x
     * nodes, ln alpha0 on a y node), modified Craig-Sneyd steps (in 't Hout
     * & Foulon 2010) after `damping_steps` steps each split into two
     * implicit Douglas half steps (Rannacher's start, for the payoff's
     * kink).
     *
     * Domain: ln alpha over [ln alpha0 - nu^2 T / 2 - c nu sqrt T,
     * ln alpha0 + c nu sqrt T], c = y_stddevs, which holds ln alpha_T's law
     * from the start; F over [0, F_max], with F_ref = max(F0, K) and
     * m = alpha0 F_ref^beta sqrt T the forward's normal move at alpha0,
     *   F_max = F_ref + min(f_max_ratio F_ref, f_stddevs m e^(c' nu sqrt T)),
     * c' = f_vol_stddevs. The upper end is far because the error of
     * u = F - K there (the put it leaves out) only falls like 1 / F_max:
     * the forward is a martingale, so a path reaches F_max with probability
     * F0 / F_max at most. With F_max = F_ref + 12 m e^(nu sqrt T), the
     * exact rho = 0 price at beta = 0.9, T = 20 (Antonov-Spector's
     * parameters) was missed by 2.2 to 2.9 bp of vol whatever the grid; at
     * the defaults, by 0.5 to 0.7 bp, and that falls with the grid.
     *
     * Each strike is one solve on its own grid; the cost is linear in
     * x_intervals * y_intervals * time_steps: about 60 ms per strike at
     * the defaults (36,000 nodes, 80 steps) on one core of the server
     * (85 ms before #632's profile, 2026-12-16: the x-line Thomas solves
     * then took 36 % of a step and the mixed term 19 %; the solves now run
     * four lines at a time, the mixed term computes each row's x-derivative
     * once and the passes over the grid are fused, with the same bits).
     * Where the error lies at the defaults (#632): at rho = 0 on
     * Antonov-Spector's parameters, doubling the y intervals halves it
     * (0.80 to 0.39 bp at worst against the exact price) while doubling x
     * or the steps barely moves it (0.73 bp); at rho = -0.8 to -0.2 the
     * default is balanced (a grid of the same size with fewer x and more y
     * intervals is no better), and within 0.56 bp of 900 x 480 x 240.
     * Accuracy at the defaults (tests/testSABRLiterature.cpp,
     * SABRPde2D): 0.7 bp of vol on BENCHOP-SLV set I, 2.9e-6 on set II, 0.8
     * bp against the exact rho = 0 price at 10 and 20 years; second order
     * in the grid.
     */
    struct SABRPDE2DSettings
    {
        std::size_t x_intervals = 300;
        std::size_t y_intervals = 120;
        std::size_t time_steps = 80;
        /// Steps at the start split into two implicit Douglas half steps.
        std::size_t damping_steps = 2;
        /// x's sinh alpha as a share of min(K, m), m the forward's normal
        /// move over T at alpha0.
        Real x_concentration = 0.25;
        /// y's sinh alpha as a share of nu sqrt(T).
        Real y_concentration = 1.0;
        Real y_stddevs = 5.0;
        Real f_stddevs = 12.0;
        Real f_vol_stddevs = 4.0;
        Real f_max_ratio = 2000.0;
    };

    /// Undiscounted calls E[(F_T - K)^+], F absorbed at 0, one 2D solve per
    /// strike. beta in [0, 1], |rho| < 1, nu >= 0, alpha > 0, strikes > 0.
    /// The result's strikes are the caller's, in the order given.
    SABRPDEResult sabr_pde_2d_prices(Real forward, Real ttm, const SABRParams &params,
                                     const std::vector<Real> &strikes, const SABRPDE2DSettings &settings = {});

} // namespace quantModeling

#endif
