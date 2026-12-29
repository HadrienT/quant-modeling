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
 *
 * **SLV, on a line** (Preintegration::on_line). The leverage reads the spot:
 * ln S is a function of y, not affine in it, and another y is another path.
 * The program then runs the same draws several times, a pass each, one spot
 * at a time (the draws are regenerated, nothing is stored between passes):
 *
 *  1. the draws' own path, for the hard payoff there; then the path at
 *     y = 0, with its slope d ln S / dy: a first guess of every root, by
 *     its tangent;
 *  2. per root, three times, the path at the guess and a Newton step from it,
 *     kept between the paths already run on either side of the level (ln S
 *     jumps where a path crosses a strike node, and Newton then goes back
 *     and forth);
 *  3. per root, the path there, the only ones differentiated. One more
 *     Newton step gives the root, y* = y - (ln S - ln L) / c with c held:
 *     its derivative is the implicit function theorem's
 *     (engines/mc/line_preintegration.hpp);
 *  4. if the payoff is not constant between the roots, the draws' own path
 *     again, differentiated.
 *
 * Between two roots ln S at the dates the payoff reads is the chord from one
 * root's path to the next's, beyond the last the tangent there: a function f
 * whose integral is the affine case's closed form. The sample is that
 * integral, plus the hard payoff at the draws' own y less f there.
 *
 * The value is unbiased whatever f is: the roots are searched from y = 0, so f
 * does not depend on the draws' y. The derivative misses the density at a root
 * times what the jumps of f and of the payoff differ by there: f is the root's
 * own path at the roots, so that is the Newton steps' error, below the noise of
 * 40,000 paths on SPY. It is not where a level stands within 1 % of the spot
 * and is monitored every week, nor on a leverage far steeper than SPY's
 * (WP 26 § #747). The risks' program only: the price gains nothing from the
 * method under SLV.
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

        // SLV's passes ("on a line", above). A lane is a root: the limit
        // slots in their order, then the plan's thresholds.
        struct LineEvent
        {
            enum class Type
            {
                Drawn,    ///< the draws' own path at a date: its spot, whether `lanes` hold
                DrawnEnd, ///< ... and at its end: their y
                Guess,    ///< the path at y = 0 at a date: `lanes`' first guesses
                GuessEnd, ///< ... and at its end
                Walk,     ///< a root's path at a date: the gap to its level
                WalkEnd,  ///< a Newton step, and the next path
                Root,     ///< the last one: the root and its path's spots
                OwnWalk,  ///< the draws' own path again, at a date
                Own,      ///< the hard payoff there
                Piece
            };
            Type type = Type::Piece;
            std::vector<std::pair<int, bool>> lanes{}; ///< Guess: each level's lane and side
            int lane = -1;                             ///< WalkEnd, Root
            bool above = true, level = false;          ///< Walk: a level, and its side
            int spot = -1;                             ///< the date's, as the index among the kept
            bool operator==(const LineEvent &) const = default;
        };
        /// One run of the steps: the event at each date of the script (-1:
        /// none), the one at its end.
        struct LinePass
        {
            std::vector<int> at_date;
            int end = -1;
            bool differentiated = false;
        };
        bool on_line = false;
        /// The payoff moves between the roots: the last pass.
        bool own_differentiated = false;
        std::vector<LineEvent> line_kinds;
        std::vector<LinePass> passes;
        int n_lanes() const { return n_limits() + static_cast<int>(plan.thresholds.size()); }

        /// Paths a sample may differentiate for its roots: more stays on the CPU.
        static constexpr int kMaxLanes = 8;

        int n_limits() const { return static_cast<int>(limit_above.size()); }
        std::size_t n_dates() const { return script->n_events(); }
        /// Pieces a path can have: one more than its roots.
        int n_pieces() const { return 1 + n_limits() + static_cast<int>(plan.thresholds.size()); }

        // the slots
        static constexpr int kCut = 0; ///< the left end of the next piece
        static int limit(int k) { return 1 + k; }
        int log_spot(int i) const { return 1 + n_limits() + 2 * i; }
        int slope(int i) const { return log_spot(i) + 1; }
        int n_slots() const { return on_line ? line_spot(n_lanes(), 0) : 1 + n_limits() + 2 * n_kept; }

        // the slots on a line; kCut as above
        static constexpr int kOwn = 1;                                       ///< the draws' own y
        static constexpr int kShift = 2;                                     ///< the pass's y less it
        static constexpr int kGap = 3;                                       ///< the pass's largest ln S - ln L, signed by the side
        static constexpr int kGapSlope = 4;                                  ///< d ln S / dy there
        static constexpr int kCutAt = 5;                                     ///< where the path of the piece's left end ran
        int own_alive(int k) const { return 6 + k; }                         ///< the draws' own path is within limit k
        int lane_y(int j) const { return own_alive(n_limits()) + j; }        ///< where root j's path runs
        int lane_cut(int j) const { return lane_y(n_lanes()) + j; }          ///< root j
        int lane_below(int j) const { return lane_cut(n_lanes()) + 2 * j; }  ///< the highest y seen below root j, then the lowest above
        int pass_spot(int i) const { return lane_below(n_lanes()) + 2 * i; } ///< ln S of the kept date i, then its slope
        int own_spot(int i) const { return pass_spot(n_kept) + i; }
        int cut_spot(int i) const { return own_spot(n_kept) + 2 * i; } ///< the left end's, as pass_spot
        int line_spot(int j, int i) const { return cut_spot(n_kept) + 2 * (j * n_kept + i); }
    };

    /**
     * @brief `script` with its payoff integrated by `plan` (SmoothingPlanner's
     *        for the preintegration), or an empty script and `why`. `on_line`:
     *        for SLV.
     */
    Script preintegrated_script(const Script &script, const SmoothingPlan &plan, std::string &why, bool on_line = false);

    /// Why a model has no such program ("": it has).
    std::string preintegration_unsupported(DeviceModel::Kind kind, int n_assets, bool on_line = false);

    /// The model with the steps the pieces run on: after its last step, no
    /// draw and no time passing, one event each. On a line, the passes'
    /// steps before them: `draws` then holds which draws a step takes, plus 1.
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
