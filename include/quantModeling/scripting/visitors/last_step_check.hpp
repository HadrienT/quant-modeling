#ifndef QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP
#define QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/visitor.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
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
 * included, each as a sum: the lastStep*() it contains, each with the last date
 * whose spot its factor depends on, and the rest. What an `if` leaves alone
 * keeps its factor: after `if spot() > 110 then c = c + 5 endIf`, the
 * lastStep*() in c is still multiplied by what it was. A factor that moves with
 * the date's spot is refused where the product is paid, the other misuses where
 * they are written.
 *
 * It reads the structure only, never the numbers. So it also refuses a few
 * scripts whose price is right: max(lastStepCall(K), 0), min(lastStepDigital(K),
 * 1), or the same lastStep*() written in both branches of an `if`. And it does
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
        void visit(const NodeSpot &) override { value_ = {today(), {}}; }
        void visit(const NodeFwd &) override { value_ = {today(), {}}; }
        void visit(const NodeVol &) override { value_ = {today(), {}}; }

        void visit(const NodeStepQuantity &n) override
        {
            // A survival is that of the simulated path, its end included; a
            // knock-out's weight stands for a test on the date's spot.
            if (n.kind == StepQuantity::Survival || n.kind == StepQuantity::KnockOut)
            {
                value_ = {today(), {}};
                return;
            }
            if (n.computed_strike())
            {
                const Value strike = eval(*n.arguments[0]);
                refuse_expectations(strike);
                if (strike.spot >= today())
                    throw InvalidInput("the strike of " + call(n.function(), today()) +
                                       " reads the spot of that date: it must be known before the date");
            }
            value_ = {};
            value_.expectations.push_back({next_id_++, today(), -1, n.function()});
        }

        // ── linear: the expectation goes through ──────────────────────────

        void visit(const NodeAdd &n) override { value_ = sum(n); }
        void visit(const NodeSub &n) override
        {
            const Value a = eval(*n.arguments[0]);
            value_ = sum(a, times(eval(*n.arguments[1]), -1));
        }
        void visit(const NodeUplus &n) override { value_ = sum(n); }
        void visit(const NodeUminus &n) override { value_ = times(eval(*n.arguments[0]), -1); }
        void visit(const NodeMult &n) override { value_ = product(eval(*n.arguments[0]), eval(*n.arguments[1])); }
        void visit(const NodeDiv &n) override
        {
            const Value a = eval(*n.arguments[0]), b = eval(*n.arguments[1]);
            refuse_expectations(b);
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
        /// allowed: any function of the path gives a valid exercise rule, though
        /// one that does not see the date's spot may be a poor one.
        void visit(const NodeExercise &n) override
        {
            for (const ExprTree &r : n.arguments)
                if (r)
                    eval(*r);
            value_ = {today(), {}};
        }

        // ── statements ────────────────────────────────────────────────────

        void visit(const NodeAssign &n) override
        {
            vars_[static_cast<const NodeVar &>(*n.arguments[0]).index] = eval(*n.arguments[1]);
        }
        void visit(const NodePays &n) override { pay(eval(*n.arguments[0])); }
        void visit(const NodeControlPays &n) override { pay(eval(*n.arguments[1])); }

        void visit(const NodeIf &n) override
        {
            // A test folded to a constant leaves one branch, run always.
            if (const std::optional<bool> known = constant(*n.arguments[0]))
            {
                run(n, *known);
                return;
            }
            const std::ptrdiff_t outer = condition_;
            const std::ptrdiff_t test = eval(*n.arguments[0]).spot;
            condition_ = std::max(outer, test);

            const std::vector<Value> before = vars_;
            run(n, true);
            const std::vector<Value> then = vars_;
            vars_ = before;
            run(n, false);
            condition_ = outer;

            for (const std::size_t v : n.affectedVars)
                vars_[v] = choose(test, then[v], vars_[v]);
        }

      private:
        /// What a value holds of one date's lastStep*(): a sum of them, each
        /// times a factor. Two with the same id are the same amount; whatever
        /// changes the amount, its sign included, gives it a new id.
        struct Expectation
        {
            std::size_t id;
            std::ptrdiff_t date;
            std::ptrdiff_t spot; ///< the last date whose spot a factor depends on, -1: none
            const char *function;
        };

        /// One expectation a date, by increasing date, and a rest without any.
        struct Value
        {
            std::ptrdiff_t spot = -1; ///< the last date whose spot the rest depends on, -1: none
            std::vector<Expectation> expectations{};
        };

        std::ptrdiff_t today() const { return static_cast<std::ptrdiff_t>(dates_.size()) - 1; }

        Value eval(const Node &n)
        {
            n.accept(*this);
            return value_;
        }

        void run(const NodeIf &n, bool then)
        {
            const std::size_t first = then ? 1 : n.firstElse, last = then ? n.firstElse : n.arguments.size();
            for (std::size_t k = first; k < last; ++k)
                n.arguments[k]->accept(*this);
        }

        /// The value of a condition that ConstCondProcessor or DomainProcessor
        /// folded, through and / or / not.
        static std::optional<bool> constant(const Node &n)
        {
            if (const auto *c = dynamic_cast<const NodeComparison *>(&n))
                return c->alwaysTrue ? std::optional(true) : c->alwaysFalse ? std::optional(false)
                                                                            : std::nullopt;
            if (dynamic_cast<const NodeNot *>(&n))
            {
                const std::optional<bool> c = constant(*n.arguments[0]);
                return c ? std::optional(!*c) : std::nullopt;
            }
            const bool any = dynamic_cast<const NodeOr *>(&n) != nullptr;
            if (!any && !dynamic_cast<const NodeAnd *>(&n))
                return std::nullopt;
            bool all_known = true;
            for (const ExprTree &child : n.arguments)
            {
                const std::optional<bool> c = constant(*child);
                if (c == any) // true decides an `or`, false an `and`
                    return any;
                all_known = all_known && c.has_value();
            }
            return all_known ? std::optional(!any) : std::nullopt;
        }

        /// Walks two values' expectations together, date by date: `both` where
        /// the two have one, `alone` for the others.
        template <class Both, class Alone>
        static std::vector<Expectation> merge(const Value &a, const Value &b, Both both, Alone alone)
        {
            std::vector<Expectation> out;
            auto i = a.expectations.begin(), j = b.expectations.begin();
            while (i != a.expectations.end() || j != b.expectations.end())
                if (j == b.expectations.end() || (i != a.expectations.end() && i->date < j->date))
                    out.push_back(alone(*i++));
                else if (i == a.expectations.end() || j->date < i->date)
                    out.push_back(alone(*j++));
                else
                    out.push_back(both(*i++, *j++));
            return out;
        }

        /// The expectation with another factor, which also depends on `spot`.
        Expectation times(Expectation e, std::ptrdiff_t spot)
        {
            e.id = next_id_++;
            e.spot = std::max(e.spot, spot);
            return e;
        }

        /// The value times an amount without expectation that depends on `spot`.
        Value times(Value v, std::ptrdiff_t spot)
        {
            v.spot = std::max(v.spot, spot);
            for (Expectation &e : v.expectations)
                e = times(e, spot);
            return v;
        }

        Value sum(const Value &a, const Value &b)
        {
            const auto both = [&](const Expectation &x, const Expectation &y)
            { return times(x, y.spot); };
            const auto alone = [](const Expectation &x)
            { return x; };
            return {std::max(a.spot, b.spot), merge(a, b, both, alone)};
        }

        Value sum(const Node &n)
        {
            Value v;
            for (const ExprTree &c : n.arguments)
                v = sum(v, eval(*c));
            return v;
        }

        /// 1{test} a + (1 - 1{test}) b: what the two share is not multiplied.
        Value choose(std::ptrdiff_t test, const Value &a, const Value &b)
        {
            const auto both = [&](const Expectation &x, const Expectation &y)
            { return x.id == y.id ? x : times(x, std::max(y.spot, test)); };
            const auto alone = [&](const Expectation &x)
            { return times(x, test); };
            return {std::max({test, a.spot, b.spot}), merge(a, b, both, alone)};
        }

        Value product(const Value &a, const Value &b)
        {
            if (!a.expectations.empty() && !b.expectations.empty())
                refuse_product(a.expectations.front(), "is multiplied by another lastStep*()");
            return a.expectations.empty() ? times(b, a.spot) : times(a, b.spot);
        }

        /// Each factor must be known before the step of its expectation.
        void pay(const Value &v) const
        {
            for (const Expectation &e : v.expectations)
                if (const std::ptrdiff_t spot = std::max(e.spot, condition_); spot >= e.date)
                    refuse_product(e, "is multiplied by, or paid under a condition on, a quantity that depends on the "
                                      "spot of " +
                                          dates_[static_cast<std::size_t>(spot)].to_iso() +
                                          " (a test on spot(), a knock-out, a survival, an exercise)");
        }

        Value nonlinear(const Node &n)
        {
            const Value v = sum(n);
            refuse_expectations(v);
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

        [[noreturn]] void refuse_product(const Expectation &e, const std::string &why) const
        {
            throw InvalidInput(call(e.function, e.date) + " " + why +
                               ": it is an expectation over the step into its date, the two move together and "
                               "the price would be wrong. Write the payoff itself: " +
                               payoff(e.function));
        }

        void refuse_expectations(const Value &v) const
        {
            if (v.expectations.empty())
                return;
            const Expectation &e = v.expectations.front();
            throw InvalidInput(call(e.function, e.date) +
                               " is tested, or enters a function such as max(): it is an expectation over the "
                               "step into its date, which can only be added, and multiplied or divided by amounts "
                               "known before the date. Write the payoff itself: " +
                               payoff(e.function));
        }

        std::vector<Date> dates_;       ///< the dates met so far
        std::vector<Value> vars_;       ///< by variable slot
        Value value_;                   ///< of the expression just visited
        std::ptrdiff_t condition_ = -1; ///< the last date whose spot the enclosing ifs depend on
        std::size_t next_id_ = 0;
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_VISITORS_LAST_STEP_CHECK_HPP
