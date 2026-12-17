#ifndef QM_SCRIPTING_VISITORS_SCRIPT_ANALYZER_HPP
#define QM_SCRIPTING_VISITORS_SCRIPT_ANALYZER_HPP

#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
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

        /// Variable slots of the flags a smoothed (fuzzy) run tests in the
        /// condition of an `if` whose branches -- directly or in a nested
        /// `if` -- assign them (#752, WP 26 § #743): `if alive = 1 and
        /// spot() >= b then ... alive = 0`. A flag is a variable only ever
        /// set to a number; smoothed, a discrete test of it interpolates to
        /// its value (DomainProcessor::discrete_band) and the `if` blends
        /// what its branches assign with the condition's degree, `and` being
        /// a min: the reset removes min(alive, d) * alive instead of
        /// d * alive, a price bias of the order of the width, not of its
        /// square. Left out: a flag that stays crisp in fuzzy mode -- every
        /// assignment under conditions that never take an interior degree,
        /// such as call() / exercise() (FuzzyEvaluator::push_condition) --
        /// whose test blends nothing. Sorted, without repeats; the hard
        /// price is not affected.
        std::vector<std::size_t> fuzzy_self_referencing_flags;
    };

    namespace detail
    {
        inline bool is_spot_derived(const Node &n, const std::vector<char> &tainted)
        {
            if (dynamic_cast<const NodeSpot *>(&n) || dynamic_cast<const NodeStepQuantity *>(&n) ||
                dynamic_cast<const NodeFwd *>(&n))
                return true;
            if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                return v->index < tainted.size() && tainted[v->index];
            for (const ExprTree &c : n.arguments)
                if (c && is_spot_derived(*c, tainted))
                    return true;
            return false;
        }

        struct Analyzer
        {
            static constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

            std::vector<char> tainted;
            std::vector<std::size_t> first_assign;
            bool changed = false;
            ScriptAnalysis out;

            void grow(std::size_t idx)
            {
                if (idx >= tainted.size())
                {
                    tainted.resize(idx + 1, 0);
                    first_assign.resize(idx + 1, none);
                }
            }

            // Pass 1 (to a fixpoint): which variables carry spot-derived
            // information. A variable assigned inside an `if` whose
            // condition is spot-derived is tainted even when the assigned
            // value is a constant -- that is exactly how a knock-in flag
            // (`if spot() < 70 then ki = 1`) records the path.
            void taint(const Node &n, bool control, std::size_t event)
            {
                if (dynamic_cast<const NodeCollect *>(&n))
                {
                    taint(*n.arguments[0], control, event);
                }
                else if (dynamic_cast<const NodeAssign *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    if (first_assign[var.index] == none)
                        first_assign[var.index] = event;
                    if (!tainted[var.index] &&
                        (control || is_spot_derived(*n.arguments[1], tainted)))
                    {
                        tainted[var.index] = 1;
                        changed = true;
                    }
                }
                else if (dynamic_cast<const NodeIf *>(&n))
                {
                    const bool ct =
                        control || is_spot_derived(*n.arguments[0], tainted);
                    for (std::size_t k = 1; k < n.arguments.size(); ++k)
                        taint(*n.arguments[k], ct, event);
                }
            }

            // Pass 2: read the flags off every expression.
            void inspect(const Node &n, std::size_t event, bool is_assign_target = false)
            {
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                {
                    if (!is_assign_target && v->index < tainted.size() &&
                        tainted[v->index] && first_assign[v->index] != none &&
                        first_assign[v->index] < event)
                        out.path_dependent = true;
                    return;
                }

                const bool nonlinear_op =
                    dynamic_cast<const NodeMax *>(&n) || dynamic_cast<const NodeMin *>(&n) ||
                    dynamic_cast<const NodeAbs *>(&n) || dynamic_cast<const NodeSmooth *>(&n);
                if (nonlinear_op && is_spot_derived(n, tainted))
                    out.nonlinear_in_spot = true;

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
                        return;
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
                    // A strike the script computes from a fixing (strike * s0):
                    // the payoff reads the path at two dates.
                    if (s->computed_strike() && is_spot_derived(*s->arguments[0], tainted))
                        out.path_dependent = true;
                }

                if (const auto *cmp = dynamic_cast<const NodeComparison *>(&n))
                {
                    if (!cmp->alwaysTrue && !cmp->alwaysFalse &&
                        is_spot_derived(n, tainted))
                    {
                        out.nonlinear_in_spot = true;
                        if (!cmp->discrete)
                            out.spot_threshold_test = out.spot_comparison = true;
                    }
                }

                const bool assign = dynamic_cast<const NodeAssign *>(&n) != nullptr;
                for (std::size_t k = 0; k < n.arguments.size(); ++k)
                    if (n.arguments[k])
                        inspect(*n.arguments[k], event, assign && k == 0);
            }
        };
        /// The flags a fuzzy `if` resets inside its own test (#752): see
        /// ScriptAnalysis::fuzzy_self_referencing_flags.
        struct FuzzyFlagScan
        {
            std::vector<char> not_flag; // assigned something else than a number
            std::vector<char> blurred;  // may hold a value between its domain's
            std::vector<char> found;
            bool changed = false;

            void grow(std::size_t idx)
            {
                if (idx >= not_flag.size())
                {
                    not_flag.resize(idx + 1, 0);
                    blurred.resize(idx + 1, 0);
                    found.resize(idx + 1, 0);
                }
            }

            static bool is_number(const Node &n)
            {
                if (dynamic_cast<const NodeConst *>(&n))
                    return true;
                if (dynamic_cast<const NodeUminus *>(&n) || dynamic_cast<const NodeUplus *>(&n))
                    return n.arguments[0] && is_number(*n.arguments[0]);
                return false;
            }

            static bool interpolated(const NodeComparison &c)
            {
                return !c.alwaysTrue && !c.alwaysFalse && c.discrete && c.discrete_eps > 0.0;
            }

            // Which variables are only ever set to a number (every event,
            // the historical ones too: a flag is a flag on every path).
            void flags(const Node &n)
            {
                if (dynamic_cast<const NodeAssign *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    if (!is_number(*n.arguments[1]))
                        not_flag[var.index] = 1;
                    return;
                }
                if (dynamic_cast<const NodeControlPays *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    not_flag[var.index] = 1;
                    return;
                }
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                    grow(v->index);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        flags(*c);
            }

            bool reads_blurred(const Node &n) const
            {
                if (const auto *v = dynamic_cast<const NodeVar *>(&n))
                    return v->index < blurred.size() && blurred[v->index];
                for (const ExprTree &c : n.arguments)
                    if (c && reads_blurred(*c))
                        return true;
                return false;
            }

            /// The condition's degree is always 0 or 1 in fuzzy mode, as
            /// FuzzyEvaluator computes it: exercise() / call() are crisp
            /// decisions; a folded comparison is a constant; a discrete one
            /// interpolates, so it is crisp only on variables that are; any
            /// other comparison is smoothed (its eps is the run's width).
            bool crisp(const Node &n) const
            {
                if (dynamic_cast<const NodeExercise *>(&n))
                    return true;
                if (const auto *c = dynamic_cast<const NodeComparison *>(&n))
                {
                    if (c->alwaysTrue || c->alwaysFalse)
                        return true;
                    if (!c->discrete)
                        return false;
                    return !interpolated(*c) || !reads_blurred(n);
                }
                for (const ExprTree &c : n.arguments)
                    if (c && !crisp(*c))
                        return false;
                return true;
            }

            // To a fixpoint over the future events: a variable is blurred
            // once an assignment to it sits under a condition with an
            // interior degree (the `if` blends it) or reads a blurred value.
            void blur(const Node &n, bool under_interior)
            {
                if (dynamic_cast<const NodeAssign *>(&n))
                {
                    const auto &var = static_cast<const NodeVar &>(*n.arguments[0]);
                    grow(var.index);
                    if (!blurred[var.index] && (under_interior || reads_blurred(*n.arguments[1])))
                    {
                        blurred[var.index] = 1;
                        changed = true;
                    }
                    return;
                }
                if (dynamic_cast<const NodeIf *>(&n))
                {
                    const bool interior = under_interior || !crisp(*n.arguments[0]);
                    for (std::size_t k = 1; k < n.arguments.size(); ++k)
                        if (n.arguments[k])
                            blur(*n.arguments[k], interior);
                    return;
                }
                for (const ExprTree &c : n.arguments)
                    if (c)
                        blur(*c, under_interior);
            }

            static void assigned(const Node &n, std::vector<std::size_t> &out)
            {
                if (dynamic_cast<const NodeAssign *>(&n))
                    out.push_back(static_cast<const NodeVar &>(*n.arguments[0]).index);
                for (const ExprTree &c : n.arguments)
                    if (c)
                        assigned(*c, out);
            }

            // The flags read by an interpolated comparison of the condition.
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
                    for (std::size_t k = 1; k < n.arguments.size(); ++k)
                        if (n.arguments[k])
                            assigned(*n.arguments[k], written);
                    for (std::size_t v : in_test)
                        if (v < found.size() && !not_flag[v] && blurred[v] &&
                            std::find(written.begin(), written.end(), v) != written.end())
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
        do
        {
            a.changed = false;
            for (std::size_t e = first; e < events.size(); ++e)
                for (const ExprTree &s : events[e].statements)
                    if (s)
                        a.taint(*s, false, e);
        } while (a.changed);

        for (std::size_t e = first; e < events.size(); ++e)
            for (const ExprTree &s : events[e].statements)
                if (s)
                    a.inspect(*s, e);

        // A historical event is replayed by the hard evaluator: it can set a
        // flag to nothing but one of its numbers, and its tests blend nothing.
        detail::FuzzyFlagScan f;
        for (const Event &event : events)
            for (const ExprTree &s : event.statements)
                if (s)
                    f.flags(*s);
        do
        {
            f.changed = false;
            for (std::size_t e = first; e < events.size(); ++e)
                for (const ExprTree &s : events[e].statements)
                    if (s)
                        f.blur(*s, false);
        } while (f.changed);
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
