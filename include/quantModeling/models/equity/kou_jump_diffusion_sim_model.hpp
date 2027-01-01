#ifndef QM_MODELS_EQUITY_KOU_JUMP_DIFFUSION_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_KOU_JUMP_DIFFUSION_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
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
     * @brief Kou (2002) double-exponential jump-diffusion for the timeline
     *        simulation architecture.
     *
     * Same dS/S = (r - q - lambda*k) dt + sigma dW + dJ as
     * MertonJumpDiffusionSimModel, with one difference that changes
     * everything about how it must be simulated: a jump's log-size is not
     * Gaussian but *asymmetric double-exponential* --
     *   f(x) = p*eta1*exp(-eta1*x)      for x >= 0  (up-jumps, mean 1/eta1)
     *          (1-p)*eta2*exp(eta2*x)   for x <  0  (down-jumps, mean -1/eta2)
     * -- which lets it fit the empirical asymmetry between up- and down-move
     * jump risk that a symmetric Merton jump cannot. eta1 > 1 is required
     * for E[Y] to be finite (needed for the compensator below); eta2 > 0.
     *
     * The price of that asymmetry: a sum of N i.i.d. double-exponentials has
     * no closed form the way a sum of N i.i.d. Gaussians does (Merton's
     * exact trick), so every step draws a budget of individual jump sizes
     * (each its own inverse-CDF draw) and sums the first N of them. The
     * budget is sized in init() from the longest step: the smallest B with
     * P(N > B) < kJumpTailProbability (1e-16) for N ~ Poisson(lambda dt), so
     * the count is cut only with a probability below what a double draw can
     * resolve, and the model stays a martingale whatever lambda dt is (a
     * European is one step of length T: at lambda T = 7 a fixed budget of 10
     * cut the count with probability 0.099, #496). The diffusion is exact
     * too: there is no discretisation error.
     *
     * Sampling the sum in closed form instead (Binomial(N, p) up-jumps, a
     * Gamma sum per side) would take three draws, but the up-jump count is
     * discontinuous in p, which would lose the pathwise p risk below.
     *
     * lambda, p, eta1, eta2 are T: with T = aad::Number every jump
     * parameter is differentiable, on the same footing as spot/rate/div/vol
     * -- including a genuine sensitivity to the up/down jump asymmetry
     * itself. As in MertonJumpDiffusionSimModel, *how many* jumps occur, and
     * *which side* (up or down) an individual jump lands on, are decided
     * from plain double draws (control flow is not differentiated); only
     * the *size* of the jumps that do occur, and the deterministic
     * compensator every path uses, carry a gradient.
     */
    template <class T = Real>
    class KouJumpDiffusionSimModel final : public ISimulationModel<T>
    {
      public:
        KouJumpDiffusionSimModel(T s0, T r, T q, T sigma, T lambda, T p,
                                 T eta1, T eta2)
            : s0_(s0), r_(r), q_(q), sigma_(sigma), lambda_(lambda), p_(p), eta1_(eta1), eta2_(eta2)
        {
            if (to_double(lambda_) < 0.0)
                throw InvalidInput("KouJumpDiffusionSimModel: lambda must be >= 0");
            if (to_double(p_) < 0.0 || to_double(p_) > 1.0)
                throw InvalidInput("KouJumpDiffusionSimModel: p must be in [0, 1]");
            if (to_double(eta1_) <= 1.0)
                throw InvalidInput(
                    "KouJumpDiffusionSimModel: eta1 must be > 1 (E[Y] would "
                    "not be finite otherwise)");
            if (to_double(eta2_) <= 0.0)
                throw InvalidInput("KouJumpDiffusionSimModel: eta2 must be > 0");
            set_param_pointers();
        }

        /// See models/equity/bs_sim_model.hpp for why this exists.
        KouJumpDiffusionSimModel(const KouJumpDiffusionSimModel &other)
            : s0_(other.s0_), r_(other.r_), q_(other.q_), sigma_(other.sigma_), lambda_(other.lambda_), p_(other.p_), eta1_(other.eta1_), eta2_(other.eta2_), jump_budget_(other.jump_budget_), carry_(other.carry_), timeline_(other.timeline_), defline_(other.defline_), steps_(other.steps_), sim_dim_(other.sim_dim_)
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
            refuse_bridge_survivals(defline, "KouJumpDiffusionSimModel"); // lastStep*: generate_path
            refuse_knock_outs(defline, "KouJumpDiffusionSimModel");
            using std::exp;

            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            if (carry_)
            {
                carry_->set_steps(timeline_);
                carry_->set_events(timeline_, defline_);
            }

            // k = E[Y - 1] = p*eta1/(eta1-1) + (1-p)*eta2/(eta2+1) - 1
            // (Kou 2002, eq. 4) -- deterministic, T-typed, used by every
            // path regardless of how many jumps that path itself draws.
            const T k = p_ * eta1_ / (eta1_ - 1.0) +
                        (1.0 - p_) * eta2_ / (eta2_ + 1.0) - 1.0;
            // The step's drift but for its rate: r, or the curve's carry plus r.
            const T mu = -q_ - 0.5 * sigma_ * sigma_ - lambda_ * k;

            // One budget for every step (the Brownian layout has one
            // stride), sized on the longest one.
            Time longest = 0.0, t_last = 0.0;
            for (const Time t : timeline_)
            {
                if (t > TIMELINE_EPS)
                    longest = std::max(longest, t - t_last);
                t_last = t;
            }
            jump_budget_ = jump_budget(to_double(lambda_) * longest);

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
                    // diffusion + poisson-count uniform + one draw per jump slot
                    sim_dim_ += 2 + static_cast<std::size_t>(jump_budget_);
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
            l.stride = 2 + static_cast<std::size_t>(jump_budget_);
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
                    const double u_poisson = norm_cdf(gaussians[g++]);
                    const int applied = sample_poisson(u_poisson, to_double(lambda_) * st.dt, jump_budget_);
                    path_jumps_ += applied;
                    path_time_ += st.dt;

                    T jump_total{};
                    bool any_jump = false;
                    for (int j = 0; j < jump_budget_; ++j)
                    {
                        const double u = norm_cdf(gaussians[g++]); // always consumed
                        if (j >= applied)
                            continue; // slot unused this path: no Number built, no tape node
                        const T jump = sample_jump(u);
                        jump_total = any_jump ? jump_total + jump : jump;
                        any_jump = true;
                    }

                    T total = S * exp(st.drift + st.vol_sqrt_dt * z_diffusion);
                    if (any_jump)
                        total = total * exp(jump_total);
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
            return std::make_unique<KouJumpDiffusionSimModel<T>>(*this);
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

        /// Inverse CDF of the asymmetric double exponential, given a uniform
        /// u in (0,1) -- see this file's class comment for the derivation.
        T sample_jump(double u) const
        {
            using std::log;
            const double p_d = to_double(p_);
            if (u < 1.0 - p_d)
                return log(u / (1.0 - p_)) / eta2_;
            return -(log((1.0 - u) / p_) / eta1_);
        }

      public:
        /// P(N > B) below which the jump count is cut (see the class comment).
        static constexpr double kJumpTailProbability = 1e-16;
        /// Largest lambda dt a step may have: beyond it exp(-lambda dt)
        /// nears underflow in sample_poisson, and the budget would be some
        /// 650 draws per step. Add dates to the product instead.
        static constexpr double kMaxJumpMeanPerStep = 500.0;

        /// The smallest B with P(N > B) < kJumpTailProbability for
        /// N ~ Poisson(mean). For n + 2 > mean the tail after n is at most
        /// P(N = n + 1) (n + 2) / (n + 2 - mean) (a geometric bound on the
        /// ratios of successive terms), evaluated in logs.
        static int jump_budget(double mean)
        {
            if (mean <= 0.0)
                return 1;
            if (mean > kMaxJumpMeanPerStep)
                throw InvalidInput("KouJumpDiffusionSimModel: lambda * dt = " + std::to_string(mean) +
                                   " on one step exceeds " + std::to_string(kMaxJumpMeanPerStep) +
                                   "; add dates to the product");
            const double log_mean = std::log(mean);
            for (int n = static_cast<int>(std::ceil(mean));; ++n)
            {
                const double next = n + 1.0;
                const double log_pmf = -mean + next * log_mean - std::lgamma(next + 1.0);
                if (log_pmf + std::log((next + 1.0) / (next + 1.0 - mean)) < std::log(kJumpTailProbability))
                    return std::max(n, 1);
            }
        }

      private:
        static int sample_poisson(double u, double mean, int max_n)
        {
            if (mean <= 0.0)
                return 0;
            double prob = std::exp(-mean);
            double cumulative = prob;
            int n = 0;
            while (u > cumulative && n < max_n)
            {
                ++n;
                prob *= mean / static_cast<double>(n);
                cumulative += prob;
            }
            return n;
        }

        void set_param_pointers()
        {
            params_ = {&s0_, &r_, &q_, &sigma_, &lambda_, &p_, &eta1_, &eta2_};
            labels_ = {"spot", "rate", "div", "vol", "jump_intensity", "jump_prob_up", "jump_eta_up", "jump_eta_down"};
            if (carry_)
                carry_->append_parameters(params_, labels_);
        }

        // The last generate_path()'s jump count and simulated time, for
        // add_path_score() (per path, not part of the model's state).
        mutable double path_jumps_ = 0.0;
        mutable double path_time_ = 0.0;
        T s0_{}, r_{}, q_{}, sigma_{}, lambda_{}, p_{}, eta1_{}, eta2_{};
        int jump_budget_ = 1;
        std::optional<ModelCurve<T>> carry_; // WP 32: r_, q_ are then shifts over it
        TimeLine timeline_;
        std::vector<SampleDef> defline_;
        std::vector<Step> steps_;
        std::size_t sim_dim_ = 0;
        std::vector<T *> params_;
        std::vector<std::string> labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_KOU_JUMP_DIFFUSION_SIM_MODEL_HPP
