#ifndef QM_MODELS_HYBRID_HESTON_HULL_WHITE_AAD_MODEL_HPP
#define QM_MODELS_HYBRID_HESTON_HULL_WHITE_AAD_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp"
#include "quantModeling/utils/dual.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace quantModeling
{

    namespace detail
    {
        /**
         * A coupling table and its derivatives in (kappa, theta, xi) at a
         * fixed grid position (issue #749): every node's two factors, the
         * switch's position and the four limits there. By central differences
         * of HhwCouplingTable's own functions, a node staying on the branch
         * it has at the centre (a bump that moved it across the switch would
         * read the jump as a slope). The relative bump 1e-4 leaves an error
         * of about 1e-8 of the slope.
         */
        struct HhwCouplingSlopes
        {
            using Table = HhwCouplingTable;
            static constexpr std::size_t kParams = 3;
            using Slope = std::array<double, kParams>;

            std::shared_ptr<const Table> table;
            std::array<Slope, Table::kPoints + 1> copula{}, trapezoid{};
            Slope jump_pos{};
            std::array<Slope, 2> jump_below{}, jump_above{};

            static HhwCouplingSlopes build(const mc::HestonParamsT<double> &h, double dt)
            {
                HhwCouplingSlopes out;
                out.table = shared_coupling_table(h, dt);
                const double centre = Table::switch_s(h, dt); // may lie past the table
                constexpr double rel = 1e-4;
                double mc::HestonParamsT<double>::*const params[kParams] = {&mc::HestonParamsT<double>::kappa,
                                                                            &mc::HestonParamsT<double>::theta,
                                                                            &mc::HestonParamsT<double>::xi};
                for (std::size_t q = 0; q < kParams; ++q)
                {
                    const double e = rel * h.*params[q];
                    mc::HestonParamsT<double> up = h, down = h;
                    up.*params[q] += e;
                    down.*params[q] -= e;
                    const double width = up.*params[q] - down.*params[q];
                    // Both factors' slopes at the position s, on one branch.
                    const auto slopes = [&](double s_up, double s_down, Table::Branch branch, double &c, double &t)
                    {
                        double c1 = 0.0, t1 = 0.0, c0 = 0.0, t0 = 0.0;
                        Table::factors(up, dt, s_up * up.xi * std::sqrt(dt), branch, c1, t1);
                        Table::factors(down, dt, s_down * down.xi * std::sqrt(dt), branch, c0, t0);
                        c = (c1 - c0) / width;
                        t = (t1 - t0) / width;
                    };
                    for (std::size_t j = 0; j <= Table::kPoints; ++j)
                    {
                        const double s = Table::node_sv(1.0, j);
                        slopes(s, s, s < centre ? Table::Branch::Exponential : Table::Branch::Quadratic, out.copula[j][q],
                               out.trapezoid[j][q]);
                    }
                    if (out.table->jump_cell == Table::kNoJump)
                        continue;
                    const double s_up = Table::switch_s(up, dt), s_down = Table::switch_s(down, dt);
                    if (s_up < 0.0 || s_down < 0.0) // the switch about to leave the table at V = 0
                        continue;
                    out.jump_pos[q] = (Table::grid_pos(s_up) - Table::grid_pos(s_down)) / width;
                    slopes(s_up, s_down, Table::Branch::Exponential, out.jump_below[0][q], out.jump_below[1][q]);
                    slopes(s_up, s_down, Table::Branch::Quadratic, out.jump_above[0][q], out.jump_above[1][q]);
                }
                return out;
            }
        };

        /// The process's tables with slopes, shared as shared_coupling_table's
        /// are: one costs about seven tables.
        inline std::shared_ptr<const HhwCouplingSlopes> shared_coupling_slopes(const mc::HestonParamsT<double> &h,
                                                                               double dt)
        {
            using Key = std::tuple<double, double, double, double>;
            static constexpr std::size_t kMaxTables = 256;
            static std::mutex mutex;
            static std::map<Key, std::shared_ptr<const HhwCouplingSlopes>> cache;
            const Key key{h.kappa, h.theta, h.xi, dt};
            // Built under the lock: the adjoint engine's threads all ask for
            // the same tables at once, and one build serves them.
            std::lock_guard<std::mutex> lock(mutex);
            if (const auto it = cache.find(key); it != cache.end())
                return it->second;
            if (cache.size() >= kMaxTables)
                cache.clear();
            return cache.emplace(key, std::make_shared<const HhwCouplingSlopes>(HhwCouplingSlopes::build(h, dt)))
                .first->second;
        }
    } // namespace detail

    /**
     * @brief HestonHullWhiteSimModel's path on a differentiable number type:
     *        the adjoint risks of Heston under Hull-White rates (issue #749).
     *
     * The same scheme on the same draws: QE's variance, the coupling's
     * corrections, the exact rates. A path is the pricing model's to
     * rounding (tests/testHestonHullWhiteAad.cpp runs this class on doubles
     * against it), so the risks are those of the price shown, with no Euler
     * run beside it.
     *
     * What is differentiated is the path at fixed draws, branch by branch.
     *  - At QE's atom the variance reaches 0 continuously in the parameters:
     *    V' = ln((1 - p) / tail) / beta falls to 0 where the draw meets p,
     *    then stays there with a zero derivative. Nothing is missing.
     *  - At QE's switch of branch V' jumps for a given draw, between two laws
     *    with the same mean and variance. The path's derivative misses the
     *    term of the steps that cross. At 64 steps a year it is 0 within
     *    0.4 % of a put's risks to v0, theta and xi (WP 34 § #749); a review
     *    saw it at 4 steps a year, on a payoff of the bond times the vol.
     *  - sqrt(V') has the derivative 1 / (2 sqrt(V')), integrable at the atom
     *    but with a logarithmically divergent second moment. A zero argument
     *    takes the derivative 0 (`root`).
     *  - A step from a small V multiplies the variance's derivative by about
     *    V' / E[V'], of mean 1 and second moment 1 + psi. Far below Feller's
     *    condition a path that stays there makes a product of such factors:
     *    rare paths with an enormous derivative, and a standard error that
     *    does not see the ones it missed.
     *
     * So where psi at V = 0, xi^2 / (2 kappa theta), is above kScoreFrom,
     * the exponential branch is differentiated by its law instead: V' is held
     * at its value and the density's score joins the path's (add_path_score),
     * with the move of the draw z_v that gives this V', which the rate's
     * noise reads. The variance's derivative then restarts from 0. Both ways
     * have the same mean; on a put, at V = 0's psi of 5 the path's is still 2
     * to 3 times less noisy, at 10 the score's is (WP 34 § #749). Below the
     * threshold a rare path can still weigh on the risks to kappa, theta and
     * xi.
     *
     * Parameters: spot, div, v0, kappa, theta, xi, rho (rho_{S,v}),
     * rate_vol (sigma_r), rho_spot_rate, rho_variance_rate, the curve's
     * factors, and mean_reversion when they ask for it (CurveFactors, as
     * HullWhiteEquitySimModel). The coupling table and the rates' moments
     * enter to first order around today's parameters, their derivatives
     * tabulated at init.
     */
    template <class T>
    class HestonHullWhiteAadModel final : public ISimulationModel<T>
    {
      public:
        HestonHullWhiteAadModel(Real s0, Real q, const mc::HestonParamsT<double> &heston, HullWhiteCurveModel rates,
                                HestonHullWhiteCorrelations corr, Time max_dt = 1.0 / 52.0, CurveFactors factors = {},
                                std::optional<DiscountCurve> carry = std::nullopt)
            : base_(heston), s0_(s0), q_(q), v0_(heston.v0), kappa_(heston.kappa), theta_(heston.theta), xi_(heston.xi), rho_(corr.spot_variance), sigma_r_(rates.sigma()), rho_sr_(corr.spot_rate), rho_vr_(corr.variance_rate), rates_(std::move(rates)), max_dt_(max_dt), carry_(std::move(carry))
        {
            scored_ = heston.xi * heston.xi > kScoreFrom * 2.0 * heston.kappa * heston.theta;
            // The pricing model's own checks of the parameters.
            const HestonHullWhiteSimModel checked(s0, q, heston, rates_, corr, max_dt);
            factors_ = checked_curve_factors(std::move(factors), rates_.discount().pillar_times().size());
            curve_moves_.assign(factors_.labels.size(), T(0.0));
            labels_ = {"spot", "div", "v0", "kappa", "theta", "xi", "rho",
                       "rate_vol", "rho_spot_rate", "rho_variance_rate"};
            labels_.insert(labels_.end(), factors_.labels.begin(), factors_.labels.end());
            if (factors_.mean_reversion_risk)
                labels_.push_back("mean_reversion");
            set_param_pointers();
        }

        HestonHullWhiteAadModel(const HestonHullWhiteAadModel &o)
            : base_(o.base_), s0_(o.s0_), q_(o.q_), v0_(o.v0_), kappa_(o.kappa_), theta_(o.theta_), xi_(o.xi_), rho_(o.rho_), sigma_r_(o.sigma_r_), rho_sr_(o.rho_sr_), rho_vr_(o.rho_vr_), a_move_(o.a_move_), curve_moves_(o.curve_moves_), rates_(o.rates_), max_dt_(o.max_dt_), carry_(o.carry_), factors_(o.factors_), labels_(o.labels_), timeline_(o.timeline_), sim_timeline_(o.sim_timeline_), defline_(o.defline_), event_of_step_(o.event_of_step_), today_event_(o.today_event_), steps_(o.steps_), lengths_(o.lengths_), events_(o.events_), shared_(o.shared_), scored_(o.scored_)
        {
            set_param_pointers();
        }
        HestonHullWhiteAadModel &operator=(const HestonHullWhiteAadModel &) = delete;

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            using std::exp;
            using std::max;
            refuse_bridge_survivals(defline, "HestonHullWhiteAadModel"); // lastStep*: the simulated payoff
            refuse_knock_outs(defline, "HestonHullWhiteAadModel");
            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            sim_timeline_ = add_monitoring_steps(timeline_, max_dt_);
            event_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            today_event_ = !timeline_.empty() && timeline_.front() <= TIMELINE_EPS;

            // The factors' moves of sigma_r and a, recorded once, before the paths.
            T sigma = sigma_r_, a_move = a_move_;
            for (std::size_t k = 0; k < curve_moves_.size(); ++k)
            {
                if (factors_.sigma[k] != 0.0)
                    sigma = sigma + curve_moves_[k] * factors_.sigma[k];
                if (factors_.mean_reversion[k] != 0.0)
                    a_move = a_move + curve_moves_[k] * factors_.mean_reversion[k];
            }
            const T sigma2 = sigma * sigma;
            /// A moment at a + δa, to first order.
            const auto at_a = [&](const DualA &m) -> T
            { return factors_.mean_reversion_risk ? T(m.v + a_move * m.d[0]) : T(m.v); };

            // What the step reads of the parameters, whatever its length.
            shared_.d_kappa = kappa_ - base_.kappa; // 0, on the tape
            shared_.d_theta = theta_ - base_.theta;
            shared_.d_xi = xi_ - base_.xi;
            shared_.one_m_rho2 = 1.0 - rho_ * rho_;
            shared_.load = rho_sr_ - rho_ * rho_vr_; // beta sqrt(1 - rho_{v,r}^2)

            steps_.clear();
            steps_.reserve(sim_timeline_.size());
            lengths_.clear();
            std::map<double, std::size_t> length_of_dt;
            const DualA a = DualA::variable(rates_.mean_reversion(), 0);
            Time s = 0.0;
            for (const Time t : sim_timeline_)
            {
                Step st;
                const double dt = t - s;
                st.sqdt = std::sqrt(dt);
                const detail::HhwRateMoments<DualA> m = detail::hhw_rate_moments(a, s, t);
                st.decay = at_a(m.decay);
                st.G = at_a(m.G);
                st.mean_x = sigma2 * at_a(m.mean_x);
                st.mean_I = sigma2 * at_a(m.mean_I);
                st.x_w = sigma * at_a(m.x_w);
                st.x_x = sigma * at_a(m.x_x);
                st.i_w = sigma * at_a(m.i_w);
                st.i_x = sigma * at_a(m.i_x);
                st.i_i = sigma * at_a(m.i_i);
                // One set of coefficients per distinct step length, those
                // within 1e-10 sharing one (HestonHullWhiteSimModel::init).
                constexpr double kSameDt = 1e-10;
                auto it = length_of_dt.lower_bound(dt * (1.0 - kSameDt));
                if (it == length_of_dt.end() || it->first > dt * (1.0 + kSameDt))
                {
                    it = length_of_dt.emplace(dt, lengths_.size()).first;
                    lengths_.push_back(length(dt));
                }
                st.length = it->second;
                steps_.push_back(std::move(st));
                s = t;
            }

            events_.assign(timeline_.size(), {});
            for (std::size_t e = 0; e < timeline_.size(); ++e)
            {
                const Time t = timeline_[e];
                Event &ev = events_[e];
                ev.t = t;
                ev.log_p = log_discount(t);
                ev.log_c = log_carry(t);
                const T half_y = 0.5 * sigma2 * at_a(-expm1(-2.0 * a * t) / (2.0 * a));
                const auto maturity = [&](Time m)
                {
                    Maturity out;
                    out.G = at_a(-expm1(-a * (m - t)) / a);
                    out.log_a = log_discount(m) - ev.log_p - out.G * out.G * half_y;
                    return out;
                };
                for (const Time m : defline_[e].discount_mats)
                    ev.discounts.push_back(maturity(m));
                for (const Time m : defline_[e].forward_mats)
                {
                    ev.forwards.push_back(maturity(m));
                    ev.forward_drift.push_back(log_carry(m) - ev.log_c - q_ * (m - t));
                }
            }
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return kDraws * sim_timeline_.size(); }
        bool stochastic_vol() const override { return true; }
        /// HestonHullWhiteSimModel's: the same draws under Sobol too.
        BrownianLayout brownian_layout() const override { return BrownianLayout{sim_timeline_, 3, kDraws}; }

        void generate_path(std::span<const double> gaussians, Scenario<T> &path) const override
        {
            T v = v0_, x(0.0), I(0.0), log_m(0.0); // log_m: the deflated spot's log martingale
            DualV vd = DualV::variable(base_.v0, 0);
            path_score_ = {};
            if (today_event_)
                write_event(0, log_m, v, x, I, path);
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                const Step &st = steps_[k];
                const double *z = gaussians.data() + kDraws * k;
                T rate_noise(0.0), diff(0.0); // dW_r / sqrt(dt), the log spot's martingale part
                step(lengths_[st.length], st.sqdt, z, v, vd, rate_noise, diff);
                I = I + (x * st.G + st.mean_I + st.i_w * rate_noise + st.i_x * z[3] + st.i_i * z[4]);
                x = x * st.decay + st.mean_x + st.x_w * rate_noise + st.x_x * z[3];
                log_m = log_m + diff;
                if (event_of_step_[k] >= 0)
                    write_event(static_cast<std::size_t>(event_of_step_[k]), log_m, v, x, I, path);
            }
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<HestonHullWhiteAadModel>(*this);
        }

        /// S / B = S0 e^{−qt} C(t) × a martingale on the grid.
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset != 0)
                return false;
            mean = to_double(s0_) * std::exp(-to_double(q_) * t + log_carry(t));
            return true;
        }

        /// The score of the last path's variances (the class comment), in v0,
        /// kappa, theta and xi: parameters 2 to 5.
        bool has_path_score() const override { return scored_; }
        bool centres_path_score() const override { return true; }
        void add_path_score(std::span<Real> score) const override
        {
            for (std::size_t q = 0; q < path_score_.size(); ++q)
                score[2 + q] += path_score_[q];
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override { return labels_; }

      private:
        using DualA = dual::Dual<1>;
        using Table = detail::HhwCouplingTable;
        static constexpr std::size_t kDraws = 5;
        /// psi at V = 0 from which the exponential branch takes its score.
        static constexpr double kScoreFrom = 7.0;
        /// The variance and its derivatives in v0, kappa, theta and xi, which
        /// the score needs outside the tape.
        using DualV = dual::Dual<4>;

        /// sqrt with the derivative 0 at 0.
        static T root(const T &x)
        {
            using std::sqrt;
            return to_double(x) > 0.0 ? T(sqrt(x)) : T(0.0);
        }

        /// The moments of V' given V: mean m0 + V ekt, variance V s2_v + s2_0.
        template <class U>
        struct Moments
        {
            U ekt{}, m0{}, s2_v{}, s2_0{};
            Moments() = default;
            Moments(const U &kappa, const U &theta, const U &xi, double dt)
            {
                using std::exp;
                ekt = exp(-kappa * dt);
                const U one_m = 1.0 - ekt;
                m0 = theta * one_m;
                const U unit = xi * xi * one_m / kappa;
                s2_v = unit * ekt;
                s2_0 = 0.5 * theta * unit * one_m;
            }
            U mean(const U &v) const { return m0 + v * ekt; }
            U psi(const U &v, const U &m) const { return (v * s2_v + s2_0) / (m * m); }
        };

        /// QE's exponential branch: P(V' = 0) = p, then the density
        /// (1 - p) beta exp(-beta V').
        template <class U>
        struct Exponential
        {
            U p{}, one_p{}, beta{};
            Exponential(const U &m, const U &psi)
                : p((psi - 1.0) / (psi + 1.0)), one_p(1.0 - p), beta(one_p / m) {}
        };

        /// QE's quadratic branch: a (b + z)^2.
        template <class U>
        struct Quadratic
        {
            U b2{}, a{};
            Quadratic(const U &m, const U &psi)
            {
                using std::sqrt;
                const U two_inv = 2.0 / psi;
                b2 = two_inv - 1.0 + sqrt(two_inv) * sqrt(two_inv - 1.0);
                a = m / (1.0 + b2);
            }
            U next(double z) const
            {
                using std::sqrt;
                const U shifted = sqrt(b2) + z;
                return a * shifted * shifted;
            }
        };

        /// The coefficients of a step of one length: QE's
        /// (mc::qe_variance_step at r = q = 0, L = 1) and the coupling table.
        struct Length
        {
            double dt = 0.0;
            Moments<T> law;
            Moments<DualV> law_d;               ///< in (v0, kappa, theta, xi), for the score
            T K0{}, K1{}, K2{}, half_K3{}, A{}; ///< Andersen's, A = K2 + K4 / 2
            T inv_scale{};                      ///< 1 / (xi sqrt(dt))
            std::shared_ptr<const detail::HhwCouplingSlopes> table;
        };
        struct Step
        {
            double sqdt = 0.0;
            std::size_t length = 0;
            T decay{}, G{}, mean_x{}, mean_I{}, x_w{}, x_x{}, i_w{}, i_x{}, i_i{};
        };
        struct Maturity
        {
            T log_a{}, G{}; ///< P(t, m | x) = exp(log_a - G x)
        };
        struct Event
        {
            Time t = 0.0;
            double log_c = 0.0;
            T log_p{};
            std::vector<Maturity> discounts, forwards;
            std::vector<T> forward_drift;
        };
        struct Shared
        {
            T d_kappa{}, d_theta{}, d_xi{}, one_m_rho2{}, load{};
        };

        Length length(double dt) const
        {
            Length l;
            l.dt = dt;
            l.law = Moments<T>(kappa_, theta_, xi_, dt);
            l.law_d = Moments<DualV>(DualV::variable(base_.kappa, 1), DualV::variable(base_.theta, 2),
                                     DualV::variable(base_.xi, 3), dt);
            const T slope = rho_ / xi_;
            const T c = 0.5 * dt * (kappa_ * slope - 0.5);
            l.K0 = -slope * kappa_ * theta_ * dt;
            l.K1 = c - slope;
            l.K2 = c + slope;
            l.half_K3 = 0.25 * dt * (1.0 - rho_ * rho_);
            l.A = l.K2 + l.half_K3;
            l.inv_scale = 1.0 / (xi_ * std::sqrt(dt));
            l.table = detail::shared_coupling_slopes(base_, dt);
            return l;
        }

        /// HhwCouplingTable::lookup at v (sqrt(v) = sv), the table's own
        /// derivatives in the parameters included.
        void lookup(const Length &l, const T &v, const T &sv, T &copula, T &trapezoid) const
        {
            using std::log;
            using std::sqrt;
            const detail::HhwCouplingSlopes &d = *l.table;
            const Table &tab = *d.table;
            const T s = sv * l.inv_scale;
            if (!(to_double(s) <= Table::kSMax)) // HhwCouplingTable::drift_factors
            {
                const T st = sqrt(theta_), m1 = l.law.mean(v), w1 = sqrt(m1);
                const T integral = st * l.dt + (2.0 / kappa_) * (sv - w1 + st * log((w1 + st) / (sv + st)));
                trapezoid = integral / (0.5 * l.dt * (sv + w1));
                copula = integral * xi_ / ((1.0 + 0.5 * kappa_ * l.dt) * sqrt((v * l.law.s2_v + l.law.s2_0) * l.dt));
                return;
            }
            static const double per_cell = static_cast<double>(Table::kPoints) / std::log1p(Table::kSMax / Table::kS0);
            const T pos = log(1.0 + s * (1.0 / Table::kS0)) * per_cell;
            const std::size_t i = std::min(static_cast<std::size_t>(to_double(pos)), Table::kPoints - 1);
            const double x0 = static_cast<double>(i);
            using Slope = detail::HhwCouplingSlopes::Slope;
            // y0 + f (y1 - y0), the ends moving with the parameters
            const auto line = [&](const T &f, double y0, double y1, const Slope &d0, const Slope &d1) -> T
            {
                const double w = to_double(f);
                const auto at = [&](std::size_t q)
                { return d0[q] + w * (d1[q] - d0[q]); };
                return y0 + f * (y1 - y0) + shared_.d_kappa * at(0) + shared_.d_theta * at(1) + shared_.d_xi * at(2);
            };
            if (i != tab.jump_cell)
            {
                const T f = pos - x0;
                copula = line(f, tab.copula[i], tab.copula[i + 1], d.copula[i], d.copula[i + 1]);
                trapezoid = line(f, tab.trapezoid[i], tab.trapezoid[i + 1], d.trapezoid[i], d.trapezoid[i + 1]);
                return;
            }
            const T jump = tab.jump_pos + shared_.d_kappa * d.jump_pos[0] + shared_.d_theta * d.jump_pos[1] +
                           shared_.d_xi * d.jump_pos[2];
            if (to_double(pos) < tab.jump_pos)
            {
                const T f = (pos - x0) / (jump - x0);
                copula = line(f, tab.copula[i], tab.jump_below[0], d.copula[i], d.jump_below[0]);
                trapezoid = line(f, tab.trapezoid[i], tab.jump_below[1], d.trapezoid[i], d.jump_below[1]);
            }
            else if (tab.jump_pos < x0 + 1.0)
            {
                const T f = (pos - jump) / (x0 + 1.0 - jump);
                copula = line(f, tab.jump_above[0], tab.copula[i + 1], d.jump_above[0], d.copula[i + 1]);
                trapezoid = line(f, tab.jump_above[1], tab.trapezoid[i + 1], d.jump_above[1], d.trapezoid[i + 1]);
            }
            else
            {
                copula = line(T(0.0), tab.jump_above[0], tab.jump_above[0], d.jump_above[0], d.jump_above[0]);
                trapezoid = line(T(0.0), tab.jump_above[1], tab.jump_above[1], d.jump_above[1], d.jump_above[1]);
            }
        }

        /// One step of the variance and of the deflated spot's log, on the
        /// draws z_v, z_r⊥, z_⊥: qe_variance_step and variance_step of the
        /// pricing model, term by term.
        void step(const Length &l, double sqdt, const double *z, T &v, DualV &vd, T &rate_noise, T &diff) const
        {
            using std::log;
            using std::sqrt;
            const T sv = root(v);
            T copula(1.0), trapezoid(1.0);
            lookup(l, v, sv, copula, trapezoid);
            T c = rho_vr_ * copula;
            if (to_double(c) > 1.0)
                c = T(1.0);
            else if (to_double(c) < -1.0)
                c = T(-1.0);
            const T s_r = root(T(1.0 - c * c));
            rate_noise = c * z[0] + s_r * z[1];

            const T m = l.law.mean(v);
            const T psi = l.law.psi(v, m);
            T next(0.0), log_mgf(0.0);
            bool corrected = false;
            if (to_double(psi) <= mc::qe_psi_c())
            {
                const Quadratic<T> q(m, psi);
                const T &b2 = q.b2, &a = q.a;
                next = q.next(z[0]);
                if (scored_)
                {
                    const DualV md = l.law_d.mean(vd);
                    vd = Quadratic<DualV>(md, l.law_d.psi(vd, md)).next(z[0]);
                }
                corrected = to_double(l.A) < 1.0 / (2.0 * to_double(a));
                if (corrected)
                {
                    const T one_m2Aa = 1.0 - 2.0 * l.A * a;
                    log_mgf = l.A * b2 * a / one_m2Aa - 0.5 * log(one_m2Aa);
                }
            }
            else
            {
                const Exponential<T> e(m, psi);
                const T &p = e.p, &one_p = e.one_p, &beta = e.beta;
                const double tail = 0.5 * std::erfc(z[0] * 0.70710678118654752440); // Phi(-z_v)
                if (1.0 - tail > to_double(p))
                    next = log(one_p / tail) / beta;
                if (scored_)
                    hold_at_value(l, z[0], tail, e, vd, next, c, rate_noise);
                corrected = to_double(l.A) < to_double(beta);
                if (corrected)
                    log_mgf = log(p + beta * one_p / (beta - l.A));
            }
            // K0* + K1 V + K2 V'
            const T mean = corrected ? T(l.K2 * next - log_mgf - l.half_K3 * v) : T(l.K0 + l.K1 * v + l.K2 * next);
            const T total = shared_.one_m_rho2 * (0.5 * (v + next));
            T load = to_double(s_r) > 0.0 ? T(shared_.load * trapezoid * (0.5 * (sv + root(next))) / s_r) : T(0.0);
            T own(0.0);
            if (to_double(load) * to_double(load) > to_double(total)) // the loading's cap
                load = to_double(load) > 0.0 ? root(total) : T(-root(total));
            else // at the cap nothing is left for z_⊥
                own = root(T(total - load * load));
            diff = mean + sqdt * (load * z[1] + own * z[2]);
            v = next;
        }

        /// The exponential branch differentiated by its law: V' at its value,
        /// its log-density's derivative in the score, and in the rate's
        /// noise the move of z_v at this V' (of z_v given V' = 0 at the
        /// atom, uniform below p in its own law).
        void hold_at_value(const Length &l, double z, double tail, const Exponential<T> &e, DualV &vd, T &next,
                           const T &c, T &rate_noise) const
        {
            using std::log;
            const double v1 = to_double(next);
            const DualV m = l.law_d.mean(vd);
            const Exponential<DualV> d(m, l.law_d.psi(vd, m));
            const DualV log_density = v1 > 0.0 ? DualV(log(d.one_p * d.beta) - d.beta * v1) : DualV(log(d.p));
            for (std::size_t q = 0; q < path_score_.size(); ++q)
                path_score_[q] += log_density.d[q];
            const double phi = std::exp(-0.5 * z * z) * 0.39894228040143267794;
            const T moved = v1 > 0.0 ? T((e.beta * v1 - log(e.one_p)) * (tail / phi)) : T(log(e.p) * ((1.0 - tail) / phi));
            rate_noise = rate_noise + c * (moved - to_double(moved));
            next = T(v1);
            vd = DualV(v1);
        }

        double log_carry(Time t) const { return carry_ && t > 0.0 ? std::log(carry_->discount(t)) : 0.0; }

        T log_discount(Time t) const
        {
            const CurvePoint p = curve_point(rates_.discount(), factors_, t);
            T out(p.c);
            for (std::size_t k = 0; k < p.g.size(); ++k)
                if (p.g[k] != 0.0)
                    out = out - curve_moves_[k] * p.g[k];
            return out;
        }

        void write_event(std::size_t e, const T &log_m, const T &v, const T &x, const T &I, Scenario<T> &path) const
        {
            using std::exp;
            const Event &ev = events_[e];
            const SampleDef &def = defline_[e];
            Sample<T> &smp = path[e];
            const T S = s0_ * exp(log_m + I - ev.log_p - q_ * ev.t + ev.log_c);
            smp.spots.assign(1, S);
            smp.numeraire = exp(I - ev.log_p);
            if (def.inst_vol)
                smp.inst_vol = root(v);
            if (!def.monitors.empty()) // the simulated payoff, as the pricing model's
                mc::fill_last_step(def, smp, S, T(0.0));
            smp.discounts.resize(ev.discounts.size());
            for (std::size_t k = 0; k < ev.discounts.size(); ++k)
                smp.discounts[k] = exp(ev.discounts[k].log_a - ev.discounts[k].G * x);
            smp.forwards.resize(ev.forwards.size());
            for (std::size_t k = 0; k < ev.forwards.size(); ++k)
                smp.forwards[k] = S * exp(ev.forward_drift[k] - ev.forwards[k].log_a + ev.forwards[k].G * x);
        }

        void set_param_pointers()
        {
            params_ = {&s0_, &q_, &v0_, &kappa_, &theta_, &xi_, &rho_, &sigma_r_, &rho_sr_, &rho_vr_};
            for (T &t : curve_moves_)
                params_.push_back(&t);
            if (factors_.mean_reversion_risk)
                params_.push_back(&a_move_);
        }

        mc::HestonParamsT<double> base_; ///< the parameters the tables are built at
        T s0_, q_, v0_, kappa_, theta_, xi_, rho_, sigma_r_, rho_sr_, rho_vr_;
        T a_move_{0.0};              ///< δa, at 0
        std::vector<T> curve_moves_; ///< the factors' θ_k, at 0
        HullWhiteCurveModel rates_;
        Time max_dt_;
        std::optional<DiscountCurve> carry_;
        CurveFactors factors_;
        std::vector<std::string> labels_;
        TimeLine timeline_, sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_of_step_;
        bool today_event_ = false;
        std::vector<Step> steps_;
        std::vector<Length> lengths_;
        std::vector<Event> events_;
        Shared shared_;
        bool scored_ = false;
        /// The last path's score, written by generate_path and read by
        /// add_path_score (per path, not part of the model's state).
        mutable std::array<double, 4> path_score_{};
        std::vector<T *> params_;
    };

} // namespace quantModeling

#endif // QM_MODELS_HYBRID_HESTON_HULL_WHITE_AAD_MODEL_HPP
