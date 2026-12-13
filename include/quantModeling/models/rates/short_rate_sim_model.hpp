#ifndef QM_MODELS_RATES_SHORT_RATE_SIM_MODEL_HPP
#define QM_MODELS_RATES_SHORT_RATE_SIM_MODEL_HPP

#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/rates/cir.hpp"
#include "quantModeling/models/rates/hull_white.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/rates/short_rate_model.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/special_functions.hpp"

#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Any one-factor short-rate model (Vasicek, CIR, Hull-White) as a
     *        script model (WP 26 P3): the catalogue's caplets, caps, floors
     *        and bond options become scripts on it.
     *
     * Exact transitions, not Euler, which was biased at first order (#517):
     * - Vasicek and Hull-White (constant theta, so Vasicek with b = theta/a):
     *   (r(t), the integral of r) is jointly Gaussian given r(s), drawn
     *   exactly from two gaussians per step, on the event dates only;
     * - CIR: r(t) | r(s) is a scaled non-central chi-square, drawn exactly by
     *   inversion from one gaussian per step, on a grid of steps no longer
     *   than `max_dt` (1/252 year by default) for the integral, taken by
     *   trapezes (second order in the step). The draw is exact below Feller
     *   too.
     * The numeraire is exp(integral of r dt). At each event the discount
     * factors that the script's df() asks for come from the model's
     * closed-form zero-coupon bond, P(t, T, r_t). spot() reads the short
     * rate.
     *
     * Prices only (T = Real): the models have no adjoint form, and the
     * engine gave no greeks.
     */
    class ShortRateSimModel final : public ISimulationModel<Real>
    {
      public:
        explicit ShortRateSimModel(std::shared_ptr<const IShortRateModel> model, Time max_dt = 1.0 / 252.0)
            : model_(std::move(model)), max_dt_(max_dt)
        {
            if (!model_)
                throw InvalidInput("ShortRateSimModel: no short-rate model");
            if (!(max_dt_ > 0.0))
                throw InvalidInput("ShortRateSimModel: max_dt must be positive");
            cir_ = dynamic_cast<const CIRModel *>(model_.get());
            if (!cir_ && !dynamic_cast<const VasicekModel *>(model_.get()) &&
                !dynamic_cast<const HullWhiteModel *>(model_.get()))
                throw InvalidInput("ShortRateSimModel: " + model_->model_name() + " has no exact transition here");
        }

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            refuse_step_monitors(defline, "ShortRateSimModel");
            for (const SampleDef &def : defline)
                if (!def.forward_mats.empty())
                    throw InvalidInput("ShortRateSimModel: no forward lookups (df() only)");
            timeline_ = canonical_timeline(product_timeline);
            // The Gaussian step is exact over any interval: the event dates suffice.
            sim_timeline_ = cir_ ? add_monitoring_steps(timeline_, max_dt_) : timeline_;
            defline_ = defline;
            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return sim_timeline_.size() * factors(); }
        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, factors(), factors()};
        }

        void generate_path(std::span<const double> gaussians, Scenario<Real> &path) const override
        {
            Real r = model_->r0();
            Real integral = 0.0;
            Time t = 0.0;
            const std::size_t f = factors();
            for (std::size_t k = 0; k < sim_timeline_.size(); ++k)
            {
                const Time dt = sim_timeline_[k] - t;
                if (cir_)
                {
                    const Real r_old = r;
                    r = cir_step(r, dt, gaussians[k * f]);
                    integral += 0.5 * (r_old + r) * dt;
                }
                else
                    gaussian_step(r, integral, dt, gaussians[k * f], gaussians[k * f + 1]);
                t = sim_timeline_[k];

                const std::ptrdiff_t event = event_index_of_step_[k];
                if (event < 0)
                    continue;
                Sample<Real> &smp = path[static_cast<std::size_t>(event)];
                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                smp.spots.assign(1, r);
                smp.numeraire = std::exp(integral);
                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t m = 0; m < def.discount_mats.size(); ++m)
                    smp.discounts[m] = model_->zcb_price(t, def.discount_mats[m], r);
            }
        }

        std::unique_ptr<ISimulationModel<Real>> clone() const override
        {
            return std::make_unique<ShortRateSimModel>(*this);
        }

        const std::vector<Real *> &parameters() const override { return no_params_; }
        const std::vector<std::string> &parameter_labels() const override { return no_labels_; }

      private:
        std::size_t factors() const { return cir_ ? 1 : 2; }

        /// r(s + dt) | r(s) = c chi2'(d, r(s) e^{-a dt} / c), c = sigma^2 (1 - e^{-a dt}) / (4a),
        /// d = 4ab / sigma^2, drawn at the gaussian z's quantile.
        Real cir_step(Real r, Time dt, double z) const
        {
            const Real a = model_->mean_reversion(), b = model_->long_term_rate(), s = model_->volatility();
            const Real c = s * s * -std::expm1(-a * dt) / (4.0 * a);
            const Real d = 4.0 * a * b / (s * s);
            return c * noncentral_chi2_quantile_from_normal(z, d, std::max(r, Real(0.0)) * std::exp(-a * dt) / c);
        }

        /// (r(s + dt), the integral of r over the step) | r(s), jointly Gaussian
        /// for dr = a(b - r) dt + sigma dW, from two independent gaussians.
        void gaussian_step(Real &r, Real &integral, Time dt, double z1, double z2) const
        {
            const Real a = model_->mean_reversion(), b = model_->long_term_rate(), s = model_->volatility();
            const Real x = a * dt;
            const Real one_m_e = -std::expm1(-x), one_m_e2 = -std::expm1(-2.0 * x);
            const Real var_r = s * s * one_m_e2 / (2.0 * a);
            const Real cov = s * s * one_m_e * one_m_e / (2.0 * a * a);
            // Var of the integral = sigma^2 g(a dt) / a^3, g(x) = x - 2(1 - e^-x) + (1 - e^-2x)/2,
            // by its series below x = 1, where the three terms cancel.
            Real g = 0.0;
            if (x < 1.0)
            {
                Real term = x * x * x / 6.0, p2 = 4.0; // x^n / n! and 2^(n-1), from n = 3
                for (int n = 3; n < 40; ++n)
                {
                    const Real add = ((n % 2 == 1) ? 1.0 : -1.0) * (p2 - 2.0) * term;
                    g += add;
                    if (std::abs(add) <= 1e-17 * std::abs(g))
                        break;
                    term *= x / static_cast<Real>(n + 1);
                    p2 *= 2.0;
                }
            }
            else
                g = x - 2.0 * one_m_e + 0.5 * one_m_e2;
            const Real var_i = s * s * g / (a * a * a);
            const Real mean_i = b * dt + (r - b) * one_m_e / a;
            const Real sd_r = std::sqrt(var_r);
            const Real rest = std::sqrt(std::max(var_i - cov * cov / var_r, Real(0.0)));
            integral += mean_i + cov / sd_r * z1 + rest * z2;
            r = b + (r - b) * (1.0 - one_m_e) + sd_r * z1;
        }

        std::shared_ptr<const IShortRateModel> model_; ///< immutable: clones share it
        const CIRModel *cir_ = nullptr;                ///< model_ as CIR, or null for the Gaussian models
        Time max_dt_;
        TimeLine timeline_, sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        std::vector<Real *> no_params_;
        std::vector<std::string> no_labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_RATES_SHORT_RATE_SIM_MODEL_HPP
