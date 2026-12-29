#ifndef QM_SCRIPTING_VISITORS_SMOOTHING_PLANNER_HPP
#define QM_SCRIPTING_VISITORS_SMOOTHING_PLANNER_HPP

#include "quantModeling/core/smoothing_plan.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/visitor.hpp"
#include "quantModeling/scripting/visitors/knock_outs.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

/**
 * @file smoothing_planner.hpp
 * @brief The levels at which a script's payoff jumps or has a corner, for the
 *        numerical smoothing of multilevel levels (issue #748).
 *
 * The events to simulate are read once in order, each variable holding what
 * is known of it: a number known today, an affine function of one event's
 * spot, a step function (it only changes where a level already recorded is
 * crossed), an affine function of one event's spot whose coefficients are step
 * functions, or any other smooth function of the path. A comparison, min, max
 * or abs of an affine function of a spot records that function's root as a
 * level; on a number or a step function it records nothing; on anything else
 * -- a running maximum, an average, a level on a fixing still to come -- its
 * root is not a level known today, and the script is refused. The knock-outs
 * (knockOutAbove / Below) and the lastStep*() expectations give their own
 * levels: the smoothing prices the payoffs they stand for.
 *
 * A knock-out's rebate, R (w_before - w_after) (knock_outs.hpp), is paid
 * between the first knock-out over the dates before its own and the first over
 * those up to it: one root more a date. The analytic preintegration (issue
 * #747), whose roots are closed forms, takes it; the numerical smoothing
 * refuses it.
 */

namespace quantModeling::scripting
{

    class SmoothingPlanner final : public ConstVisitor
    {
      public:
        /// Roots a path beyond which the smoothing is refused: its
        /// cost is a path evaluation per node and about four per root, and
        /// WP 26 "§ #374 lead 1" measured that a phoenix, 8 roots, costs
        /// more than it gains, 1 to 3 roots 7 to 25 times less.
        static constexpr std::size_t kMaxRoots = 4;

        /// `baseline`: the variables after the historical fixings (empty
        /// without any). The knock-outs' levels are resolved already.
        static SmoothingPlan plan(const std::vector<Event> &future, const std::vector<double> &baseline,
                                  std::size_t n_vars)
        {
            return plan(future, baseline, n_vars, kMaxRoots, false);
        }

        /// The analytic preintegration's (engines/mc/preintegration.hpp):
        /// refused beyond `max_roots`, and a knock-out may pay a rebate.
        static SmoothingPlan plan(const std::vector<Event> &future, const std::vector<double> &baseline,
                                  std::size_t n_vars, std::size_t max_roots)
        {
            return plan(future, baseline, n_vars, max_roots, true);
        }

        void visit(const NodeConst &n) override { value_ = number(n.value); }
        void visit(const NodeYf &n) override { value_ = number(n.value); }
        void visit(const NodeVar &n) override
        {
            // the weight before a knock-out, written for its rebate alone
            if (n.name == NodeStepQuantity::kKnockOutBeforeVariable)
            {
                if (!rebates_allowed_)
                    refuse("a knock-out's rebate is paid at the date it is hit, one jump per date");
                rebate_events_.insert(event_);
            }
            value_ = n.index < vars_.size() ? vars_[n.index] : number(0.0);
        }
        void visit(const NodeSpot &n) override
        {
            one_asset(n.index);
            value_ = {Kind::Affine, 0.0, 1.0, event_};
        }
        // The models that smooth have deterministic rates and carry: a
        // discount factor does not move with the path, a forward is its
        // date's spot times a number.
        void visit(const NodeDf &) override { value_ = step(); }
        void visit(const NodeFwd &) override { value_ = linear(event_); }
        void visit(const NodeVol &) override { refuse("vol() is a state of the path, with no level known today"); }
        void visit(const NodeStepQuantity &n) override
        {
            one_asset(n.asset);
            if (n.kind == StepQuantity::Survival)
                refuse("survivalAbove() / survivalBelow() watch the path between the dates");
            if (n.kind == StepQuantity::KnockOut)
            {
                if (n.level_ref >= 0)
                    refuse("a knock-out level on a fixing still to come is not known today");
                knock_outs_.push_back({{event_, n.level}, n.above});
                value_ = step();
                return;
            }
            double strike = n.level;
            if (n.computed_strike())
            {
                const Value k = eval(*n.arguments[0]);
                if (k.kind != Kind::Number)
                    refuse(std::string("the strike of ") + n.function() + "() is not known today");
                strike = k.c0;
            }
            add_threshold(event_, strike);
            value_ = n.kind == StepQuantity::LastStepDigital ? step() : linear(event_);
        }

        void visit(const NodeAdd &n) override { value_ = add(eval(*n.arguments[0]), eval(*n.arguments[1]), 1.0); }
        void visit(const NodeSub &n) override { value_ = add(eval(*n.arguments[0]), eval(*n.arguments[1]), -1.0); }
        void visit(const NodeMult &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            if (a.kind == Kind::Number && b.kind == Kind::Affine)
                value_ = scaled(b, a.c0);
            else if (b.kind == Kind::Number && a.kind == Kind::Affine)
                value_ = scaled(a, b.c0);
            else if (a.is_linear() && b.is_step())
                value_ = linear(a.event);
            else if (b.is_linear() && a.is_step())
                value_ = linear(b.event);
            else
                value_ = combine(a, b, a.c0 * b.c0);
        }
        void visit(const NodeDiv &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            if (b.kind == Kind::Number && a.kind == Kind::Affine)
                value_ = scaled(a, 1.0 / b.c0);
            else
                value_ = a.is_linear() && b.is_step() ? linear(a.event) : combine(a, b, a.c0 / b.c0);
        }
        void visit(const NodePow &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            value_ = combine(a, b, std::pow(a.c0, b.c0));
        }
        void visit(const NodeUplus &n) override { value_ = eval(*n.arguments[0]); }
        void visit(const NodeUminus &n) override { value_ = scaled(eval(*n.arguments[0]), -1.0); }
        void visit(const NodeMin &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            corner(a, b, "min()");
            value_ = either(a, b, std::min(a.c0, b.c0));
        }
        void visit(const NodeMax &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            corner(a, b, "max()");
            value_ = either(a, b, std::max(a.c0, b.c0));
        }
        void visit(const NodeAbs &n) override
        {
            const Value a = eval(*n.arguments[0]);
            corner(a, number(0.0), "abs()");
            value_ = either(a, number(0.0), std::fabs(a.c0));
        }
        void visit(const NodeLog &n) override
        {
            function(n, [](double x)
                     { return std::log(x); });
        }
        void visit(const NodeExp &n) override
        {
            function(n, [](double x)
                     { return std::exp(x); });
        }
        void visit(const NodeSqrt &n) override
        {
            function(n, [](double x)
                     { return std::sqrt(x); });
        }
        void visit(const NodeSmooth &) override { refuse("smooth() is a smoothing of its own"); }

        void visit(const NodeEqual &n) override { comparison(n); }
        void visit(const NodeNotEqual &n) override { comparison(n); }
        void visit(const NodeSuperior &n) override { comparison(n); }
        void visit(const NodeSupEqual &n) override { comparison(n); }
        void visit(const NodeInferior &n) override { comparison(n); }
        void visit(const NodeInfEqual &n) override { comparison(n); }
        void visit(const NodeExercise &) override { refuse("exercise() / call() decide on a fitted rule"); }

        void visit(const NodeAssign &n) override
        {
            const Value v = eval(*n.arguments[1]);
            if (const auto *target = dynamic_cast<const NodeVar *>(n.arguments[0].get()))
            {
                if (target->index < vars_.size())
                    vars_[target->index] = v;
                if (target->name == NodeStepQuantity::kKnockOutVariable)
                    weight_variable_ = static_cast<std::ptrdiff_t>(target->index);
            }
        }
        void visit(const NodePays &n) override
        {
            const Value v = eval(*n.arguments[0]);
            constant_payments_ = constant_payments_ && v.is_step();
            if (v.is_linear())
            {
                affine_payments_ = affine_payments_ && (!linear_event_ || *linear_event_ == v.event);
                linear_event_ = v.event;
                linear_events_.insert(v.event);
            }
            else
            {
                affine_payments_ = affine_payments_ && v.is_step();
                linear_payments_ = linear_payments_ && v.is_step();
            }
            payment_events_.insert(event_);
        }
        void visit(const NodeControlPays &) override { refuse("controlPays is a control of the unsmoothed paths"); }
        void visit(const NodeIf &n) override
        {
            n.arguments[0]->accept(*this);
            const std::vector<Value> before = vars_;
            for (std::size_t i = 1; i < n.firstElse; ++i)
                n.arguments[i]->accept(*this);
            std::vector<Value> then = std::exchange(vars_, before);
            for (std::size_t i = n.firstElse; i < n.arguments.size(); ++i)
                n.arguments[i]->accept(*this);
            // One branch or the other, by a condition that only changes at
            // recorded levels.
            for (std::size_t v = 0; v < vars_.size(); ++v)
                if (!(vars_[v] == then[v]))
                    vars_[v] = either(vars_[v], then[v], 0.0, false);
        }

      private:
        static SmoothingPlan plan(const std::vector<Event> &future, const std::vector<double> &baseline,
                                  std::size_t n_vars, std::size_t max_roots, bool rebates)
        {
            SmoothingPlanner p(baseline, n_vars);
            p.max_roots_ = max_roots;
            p.rebates_allowed_ = rebates;
            std::vector<std::size_t> active;
            for (p.event_ = 0; p.event_ < future.size(); ++p.event_)
            {
                bool more_than_knock_outs = false;
                for (const ExprTree &statement : future[p.event_].statements)
                    if (statement)
                    {
                        statement->accept(p);
                        more_than_knock_outs =
                            more_than_knock_outs || knock_out_detail::statement_weight(statement) == nullptr;
                    }
                if (more_than_knock_outs)
                    active.push_back(p.event_);
            }
            SmoothingPlan out = p.finish();
            out.active_events = std::move(active);
            return out;
        }

        enum class Kind
        {
            Number, ///< c0, known today
            Affine, ///< c0 + c1 S(event)
            Step,   ///< constant between the recorded levels
            Linear, ///< a + b S(event), a and b of kind Step
            Smooth, ///< smooth between the recorded levels
        };
        struct Value
        {
            Kind kind = Kind::Number;
            double c0 = 0.0, c1 = 0.0;
            std::size_t event = 0;

            bool is_step() const { return kind == Kind::Number || kind == Kind::Step; }
            bool is_linear() const { return kind == Kind::Affine || kind == Kind::Linear; }
            bool operator==(const Value &) const = default;
        };

        SmoothingPlanner(const std::vector<double> &baseline, std::size_t n_vars)
            : vars_(n_vars)
        {
            for (std::size_t v = 0; v < std::min(n_vars, baseline.size()); ++v)
                vars_[v] = number(baseline[v]);
        }

        static Value number(double x) { return {Kind::Number, x, 0.0, 0}; }
        static Value step() { return {Kind::Step, 0.0, 0.0, 0}; }
        static Value linear(std::size_t event) { return {Kind::Linear, 0.0, 0.0, event}; }
        static Value smooth() { return {Kind::Smooth, 0.0, 0.0, 0}; }

        Value eval(const Node &n)
        {
            n.accept(*this);
            return value_;
        }

        static Value scaled(const Value &a, double k)
        {
            if (a.kind == Kind::Number || a.kind == Kind::Affine)
                return {a.kind, k * a.c0, k * a.c1, a.event};
            return a;
        }
        static Value add(const Value &a, const Value &b, double sign)
        {
            if (a.kind == Kind::Affine && b.kind == Kind::Number)
                return {Kind::Affine, a.c0 + sign * b.c0, a.c1, a.event};
            if (a.kind == Kind::Number && b.kind == Kind::Affine)
                return {Kind::Affine, a.c0 + sign * b.c0, sign * b.c1, b.event};
            if (a.kind == Kind::Affine && b.kind == Kind::Affine && a.event == b.event)
                return {Kind::Affine, a.c0 + sign * b.c0, a.c1 + sign * b.c1, a.event};
            if (a.kind == Kind::Number && b.kind == Kind::Number)
                return number(a.c0 + sign * b.c0);
            return either(a, b, 0.0, false);
        }
        /// What a sum of the two, or one of them chosen at a recorded level,
        /// is; `if_numbers` when both are known and so is the choice.
        static Value either(const Value &a, const Value &b, double if_numbers, bool known = true)
        {
            if (a.is_step() && b.is_step())
                return known && a.kind == Kind::Number && b.kind == Kind::Number ? number(if_numbers) : step();
            const bool linears = (a.is_linear() || a.is_step()) && (b.is_linear() || b.is_step());
            if (linears && (a.is_step() || b.is_step() || a.event == b.event))
                return linear(a.is_linear() ? a.event : b.event);
            return smooth();
        }
        /// Two values no rule keeps affine: `if_numbers` when both are known.
        static Value combine(const Value &a, const Value &b, double if_numbers)
        {
            if (a.kind == Kind::Number && b.kind == Kind::Number)
                return number(if_numbers);
            return a.is_step() && b.is_step() ? step() : smooth();
        }
        template <class F>
        void function(const Node &n, F f)
        {
            const Value a = eval(*n.arguments[0]);
            value_ = a.kind == Kind::Number ? number(f(a.c0)) : (a.is_step() ? step() : smooth());
        }

        /// Records where a - b changes sign.
        void corner(const Value &a, const Value &b, const char *where)
        {
            if (a.is_step() && b.is_step())
                return;
            const Value d = add(a, b, -1.0);
            if (d.kind != Kind::Affine)
                refuse(std::string(where) + " on a quantity that is not one date's spot against a level known "
                                            "today");
            if (d.c1 != 0.0)
                add_threshold(d.event, -d.c0 / d.c1);
        }
        void comparison(const Node &n)
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            corner(a, b, "a comparison");
        }
        void add_threshold(std::size_t event, double level)
        {
            if (!(level > 0.0) || !std::isfinite(level))
                return; // the spot never crosses it
            const SpotThreshold t{event, level};
            if (std::find(thresholds_.begin(), thresholds_.end(), t) == thresholds_.end())
                thresholds_.push_back(t);
        }
        static void one_asset(std::size_t index)
        {
            if (index != 0)
                refuse("it reads several underlyings");
        }

        SmoothingPlan finish()
        {
            SmoothingPlan out;
            out.constant_between_roots = constant_payments_;
            out.affine_payments = affine_payments_;
            out.linear_event = linear_event_.value_or(0);
            std::size_t roots = thresholds_.size(), in_previous = 0;
            if (!knock_outs_.empty())
            {
                // Knock-outs are recorded in date order.
                const std::size_t first = knock_outs_.front().first.event;
                // A rebate of the first date is paid once knocked out.
                out.zero_once_knocked_out = !payment_events_.empty() && *payment_events_.begin() >= first &&
                                            !rebate_events_.contains(first);
                // The barriers on the dates before `end`, as a set of its own
                // when the previous one has fewer.
                const auto add_set = [&](std::size_t end)
                {
                    KnockOutSet set;
                    std::size_t n = 0;
                    for (const auto &[barrier, above] : knock_outs_)
                        if (barrier.event < end)
                        {
                            (above ? set.above : set.below).push_back(barrier);
                            ++n;
                        }
                    if (n == in_previous)
                        return;
                    in_previous = n;
                    roots += (set.above.empty() ? 0 : 1) + (set.below.empty() ? 0 : 1);
                    out.knock_outs.push_back(std::move(set));
                };
                for (const std::size_t e : payment_events_)
                {
                    if (rebate_events_.contains(e))
                        add_set(e); // the weight before the date
                    add_set(e + 1);
                }
            }
            out.rebates = !rebate_events_.empty();
            if (out.rebates && linear_payments_)
                out.linear_events.assign(linear_events_.begin(), linear_events_.end());
            out.weight_variable = weight_variable_;
            out.thresholds = std::move(thresholds_);
            if (roots > max_roots_)
                refuse(std::to_string(roots) + " roots a path, over the " + std::to_string(max_roots_) +
                       " it pays for (a barrier on many dates is one root written knockOutAbove() / "
                       "knockOutBelow())");
            return out;
        }

        [[noreturn]] static void refuse(const std::string &why)
        {
            throw InvalidInput("numerical smoothing cannot take this script: " + why);
        }

        Value value_;
        std::vector<Value> vars_;
        std::size_t event_ = 0;
        std::vector<SpotThreshold> thresholds_;
        std::vector<std::pair<SpotThreshold, bool>> knock_outs_; ///< the barrier, whether it knocks out above
        std::set<std::size_t> payment_events_;
        std::ptrdiff_t weight_variable_ = -1; ///< the knock-outs' weight
        bool constant_payments_ = true;
        bool affine_payments_ = true;
        std::optional<std::size_t> linear_event_; ///< the event the affine payments read
        bool linear_payments_ = true;             ///< each constant or affine in one event's spot
        std::set<std::size_t> linear_events_;     ///< those events
        bool rebates_allowed_ = false;
        std::set<std::size_t> rebate_events_; ///< where a knock-out pays a rebate
        std::size_t max_roots_ = kMaxRoots;
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_VISITORS_SMOOTHING_PLANNER_HPP
