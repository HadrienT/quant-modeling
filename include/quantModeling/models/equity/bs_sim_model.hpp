#ifndef QM_MODELS_EQUITY_BS_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_BS_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/equity/knock_out.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Single-asset Black-Scholes for the timeline simulation
     *        architecture — a flat rate, or a bootstrapped term structure.
     *
     * GBM has an exact transition density, so the simulation timeline is just
     * the product's event dates — no intermediate Euler steps. One standard
     * normal is drawn per event date with t > 0.
     *
     * With a flat rate r:
     *   S(t_i) = S(t_{i-1}) exp((r - q - 0.5 sigma^2) dt + sigma sqrt(dt) Z_i)
     *   numeraire(t_i)   = exp(r t_i)          (deflator = 1/numeraire)
     *   discount(t_i, T) = exp(-r (T - t_i))
     *   forward(t_i, T)  = S(t_i) exp((r - q)(T - t_i))
     *
     * With a DiscountCurve, r is replaced everywhere by the curve's own
     * forward rate: the drift over one step is the curve's forward rate
     * integrated over that step, `ln DF(t_{i-1}) - ln DF(t_i)`, so a path
     * grows consistently with *today's* term structure instead of a single
     * flat number. The curve itself is always double, non-owning, and not a
     * differentiable parameter here (its own risk -- the "superbucket" --
     * is blueprint/wp/17-aad.md §11, later and harder).
     *
     * With a ForwardCurve (set_forward_curve, WP 32 F2), each step's drift is
     * the curve's carry over it, (c_k + r − q − σ²/2) Δt with r and q
     * parallel shifts (curve_carry.hpp), and discounting reads its DF(t).
     *
     * s0_, r_, q_, sigma_ are T: with T = aad::Number, every one of them is a
     * differentiable model parameter (blueprint §6.2). Everything that does
     * NOT depend on a parameter -- the timeline, dt, the gaussian draws --
     * stays double (blueprint's table in §6.1). Every call to exp/log/sqrt on
     * a T is unqualified (`using std::exp;` below) so that, for T = Number,
     * argument-dependent lookup finds aad::exp instead of the double-only
     * std::exp -- see blueprint §5.5: std::exp(Number) does not compile
     * (Number's conversion to double is explicit), which is the *safe*
     * failure mode of forgetting this.
     */
    template <class T = Real>
    class BlackScholesSimModel final : public ISimulationModel<T>
    {
      public:
        BlackScholesSimModel(T s0, T r, T q, T sigma)
            : s0_(s0), r_(r), q_(q), sigma_(sigma)
        {
            set_param_pointers();
        }

        BlackScholesSimModel(T s0, const DiscountCurve &curve, T q, T sigma)
            : s0_(s0), q_(q), sigma_(sigma), curve_(&curve)
        {
            set_param_pointers();
        }

        explicit BlackScholesSimModel(const ILocalVolModel &m)
            : s0_(m.spot0()), r_(m.rate_r()), q_(m.yield_q()), sigma_(m.vol_sigma())
        {
            set_param_pointers();
        }

        /// The book's trap, closed: params_ caches pointers into *this*
        /// object's own s0_/r_/q_/sigma_, so a naive compiler-generated copy
        /// would leave the copy's params_ pointing at the ORIGINAL's members
        /// -- clone() would then hand back a model whose sensitivities are
        /// silently computed against the wrong object. Recomputing the
        /// pointers in a hand-written copy constructor is the fix.
        BlackScholesSimModel(const BlackScholesSimModel &other)
            : s0_(other.s0_), r_(other.r_), q_(other.q_), sigma_(other.sigma_), curve_(other.curve_), carry_(other.carry_), labels_(other.labels_), timeline_(other.timeline_), defline_(other.defline_), steps_(other.steps_), sim_dim_(other.sim_dim_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return 1; }

        bool set_forward_curve(const ForwardCurve &curve) override
        {
            if (curve_)
                return false; // one term structure: the discount curve's, or this one
            carry_.emplace(curve);
            set_param_pointers(); // the pillar shifts (WP 32 F3)
            return true;
        }

        void init(const TimeLine &product_timeline,
                  const std::vector<SampleDef> &defline) override
        {
            using std::exp;
            using std::log;
            using std::sqrt;

            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            check_barrier_assets(defline_, 1, "BlackScholesSimModel");

            const T mu = r_ - q_ - 0.5 * sigma_ * sigma_; // flat-rate case only
            if (carry_)
            {
                carry_->set_steps(timeline_);
                carry_->set_events(timeline_, defline_);
            }
            steps_.clear();
            sim_dim_ = 0;
            Time t_prev = 0.0;
            Real log_df_prev = 0.0; // ln DF(0) = 0 -- the curve is always double
            for (std::size_t i = 0; i < timeline_.size(); ++i)
            {
                const Time t = timeline_[i];
                Step s;
                s.t = t;
                s.draws = (t > TIMELINE_EPS);
                if (s.draws)
                {
                    const Time dt = t - t_prev;
                    if (carry_)
                    {
                        const T rk = carry_->step_rate(i, r_);
                        s.drift = (rk - q_ - 0.5 * sigma_ * sigma_) * dt;
                    }
                    else if (curve_)
                    {
                        const Real log_df_t = log(curve_->discount(t));
                        s.drift = (log_df_prev - log_df_t) - q_ * dt -
                                  0.5 * sigma_ * sigma_ * dt;
                        log_df_prev = log_df_t;
                    }
                    else
                    {
                        s.drift = mu * dt;
                    }
                    s.vol_sqrt_dt = sigma_ * sqrt(dt);
                    ++sim_dim_;
                }
                steps_.push_back(s);
                t_prev = t;
            }
        }

        /// ln S(t) = ln S0 + drift(t) + sigma W(t), W(t) = y t / sqrt(T) +
        /// its bridge: affine in y, with a slope no path changes.
        bool prepare_affine_log_spot() override
        {
            using std::log;
            affine_ = {};
            Time last = 0.0;
            for (const Step &st : steps_)
                if (st.draws)
                    last = st.t;
            if (!(last > 0.0))
                return false;
            T sum = log(s0_);
            Time t_prev = 0.0;
            for (const Step &st : steps_)
            {
                const Time t = st.draws ? st.t : 0.0;
                if (st.draws)
                    sum = sum + st.drift;
                affine_.log_mean.push_back(sum);
                affine_.share.push_back(t / std::sqrt(last));
                affine_.slope.push_back(T(sigma_ * affine_.share.back()));
                affine_.sqrt_dt.push_back(st.draws ? std::sqrt(st.t - t_prev) : 0.0);
                t_prev = st.t;
            }
            affine_.sqrt_horizon = std::sqrt(last);
            return true;
        }
        void affine_log_spot(std::span<const double> gaussians, std::span<T> log_spot, std::span<T> slope,
                             double &y) const override
        {
            const std::size_t n = steps_.size();
            double w = 0.0;
            std::size_t g = 0;
            for (std::size_t i = 0; i < n; ++i)
                if (steps_[i].draws)
                    w += affine_.sqrt_dt[i] * gaussians[g++];
            y = w / affine_.sqrt_horizon;
            w = 0.0, g = 0;
            for (std::size_t i = 0; i < n; ++i)
            {
                if (steps_[i].draws)
                    w += affine_.sqrt_dt[i] * gaussians[g++];
                log_spot[i] = affine_.log_mean[i] + sigma_ * (w - y * affine_.share[i]);
                slope[i] = affine_.slope[i];
            }
        }

        const TimeLine &sim_timeline() const override { return timeline_; }
        std::size_t sim_dim() const override { return sim_dim_; }

        /// Exact log-normal steps between the product's dates (WP 26 §9.4).
        bool exact_between_dates() const override { return true; }

        BrownianLayout brownian_layout() const override
        {
            BrownianLayout l;
            l.factors = 1;
            l.stride = 1;
            for (const Step &st : steps_)
                if (st.draws)
                    l.times.push_back(st.t);
            return l;
        }

        void generate_path(std::span<const double> gaussians,
                           Scenario<T> &path) const override
        {
            using std::exp;

            T S = s0_;
            std::size_t g = 0;
            for (std::size_t i = 0; i < steps_.size(); ++i)
            {
                const Step &st = steps_[i];
                const T S_before = S;
                // A knock-out at this date (#369): the step drawn conditioned
                // on survival, its probability into the weight's slot.
                const mc::KnockOutCorridor ko = mc::knock_out_corridor(defline_[i]);
                T survival(1.0);
                if (st.draws)
                {
                    if (ko.active())
                    {
                        using std::log;
                        T z(gaussians[g++]);
                        survival = mc::condition_on_survival(ko, T(log(S_before)), st.drift, st.vol_sqrt_dt, z, mc::knock_out_log_refs<T>(ko, path));
                        S *= exp(st.drift + st.vol_sqrt_dt * z);
                    }
                    else
                    {
                        const double z = gaussians[g++];
                        S *= exp(st.drift + st.vol_sqrt_dt * z);
                    }
                }
                else if (ko.active())
                    survival = (S > ko.lo && S < ko.hi) ? T(1.0) : T(0.0);

                Sample<T> &smp = path[i];
                smp.spots.assign(1, S);
                if (defline_[i].inst_vol)
                    smp.inst_vol = sigma_;
                // One step per event: the bridge over the whole interval,
                // exact under Black-Scholes (a step without a draw has no
                // variance: the spot only has to be on the safe side).
                // (allocate_scenario sized the survivals; nothing to do for
                // an event without a barrier, which is most of them.)
                // The last-step expectations (WP 27 §8 rung 1) are over the
                // same exact step: lognormal with forward
                // S_before exp(drift + var / 2) and log-variance var.
                const SampleDef &mdef = defline_[i];
                if (!mdef.monitors.empty())
                {
                    const T var = st.draws ? T(st.vol_sqrt_dt * st.vol_sqrt_dt) : T(0.0);
                    smp.monitored.resize(mdef.monitors.size());
                    for (std::size_t k = 0; k < mdef.monitors.size(); ++k)
                    {
                        const StepMonitor &b = mdef.monitors[k];
                        if (b.kind == StepQuantity::Survival)
                            smp.monitored[k] = mc::bridge_survival(S_before, S, b.level, b.above, var);
                        else if (b.kind == StepQuantity::KnockOut)
                            smp.monitored[k] = static_cast<std::ptrdiff_t>(k) == ko.slot ? survival : T(1.0);
                    }
                    if (mc::asks_last_step(mdef))
                        mc::fill_last_step(mdef, smp, st.draws ? T(S_before * exp(st.drift + 0.5 * var)) : S_before,
                                           var);
                }
                const SampleDef &def = defline_[i];
                if (carry_)
                {
                    carry_->write_rates(def, i, st.t, S, r_, q_, smp);
                    continue;
                }
                smp.numeraire = curve_ ? T(1.0 / curve_->discount(st.t))
                                       : T(exp(r_ * st.t));

                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t k = 0; k < def.discount_mats.size(); ++k)
                    smp.discounts[k] = discount_between(st.t, def.discount_mats[k]);

                smp.forwards.resize(def.forward_mats.size());
                for (std::size_t k = 0; k < def.forward_mats.size(); ++k)
                {
                    const Time mat = def.forward_mats[k];
                    const T growth = curve_ ? T(curve_->discount(st.t) / curve_->discount(mat))
                                            : T(exp(r_ * (mat - st.t)));
                    smp.forwards[k] = S * growth * exp(-q_ * (mat - st.t));
                }
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<BlackScholesSimModel<T>>(*this);
        }

        bool monitors_barriers() const override { return true; }

        bool describe_device(DeviceModel &d) const override
        {
            if constexpr (!std::is_same_v<T, Real>)
                return false;
            else
            {
                if (curve_)
                    return false; // the device reads a ForwardCurve, not a discount curve
                d = DeviceModel{};
                d.kind = DeviceModel::Kind::BlackScholes;
                d.r = r_;
                d.q = q_;
                d.s0 = {s0_};
                d.divs = {q_};
                d.vols = {sigma_};
                for (std::size_t i = 0; i < steps_.size(); ++i)
                {
                    d.t.push_back(steps_[i].t);
                    d.draws.push_back(steps_[i].draws ? 1 : 0);
                    d.event.push_back(static_cast<int>(i));
                    d.drift.push_back(steps_[i].drift);
                    d.vol_sqrt_dt.push_back(steps_[i].vol_sqrt_dt);
                }
                // WP 32 F4: the curve, and each step's carry rate as this model's.
                if (carry_)
                {
                    d.curve = carry_->tables().curve();
                    d.step_carry = carry_->tables().step_rates();
                }
                return true;
            }
        }

        /// S(t) / N(t) is a martingale: E = S0 e^{-q t}, with a flat rate or a
        /// curve (the drift is the curve's own forward rate).
        bool deflated_spot_mean(std::size_t, Time t, Real &mean) const override
        {
            mean = to_double(s0_) * std::exp(-to_double(q_) * t);
            if (carry_)
                mean *= carry_->deflated_spot_ratio(t);
            return true;
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override
        {
            return labels_;
        }

      private:
        struct Step
        {
            Time t = 0.0;
            bool draws = false;
            T drift{};
            T vol_sqrt_dt{};
        };

        /// prepare_affine_log_spot()'s, for the init() before it (#747), per
        /// step. Not copied: a clone prepares its own.
        struct AffineLogSpot
        {
            std::vector<T> log_mean; ///< ln S0 + the drifts so far
            std::vector<T> slope;    ///< sigma t / sqrt(T)
            std::vector<double> share, sqrt_dt;
            double sqrt_horizon = 0.0;
        };

        void set_param_pointers()
        {
            params_ = {&s0_, &r_, &q_, &sigma_};
            labels_ = {"spot", "rate", "div", "vol"};
            if (carry_)
                carry_->append_parameters(params_, labels_);
        }

        /// P(t, T) — from the curve if there is one, else the flat formula.
        T discount_between(Time t, Time maturity) const
        {
            using std::exp;
            if (curve_)
                return T(curve_->discount(maturity) / curve_->discount(t));
            return exp(-r_ * (maturity - t));
        }

        T s0_{}, r_{}, q_{}, sigma_{};
        const DiscountCurve *curve_ = nullptr; // non-owning; nullptr => flat r_
        std::optional<ModelCurve<T>> carry_;   // WP 32: r_, q_ are then shifts over it
        std::vector<std::string> labels_;
        TimeLine timeline_;
        std::vector<SampleDef> defline_;
        std::vector<Step> steps_;
        std::size_t sim_dim_ = 0;
        AffineLogSpot affine_;
        std::vector<T *> params_; // set_param_pointers() keeps this current
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_BS_SIM_MODEL_HPP
