#ifndef QM_MODELS_COMMODITY_SCHWARTZ_SMITH_HPP
#define QM_MODELS_COMMODITY_SCHWARTZ_SMITH_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/base.hpp"

#include <string>

namespace quantModeling
{

    /**
     * @brief Schwartz-Smith (2000) two-factor commodity model, closed forms
     *        (issue #525).
     *
     * ln S_t = chi_t + xi_t, under the risk-neutral measure
     *
     *   d chi = (-kappa chi - lambda_chi) dt + sigma_chi dW_chi
     *   d xi  = mu_xi dt + sigma_xi dW_xi,      dW_chi dW_xi = rho dt,
     *
     * mu_xi being the paper's mu*_xi = mu_xi - lambda_xi and lambda_chi the
     * short-term risk premium, both constant (Schwartz-Smith 2000 section 3,
     * Table 2: lambda_chi 15.7 % on the futures data, 1.4 % on the Enron
     * data). Rates are deterministic and flat (r), so futures and forward
     * prices agree.
     *
     * Futures price for maturity T seen at t, the state (chi_t, xi_t)
     * (equation (9) with T - t for T):
     *
     *   ln F_{T,t} = e^{-kappa (T - t)} chi_t + xi_t + A(T - t),
     *   A(tau) = mu_xi tau - (1 - e^{-kappa tau}) lambda_chi / kappa
     *          + 1/2 [ (1 - e^{-2 kappa tau}) sigma_chi^2 / (2 kappa) + sigma_xi^2 tau
     *                  + 2 (1 - e^{-kappa tau}) rho sigma_chi sigma_xi / kappa ].
     *
     * Seen from 0, ln F_{T,t} is Gaussian with variance (section 3.2)
     *
     *   sigma_X^2(t, T) = e^{-2 kappa (T - t)} (1 - e^{-2 kappa t}) sigma_chi^2 / (2 kappa)
     *                   + sigma_xi^2 t
     *                   + 2 e^{-kappa (T - t)} (1 - e^{-kappa t}) rho sigma_chi sigma_xi / kappa,
     *
     * and F_{T,t} is a martingale, so a European option expiring at t on the
     * futures maturing at T >= t is Black's formula on F_{T,0} with that
     * variance, discounted at r over t. (Section 3.2 prints the mean of
     * ln F_{T,t} without lambda_chi's term of E[chi_t]; with it the mean
     * gives F_{T,0} back. The option formula is not affected: see
     * testFxCommodityLiterature.cpp.)
     */
    class SchwartzSmithModel final : public IModel
    {
      public:
        /// Same order as SchwartzSmithSimModel's, lambda_chi last.
        SchwartzSmithModel(Real s0, Real r, Real chi0, Real kappa, Real sigma_chi, Real mu_xi, Real sigma_xi,
                           Real rho, Real lambda_chi = 0.0);

        Real spot() const { return s0_; }
        Real rate() const { return r_; }
        Real chi0() const { return chi0_; }
        Real xi0() const;
        Real kappa() const { return kappa_; }
        Real sigma_chi() const { return sigma_chi_; }
        Real mu_xi() const { return mu_xi_; }
        Real sigma_xi() const { return sigma_xi_; }
        Real rho() const { return rho_; }
        Real lambda_chi() const { return lambda_chi_; }

        Real discount(Time t) const;

        /// A(tau) of equation (9).
        Real log_futures_drift(Time tau) const;
        /// F_{T,t} given the state at t: e^{e^{-kappa tau} chi + xi + A(tau)}, tau = T - t.
        Real futures_given_state(Real chi, Real xi, Time tau) const;
        /// F_{T,0}, equation (9).
        Real futures(Time T) const;
        /// sigma_X^2(t, T): the variance of ln F_{T,t} seen from 0, t <= T.
        Real log_futures_variance(Time t, Time T) const;
        /// European option expiring at t on the futures maturing at T >= t,
        /// per unit, discounted at r over t.
        Real futures_option(Time t, Time T, Real strike, bool is_call) const;

        std::string model_name() const noexcept override { return "SchwartzSmithModel"; }

      private:
        Real s0_, r_, chi0_, kappa_, sigma_chi_, mu_xi_, sigma_xi_, rho_, lambda_chi_;
    };

} // namespace quantModeling

#endif // QM_MODELS_COMMODITY_SCHWARTZ_SMITH_HPP
