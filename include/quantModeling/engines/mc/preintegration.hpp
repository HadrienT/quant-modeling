#ifndef QM_ENGINES_MC_PREINTEGRATION_HPP
#define QM_ENGINES_MC_PREINTEGRATION_HPP

#include "quantModeling/aad/tangent.hpp"
#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/smoothing_plan.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/mc/numerical_smoothing.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

/**
 * @file preintegration.hpp
 * @brief Analytic preintegration of a payoff with jumps along the spot's own
 *        Brownian motion (issue #747, blueprint/wp/26-performance.md
 *        "§ #747").
 *
 * Bayer, Ben Hammouda & Tempone (arxiv-2111.01874 §2.2, arxiv-2003.05708
 * §2.2) integrate the payoff over the first coordinate of the path's Brownian
 * bridge, y = W(T) / sqrt(T), between the roots of its jumps: conditional
 * Monte Carlo (Glasserman 2003, §7.2.3) along the direction the payoff
 * depends on most. Here W is W_perp, the part of the spot's Brownian motion
 * independent of the variance's. Given everything else the path draws,
 *
 *     ln S(t) = A(t) + c(t) y,   c(t) = sqrt(1 - rho^2) sum sqrt(v) dt / sqrt(T)
 *
 * (Heston; sigma t / sqrt(T) under Black-Scholes), so a level L has the one
 * root (ln L - A) / c, in closed form, and the barriers of a side the first of
 * their dates' roots. Between two roots the payoff is a constant plus a
 * multiple of one date's spot, whose Gaussian integrals over [a, b] are
 *
 *     N(b) - N(a)   and   e^{A + c^2 / 2} (N(b - c) - N(a - c)).
 *
 * The two coefficients are not asked of the script: the rule with two nodes
 * and weights exact for 1 and S integrates the piece exactly whatever the
 * nodes, so the script is run twice a piece. No quadrature error, no root
 * tolerance, no bias.
 *
 * Risks. Every root, A and c are T: the tape differentiates the limits of the
 * integrals, which is where the jumps are. The nodes are plain numbers held
 * fixed: the rule is exact for every value of the parameters, so its
 * derivative at fixed nodes is the integral's. A root's slope is
 * 1 / (S0 c(t)), c the volatility since today, where a one-step conditioning
 * has 1 / sqrt(v dt) of the last step alone, of infinite variance below
 * Feller (blueprint/wp/27-ir-ad.md §14.18).
 *
 * An autocall's redemption is the rebate of a knock-out, paid at the date
 * that is hit: between the root of the first knock-out over the dates before
 * it and that over the dates up to it (SmoothingPlan::rebates). Past a
 * knock-out nothing more is paid, so a piece runs the script up to that date
 * only, and a level on a later date is no root there. Payments on several
 * dates' spots, each affine in its own, stay exact with rebates: the spot of
 * one date moved alone within the piece gives that date's coefficient.
 *
 * A payoff that is not affine in one date's spot between its roots (a power,
 * payments on several dates' spots) takes Gauss-Legendre in u = N(y) with q,
 * the polynomial through its nodes, as control variate of one draw in every
 * piece:
 *
 *     rule + (u_b - u_a) (P(y*) - q(u*)),   u* = u_a + U (u_b - u_a),
 *
 * U = N(the draws' own y), which nothing else of the path reads. Unbiased
 * whatever the nodes, as in numerical_smoothing.hpp; and since u* moves with
 * the piece's ends, so is its pathwise derivative.
 *
 * Second order. With every level on one date the roots keep their order
 * whatever the parameters, the integral is smooth in them and its pathwise
 * second derivative is exact (T = Tangent<Number>) in the parameters A and c
 * are smooth in: the spot, the rates, a constant vol. Heston's variance
 * parameters go through Euler's max(v, 0), a kink of the model that this does
 * not remove. With levels on several dates, the first date to knock out changes with the parameters: the
 * integral is continuous, its derivative may jump there, and a pathwise second
 * derivative misses that jump. twice_differentiable() tells the two apart;
 * the second takes simulate_aad_bumped_second_order.
 */
namespace quantModeling
{

    template <class T>
    class Preintegrator
    {
      public:
        /// |y| beyond which nothing is integrated: a Gaussian mass below
        /// 1e-299. The adjoint divides by the density, and the inverse of
        /// norm_pdf(y) overflows from 37.6: a root there gave NaN.
        static constexpr double kMaxY = 37.0;

        /**
         * `model` has run init() on hard_defline() and
         * prepare_affine_log_spot() (preintegrates() below); under AAD, build
         * this before the tape's mark. `state`: the calling thread's payoff
         * state, or null. All four must outlive this.
         */
        Preintegrator(const ISimulatableProduct<T> &product, const ISimulationModel<T> &model,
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

            log_spot_.resize(defline_.size());
            slope_.resize(defline_.size());
            for (std::size_t e = 0; e < defline_.size(); ++e)
                all_events_.push_back(e);
            for (const KnockOutSet &s : plan_.knock_outs)
                barriers_.push_back({logs(s.above), logs(s.below)});
            if (plan_.rebates)
                follow_the_knock_outs();
            if (!plan_.affine_payments && !several_linear())
            {
                x_.resize(static_cast<std::size_t>(std::max(plan_.nodes, 1)));
                w_.resize(x_.size());
                gauss_legendre_rule(static_cast<int>(x_.size()), x_.data(), w_.data());
                bary_.assign(x_.size(), 1.0);
                for (std::size_t i = 0; i < x_.size(); ++i)
                    for (std::size_t j = 0; j < x_.size(); ++j)
                        if (i != j)
                            bary_[i] /= x_[i] - x_[j];
                values_.resize(x_.size());
            }
        }

        /// The payoff of the path drawn by `z`, integrated over y.
        T operator()(std::span<const double> z)
        {
            double y0 = 0.0;
            model_.affine_log_spot(z, log_spot_, slope_, y0);
            find_roots();
            T sum(0.0);
            for (std::size_t i = 0; i <= cuts_.size(); ++i)
            {
                const Cut *a = i == 0 ? nullptr : &cuts_[i - 1], *b = i == cuts_.size() ? nullptr : &cuts_[i];
                const double lo = a ? a->at : -kMaxY, hi = b ? b->at : kMaxY;
                if (!(hi > lo))
                    continue;
                // Alive: no barrier hit. The sets are nested, so between the
                // first's limits and the last's some payments are lost.
                bool alive = true, dead = false;
                std::size_t out = limits_.size(); // the first set hit
                for (std::size_t s = 0; s < limits_.size(); ++s)
                {
                    const bool inside = lo >= limits_[s].lo && hi <= limits_[s].hi;
                    if (!inside && alive)
                        out = s;
                    alive = alive && inside;
                    dead = dead || (s == 0 && !inside && plan_.zero_once_knocked_out);
                }
                if (dead)
                    continue;
                const std::vector<std::size_t> &events = alive           ? plan_.active_events
                                                         : plan_.rebates ? until_[out]
                                                                         : all_events_;
                if (plan_.affine_payments)
                    add_affine_piece(a, b, lo, hi, events, sum);
                else if (several_linear())
                    add_linear_piece(a, b, lo, hi, events, sum);
                else
                    add_smooth_piece(a, b, y0, events, sum);
            }
            return sum;
        }

        /// x is 0 and so are its derivatives: under AAD, 0 as no statement
        /// paid. A payment that is worth 0 today, 1 - df(...) at a zero
        /// rate, still has risks.
        static bool nothing(const Real &x) { return x == 0.0; }
        static bool nothing(const aad::Number &x) { return x.value() == 0.0 && x.is_leaf(); }
        template <class S>
        static bool nothing(const aad::Tangent<S> &x)
        {
            return nothing(x.v) && nothing(x.d);
        }

        /// Runs of the script so far.
        long long evaluations() const { return evaluations_; }

        /// The last path's roots, increasing (tests).
        std::vector<double> roots() const
        {
            std::vector<double> out;
            for (const Cut &c : cuts_)
                out.push_back(c.at);
            return out;
        }

      private:
        struct Cut
        {
            double at = 0.0;
            T y{};
        };
        struct LogLevel
        {
            std::size_t event = 0;
            double level = 0.0;
        };
        struct Barriers
        {
            std::vector<LogLevel> above, below;
        };
        struct Limits
        {
            double lo = -kMaxY, hi = kMaxY;
        };

        /// Payments on several dates' spots, each affine in its own.
        bool several_linear() const { return plan_.linear_events.size() > 1; }

        /// With rebates: the events up to each set's last barrier, all that
        /// is paid once it is hit; and for each threshold the number of sets
        /// whose barriers are all on its date or before, past which it moves
        /// nothing (every later payment is weighted by 0, and the rebate of
        /// its own date does not read that date's spot).
        void follow_the_knock_outs()
        {
            std::vector<std::size_t> last;
            for (const KnockOutSet &s : plan_.knock_outs)
            {
                std::size_t e = 0;
                for (const std::vector<SpotThreshold> *side : {&s.above, &s.below})
                    for (const SpotThreshold &t : *side)
                        e = std::max(e, t.event);
                last.push_back(e);
                until_.emplace_back(all_events_.begin(), all_events_.begin() + static_cast<std::ptrdiff_t>(e) + 1);
            }
            for (const SpotThreshold &t : plan_.thresholds)
                sets_before_.push_back(static_cast<std::size_t>(
                    std::upper_bound(last.begin(), last.end(), t.event) - last.begin()));
        }

        static double value(const T &x) { return static_cast<double>(x); }
        static T cdf(const T &x) { return mc::last_step_detail::normal_cdf_of(x); }
        static std::vector<LogLevel> logs(const std::vector<SpotThreshold> &side)
        {
            std::vector<LogLevel> out;
            for (const SpotThreshold &t : side)
                out.push_back({t.event, std::log(t.level)});
            return out;
        }

        /// The root's value alone; past the ends when the spot at that date
        /// does not depend on y.
        double root_at(const LogLevel &t) const
        {
            const double gap = t.level - value(log_spot_[t.event]), c = value(slope_[t.event]);
            return c > 0.0 ? gap / c : (gap > 0.0 ? 2.0 * kMaxY : -2.0 * kMaxY);
        }
        void add_cut(const LogLevel &t)
        {
            const double at = root_at(t);
            if (at > -kMaxY && at < kMaxY)
                cuts_.push_back({at, T((t.level - log_spot_[t.event]) / slope_[t.event])});
        }

        void find_roots()
        {
            cuts_.clear();
            limits_.assign(barriers_.size(), {});
            double before[2] = {kMaxY, -kMaxY}; // the previous set's limits
            for (std::size_t s = 0; s < barriers_.size(); ++s)
            {
                // The first of the dates to knock out, on either side.
                const LogLevel *up = nullptr, *down = nullptr;
                for (const LogLevel &t : barriers_[s].above)
                    if (const double y = root_at(t); y < limits_[s].hi)
                        limits_[s].hi = y, up = &t;
                for (const LogLevel &t : barriers_[s].below)
                    if (const double y = root_at(t); y > limits_[s].lo)
                        limits_[s].lo = y, down = &t;
                // With rebates a set often has the previous one's limits: one
                // root, not two at the same place.
                if (up && !(plan_.rebates && limits_[s].hi == before[0]))
                    add_cut(*up);
                if (down && !(plan_.rebates && limits_[s].lo == before[1]))
                    add_cut(*down);
                before[0] = limits_[s].hi, before[1] = limits_[s].lo;
            }
            const bool bounded = plan_.zero_once_knocked_out && !limits_.empty();
            for (std::size_t i = 0; i < plan_.thresholds.size(); ++i)
            {
                const LogLevel l{plan_.thresholds[i].event, std::log(plan_.thresholds[i].level)};
                const double y = root_at(l);
                if (bounded && !(y > limits_[0].lo && y < limits_[0].hi))
                    continue;
                if (plan_.rebates && sets_before_[i] > 0)
                    if (const Limits &alive = limits_[sets_before_[i] - 1]; !(y > alive.lo && y < alive.hi))
                        continue;
                add_cut(l);
            }
            std::sort(cuts_.begin(), cuts_.end(), [](const Cut &a, const Cut &b)
                      { return a.at < b.at; });
        }

        /// The hard script's payoff at y, running `events` only.
        template <class Y>
        T price(const Y &y, const std::vector<std::size_t> &events)
        {
            for (const std::size_t e : events)
                put_spot(e, y);
            return run(events);
        }
        template <class Y>
        void put_spot(std::size_t e, const Y &y)
        {
            using std::exp;
            Sample<T> &smp = path_[e];
            smp.spots[0] = exp(log_spot_[e] + slope_[e] * y);
            for (std::size_t m = 0; m < smp.forwards.size(); ++m)
                smp.forwards[m] = smp.spots[0] * carry_[e][m];
            fill_hard_monitors(defline_[e], smp);
        }
        T run(const std::vector<std::size_t> &events)
        {
            ++evaluations_;
            product_.payoffs_of_events(path_, events, out_, state_);
            return out_.front();
        }

        /// The point y whose N(sign y) is u, following u.
        template <class Y>
        static Y moving(double y, [[maybe_unused]] const Y &u, [[maybe_unused]] double sign)
        {
            if constexpr (std::is_same_v<Y, Real>)
                return y;
            else
                return Y(y + (u - static_cast<double>(u)) * (sign / norm_pdf(y)));
        }
        /// Its tangent, sign / pdf(y) times u's, moves with y: the second
        /// order reads that slope's derivative.
        template <class S>
        static aad::Tangent<S> moving(double y, const aad::Tangent<S> &u, double sign)
        {
            const S at = moving(y, u.v, sign);
            return {at, S(u.d * sign / normal_dens(at))};
        }

        /// N(b - shift) - N(a - shift), in the tail where it is precise.
        static T mass(const Cut *a, const Cut *b, const T &shift)
        {
            if (!a && !b)
                return T(1.0);
            if (!a)
                return cdf(T(b->y - shift));
            if (!b)
                return cdf(T(shift - a->y));
            if (a->at > value(shift))
                return cdf(T(shift - a->y)) - cdf(T(shift - b->y));
            return cdf(T(b->y - shift)) - cdf(T(a->y - shift));
        }

        /// Where a piece's points are taken: any two would do; near the
        /// Gaussian's mass, neither spot is out of proportion with the
        /// integral.
        static std::pair<double, double> core_of(double lo, double hi)
        {
            return {std::max(lo, std::min(-6.0, hi - 1.0)), std::min(hi, std::max(6.0, lo + 1.0))};
        }

        /// A payoff p + sum over e of q_e S(e): the dates' spots moved
        /// one after the other from their values at y1 to those at y2, both
        /// in the piece, give the q_e.
        void add_linear_piece(const Cut *a, const Cut *b, double lo, double hi,
                              const std::vector<std::size_t> &events, T &sum)
        {
            const auto [from, to] = core_of(lo, hi);
            const double y1 = from + 0.25 * (to - from), y2 = from + 0.75 * (to - from);
            T p = price(y1, events);
            const T m = mass(a, b, T(0.0));
            sum = sum + p * m;
            for (const std::size_t e : plan_.linear_events)
            {
                if (!std::binary_search(events.begin(), events.end(), e))
                    continue; // knocked out before
                const T s1 = path_[e].spots[0];
                put_spot(e, y2); // and it stays: the payoff is a sum
                const T s2 = path_[e].spots[0], next = run(events), rise = next - p;
                p = next;
                if (nothing(rise) || !(value(s2) > value(s1)))
                    continue;
                using std::exp;
                const T &A = log_spot_[e], &c = slope_[e];
                const T integral = exp(A + 0.5 * c * c) * mass(a, b, c);
                sum = sum + rise * ((integral - s1 * m) / (s2 - s1));
            }
        }

        /// A payoff p + q S(e): the two-node rule exact for 1 and S(e).
        void add_affine_piece(const Cut *a, const Cut *b, double lo, double hi,
                              const std::vector<std::size_t> &events, T &sum)
        {
            const auto [from, to] = core_of(lo, hi);
            // Knocked out before the one spot that is paid.
            const bool ended = plan_.rebates && (events.empty() || events.back() < plan_.linear_event);
            if (plan_.constant_between_roots || ended)
            {
                const T p = price(0.5 * (from + to), events);
                if (!nothing(p))
                    sum = sum + p * mass(a, b, T(0.0));
                return;
            }
            const std::size_t e = plan_.linear_event;
            const double y1 = from + 0.25 * (to - from), y2 = from + 0.75 * (to - from);
            const T p1 = price(y1, events), p2 = price(y2, events);
            if (nothing(p1) && nothing(p2))
                return; // nothing is paid
            const T m = mass(a, b, T(0.0));
            sum = sum + p1 * m;
            if (std::is_same_v<T, Real> && value(p1) == value(p2))
                return; // the piece does not read S(e)
            using std::exp;
            const T &A = log_spot_[e], &c = slope_[e];
            const T s1 = exp(A + c * y1), s2 = exp(A + c * y2);
            if (!(value(s2) > value(s1)))
                return; // too narrow for S(e) to move
            const T integral = exp(A + 0.5 * c * c) * mass(a, b, c);
            sum = sum + (p2 - p1) * ((integral - s1 * m) / (s2 - s1));
        }

        /// Any smooth payoff: Gauss-Legendre in u = N(y), and its correction.
        void add_smooth_piece(const Cut *a, const Cut *b, double y0, const std::vector<std::size_t> &events,
                              T &sum)
        {
            const T m = mass(a, b, T(0.0));
            if (!(value(m) > 0.0))
                return;
            const T below = a ? cdf(a->y) : T(0.0), beyond = b ? cdf(T(-b->y)) : T(0.0);
            // y at the fraction f of the piece's mass (g = 1 - f), from the
            // smaller of N(y) and N(-y); dy = du / pdf(y).
            const auto at = [&](double f, double g) -> T
            {
                const T u = below + f * m;
                if (value(u) <= 0.5)
                    return moving(inverse_normal_cdf(value(u)), u, 1.0);
                const T v = beyond + g * m;
                return moving(-inverse_normal_cdf(value(v)), v, -1.0);
            };
            const std::size_t last = x_.size() - 1;
            const auto node = [&](std::size_t j)
            { values_[j] = price(at(0.5 * (1.0 + x_[j]), 0.5 * (1.0 - x_[j])), events); };
            node(0);
            if (last > 0)
                node(last);
            if (value(values_[0]) == value(values_[last]))
                std::fill(values_.begin(), values_.end(), values_[0]);
            else
                for (std::size_t j = 1; j < last; ++j)
                    node(j);
            // The rule and q(u*) are both linear in the nodes' payoffs.
            const double f = norm_cdf(y0), g = norm_cdf(-y0), x = f - g;
            double den = 0.0;
            std::ptrdiff_t hit = -1;
            for (std::size_t j = 0; j <= last; ++j)
                if (x == x_[j])
                    hit = static_cast<std::ptrdiff_t>(j);
                else
                    den += bary_[j] / (x - x_[j]);
            T piece = price(at(f, g), events);
            for (std::size_t j = 0; j <= last; ++j)
            {
                const double q = hit >= 0 ? (static_cast<std::size_t>(hit) == j ? 1.0 : 0.0) : bary_[j] / (x - x_[j]) / den;
                piece = piece + values_[j] * (0.5 * w_[j] - q);
            }
            sum = sum + m * piece;
        }

        const ISimulatableProduct<T> &product_;
        const ISimulationModel<T> &model_;
        const std::vector<SampleDef> &defline_;
        const SmoothingPlan &plan_;
        typename ISimulatableProduct<T>::PayoffState *state_;
        Scenario<T> path_;
        std::vector<std::vector<T>> carry_; ///< forwards per unit of spot
        std::vector<T> log_spot_, slope_, out_;
        std::vector<std::size_t> all_events_;
        std::vector<std::vector<std::size_t>> until_; ///< follow_the_knock_outs()
        std::vector<std::size_t> sets_before_;
        std::vector<Barriers> barriers_; ///< one per knock-out set
        std::vector<Limits> limits_;     ///< where each set is alive
        std::vector<Cut> cuts_;
        std::vector<double> x_, w_, bary_;
        std::vector<T> values_;
        long long evaluations_ = 0;
    };

    /// Whether the preintegrated payoff has a second derivative along every
    /// path, in the parameters the log-spot is smooth in: all of the plan's
    /// levels are on one date (sufficient, not necessary).
    inline bool twice_differentiable(const SmoothingPlan &plan)
    {
        std::vector<SpotThreshold> levels = plan.thresholds;
        for (const KnockOutSet &s : plan.knock_outs)
        {
            levels.insert(levels.end(), s.above.begin(), s.above.end());
            levels.insert(levels.end(), s.below.begin(), s.below.end());
        }
        return std::all_of(levels.begin(), levels.end(),
                           [&](const SpotThreshold &t)
                           { return t.event == levels.front().event; });
    }

    /**
     * @brief Whether a run of `product` under `model` is preintegrated: the
     *        product opted in and the model's log-spot is affine. The model is
     *        then initialised on the hard defline and prepared; otherwise its
     *        init() is still to be called.
     */
    template <class T>
    bool preintegrates(const ISimulatableProduct<T> &product, ISimulationModel<T> &model)
    {
        if (product.preintegration_plan() == nullptr || product.payoff_labels().size() != 1 ||
            model.n_underlyings() != 1)
            return false;
        try
        {
            model.init(product.timeline(), hard_defline(product.defline()));
        }
        catch (const InvalidInput &)
        {
            return false; // the caller's own init() says why
        }
        return model.prepare_affine_log_spot();
    }

} // namespace quantModeling

#endif // QM_ENGINES_MC_PREINTEGRATION_HPP
