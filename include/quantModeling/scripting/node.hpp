#ifndef QM_SCRIPTING_NODE_HPP
#define QM_SCRIPTING_NODE_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace quantModeling::scripting
{

    template <bool Const>
    class BasicVisitor;
    using ConstVisitor = BasicVisitor<true>;
    using Visitor = BasicVisitor<false>;

    struct Node;
    /// Sole ownership of an AST subtree — never shared_ptr (ADR-S4): a node has
    /// one parent and a lifetime that ends when the script is discarded.
    using ExprTree = std::unique_ptr<Node>;

    /**
     * @brief Base of every AST node.
     *
     * The hierarchy mirrors Andreasen & Savine's scripting book
     * (blueprint/wp/16-scripting.md §2). It is deliberately **not** templated on
     * a number type (ADR-S3): the tree describes structure, the Evaluator<T>
     * carries the numeric type, so one parse serves both a `double` price and
     * (with WP 17) a `Number` AAD pass.
     *
     * Children live in `arguments`, in evaluation order. Node-specific data is
     * scalar (values, indices, flags) and lives on the concrete type. Copy of a
     * Node copies only that scalar data — never the children; deep copies go
     * through clone().
     */
    struct Node
    {
        std::vector<ExprTree> arguments;

        Node() = default;
        virtual ~Node() = default;

        // A copied Node starts childless; clone() re-attaches deep-copied
        // children. This is what lets concrete nodes keep the implicitly
        // generated copy constructor despite holding a vector<unique_ptr>.
        Node(const Node &) {}
        Node &operator=(const Node &) { return *this; }
        Node(Node &&) = default;
        Node &operator=(Node &&) = default;

        virtual void accept(ConstVisitor &visitor) const = 0;
        virtual void accept(Visitor &visitor) = 0;

        /// Deep copy: same concrete type, same scalar data, cloned children.
        ExprTree clone() const
        {
            ExprTree copy = shallow_copy();
            copy->arguments.reserve(arguments.size());
            for (const ExprTree &child : arguments)
                copy->arguments.push_back(child ? child->clone() : nullptr);
            return copy;
        }

      protected:
        /// Concrete type, scalar data copied, no children.
        virtual ExprTree shallow_copy() const = 0;
    };

    /// CRTP glue: gives every concrete node its accept() and shallow_copy()
    /// without a hand-written override per type. `accept` is defined in
    /// visitor.hpp, once ConstVisitor is a complete type.
    template <class Derived>
    struct NodeT : Node
    {
        void accept(ConstVisitor &visitor) const override;
        void accept(Visitor &visitor) override;

      protected:
        ExprTree shallow_copy() const override
        {
            return std::make_unique<Derived>(static_cast<const Derived &>(*this));
        }
    };

    // ── leaves ────────────────────────────────────────────────────────────────

    struct NodeConst final : NodeT<NodeConst>
    {
        double value = 0.0;
    };

    /// A script variable. `index` is the slot in the evaluator's variable array;
    /// it is filled by the VarIndexer pass (WP 16b) and left at `unindexed`
    /// until then.
    struct NodeVar final : NodeT<NodeVar>
    {
        static constexpr std::size_t unindexed =
            std::numeric_limits<std::size_t>::max();

        std::string name;
        std::size_t index = unindexed;
    };

    /// The spot of one underlying at the current event date: `spot()` (asset
    /// 0, single-asset scripts) or `spot(i)` (asset i, i a non-negative
    /// integer literal -- multi-asset). `index` defaults to 0 so `spot()`
    /// keeps meaning exactly what it always did.
    struct NodeSpot final : NodeT<NodeSpot>
    {
        std::size_t index = 0;
    };

    /// A future discount factor: `df(2026-06-15)` -- the factor from the
    /// current event date to the given calendar date. `date` comes straight
    /// from the parser (a calendar date, not a year fraction -- ADR-S5, same
    /// convention as an event's own date); `maturity` and `slot` are filled
    /// later, once a ValuationContext is available, by the discount-lookup
    /// resolution pass that runs between timeline resolution and
    /// DeflineBuilder (WP 16e) -- `slot` indexes this event's own
    /// SampleDef::discount_mats / Sample::discounts, mirroring how
    /// VarIndexer fills NodeVar::index.
    struct NodeDf final : NodeT<NodeDf>
    {
        static constexpr std::size_t unindexed = NodeVar::unindexed;

        Date date;
        Time maturity = 0.0;
        std::size_t slot = unindexed;
    };

    /// The forward of the underlying for a later date: `fwd(2027-06-15)` --
    /// what the model's law of the spot makes the price, agreed at the
    /// current event date, of the underlying delivered on that date:
    /// S e^((r - q)(T - t)) under a flat rate, S e^(-q (T - t)) / P(t, T)
    /// under stochastic rates. It is how a script sees the dividend yield
    /// (and the rate) without reading them: holding the stock to T is worth
    /// fwd(T) * df(T) today. The forward of spot(0), as spot() is spot(0). `maturity` and `slot` are filled by the
    /// forward-lookup resolution pass (discount_lookup_resolver.hpp): `slot`
    /// indexes this event's own SampleDef::forward_mats / Sample::forwards.
    struct NodeFwd final : NodeT<NodeFwd>
    {
        static constexpr std::size_t unindexed = NodeVar::unindexed;

        Date date;
        Time maturity = 0.0;
        std::size_t slot = unindexed;
    };

    /// The instantaneous volatility of the underlying at the event, `vol()`:
    /// the diffusion coefficient of d ln S of spot(0) on the path's state
    /// (Sample::inst_vol, issue #691, WP 16 §16) -- sigma under Black-Scholes,
    /// sigma_loc(S_t, t) under local vol, sqrt(v_t) under Heston, L(S_t, t)
    /// sqrt(v_t) under SLV. What a continuation value depends on besides the
    /// spot, hence a regressor of exercise(); the build_defline pass asks the
    /// model for it at the dates that read it.
    struct NodeVol final : NodeT<NodeVol>
    {
    };

    /// The year fraction between two dates, `yf(2027-01-15, 2027-07-15)`, by
    /// the script's day count (the ValuationContext's): a constant once
    /// resolved, filled into `value` by the discount-lookup resolution pass.
    /// The accrual of a coupon, and the denominator of fwdRate().
    struct NodeYf final : NodeT<NodeYf>
    {
        Date from;
        Date to;
        double value = 0.0;
        bool resolved = false;
    };

    /// `survivalAbove(L)` / `survivalBelow(L)`, optionally `(L, i)` for asset
    /// i: the probability that the spot stayed above (below) the level L
    /// between the previous event date (the valuation date for the first
    /// event) and the current one, conditional on the simulated path -- the
    /// product of the Brownian-bridge survival probabilities over the
    /// model's own steps (WP 26 P2). The model computes it, because only the
    /// model knows its steps and its volatility on each; the node only reads
    /// it. `level` is a literal, like df()'s date, so that the barrier can be
    /// handed to the model before the simulation. `slot` indexes the event's
    /// own SampleDef::monitors / Sample::monitored, filled by
    /// StepMonitorResolver like NodeDf::slot.
    struct NodeStepQuantity final : NodeT<NodeStepQuantity>
    {
        static constexpr std::size_t unindexed = NodeVar::unindexed;

        double level = 0.0;
        std::size_t asset = 0;
        bool above = true;
        /// `Survival`, or one of `lastStepCall(K)` / `lastStepPut(K)` /
        /// `lastStepDigital(K)` (WP 27 §8 rung 1), K in `level`: the
        /// expectation of the payoff over the model's last step into this
        /// date, given the path before it. Same route as the survivals: the
        /// model computes it into the same slots.
        StepQuantity kind = StepQuantity::Survival;
        std::size_t slot = unindexed;
        /// A last-step expectation whose strike the script computes
        /// (`lastStepDigital(strike * s0)`, issue #363): the strike is
        /// `arguments[0]`, evaluated at the date, `level` is unused, and the
        /// model fills two slots -- the step's forward in `slot`, its
        /// log-variance in `var_slot` -- from which the payoff applies
        /// Black's formula (models/equity/last_step_black.hpp). A literal
        /// strike keeps the model's own expectation, in `slot` alone.
        std::size_t var_slot = unindexed;
        std::ptrdiff_t level_ref = -1;     ///< KnockOut: the event of the fixing the level multiplies, -1: none
        std::ptrdiff_t level_ref_var = -1; ///< KnockOut: the variable that holds that fixing

        /// knockOutAbove(L) / knockOutBelow(L) (issue #369) parse to
        /// `#knockout = #knockout * <this node>`, kind KnockOut, `above` the
        /// side that knocks out. The weight variable starts at 1 and
        /// multiplies every payment from the first knock-out's date on
        /// (scripting/visitors/knock_outs.hpp). The level is an expression in
        /// `arguments[0]` until ScriptedProduct resolves it to a number --
        /// it must be known today -- and moves it to `level`; or, issue #370
        /// L2, to a number times a fixing still to come (`autocall * s0`,
        /// s0 = spot() once on an earlier future date): then `level` is the
        /// factor, `level_ref` the fixing's event and `level_ref_var` its
        /// variable. A rebate,
        /// knockOutAbove(L, R), is `arguments[1]` until prepare_knock_outs
        /// turns it into a payment (issue #370).
        static constexpr const char *kKnockOutVariable = "#knockout";
        /// knockOutAbove(L, R) (issue #370): the weight before the date's
        /// knock-out, so that the rebate R is paid on what it removes.
        static constexpr const char *kKnockOutBeforeVariable = "#knockout_before";

        bool computed_strike() const { return !arguments.empty() && kind != StepQuantity::KnockOut; }

        /// The function's name in the language.
        const char *function() const
        {
            switch (kind)
            {
                case StepQuantity::LastStepCall:
                    return "lastStepCall";
                case StepQuantity::LastStepPut:
                    return "lastStepPut";
                case StepQuantity::LastStepDigital:
                    return "lastStepDigital";
                case StepQuantity::KnockOut:
                    return above ? "knockOutAbove" : "knockOutBelow";
                default:
                    return above ? "survivalAbove" : "survivalBelow";
            }
        }
    };

    // ── arithmetic ────────────────────────────────────────────────────────────

    struct NodeAdd final : NodeT<NodeAdd>
    {
    };
    struct NodeSub final : NodeT<NodeSub>
    {
    };
    struct NodeMult final : NodeT<NodeMult>
    {
    };
    struct NodeDiv final : NodeT<NodeDiv>
    {
    };
    struct NodePow final : NodeT<NodePow>
    {
    };
    struct NodeUplus final : NodeT<NodeUplus>
    {
    };
    struct NodeUminus final : NodeT<NodeUminus>
    {
    };

    // ── functions ─────────────────────────────────────────────────────────────

    struct NodeMin final : NodeT<NodeMin>
    {
    };
    struct NodeMax final : NodeT<NodeMax>
    {
    };
    struct NodeLog final : NodeT<NodeLog>
    {
    };
    struct NodeExp final : NodeT<NodeExp>
    {
    };
    struct NodeSqrt final : NodeT<NodeSqrt>
    {
    };
    struct NodeAbs final : NodeT<NodeAbs>
    {
    };
    /// Explicit smoothing request from the script: `smooth(x, halfwidth)`.
    struct NodeSmooth final : NodeT<NodeSmooth>
    {
    };

    // ── booleans ──────────────────────────────────────────────────────────────

    /// Base of the six comparison nodes. The flags are populated by the
    /// DomainProcessor / ConstCondProcessor passes (WP 16c) and unused in 16a.
    struct NodeComparison : Node
    {
        double eps = 0.0;      ///< smoothing half-width (DomainProcessor)
        bool discrete = false; ///< operand takes only isolated values
        /// A discrete condition in fuzzy mode (DomainProcessor): the linear
        /// interpolation between the two values of its domain on either side
        /// of the boundary -- a ramp of half-width discrete_eps centred on
        /// discrete_shift (x - discrete_shift against 0), exactly 0 and 1 on
        /// those values. A flag a fuzzy `if` blended to 0.97 then holds to
        /// degree 0.97 instead of not at all. 0: hard.
        double discrete_eps = 0.0;
        double discrete_shift = 0.0;
        bool alwaysTrue = false;  ///< condition folds to true
        bool alwaysFalse = false; ///< condition folds to false
    };

    /// CRTP glue for comparison nodes: same as NodeT but rooted at
    /// NodeComparison so the shared flags survive a copy.
    template <class Derived>
    struct ComparisonT : NodeComparison
    {
        void accept(ConstVisitor &visitor) const override;
        void accept(Visitor &visitor) override;

      protected:
        ExprTree shallow_copy() const override
        {
            return std::make_unique<Derived>(static_cast<const Derived &>(*this));
        }
    };

    struct NodeEqual final : ComparisonT<NodeEqual>
    {
    };
    struct NodeNotEqual final : ComparisonT<NodeNotEqual>
    {
    };
    struct NodeSuperior final : ComparisonT<NodeSuperior>
    {
    };
    struct NodeSupEqual final : ComparisonT<NodeSupEqual>
    {
    };
    struct NodeInferior final : ComparisonT<NodeInferior>
    {
    };
    struct NodeInfEqual final : ComparisonT<NodeInfEqual>
    {
    };

    /// `exercise(r1, ..., rn)` / `call(r1, ..., rn)`: a condition, true on
    /// the path and event where the right is exercised (LSMC, blueprint/wp/
    /// 16-scripting.md §14). `arguments` are the regressors of the exercise
    /// decision (none: every spot of the event). `issuer` is set for call():
    /// the issuer exercises against the holder, minimising the holder's value.
    struct NodeExercise final : NodeT<NodeExercise>
    {
        bool issuer = false;
    };

    /// `controlPays expr`: a cash flow of the script's control payoff, whose
    /// expectation the caller knows in closed form (WP 26 P2) -- the
    /// geometric Asian of an arithmetic one, the vanilla of a barrier. It
    /// accumulates expr / numeraire, like `pays`, into a hidden variable;
    /// the engine regresses the price on it. arguments[0] is that variable
    /// (a NodeVar named kControlVariable, which no script can spell: `#`
    /// starts a comment), arguments[1] the amount -- NodeAssign's layout, so
    /// that the variable passes (VarIndexer, IfProcessor, the fuzzy ifs'
    /// blends) treat it as the assignment it is.
    struct NodeControlPays final : NodeT<NodeControlPays>
    {
        static constexpr const char *kControlVariable = "#control";
    };

    struct NodeAnd final : NodeT<NodeAnd>
    {
    };
    struct NodeOr final : NodeT<NodeOr>
    {
    };
    struct NodeNot final : NodeT<NodeNot>
    {
    };

    // ── statements ────────────────────────────────────────────────────────────

    /// `name = expr`. arguments[0] is the NodeVar, arguments[1] the expression.
    struct NodeAssign final : NodeT<NodeAssign>
    {
    };

    /// `pays expr`. arguments[0] is the amount; the evaluator deflates it by the
    /// numeraire of the current event date.
    struct NodePays final : NodeT<NodePays>
    {
    };

    /// `if cond then <stmts> [else <stmts>] endIf`.
    ///
    /// arguments[0] is the condition; arguments[1 .. firstElse) are the `then`
    /// statements; arguments[firstElse .. end) are the `else` statements.
    /// firstElse == arguments.size() when there is no `else`. `affectedVars` (the
    /// variable slots written by either branch) is filled by the IfProcessor
    /// pass (WP 16b) and empty in 16a.
    struct NodeIf final : NodeT<NodeIf>
    {
        std::size_t firstElse = 0;
        std::vector<std::size_t> affectedVars;
    };

    // ── root ──────────────────────────────────────────────────────────────────

    /// Top of a single parsed statement (Savine's "collect" node). arguments[0]
    /// is the statement (NodeAssign / NodePays / NodeIf). One per entry of
    /// Event::statements.
    struct NodeCollect final : NodeT<NodeCollect>
    {
    };

} // namespace quantModeling::scripting

// The CRTP accept() bodies need a complete ConstVisitor. visitor.hpp includes
// this header back; the include guards make the cycle safe, and pulling it in
// here means a plain `#include "scripting/node.hpp"` is enough to construct and
// visit nodes.
#include "quantModeling/scripting/visitor.hpp"

#endif // QM_SCRIPTING_NODE_HPP
