#ifndef QM_MODELS_EQUITY_SLV_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_SLV_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/lazy_labels.hpp"
#include "quantModeling/models/equity/knock_out.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/simulation_model.hpp"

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
     * @brief Stochastic-local volatility (Heston dynamics, Dupire-exact
     *        marginals) for the timeline simulation architecture -- issue
     *        #37's SLV item, priced/differentiated with a *pre-calibrated*
     *        leverage grid (market/slv_calibration.hpp).
     *
     *   dS/S = (r - q) dt + L(S,t) sqrt(v) dW1
     *   dv   = kappa (theta - v) dt + xi sqrt(v) dW2,   dW1 dW2 = rho dt
     *
     * This is exactly BatesSimModel's Heston piece (lambda = 0: same full-
     * truncation Euler scheme for v, Lord-Koekkoek-van Dijk, same variance
     * floor and the same reason for it -- aad::sqrt's adjoint is +inf at 0)
     * with the spot's diffusion coefficient sqrt(v) replaced by L(S,t)
     * sqrt(v), and L looked up from a (K,T) grid exactly the way
     * LocalVolSimModel looks up sigma_loc: same bilinear bracketing, same
     * flat extrapolation at the edges, K/T axes staying double (structural
     * grid coordinates) while the grid's *values* are T -- so simulate_aad
     * reports a risk per leverage grid point alongside v0/kappa/theta/xi/
     * rho, the same "local vega" flagship use case §6.3 describes for pure
     * local vol, now on the leverage surface instead.
     *
     * The leverage grid itself is calibrated once, offline, by
     * market/slv_calibration.hpp's particle method (Real-only -- the
     * calibration does not need AAD, only the pricing/risk run does). This
     * model does not calibrate anything: it takes L(K,T) as data, same
     * relationship LocalVolSimModel has to Dupire's own calibration.
     */
    template <class T = Real>
    class SLVSimModel final : public ISimulationModel<T>
    {
      public:
        SLVSimModel(T s0, T r, T q, T v0, T kappa, T theta, T xi, T rho,
                    std::vector<Real> K_grid, std::vector<Real> T_grid,
                    std::vector<T> leverage, Time max_dt = 1.0 / 50.0)
            : s0_(s0), r_(r), q_(q), v0_(v0), kappa_(kappa), theta_(theta), xi_(xi), rho_(rho), K_grid_(std::move(K_grid)), T_grid_(std::move(T_grid)), leverage_(std::move(leverage)), max_dt_(max_dt)
        {
            if (to_double(v0_) < 0.0)
                throw InvalidInput("SLVSimModel: v0 must be >= 0");
            if (to_double(kappa_) <= 0.0)
                throw InvalidInput("SLVSimModel: kappa must be > 0");
            if (to_double(theta_) <= 0.0)
                throw InvalidInput("SLVSimModel: theta must be > 0");
            if (to_double(xi_) <= 0.0)
                throw InvalidInput("SLVSimModel: xi must be > 0");
            if (to_double(rho_) < -1.0 || to_double(rho_) > 1.0)
                throw InvalidInput("SLVSimModel: rho must be in [-1, 1]");
            if (K_grid_.size() < 2 || T_grid_.size() < 2)
                throw InvalidInput("SLVSimModel: K_grid and T_grid need at least 2 points each");
            if (leverage_.size() != K_grid_.size() * T_grid_.size())
                throw InvalidInput("SLVSimModel: leverage size must equal K_grid.size() * T_grid.size()");
            set_param_pointers();
        }

        /// See models/equity/bs_sim_model.hpp for why this exists.
        SLVSimModel(const SLVSimModel &other)
            : s0_(other.s0_), r_(other.r_), q_(other.q_), v0_(other.v0_), kappa_(other.kappa_), theta_(other.theta_), xi_(other.xi_), rho_(other.rho_), K_grid_(other.K_grid_), T_grid_(other.T_grid_), leverage_(other.leverage_), max_dt_(other.max_dt_), refinement_(other.refinement_), scheme_(other.scheme_), carry_(other.carry_), timeline_(other.timeline_), sim_timeline_(other.sim_timeline_), defline_(other.defline_), event_index_of_step_(other.event_index_of_step_), sim_dim_(other.sim_dim_), has_last_step_(other.has_last_step_), has_knock_out_(other.has_knock_out_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return 1; }

        /// The forward curve's carry and discounting (WP 32 F2), r and q as
        /// parallel shifts over it (curve_carry.hpp).
        bool set_forward_curve(const ForwardCurve &curve) override
        {
            carry_.emplace(curve);
            set_param_pointers(); // the pillar shifts (WP 32 F3)
            return true;
        }

        void init(const TimeLine &product_timeline,
                  const std::vector<SampleDef> &defline) override
        {
            refuse_bridge_survivals(defline, "SLVSimModel");
            has_last_step_ = mc::asks_last_step(defline);
            // Knock-outs (#369): the spot's step conditioned on survival,
            // lognormal given the variance and the leverage at its start.
            has_knock_out_ = mc::check_knock_outs(defline, "SLVSimModel");
            timeline_ = canonical_timeline(product_timeline);
            sim_timeline_ = refine_steps(add_monitoring_steps(timeline_, max_dt_), refinement_);
            defline_ = defline;

            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            if (carry_)
            {
                carry_->set_steps(sim_timeline_);
                carry_->set_events(timeline_, defline_);
            }

            // Every fine-grid step draws two correlated normals (spot,
            // variance) -- same shape as BatesSimModel without the two
            // jump draws.
            sim_dim_ = 2 * sim_timeline_.size();
        }

        /// Multilevel Monte Carlo (WP 26 §9.5): each max_dt step split into
        /// r -- the Heston dynamics times the leverage, full-truncation Euler.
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

        /// Every fine-grid step draws: spot and the variance shock's independent part.
        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, 2, 2};
        }

        void generate_path(std::span<const double> gaussians,
                           Scenario<T> &path) const override
        {
            using std::exp;
            using std::max;
            using std::sqrt;

            T S = s0_;
            T v = v0_;
            // The last-step expectations (WP 27 §8 rung 1), as BatesSimModel.
            if (has_last_step_ && !defline_.empty())
                mc::fill_last_step(defline_[0], path[0], S, T(0.0));
            Time t_prev = 0.0;
            std::size_t g = 0;
            for (std::size_t i = 0; i < sim_timeline_.size(); ++i)
            {
                const Time t = sim_timeline_[i];
                const Time dt = t - t_prev;
                const double z_spot = gaussians[g++];
                const double z_indep = gaussians[g++];
                const std::ptrdiff_t event = event_index_of_step_[i];
                const T S_before = S;
                // The step's rate: r, or the curve's carry over it plus r.
                const T rk = carry_ ? carry_->step_rate(i, r_) : r_;
                T var(0.0);
                if (has_last_step_ && event >= 0) // the step's log-variance L^2 v+ dt, as slv_step takes it
                {
                    const T lev = mc::slv_step_leverage(leverage_grid(), heston(), S, v, t, dt);
                    var = lev * lev * max(v, mc::variance_floor()) * dt;
                }
                bool stepped = false;
                const mc::KnockOutCorridor ko = has_knock_out_ && event >= 0
                                                    ? mc::knock_out_corridor(defline_[static_cast<std::size_t>(event)])
                                                    : mc::KnockOutCorridor{};
                if (ko.active()) // a knock-out at the date (#369)
                {
                    using std::log;
                    T survival(1.0);
                    if constexpr (std::is_same_v<T, Real>)
                        if (scheme_ == mc::VarianceScheme::QE) // the variance first, then the spot's law given it
                        {
                            double mean, sd;
                            const double L = mc::slv_step_leverage(leverage_grid(), heston(), S, v, t, dt);
                            mc::qe_variance_step(heston(), L, rk, q_, v, dt, z_spot, mean, sd);
                            double z = z_indep;
                            survival = mc::condition_on_survival(ko, log(S), mean, sd, z, mc::knock_out_log_refs<T>(ko, path));
                            S = S * exp(mean + sd * z);
                            stepped = true;
                        }
                    if (!stepped) // Euler, as slv_step: z_spot drives the spot, then the variance
                    {
                        const T Lp = mc::slv_step_leverage(leverage_grid(), heston(), S, v, t, dt);
                        const T v_plus = max(v, mc::variance_floor());
                        const T sqrt_v_plus = sqrt(v_plus);
                        const T mean = (rk - q_ - 0.5 * Lp * Lp * v_plus) * dt;
                        const T sd = Lp * sqrt_v_plus * std::sqrt(dt);
                        T z(z_spot);
                        survival = mc::condition_on_survival(ko, T(log(S)), mean, sd, z, mc::knock_out_log_refs<T>(ko, path));
                        // slv_step on the conditioned draw: the IR's step
                        mc::slv_step(leverage_grid(), heston(), rk, q_, S, v, t, dt, z, z_indep);
                        stepped = true;
                    }
                    mc::write_knock_out(defline_[static_cast<std::size_t>(event)],
                                        path[static_cast<std::size_t>(event)], ko, survival);
                }
                if constexpr (std::is_same_v<T, Real>)
                    if (!stepped && scheme_ == mc::VarianceScheme::QE) // z_spot drives the variance (#317)
                    {
                        mc::slv_qe_step(leverage_grid(), heston(), rk, q_, S, v, t, dt, z_spot, z_indep);
                        stepped = true;
                    }
                if (!stepped)
                    mc::slv_step(leverage_grid(), heston(), rk, q_, S, v, t, dt, z_spot, z_indep);
                t_prev = t;

                if (event < 0)
                    continue;
                if (has_last_step_) // given v: lognormal, forward S e^{(r - q) dt}
                    mc::fill_last_step(defline_[static_cast<std::size_t>(event)], path[static_cast<std::size_t>(event)],
                                       T(S_before * exp((rk - q_) * dt)), var);

                Sample<T> &smp = path[static_cast<std::size_t>(event)];
                smp.spots.assign(1, S);
                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                if (def.inst_vol) // the vol slv_step would apply from here: L(S_t, t) sqrt(v_t+)
                    smp.inst_vol = mc::leverage_staircase(leverage_grid(), S, t) * sqrt(max(v, mc::variance_floor()));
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

        /// The path along W_perp (#747): given the variance's draws the
        /// variance path is fixed, and the log-spot a function of y alone.
        /// Euler, the scheme of every risk run; QE is refused.
        bool prepare_log_spot_line() override
        {
            using std::sqrt;
            line_steps_.clear();
            const bool qe = std::is_same_v<T, Real> && scheme_ == mc::VarianceScheme::QE;
            if (qe || !(std::fabs(to_double(rho_)) < 1.0) || sim_timeline_.empty())
                return false;
            Time t_prev = 0.0;
            for (std::size_t i = 0; i < sim_timeline_.size(); ++i)
            {
                const Time t = sim_timeline_[i], dt = t - t_prev;
                t_prev = t;
                // leverage_staircase's column at the step's end
                const Time tc = std::clamp(t, T_grid_.front(), T_grid_.back());
                const int j = mc::lower_index(T_grid_.data(), static_cast<int>(T_grid_.size()), tc);
                const T drift = ((carry_ ? carry_->step_rate(i, r_) : r_) - q_) * dt;
                line_steps_.push_back({dt, std::sqrt(dt), std::sqrt(dt / sim_timeline_.back()), drift, to_double(drift),
                                       static_cast<std::size_t>(j > 0 ? j - 1 : 0)});
            }
            rho_perp_ = sqrt(1.0 - rho_ * rho_);
            // The nodes' values, a time column contiguous: the root searches
            // walk the path several times.
            const std::size_t nK = K_grid_.size(), nT = T_grid_.size();
            leverage_values_.resize(nK * nT);
            for (std::size_t i = 0; i < nK; ++i)
                for (std::size_t j = 0; j < nT; ++j)
                    leverage_values_[j * nK + i] = to_double(leverage_[i * nT + j]);
            return true;
        }

        /// A step's gaussians are W_perp's, then W_v's.
        void set_log_spot_line(std::span<const double> gaussians, LogSpotLine<T> &line) const override
        {
            using std::exp;
            using std::max;
            using std::sqrt;
            const std::size_t n = line_steps_.size();
            line.steps.resize(n), line.values.resize(n), line.base.resize(n);
            line.y = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                line.y += line_steps_[i].direction * gaussians[2 * i];
            T v = v0_;
            for (std::size_t i = 0; i < n; ++i)
            {
                const LineStep &s = line_steps_[i];
                const double z_v = gaussians[2 * i + 1];
                line.base[i] = gaussians[2 * i] - line.y * s.direction;
                const T v_plus = max(v, mc::variance_floor());
                const T sqrt_v_plus = sqrt(v_plus);
                typename LogSpotLine<T>::template Step<T> &c = line.steps[i];
                c.half_var = v_plus * (0.5 * s.dt);
                c.shock = rho_ * sqrt_v_plus * (s.sqdt * z_v);
                c.perp = rho_perp_ * sqrt_v_plus * s.sqdt;
                // slv_corrected_leverage's e per unit of S dL/dS
                const T vq = max(v, 0.0);
                const T m = theta_ + (vq - theta_) * exp(-kappa_ * s.dt);
                const T vbar = max(0.5 * (vq + m), 1e-14);
                const T w = (0.5 * vq * s.dt + kappa_ * (theta_ - vq) * (s.dt * s.dt / 6.0)) * (1.0 / vbar);
                c.covariance = 2.0 * rho_ * xi_ * w;
                line.values[i] = {to_double(c.half_var), to_double(c.shock), to_double(c.perp), to_double(c.covariance)};
                v = v + kappa_ * (theta_ - v_plus) * s.dt + xi_ * sqrt_v_plus * (s.sqdt * z_v);
            }
        }

        void spots_on_line(const LogSpotLine<T> &line, const T &y, std::span<T> spot) const override
        {
            using std::exp;
            using std::max;
            using std::sqrt;
            const mc::GridView<T> g = leverage_grid();
            T S = s0_;
            int hint = -1;
            std::size_t done = 0;
            for (std::size_t i = 0; i < line_steps_.size() && done < spot.size(); ++i)
            {
                const LineStep &s = line_steps_[i];
                const auto &c = line.steps[i];
                int i0, i1;
                const T w = g.strike_weight(S, i0, i1, &hint);
                const T &l0 = g.at(i0, static_cast<int>(s.column)), &l1 = g.at(i1, static_cast<int>(s.column));
                const T raw = (1.0 - w) * l0 + w * l1;
                T L = max(raw, 1e-4);
                if (leverage_moves(to_double(raw), to_double(S)))
                    L = L * sqrt(max(1.0 + (l1 - l0) * (1.0 / (K_grid_[i1] - K_grid_[i0])) * S * c.covariance, 1e-4));
                S = S * exp(s.drift - L * L * c.half_var + L * (c.shock + c.perp * (line.base[i] + y * s.direction)));
                if (event_index_of_step_[i] >= 0)
                    spot[done++] = S;
            }
        }

        void log_spot_on_line(const LogSpotLine<T> &line, double y, std::span<double> log_spot,
                              std::span<double> slope) const override
        {
            const int nK = static_cast<int>(K_grid_.size());
            const mc::GridView<double> g{K_grid_.data(), nK, nullptr, 0, nullptr};
            double S = to_double(s0_), dx = 0.0; // dx = d ln S / dy
            int hint = -1;
            std::size_t done = 0;
            for (std::size_t i = 0; i < line_steps_.size() && done < log_spot.size(); ++i)
            {
                const LineStep &s = line_steps_[i];
                const auto &c = line.values[i];
                int i0, i1;
                const double w = g.strike_weight(S, i0, i1, &hint);
                const double *column = leverage_values_.data() + s.column * static_cast<std::size_t>(nK);
                const double l0 = column[i0], l1 = column[i1];
                const double raw = (1.0 - w) * l0 + w * l1;
                double L = std::max(raw, 1e-4), dL = 0.0; // dL: in ln S
                if (leverage_moves(raw, S))
                {
                    const double rise = (l1 - l0) * (1.0 / (K_grid_[i1] - K_grid_[i0])) * S;
                    const double one = 1.0 + rise * c.covariance, root = std::sqrt(std::max(one, 1e-4));
                    dL = rise * root + (one > 1e-4 ? 0.5 * L * rise * c.covariance / root : 0.0);
                    L *= root;
                }
                const double shock = c.shock + c.perp * (line.base[i] + y * s.direction);
                dx += dL * dx * (shock - 2.0 * L * c.half_var) + L * c.perp * s.direction;
                S = S * std::exp(s.drift_value - L * L * c.half_var + L * shock);
                if (event_index_of_step_[i] >= 0)
                    log_spot[done] = std::log(S), slope[done++] = dx;
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<SLVSimModel<T>>(*this);
        }

        bool set_variance_scheme(mc::VarianceScheme scheme) override
        {
            scheme_ = scheme;
            return true;
        }

        bool describe_device(DeviceModel &d) const override
        {
            if constexpr (!std::is_same_v<T, Real>)
                return false;
            else
            {
                d = DeviceModel{};
                d.kind = DeviceModel::Kind::SLV;
                d.r = r_;
                d.q = q_;
                d.s0 = {s0_};
                d.heston = {v0_, kappa_, theta_, xi_, rho_};
                d.K = K_grid_;
                d.T_grid = T_grid_;
                d.grid = leverage_;
                d.factors = d.stride = 2;
                d.variance_scheme = scheme_;
                d.t = sim_timeline_;
                d.draws.assign(sim_timeline_.size(), 1);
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
            if (asset != 0)
                return false;
            mean = to_double(s0_) * std::exp(-to_double(q_) * t);
            if (carry_)
                mean *= carry_->deflated_spot_ratio(t);
            return true;
        }

        /// The QE step matches the variance's conditional mean (Andersen 2008, eq. 17).
        bool variance_reversion(Real &kappa, Real &theta) const override
        {
            if (!std::is_same_v<T, Real> || scheme_ != mc::VarianceScheme::QE)
                return false;
            kappa = to_double(kappa_), theta = to_double(theta_);
            return true;
        }

        /// inst_vol is L(S, t) sqrt(v).
        Real variance_state_at(Time t, Real spot, Real inst_vol) const override
        {
            const Real root = inst_vol / to_double(mc::leverage_staircase(leverage_grid(), T(spot), t));
            return root * root;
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
        static constexpr double kVarianceFloor = 1e-10;

        /// Whether the leverage has a slope in the spot (leverage_staircase_slope):
        /// inside the strikes and above its floor.
        bool leverage_moves(double leverage, double S) const
        {
            return leverage > 1e-4 && S >= K_grid_.front() && S <= K_grid_.back();
        }

        mc::GridView<T> leverage_grid() const
        {
            return {K_grid_.data(), static_cast<int>(K_grid_.size()), T_grid_.data(),
                    static_cast<int>(T_grid_.size()), leverage_.data()};
        }

        mc::HestonParamsT<T> heston() const { return {v0_, kappa_, theta_, xi_, rho_}; }

        void set_param_pointers()
        {
            params_.clear();
            params_.reserve(8 + leverage_.size());
            for (T *p : {&s0_, &r_, &q_, &v0_, &kappa_, &theta_, &xi_, &rho_})
                params_.push_back(p);
            for (T &l : leverage_)
                params_.push_back(&l);
            if (carry_)
                for (T &shift : carry_->shifts())
                    params_.push_back(&shift);
            labels_.invalidate();
        }

        /// parameters()' labels, in the same order (built on request).
        std::vector<std::string> make_labels() const
        {
            std::vector<std::string> labels{"spot", "rate", "div", "v0", "kappa", "theta", "xi", "rho"};
            labels.reserve(params_.size());
            const std::size_t nT = T_grid_.size();
            for (std::size_t i = 0; i < K_grid_.size(); ++i)
                for (std::size_t j = 0; j < nT; ++j)
                    labels.push_back("leverage[" + std::to_string(i) + "," + std::to_string(j) + "]");
            if (carry_)
                labels.insert(labels.end(), carry_->shift_labels().begin(), carry_->shift_labels().end());
            return labels;
        }

        T s0_{}, r_{}, q_{}, v0_{}, kappa_{}, theta_{}, xi_{}, rho_{};
        std::vector<Real> K_grid_, T_grid_;
        std::vector<T> leverage_;
        Time max_dt_;
        int refinement_ = 1;                                    // multilevel Monte Carlo: each max_dt step split in r
        mc::VarianceScheme scheme_ = mc::VarianceScheme::Euler; // price runs only (#317)
        std::optional<ModelCurve<T>> carry_;                    ///< WP 32: r_, q_ are then shifts over it

        TimeLine timeline_;
        TimeLine sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        std::size_t sim_dim_ = 0;
        bool has_last_step_ = false; ///< the defline asks for a lastStep*() expectation
        bool has_knock_out_ = false; ///< the defline has a knock-out (#369)

        // prepare_log_spot_line()'s, for the init() before it (#747): not
        // copied, a clone prepares its own.
        struct LineStep
        {
            double dt, sqdt, direction; ///< direction: sqrt(dt / T)
            T drift;
            double drift_value;
            std::size_t column; ///< the leverage's, in time
        };
        std::vector<LineStep> line_steps_;
        std::vector<double> leverage_values_; ///< column-major
        T rho_perp_{};

        std::vector<T *> params_;
        LazyLabels labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_SLV_SIM_MODEL_HPP
