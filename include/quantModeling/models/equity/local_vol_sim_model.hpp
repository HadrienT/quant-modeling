#ifndef QM_MODELS_EQUITY_LOCAL_VOL_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_LOCAL_VOL_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/equity/knock_out.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/equity/local_vol_step_aad.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/lazy_labels.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Single-asset Dupire local vol for the timeline simulation
     *        architecture — the flagship AAD use case (blueprint/wp/17-aad.md
     *        §6.3): every one of the (K x T) grid's points is its own
     *        differentiable parameter, so simulate_aad reports a full vector
     *        of local vegas -- 1500 of them for a 50x30 grid -- from one run.
     *
     * Unlike Black-Scholes, local vol has no exact transition density: sigma
     * depends on the evolving spot itself, so this is a log-Euler scheme on a
     * fine internal grid (add_monitoring_steps(), a max_dt between the
     * product's own, possibly sparse, event dates) rather than one exact step
     * per event -- sim_timeline() genuinely differs from the product's own
     * timeline here, the case that interface was written for from the start.
     * A step's own sigma cannot be precomputed in init() the way BS's drift
     * can: it depends on that path's own spot, so the whole diffusion is
     * recorded inside generate_path(), per path.
     *
     * The interpolation itself mirrors models/volatility.hpp's GridLocalVol
     * exactly (same bracketing, same clamping, same flat extrapolation at the
     * edges) with one difference: the grid's K/T axes stay plain double
     * (structural coordinates, not risk factors, same as a curve's pillar
     * times), but sigma_loc's *values* are T. A lookup blends at most four
     * corners with double bilinear weights, so it records a derivative
     * exactly with respect to whichever corners were touched -- not the
     * whole grid -- for every step of every path.
     *
     * With a ForwardCurve (set_forward_curve, WP 32 F2), every step's rate
     * argument is the curve's carry rate over it plus r, and discounting
     * reads its DF(t) (curve_carry.hpp): r and q become parallel shifts.
     */
    template <class T = Real>
    class LocalVolSimModel final : public ISimulationModel<T>
    {
      public:
        LocalVolSimModel(T s0, T r, T q, std::vector<Real> K_grid,
                         std::vector<Real> T_grid, std::vector<T> sigma_loc,
                         Time max_dt = 1.0 / 12.0)
            : s0_(s0), r_(r), q_(q), K_grid_(std::move(K_grid)), T_grid_(std::move(T_grid)), sigma_loc_(std::move(sigma_loc)), max_dt_(max_dt)
        {
            if (K_grid_.size() < 2 || T_grid_.size() < 2)
                throw InvalidInput(
                    "LocalVolSimModel: K_grid and T_grid need at least 2 "
                    "points each");
            if (sigma_loc_.size() != K_grid_.size() * T_grid_.size())
                throw InvalidInput(
                    "LocalVolSimModel: sigma_loc size must equal "
                    "K_grid.size() * T_grid.size()");
            slopes_ = mc::GridView<T>{K_grid_.data(), static_cast<int>(K_grid_.size()), T_grid_.data(),
                                      static_cast<int>(T_grid_.size()), nullptr}
                          .node_slopes();
            set_param_pointers();
        }

        /// See models/equity/bs_sim_model.hpp for why this exists: params_
        /// caches pointers into *this* object's own members, so a naive
        /// copy would leave them pointing at the original.
        LocalVolSimModel(const LocalVolSimModel &other)
            : s0_(other.s0_), r_(other.r_), q_(other.q_), K_grid_(other.K_grid_), T_grid_(other.T_grid_), sigma_loc_(other.sigma_loc_), slopes_(other.slopes_), max_dt_(other.max_dt_), refinement_(other.refinement_), milstein_(other.milstein_), milstein_before_dates_(other.milstein_before_dates_), carry_(other.carry_), has_last_step_(other.has_last_step_), has_knock_out_(other.has_knock_out_), has_monitors_(other.has_monitors_), generic_tape_step_(other.generic_tape_step_), timeline_(other.timeline_), sim_timeline_(other.sim_timeline_), defline_(other.defline_), event_index_of_step_(other.event_index_of_step_), sim_dim_(other.sim_dim_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return 1; }

        bool set_forward_curve(const ForwardCurve &curve) override
        {
            carry_.emplace(curve);
            set_param_pointers(); // the pillar shifts (WP 32 F3)
            return true;
        }

        void init(const TimeLine &product_timeline,
                  const std::vector<SampleDef> &defline) override
        {
            timeline_ = canonical_timeline(product_timeline);
            sim_timeline_ = add_monitoring_steps(timeline_, max_dt_);
            if (milstein_before_dates_)
                sim_timeline_ = with_maturity_jumps(sim_timeline_);
            sim_timeline_ = refine_steps(sim_timeline_, refinement_);
            defline_ = defline;
            check_barrier_assets(defline_, 1, "LocalVolSimModel");
            has_last_step_ = mc::asks_last_step(defline_);
            has_monitors_ = false;
            for (const SampleDef &d : defline_)
                has_monitors_ = has_monitors_ || !d.monitors.empty();
            has_knock_out_ = false;
            for (const SampleDef &d : defline_)
                if (mc::asks_knock_out(d))
                {
                    has_knock_out_ = true;
                    // The conditioned step is no longer lognormal given the
                    // path before it: Black's formula over it would be wrong.
                    if (mc::asks_last_step(d))
                        throw InvalidInput("knockOutAbove() / knockOutBelow() and lastStepCall() / lastStepPut() "
                                           "/ lastStepDigital() on the same date: the knock-out conditions the "
                                           "step the last-step expectation integrates over");
                }

            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            if (carry_)
            {
                carry_->set_steps(sim_timeline_);
                carry_->set_events(timeline_, defline_);
            }

            // Every fine-grid step draws: add_monitoring_steps() only ever
            // returns points strictly after t = 0 (blueprint's own "draws"
            // rule -- unlike BS there is no exact-transition first point to
            // skip).
            sim_dim_ = sim_timeline_.size();
        }

        /// Multilevel Monte Carlo: each max_dt step split into r (log-Euler
        /// has an O(h) bias, the levels remove it).
        bool set_refinement(int r) override
        {
            if (r < 1)
                return false;
            refinement_ = r;
            return true;
        }

        /// The Milstein step instead of log-Euler (WP 26 P4b): strong order 1,
        /// MLMC's levels then decay as h^2. CPU only (describe_device
        /// refuses it), and the deflated spot is no longer an exact
        /// martingale on the grid (deflated_spot_mean refuses it).
        void set_milstein(bool on) { milstein_ = on; }

        /// Milstein on every step but the ones that reach a product date,
        /// which stay log-Euler (#371): the closed forms over the step into a
        /// date -- lastStep*(), a knock-out's conditioned draw, multilevel's
        /// coarse path conditioned on the fine one -- need it lognormal given
        /// its start; the steps between dates may then take the strong order
        /// one. Priced on the GPU too (#371 M1); its risks stay on the CPU's
        /// tape. A bridge survival is computed on
        /// every step: with one, the coarse path is not conditioned.
        ///
        /// The steps also end at the grid's maturity jumps (#371 b):
        /// build_local_vol_grid puts a column on each side of every slice
        /// (T_i and T_i (1 + 1e-9), maturities_t), since eSSVI's dw/dT is
        /// piecewise constant, so sigma_loc jumps in T there. A step reads
        /// sigma_loc at its end: a jump inside a coarse step is read by the
        /// coarse step and only by the fine path's second half, an
        /// O(dsigma sqrt h) gap whatever the scheme, which caps beta at 1
        /// (with_maturity_jumps). Measured on SPY's grid, WP 26 §26.5. One
        /// more step per slice before the last date.
        void set_milstein_before_dates(bool on) { milstein_before_dates_ = on; }

        /// On the CPU tape, record every step operation by operation
        /// (mc::local_vol_step, the GPU's oracle) instead of as one node
        /// (mc::local_vol_step_fused, issue 634): the same values to the bit,
        /// the adjoints to their rounding. For the tests that compare them.
        void set_generic_tape_step(bool on) { generic_tape_step_ = on; }

        /// Giles & Szpruch's coarse-path conditioning (WP 26 §26): the
        /// log-Euler step is lognormal given its draw's first part, so the
        /// last step's expectation and the bridge through the midpoint have
        /// closed forms. The Milstein step is not lognormal: declined.
        /// Measured (qm_mlmc_conditional_bench, skewed 5 x 3 surface, levels
        /// 0..6, 200 000 paths each, 2026-11-24): a digital's corrections
        /// 4.4 times less noisy at every level (multilevel cost / 3.2), a
        /// lastStepCall vanilla's 5.8 times, a continuous barrier's -18 %;
        /// the rate stays log-Euler's, beta ~ 0.5 (WP 26 §26.1).
        bool condition_on_fine_half_steps(std::span<const double> half, std::span<const double> share) override
        {
            if (half.empty() && share.empty())
            {
                half_ = {}, share_ = {};
                return true;
            }
            if (milstein_ || half.size() != sim_timeline_.size() || share.size() != half.size())
                return false;
            if (milstein_before_dates_)
                for (const SampleDef &d : defline_)
                    for (const StepMonitor &m : d.monitors)
                        if (m.kind == StepQuantity::Survival)
                            return false;
            half_ = half, share_ = share;
            return true;
        }
        bool milstein() const { return milstein_; }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return sim_dim_; }

        /// Every fine-grid step draws: the one diffusion draw.
        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, 1, 1};
        }

        void generate_path(std::span<const double> gaussians,
                           Scenario<T> &path) const override
        {
            using std::exp;
            using std::sqrt;

            if (has_last_step_ && milstein_)
                throw InvalidInput("LocalVolSimModel: lastStepCall() / lastStepPut() / lastStepDigital() need the "
                                   "log-Euler step, whose last step is lognormal; the Milstein step is not");
            if (has_knock_out_ && milstein_)
                throw InvalidInput("LocalVolSimModel: knockOutAbove() / knockOutBelow() need the log-Euler step, "
                                   "whose step into the date is lognormal; the Milstein step is not");

            // Barrier monitoring (WP 26 P2): each event's survivals are the
            // product of the bridge survivals over the fine steps since the
            // previous event, each at the step's own local volatility. A
            // last-step expectation (WP 27 §8 rung 1) starts as the payoff of
            // the spot (an event with no step before it) and is computed on
            // the step that reaches its event.
            T S = s0_;
            const auto start_event = [&](std::size_t e)
            {
                path[e].monitored.assign(defline_[e].monitors.size(), T(1.0));
                if (has_last_step_)
                    mc::fill_last_step(defline_[e], path[e], S, T(0.0));
            };
            std::size_t next = 0; // the event the current step leads to
            // The path's last grid cell: each step's searches start there,
            // and find the same cell (lower_index_from; #451).
            mc::GridHint hint;
            // One tape node a step (issue 634) where nothing reads the step's
            // variance or its draw's parts: no bridge survival, no last-step
            // expectation, no knock-out, no conditioned coarse path, log-Euler.
            constexpr bool tape = std::is_same_v<T, aad::Number>;
            const bool fused = tape && !generic_tape_step_ && !has_monitors_ && !has_last_step_ &&
                               !has_knock_out_ && half_.empty() && !milstein_ && !milstein_before_dates_;
            if (!defline_.empty())
                start_event(0);

            Time t_prev = 0.0;
            for (std::size_t k = 0; k < sim_timeline_.size(); ++k)
            {
                const Time t = sim_timeline_[k];
                const Time dt = t - t_prev;

                const T S_before = S;
                // The step's rate: r, or the curve's carry over it plus r.
                const T rk = carry_ ? carry_->step_rate(k, r_) : r_;
                // Conditioned on the fine path (condition_on_fine_half_steps):
                // the step is S_before e^{drift + sd z}, z = a + sqrt(1 - w) z',
                // so its first w of the way ends at the midpoint below (the
                // Brownian interpolant at the fine path's increment), and its
                // end is lognormal around a with log-variance var (1 - w).
                const bool conditioned = !half_.empty() && share_[k] < 1.0;
                const double a = conditioned ? half_[k] : 0.0, w = conditioned ? share_[k] : 0.0;

                // A knock-out at the date this step reaches (#369): the step,
                // or on a coarse path conditioned on the fine one its part
                // after the fine sub-step a (z' above, the fine path's own
                // last draw), drawn conditioned on survival.
                const std::ptrdiff_t reached = event_index_of_step_[k];
                const mc::KnockOutCorridor ko = has_knock_out_ && reached >= 0
                                                    ? mc::knock_out_corridor(defline_[static_cast<std::size_t>(reached)])
                                                    : mc::KnockOutCorridor{};
                T var, survival(1.0);
                if (ko.active())
                {
                    using std::log;
                    const T sig = mc::local_vol_bilinear(grid(), S, t, &hint);
                    const T step_drift = (rk - q_ - 0.5 * sig * sig) * dt; // local_vol_step's
                    const T vol_sqrt_dt = sig * sqrt(dt);
                    var = vol_sqrt_dt * vol_sqrt_dt;
                    const double rest = 1.0 - w; // the conditioned share of the step
                    const T S_start = conditioned ? T(S_before * exp(step_drift * w + vol_sqrt_dt * a)) : S_before;
                    const T mean = step_drift * rest, sd = vol_sqrt_dt * sqrt(rest);
                    T z((gaussians[k] - a) / sqrt(rest));
                    survival = mc::condition_on_survival(ko, T(log(S_start)), mean, sd, z, mc::knock_out_log_refs<T>(ko, path));
                    if (conditioned)
                        S = S_start * exp(mean + sd * z);
                    else // the plain step on the conditioned draw: the IR's step, bit for bit
                        mc::local_vol_step(grid(), rk, q_, S, t, dt, z, &hint);
                }
                else if (fused)
                {
                    if constexpr (tape) // var stays unset: nothing reads it (see `fused`)
                        mc::local_vol_step_fused(grid(), rk, q_, S, t, dt, gaussians[k], &hint);
                }
                else
                    var = milstein_ || (milstein_before_dates_ && reached < 0)
                              ? mc::local_vol_milstein_step(grid(), rk, q_, S, t, dt, gaussians[k])
                              : mc::local_vol_step(grid(), rk, q_, S, t, dt, gaussians[k], &hint);
                t_prev = t;
                // local_vol_step's (r - q - sigma^2 / 2) dt, where it is read
                const auto drift = [&]
                { return T((rk - q_) * dt - 0.5 * var); };

                if (next < defline_.size())
                {
                    const std::vector<StepMonitor> &bars = defline_[next].monitors;
                    std::vector<T> &surv = path[next].monitored;
                    T S_mid = S;
                    if (conditioned)
                        S_mid = S_before * exp(drift() * w + sqrt(var) * a);
                    for (std::size_t b = 0; b < bars.size(); ++b)
                        if (bars[b].kind == StepQuantity::Survival)
                            surv[b] *= conditioned
                                           ? mc::bridge_survival(S_before, S_mid, bars[b].level, bars[b].above, T(var * w)) *
                                                 mc::bridge_survival(S_mid, S, bars[b].level, bars[b].above,
                                                                     T(var * (1.0 - w)))
                                           : mc::bridge_survival(S_before, S, bars[b].level, bars[b].above, var);
                }

                const std::ptrdiff_t event = reached;
                if (event < 0)
                    continue;
                if (ko.active())
                    path[static_cast<std::size_t>(event)].monitored[static_cast<std::size_t>(ko.slot)] = survival;
                if (has_last_step_) // this step reaches the event: log-Euler, forward S_before e^{(r - q) dt}
                {
                    const SampleDef &d = defline_[static_cast<std::size_t>(event)];
                    Sample<T> &smp = path[static_cast<std::size_t>(event)];
                    if (conditioned)
                        mc::fill_last_step(d, smp, T(S_before * exp(drift() + sqrt(var) * a + 0.5 * var * (1.0 - w))),
                                           T(var * (1.0 - w)));
                    else
                        mc::fill_last_step(d, smp, T(S_before * exp((rk - q_) * dt)), var);
                }
                next = static_cast<std::size_t>(event) + 1;
                if (next < defline_.size())
                    start_event(next);

                Sample<T> &smp = path[static_cast<std::size_t>(event)];
                smp.spots.assign(1, S);
                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                if (def.inst_vol)
                    smp.inst_vol = mc::local_vol_bilinear(grid(), S, t);
                if (carry_)
                {
                    carry_->write_rates(def, static_cast<std::size_t>(event), t, S, r_, q_, smp);
                    continue;
                }
                smp.numeraire = exp(r_ * t);
                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t m = 0; m < def.discount_mats.size(); ++m)
                    smp.discounts[m] = exp(-r_ * (def.discount_mats[m] - t));

                smp.forwards.resize(def.forward_mats.size());
                for (std::size_t m = 0; m < def.forward_mats.size(); ++m)
                {
                    const Time mat = def.forward_mats[m];
                    smp.forwards[m] = S * exp((r_ - q_) * (mat - t));
                }
            }
        }

        /// The step generate_path() takes without step monitors -- log-Euler,
        /// or Milstein where the settings say so -- with its forward tangent,
        /// through sigma(S), dsigma/dS and, on a Milstein step, d2sigma/dS2.
        bool log_spot_tangent(std::span<const double> gaussians, std::span<const double> direction,
                              std::span<double> log_spot, std::span<double> dlog_spot) const override
        {
            if constexpr (!std::is_same_v<T, Real>)
                return false;
            else
            {
                const mc::GridView<Real> g = grid();
                double S = s0_, dL = 0.0; // dL = d ln S / dy
                Time t_prev = 0.0;
                std::size_t done = 0;
                for (std::size_t k = 0; k < sim_timeline_.size() && done < log_spot.size(); ++k)
                {
                    const Time t = sim_timeline_[k], dt = t - t_prev;
                    t_prev = t;
                    const double sdt = std::sqrt(dt), z = gaussians[k], dz = direction[k];
                    const std::ptrdiff_t event = event_index_of_step_[k];
                    const double mu = (carry_ ? carry_->step_rate(k, r_) : r_) - q_;
                    double slope = 0.0;
                    const double sig = mc::local_vol_with_slope(g, S, t, slope);
                    const double dS = S * dL, dsig = slope * dS;
                    double inc = (mu - 0.5 * sig * sig) * dt + sig * sdt * z;
                    double dinc = -sig * dsig * dt + sdt * (dsig * z + sig * dz);
                    if (milstein_ || (milstein_before_dates_ && event < 0))
                    {
                        const double half_dt = 0.5 * dt, w = z * z - 1.0, b = sig * S * slope;
                        const double db = (dsig * S + sig * dS) * slope + sig * S * vol_curvature(g, S, t) * dS;
                        inc += half_dt * b * w;
                        dinc += half_dt * (db * w + 2.0 * b * z * dz);
                    }
                    S *= std::exp(inc);
                    dL += dinc;
                    if (event >= 0 && static_cast<std::size_t>(event) < log_spot.size())
                    {
                        log_spot[static_cast<std::size_t>(event)] = std::log(S);
                        dlog_spot[static_cast<std::size_t>(event)] = dL;
                        done = static_cast<std::size_t>(event) + 1;
                    }
                }
                return true;
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<LocalVolSimModel<T>>(*this);
        }

        bool monitors_barriers() const override { return true; }

        bool describe_device(DeviceModel &d) const override
        {
            if constexpr (!std::is_same_v<T, Real>)
                return false;
            else
            {
                if (milstein_)
                    return false; // the device's step into a date is log-Euler
                d = DeviceModel{};
                d.kind = DeviceModel::Kind::LocalVol;
                d.r = r_;
                d.q = q_;
                d.s0 = {s0_};
                d.K = K_grid_;
                d.T_grid = T_grid_;
                d.grid = sigma_loc_;
                d.t = sim_timeline_;
                d.draws.assign(sim_timeline_.size(), 1);
                d.milstein_before_dates = milstein_before_dates_;
                d.event.clear();
                for (const std::ptrdiff_t e : event_index_of_step_)
                    d.event.push_back(static_cast<int>(e));
                // WP 32 F4: the curve, and each step's carry rate as this model's.
                if (carry_)
                {
                    d.curve = carry_->tables().curve();
                    d.step_carry = carry_->tables().step_rates();
                }
                return true;
            }
        }

        /// The log-Euler step is exact in mean: S(t) / N(t) is a martingale
        /// on the grid, E = S0 e^{-q t}.
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset != 0 || milstein_ || milstein_before_dates_)
                return false;
            mean = to_double(s0_) * std::exp(-to_double(q_) * t);
            if (carry_)
                mean *= carry_->deflated_spot_ratio(t);
            return true;
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override
        {
            return labels_.get([this]
                               { return make_labels(); });
        }

        const std::vector<Real> &K_grid() const { return K_grid_; }
        const std::vector<Real> &T_grid() const { return T_grid_; }

      private:
        /// `grid` plus the left column of each of the grid's maturity jumps
        /// (two columns closer than 1e-6 T: build_local_vol_grid's T_i and
        /// T_i (1 + 1e-9)) inside the product's life, for
        /// set_milstein_before_dates. A step reads sigma_loc at its end, so
        /// the step ending at T_i reads the left column and the next one
        /// the right: on every level alike.
        ///
        /// A jump is added even within TIMELINE_EPS of a point already there
        /// (#725 item 3): canonical_timeline would merge the two, so the
        /// points are merged here by hand and only a point on the jump to
        /// rounding (kOnTheJump) stands for it. Before #725 such a jump was
        /// left out, and a point up to an hour after it (a date or a step
        /// point) ended a step that read the right column over its whole
        /// length while the fine path's sub-steps before the jump read the
        /// left one: an O(dsigma sqrt h) gap on every level for that slice.
        /// The extra step is shorter than an hour; event_indices takes the
        /// closest point, so no date moves.
        TimeLine with_maturity_jumps(const TimeLine &grid) const
        {
            // Years: 3e-5 s, far below any step and above the rounding of a
            // date's or a slice's year fraction (~1e-16).
            constexpr Time kOnTheJump = 1e-12;
            TimeLine out = grid;
            const Time last = timeline_.empty() ? 0.0 : timeline_.back();
            for (std::size_t j = 0; j + 1 < T_grid_.size(); ++j)
            {
                const Time left = T_grid_[j];
                if (T_grid_[j + 1] - left > 1e-6 * T_grid_[j + 1] || left <= kOnTheJump || left >= last - kOnTheJump)
                    continue;
                const auto near = std::lower_bound(grid.begin(), grid.end(), left - kOnTheJump);
                if (near == grid.end() || *near > left + kOnTheJump)
                    out.push_back(left);
            }
            std::sort(out.begin(), out.end());
            return out;
        }

        /// d2sigma/dS2 of local_vol_with_slope's lookup (0 where its slope
        /// is), for log_spot_tangent's Milstein steps.
        static double vol_curvature(const mc::GridView<Real> &g, double S, double t)
        {
            int idx[4], j0, j1;
            double d2w[4];
            g.strike_hermite_curvature(S, idx, d2w);
            t = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
            mc::bracket(g.T_grid, g.nT, t, j0, j1);
            const double dT = g.T_grid[j1] - g.T_grid[j0];
            const double wT = (dT > 1e-12) ? (t - g.T_grid[j0]) / dT : 0.0;
            double out = 0.0;
            for (int k = 0; k < 4; ++k)
                out += d2w[k] * ((1.0 - wT) * g.at(idx[k], j0) + wT * g.at(idx[k], j1));
            return out;
        }

        /// The grid as the shared step functors take it (path_steps.hpp).
        mc::GridView<T> grid() const
        {
            return {K_grid_.data(), static_cast<int>(K_grid_.size()), T_grid_.data(),
                    static_cast<int>(T_grid_.size()), sigma_loc_.data(), slopes_.empty() ? nullptr : slopes_.data()};
        }

        void set_param_pointers()
        {
            params_.clear();
            params_.reserve(3 + sigma_loc_.size());
            for (T *p : {&s0_, &r_, &q_})
                params_.push_back(p);
            for (T &s : sigma_loc_)
                params_.push_back(&s);
            if (carry_)
                for (T &shift : carry_->shifts())
                    params_.push_back(&shift);
            labels_.invalidate();
        }

        /// parameters()' labels, in the same order (built on request,
        /// issue 659).
        std::vector<std::string> make_labels() const
        {
            std::vector<std::string> labels{"spot", "rate", "div"};
            labels.reserve(params_.size());
            const std::size_t nT = T_grid_.size();
            for (std::size_t i = 0; i < K_grid_.size(); ++i)
                for (std::size_t j = 0; j < nT; ++j)
                    labels.push_back("lvol[" + std::to_string(i) + "," + std::to_string(j) + "]");
            if (carry_)
                labels.insert(labels.end(), carry_->shift_labels().begin(), carry_->shift_labels().end());
            return labels;
        }

        T s0_{}, r_{}, q_{};
        std::vector<Real> K_grid_, T_grid_;
        std::vector<T> sigma_loc_;
        /// The strike nodes' Hermite slopes (GridView::node_slopes(), the
        /// same bits as computing them at each lookup), so that a step's
        /// lookup does no division for them (#451). With the lookup's
        /// value-only weights and the path's grid hint, perf_matrix's
        /// local-vol lookback (CPU PCG32, 708,562 paths, one core of the
        /// server, 2026-12-15): 4.81-4.86 s -> 4.00-4.15 s, the same bits
        /// (blueprint/wp/26-performance.md §29).
        std::vector<double> slopes_;
        Time max_dt_;
        int refinement_ = 1; // multilevel Monte Carlo: each max_dt step split in r
        bool milstein_ = false;
        bool milstein_before_dates_ = false; ///< Milstein except on the steps reaching a date (#371)
        std::optional<ModelCurve<T>> carry_; ///< WP 32: r_, q_ are then shifts over it
        bool has_last_step_ = false;         ///< the defline asks for a lastStep*() expectation
        bool has_knock_out_ = false;         ///< the defline asks for a knock-out (#369)
        bool has_monitors_ = false;          ///< a bridge survival or a last step is asked somewhere
        bool generic_tape_step_ = false;     ///< set_generic_tape_step

        TimeLine timeline_;     // the product's own event dates
        TimeLine sim_timeline_; // timeline_ plus internal Euler steps
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_; // -1, or an index into defline_
        std::size_t sim_dim_ = 0;
        /// condition_on_fine_half_steps(): per drawing step, the fine level's
        /// first sub-step's part of the draw and its share of the step
        /// (empty: unconditional). Not copied by clone(): the engine sets it
        /// on the coarse model it owns.
        std::span<const double> half_, share_;

        std::vector<T *> params_;
        LazyLabels labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_LOCAL_VOL_SIM_MODEL_HPP
