#ifndef QM_SCRIPTING_VISITORS_SCRIPT_ANALYZER_HPP
#define QM_SCRIPTING_VISITORS_SCRIPT_ANALYZER_HPP

#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace quantModeling::scripting
{

    /**
     * @brief Structural facts about a script that decide which model
     *        dynamics its price actually depends on.
     *
     * A script says nothing about volatility, jumps or correlation -- the
     * model is chosen separately -- so this is the only place a mismatch
     * between the two can be detected before pricing. Every flag is a
     * *structural* fact read off the syntax tree (never a numerical
     * estimate), so it is defensible on its own.
     */
    struct ScriptAnalysis
    {
        /// spot(0..n-1) the script reads: the model needs at least this many
        /// underlyings (filled in by ScriptedProduct, which already tracks it).
        std::size_t n_underlyings = 1;

        /// A max/min/abs/smooth or comparison is applied to a spot-derived
        /// value: the price then depends on the *distribution* of spot at
        /// that date, not only its mean (a linear payoff `spot() - K` does
        /// not), so the smile at the relevant level matters.
        bool nonlinear_in_spot = false;

        /// A comparison of a spot-derived, non-flag value against a level --
        /// the shape of a barrier, a digital or an autocall trigger, the
        /// payoffs most sensitive to skew.
        bool spot_threshold_test = false;

        /// A crisp comparison of a spot-derived value (not a flag): unless
        /// the comparisons are smoothed (fuzzy), the payoff jumps there along
        /// a path, and a pathwise delta -- hence its bump, the second order
        /// of WP 27 §14.10 -- sees none of the jump. Unlike
        /// spot_threshold_test, not set by survivals or lastStepDigital, whose
        /// values are smooth.
        bool spot_comparison = false;

        /// A spot-derived variable is assigned at one event and read at a
        /// later one (a running sum, a knock-in flag, a reference level such
        /// as `k = spot()`): the price depends on the *joint* law of spot
        /// across dates -- the forward smile -- not on each date's marginal
        /// alone.
        bool path_dependent = false;

        /// The script reads survivalAbove / survivalBelow: the model must
        /// compute the bridge over its steps (Black-Scholes or local vol
        /// today, ISimulationModel::monitors_barriers).
        bool barrier_monitoring = false;
        /// The script reads a lastStep* expectation. Every model of the
        /// Price page takes it -- Black-Scholes, local vol, Heston and SLV
        /// by Black's formula over their last step, rough Bergomi and
        /// Hull-White as the payoff itself (issue #363) -- so it does not
        /// steer the model's choice.
        bool last_step = false;

        /// The script reads lastStepDigital: its pathwise delta divides by
        /// the last step's volatility, which a square-root variance that
        /// breaks Feller brings near zero (withhold_last_step_digital_greeks).
        bool last_step_digital = false;

        /// The script has a knockOutAbove / knockOutBelow (#369): its
        /// weight's pathwise derivative divides by the step's volatility,
        /// as lastStepDigital's (withhold_last_step_digital_greeks).
        bool knock_out = false;

        /// The knock-outs are priced as their thresholds because a level is
        /// not known today (a forward start; ScriptedProduct, #369 L2).
        bool knock_outs_on_thresholds = false;

        /// Variable slots of the variables a smoothed (fuzzy) run tests, by
        /// an interpolated discrete comparison, in the condition of an `if`
        /// whose branches -- directly or in a nested `if` -- assign them
        /// (#752, #755, WP 26 § #743): a flag, `if alive = 1 and spot() >= b
        /// then ... alive = 0`, or a counter, `if n < 3 and spot() >= b then
        /// n = n + 1`. Smoothed, a discrete test of such a variable
        /// interpolates between its domain's neighbours
        /// (DomainProcessor::discrete_band) and the `if` blends what its
        /// branches assign with the condition's degree, `and` being a min:
        /// the reset removes min(alive, d) * alive instead of d * alive, the
        /// counter steps by min(degree of n < 3, d) -- a price bias of the
        /// order of the width, not of its square (measured on both, WP 26
        /// § #743 and § #755). Left out: a variable that stays crisp in
        /// fuzzy mode -- every assignment under conditions that never take
        /// an interior degree, such as call() / exercise()
        /// (FuzzyEvaluator::push_condition) -- whose test blends nothing,
        /// and a comparison that is not discrete (a running maximum's
        /// `spot() > best` is smoothed as any spot test). Sorted, without
        /// repeats; the hard price is not affected. The name is kept from
        /// #752, when only flags (variables only ever set to a number) were
        /// reported.
        std::vector<std::size_t> fuzzy_self_referencing_flags;
    };

    namespace detail
    {
        /// Which variables a property reaches: from the seeds, along "is
        /// computed from". One pass over the script builds the graph and one
        /// over the graph answers; repeating the pass over the script until
        /// nothing changes takes as many passes as the longest chain written
        /// in reverse order (`a = b`, `b = c`...), a minute for 13 kB (issue
        /// #967). An `if` is a node of its own: what it assigns reads it, and
        /// it reads its condition and the `if` around it.
        class Reach
        {
          public:
            static constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

            std::size_t add_if(std::size_t around)
            {
                const std::size_t node = 2 * ifs_++ + 1;
                if (around != none)
                    edge(around, node);
                return node;
            }
            static std::size_t variable(std::size_t index) { return 2 * index; }
            void edge(std::size_t from, std::size_t to)
            {
                edges_.emplace_back(from, to);
                size_ = std::max({size_, from + 1, to + 1});
            }
            void seed(std::size_t node)
            {
                seeds_.push_back(node);
                size_ = std::max(size_, node + 1);
            }

            void run()
            {
                std::vector<std::size_t> first(size_ + 1, 0), to(edges_.size());
                for (const auto &e : edges_)
                    ++first[e.first + 1];
                for (std::size_t i = 1; i <= size_; ++i)
                    first[i] += first[i - 1];
                std::vector<std::size_t> next(first.begin(), first.end());
                for (const auto &e : edges_)
                    to[next[e.first]++] = e.second;

                reached_.assign(size_, 0);
                std::vector<std::size_t> stack;
                const auto reach = [&](std::size_t node)
                {
                    if (!reached_[node])
                    {
                        reached_[node] = 1;
                        stack.push_back(node);
                    }
                };
                for (const std::size_t node : seeds_)
                    reach(node);
                while (!stack.empty())
                {
                    const std::size_t node = stack.back();
                    stack.pop_back();
                    for (std::size_t k = first[node]; k < first[node + 1]; ++k)
                        reach(to[k]);
                }
            }
            bool reached(std::size_t node) const { return node < reached_.size() && reached_[node]; }

          private:
            std::vector<std::pair<std::size_t, std::size_t>> edges_;
            std::vector<std::size_t> seeds_;
            std::vector<char> reached_;
            std::size_t ifs_ = 0, size_ = 0;
        };

        struct Analyzer
        {
            static constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

            std::vector<char> tainted;
            std::vector<std::size_t> first_assign;
            Reach spot; ///< spot-derived information
            ScriptAnalysis out;

            void grow(std::size_t idx)
            {
                if (idx >= tainted.size())
                {
                    tainted.resize(idx + 1, 0);
                    first_assign.resize(idx + 1, none);
                }
            }

            // `node` reads what the expression reads.
            void reads(const Node &n, std::size_t node)
            {
                if (dynamic_cast<const NodeSpot *>(&n) || dynamic_cast<const NodeStepQuantity *>(&n) ||
                    dynamic_cast<const NodeFwd *>(&n) || dynamic_cast<const NodeVol *>(&n))
                    return spot.seed(node);
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                    return spot.edge(Reach::variable(v->index), node);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        reads(*c, node);
            }

            // Pass 1: which variables carry spot-derived information. A
            // variable assigned inside an `if` whose condition is
            // spot-derived is tainted even when the assigned value is a
            // constant -- that is exactly how a knock-in flag (`if spot() <
            // 70 then ki = 1`) records the path.
            void taint(const Node &n, std::size_t around, std::size_t event)
            {
                if (dynamic_cast<const NodeCollect *>(&n))
                {
                    taint(*n.arguments[0], around, event);
                }
                else if (dynamic_cast<const NodeAssign *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    if (first_assign[var.index] == none)
                        first_assign[var.index] = event;
                    if (around != none)
                        spot.edge(around, Reach::variable(var.index));
                    reads(*n.arguments[1], Reach::variable(var.index));
                }
                else if (dynamic_cast<const NodeIf *>(&n))
                {
                    const std::size_t self = spot.add_if(around);
                    reads(*n.arguments[0], self);
                    for (std::size_t k = 1; k < n.arguments.size(); ++k)
                        taint(*n.arguments[k], self, event);
                }
            }
            void settle()
            {
                spot.run();
                for (std::size_t v = 0; v < tainted.size(); ++v)
                    tainted[v] = spot.reached(Reach::variable(v));
            }

            // Pass 2: read the flags off every expression. Returns whether
            // the subtree carries spot-derived information, so that a nested
            // max() or min() is read once, not once per level.
            bool inspect(const Node &n, std::size_t event, bool is_assign_target = false)
            {
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                {
                    if (!is_assign_target && v->index < tainted.size() &&
                        tainted[v->index] && first_assign[v->index] != none &&
                        first_assign[v->index] < event)
                        out.path_dependent = true;
                    return v->index < tainted.size() && tainted[v->index];
                }

                // A bridge survival is a barrier on the whole path between two
                // dates: a threshold, path-dependent by construction. A
                // last-step expectation is a vanilla's (or digital's) payoff
                // at that date, smoothed by the model: non-linear in the
                // spot, a threshold for the digital, and computed by the
                // model like the survivals.
                if (const auto *s = dynamic_cast<const NodeStepQuantity *>(&n))
                {
                    // A knock-out (#369) is a barrier at its date that the
                    // model conditions its step on: path-dependent like a
                    // barrier on dates, and taken by Black-Scholes, local
                    // vol, Heston and SLV -- it steers the model as the hard
                    // barrier it replaces does.
                    if (s->kind == StepQuantity::KnockOut)
                    {
                        out.knock_out = out.path_dependent = out.nonlinear_in_spot = true;
                        out.spot_threshold_test = true;
                        return true;
                    }
                    const bool survival = s->kind == StepQuantity::Survival;
                    (survival ? out.barrier_monitoring : out.last_step) = true;
                    out.nonlinear_in_spot = true;
                    if (survival || s->kind == StepQuantity::LastStepDigital)
                        out.spot_threshold_test = true;
                    if (s->kind == StepQuantity::LastStepDigital)
                        out.last_step_digital = true;
                    if (survival)
                        out.path_dependent = true;
                }

                const bool assign = dynamic_cast<const NodeAssign *>(&n) != nullptr;
                bool derived = dynamic_cast<const NodeSpot *>(&n) || dynamic_cast<const NodeFwd *>(&n) ||
                               dynamic_cast<const NodeVol *>(&n);
                for (std::size_t k = 0; k < n.arguments.size(); ++k)
                    if (n.arguments[k])
                        derived = inspect(*n.arguments[k], event, assign && k == 0) || derived;

                if (dynamic_cast<const NodeStepQuantity *>(&n))
                {
                    // A strike the script computes from a fixing (strike *
                    // s0): the payoff reads the path at two dates.
                    out.path_dependent = out.path_dependent || derived;
                    return true;
                }

                const bool nonlinear_op =
                    dynamic_cast<const NodeMax *>(&n) || dynamic_cast<const NodeMin *>(&n) ||
                    dynamic_cast<const NodeAbs *>(&n) || dynamic_cast<const NodeSmooth *>(&n);
                if (nonlinear_op && derived)
                    out.nonlinear_in_spot = true;

                if (const auto *cmp = dynamic_cast<const NodeComparison *>(&n))
                {
                    if (!cmp->alwaysTrue && !cmp->alwaysFalse &&
                        derived)
                    {
                        out.nonlinear_in_spot = true;
                        if (!cmp->discrete)
                            out.spot_threshold_test = out.spot_comparison = true;
                    }
                }
                return derived;
            }
        };
        /// The variables a fuzzy `if` assigns inside its own discrete test
        /// (#752, #755): see ScriptAnalysis::fuzzy_self_referencing_flags.
        struct FuzzyFlagScan
        {
            std::vector<char> blurred; // may hold a value between its domain's
            std::vector<char> found;
            Reach interior; ///< a degree or a value between two of its domain's

            void grow(std::size_t idx)
            {
                if (idx >= blurred.size())
                {
                    blurred.resize(idx + 1, 0);
                    found.resize(idx + 1, 0);
                }
            }

            /// A discrete comparison the fuzzy evaluator interpolates.
            static bool interpolated(const NodeComparison &c)
            {
                return !c.alwaysTrue && !c.alwaysFalse && c.discrete && c.discrete_eps > 0.0;
            }

            // `node` reads the variables of the expression.
            void reads(const Node &n, std::size_t node)
            {
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                    interior.edge(Reach::variable(v->index), node);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        reads(*c, node);
            }

            /// When a condition's degree is not always 0 or 1 in fuzzy mode,
            /// as FuzzyEvaluator computes it: exercise() / call() are crisp
            /// decisions; a folded comparison is a constant; a discrete one
            /// interpolates, so it is crisp only on variables that are; any
            /// other comparison is smoothed (its eps is the run's width).
            void degree(const Node &n, std::size_t node)
            {
                if (dynamic_cast<const NodeExercise *>(&n))
                    return;
                if (const auto *c = dynamic_cast<const NodeComparison *>(&n))
                {
                    if (c->alwaysTrue || c->alwaysFalse)
                        return;
                    if (!c->discrete)
                        interior.seed(node);
                    else if (interpolated(*c))
                        reads(n, node);
                    return;
                }
                for (const ExprTree &c : n.arguments)
                    if (c)
                        degree(*c, node);
            }

            // Over the future events: a variable is blurred once an
            // assignment to it sits under a condition with an interior
            // degree (the `if` blends it) or reads a blurred value.
            void blur(const Node &n, std::size_t around)
            {
                if (dynamic_cast<const NodeAssign *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    if (around != Reach::none)
                        interior.edge(around, Reach::variable(var.index));
                    reads(*n.arguments[1], Reach::variable(var.index));
                    return;
                }
                if (dynamic_cast<const NodeIf *>(&n))
                {
                    const std::size_t self = interior.add_if(around);
                    degree(*n.arguments[0], self);
                    for (std::size_t k = 1; k < n.arguments.size(); ++k)
                        if (n.arguments[k])
                            blur(*n.arguments[k], self);
                    return;
                }
                for (const ExprTree &c : n.arguments)
                    if (c)
                        blur(*c, around);
            }
            void settle()
            {
                interior.run();
                for (std::size_t v = 0; v < blurred.size(); ++v)
                    blurred[v] = interior.reached(Reach::variable(v));
            }

            static void assigned(const Node &n, std::vector<std::size_t> &out)
            {
                if (dynamic_cast<const NodeAssign *>(&n))
                    out.push_back(static_cast<const NodeVar &>(*n.arguments[0]).index);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        assigned(*c, out);
            }

            // The variables read by an interpolated comparison of the
            // condition.
            void tested(const Node &n, std::vector<std::size_t> &out) const
            {
                if (const auto *c = dynamic_cast<const NodeComparison *>(&n))
                {
                    if (interpolated(*c))
                        collect_vars(n, out);
                    return;
                }
                for (const ExprTree &c : n.arguments)
                    if (c)
                        tested(*c, out);
            }

            static void collect_vars(const Node &n, std::vector<std::size_t> &out)
            {
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                    out.push_back(v->index);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        collect_vars(*c, out);
            }

            void detect(const Node &n)
            {
                if (dynamic_cast<const NodeIf *>(&n))
                {
                    std::vector<std::size_t> in_test, written;
                    tested(*n.arguments[0], in_test);
                    std::erase_if(in_test, [&](std::size_t v)
                                  { return v >= found.size() || !blurred[v]; });
                    for (std::size_t k = 1; k < n.arguments.size() && !in_test.empty(); ++k)
                        if (n.arguments[k])
                            assigned(*n.arguments[k], written);
                    std::sort(written.begin(), written.end());
                    for (std::size_t v : in_test)
                        if (
                            std::binary_search(written.begin(), written.end(), v))
                            found[v] = 1;
                }
                for (const ExprTree &c : n.arguments)
                    if (c)
                        detect(*c);
            }
        };
    } // namespace detail

    /// Events must already be in date order (ScriptedProduct sorts them) and
    /// run through VarIndexer, ConstCondProcessor and DomainProcessor, so
    /// variable slots, always-true/false conditions and `discrete` are set.
    ///
    /// The first `n_historical` events are on or before the valuation date:
    /// historical fixings, whose spots are known numbers. They are skipped.
    /// A variable they set is a constant to every future path (a strike
    /// struck on today's close, `s0 = spot()`, makes a European, not a
    /// forward start), and a payoff they hold is a sunk cash flow. Only a
    /// future assignment can carry the path from one date to the next.
    inline ScriptAnalysis analyze_script(const std::vector<Event> &events,
                                         std::size_t n_historical = 0)
    {
        detail::Analyzer a;
        const std::size_t first = std::min(n_historical, events.size());
        for (std::size_t e = first; e < events.size(); ++e)
            for (const ExprTree &s : events[e].statements)
                if (s)
                    a.taint(*s, detail::Reach::none, e);
        a.settle();

        for (std::size_t e = first; e < events.size(); ++e)
            for (const ExprTree &s : events[e].statements)
                if (s)
                    a.inspect(*s, e);

        // A historical event is replayed by the hard evaluator: it sets a
        // variable to a hard value, and its tests blend nothing.
        detail::FuzzyFlagScan f;
        for (std::size_t e = first; e < events.size(); ++e)
            for (const ExprTree &s : events[e].statements)
                if (s)
                    f.blur(*s, detail::Reach::none);
        f.settle();
        for (std::size_t e = first; e < events.size(); ++e)
            for (const ExprTree &s : events[e].statements)
                if (s)
                    f.detect(*s);
        for (std::size_t v = 0; v < f.found.size(); ++v)
            if (f.found[v])
                a.out.fuzzy_self_referencing_flags.push_back(v);
        return a.out;
    }

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_VISITORS_SCRIPT_ANALYZER_HPP
