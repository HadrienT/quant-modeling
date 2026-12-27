#ifndef ENGINE_ANALYTIC_HESTON_HULL_WHITE_EXACT_HPP
#define ENGINE_ANALYTIC_HESTON_HULL_WHITE_EXACT_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <complex>
#include <cstddef>
#include <vector>

namespace quantModeling
{

    /// The finite-difference solve behind hhw_exact_correction.
    struct HestonHullWhitePdeSettings
    {
        /// Cells in v and Crank-Nicolson steps in time of the coarser solve.
        std::size_t cells = 50;
        std::size_t steps = 10;
        /// Solve again with both doubled and extrapolate, (4 fine - coarse) / 3:
        /// cells and steps are both second order, so one Richardson step
        /// removes both leading errors. false: the plain solve.
        bool extrapolate = true;
        /// Factor Heston's closed form out (the correction h, 1 without rates
        /// correlations). false: the PDE for phi itself, less the factor
        /// exp(iu (iu - 1) / 2 int s^2); the tests measure the
        /// discretisation's own order with it.
        bool heston_control = true;
        /// cos prices only: the solve stops at the u past which replacing
        /// phi by the linear stand-in's moves a price by less than this
        /// times strike x discount factor (see hhw_exact_cos_prices).
        Real cutoff_tolerance = 1e-7;
        /// Solve for ln h instead of h (hhw_exact_correction's comment): the
        /// grid then has a smooth function to follow where h spans many
        /// powers of e, at a small vol of vol or a large u.
        bool logarithm = false;
        /// Prices only: where the two solves of the extrapolation are too far
        /// apart, solve again for ln h, on finer and finer grids (see
        /// hhw_exact_cos_prices). false: this grid and this unknown only.
        bool refine = true;
    };

    /// The smallest vol of vol the PDE is solved for: the calibration's own
    /// lower bound. Below it the solve for h lost its digits (10 bp at 0.01, no
    /// price at 0.001, WP 34 "§ #769"), and the one for ln h can be 37 bp off
    /// without a sign of it where v_0 is far below theta ("§ #854"). The linear
    /// stand-in used there is exact in the limit xi -> 0 only. On the market
    /// point of "§ #769" it is within 0.1 bp of the solve at 0.05, but with kappa and
    /// theta small and T long it is not: 12 bp off a Monte Carlo at v0 0.0202,
    /// kappa 0.0699, theta 0.00203, xi 0.0386, T 14.5. It is refused where
    /// vol_error_estimate() is above 0.3 bp (issue 854).
    inline constexpr Real kHhwExactMinVolOfVol = 0.05;

    /**
     * The exact characteristic function of ln(F_T / F_0) under the T-forward
     * measure in Heston-Hull-White, F_t = S_t e^{-q (T - t)} / P(t, T)
     * (issue 769, WP 34 "§ #769"). No square root of v is approximated.
     *
     * Under the T-forward measure the forward "does not depend explicitly on
     * the short-rate processes" (Grzelak & Oosterlee, "On cross-currency
     * models with stochastic volatility and correlated interest rates",
     * Appl. Math. Finance 19, 2012, §2.2, Lemma 2.2): with
     * s(t) = sigma_r (1 - e^{-a (T - t)}) / a, (ln F, v) follows the
     * two-dimensional diffusion of H1HWCharacteristicFunction's comment. The
     * characteristic function is then the solution of their §2.3's
     * Kolmogorov backward equation (one currency: eta_f = 0; their B_d is
     * -B), which "contains non-affine sqrt(v) terms so that it is
     * non-trivial to find the solution" and which they linearise. A Fourier
     * transform in ln F "removes that variable and leaves a one-dimensional
     * parabolic equation ... with a complex first-order coefficient" (Leung
     * & Lorig 2026, arXiv 2602.00858, §7, for their own models), solved here
     * by finite differences: phi(u) = g(T, v_0), tau = T - t, g(0, v) = 1,
     *
     *   g_tau = 1/2 xi^2 v g_vv
     *         + [kappa (theta - v) - rho_{v,r} xi s sqrt(v)
     *            + iu xi (rho_{S,v} v + rho_{v,r} s sqrt(v))] g_v
     *         + 1/2 iu (iu - 1) (v + 2 rho_{S,r} s sqrt(v) + s^2) g.
     *
     * Writing g = exp(A + C v) h, with A and C Heston's closed form plus
     * 1/2 iu (iu - 1) int s^2, cancels every affine term:
     *
     *   h_tau = 1/2 xi^2 v h_vv + [drift above + xi^2 v C] h_v
     *         + s sqrt(v) [rho_{v,r} xi (iu - 1) C + iu (iu - 1) rho_{S,r}] h,  h(0, v) = 1,
     *
     * so h = 1 when both rates correlations are 0. The unknown solved for is
     * h - 1, not h: next to v = 0, where kappa theta h_v is all there is, the
     * weights of the differences reach M^4 / v_max and the rounding of a
     * solution near 1 came out as noise, 0.3 bp and more at a small xi with
     * v_0 far under theta (issue 852).
     *
     * h itself is a bad unknown at a small xi. Along the mean path of v,
     * ln h is about iu (iu - 1) rho_{S,r} int s sqrt(v): -u^2 rho_{S,r} times a
     * function of v, tens of units from one end of the grid to the other. A
     * cell of the grid then sees h change by a factor, and a Crank-Nicolson
     * step multiplies it by (1 + z / 2) / (1 - z / 2) for e^z, which has the wrong
     * sign past z = 2. `logarithm` solves for w = ln h, the Cole-Hopf
     * transformation read from the linear equation to the one with a squared
     * gradient (E, Han & Jentzen 2017, arXiv 1706.04702, Lemma 4.2, for the
     * heat equation; the terms below are derived here):
     *
     *   w_tau = 1/2 xi^2 v (w_vv + w_v^2) + [drift above + xi^2 v C] w_v
     *         + s sqrt(v) [rho_{v,r} xi (iu - 1) C + iu (iu - 1) rho_{S,r}],  w(0, v) = 0.
     *
     * w is smooth, of order u^2, and the potential is a source. The square is
     * linearised at the slope p of the step's start, w_v^2 = 2 p w_v - p^2 +
     * O(dtau^2): one tridiagonal solve a step, as for h, and second order.
     * The equation is not linear, so noise at the far end of the grid, where
     * the transform is far below its value at v_0, can grow until w
     * overflows; h does not suffer from it. This happens at a large u and on
     * fine grids first.
     *
     * At v = 0 the equation itself, where only kappa theta h_v is left, is
     * the boundary condition, with the Feller condition or without it: it is
     * proved to hold there for the backward Heston equation, and a violated
     * Feller condition "is not critical in the numerical solution" ('t Hout &
     * Toivanen 2015, arXiv 1504.01022, §2.2). It picks the solution with a
     * bounded h_v, that of the process reflected at 0, which the
     * square-root process is when Feller is violated (Lucic 2008, SSRN
     * 1191962, §2). At the far end the drift points out of the domain and
     * h_vv is dropped.
     *
     * Grid in v: v_j = v_max (j / M)^4, clustered at 0 where sqrt(v) bends;
     * v_max covers the variance's law to e^{-8} in its exponential tail.
     * Time: Crank-Nicolson, coefficients at the midpoint, steps graded
     * towards tau = 0 (tau = T (n / N)^2), where C turns.
     *
     * Returns h(T, v_0), one value per u. Every u is independent. Refuses
     * xi < kHhwExactMinVolOfVol.
     */
    std::vector<std::complex<Real>> hhw_exact_correction(const std::vector<Real> &u, const HestonParams &heston,
                                                         const HullWhiteRatesForEquity &rates, Real ttm,
                                                         const HestonHullWhitePdeSettings &settings = {});

    /// phi(u) = E^T[exp(iu ln(F_T / F_0))], hhw_exact_correction times its
    /// closed-form factor.
    std::vector<std::complex<Real>> hhw_exact_characteristic_function(const std::vector<Real> &u,
                                                                      const HestonParams &heston,
                                                                      const HullWhiteRatesForEquity &rates, Real ttm,
                                                                      const HestonHullWhitePdeSettings &settings = {});

    /**
     * European prices under the exact characteristic function by the COS
     * method, as h1hw_cos_prices. The truncation range and the number of
     * terms are read from the linear stand-in (H1LinearHWCharacteristicFunction):
     * they only need to be roughly right, and its cumulants need no PDE.
     *
     * The PDE is solved by blocks of increasing u, up to the first block
     * where both
     * - d = max |phi - phi_linear| satisfies 2 d / (pi u) <= cutoff_tolerance:
     *   the put's cosine coefficients decay as 2 / ((b - a) u^2), so the
     *   terms past u then move a price by at most that much times strike x
     *   discount factor, as long as |phi - phi_linear| does not grow;
     * - |phi_linear(u)| <= e^{-2}: it does not grow from there. The gap is
     *   |phi| times the stand-in's error on ln phi, O(u^2) at most, and
     *   u^2 |phi(u)| peaks at |phi| = e^{-1} for a Gaussian decay, e^{-2}
     *   for an exponential one (Heston's at large u).
     * Beyond, phi is the linear stand-in's, as it is for every u when
     * xi < kHhwExactMinVolOfVol. Where the two never meet, the series stops
     * at the first block whose terms satisfy 4 |phi| / (pi u) <= cutoff_tolerance.
     *
     * The second condition is that of a distribution's transform, which the
     * stand-in's need not be (h1hw_cos_prices' comment): it can fall, turn
     * and grow, up to NaN (issue 840). A put's cosine coefficients are at
     * most 4 / ((b - a) u^2), so the terms that have grown back above the
     * smallest modulus m weigh at most (4 / pi) int (|phi_linear| - m) / u^2
     * du. Once that passes cutoff_tolerance, the series stops at the turn,
     * where |phi_linear| = m, if 4 m / (pi u) <= cutoff_tolerance there.
     * If not, the PDE is solved on from the turn, up to the first block whose
     * last term satisfies 4 |phi| / (pi u) <= cutoff_tolerance: phi is then
     * the model's own, and decays. Below kHhwExactMinVolOfVol there is no PDE
     * to go on with: InvalidInput.
     *
     * The PDE's two solves say how far its grid is from converged: the step
     * is the most that the extrapolation moves a put, in bp of implied vol at
     * the money (one_bp_at_the_money). Above 0.1 bp, unless `refine` is
     * false, the series is solved again for ln h, on the same grid, twice and
     * four times finer, then for h on the last one, until a step is under
     * 0.1 bp; the smallest step is kept. The error left is mostly a small part
     * of the step, which is that of the finer solve alone, but not always: up to
     * 0.23 bp for a step of 0.06, at a T under 0.3 with v_0 far under theta
     * (WP 34 "§ #852").
     * Where every step is above 0.3 bp the grid has not converged and there is
     * no price; nor is there one where a put is outside its no-arbitrage
     * bounds by more than 1 bp, or where the cap on the terms leaves out more
     * than 0.3 bp (cos_truncation_error, issue 851). Below kHhwExactMinVolOfVol
     * there is none where the stand-in may be more than 0.3 bp of vol off
     * (H1LinearHWCharacteristicFunction::vol_error_estimate, issue 854).
     * InvalidInput in every case.
     */
    std::vector<Real> hhw_exact_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                           Real discount_factor, const HestonParams &heston,
                                           const HullWhiteRatesForEquity &rates, bool is_call,
                                           const HestonCOSSettings &settings = {},
                                           const HestonHullWhitePdeSettings &pde = {});

    /// The puts of the same series before the floor at the intrinsic value,
    /// for a caller that takes a missing price for no value instead of an
    /// exception: NaN where the extrapolation moves one of them by more than
    /// 0.3 bp on every grid tried or the terms left out may, or where the stand-in alone is not
    /// accurate enough (xi < kHhwExactMinVolOfVol), and possibly outside their no-arbitrage
    /// bounds. To test with
    /// first_put_outside_its_bounds, which sees both.
    std::vector<Real> hhw_exact_unfloored_puts(Real forward, const std::vector<Real> &strikes, Real ttm,
                                               Real discount_factor, const HestonParams &heston,
                                               const HullWhiteRatesForEquity &rates,
                                               const HestonCOSSettings &settings = {},
                                               const HestonHullWhitePdeSettings &pde = {});

} // namespace quantModeling

#endif
