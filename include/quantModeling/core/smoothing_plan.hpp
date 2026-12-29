#ifndef QM_CORE_SMOOTHING_PLAN_HPP
#define QM_CORE_SMOOTHING_PLAN_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling
{

    /// A level the product compares the spot of asset 0 with at one event:
    /// the payoff may jump or have a corner where the spot crosses it.
    struct SpotThreshold
    {
        std::size_t event = 0;
        Real level = 0.0;

        bool operator==(const SpotThreshold &) const = default;
    };

    /// Knock-out barriers acting together: the payments they weight are lost
    /// as soon as the spot is at or above one of `above`, or at or below one
    /// of `below`. One root a side, whatever the number of dates.
    struct KnockOutSet
    {
        std::vector<SpotThreshold> above, below;
    };

    /**
     * @brief Where a payoff is not smooth, for the numerical smoothing of a
     *        multilevel level (engines/mc/numerical_smoothing.hpp; Bayer, Ben
     *        Hammouda & Tempone, arxiv-2003.05708; issue #748).
     *
     * A product that opts in gives it (ISimulatableProduct::smoothing_plan).
     * Between two consecutive roots of these levels along the path's terminal
     * Brownian direction the payoff is a smooth function of that direction.
     */
    struct SmoothingPlan
    {
        std::vector<SpotThreshold> thresholds;
        /// One set per payment date that a different set of barriers
        /// weights, earliest first: each contains the previous one.
        std::vector<KnockOutSet> knock_outs;
        /// Every payment is weighted by knock_outs.front() at least: the
        /// payoff is 0 where that set has knocked out.
        bool zero_once_knocked_out = false;
        /// The payoff is constant between two roots (digitals, no-touches),
        /// up to the discounting: one quadrature node a piece.
        bool constant_between_roots = false;
        /// Gauss-Legendre nodes a piece otherwise. WP 26 "§ #374 lead 1":
        /// 8 leave 6e-7 of an up-and-out's price, which the smoother's
        /// correction then removes.
        int nodes = 8;

        // What the analytic preintegration reads besides
        // (engines/mc/preintegration.hpp, issue #747).

        /// Between two roots every payment is constant or affine in the spot
        /// of the one event `linear_event`: two evaluations give a piece's
        /// integral exactly.
        bool affine_payments = false;
        std::size_t linear_event = 0;
        /// The events that do more than knock out: where no barrier is hit
        /// the others leave the script's state as it was, and need not run.
        std::vector<std::size_t> active_events;
        /// A knock-out pays a rebate at the date it is hit. `knock_outs` then
        /// has, for each of those dates, the barriers strictly before it too:
        /// the rebate is paid between the two sets' limits. Nothing is paid
        /// after the date of the knock-out.
        bool rebates = false;
        /// With rebates: every payment is constant or affine in the spot of
        /// one of these events, each its own (empty: it is not so).
        std::vector<std::size_t> linear_events;
        /// The script variable that holds the knock-outs' weight (-1: none).
        std::ptrdiff_t weight_variable = -1;
    };

} // namespace quantModeling

#endif // QM_CORE_SMOOTHING_PLAN_HPP
