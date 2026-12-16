#ifndef ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP
#define ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <complex>
#include <vector>

namespace quantModeling
{

    /// Which of Grzelak & Oosterlee's affine approximations of
    /// Heston-Hull-White prices a quote: H1-HW (sqrt(v) replaced by its mean,
    /// section 3) or H2-HW (by a Gaussian process with its two moments,
    /// section 4).
    enum class HestonHullWhiteApproximation
    {
        H1,
        H2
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
        /// The approximation calibrate_heston_hull_white prices with.
        HestonHullWhiteApproximation approximation = HestonHullWhiteApproximation::H1;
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

    /// European prices under H2-HW by the COS method, as h1hw_cos_prices.
    std::vector<Real> h2hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                      Real discount_factor, const HestonParams &heston,
                                      const HullWhiteRatesForEquity &rates, bool is_call,
                                      const HestonCOSSettings &settings = {});

    /// European prices under H1-HW by the COS method (cos_prices): one
    /// maturity, several strikes; `forward` = S e^{-qT} / P(0, T),
    /// `discount_factor` = P(0, T).
    std::vector<Real> h1hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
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
