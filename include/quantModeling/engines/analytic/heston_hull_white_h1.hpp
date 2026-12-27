#ifndef ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP
#define ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <complex>
#include <utility>
#include <vector>

namespace quantModeling
{

    /// What prices a Heston-Hull-White quote. Three affine approximations:
    /// Grzelak & Oosterlee's H1-HW (sqrt(v) replaced by its mean, section 3)
    /// or H2-HW (by a Gaussian process with its two moments, section 4), or
    /// H1-HW's linear extension (sqrt(v) replaced by its regression on v,
    /// H1LinearHWCharacteristicFunction, issue 714). And Exact, the model's own
    /// characteristic function by a PDE in v (heston_hull_white_exact.hpp,
    /// issue 769).
    enum class HestonHullWhiteApproximation
    {
        H1,
        H2,
        H1Linear,
        Exact
    };

    /// The Hull-White short rate and its two correlations, as the H1-HW
    /// approximation reads them (the curve itself only sets the forward and
    /// the discount factor: see h1hw_log_forward_characteristic_function).
    struct HullWhiteRatesForEquity
    {
        Real mean_reversion = 0.03; ///< a
        Real sigma = 0.01;          ///< sigma_r
        Real rho_spot = 0.0;        ///< rho_{S,r}
        Real rho_variance = 0.0;    ///< rho_{v,r}
        /// What calibrate_heston_hull_white prices the result with: the
        /// exact route since issue 769 (WP 34 "§ #769").
        HestonHullWhiteApproximation approximation = HestonHullWhiteApproximation::Exact;
    };

    /**
     * The characteristic function of ln(F_T / F_0) under the T-forward
     * measure, F_t = S_t e^{-q (T - t)} / P(t, T), in Grzelak & Oosterlee's
     * H1-HW approximation of Heston-Hull-White ("On the Heston model with
     * stochastic interest rates", SIAM J. Financial Math. 2, 2011, section 3,
     * and its full correlation matrix, Appendix C; the forward-measure form
     * of Grzelak & Oosterlee, Appl. Math. Finance 19, 2012, eq. 34).
     *
     * Under the T-forward measure, with B(t) = (1 - e^{-a (T - t)}) / a,
     *   d ln F = -1/2 (v + 2 rho_{S,r} sigma_r B sqrt(v) + sigma_r^2 B^2) dt
     *            + sqrt(v) dW_S + sigma_r B dW_r,
     *   dv     = (kappa (theta - v) - rho_{v,r} xi sigma_r B sqrt(v)) dt + xi sqrt(v) dW_v,
     * and d<ln F, v> = xi (rho_{S,v} v + rho_{v,r} sigma_r B sqrt(v)) dt. The
     * three sqrt(v) terms are what keeps the model from being affine; H1-HW
     * replaces each by phi(t) = E[sqrt(v_t)] (heston_expected_sqrt_variance, under the
     * risk-neutral measure as in the paper's (3.1)). The result is Heston's
     * function times a correction, tau = T - t:
     *
     *   ln phi_H1HW(u) = ln phi_Heston(u)
     *     + 1/2 iu (iu - 1) (sigma_r^2 int_0^T B^2 + 2 rho_{S,r} sigma_r int_0^T B phi)
     *     + (iu - 1) rho_{v,r} xi sigma_r int_0^T C(u, tau) B(tau) phi(T - tau) dtau,
     *
     * C(u, tau) Heston's Riccati solution (the coefficient of v_0). With
     * rho_{S,r} = rho_{v,r} = 0 it is exact (Heston on the forward times an
     * independent log-normal bond); otherwise it is an approximation, which
     * the paper finds small on implied vols and tests/testHestonHullWhite.cpp
     * measures against the Monte-Carlo model.
     *
     * The curve enters only through F_0 and P(0, T): a call is P(0, T)
     * E^T[(F_T - K)^+], whatever the Hull-White fit to the curve.
     */
    class H1HWCharacteristicFunction
    {
      public:
        H1HWCharacteristicFunction(const HestonParams &heston, const HullWhiteRatesForEquity &rates, Real ttm);

        std::complex<Real> operator()(Real u) const;

      private:
        HestonParams heston_;
        HullWhiteRatesForEquity rates_;
        Real ttm_;
        Real int_b2_ = 0.0;         ///< int_0^T B^2
        Real int_b_phi_ = 0.0;      ///< int_0^T B phi
        std::vector<Real> tau_;     ///< quadrature nodes of the rho_{v,r} integral
        std::vector<Real> w_b_phi_; ///< weight x B(tau) x phi(T - tau)
    };

    /**
     * The same characteristic function in Grzelak & Oosterlee's H2-HW
     * approximation (SIAM J. Financial Math. 2, 2011, section 4): sqrt(v) in
     * the cross terms is replaced not by its mean but by a Gaussian process
     * y driven by the variance's own Brownian motion,
     *
     *   dy = mu(t) dt + psi(t) dW_v,  y_0 = sqrt(v_0),
     *   mu = d/dt E[sqrt(v_t)],  psi^2 = d/dt Var[sqrt(v_t)]   (their 4.7-4.8),
     *
     * which matches sqrt(v_t)'s first two moments at every t. The moments are
     * the exact ones here (E[sqrt(v)] from heston_expected_sqrt_variance, E[v]
     * in closed form), not the paper's normal approximation (4.9), which is
     * undefined once 4 kappa theta / xi^2 < 1/2 (BENCHOP-SLV problem 3:
     * 0.08); psi^2 is floored at 0 where Var[sqrt(v)] decreases.
     *
     * The state (ln F, v, y) is affine. With E(u, tau) the coefficient of y
     * and C(u, tau) Heston's of v (tau = T - t), the paper's Lemma 4.2 under
     * the T-forward measure and extended to rho_{v,r} reads
     *
     *   dE/dtau = sigma_r B (rho_{S,r} iu (iu - 1) + rho_{v,r} xi (iu - 1) C)
     *             + psi (rho_{S,v} iu + xi C) E,                    E(0) = 0,
     *   ln phi_H2HW(u) = ln phi_Heston(u) + 1/2 iu (iu - 1) sigma_r^2 int_0^T B^2
     *     + int_0^T [ E[sqrt(v_{T-tau})] dE/dtau + 1/2 psi^2 E^2
     *                 + rho_{v,r} sigma_r B psi iu E ] dtau,
     *
     * after an integration by parts that trades mu for E[sqrt(v)]. With
     * psi = 0 it is H1-HW (H1HWCharacteristicFunction); with rho_{v,r} = 0 it
     * is the paper's Lemma 4.2 (their dW^sigma is our dW_v, zeta =
     * rho_{S,v}). E is integrated by the exponential trapezoid rule (the
     * psi xi C E term is stiff at large u) on a mesh graded towards both
     * ends, tau = T (s - sin(2 pi s) / (2 pi)): C turns within ~1 / |D| of
     * tau = 0, and the moments of sqrt(v) move fastest near t = 0.
     */
    class H2HWCharacteristicFunction
    {
      public:
        /// `intervals`: the mesh of the E and A integrals (2nd order; the
        /// default keeps the price within 1e-8 relative on the tests' cases).
        H2HWCharacteristicFunction(const HestonParams &heston, const HullWhiteRatesForEquity &rates, Real ttm,
                                   std::size_t intervals = 128);

        std::complex<Real> operator()(Real u) const;

        /// psi(t)^2 = d/dt Var[sqrt(v_t)] before the floor at 0, exposed for
        /// the tests (psi(0)^2 = xi^2 / 4 by Ito's lemma on sqrt(v)).
        static Real sqrt_variance_variance_rate(const HestonParams &heston, Real t);

      private:
        HestonParams heston_;
        HullWhiteRatesForEquity rates_;
        Real ttm_;
        Real int_b2_ = 0.0;     ///< int_0^T B^2
        std::vector<Real> tau_; ///< mesh nodes, 0 to T
        std::vector<Real> b_;   ///< B(tau)
        std::vector<Real> phi_; ///< E[sqrt(v_{T - tau})]
        std::vector<Real> psi_; ///< psi(T - tau)
    };

    /**
     * H1-HW with sqrt(v_t) replaced not by its mean but by its least-squares
     * regression on v_t (issue 714):
     *
     *   sqrt(v_t) ~ a(t) + b(t) v_t,  b = Cov(sqrt(v_t), v_t) / Var(v_t),
     *   a = E[sqrt(v_t)] - b E[v_t],
     *
     * the L2 projection of sqrt(v_t) on span{1, v_t} under the risk-neutral
     * law of v (heston_sqrt_variance_moments), where H1-HW projects on the
     * constants only (Grzelak & Oosterlee 2011, §3: "project the non-affine
     * terms on their first moments"; b = 0 is H1-HW). The three sqrt(v)
     * terms of H1HWCharacteristicFunction's dynamics stay affine, now with a
     * v part: with s = sigma_r B(tau),
     *
     *   dC/dtau = 1/2 iu (iu - 1) (1 + 2 rho_{S,r} s b)
     *             - (kappa + rho_{v,r} xi s b - iu xi (rho_{S,v} + rho_{v,r} s b)) C + 1/2 xi^2 C^2,
     *   dA/dtau = 1/2 iu (iu - 1) (s^2 + 2 rho_{S,r} s a)
     *             + (kappa theta + (iu - 1) rho_{v,r} xi s a) C,
     *   phi(u) = exp(A(T) + C(T) v_0),  a, b at t = T - tau.
     *
     * The Riccati equation in C has time-dependent coefficients: it is
     * stepped exactly with its coefficients frozen at each interval's
     * midpoint (the Bernoulli form of the constant-coefficient Riccati
     * solution, stable at any u), on a mesh graded towards both ends,
     * tau = T (s - sin(2 pi s) / (2 pi)); the C part of A is integrated
     * exactly on each interval, the rest by Gauss-Legendre. That is second
     * order in the mesh; ln phi is extrapolated from n and 2n intervals
     * (Richardson), ln phi_{2n} + (ln phi_{2n} - ln phi_n) / 3. The default
     * n = 12 (36 intervals in all) is within 0.025 bp of implied vol of
     * 1024 plain intervals on every case of WP 34 "§ #714" (measured
     * 2026-12-17; 64 plain intervals: 0.12 bp, at 0.35 us per interval and
     * u, which sets the calibration's cost).
     *
     * Where rho_{S,r} < 0, b is capped at 1 / (2 |rho_{S,r}| s), which keeps
     * the coefficient of v in the forward's instantaneous variance,
     * 1 + 2 rho_{S,r} s b, non-negative (the exact one, v + 2 rho_{S,r} s
     * sqrt(v) + s^2, grows with v for v > (rho_{S,r} s)^2; an uncapped
     * regression near t = 0 at small v_0 can make it decrease). b = 0 at
     * rho_{S,r} = rho_{v,r} = 0 changes nothing: the function is then exact,
     * as H1-HW's.
     *
     * Measured against the Monte-Carlo model (WP 34 "§ #714"): within
     * 2.1 bp of implied vol on SPY-like cases where H1-HW misses by up to
     * 23 bp, within 2.2 bp on Grzelak-Oosterlee's Table 4.1 (H1-HW 25 bp),
     * within 7.4 bp at xi = 1 (#616, H1-HW 44 bp). It does not close
     * BENCHOP-SLV 3, whose Feller ratio is 0.04: -31 to -23 bp at
     * (rho_{S,r}, rho_{v,r}) = (-0.5, 0.5), where H1-HW misses by -152 to
     * -117 bp, and +7 to +22 bp at (0.5, -0.5) (H1-HW +84 to +115 bp): no
     * linear function of v follows sqrt(v) there, which is why the
     * calibration ends on the exact route (heston_hull_white_exact.hpp).
     */
    class H1LinearHWCharacteristicFunction
    {
      public:
        /// `intervals`: n, the coarser of the two meshes; `extrapolate`
        /// false prices on n plain intervals (the tests' reference).
        H1LinearHWCharacteristicFunction(const HestonParams &heston, const HullWhiteRatesForEquity &rates, Real ttm,
                                         std::size_t intervals = 12, bool extrapolate = true);

        std::complex<Real> operator()(Real u) const;

        /// (a, b) of the regression of sqrt(v_t) on v_t, uncapped, exposed
        /// for the tests; at t = 0 the tangent of sqrt at v_0.
        static std::pair<Real, Real> sqrt_variance_regression(const HestonParams &heston, Real t);

        /**
         * How far from the model's the implied vol at the money may be, read
         * from the moments of v alone: an estimate, from above (issue 854).
         * With e_t = sqrt(v_t) - a - b v_t the regression's residual and D(t)
         * = (1 - e^{-kappa (T - t)}) / kappa, the stand-in drops
         *
         *   2 rho_{S,r} int s e dt         from the variance of ln F,
         *   rho_{v,r} xi int s e D dt      from int v dt (the drift of v),
         *
         * and as much times 1 / sqrt(V) for the covariance of ln F and v. e_t
         * has mean 0: only its part tied to the path moves a price, so its
         * standard deviation in place of e_t, with no cancellation in time,
         * counts too much. The time mesh's error on V = Var(ln F), known in
         * closed form up to one integral, is added; dV is worth dV / (2 sqrt(V T))
         * of vol. Derived here; measured in WP 34 "§ #854".
         */
        Real vol_error_estimate() const;

      private:
        struct Mesh
        {
            std::vector<Real> h; ///< interval lengths, from tau = 0
            std::vector<Real> s; ///< sigma_r B at the midpoints
            std::vector<Real> a; ///< a at the midpoints
            std::vector<Real> b; ///< b at the midpoints, capped
        };
        Mesh mesh(std::size_t intervals) const;
        std::complex<Real> log_phi(Real u, const Mesh &m) const; ///< without the smooth part

        HestonParams heston_;
        HullWhiteRatesForEquity rates_;
        Real ttm_;
        Real int_smooth_ = 0.0; ///< int_0^T (s^2 + 2 rho_{S,r} s a) dtau
        Mesh coarse_, fine_;    ///< n and 2n intervals (fine_ empty without extrapolation)
    };

    /// Thrown by h1hw_cos_prices, h1linear_hw_cos_prices and h2hw_cos_prices
    /// where the approximation is not a distribution and gives no price; the
    /// message names the regime (issue 829).
    struct HestonHullWhiteApproximationRefused : InvalidInput
    {
        using InvalidInput::InvalidInput;
    };

    /**
     * European prices under H1-HW by the COS method (cos_prices): one
     * maturity, several strikes; `forward` = S e^{-qT} / P(0, T),
     * `discount_factor` = P(0, T).
     *
     * An affine approximation need not be a distribution (issue 829). Its
     * stand-in for sqrt(v) stays at some m > 0 when v reaches 0, where the
     * model's is 0. At v = 0, with s = sigma_r B, the approximate dynamics
     * then give ln F and v the instantaneous covariance matrix
     *
     *   [ s^2 + 2 rho_{S,r} s m   xi rho_{v,r} s m ]
     *   [ xi rho_{v,r} s m        0                ],
     *
     * which is not positive semi-definite when rho_{v,r} != 0 or s < -2
     * rho_{S,r} m (Grzelak & Oosterlee 2011's own matrix, (A.1), is not
     * either where sigma_t < rho_{x,r}^2 E[sqrt(sigma_t)]^2). For H1-HW it
     * reads on the transform at large u, from C ~ -(u / xi) (sqrt(1 -
     * rho_{S,v}^2) + i rho_{S,v}) (derived here, checked against the ODEs):
     *
     *   ln|phi(u)| ~ -sqrt(1 - rho_{S,v}^2) (v_0 + kappa theta T) / xi u - 1/2 Q u^2,
     *   Q = int_0^T s^2 + 2 (rho_{S,r} - rho_{S,v} rho_{v,r}) s E[sqrt(v_t)] dt,
     *
     * up to a term in rho_{v,r} sigma_r u.
     * Q < 0 is common (any equity with rho_{S,r} < 0) and harmless while
     * |phi| is negligible before the square takes over. A large vol of vol
     * and a long maturity bring the turn to where |phi| still counts: the
     * series then sums terms that grow, 3e20 for a call on 120.
     *
     * The three functions return the price as long as those terms, and a put
     * outside its no-arbitrage bounds, are worth less than 1 bp of implied
     * vol at the money (strike x discount factor x 1e-4 sqrt(T / 2 pi)).
     * They stop the series at the turn when it has converged there to the
     * same 1 bp, and throw HestonHullWhiteApproximationRefused otherwise.
     * That is a test of the transform, not of the approximation's error: a
     * genuine distribution can be the wrong one (WP 34 "§ #829").
     */
    std::vector<Real> h1hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                      Real discount_factor, const HestonParams &heston,
                                      const HullWhiteRatesForEquity &rates, bool is_call,
                                      const HestonCOSSettings &settings = {});

    /// European prices under the linear stand-in by the COS method, as
    /// h1hw_cos_prices, refusal included.
    std::vector<Real> h1linear_hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                             Real discount_factor, const HestonParams &heston,
                                             const HullWhiteRatesForEquity &rates, bool is_call,
                                             const HestonCOSSettings &settings = {});

    /// European prices under H2-HW by the COS method, as h1hw_cos_prices,
    /// refusal included.
    std::vector<Real> h2hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                      Real discount_factor, const HestonParams &heston,
                                      const HullWhiteRatesForEquity &rates, bool is_call,
                                      const HestonCOSSettings &settings = {});

    /// The interval of rho_{S,v} that keeps the correlation matrix of
    /// (S, v, r) positive semi-definite given rho_{S,r} and rho_{v,r}:
    /// rho_{S,r} rho_{v,r} -/+ sqrt((1 - rho_{S,r}^2) (1 - rho_{v,r}^2)).
    struct CorrelationInterval
    {
        Real lo = -1.0, hi = 1.0;
    };
    CorrelationInterval spot_variance_correlation_interval(Real rho_spot_rate, Real rho_variance_rate);

} // namespace quantModeling

#endif
