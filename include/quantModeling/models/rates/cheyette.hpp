#ifndef MODELS_RATES_CHEYETTE_HPP
#define MODELS_RATES_CHEYETTE_HPP

#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/base.hpp"

#include <string>

namespace quantModeling
{

    /**
     * @brief One-factor Cheyette (quasi-Gaussian) model with a constant
     *        volatility, on today's curve (blueprint/wp/39-rates-smile.md).
     *
     * The HJM models whose forward-rate volatility is sigma_r(t) e^{-a(T-t)}
     * have a Markov state of two variables whatever sigma_r depends on
     * (Cheyette 1992; Ritchken & Sankarasubramanian 1995). Under the
     * risk-neutral measure, with r(t) = f(0, t) + x(t) and x(0) = y(0) = 0,
     *
     *   dx = (y - a x) dt + sigma_r dW,   dy = (sigma_r^2 - 2 a y) dt,
     *   P(t, T | x, y) = P(0, T) / P(0, t) exp(-G x - G^2 y / 2),
     *   G = (1 - e^{-a(T-t)}) / a
     *
     * (Brongers 2026, arXiv 2608.29423, eq. 2.17, 2.18 at L0 = 0, and 4.2).
     *
     * Here sigma_r is a constant: y is then deterministic and the model is
     * Hull-White, which is what checks it (tests/testCheyette.cpp). y is
     * still carried as a state, never replaced by its closed form: a
     * volatility that depends on the state makes it path dependent, and
     * nothing else in the formulas above changes.
     *
     * Multi-curve: the projection curve keeps a deterministic spread to the
     * discount curve, as in HullWhiteCurveModel. a may be zero or negative
     * (every function of a is stable there; a = 0 is Ho-Lee).
     */
    class CheyetteModel final : public IModel
    {
      public:
        /// @throws InvalidInput unless sigma > 0 and both are finite.
        CheyetteModel(Real mean_reversion, Real sigma, DiscountCurve discount, DiscountCurve projection);

        /// Single-curve: the projection curve is the discount curve.
        CheyetteModel(Real mean_reversion, Real sigma, DiscountCurve discount);

        Real mean_reversion() const { return a_; }
        Real sigma() const { return sigma_; }
        const DiscountCurve &discount() const { return discount_; }
        const DiscountCurve &projection() const { return projection_; }

        /// G(t, T) = (1 - e^{-a(T-t)}) / a.
        Real G(Time t, Time T) const;

        /// P(t, T) given the state (x, y) at t.
        Real zcb(Time t, Time T, Real x, Real y) const;

        struct State
        {
            Real x = 0.0;
            Real y = 0.0;
            Real integral = 0.0; ///< of x over [0, t]: the bank account is exp(integral) / P(0, t)
        };

        /**
         * @brief The law of a step of length dt from any state, the
         *        volatility held at sigma over the step.
         *
         * Given (x, y) at its start, (x', the integral of x) is Gaussian and
         * y' is known: with D = e^{-a dt}, G = (1 - D) / a and
         * J = int_0^dt G(u)^2 du,
         *
         *   y'         = D^2 y + sigma^2 G (1 + D) / 2
         *   E[x']      = D x + D G y + sigma^2 G^2 / 2
         *   E[int x]   = G x + G^2 y / 2 + sigma^2 J / 2
         *   Var[x']    = sigma^2 G (1 + D) / 2
         *   Var[int x] = sigma^2 J,   Cov = sigma^2 G^2 / 2.
         *
         * So a step of any length is exact here: no time-step bias.
         */
        class Step
        {
          public:
            Step(Real mean_reversion, Real sigma, Time dt);

            /// The state after the step, from two independent N(0, 1).
            State operator()(const State &s, double z1, double z2) const
            {
                return {decay_ * s.x + decay_ * G_ * s.y + mean_x_ + sd_x_ * z1,
                        decay_ * decay_ * s.y + gain_y_,
                        s.integral + G_ * s.x + 0.5 * G_ * G_ * s.y + mean_i_ + cross_ * z1 + rest_ * z2};
            }

          private:
            Real decay_, G_;
            Real gain_y_, mean_x_, mean_i_;
            Real sd_x_, cross_, rest_; ///< Cholesky factor of the covariance of (x', int x)
        };
        Step step(Time dt) const { return {a_, sigma_, dt}; }

        std::string model_name() const noexcept override { return "CheyetteModel"; }

      private:
        Real a_;
        Real sigma_;
        DiscountCurve discount_;
        DiscountCurve projection_;
    };

} // namespace quantModeling

#endif
