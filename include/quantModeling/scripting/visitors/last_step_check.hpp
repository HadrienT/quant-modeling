#ifndef QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP
#define QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/visitor.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <vector>

/**
 * @file last_step_check.hpp
 * @brief Refuses the scripts in which a lastStep*() does not have the price of
 *        the payoff it stands for (issue #959).
 *
 * lastStepCall(K) at a date is E[max(S - K, 0) | F], F the path before the
 * model's last step into the date. Replacing the payoff f(S) by E[f(S) | F]
 * keeps the price by the tower property,
 *
 *     E[X f(S)] = E[X E[f(S) | F]],
 *
 * when, and in general only when, the factor X is known given F. An X that
 * reads the spot of that date -- `if spot() < 105 then pays lastStepCall(100)`,
 * a knock-out or a bridge survival of the date, an exercise decision -- or of
 * a later one moves with f(S), and the product of the two is another price,
 * with nothing to show for it. The same goes for a function of the expectation
 * that is not linear, g(E[f | F]) not being E[g(f) | F].
 *
 * The check follows the values through the script, variables and `if`s
 * included: for each, the last date whose spot it depends on, and the first
 * date whose lastStep*() it contains. It reads the structure only, so it does
 * not depend on the model: under those that hand over the payoff itself
 * (rough Bergomi, Hull-White) such a script would be right, but a script means
 * one product whatever the model.
 */

namespace quantModeling::scripting
{

    class LastStepCheck final : public ConstVisitor
    {
      public:
        /// Events in date order, run through VarIndexer, ConstCondProcessor and
        /// IfProcessor. The first `n_historical` are past fixings: a last step
        /// is there the payoff on a known spot, and what they set is a number.
        /// Throws InvalidInput at the first misuse.
        static void check(const std::vector<Event> &events, std::size_t n_variables, std::size_t n_historical = 0)
        {
            LastStepCheck c;
            c.vars_.resize(n_variables);
            for (std::size_t e = std::min(n_historical, events.size()); e < events.size(); ++e)
            {
                // Two blocks on one date are one event of the timeline.
                if (c.dates_.empty() || c.dates_.back() != events[e].date)
                    c.dates_.push_back(events[e].date);
                for (const ExprTree &s : events[e].statements)
                    if (s)
                        s->accept(c);
            }
        }

        // ── leaves ────────────────────────────────────────────────────────

        void visit(const NodeConst &) override { value_ = {}; }
        void visit(const NodeDf &) override { value_ = {}; }
        void visit(const NodeYf &) override { value_ = {}; }
        void visit(const NodeVar &n) override { value_ = vars_[n.index]; }
        void visit(const NodeSpot &) override { value_ = {today()}; }
        void visit(const NodeFwd &) override { value_ = {today()}; }
        void visit(const NodeVol &) override { value_ = {today()}; }

        void visit(const NodeStepQuantity &n) override
        {
            // A survival is that of the simulated path, its end included; a
            // knock-out's weight stands for a test on the date's spot.
            if (n.kind == StepQuantity::Survival || n.kind == StepQuantity::KnockOut)
            {
                value_ = {today()};
                return;
            }
            if (n.computed_strike())
            {
                const Value strike = eval(*n.arguments[0]);
                refuse_expectation(strike);
                if (strike.spot >= today())
                    throw InvalidInput("the strike of " + call(n.function(), today()) +
                                       " reads the spot of that date: it must be known before the date");
            }
            // Known given the path before the step, hence with the spots of
            // the dates before.
            value_ = {today() - 1, today(), n.function()};
        }

        // ── linear: the expectation goes through ──────────────────────────

        void visit(const NodeAdd &n) override { value_ = sum(n); }
        void visit(const NodeSub &n) override { value_ = sum(n); }
        void visit(const NodeUplus &n) override { value_ = sum(n); }
        void visit(const NodeUminus &n) override { value_ = sum(n); }
        void visit(const NodeMult &n) override { value_ = product(eval(*n.arguments[0]), eval(*n.arguments[1])); }
        void visit(const NodeDiv &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            refuse_expectation(b);
            value_ = product(a, b);
        }

        // ── not linear ────────────────────────────────────────────────────

        void visit(const NodePow &n) override { value_ = nonlinear(n); }
        void visit(const NodeMin &n) override { value_ = nonlinear(n); }
        void visit(const NodeMax &n) override { value_ = nonlinear(n); }
        void visit(const NodeLog &n) override { value_ = nonlinear(n); }
        void visit(const NodeExp &n) override { value_ = nonlinear(n); }
        void visit(const NodeSqrt &n) override { value_ = nonlinear(n); }
        void visit(const NodeAbs &n) override { value_ = nonlinear(n); }
        void visit(const NodeSmooth &n) override { value_ = nonlinear(n); }

        void visit(const NodeEqual &n) override { value_ = comparison(n); }
        void visit(const NodeNotEqual &n) override { value_ = comparison(n); }
        void visit(const NodeSuperior &n) override { value_ = comparison(n); }
        void visit(const NodeSupEqual &n) override { value_ = comparison(n); }
        void visit(const NodeInferior &n) override { value_ = comparison(n); }
        void visit(const NodeInfEqual &n) override { value_ = comparison(n); }
        void visit(const NodeAnd &n) override { value_ = sum(n); }
        void visit(const NodeOr &n) override { value_ = sum(n); }
        void visit(const NodeNot &n) override { value_ = sum(n); }

        /// A decision taken at the date. A lastStep*() among its regressors is
        /// harmless: any function of the path is a valid exercise rule.
        void visit(const NodeExercise &n) override
        {
            for (const ExprTree &r : n.arguments)
                if (r)
                    eval(*r);
            value_ = {today()};
        }

        // ── statements ────────────────────────────────────────────────────

        void visit(const NodeAssign &n) override
        {
            vars_[static_cast<const NodeVar &>(*n.arguments[0]).index] = eval(*n.arguments[1]);
        }
        void visit(const NodePays &n) override { product(condition_, eval(*n.arguments[0])); }
        void visit(const NodeControlPays &n) override { product(condition_, eval(*n.arguments[1])); }

        void visit(const NodeIf &n) override
        {
            const Value outer = condition_;
            const Value test = eval(*n.arguments[0]);
            condition_.spot = std::max(outer.spot, test.spot);

            const std::vector<Value> before = vars_;
            for (std::size_t k = 1; k < n.firstElse; ++k)
                n.arguments[k]->accept(*this);
            const std::vector<Value> then = vars_;
            vars_ = before;
            for (std::size_t k = n.firstElse; k < n.arguments.size(); ++k)
                n.arguments[k]->accept(*this);
            condition_ = outer;

            // 1{test} x_then + (1 - 1{test}) x_else.
            for (const std::size_t v : n.affectedVars)
                vars_[v] = sum(product(test, then[v]), product(test, vars_[v]));
        }

      private:
        static constexpr std::ptrdiff_t kNever = std::numeric_limits<std::ptrdiff_t>::max();

        struct Value
        {
            std::ptrdiff_t spot = -1;          ///< the last date whose spot it depends on, -1: none
            std::ptrdiff_t last_step = kNever; ///< the first date whose lastStep*() it contains
            const char *function = "";         ///< that lastStep*()

            bool expectation() const { return last_step != kNever; }
        };

        std::ptrdiff_t today() const { return static_cast<std::ptrdiff_t>(dates_.size()) - 1; }

        Value eval(const Node &n)
        {
            n.accept(*this);
            return value_;
        }

        static Value sum(const Value &a, const Value &b)
        {
            const Value &first = b.last_step < a.last_step ? b : a;
            return {std::max(a.spot, b.spot), first.last_step, first.function};
        }

        Value sum(const Node &n)
        {
            Value v;
            for (const ExprTree &c : n.arguments)
                v = sum(v, eval(*c));
            return v;
        }

        Value product(const Value &a, const Value &b) const
        {
            refuse_dependence(a, b);
            refuse_dependence(b, a);
            return sum(a, b);
        }

        Value nonlinear(const Node &n)
        {
            const Value v = sum(n);
            refuse_expectation(v);
            return v;
        }

        /// A comparison folded to a constant tests nothing.
        Value comparison(const NodeComparison &n)
        {
            return n.alwaysTrue || n.alwaysFalse ? Value{} : nonlinear(n);
        }

        std::string call(const char *function, std::ptrdiff_t date) const
        {
            return std::string(function) + "() on " + dates_[static_cast<std::size_t>(date)].to_iso();
        }

        static std::string payoff(const std::string &function)
        {
            if (function == "lastStepCall")
                return "max(spot() - K, 0) for lastStepCall(K)";
            if (function == "lastStepPut")
                return "max(K - spot(), 0) for lastStepPut(K)";
            return "`if spot() > K then ... endIf` for lastStepDigital(K)";
        }

        /// `x` multiplies the expectation in `e`: it must be known before the
        /// step, and be no expectation itself (E[f] E[g] is not E[f g]).
        void refuse_dependence(const Value &e, const Value &x) const
        {
            if (!e.expectation() || (x.spot < e.last_step && !x.expectation()))
                return;
            const std::string why =
                x.expectation()
                    ? "is multiplied by another lastStep*()"
                    : "is multiplied by, or paid under a condition on, a quantity that depends on the spot of " +
                          dates_[static_cast<std::size_t>(x.spot)].to_iso() +
                          " (a test on spot(), a knock-out, a survival, an exercise)";
            throw InvalidInput(call(e.function, e.last_step) + " " + why +
                               ": it is an expectation over the step into its date, the two move together and "
                               "the price would be wrong. Write the payoff itself: " +
                               payoff(e.function));
        }

        void refuse_expectation(const Value &v) const
        {
            if (v.expectation())
                throw InvalidInput(call(v.function, v.last_step) +
                                   " is tested, or enters a function such as max(): it is an expectation over the "
                                   "step into its date, which can only be added, and multiplied or divided by amounts "
                                   "known before the date. Write the payoff itself: " +
                                   payoff(v.function));
        }

        std::vector<Date> dates_; ///< the dates met so far
        std::vector<Value> vars_; ///< by variable slot
        Value value_;             ///< of the expression just visited
        Value condition_;         ///< of the enclosing ifs
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP
