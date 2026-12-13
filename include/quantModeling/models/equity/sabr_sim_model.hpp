#ifndef QM_MODELS_EQUITY_SABR_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_SABR_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/cev_transition.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace quantModeling
{

    /**
     * @brief SABR (Hagan, Kumar, Lesniewski, Woodward, 2002) for the timeline
     *        simulation architecture.
     *
     *   dF     = alpha * F^beta dW1
     *   dalpha = nu * alpha dW2,   dW1 dW2 = rho dt
     *
     * F is a forward price, not a spot: it is already a Q-martingale by
     * construction (no drift term at all -- unlike every other model in
     * this file, there is no r/q on F's own SDE). r only enters here to
     * build the numeraire/discount convention this architecture's NodePays
     * and Sample::discounts expect, exactly the exp(r*t) every other model
     * uses -- in a flat, deterministic-rate world (the only kind this
     * codebase has today) a forward is a Q-martingale for the same reason
     * it is a martingale under its own T-forward measure, so this needs no
     * separate treatment: `spots[0]` plays exactly the role "spot()" plays
     * everywhere else.
     *
     * beta is deliberately NOT T: models/equity/sabr.hpp's own doc comment
     * notes it is conventionally fixed exogenously rather than calibrated
     * (a single smile snapshot cannot jointly identify alpha and beta), so
     * it is treated the same way LocalVolSimModel treats its K/T grid axes
     * -- a structural constant, not a risk factor.
     *
     * The vol, dalpha/alpha = nu dW2, is a driftless lognormal process: its
     * update over a step is exact. The forward is stepped conditionally on
     * the vol path (issue #499; Islah 2009, Cai, Song & Chen 2017 at rho = 0,
     * Chen, Oosterlee & van der Weide 2012 for rho != 0). Writing W1 = rho W2
     * + sqrt(1 - rho^2) W, and Y = F^(1-beta) / (1-beta), Ito gives exactly
     *
     *   dY = (rho / nu) dalpha + sqrt(1 - rho^2) alpha dW - c alpha^2 / Y dt,
     *   c  = beta / (2 (1 - beta)),
     *
     * since alpha dW2 = dalpha / nu. Each step applies the first term,
     * known from the vol's own step, as a shift of Y, then the rest exactly:
     * on the clock tau = (1 - rho^2) int alpha^2 dt, Y is a Bessel process of
     * dimension delta = 1 - beta / ((1 - beta)(1 - rho^2)) absorbed at 0
     * (the whole drift -c alpha^2 / Y sits on the orthogonal part's clock,
     * which is why delta depends on rho), sampled by inverting its exact
     * distribution function (models/equity/cev_transition.hpp) on the
     * step's orthogonal gaussian. The integrated variance is the trapezoid
     * on the step's two vol values.
     *
     * Hence: at rho = 0 the forward is the absorbed CEV run on the clock
     * int alpha^2 dt, exact up to the trapezoid (measured unbiased within
     * 8e-5 on BENCHOP-SLV set I at the default step); at rho != 0 the shift
     * taken in one piece leaves a first-order error, eight times smaller
     * than the former Euler step's on set II at the default step (+1.9e-4,
     * +0.4 %, against +1.6e-3; 8 million paths). beta = 1 is lognormal given the vol path, F' = F exp(rho
     * dalpha / nu - I / 2 + sqrt((1 - rho^2) I) z); beta = 0 is the absorbed
     * Brownian motion (delta = 1). F = 0 is absorbing: once hit, it stays.
     *
     * Draws: two gaussians per step, the forward's orthogonal shock and the
     * vol's, both Brownian increments (brownian_layout), so Sobol's
     * Brownian bridge and the multilevel engine's summed increments apply.
     * The inverse distribution function is monotone in its gaussian, which
     * is what couples a coarse multilevel step to its fine steps.
     *
     * Cost: one quantile per step, 0.3 to 3 us (cev_transition.hpp), where
     * the Euler step it replaced took some 0.03 us: the price of removing
     * its bias rather than shrinking it (Euler would need a step near 1/800
     * to sit under the noise of 100,000 paths on set I).
     *
     * AAD: the quantile is solved in double; its derivatives in u and in
     * the dimension's index come from the implicit function theorem and are
     * put on the tape by a first-order expansion around the solved value
     * (exact value, exact first derivatives). An absorbed step has zero
     * derivatives; its edge moves continuously, so no term is missing.
     */
    template <class T = Real>
    class SABRSimModel final : public ISimulationModel<T>
    {
      public:
        SABRSimModel(T f0, T r, T alpha0, Real beta, T rho, T nu,
                     Time max_dt = 1.0 / 50.0)
            : f0_(f0), r_(r), alpha0_(alpha0), rho_(rho), nu_(nu), beta_(beta), max_dt_(max_dt)
        {
            if (to_double(f0_) <= 0.0)
                throw InvalidInput("SABRSimModel: f0 must be > 0");
            if (to_double(alpha0_) <= 0.0)
                throw InvalidInput("SABRSimModel: alpha0 must be > 0");
            if (beta_ < 0.0 || beta_ > 1.0)
                throw InvalidInput("SABRSimModel: beta must be in [0, 1]");
            if (to_double(rho_) < -1.0 || to_double(rho_) > 1.0)
                throw InvalidInput("SABRSimModel: rho must be in [-1, 1]");
            if (to_double(nu_) < 0.0)
                throw InvalidInput("SABRSimModel: nu must be >= 0");
            set_param_pointers();
        }

        /// See models/equity/bs_sim_model.hpp for why this exists.
        SABRSimModel(const SABRSimModel &other)
            : f0_(other.f0_), r_(other.r_), alpha0_(other.alpha0_), rho_(other.rho_), nu_(other.nu_), beta_(other.beta_), max_dt_(other.max_dt_), refinement_(other.refinement_), timeline_(other.timeline_), sim_timeline_(other.sim_timeline_), defline_(other.defline_), event_index_of_step_(other.event_index_of_step_), sim_dim_(other.sim_dim_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline,
                  const std::vector<SampleDef> &defline) override
        {
            refuse_step_monitors(defline, "SABRSimModel");
            timeline_ = canonical_timeline(product_timeline);
            sim_timeline_ = refine_steps(add_monitoring_steps(timeline_, max_dt_), refinement_);
            defline_ = defline;

            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);

            // Every fine-grid step draws two independent gaussians: the
            // forward's orthogonal shock and the vol's.
            sim_dim_ = 2 * sim_timeline_.size();
        }

        /// Multilevel Monte Carlo (WP 26 §9.5): each max_dt step split into
        /// r. The vol is exact at any step; what refines is the forward's
        /// correlation shift and the integrated variance.
        bool set_refinement(int r) override
        {
            if (r < 1)
                return false;
            refinement_ = r;
            return true;
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return sim_dim_; }

        /// Every fine-grid step draws: the forward's orthogonal shock, then the vol's.
        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, 2, 2};
        }

        void generate_path(std::span<const double> gaussians,
                           Scenario<T> &path) const override
        {
            using std::exp;
            using std::pow;
            using std::sqrt;

            const T rho_bar2 = 1.0 - rho_ * rho_;
            const bool orthogonal = to_double(rho_bar2) > 0.0;
            // The Bessel index (2 - delta) / 2 of the forward's step.
            const T index = orthogonal && beta_ < 1.0 ? T(0.5 + beta_ / (2.0 * (1.0 - beta_) * rho_bar2)) : T(0.0);

            T F = f0_;
            T alpha = alpha0_;
            Time t_prev = 0.0;
            std::size_t g = 0;
            for (std::size_t i = 0; i < sim_timeline_.size(); ++i)
            {
                const Time t = sim_timeline_[i];
                const Time dt = t - t_prev;
                const double sqdt = sqrt(dt);

                const double z_f = gaussians[g++]; // the forward's orthogonal shock
                const double z_v = gaussians[g++]; // the vol's

                // exact lognormal update: dalpha/alpha = nu dW2, constant nu;
                // dalpha / nu = alpha (e^x - 1) / nu, finite as nu -> 0.
                const T w = sqdt * z_v - 0.5 * nu_ * dt;
                const T x = nu_ * w;
                const T alpha_next = alpha * exp(x);
                const T dalpha_over_nu = alpha * w * exprel(x);
                const T I = 0.5 * (alpha * alpha + alpha_next * alpha_next) * dt; // int alpha^2 dt
                if (F > 0.0)
                    F = forward_step(F, rho_ * dalpha_over_nu, I, rho_bar2, orthogonal, index, z_f);
                alpha = alpha_next;
                t_prev = t;

                const std::ptrdiff_t event = event_index_of_step_[i];
                if (event < 0)
                    continue;

                Sample<T> &smp = path[static_cast<std::size_t>(event)];
                smp.spots.assign(1, F);
                smp.numeraire = exp(r_ * t);

                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                if (def.inst_vol) // d ln F = alpha F^(beta - 1) dW1; F = 0 is absorbing: no vol left
                    smp.inst_vol = F > 0.0 ? T(alpha * pow(F, beta_ - 1.0)) : T(0.0);
                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t m = 0; m < def.discount_mats.size(); ++m)
                    smp.discounts[m] = exp(-r_ * (def.discount_mats[m] - t));
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<SABRSimModel<T>>(*this);
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override
        {
            static const std::vector<std::string> labels{"forward", "rate",
                                                         "alpha", "rho", "nu"};
            return labels;
        }

      private:
        void set_param_pointers()
        {
            params_ = {&f0_, &r_, &alpha0_, &rho_, &nu_};
        }

        /// (e^x - 1) / x, by its series near 0 (where the difference cancels).
        static T exprel(const T &x)
        {
            using std::exp;
            const double xd = to_double(x);
            if (std::abs(xd) < 0.05)
                return 1.0 + x * (1.0 / 2.0 +
                                  x * (1.0 / 6.0 +
                                       x * (1.0 / 24.0 +
                                            x * (1.0 / 120.0 +
                                                 x * (1.0 / 720.0 +
                                                      x * (1.0 / 5040.0 + x * (1.0 / 40320.0 + x / 362880.0)))))));
            return (exp(x) - 1.0) / x;
        }

        /// One step of the forward, F > 0, given the vol step: the shift
        /// rho dalpha / nu of Y = F^(1-beta) / (1-beta), then the Bessel
        /// process on the clock (1 - rho^2) I (see the class comment).
        T forward_step(const T &F, const T &shift, const T &I, const T &rho_bar2, bool orthogonal, const T &index,
                       double z) const
        {
            using std::exp;
            using std::pow;
            using std::sqrt;
            if (beta_ == 1.0) // lognormal given the vol path
                return orthogonal ? T(F * exp(shift - 0.5 * I + sqrt(rho_bar2 * I) * z)) : T(F * exp(shift - 0.5 * I));
            const Real b1 = 1.0 - beta_;
            const T Y = pow(F, b1) / b1 + shift;
            if (!(Y > 0.0)) // the correlated part alone took it to 0
                return T(0.0);
            if (!orthogonal) // |rho| = 1: no noise left, the drift's ODE d(Y^2) = -2c alpha^2 dt
            {
                const T X = Y * Y - beta_ / b1 * I;
                return X > 0.0 ? T(pow(b1 * b1 * X, 0.5 / b1)) : T(0.0);
            }
            const T tau = rho_bar2 * I;
            const T u = Y * Y / (2.0 * tau);
            constexpr bool aad = !std::is_same_v<T, double>;
            const BesselQuantile q = absorbed_besq_quantile(to_double(u), to_double(index), z, aad);
            if (!(q.s > 0.0))
                return T(0.0);
            T s(q.s);
            if constexpr (aad) // exact value, exact first derivatives (implicit function theorem)
                s = q.s + q.ds_du * (u - to_double(u)) + q.ds_dnu * (index - to_double(index));
            return pow(b1 * b1 * 2.0 * tau * s, 0.5 / b1);
        }

        T f0_{}, r_{}, alpha0_{}, rho_{}, nu_{};
        Real beta_ = 0.5;
        Time max_dt_;
        int refinement_ = 1; // multilevel Monte Carlo: each max_dt step split in r

        TimeLine timeline_;
        TimeLine sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        std::size_t sim_dim_ = 0;
        std::vector<T *> params_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_SABR_SIM_MODEL_HPP
