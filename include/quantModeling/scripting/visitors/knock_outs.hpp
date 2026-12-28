#ifndef QM_SCRIPTING_VISITORS_KNOCK_OUTS_HPP
#define QM_SCRIPTING_VISITORS_KNOCK_OUTS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/visitor.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
 * @file knock_outs.hpp
 * @brief knockOutAbove(L) / knockOutBelow(L): a knock-out the model handles by
 *        conditioning the step into its date on survival (issue #369).
 *
 * Glasserman & Staum (2001), "Conditioning on one-step survival for barrier
 * option simulations": at each knock-out date the model draws the step into
 * the date from the normal truncated to the safe side and hands over p, the
 * probability of that side given the path before the step. The path then
 * never dies; it carries the weight prod p, and every later payment is
 * multiplied by it. Unbiased, and the payoff has no indicator left: smooth in
 * the parameters along a path (pathwise greeks without fuzzy smoothing), and
 * the multilevel levels no longer flip across the barrier.
 *
 * The parser writes `knockOutAbove(L)` as `#knockout = #knockout * w`, w a
 * NodeStepQuantity of kind KnockOut. Two passes here finish the job:
 *
 *  - prepare_knock_outs(), on the parsed events in date order: refuses a
 *    knock-out inside an `if` and the scripts it cannot weight (controlPays,
 *    exercise), moves each date's knock-outs to the front of its statements
 *    -- the weight of a date applies to that date's payments too, whatever
 *    the order written -- starts the weight at 1 on the first date, and
 *    multiplies every `pays` from the first knock-out's date on by it;
 *  - a rebate, knockOutAbove(L, R) (issue #370): R is paid at the date if
 *    the path is knocked out there. Given the path before the step, that
 *    happens with probability 1 - p, so the conditioned path pays
 *    R (w_before - w_before p) = R (#knockout_before - #knockout), a
 *    payment the pass writes right after the knock-out and does not weight
 *    again. Unbiased, one path, no extra draw: an autocall's redemption,
 *    known before the step, is such a rebate (the measurement against
 *    splitting the path at the date is on #370). The weight's difference,
 *    not R (1 - p) / p on the weighted payment: a path whose p underflows
 *    is dead (knock_out.hpp), and its rebate, almost R, must stay. R is
 *    evaluated at the front of the date, before its other statements, and
 *    may not read the date's spot (the conditioned one); the knock-out is
 *    the only one of its date, a corridor's two sides would need the
 *    probability of each. As the threshold (as_thresholds) the same two
 *    statements pay R where the threshold sets the weight to 0;
 *  - resolve_knock_out_levels(), once the historical fixings are replayed:
 *    the model needs the level before it simulates, so it must be known
 *    today -- numbers, variables set on past dates (`s0 = spot()` on a fixing
 *    already taken), or set once on a future date to such an expression (a
 *    term, `barrier = 1.3`). It is evaluated and moved to the node's `level`.
 */

namespace quantModeling::scripting
{

    namespace knock_out_detail
    {
        /// The statement the parser writes for knockOutAbove / Below.
        inline NodeStepQuantity *statement_weight(const ExprTree &statement)
        {
            if (!statement || statement->arguments.empty())
                return nullptr;
            auto *assign = dynamic_cast<NodeAssign *>(statement->arguments[0].get());
            if (assign == nullptr || assign->arguments.size() != 2)
                return nullptr;
            const auto *target = dynamic_cast<const NodeVar *>(assign->arguments[0].get());
            auto *product = dynamic_cast<NodeMult *>(assign->arguments[1].get());
            if (target == nullptr || target->name != NodeStepQuantity::kKnockOutVariable || product == nullptr ||
                product->arguments.size() != 2)
                return nullptr;
            auto *weight = dynamic_cast<NodeStepQuantity *>(product->arguments[1].get());
            return weight != nullptr && weight->kind == StepQuantity::KnockOut ? weight : nullptr;
        }

        /// Counts the knock-out weights, controlPays and exercise() below a node.
        class Census final : public ConstVisitor
        {
          public:
            std::size_t weights = 0;
            bool control = false;
            bool exercise = false;

            void visit(const NodeStepQuantity &n) override
            {
                if (n.kind == StepQuantity::KnockOut)
                    ++weights;
                visit_children(n);
            }
            void visit(const NodeControlPays &n) override
            {
                control = true;
                visit_children(n);
            }
            void visit(const NodeExercise &n) override
            {
                exercise = true;
                visit_children(n);
            }
        };

        inline ExprTree weight_variable()
        {
            auto v = std::make_unique<NodeVar>();
            v->name = NodeStepQuantity::kKnockOutVariable;
            return v;
        }

        /// Whether a rebate reads what the conditioned step changes: the
        /// date's spot, a forward on it, a model quantity.
        class ReadsTheStep final : public ConstVisitor
        {
          public:
            bool found = false;
            void visit(const NodeSpot &) override { found = true; }
            void visit(const NodeFwd &) override { found = true; }
            void visit(const NodeVol &) override { found = true; }
            void visit(const NodeStepQuantity &) override { found = true; }
        };

        inline ExprTree variable(const char *name)
        {
            auto v = std::make_unique<NodeVar>();
            v->name = name;
            return v;
        }
        template <class N>
        ExprTree collect(std::unique_ptr<N> inner)
        {
            auto c = std::make_unique<NodeCollect>();
            c->arguments.push_back(std::move(inner));
            return c;
        }

        /// knockOutAbove(L, R) on this event: `#knockout_before = #knockout`
        /// before it, `pays R * (#knockout_before - #knockout)` after it.
        inline void expand_rebate(Event &event)
        {
            std::size_t n = 0, at = 0;
            NodeStepQuantity *with_rebate = nullptr;
            for (std::size_t i = 0; i < event.statements.size(); ++i)
                if (NodeStepQuantity *w = statement_weight(event.statements[i]))
                {
                    ++n;
                    if (w->arguments.size() > 1)
                        with_rebate = w, at = i;
                }
            if (with_rebate == nullptr)
                return;
            if (n > 1)
                throw InvalidInput("a knockOutAbove() / knockOutBelow() with a rebate is the only knock-out of its "
                                   "date: the rebate needs the probability of its own side");
            ExprTree rebate = std::move(with_rebate->arguments[1]);
            with_rebate->arguments.pop_back();
            ReadsTheStep reads;
            rebate->accept(reads);
            if (reads.found)
                throw InvalidInput("the rebate of knockOutAbove() / knockOutBelow() is known before the date: it "
                                   "cannot read the date's spot(), fwd() or a model quantity");

            auto save = std::make_unique<NodeAssign>();
            save->arguments.push_back(variable(NodeStepQuantity::kKnockOutBeforeVariable));
            save->arguments.push_back(variable(NodeStepQuantity::kKnockOutVariable));
            auto removed = std::make_unique<NodeSub>();
            removed->arguments.push_back(variable(NodeStepQuantity::kKnockOutBeforeVariable));
            removed->arguments.push_back(variable(NodeStepQuantity::kKnockOutVariable));
            auto amount = std::make_unique<NodeMult>();
            amount->arguments.push_back(std::move(rebate));
            amount->arguments.push_back(std::move(removed));
            auto pays = std::make_unique<NodePays>();
            pays->arguments.push_back(std::move(amount));

            auto &st = event.statements;
            st.insert(st.begin() + static_cast<std::ptrdiff_t>(at) + 1, collect(std::move(pays)));
            st.insert(st.begin() + static_cast<std::ptrdiff_t>(at), collect(std::move(save)));
        }

        /// pays X -> pays #knockout * X, inside ifs too.
        class WeighPayments final : public Visitor
        {
          public:
            void visit(NodePays &n) override
            {
                auto product = std::make_unique<NodeMult>();
                product->arguments.push_back(weight_variable());
                product->arguments.push_back(std::move(n.arguments[0]));
                n.arguments[0] = std::move(product);
            }
        };
    } // namespace knock_out_detail

    namespace knock_out_detail
    {
        /// `if spot() >= L then #knockout = 0 endIf` (<= for a knockOutBelow):
        /// the knock-out as the threshold it stands for.
        inline ExprTree threshold_statement(const NodeStepQuantity &w)
        {
            ExprTree cmp = w.above ? ExprTree(std::make_unique<NodeSupEqual>())
                                   : ExprTree(std::make_unique<NodeInfEqual>());
            auto spot = std::make_unique<NodeSpot>();
            spot->index = w.asset;
            cmp->arguments.push_back(std::move(spot));
            if (w.arguments.empty())
            {
                auto level = std::make_unique<NodeConst>();
                level->value = w.level;
                cmp->arguments.push_back(std::move(level));
            }
            else
                cmp->arguments.push_back(w.arguments[0]->clone());
            auto zero = std::make_unique<NodeConst>();
            auto assign = std::make_unique<NodeAssign>();
            assign->arguments.push_back(weight_variable());
            assign->arguments.push_back(std::move(zero));
            auto node = std::make_unique<NodeIf>();
            node->arguments.push_back(std::move(cmp));
            node->arguments.push_back(std::move(assign));
            node->firstElse = node->arguments.size();
            auto collect = std::make_unique<NodeCollect>();
            collect->arguments.push_back(std::move(node));
            return collect;
        }
    } // namespace knock_out_detail

    /// See the file comment. Returns whether the script has a knock-out
    /// for the model to condition on.
    ///
    /// `as_thresholds` (ScriptSettings::knock_outs_as_thresholds, #369 L2):
    /// each knock-out becomes the threshold it stands for, `if spot() >= L
    /// then #knockout = 0 endIf`, the payments weighted the same way -- the
    /// hard (or, fuzzy, smoothed) script the knock-out replaces, for the
    /// models that cannot condition and for greeks smoothed at a width.
    /// Then no model quantity is left: returns false.
    inline bool prepare_knock_outs(std::vector<Event> &events, bool as_thresholds = false)
    {
        using namespace knock_out_detail;
        std::size_t first = events.size(), at_top = 0;
        Census census;
        for (std::size_t i = 0; i < events.size(); ++i)
            for (const ExprTree &statement : events[i].statements)
            {
                if (statement)
                    statement->accept(census);
                if (statement_weight(statement) != nullptr)
                {
                    ++at_top;
                    first = std::min(first, i);
                }
            }
        if (census.weights == 0)
            return false;
        if (census.weights != at_top)
            throw InvalidInput("knockOutAbove() / knockOutBelow() is a statement of its own on a date, not part of "
                               "an expression or inside an if");
        if (census.control)
            throw InvalidInput("knockOutAbove() / knockOutBelow() cannot be combined with controlPays: the "
                               "control's known mean is that of the unconditioned paths");
        if (census.exercise)
            throw InvalidInput("knockOutAbove() / knockOutBelow() cannot be combined with exercise() / call() yet");

        for (Event &event : events)
            std::stable_partition(event.statements.begin(), event.statements.end(),
                                  [](const ExprTree &s)
                                  { return statement_weight(s) != nullptr; });

        auto one = std::make_unique<NodeConst>();
        one->value = 1.0;
        auto init = std::make_unique<NodeAssign>();
        init->arguments.push_back(weight_variable());
        init->arguments.push_back(std::move(one));
        auto collect = std::make_unique<NodeCollect>();
        collect->arguments.push_back(std::move(init));
        events.front().statements.insert(events.front().statements.begin(), std::move(collect));

        WeighPayments weigh;
        for (std::size_t i = first; i < events.size(); ++i)
            for (ExprTree &statement : events[i].statements)
                if (statement)
                    statement->accept(weigh);
        // After the weighting: the rebate is paid on the weight it removes.
        for (Event &event : events)
            expand_rebate(event);
        if (!as_thresholds)
            return true;
        for (Event &event : events)
            for (ExprTree &statement : event.statements)
                if (const NodeStepQuantity *w = statement_weight(statement))
                    statement = threshold_statement(*w);
        return false;
    }

    namespace knock_out_detail
    {
        /// A knock-out level: `value`, times the spot at event `ref` when
        /// ref >= 0 (a fixing still to come, issue #370 L2), held by the
        /// script variable `var`.
        struct Level
        {
            double value = 0.0;
            std::ptrdiff_t ref = -1;
            std::ptrdiff_t var = -1;
        };

        /// How deep a level is folded, through its expression and those of the
        /// variables it reads: a bound on the call stack.
        constexpr int kMaxLevelDepth = 4000;

        /// Folds a knock-out level to a number, or a number times one fixing
        /// still to come (see resolve_knock_out_levels).
        class LevelFolder final : public ConstVisitor
        {
          public:
            LevelFolder(const std::vector<double> &baseline,
                        const std::map<std::size_t, std::pair<const Node *, std::size_t>> &assigned_once,
                        const std::vector<char> &assigned_more)
                : baseline_(baseline), once_(assigned_once), more_(assigned_more)
            {
            }

            /// The event of the knock-out being resolved.
            std::size_t event = 0;

            // Every node an expression can hold has its visit() here and in
            // KnownToday: the default reads the children and leaves the
            // value folded before, a wrong level with no error (issue #980).

            Level fold(const Node &n)
            {
                if (depth_ >= kMaxLevelDepth)
                    unknown("it is defined through too many operations");
                ++depth_;
                n.accept(*this);
                --depth_;
                return value_;
            }

            void visit(const NodeConst &n) override { value_ = {n.value}; }
            void visit(const NodeVar &n) override
            {
                if (n.index < more_.size() && more_[n.index])
                    unknown("'" + n.name + "' is set more than once, or inside an if");
                const auto it = once_.find(n.index);
                if (it != once_.end())
                {
                    if (it->second.second > event)
                        unknown("'" + n.name + "' is set after this date");
                    // `s0 = spot()` on an earlier future date: the fixing
                    // the model reads off its own path.
                    if (const auto *spot = dynamic_cast<const NodeSpot *>(it->second.first))
                    {
                        if (it->second.second == event)
                            unknown("'" + n.name + "' is the date's own spot");
                        if (spot->index != 0)
                            unknown("'" + n.name + "' is the spot of another underlying");
                        value_ = {1.0, static_cast<std::ptrdiff_t>(it->second.second),
                                  static_cast<std::ptrdiff_t>(n.index)};
                        return;
                    }
                    const auto [known, first_read] = folded_.try_emplace(n.index);
                    if (first_read)
                        known->second = fold(*it->second.first);
                    else if (!known->second)
                        unknown("'" + n.name + "' is defined in terms of itself");
                    value_ = *known->second;
                    return;
                }
                value_ = {n.index < baseline_.size() ? baseline_[n.index] : 0.0};
            }
            void visit(const NodeAdd &n) override
            {
                binary(n, [](double a, double b)
                       { return a + b; });
            }
            void visit(const NodeSub &n) override
            {
                binary(n, [](double a, double b)
                       { return a - b; });
            }
            /// A fixing times a number: the one product a fixing may enter.
            void visit(const NodeMult &n) override
            {
                const Level a = fold(*n.arguments[0]), b = fold(*n.arguments[1]);
                if (a.ref >= 0 && b.ref >= 0)
                    unknown("it multiplies two fixings still to come");
                value_ = {a.value * b.value, a.ref >= 0 ? a.ref : b.ref, a.ref >= 0 ? a.var : b.var};
            }
            /// A fixing divided by a number.
            void visit(const NodeDiv &n) override
            {
                const Level a = fold(*n.arguments[0]), b = fold(*n.arguments[1]);
                if (b.ref >= 0)
                    unknown("it divides by a fixing still to come");
                value_ = {a.value / b.value, a.ref, a.var};
            }
            void visit(const NodePow &n) override
            {
                binary(n, [](double a, double b)
                       { return std::pow(a, b); });
            }
            void visit(const NodeMin &n) override
            {
                binary(n, [](double a, double b)
                       { return std::min(a, b); });
            }
            void visit(const NodeMax &n) override
            {
                binary(n, [](double a, double b)
                       { return std::max(a, b); });
            }
            void visit(const NodeUplus &n) override { value_ = fold(*n.arguments[0]); }
            void visit(const NodeUminus &n) override { value_ = {-number(*n.arguments[0])}; }
            void visit(const NodeLog &n) override { value_ = {std::log(number(*n.arguments[0]))}; }
            void visit(const NodeExp &n) override { value_ = {std::exp(number(*n.arguments[0]))}; }
            void visit(const NodeSqrt &n) override { value_ = {std::sqrt(number(*n.arguments[0]))}; }
            void visit(const NodeAbs &n) override { value_ = {std::abs(number(*n.arguments[0]))}; }
            void visit(const NodeSpot &) override { unknown("it reads a spot still to be simulated"); }
            void visit(const NodeDf &) override { unknown("it reads df()"); }
            void visit(const NodeFwd &) override { unknown("it reads fwd()"); }
            void visit(const NodeVol &) override { unknown("it reads vol()"); }
            /// A year fraction, by the script's day count (issue #980).
            void visit(const NodeYf &n) override
            {
                if (!n.resolved)
                    unknown("yf() is not resolved: DiscountLookupResolver must run before");
                value_ = {n.value};
            }
            void visit(const NodeSmooth &) override { unknown("it reads smooth()"); }
            void visit(const NodeStepQuantity &) override { unknown("it reads a model quantity"); }

          private:
            /// A node that must fold to a number, not a fixing.
            double number(const Node &n)
            {
                const Level v = fold(n);
                if (v.ref >= 0)
                    unknown("a fixing still to come enters it other than as a factor");
                return v.value;
            }
            template <class F>
            void binary(const Node &n, F f)
            {
                const double a = number(*n.arguments[0]);
                const double b = number(*n.arguments[1]);
                value_ = {f(a, b)};
            }
            [[noreturn]] static void unknown(const std::string &why)
            {
                throw InvalidInput("the level of knockOutAbove() / knockOutBelow() must be known today (numbers, "
                                   "terms, fixings already taken), or such a number times one fixing still to "
                                   "come (`barrier * s0`, s0 = spot() on an earlier date): " +
                                   why);
            }

            const std::vector<double> &baseline_;
            const std::map<std::size_t, std::pair<const Node *, std::size_t>> &once_;
            const std::vector<char> &more_;
            Level value_;
            /// The variables read so far, each folded once however often it is
            /// read (issue #967): following every mention takes a time
            /// exponential in the depth. Empty while it is being folded, so
            /// reading it then is a cycle. Kept from a date to the next: the
            /// knock-outs are resolved in date order, a level that folds at a
            /// date folds to the same at the later ones, and one that does not
            /// ends the pass.
            std::map<std::size_t, std::optional<Level>> folded_;
            int depth_ = 0;
        };

        /// The variables the future events assign: once at the top of an
        /// event (its right-hand side kept), or more than that / inside an if.
        class Assignments final : public ConstVisitor
        {
          public:
            explicit Assignments(std::size_t n_vars)
                : more(n_vars, 0) {}
            std::map<std::size_t, std::pair<const Node *, std::size_t>> once;
            std::vector<char> more;
            bool top = true;
            std::size_t event = 0;

            void visit(const NodeIf &n) override
            {
                const bool was = top;
                top = false;
                visit_children(n);
                top = was;
            }
            void visit(const NodeAssign &n) override
            {
                const auto *v = dynamic_cast<const NodeVar *>(n.arguments[0].get());
                if (v != nullptr && v->index < more.size() && v->name != NodeStepQuantity::kKnockOutVariable)
                {
                    if (!top || once.count(v->index) != 0)
                    {
                        more[v->index] = 1;
                        once.erase(v->index);
                    }
                    else if (!more[v->index])
                        once[v->index] = {n.arguments[1].get(), event};
                }
                visit_children(n);
            }
        };

        class Resolver final : public Visitor
        {
          public:
            explicit Resolver(LevelFolder &folder)
                : folder_(folder) {}
            void visit(NodeStepQuantity &n) override
            {
                if (n.kind != StepQuantity::KnockOut || n.arguments.empty())
                    return visit_children(n);
                const Level level = folder_.fold(*n.arguments[0]);
                if (!(level.value > 0.0) || !std::isfinite(level.value))
                    throw InvalidInput(std::string(n.function()) + "(L): L must be a positive number" +
                                       (level.ref >= 0 ? " times the fixing" : "") + ", got " +
                                       std::to_string(level.value));
                n.level = level.value;
                n.level_ref = level.ref;
                n.level_ref_var = level.var;
                n.arguments.clear();
            }

          private:
            LevelFolder &folder_;
        };
    } // namespace knock_out_detail

    namespace knock_out_detail
    {
        /// resolve_knock_out_levels's rules, read off the parsed events by
        /// name before anything is indexed: whether a level is known today.
        class KnownToday final : public ConstVisitor
        {
          public:
            struct Assigned
            {
                std::size_t future_top = 0, future_other = 0;
                const Node *rhs = nullptr;
                std::size_t event = 0;
            };
            std::map<std::string, Assigned> assigned;
            std::size_t event = 0;

            /// LevelFolder's rules: whether n folds to a number (0), to a
            /// number times one fixing still to come (1), or neither (-1).
            int fold(const Node &n)
            {
                if (depth_ >= kMaxLevelDepth)
                    return kind_ = -1;
                ++depth_;
                n.accept(*this);
                --depth_;
                return kind_;
            }

            void visit(const NodeConst &) override { kind_ = 0; }
            void visit(const NodeSpot &) override { kind_ = -1; }
            void visit(const NodeDf &) override { kind_ = -1; }
            void visit(const NodeFwd &) override { kind_ = -1; }
            void visit(const NodeVol &) override { kind_ = -1; }
            void visit(const NodeYf &) override { kind_ = 0; }
            void visit(const NodeSmooth &) override { kind_ = -1; }
            void visit(const NodeStepQuantity &) override { kind_ = -1; }
            void visit(const NodeVar &n) override
            {
                const auto it = assigned.find(n.name);
                if (it == assigned.end())
                {
                    kind_ = 0; // set on past dates only, or never
                    return;
                }
                const Assigned &a = it->second;
                if (a.future_other > 0 || a.future_top > 1 || a.event > event)
                {
                    kind_ = -1;
                    return;
                }
                if (const auto *spot = dynamic_cast<const NodeSpot *>(a.rhs))
                {
                    kind_ = a.event < event && spot->index == 0 ? 1 : -1;
                    return;
                }
                // -1 while it is being folded: a variable defined in terms of
                // itself.
                const auto [known, first_read] = folded_.try_emplace(n.name, -1);
                if (first_read)
                    known->second = fold(*a.rhs);
                kind_ = known->second;
            }
            void visit(const NodeMult &n) override
            {
                const int x = fold(*n.arguments[0]), y = fold(*n.arguments[1]);
                kind_ = x < 0 || y < 0 || x + y > 1 ? -1 : x + y;
            }
            void visit(const NodeDiv &n) override
            {
                const int x = fold(*n.arguments[0]), y = fold(*n.arguments[1]);
                kind_ = x < 0 || y != 0 ? -1 : x;
            }
            void visit(const NodeUplus &n) override { kind_ = fold(*n.arguments[0]); }
            // The other operations: their operands must be numbers.
            void visit(const NodeAdd &n) override { numbers(n); }
            void visit(const NodeSub &n) override { numbers(n); }
            void visit(const NodePow &n) override { numbers(n); }
            void visit(const NodeMin &n) override { numbers(n); }
            void visit(const NodeMax &n) override { numbers(n); }
            void visit(const NodeUminus &n) override { numbers(n); }
            void visit(const NodeLog &n) override { numbers(n); }
            void visit(const NodeExp &n) override { numbers(n); }
            void visit(const NodeSqrt &n) override { numbers(n); }
            void visit(const NodeAbs &n) override { numbers(n); }

          private:
            void numbers(const Node &n)
            {
                int k = 0;
                for (const ExprTree &c : n.arguments)
                    if (c && fold(*c) != 0)
                        k = -1;
                kind_ = k;
            }

            int kind_ = 0;
            /// The variables read so far, each folded once, kept from a date to
            /// the next as LevelFolder::folded_: the first -1 ends the pass.
            std::map<std::string, int> folded_;
            int depth_ = 0;
        };

        /// The future events' assignments, by name (see KnownToday).
        class AssignedByName final : public ConstVisitor
        {
          public:
            std::map<std::string, KnownToday::Assigned> &out;
            std::size_t event = 0;
            bool top = true;
            explicit AssignedByName(std::map<std::string, KnownToday::Assigned> &o)
                : out(o) {}
            void visit(const NodeIf &n) override
            {
                const bool was = top;
                top = false;
                visit_children(n);
                top = was;
            }
            void visit(const NodeAssign &n) override
            {
                const auto *v = dynamic_cast<const NodeVar *>(n.arguments[0].get());
                if (v != nullptr && v->name != NodeStepQuantity::kKnockOutVariable)
                {
                    KnownToday::Assigned &a = out[v->name];
                    if (top)
                    {
                        ++a.future_top;
                        a.rhs = n.arguments[1].get();
                        a.event = event;
                    }
                    else
                        ++a.future_other;
                }
                visit_children(n);
            }
        };
    } // namespace knock_out_detail

    /// Whether every knock-out's level is known today (resolve_knock_out_
    /// levels's rules), on the parsed events in date order, the first
    /// `n_historical` on or before the valuation date. When one is not -- a
    /// forward start, `barrier * s0` with s0 fixed on a future date -- the
    /// model cannot condition on it, and ScriptedProduct prices the knock-
    /// outs as their thresholds instead, and says so.
    inline bool knock_out_levels_known_today(const std::vector<Event> &events, std::size_t n_historical)
    {
        using namespace knock_out_detail;
        std::map<std::string, KnownToday::Assigned> assigned;
        AssignedByName collect(assigned);
        for (std::size_t i = n_historical; i < events.size(); ++i)
        {
            collect.event = i;
            for (const ExprTree &statement : events[i].statements)
                if (statement && statement_weight(statement) == nullptr)
                    statement->accept(collect);
        }
        KnownToday check;
        check.assigned = std::move(assigned);
        for (std::size_t i = n_historical; i < events.size(); ++i)
            for (const ExprTree &statement : events[i].statements)
                if (const NodeStepQuantity *w = statement_weight(statement); w != nullptr && !w->arguments.empty())
                {
                    check.event = i;
                    if (check.fold(*w->arguments[0]) < 0)
                        return false;
                }
        return true;
    }

    /// See the file comment. `future`: the events still to simulate, their
    /// variables indexed; `baseline`: the variables after the historical
    /// fixings (empty without any).
    inline void resolve_knock_out_levels(std::vector<Event> &future, const std::vector<double> &baseline,
                                         std::size_t n_vars)
    {
        using namespace knock_out_detail;
        Assignments assignments(n_vars);
        for (std::size_t i = 0; i < future.size(); ++i)
        {
            assignments.event = i;
            for (const ExprTree &statement : future[i].statements)
                if (statement)
                    statement->accept(assignments);
        }
        LevelFolder folder(baseline, assignments.once, assignments.more);
        Resolver resolver(folder);
        for (std::size_t i = 0; i < future.size(); ++i)
        {
            folder.event = i;
            for (ExprTree &statement : future[i].statements)
                if (statement)
                    statement->accept(resolver);
        }
    }

    /// Whether any of these events holds a knock-out (a past date may not).
    inline bool has_knock_out(const std::vector<Event> &events)
    {
        knock_out_detail::Census census;
        for (const Event &event : events)
            for (const ExprTree &statement : event.statements)
                if (statement)
                    statement->accept(census);
        return census.weights > 0;
    }

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_VISITORS_KNOCK_OUTS_HPP
