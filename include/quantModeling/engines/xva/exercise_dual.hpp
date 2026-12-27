#ifndef QM_ENGINES_XVA_EXERCISE_DUAL_HPP
#define QM_ENGINES_XVA_EXERCISE_DUAL_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace quantModeling
{
    class ThreadPool;

    /**
     * @brief The early-exercise rule of a trade valued by regression, as its
     *        two bounds need it: what exercising is worth and whether the
     *        fitted rule does it, on each exercise date, given the state of
     *        that date (FutureValue::exercise_rule()).
     *
     * The rights are numbered in time order. Values are per unit of the
     * trade, at the exercise date (not discounted).
     */
    class ExerciseRule
    {
      public:
        virtual ~ExerciseRule() = default;
        virtual std::size_t rights() const = 0;
        /// The grid date of the k-th right, strictly increasing in k.
        virtual std::size_t right_date(std::size_t k) const = 0;
        /// What exercising the k-th right is worth, negative included.
        virtual Real right_value(std::size_t k, Real state) const = 0;
        /// Whether the fitted rule exercises there, `value` being
        /// right_value(k, state). Never where that is not positive.
        virtual bool rule_exercises(std::size_t k, Real value, Real state) const = 0;
    };

    struct ExerciseDualSettings
    {
        /// Outer paths of the dual estimator (> 0).
        int outer_paths = 2000;
        /// Sub-simulations per exercise date, in antithetic pairs (rounded
        /// up to an even number, >= 2).
        int inner_paths = 500;
        /// Paths of the rule's own value, in antithetic pairs (rounded up to
        /// an even number, >= 2).
        int primal_paths = 200000;
    };

    /// The two bounds of the price today of an early-exercise trade, for one
    /// unit held by the holder of the rights.
    struct ExerciseDualBound
    {
        /// The value of the fitted rule: below the price.
        Real lower = 0.0;
        Real lower_std_error = 0.0;
        /// The duality gap, E[max over the rights of (value - martingale)]
        /// less the rule's value, path by path: >= 0, and 0 for the optimal
        /// rule and exact continuation values.
        Real gap = 0.0;
        Real gap_std_error = 0.0;
        /// lower + gap: above the price (Andersen & Broadie 2004).
        Real upper = 0.0;
        /// The two errors in quadrature: they come from independent paths.
        Real upper_std_error = 0.0;
        int outer_paths = 0;
        int inner_paths = 0;
        int primal_paths = 0;
        /// Sub-simulated paths in all.
        std::uint64_t sub_paths = 0;
    };

    /**
     * @brief Lower and upper bounds of the price under an exercise rule
     *        (Andersen & Broadie 2004; Glasserman 2003 §8.7), on a Gaussian
     *        state with exact transitions: the estimator of
     *        engines/mc/lsm_dual.hpp, whose note has the derivation, for the
     *        rules of the exposure engine instead of a script's.
     *
     * For any martingale M with M_0 = 0 the price is at most
     * E[max_k (H_k - M_k)], H_k the deflated value of exercising right k and
     * 0 for never exercising. M is the one the rule makes:
     *
     *   M_k = L_k + sum_{j<k, the rule exercises at j} (H_j - C_j) - L_0,
     *
     * L_k the rule's value from right k on (H_k where it exercises, the
     * continuation value C_k elsewhere). C_k = E_k[L_{k+1}] is the mean over
     * `inner_paths` sub-simulations started from the outer path's state at
     * right k and run under the rule. Two things are particular to these
     * rules:
     *
     * - A right out of the money (H_k <= 0) that the rule does not exercise
     *   leaves the maximum, and is not sub-simulated: exercising there is
     *   never better than never exercising, so the bound holds without it
     *   (Broadie & Cao 2008).
     * - The control variates are lsm_dual.hpp's Hermite martingales, on the
     *   clock of the state's own Gaussian martingale: the draw of the step
     *   from right j-1 to right j counts for its variance over the squared
     *   decay since today, which is not the calendar time of a Brownian
     *   motion.
     *
     * The noise of C_k biases the gap up, never down: the bound holds for
     * any `inner_paths` and tightens as they grow. Each path has its own
     * draws: same bits on any number of threads.
     *
     * @param pricing the state's transitions on the grid under the pricing
     *        measure, and its deflator scale_i exp(G_i x_i).
     */
    ExerciseDualBound exercise_dual_bound(const ExerciseRule &rule, const xva::StateDynamics &pricing,
                                          std::uint64_t seed, const ExerciseDualSettings &settings = {},
                                          ThreadPool *pool = nullptr);

} // namespace quantModeling

#endif // QM_ENGINES_XVA_EXERCISE_DUAL_HPP
