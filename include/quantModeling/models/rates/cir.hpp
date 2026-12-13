#ifndef MODELS_RATES_CIR_HPP
#define MODELS_RATES_CIR_HPP

#include "quantModeling/models/rates/short_rate_model.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{

    /**
     * @brief Cox-Ingersoll-Ross (1985) short-rate model.
     *
     *   dr(t) = a (b − r(t)) dt + σ √r(t) dW(t)
     *
     * Square-root diffusion: rates stay non-negative. When the Feller
     * condition 2ab ≥ σ² holds they never reach 0; when it fails, as
     * calibrated parameters often do, r touches 0 and reflects instantly,
     * and the closed forms below stay exact (#544).
     *
     * Closed forms for zero-coupon bond prices P(t, T | r) and for European
     * options on them (CIR 1985, through the non-central chi-square; Brigo &
     * Mercurio 2006 eq. 3.78), hence analytic caplets and caps.
     */
    struct CIRModel final : public IShortRateModel
    {
        /**
         * @param a     Mean-reversion speed (a > 0).
         * @param b     Long-term mean rate (b > 0).
         * @param sigma Volatility (σ > 0).
         * @param r0    Initial short rate r(0) ≥ 0.
         * @throws InvalidInput unless a, b, σ > 0 and r0 ≥ 0 (2ab < σ² is allowed).
         */
        CIRModel(Real a, Real b, Real sigma, Real r0);

        // ── IShortRateModel interface ────────────────────────────────────────

        Real r0() const override { return r0_; }
        Real mean_reversion() const override { return a_; }
        Real long_term_rate() const override { return b_; }
        Real volatility() const override { return sigma_; }

        Real zcb_price(Time T) const override;
        Real zcb_price(Time t, Time T, Real r_t) const override;

        /// European option on P(T_option, T_bond), strike K (Brigo-Mercurio 3.78).
        Real bond_option_price(bool is_call, Real K, Time T_option, Time T_bond) const override;

        /// CIR Euler step with reflection to keep r ≥ 0.
        Real euler_step(Real r, Real t, Real dt, Real dW) const override;

        std::string model_name() const noexcept override { return "CIRModel"; }

        // ── Helpers (public for testing) ─────────────────────────────────────

        /// γ = √(a² + 2σ²)
        Real gamma() const;

        /// B(τ) for CIR
        Real B(Real tau) const;

        /// A(τ) for CIR
        Real A(Real tau) const;

        /// ln A(τ), computed in the log domain (see cir.cpp; #594)
        Real log_A(Real tau) const;

        /// Check Feller condition 2ab ≥ σ²
        bool feller_satisfied() const;

      private:
        Real a_, b_, sigma_, r0_;
    };

} // namespace quantModeling

#endif
