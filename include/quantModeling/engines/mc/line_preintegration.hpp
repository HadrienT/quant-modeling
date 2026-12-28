#ifndef QM_ENGINES_MC_LINE_PREINTEGRATION_HPP
#define QM_ENGINES_MC_LINE_PREINTEGRATION_HPP

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/smoothing_plan.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/mc/numerical_smoothing.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

/**
 * @file line_preintegration.hpp
 * @brief Pathwise adjoint of a payoff with jumps where the volatility reads
 *        the spot (SLV): the payoff integrated along the spot's own Brownian
 *        motion between roots found by Newton (issue #747,
 *        blueprint/wp/26-performance.md "§ #747").
 *
 * preintegration.hpp's integral over y = W_perp(T) / sqrt(T), W_perp the part
 * of the spot's Brownian motion independent of the variance's. With a leverage
 * L(S, t), ln S(t) is not affine in y; given everything else the path draws it
 * is still a function of y, one path run each (ISimulationModel::
 * spots_on_line). So:
 *
 *  1. *Roots*, one per level, one per side of a set of barriers for all its
 *     dates, by a bracketed Newton on plain doubles, as PathSmoother
 *     (numerical_smoothing.hpp). The path at the root is then run once in T,
 *     and one Newton step from it,
 *
 *         y* = y - (ln S(y) - [ln S(y)]) / (d ln S / dy),
 *
 *     the slope and the bracket plain numbers, carries the implicit function
 *     theorem's dy* / dtheta = -(d ln S / dtheta) / (d ln S / dy) and leaves
 *     the root where the search put it. Not ln L in the bracket: where ln S
 *     jumps over the level (a path that crosses a strike node) what is left
 *     of the gap would move the root, and bias the value.
 *  2. *Pieces.* Constant ones weigh N(b) - N(a): the tape differentiates the
 *     limits, which is where the jumps are, and records no path. The others
 *     take Gauss-Legendre in u = N(y), each node a path in T, with the
 *     polynomial through the nodes as control variate of one draw in the
 *     piece that moves with its limits (preintegration.hpp): two nodes, what
 *     they leave is noise, not bias.
 *  3. Where a piece was taken as constant, or as lost, the hard payoff at the
 *     draws' own y less that constant is added: 0 unless a root was missed.
 *
 * What is unbiased. The value, whatever the nodes, the tolerance or a missed
 * root. The derivatives, whatever the nodes; a root's tolerance leaves them a
 * relative error of its order (kTolerance), and a missed root its jump's term.
 * Newton sees the path at the y's it visits, so a root is missed only where ln
 * S goes down in y (measured once in 262,144 paths of a double no-touch on
 * SPY, never on an up-and-out or a digital). As every pathwise derivative of
 * this model, they do not see the jumps of the leverage's slope at its strike
 * nodes, which the step reads (mc::slv_step_leverage).
 */
namespace quantModeling
{

    template <class T>
    class LinePreintegrator
    {
      public:
        /// |y| beyond which no root is searched: a Gaussian mass below 2e-33.
        static constexpr double kMaxY = 12.0;
        /// The Newton step that ends a search, taken too: the convergence is
        /// quadratic, so the root is far closer than this.
        static constexpr double kTolerance = 1e-5;
        /// Gauss-Legendre nodes a piece. Each is a path on the tape: on SPY's
        /// up-and-out 1, 2, 4 and 8 give the delta the same variance within
        /// 20 %.
        static constexpr int kNodes = 2;

        /// `model` has run init() on hard_defline() and
        /// prepare_log_spot_line() (preintegrates_on_line() below); under AAD,
        /// build this before the tape's mark. All must outlive this.
        LinePreintegrator(const ISimulatableProduct<T> &product, const ISimulationModel<T> &model,
                          typename ISimulatableProduct<T>::PayoffState *state)
            : product_(product), model_(model), defline_(product.defline()), plan_(*product.preintegration_plan()), state_(state)
        {
            // Rates and carry are deterministic: numeraires, discount factors
            // and forwards per unit of spot are any path's, taken once.
            const std::vector<double> none(std::max<std::size_t>(model.sim_dim(), 1), 0.0);
            allocate_scenario(path_, defline_, 1);
            model.generate_path(std::span<const double>(none.data(), model.sim_dim()), path_);
            carry_.resize(path_.size());
            for (std::size_t e = 0; e < path_.size(); ++e)
                for (const T &f : path_[e].forwards)
                    carry_[e].push_back(T(f / path_[e].spots[0]));
            for (std::size_t e = 0; e < defline_.size(); ++e)
                all_events_.push_back(e);
            spot_.resize(defline_.size());
            log_spot_.resize(defline_.size());
            slope_.resize(defline_.size());
            gauss_legendre_rule(kNodes, x_, w_);
        }

        /// The payoff of the path drawn by `z`, integrated over y.
        T operator()(std::span<const double> z)
        {
            model_.set_log_spot_line(z, line_);
            find_roots();
            T sum(0.0);
            std::optional<T> own; // what the piece of the draws' own y was taken to pay
            for (std::size_t i = 0; i <= cuts_.size(); ++i)
            {
                const Cut *a = i == 0 ? nullptr : &cuts_[i - 1], *b = i == cuts_.size() ? nullptr : &cuts_[i];
                const double lo = a ? a->at : -kInfinity, hi = b ? b->at : kInfinity;
                if (!(hi > lo))
                    continue;
                bool alive = true, dead = false;
                for (std::size_t s = 0; s < limits_.size(); ++s)
                {
                    const bool inside = lo >= limits_[s].lo && hi <= limits_[s].hi;
                    alive = alive && inside;
                    dead = dead || (s == 0 && !inside && plan_.zero_once_knocked_out);
                }
                const bool here = line_.y >= lo && line_.y < hi;
                const T m = dead ? T(0.0) : mass(a, b);
                if (dead || !(value(m) > 0.0))
                {
                    if (here && dead)
                        own = T(0.0);
                    continue;
                }
                const std::vector<std::size_t> &events = alive ? plan_.active_events : all_events_;
                if (const std::optional<T> p = constant(value(m), a, b, events))
                {
                    if (!Preintegrator<T>::nothing(*p))
                        sum = sum + *p * m;
                    if (here)
                        own = p;
                }
                else
                    add_smooth_piece(a, b, m, events, sum);
            }
            if (own)
                if (const T hard = price_value(line_.y, all_events_); value(hard) != value(*own))
                    sum = sum + (hard - *own), ++missed_;
            return sum;
        }

        /// The last path's roots, increasing (tests).
        std::vector<double> roots() const
        {
            std::vector<double> out;
            for (const Cut &c : cuts_)
                out.push_back(c.at);
            return out;
        }

        /// Paths run so far in plain doubles and in T, and the paths whose
        /// own y showed a root missed.
        long long searches() const { return searches_; }
        long long recorded() const { return recorded_; }
        long long missed() const { return missed_; }

      private:
        static constexpr double kInfinity = std::numeric_limits<double>::infinity();

        struct Cut
        {
            double at = 0.0;
            T y{};
        };
        struct Limits
        {
            double lo = -kInfinity, hi = kInfinity;
        };
        /// A root's value, the level reached there and the path's slope.
        struct Root
        {
            double y = 0.0, slope = 0.0;
            const SpotThreshold *at = nullptr; ///< null: none in (-kMaxY, kMaxY)
        };

        static double value(const T &x) { return static_cast<double>(x); }
        static T cdf(const T &x) { return mc::last_step_detail::normal_cdf_of(x); }

        // ── roots ───────────────────────────────────────────────────────────

        void search(double y, std::size_t last)
        {
            model_.log_spot_on_line(line_, y, {log_spot_.data(), last + 1}, {slope_.data(), last + 1});
            ++searches_;
        }

        /// The y where the first of `levels` is reached as y goes up (sign =
        /// 1) or down (-1): max_d sign (ln S_d - ln L_d) = 0.
        Root root(std::span<const SpotThreshold> levels, double sign)
        {
            double y = sign * kInfinity;
            for (const SpotThreshold &l : levels) // Newton from y = 0
                if (slope0_[l.event] > 0.0)
                    y = sign * std::min(sign * y, sign * (std::log(l.level) - log0_[l.event]) / slope0_[l.event]);
            double lo = -kMaxY, hi = kMaxY;
            y = std::isfinite(y) ? std::clamp(y, lo, hi) : 0.0;
            bool lo_tried = false, hi_tried = false;
            Root r;
            for (int it = 0; it < 100; ++it)
            {
                search(y, levels.back().event);
                double worst = -kInfinity;
                for (const SpotThreshold &l : levels)
                    if (const double v = sign * (log_spot_[l.event] - std::log(l.level)); v > worst)
                        worst = v, r = {y, slope_[l.event], &l};
                const double v = sign * worst;
                if (v < 0.0 ? y >= kMaxY : y <= -kMaxY)
                    return {v < 0.0 ? kInfinity : -kInfinity, 0.0, nullptr};
                if (v < 0.0)
                    lo = y, lo_tried = true;
                else
                    hi = y, hi_tried = true;
                const double newton = r.slope > 0.0 ? y - v / r.slope : (v < 0.0 ? kInfinity : -kInfinity);
                if (std::fabs(newton - y) < kTolerance || hi - lo < 1e-10)
                {
                    if (newton >= lo && newton <= hi)
                        r.y = newton;
                    return r;
                }
                if (newton > lo && newton < hi)
                    y = newton;
                else if (newton >= hi && !hi_tried)
                    y = hi;
                else if (newton <= lo && !lo_tried)
                    y = lo;
                else
                    y = 0.5 * (lo + hi);
            }
            return r;
        }

        /// The path at the root in T, and Newton's step from it: the root's
        /// derivatives, its value unchanged.
        void add_cut(const Root &r)
        {
            if (!r.at)
                return;
            using std::log;
            T y(r.y);
            if (r.slope != 0.0)
            {
                model_.spots_on_line(line_, y, {spot_.data(), r.at->event + 1});
                ++recorded_;
                const T at_root = log(spot_[r.at->event]);
                y = y - (at_root - value(at_root)) / r.slope;
            }
            cuts_.push_back({r.y, y});
        }

        void find_roots()
        {
            search(0.0, defline_.size() - 1);
            log0_ = log_spot_, slope0_ = slope_;
            cuts_.clear();
            limits_.assign(plan_.knock_outs.size(), {});
            for (std::size_t s = 0; s < limits_.size(); ++s)
            {
                const KnockOutSet &set = plan_.knock_outs[s];
                const Root up = set.above.empty() ? Root{kInfinity} : root(set.above, 1.0);
                const Root down = set.below.empty() ? Root{-kInfinity} : root(set.below, -1.0);
                limits_[s] = {down.y, up.y};
                // Breached whatever y: this set's payments are lost, and the
                // later ones', which contain it.
                if (!(down.y < up.y))
                {
                    std::fill(limits_.begin() + static_cast<std::ptrdiff_t>(s), limits_.end(), Limits{kInfinity, -kInfinity});
                    break;
                }
                add_cut(up);
                add_cut(down);
            }
            const bool bounded = plan_.zero_once_knocked_out && !limits_.empty();
            if (!bounded || limits_[0].lo < limits_[0].hi)
                for (const SpotThreshold &t : plan_.thresholds)
                    if (const Root r = root({&t, 1}, 1.0); !bounded || (r.y > limits_[0].lo && r.y < limits_[0].hi))
                        add_cut(r);
            std::sort(cuts_.begin(), cuts_.end(), [](const Cut &a, const Cut &b)
                      { return a.at < b.at; });
        }

        // ── payoffs ─────────────────────────────────────────────────────────

        T payoff(const std::vector<std::size_t> &events)
        {
            for (const std::size_t e : events)
            {
                Sample<T> &smp = path_[e];
                for (std::size_t m = 0; m < smp.forwards.size(); ++m)
                    smp.forwards[m] = smp.spots[0] * carry_[e][m];
                fill_hard_monitors(defline_[e], smp);
            }
            product_.payoffs_of_events(path_, events, out_, state_);
            return out_.front();
        }
        /// The hard script on the path at y.
        T price(const T &y, const std::vector<std::size_t> &events)
        {
            model_.spots_on_line(line_, y, spot_);
            ++recorded_;
            for (const std::size_t e : events)
                path_[e].spots[0] = spot_[e];
            return payoff(events);
        }
        /// The same, the spots plain numbers: what does not move with them.
        T price_value(double y, const std::vector<std::size_t> &events)
        {
            search(y, defline_.size() - 1);
            for (const std::size_t e : events)
                path_[e].spots[0] = T(std::exp(log_spot_[e]));
            return payoff(events);
        }

        /// N(b) - N(a), in the tail where it is precise.
        static T mass(const Cut *a, const Cut *b)
        {
            if (!a)
                return b ? cdf(b->y) : T(1.0);
            if (!b)
                return cdf(T(-a->y));
            return a->at > 0.0 ? T(cdf(T(-a->y)) - cdf(T(-b->y))) : T(cdf(b->y) - cdf(a->y));
        }
        static double y_at(double u, double v) { return u <= 0.5 ? inverse_normal_cdf(u) : -inverse_normal_cdf(v); }

        /// The mean of `at`(f, g = 1 - f, draw or not) over f in (0, 1):
        /// Gauss-Legendre, with the polynomial through its nodes as control
        /// variate of the draw f = N(the draws' own y). Both are linear in
        /// the nodes' values.
        template <class V, class At>
        V rule_with_draw(const At &at) const
        {
            const double f = norm_cdf(line_.y), g = norm_cdf(-line_.y), x = f - g;
            V mean = at(f, g, true);
            for (int j = 0; j < kNodes; ++j)
            {
                double q = 1.0; // Lagrange's polynomial of node j at x
                for (int k = 0; k < kNodes; ++k)
                    if (k != j)
                        q *= (x - x_[k]) / (x_[j] - x_[k]);
                mean = mean + at(0.5 * (1.0 + x_[j]), 0.5 * (1.0 - x_[j]), false) * (0.5 * w_[j] - q);
            }
            return mean;
        }

        /// What the piece pays if that is a constant: the plan says so, or it
        /// says that the piece is affine in one spot, p + q S, and two points
        /// agree: q is 0. Its derivatives may not be (1 - df(...) at a zero
        /// rate): they weigh S averaged over the piece, a plain number since q
        /// is 0.
        std::optional<T> constant(double m, const Cut *a, const Cut *b, const std::vector<std::size_t> &events)
        {
            const double below = a ? norm_cdf(a->at) : 0.0, beyond = b ? norm_cdf(-b->at) : 0.0;
            const auto y = [&](double f, double g)
            { return y_at(below + f * m, beyond + g * m); };
            if (plan_.constant_between_roots)
                return price_value(y(0.5, 0.5), events);
            if (!plan_.affine_payments)
                return std::nullopt;
            const auto spot = [&]
            { return std::exp(log_spot_[plan_.linear_event]); };
            const T p1 = price_value(y(0.25, 0.75), events);
            const double s1 = spot();
            const T p2 = price_value(y(0.75, 0.25), events);
            const double s2 = spot();
            if (value(p1) != value(p2))
                return std::nullopt;
            if (std::is_same_v<T, Real> || s1 == s2 || (Preintegrator<T>::nothing(p1) && Preintegrator<T>::nothing(p2)))
                return p1;
            const double average = rule_with_draw<double>(
                [&](double f, double g, bool)
                {
                    search(y(f, g), plan_.linear_event);
                    return spot();
                });
            return T(p1 + (p2 - p1) * ((average - s1) / (s2 - s1)));
        }

        /// Gauss-Legendre in u = N(y), and its correction.
        void add_smooth_piece(const Cut *a, const Cut *b, const T &m, const std::vector<std::size_t> &events, T &sum)
        {
            const T below = a ? cdf(a->y) : T(0.0), beyond = b ? cdf(T(-b->y)) : T(0.0);
            // y at the fraction f of the piece's mass (g = 1 - f), from the
            // smaller of N(y) and N(-y); dy = du / pdf(y).
            const auto at = [&](double f, double g) -> T
            {
                const T u = below + f * m, v = beyond + g * m;
                const double y = y_at(value(u), value(v));
                if constexpr (std::is_same_v<T, Real>)
                    return y;
                else
                    return value(u) <= 0.5 ? T(y + (u - value(u)) * (1.0 / norm_pdf(y)))
                                           : T(y - (v - value(v)) * (1.0 / norm_pdf(y)));
            };
            sum = sum + m * rule_with_draw<T>([&](double f, double g, bool draw)
                                              { return price(at(f, g), draw ? all_events_ : events); });
        }

        const ISimulatableProduct<T> &product_;
        const ISimulationModel<T> &model_;
        const std::vector<SampleDef> &defline_;
        const SmoothingPlan &plan_;
        typename ISimulatableProduct<T>::PayoffState *state_;
        Scenario<T> path_;
        std::vector<std::vector<T>> carry_; ///< forwards per unit of spot
        std::vector<std::size_t> all_events_;
        LogSpotLine<T> line_;
        std::vector<T> spot_, out_;
        std::vector<double> log_spot_, slope_, log0_, slope0_;
        std::vector<Limits> limits_; ///< where each set is alive
        std::vector<Cut> cuts_;
        double x_[kNodes], w_[kNodes];
        long long searches_ = 0, recorded_ = 0, missed_ = 0;
    };

    /// As preintegrates(), for a model whose log-spot is a function of the
    /// spot's own Brownian motion without being affine in it. The model is
    /// then initialised on the hard defline and prepared; otherwise its
    /// init() is still to be called.
    template <class T>
    bool preintegrates_on_line(const ISimulatableProduct<T> &product, ISimulationModel<T> &model)
    {
        if (product.preintegration_plan() == nullptr || product.payoff_labels().size() != 1 || model.n_underlyings() != 1)
            return false;
        try
        {
            model.init(product.timeline(), hard_defline(product.defline()));
        }
        catch (const InvalidInput &)
        {
            return false; // the caller's own init() says why
        }
        return model.prepare_log_spot_line();
    }

} // namespace quantModeling

#endif // QM_ENGINES_MC_LINE_PREINTEGRATION_HPP
