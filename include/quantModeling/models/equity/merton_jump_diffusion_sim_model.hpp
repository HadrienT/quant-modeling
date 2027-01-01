#ifndef QM_MODELS_EQUITY_MERTON_JUMP_DIFFUSION_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_MERTON_JUMP_DIFFUSION_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/stats.hpp"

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
     * @brief Merton (1976) jump-diffusion for the timeline simulation
     *        architecture — the project's first model with discontinuous
     *        paths.
     *
     *   dS/S = (r - q - lambda*k) dt + sigma dW + dJ
     *
     * J is a compound Poisson process: jumps arrive at intensity lambda, and
     * each jump's *log*-size is ~ N(jump_mean, jump_vol^2), independent and
     * identically distributed. k = E[Y-1] = exp(jump_mean + jump_vol^2/2) - 1
     * is the compensator that keeps the discounted stock a martingale under
     * the risk-neutral measure -- without it, the jumps alone would drift the
     * price.
     *
     * Exact simulation, no Euler discretisation: conditional on N jumps
     * during a step, the sum of N i.i.d. N(jump_mean, jump_vol^2) log-jumps
     * is itself exactly N(N*jump_mean, N*jump_vol^2), so one big step per
     * event date is exact, the same way Black-Scholes's is -- just with two
     * extra draws to sample N and that conditional sum.
     *
     * lambda, jump_mean and jump_vol are T: with T = aad::Number every jump
     * parameter is a differentiable model parameter (blueprint §6.2), on
     * exactly the same footing as spot/rate/div/vol. One honest limit,
     * consistent with how a comparison or a local-vol grid cell already work
     * in this architecture: *how many* jumps occur on a path is decided from
     * a plain double draw (control flow is not differentiated), only the
     * *size* of the jumps that do occur, and the deterministic compensator
     * every path uses regardless of its own jump count, carry a gradient.
     */
    template <class T = Real>
    class MertonJumpDiffusionSimModel final : public ISimulationModel<T>
    {
      public:
        MertonJumpDiffusionSimModel(T s0, T r, T q, T sigma, T lambda,
                                    T jump_mean, T jump_vol)
            : s0_(s0), r_(r), q_(q), sigma_(sigma), lambda_(lambda), jump_mean_(jump_mean), jump_vol_(jump_vol)
        {
            if (to_double(lambda_) < 0.0)
                throw InvalidInput("MertonJumpDiffusionSimModel: lambda must be >= 0");
            if (to_double(jump_vol_) < 0.0)
                throw InvalidInput("MertonJumpDiffusionSimModel: jump_vol must be >= 0");
            set_param_pointers();
        }

        /// See models/equity/bs_sim_model.hpp for why this exists: params_
        /// caches pointers into *this* object's own members, so a naive
        /// copy would leave them pointing at the original.
        MertonJumpDiffusionSimModel(const MertonJumpDiffusionSimModel &other)
            : s0_(other.s0_), r_(other.r_), q_(other.q_), sigma_(other.sigma_), lambda_(other.lambda_), jump_mean_(other.jump_mean_), jump_vol_(other.jump_vol_), carry_(other.carry_), timeline_(other.timeline_), defline_(other.defline_), steps_(other.steps_), sim_dim_(other.sim_dim_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return 1; }

        /// WP 32 F2: each step's rate is the curve's carry over it plus r,
        /// and discounting reads its DF(t); r and q become parallel shifts.
        bool set_forward_curve(const ForwardCurve &curve) override
        {
            carry_.emplace(curve);
            set_param_pointers(); // the pillar shifts (WP 32 F3)
            return true;
        }

        void init(const TimeLine &product_timeline,
                  const std::vector<SampleDef> &defline) override
        {
            refuse_bridge_survivals(defline, "MertonJumpDiffusionSimModel"); // lastStep*: generate_path
            refuse_knock_outs(defline, "MertonJumpDiffusionSimModel");
            using std::exp;

            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            if (carry_)
            {
                carry_->set_steps(timeline_);
                carry_->set_events(timeline_, defline_);
            }

            // k = E[Y - 1], the compensator -- computed once, T-typed: it is
            // a deterministic function of jump_mean/jump_vol, used by every
            // path regardless of how many jumps that path itself draws.
            const T k = exp(jump_mean_ + 0.5 * jump_vol_ * jump_vol_) - 1.0;
            // The step's drift but for its rate: r, or the curve's carry plus r.
            const T mu = -q_ - 0.5 * sigma_ * sigma_ - lambda_ * k;

            steps_.clear();
            sim_dim_ = 0;
            Time t_prev = 0.0;
            for (std::size_t i = 0; i < timeline_.size(); ++i)
            {
                const Time t = timeline_[i];
                Step s;
                s.t = t;
                s.draws = (t > TIMELINE_EPS);
                if (s.draws)
                {
                    using std::sqrt;
                    const Time dt = t - t_prev;
                    s.dt = dt;
                    s.drift = ((carry_ ? carry_->step_rate(i, r_) : r_) + mu) * dt;
                    s.vol_sqrt_dt = sigma_ * sqrt(dt);
                    sim_dim_ += 3; // diffusion, jump-count, jump-sum -- see generate_path()
                }
                steps_.push_back(s);
                t_prev = t;
            }
        }

        const TimeLine &sim_timeline() const override { return timeline_; }
        std::size_t sim_dim() const override { return sim_dim_; }

        BrownianLayout brownian_layout() const override
        {
            BrownianLayout l;
            l.factors = 1;
            l.stride = 3;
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
            path_jumps_ = 0.0;
            path_time_ = 0.0;
            for (std::size_t i = 0; i < steps_.size(); ++i)
            {
                const Step &st = steps_[i];
                if (st.draws)
                {
                    const double z_diffusion = gaussians[g++];
                    // A uniform via the probability integral transform: the
                    // engine only ever hands out gaussians, never a raw
                    // uniform, so Phi(Z) for Z ~ N(0,1) is how one is
                    // recovered here.
                    const double u = norm_cdf(gaussians[g++]);
                    const double z_jump_sum = gaussians[g++];

                    const int n_jumps = sample_poisson(u, to_double(lambda_) * st.dt);
                    path_jumps_ += n_jumps;
                    path_time_ += st.dt;
                    T total = S * exp(st.drift + st.vol_sqrt_dt * z_diffusion);
                    if (n_jumps > 0)
                    {
                        const double n = static_cast<double>(n_jumps);
                        using std::sqrt;
                        const T jump_sum =
                            n * jump_mean_ + sqrt(n) * jump_vol_ * z_jump_sum;
                        total = total * exp(jump_sum);
                    }
                    S = total;
                }

                Sample<T> &smp = path[i];
                smp.spots.assign(1, S);
                const SampleDef &def = defline_[i];
                // lastStep*(): the last step is a mixture, so the slot is the
                // payoff of the simulated spot, an unbiased estimate.
                if (!def.monitors.empty())
                    mc::fill_last_step(def, smp, S, T(0.0));
                if (def.inst_vol) // the diffusion's, jumps aside
                    smp.inst_vol = sigma_;
                if (carry_)
                {
                    carry_->write_rates(def, i, st.t, S, r_, q_, smp);
                    continue;
                }
                smp.numeraire = exp(r_ * st.t);
                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t m = 0; m < def.discount_mats.size(); ++m)
                    smp.discounts[m] = exp(-r_ * (def.discount_mats[m] - st.t));

                smp.forwards.resize(def.forward_mats.size());
                for (std::size_t m = 0; m < def.forward_mats.size(); ++m)
                {
                    const Time mat = def.forward_mats[m];
                    smp.forwards[m] = S * exp((r_ - q_) * (mat - st.t));
                }
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<MertonJumpDiffusionSimModel<T>>(*this);
        }

        /// The Poisson count's score (#495): given the jump sizes, a path
        /// with N_i jumps on steps of length dt_i has dlog p/dlambda =
        /// sum_i (N_i / lambda - dt_i), which the tape cannot see (the count
        /// comes from a plain double). None at lambda = 0: no path has a
        /// jump, so the N / lambda term's expectation (T E[f | one jump]) is
        /// never sampled and the score would leave a bias of -T E[f]; the
        /// risk there is the pathwise one (exact for Heston as a Bates
        /// without jumps, whose jumps have zero size).
        bool has_path_score() const override { return to_double(lambda_) > 0.0; }
        void add_path_score(std::span<Real> score) const override
        {
            score[4] += path_jumps_ / to_double(lambda_) - path_time_;
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override { return labels_; }

        /// The steps are exact and compensated: S(t) / N(t) is a martingale.
        bool exact_between_dates() const override { return true; }
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset != 0)
                return false;
            mean = to_double(s0_) * std::exp(-to_double(q_) * t);
            if (carry_)
                mean *= carry_->deflated_spot_ratio(t);
            return true;
        }

      private:
        struct Step
        {
            Time t = 0.0;
            Time dt = 0.0;
            bool draws = false;
            T drift{};
            T vol_sqrt_dt{};
        };

        /// Inverse-transform sampling of a Poisson(mean) count from a
        /// uniform u in (0,1). Terminates almost immediately for the small
        /// means realistic jump parameters produce (lambda*dt << 1 for a
        /// discretely-monitored product); max_n is a generous, purely
        /// defensive ceiling against a pathological mean.
        static int sample_poisson(double u, double mean)
        {
            if (mean <= 0.0)
                return 0;
            constexpr int max_n = 200;
            double p = std::exp(-mean);
            double cumulative = p;
            int n = 0;
            while (u > cumulative && n < max_n)
            {
                ++n;
                p *= mean / static_cast<double>(n);
                cumulative += p;
            }
            return n;
        }

        void set_param_pointers()
        {
            params_ = {&s0_, &r_, &q_, &sigma_, &lambda_, &jump_mean_, &jump_vol_};
            labels_ = {"spot", "rate", "div", "vol", "jump_intensity", "jump_mean", "jump_vol"};
            if (carry_)
                carry_->append_parameters(params_, labels_);
        }

        // The last generate_path()'s jump count and simulated time, for
        // add_path_score() (per path, not part of the model's state).
        mutable double path_jumps_ = 0.0;
        mutable double path_time_ = 0.0;
        T s0_{}, r_{}, q_{}, sigma_{}, lambda_{}, jump_mean_{}, jump_vol_{};
        std::optional<ModelCurve<T>> carry_; // WP 32: r_, q_ are then shifts over it
        TimeLine timeline_;
        std::vector<SampleDef> defline_;
        std::vector<Step> steps_;
        std::size_t sim_dim_ = 0;
        std::vector<T *> params_;
        std::vector<std::string> labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_MERTON_JUMP_DIFFUSION_SIM_MODEL_HPP
