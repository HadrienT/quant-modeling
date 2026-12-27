#ifndef MODELS_RATES_CHEYETTE_SV_HPP
#define MODELS_RATES_CHEYETTE_SV_HPP

#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/base.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace quantModeling
{

    /// The volatility's parameters. alpha, beta and epsilon are constant on
    /// each bucket [0, ends[0]), [ends[0], ends[1]), ..., the last one open.
    struct CheyetteSvParams
    {
        Real mean_reversion = 0.0; ///< lambda, of the rate
        Real kappa1 = 0.0;         ///< the volatility's mean reversion: linear part
        Real kappa2 = 0.0;         ///< and quadratic part
        Real theta = 1.0;          ///< the level it reverts to
        Real sigma0 = 1.0;         ///< its value today
        std::vector<Time> bucket_ends;
        std::vector<Real> alpha;   ///< the rate's loading: its volatility is alpha sigma
        std::vector<Real> beta;    ///< the volatility's loading on the rate's Brownian motion
        std::vector<Real> epsilon; ///< and on its own
    };

    /**
     * @brief One-factor Cheyette model with a lognormal stochastic volatility
     *        of quadratic drift, on today's curve
     *        (blueprint/wp/39-rates-smile.md §5).
     *
     * Under the risk-neutral measure, r(t) = f(0, t) + x(t), x(0) = y(0) = 0,
     *
     *   dx = (y - lambda x) dt + alpha sigma dW
     *   dy = (alpha^2 sigma^2 - 2 lambda y) dt
     *   dsigma = (kappa1 + kappa2 sigma)(theta - sigma) dt
     *            + sigma (beta dW + epsilon dB),   W and B independent
     *
     * (Sepp & Rakhmonov 2025 in one factor, as written by Brongers 2026,
     * arXiv 2608.29423, eq. 2.16 to 2.19 at L0 = 0). The bonds are
     * CheyetteModel's functions of (x, y): eq. 4.2. The volatility of
     * volatility is sqrt(beta^2 + epsilon^2) and its correlation with the
     * rate beta over that (eq. 4.3). Without it, and with sigma0 = theta, the
     * model is CheyetteModel with sigma_r = alpha theta.
     *
     * alpha and (theta, sigma0) are defined up to one scale, which theta = 1
     * fixes in the paper.
     */
    class CheyetteSvModel final : public IModel
    {
      public:
        /// @throws InvalidInput unless kappa1, kappa2, epsilon >= 0, theta,
        ///         sigma0, alpha > 0, all finite, and the buckets match.
        CheyetteSvModel(CheyetteSvParams params, DiscountCurve discount, DiscountCurve projection);

        /// Single-curve: the projection curve is the discount curve.
        CheyetteSvModel(CheyetteSvParams params, DiscountCurve discount);

        const CheyetteSvParams &params() const { return p_; }
        const DiscountCurve &discount() const { return discount_; }
        const DiscountCurve &projection() const { return projection_; }

        /// The bucket in force just after t.
        std::size_t bucket(Time t) const;

        /// G(t, T) = (1 - e^{-lambda(T-t)}) / lambda.
        Real G(Time t, Time T) const;

        struct State
        {
            Real x = 0.0;
            Real y = 0.0;
            Real integral = 0.0; ///< of x over [0, t]
            Real sigma = 0.0;
        };
        State initial_state() const { return {0.0, 0.0, 0.0, p_.sigma0}; }

        /**
         * @brief One step of length dt inside a bucket: a splitting of weak
         *        order 2 whose sigma stays positive.
         *
         * In Stratonovich form the model has three vector fields: the drift
         * V0, W's V1 = alpha sigma d/dx + beta sigma d/dsigma and B's
         * V2 = epsilon sigma d/dsigma. The step composes their flows
         * symmetrically (Strang 1968; Ninomiya & Victoir 2008 for the
         * principle),
         *
         *   V2 on dt/2, V0 on dt/2, V1 on dt, V0 on dt/2, V2 on dt/2.
         *
         * V1 and V2 are solved exactly. In V0 sigma solves a Riccati equation,
         * in closed form; x, y and the integral of x are then linear in
         * their start, their sources integrated by Simpson's rule.
         */
        class Step
        {
          public:
            Step(const CheyetteSvParams &p, std::size_t bucket, Time dt);

            /// The state after the step, from three independent N(0, 1): W's,
            /// and B's over each half.
            State operator()(State s, double w, double b1, double b2) const
            {
                s.sigma *= std::exp(vol_b_ * b1);
                drift(s);
                const Real shock = std::expm1(vol_w_ * w);
                s.x += s.sigma * (vol_w_ != 0.0 ? alpha_ / beta_ * shock : alpha_sqrt_dt_ * w);
                s.sigma *= 1.0 + shock;
                drift(s);
                s.sigma *= std::exp(vol_b_ * b2);
                return s;
            }

          private:
            /// V0 over dt / 2.
            void drift(State &s) const
            {
                const Real s0 = s.sigma, sm = riccati(s0), s1 = riccati(sm);
                const Real a2 = alpha_ * alpha_, c = -0.5 * alpha_ * beta_;
                const Real D = Dm_ * Dm_, Dm2 = D;
                const Real v0 = a2 * s0 * s0, vm = a2 * sm * sm, v1 = a2 * s1 * s1;
                const Real ym = Dm2 * s.y + t_ / 24.0 * (5.0 * Dm2 * v0 + 8.0 * vm - v1 / Dm2);
                const Real y1 = D * D * s.y + t_ / 6.0 * (D * D * v0 + 4.0 * Dm2 * vm + v1);
                const Real g0 = s.y + c * s0, gm = ym + c * sm, g1 = y1 + c * s1;
                const Real xm = Dm_ * s.x + t_ / 24.0 * (5.0 * Dm_ * g0 + 8.0 * gm - g1 / Dm_);
                const Real x1 = D * s.x + t_ / 6.0 * (D * g0 + 4.0 * Dm_ * gm + g1);
                s.integral += t_ / 6.0 * (s.x + 4.0 * xm + x1);
                s.x = x1;
                s.y = y1;
                s.sigma = s1;
            }
            /// sigma after dt / 4 of V0.
            Real riccati(Real sigma) const { return (num1_ * sigma + num0_) / (den1_ * sigma + den0_); }

            Real alpha_, beta_;
            Real t_;  ///< dt / 2
            Real Dm_; ///< e^{-lambda dt / 4}
            Real vol_w_, vol_b_, alpha_sqrt_dt_;
            Real num0_, num1_, den0_, den1_;
        };

        std::string model_name() const noexcept override { return "CheyetteSvModel"; }

      private:
        CheyetteSvParams p_;
        DiscountCurve discount_;
        DiscountCurve projection_;
    };

} // namespace quantModeling

#endif
