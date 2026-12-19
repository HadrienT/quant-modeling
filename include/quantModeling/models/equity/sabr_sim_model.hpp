#ifndef QM_MODELS_EQUITY_SABR_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_SABR_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/cev_transition.hpp"
#include "quantModeling/models/equity/sabr_step.hpp"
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
     * since alpha dW2 = dalpha / nu. The first term is known from the vol
     * path, a shift of Y; the rest is solved exactly with alpha frozen: on
     * the clock tau = (1 - rho^2) int alpha^2 dt, Y is a Bessel process of
     * dimension delta = 1 - beta / ((1 - beta)(1 - rho^2)) absorbed at 0
     * (the whole drift -c alpha^2 / Y sits on the orthogonal part's clock,
     * which is why delta depends on rho), sampled by inverting its exact
     * distribution function (models/equity/cev_transition.hpp) on the
     * step's orthogonal gaussian.
     *
     * The two are composed symmetrically (Strang splitting, issue #601):
     * each step draws the vol at mid-step from its Brownian bridge, applies
     * the shift accrued over the first half step, the Bessel step on the
     * whole step's clock, then the shift accrued over the second half. The
     * Bessel step freezes alpha at its mid-step value, clock (1 - rho^2)
     * alpha_mid^2 dt, as the split's middle operator should. Taking the whole shift before the
     * Bessel step (the scheme of #499, a Lie splitting, as in Chen,
     * Oosterlee & van der Weide 2012) left an error of first order in the
     * step at rho != 0: +1.7e-3, +7.5e-4 and +1.9e-4 at the money of
     * BENCHOP-SLV set II (T = 10, rho = -0.6) at 1/4, 1/10 and 1/50.
     * The symmetric step, measured on the GPU's paths (the same code) with
     * 64 million paths, standard error 1.6e-5: +1.15e-3, +4.5e-4, +1.2e-4,
     * +2.7e-5 and +1.6e-6 at the money at 1/2, 1/4, 1/10, 1/25 and 1/50,
     * an observed order rising from 1.3 to 1.6 where the Lie step's was 1:
     * set II is within noise at the default step. The mid-point clock
     * against the other quadratures of int alpha^2 dt (64 million paths,
     * 2026-12-14): on set II at 1/2, +1.15e-3 against +1.82e-3 by
     * Simpson's rule on the three vol values and +3.61e-3 by the
     * trapezoid; on set I (rho = 0, no shift) it costs more, -4.5e-4 at 1/2
     * and -1.2e-4 at 1/4 against Simpson's -1.0e-4 and -3.3e-5 and the
     * trapezoid's +1.1e-4 and +2.6e-5, but there at second order (-2.0e-5
     * at 1/10, so some 1e-6 at 1/50) and on a price four times larger. One
     * quadrature for every rho: a switch on rho would break the rho risk.
     *
     * At rho = 0 the shift vanishes and the forward is the absorbed CEV run
     * on the clock sum alpha_mid^2 dt, whose transitions compose: exact up
     * to that quadrature of the integrated variance (the mid-point rule on a
     * vol mid-point drawn from its exact bridge). beta = 1 is lognormal
     * given the vol path, F' = F exp(rho dalpha / nu - I / 2 + sqrt((1 -
     * rho^2) I) z), with no splitting at all (I by Simpson's rule on the
     * step's three vol values); beta = 0 is the absorbed Brownian motion
     * (delta = 1). F = 0 is absorbing: once hit, it stays, including when
     * either half of the shift takes Y below 0, or when the shift's path
     * touched 0 within its half step (issue #690). Given the vol path, that
     * path is Y_a + rho (alpha_t - alpha_a) / nu, a function of the vol
     * alone: it touches 0 when the vol's Brownian bridge between its two
     * known points meets a line, whose chance has a closed form (issue
     * #718, sabr_step.hpp's shift_crossing). Both halves' chances (the
     * second half's carried to the next step) are decided on the step's
     * own z, before the Bessel step, which takes the rest of z's uniform:
     * no extra draw, still monotone in z. At a date the path is observed,
     * the second half's chance is decided at once, on the step's fourth
     * draw (issue #718), so that no chance is left undecided where the
     * forward is read.
     *
     * The shift taken as a plain translation missed those crossings, an
     * error of order sqrt(dt) in the absorbed mass that the step barely
     * reduced: on Antonov-Spector's table 10 (beta 0.3, rho -0.8, T = 20,
     * absorbed mass 0.3064 to 0.3065 by an independent Euler scheme with a
     * bridge test on each step, steps 1/250 to 1/4000 alike), 0.3059 at
     * 1/50, which left the call at K = 1.6 2.9 bp of vol under the 2D PDE.
     * Issue #690 tested each half as a Brownian motion of the vol frozen
     * over the half, exp(-2 Y_a Y_b / (rho^2 I / 2)): the absorbed mass was
     * then short by 1.8e-3, 7.7e-4 and 4.3e-4 at 1/2, 1/5 and 1/12.5, and
     * the forward's mean off by +3.1e-3 and +1.2e-3 at 1/2 and 1/5 at beta
     * = 0 (rho -0.8, 1e7 paths, standard errors 1.5e-4 and 2.6e-4): an
     * error of first order in the step, from the vol's move within the half
     * (within a half step, the vol rises as the forward falls at rho < 0),
     * present at beta = 0 as at 0.3 and absent at nu = 0. The exact
     * crossing removes it: on table 10, short by 3.7e-4, 0.9e-4 and 0.0 at
     * 1/2, 1/5 and 1/12.5 (1e7 paths, GPU prototype of this step,
     * 2026-12-17); through gpu/sabr.hpp 0.30645 and 0.30635 at 1/5 (1e7
     * paths, seeds 1 and 1001, standard error 1.5e-4) and 0.30636 at 1/50
     * (2e7 paths), against 0.30644 +- 7e-5 by the Euler scheme at 1/1000
     * (4e7 paths); at beta = 0 the forward's mean within its standard error
     * from 1/2 on. At beta = 0 and |rho| = 1
     * the forward is a function of the vol and the absorbed mass is exact
     * at any step and any nu (SABRSimModel.AbsorbedMassIsExactAtFullCorrelation);
     * at beta = 0 and nu = 0 the three pieces of a step are Brownian
     * pieces, each absorbed exactly
     * (SABRSimModel.AbsorbedMassIsExactForTheAbsorbedBrownianMotion). What
     * is left is the split's own error next to 0 at beta > 0, where the
     * Bessel part runs on the dimension 1 - 2c / (1 - rho^2) and not the
     * model's 1 - 2c, and which is small: 2.3e-4 of mass at 1/5 at nu = 0
     * against the exact CEV (1 standard error), 3.7e-4 at 1/2 at nu = 0.3.
     * Two ways of giving the split the model's dimension were tried on the
     * GPU prototype and set aside (issue #718, WP 34 § #718): the shift's
     * halves as Bessel processes of the model's dimension driven by the
     * vol's increment (exact at nu = 0, but 0.3056 at 1/5 and the mean off
     * by 1e-3, its coupling to the vol wrong next to 0, three quantiles a
     * step), and the split in the other order, Bessel halves around the
     * shift (0.3056 at 1/5, the mean off by 1e-3). A path's last half
     * shift used to be decided by no later step: its chance at the last
     * date was left undecided, 1.1e-5 of the paths' mass at 1/50 on table
     * 10 and 1.4e-4 at 1/5, now decided on the fourth draw. The step itself
     * is sabr_step.hpp's, the one the GPU path kernel runs (src/gpu/sabr.cu,
     * issue #600).
     *
     * Draws: four gaussians per step, the forward's orthogonal shock, the
     * vol's increment over the step, the vol's bridge at mid-step (W2 at
     * dt/2 = W2(dt) / 2 + sqrt(dt) / 2 z), and the draw that decides the
     * last half shift at an observed date (used on those steps only), all
     * laid out per step (brownian_layout: three Brownian factors and one
     * more draw), so Sobol's Brownian bridge and the multilevel
     * engine's summed increments apply: the vol at the grid points depends
     * on the increments only, so a coarse multilevel step sees exactly the
     * fine steps' vol at its ends (its own mid-step bridge is an
     * independent draw, a valid but looser coupling; its fourth draw is the
     * last fine step's, on the same date). The inverse
     * distribution function is monotone in its gaussian, which is what
     * couples a coarse multilevel step to its fine steps.
     *
     * Cost: one quantile per step, 0.3 to 3 us (cev_transition.hpp), where
     * the Euler step it replaced took some 0.03 us: the price of removing
     * its bias rather than shrinking it (Euler would need a step near 1/800
     * to sit under the noise of 100,000 paths on set I). The symmetric
     * step adds one gaussian and two exponentials per step to it; the
     * shift's crossing test (#690) two more exponentials, and an erfc and
     * an inverse normal on the steps where the chance is not 0: 24.2 to
     * 24.8 s for 4e6 paths of table 10 at 1/50 on one V100 (+2.5 %, best
     * of three each). The exact crossing (#718) takes two logarithms per
     * half step where the chance is not out of reach of a double (a cheap
     * bound skips them elsewhere), and the fourth draw one more gaussian:
     * 5.8 to 6.2 s for 1e6 paths of table 10 at 1/50 on one V100 (+7 %,
     * best of five each, the GPU shared with other jobs), 687 to 719 us a
     * path on one CPU core (+5 %, 20,000 paths).
     *
     * AAD: the quantile is solved in double; its derivatives in u and in
     * the dimension's index come from the implicit function theorem and are
     * put on the tape by a first-order expansion around the solved value
     * (exact value, exact first derivatives). An absorbed step has zero
     * derivatives; its edge moves continuously, so no term is missing,
     * except at an observed date's decision on the fourth draw, where a
     * path absorbed jumps from F to 0 (sabr_step.hpp's decide_pending: F is
     * then next to 0, on some 1e-5 of the paths at 1/50).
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

            // Every fine-grid step draws four independent gaussians: the
            // forward's orthogonal shock, the vol's increment, the vol's
            // bridge at mid-step, and the draw that decides the last half
            // shift's crossing of 0 at an observed date (issue #718).
            sim_dim_ = 4 * sim_timeline_.size();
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

        bool stochastic_vol() const override { return true; }

        /// Every fine-grid step draws: the forward's orthogonal shock, the
        /// vol's increment, then the vol's bridge at mid-step (three
        /// Brownian factors), and one more draw, not a Brownian increment,
        /// that decides the last half shift's crossing of 0 at an observed
        /// date (issue #718). Under multilevel refinement a coarse step
        /// takes its last fine step's, the one that ends on the same date.
        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, 3, 4};
        }

        void generate_path(std::span<const double> gaussians,
                           Scenario<T> &path) const override
        {
            using std::exp;

            // The step is models/equity/sabr_step.hpp's, shared with the GPU
            // kernel (src/gpu/sabr.cu, issue #600).
            const sabr_detail::StepConstants<T> c = sabr_detail::step_constants(rho_, nu_, beta_);
            T F = f0_;
            T alpha = alpha0_;
            T pending(0.0); // the last step's second half shift touching 0 (sabr_step.hpp)
            Time t_prev = 0.0;
            std::size_t g = 0;
            for (std::size_t i = 0; i < sim_timeline_.size(); ++i)
            {
                const Time t = sim_timeline_[i];
                const double z_f = gaussians[g++]; // the forward's orthogonal shock
                const double z_v = gaussians[g++]; // the vol's increment over the step
                const double z_m = gaussians[g++]; // the vol's Brownian bridge at mid-step
                const double z_e = gaussians[g++]; // decides the last half shift at an observed date
                sabr_detail::step(c, F, alpha, pending, t - t_prev, z_f, z_v, z_m);
                t_prev = t;

                const std::ptrdiff_t event = event_index_of_step_[i];
                if (event < 0)
                    continue;
                sabr_detail::decide_pending(F, pending, z_e);

                Sample<T> &smp = path[static_cast<std::size_t>(event)];
                smp.spots.assign(1, F);
                smp.numeraire = exp(r_ * t);

                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                if (def.inst_vol)
                    smp.inst_vol = sabr_detail::inst_vol(F, alpha, beta_);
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
