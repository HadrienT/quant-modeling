#ifndef QM_SCRIPTING_IR_PREINTEGRATION_HPP
#define QM_SCRIPTING_IR_PREINTEGRATION_HPP

#include "quantModeling/core/smoothing_plan.hpp"
#include "quantModeling/scripting/ir.hpp"
#include "quantModeling/scripting/ir_path.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

/**
 * @file ir_preintegration.hpp
 * @brief The analytic preintegration (engines/mc/preintegration.hpp, issue
 *        #747) as a path program: what the generated kernels run.
 *
 * Given everything a path draws but y = W(T) / sqrt(T), W the spot's own
 * Brownian motion, ln S(t) = A(t) + c(t) y. The payoff is integrated over y
 * between the roots of its levels, in closed form. The CPU's Preintegrator
 * takes the draws' own y out of the path first, which reads the whole path
 * before its first date. Here the path runs once, forward, as any other: with
 * w(t) = sum of z sqrt(dt / T), the draws' y so far,
 *
 *     ln S(t) = X(t) + c(t) (y - w(T)),
 *
 * X the log-spot the draws give, so the root of a level L at date t is
 *
 *     y* = w(T) + (ln L - X(t)) / c(t),
 *
 * and the first of a barrier side's dates to knock out is a running minimum
 * (maximum below) of the second term, known as the path goes. w(T), the same
 * for every root, is added at the end.
 *
 * The program's events:
 *
 *  - one per date of the script: it updates the running limits of the
 *    knock-out sets the date belongs to, and keeps (X, c) of a date whose
 *    spot a payment or a comparison reads;
 *  - then, on steps added after the last date (with_piece_steps), one per
 *    piece between two consecutive roots: it finds the next root to the
 *    right of the previous one, runs the script's active events on the
 *    piece's nodes and adds the piece's integral to the payoff. There are as
 *    many as a path can have pieces; those left over add 0.
 *
 * Everything is a path-level block: the tangent and the adjoint follow from
 * the transformations of ir_ad.hpp, and the CUDA source from ir_cuda.cpp,
 * with no rule and no kernel of their own.
 *
 * Covered: Black-Scholes and Heston on one underlying, payments affine in
 * the spot of one date each between the roots. The payoffs that take
 * quadrature nodes (a power) stay on the CPU.
 */

namespace quantModeling::scripting::ir
{

    /// A script whose payoff is integrated: the original events, and where
    /// their roots and spots are kept. Slots count from PathLayout::integral0().
    struct Preintegration
    {
        /// The original script, its knock-outs and lastStep*() read off the
        /// date's spot.
        std::shared_ptr<const Script> script;
        SmoothingPlan plan;

        /// One date's part in a running limit: slot `into` becomes the
        /// tighter of slot `from` and the root of `level`.
        struct Limit
        {
            int from = 0, into = 0;
            bool above = true;
            double level = 0.0;
        };
        /// A distinct date block: what it writes. The levels are data.
        struct DateKind
        {
            std::vector<Limit> limits; ///< levels zeroed: not part of the kind
            int spot = -1;             ///< its (X, c), as the index among the kept dates
            bool operator==(const DateKind &o) const;
        };
        std::vector<DateKind> kinds;
        std::vector<std::vector<double>> levels; ///< per event: its limits' levels

        std::vector<bool> limit_above; ///< per limit slot: its side
        /// Per knock-out set of the plan: the limit slot of each side (-1: none).
        std::vector<int> set_above, set_below;

        /// The events a piece runs, in date order; per event, its index among
        /// the dates whose spot is kept (-1: it reads no spot), and the
        /// knock-out set that weights it on entry (-1: nothing has).
        std::vector<std::size_t> active;
        std::vector<int> kept, entry_set;
        int n_kept = 0;

        int n_limits() const { return static_cast<int>(limit_above.size()); }
        std::size_t n_dates() const { return script->n_events(); }
        /// Pieces a path can have: one more than its roots.
        int n_pieces() const { return 1 + n_limits() + static_cast<int>(plan.thresholds.size()); }

        // the slots
        static constexpr int kCut = 0; ///< the left end of the next piece
        static int limit(int k) { return 1 + k; }
        int log_spot(int i) const { return 1 + n_limits() + 2 * i; }
        int slope(int i) const { return log_spot(i) + 1; }
        int n_slots() const { return 1 + n_limits() + 2 * n_kept; }
    };

    /**
     * @brief `script` with its payoff integrated by `plan` (SmoothingPlanner's
     *        for the preintegration), or an empty script and `why`.
     */
    Script preintegrated_script(const Script &script, const SmoothingPlan &plan, std::string &why);

    /// Why a model has no such program ("": it has).
    std::string preintegration_unsupported(DeviceModel::Kind kind, int n_assets);

    /// The model with the steps the pieces run on: after its last step, no
    /// draw and no time passing, one event each.
    DeviceModel with_piece_steps(DeviceModel model, const Script &script);

    /// The discount maturities per event of the integrated script: none for
    /// the pieces, which read the original events' (path_data).
    std::vector<std::vector<Time>> with_piece_events(std::vector<std::vector<Time>> discount_mats,
                                                     const Script &script);

    // What path_layout(), path_program() and path_data() call for such a script.
    PathLayout preintegrated_layout(DeviceModel::Kind kind, int n_assets, const Script &script, bool risk, bool curve,
                                    int pillars);
    void preintegrated_blocks(const Script &script, PathProgram &program, bool curve, int pillars);
    PathData preintegrated_data(const PathLayout &layout, const DeviceModel &model, const Script &script,
                                const std::vector<std::vector<Time>> &discount_mats,
                                const std::vector<Real> &baseline);

} // namespace quantModeling::scripting::ir

#endif // QM_SCRIPTING_IR_PREINTEGRATION_HPP
