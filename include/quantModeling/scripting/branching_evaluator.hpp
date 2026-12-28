#ifndef QM_SCRIPTING_BRANCHING_EVALUATOR_HPP
#define QM_SCRIPTING_BRANCHING_EVALUATOR_HPP

#include "quantModeling/scripting/evaluator.hpp"
#include "quantModeling/scripting/node.hpp"

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace quantModeling::scripting
{

    /**
     * @brief The hard evaluator, which also says where the path's payoff
     *        could jump: every comparison of numbers it met, with how far it
     *        was from turning, and the same path again with one of them
     *        turned.
     *
     * The derivative of E[f 1{x > 0} + g 1{x <= 0}] has a term the pathwise
     * derivative misses, E[δ(x) x' (f − g)], f and g being all the path goes
     * on to pay on either side. A kernel in place of δ and a second run with
     * the comparison turned give it (engines/xva/script_sensitivities.hpp).
     * Unlike the FuzzyEvaluator, no value is ever between the two branches: a
     * flag set by a condition is the 0 or 1 it is for the rest of the path.
     *
     * A discrete comparison (a flag's) never turns by itself: it follows the
     * condition that set the flag. Nor does == between numbers.
     */
    template <class T = Real>
    class BranchingEvaluator final : public Evaluator<T>
    {
      public:
        static constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

        struct Condition
        {
            const NodeComparison *node;
            std::size_t event;
            /// lhs − rhs.
            T gap;
            /// Whether it held, and whether it holds for a gap above zero.
            bool held, above;
        };

        /**
         * On the next paths, turns every comparison of `event` that is
         * `distance` from turning, to `tolerance`: one threshold written
         * several times (x > k here, k >= x there) is crossed once, also where
         * a comparison is only met on the other side.
         */
        void turn(std::size_t event, double distance, double tolerance)
        {
            turned_event_ = event;
            distance_ = distance;
            tolerance_ = tolerance;
        }
        void turn_nothing() { turned_event_ = kNone; }
        /// The comparisons of the path run last, in order.
        const std::vector<Condition> &met() const { return met_; }

        void initialize() override
        {
            Evaluator<T>::initialize();
            met_.clear();
        }

        void visit(const NodeSuperior &n) override
        {
            compare(n, true, [](double x)
                    { return x > 0.0; });
        }
        void visit(const NodeSupEqual &n) override
        {
            compare(n, true, [](double x)
                    { return x >= 0.0; });
        }
        void visit(const NodeInferior &n) override
        {
            compare(n, false, [](double x)
                    { return x < 0.0; });
        }
        void visit(const NodeInfEqual &n) override
        {
            compare(n, false, [](double x)
                    { return x <= 0.0; });
        }

      private:
        template <class P>
        void compare(const NodeComparison &n, bool above, P holds)
        {
            n.arguments[0]->accept(*this);
            n.arguments[1]->accept(*this);
            const T rhs = this->pop();
            const T lhs = this->pop();
            const T gap = lhs - rhs;
            bool held = holds(static_cast<double>(gap));
            if (!n.discrete && !n.alwaysTrue && !n.alwaysFalse)
            {
                if (this->event_index_ == turned_event_ &&
                    std::abs(std::abs(static_cast<double>(gap)) - distance_) <= tolerance_)
                    held = !held;
                met_.push_back({&n, this->event_index_, gap, held, above});
            }
            this->push(held ? T(1) : T(0));
        }

        std::vector<Condition> met_;
        std::size_t turned_event_ = kNone;
        double distance_ = 0.0, tolerance_ = 0.0;
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_BRANCHING_EVALUATOR_HPP
