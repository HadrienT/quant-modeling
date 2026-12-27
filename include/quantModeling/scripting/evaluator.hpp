#ifndef QM_SCRIPTING_EVALUATOR_HPP
#define QM_SCRIPTING_EVALUATOR_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/last_step_black.hpp"
#include "quantModeling/scripting/exercise.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/visitor.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace quantModeling::scripting
{

    /**
     * @brief Hard (crisp) evaluator of a scripted product on one path
     *        (blueprint/wp/16-scripting.md §5.1).
     *
     * A ConstVisitor with an explicit value stack: expression nodes push, the
     * three statement nodes act. Variables live in `variables_` (sized by the
     * VarIndexer) and persist across the events of a path; `pays` accumulates
     * `amount / numeraire(event)` into `payoff_`, so the result is already
     * deflated, as ISimulatableProduct::payoffs() requires.
     *
     * Templated on the number type: T = Real prices, and (with WP 17) an AAD
     * `Number` differentiates the very same tree. All maths goes through
     * unqualified calls after `using std::…` so ADL picks the AAD overloads
     * when T = Number (ADR-A/§5.5). Control flow is not differentiated — a hard
     * `if` picks a branch; the derivable version is FuzzyEvaluator (WP 16c),
     * which subclasses this.
     *
     * Not thread-safe: one Evaluator per thread, the AST shared const (§5.4).
     */
    template <class T = Real>
    class Evaluator : public ConstVisitor
    {
      public:
        void set_variable_count(std::size_t n) { variables_.assign(n, T(0)); }

        /// Every future path starts from this state instead of all-zero --
        /// the result of replaying the script's historical (pre-valuation)
        /// events once at construction (WP 16e). Unset by default, meaning
        /// "start from zero" exactly as before. Values, not T: under AAD a
        /// stored Number is a node of the tape it was recorded on, which a
        /// run rewinds and hands to the model's parameters -- each path
        /// makes its own constants from these (issue #422).
        void set_baseline(std::vector<double> baseline)
        {
            baseline_ = std::move(baseline);
            has_baseline_ = true;
        }

        /// Historical replay runs once, not per path, and a sunk cash flow
        /// from before the valuation date must not enter today's price --
        /// only the variable state it leaves behind should. Suppresses
        /// NodePays's accumulation into payoff_ without disturbing the stack
        /// discipline (the amount is still popped, just discarded).
        void set_suppress_payoff(bool suppress) { suppress_payoff_ = suppress; }
        /// The replay of fixings already taken (WP 36): a step quantity on a
        /// past date is read off its fixing, not off a model. A knock-out
        /// keeps the path (1) or kills it (0) as its threshold does; a
        /// last-step payoff is the payoff at the fixing. A survival between
        /// two past fixings stays refused: the path between them is not known.
        void set_historical(bool historical) { historical_ = historical; }
        /// What the suppressed `pays` added up to since initialize(): the
        /// cash flows of the historical events (deflated by their sample's
        /// numeraire, 1 in the replay: undiscounted).
        const T &suppressed_payoff() const { return suppressed_; }

        /// The exercise() / call() a path reached before exercising: their
        /// events and, row after row, their regressors (LSMC pilot, see
        /// ExerciseMode). Flat, so a pilot path that reuses the log
        /// allocates nothing once it has grown (#716).
        struct ExerciseLog
        {
            std::vector<std::size_t> events;
            /// Row k is regressors[k * width, (k + 1) * width).
            std::vector<double> regressors;
            std::size_t width = 0;

            std::size_t size() const { return events.size(); }
            bool empty() const { return events.empty(); }
            const double *row(std::size_t k) const { return regressors.data() + k * width; }
            void clear()
            {
                events.clear();
                regressors.clear();
                width = 0;
            }
            void add(std::size_t event, const double *r, std::size_t n)
            {
                if (events.empty())
                    width = n;
                else if (n != width)
                    throw InvalidInput("exercise(): the number of regressors changed between two dates");
                events.push_back(event);
                regressors.insert(regressors.end(), r, r + n);
            }
        };

        /// How exercise() / call() decides (blueprint/wp/16-scripting.md §14):
        /// Refuse -- no rule yet, evaluating one is an error (a price without
        /// a fitted exercise rule would be silently wrong); Never / AtEvent --
        /// the pilot's branches (never exercise; exercise at `event` if the
        /// path reaches it); Policy -- the fitted regressions.
        enum class ExerciseMode
        {
            Refuse,
            Never,
            AtEvent,
            Policy
        };

        void set_exercise_never() { exercise_mode_ = ExerciseMode::Never; }
        void set_exercise_at(std::size_t event)
        {
            exercise_mode_ = ExerciseMode::AtEvent;
            exercise_event_ = event;
        }
        void set_exercise_policy(const ExercisePolicy *policy)
        {
            exercise_mode_ = policy ? ExerciseMode::Policy : ExerciseMode::Refuse;
            policy_ = policy;
        }
        /// Where the observations of the next path go (nullptr: nowhere).
        void record_exercises(ExerciseLog *out) { observations_ = out; }

        /// The variables and the payoff so far: what a path's run carries
        /// from one event to the next (the LSMC pilot restarts branches here).
        struct State
        {
            std::vector<T> variables;
            T payoff;
        };
        State state() const { return {variables_, payoff_}; }
        /// Whether the right was exercised on the path run so far.
        bool exercised() const { return exercised_; }
        /// Resume from `s`, at an event boundary, with the right unexercised.
        void restore(const State &s)
        {
            variables_ = s.variables;
            payoff_ = s.payoff;
            stack_.clear();
            exercised_ = false;
            last_exercise_event_ = static_cast<std::size_t>(-1);
        }

        /// Reset for a new path. Call once, then run every event in order.
        virtual void initialize()
        {
            exercised_ = false;
            last_exercise_event_ = static_cast<std::size_t>(-1);
            if (has_baseline_)
            {
                variables_.resize(baseline_.size());
                for (std::size_t v = 0; v < baseline_.size(); ++v)
                    variables_[v] = T(baseline_[v]);
            }
            else
                std::fill(variables_.begin(), variables_.end(), T(0));
            payoff_ = T(0);
            suppressed_ = T(0);
            stack_.clear();
        }

        void set_event(const Scenario<T> &scenario, std::size_t event_index)
        {
            scenario_ = &scenario;
            event_index_ = event_index;
        }

        void run(const Node &statement) { statement.accept(*this); }

        const T &payoff() const { return payoff_; }
        const std::vector<T> &variables() const { return variables_; }

        // ── leaves ──────────────────────────────────────────────────────────
        void visit(const NodeConst &n) override { push(T(n.value)); }
        void visit(const NodeVar &n) override { push(variables_[n.index]); }
        void visit(const NodeSpot &n) override
        {
            const std::vector<T> &spots = (*scenario_)[event_index_].spots;
            if (n.index >= spots.size())
                throw InvalidInput(
                    "spot(" + std::to_string(n.index) +
                    "): the model only carries " + std::to_string(spots.size()) +
                    " underlying(s) -- ScriptedProduct::n_underlyings() reports "
                    "what the script actually needs");
            push(spots[n.index]);
        }
        void visit(const NodeDf &n) override
        {
            const std::vector<T> &discounts = (*scenario_)[event_index_].discounts;
            if (n.slot >= discounts.size())
                throw InvalidInput(
                    "df(" + n.date.to_iso() +
                    "): not resolved against this event's own discount "
                    "lookups -- DiscountLookupResolver must run before this "
                    "product is priced");
            push(discounts[n.slot]);
        }
        void visit(const NodeFwd &n) override
        {
            const std::vector<T> &forwards = (*scenario_)[event_index_].forwards;
            if (n.slot >= forwards.size())
                throw InvalidInput("fwd(" + n.date.to_iso() +
                                   "): the model did not fill this event's forwards -- ForwardLookupResolver must "
                                   "run, and the model must fill forwards");
            push(forwards[n.slot]);
        }
        void visit(const NodeVol &) override
        {
            const T &vol = (*scenario_)[event_index_].inst_vol;
            if (!(to_double(vol) >= 0.0)) // NaN: Sample::allocate's mark
                throw InvalidInput("vol(): the model gives no instantaneous volatility");
            push(vol);
        }
        void visit(const NodeYf &n) override
        {
            if (!n.resolved)
                throw InvalidInput("yf(" + n.from.to_iso() + ", " + n.to.to_iso() +
                                   "): not resolved -- DiscountLookupResolver must run first");
            push(T(n.value));
        }
        void visit(const NodeStepQuantity &n) override
        {
            if (historical_)
            {
                on_fixing(n);
                return;
            }
            const std::vector<T> &survivals = (*scenario_)[event_index_].monitored;
            if (n.computed_strike()) // the step's forward and variance, the script's strike (issue #363)
            {
                n.arguments[0]->accept(*this);
                const T strike = pop();
                if (n.slot >= survivals.size() || n.var_slot >= survivals.size())
                    throw InvalidInput(std::string(n.function()) +
                                       "(): the model did not fill this event's last-step forward and variance");
                push(mc::last_step_black(n.kind, survivals[n.slot], survivals[n.var_slot], strike));
                return;
            }
            if (n.slot >= survivals.size())
                throw InvalidInput(std::string(n.above ? "survivalAbove" : "survivalBelow") +
                                   "(): the model did not fill this event's survival probabilities -- "
                                   "StepMonitorResolver must run before this product is priced, and the "
                                   "model must support barrier monitoring");
            push(survivals[n.slot]);
        }

        // ── arithmetic ──────────────────────────────────────────────────────
        void visit(const NodeAdd &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { return a + b; });
        }
        void visit(const NodeSub &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { return a - b; });
        }
        void visit(const NodeMult &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { return a * b; });
        }
        void visit(const NodeDiv &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { return a / b; });
        }
        void visit(const NodePow &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { using std::pow; return pow(a, b); });
        }
        void visit(const NodeUplus &n) override
        {
            unary(n, [](const T &a)
                  { return a; });
        }
        void visit(const NodeUminus &n) override
        {
            unary(n, [](const T &a)
                  { return -a; });
        }

        // ── functions ───────────────────────────────────────────────────────
        void visit(const NodeMin &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { using std::min; return min(a, b); });
        }
        void visit(const NodeMax &n) override
        {
            binary(n, [](const T &a, const T &b)
                   { using std::max; return max(a, b); });
        }
        void visit(const NodeLog &n) override
        {
            unary(n, [](const T &a)
                  { using std::log; return log(a); });
        }
        void visit(const NodeExp &n) override
        {
            unary(n, [](const T &a)
                  { using std::exp; return exp(a); });
        }
        void visit(const NodeSqrt &n) override
        {
            unary(n, [](const T &a)
                  { using std::sqrt; return sqrt(a); });
        }
        void visit(const NodeAbs &n) override
        {
            unary(n, [](const T &a)
                  { using std::fabs; return fabs(a); });
        }
        void visit(const NodeSmooth &n) override
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T h = pop();
            const T x = pop();
            const double hd = static_cast<double>(h);
            if (hd <= 0.0)
            {
                push(static_cast<double>(x) > 0.0 ? T(1) : T(0));
                return;
            }
            T ramp = (x + h) / (h + h); // (x + h) / (2h)
            const double r = static_cast<double>(ramp);
            if (r <= 0.0)
                push(T(0));
            else if (r >= 1.0)
                push(T(1));
            else
                push(std::move(ramp));
        }

        // ── comparisons and connectives → 1 / 0 ────────────────────────────
        void visit(const NodeEqual &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a == b; });
        }
        void visit(const NodeNotEqual &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a != b; });
        }
        void visit(const NodeSuperior &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a > b; });
        }
        void visit(const NodeSupEqual &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a >= b; });
        }
        void visit(const NodeInferior &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a < b; });
        }
        void visit(const NodeInfEqual &n) override
        {
            compare(n, [](const T &a, const T &b)
                    { return a <= b; });
        }
        void visit(const NodeAnd &n) override
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T b = pop();
            const T a = pop();
            push(truthy(a) && truthy(b) ? T(1) : T(0));
        }
        void visit(const NodeOr &n) override
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T b = pop();
            const T a = pop();
            push(truthy(a) || truthy(b) ? T(1) : T(0));
        }
        void visit(const NodeNot &n) override
        {
            n.arguments[0]->accept(*this);
            push(truthy(pop()) ? T(0) : T(1));
        }
        void visit(const NodeExercise &n) override { push_condition(exercise(n)); }

        // ── statements ──────────────────────────────────────────────────────
        void visit(const NodeAssign &n) override
        {
            n.arguments[1]->accept(*this);
            const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
            variables_[var.index] = pop();
        }
        void visit(const NodePays &n) override
        {
            n.arguments[0]->accept(*this);
            const T value = pop();
            if (!suppress_payoff_)
                payoff_ += value / (*scenario_)[event_index_].numeraire;
            else
                suppressed_ += value / (*scenario_)[event_index_].numeraire;
        }
        void visit(const NodeControlPays &n) override
        {
            n.arguments[1]->accept(*this);
            const T value = pop();
            const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
            if (!suppress_payoff_)
                variables_[var.index] = variables_[var.index] + value / (*scenario_)[event_index_].numeraire;
        }
        void visit(const NodeIf &n) override
        {
            const auto *cond =
                dynamic_cast<const NodeComparison *>(n.arguments[0].get());
            bool take_then;
            if (cond && cond->alwaysTrue)
                take_then = true;
            else if (cond && cond->alwaysFalse)
                take_then = false;
            else
            {
                n.arguments[0]->accept(*this);
                take_then = truthy(pop());
            }

            const std::size_t begin = take_then ? 1 : n.firstElse;
            const std::size_t end = take_then ? n.firstElse : n.arguments.size();
            for (std::size_t k = begin; k < end; ++k)
                n.arguments[k]->accept(*this);
        }
        void visit(const NodeCollect &n) override
        {
            n.arguments[0]->accept(*this);
        }

      protected:
        /// A condition's value: 1 / 0 on the value stack here, a degree in
        /// the FuzzyEvaluator.
        virtual void push_condition(bool b) { push(b ? T(1) : T(0)); }

        /// The decision of one exercise() / call(). A right is exercised once:
        /// after that, every exercise() on the path is false.
        bool exercise(const NodeExercise &n)
        {
            // The regressors go to a buffer the evaluator keeps, so a call
            // allocates nothing once it has grown (#716). The arguments are
            // evaluated onto the value stack first and read off it after,
            // the same values in the same order: an argument's evaluation
            // never sees the buffer half filled.
            std::vector<double> &regressors = regressors_;
            if (n.arguments.empty())
            {
                regressors.clear();
                for (const T &s : (*scenario_)[event_index_].spots)
                    regressors.push_back(static_cast<double>(s));
            }
            else
            {
                for (const ExprTree &arg : n.arguments)
                    arg->accept(*this);
                const std::size_t k = n.arguments.size();
                regressors.clear();
                for (std::size_t i = stack_.size() - k; i < stack_.size(); ++i)
                    regressors.push_back(static_cast<double>(stack_[i]));
                stack_.erase(stack_.end() - static_cast<std::ptrdiff_t>(k), stack_.end());
            }
            if (last_exercise_event_ == event_index_)
                throw InvalidInput("exercise() / call() is reached twice in one event: one decision per date");
            last_exercise_event_ = event_index_;
            if (exercised_)
                return false;
            if (observations_)
                observations_->add(event_index_, regressors.data(), regressors.size());
            bool now = false;
            switch (exercise_mode_)
            {
                case ExerciseMode::Refuse:
                    throw InvalidInput("exercise() / call(): the exercise rule has not been fitted -- price "
                                       "the script through fit_exercise_policy (engines/mc/lsm.hpp)");
                case ExerciseMode::Never:
                    break;
                case ExerciseMode::AtEvent:
                    now = event_index_ == exercise_event_;
                    break;
                case ExerciseMode::Policy:
                    now = policy_->decide(event_index_, regressors);
                    break;
            }
            exercised_ = now;
            return now;
        }

        void push(T value) { stack_.push_back(std::move(value)); }
        T pop()
        {
            T value = std::move(stack_.back());
            stack_.pop_back();
            return value;
        }

        template <class F>
        void binary(const Node &n, F f)
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T b = pop();
            const T a = pop();
            push(f(a, b));
        }
        template <class F>
        void unary(const Node &n, F f)
        {
            n.arguments[0]->accept(*this);
            const T a = pop();
            push(f(a));
        }
        template <class P>
        void compare(const Node &n, P p)
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T b = pop();
            const T a = pop();
            push(p(a, b) ? T(1) : T(0));
        }
        static bool truthy(const T &v) { return static_cast<double>(v) != 0.0; }

        std::vector<T> variables_;
        std::vector<T> stack_;
        const Scenario<T> *scenario_ = nullptr;
        std::size_t event_index_ = 0;
        T payoff_{};
        std::vector<double> baseline_;
        bool has_baseline_ = false;
        bool suppress_payoff_ = false;
        bool historical_ = false;
        T suppressed_ = T(0);

        /// A step quantity of a historical event, on its fixing (set_historical).
        void on_fixing(const NodeStepQuantity &n)
        {
            const std::vector<T> &spots = (*scenario_)[event_index_].spots;
            if (n.asset >= spots.size())
                throw InvalidInput(std::string(n.function()) + "(): no fixing of underlying " +
                                   std::to_string(n.asset));
            const T s = spots[n.asset];
            T level = T(n.level);
            if (!n.arguments.empty())
            {
                n.arguments[0]->accept(*this);
                level = pop();
            }
            switch (n.kind)
            {
                case StepQuantity::KnockOut: // knocked out at or beyond the level
                    push((n.above ? s >= level : s <= level) ? T(0) : T(1));
                    return;
                case StepQuantity::LastStepCall:
                    push(s > level ? T(s - level) : T(0));
                    return;
                case StepQuantity::LastStepPut:
                    push(level > s ? T(level - s) : T(0));
                    return;
                case StepQuantity::LastStepDigital:
                    push(s > level ? T(1) : T(0));
                    return;
                default:
                    throw InvalidInput(std::string(n.function()) +
                                       "() on a past date: the path between past fixings is not known; script the "
                                       "barrier on the fixings instead");
            }
        }

        ExerciseMode exercise_mode_ = ExerciseMode::Refuse;
        std::size_t exercise_event_ = 0;
        const ExercisePolicy *policy_ = nullptr;
        ExerciseLog *observations_ = nullptr;
        std::vector<double> regressors_; ///< exercise()'s buffer (#716)
        bool exercised_ = false;
        std::size_t last_exercise_event_ = static_cast<std::size_t>(-1);
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_EVALUATOR_HPP
