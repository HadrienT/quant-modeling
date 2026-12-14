#ifndef ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP
#define ENGINE_ANALYTIC_HESTON_HULL_WHITE_H1_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <complex>
#include <vector>

namespace quantModeling
{

    /// The Hull-White short rate and its two correlations, as the H1-HW
    /// approximation reads them (the curve itself only sets the forward and
    /// the discount factor: see h1hw_log_forward_characteristic_function).
    struct HullWhiteRatesForEquity
    {
        Real mean_reversion = 0.03; ///< a
        Real sigma = 0.01;          ///< sigma_r
        Real rho_spot = 0.0;        ///< rho_{S,r}
        Real rho_variance = 0.0;    ///< rho_{v,r}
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
