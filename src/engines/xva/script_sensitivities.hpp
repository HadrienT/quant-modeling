#ifndef QM_ENGINES_XVA_SCRIPT_SENSITIVITIES_HPP
#define QM_ENGINES_XVA_SCRIPT_SENSITIVITIES_HPP

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/risk/simm.hpp"
#include "quantModeling/scripting/exercise.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace quantModeling
{
    /**
     * @brief What a script's future cash flows owe, path by path, to the
     *        curve and the volatility seen from any earlier date
     *        (blueprint/wp/23-xva.md § #154 S1, scripts): targets whose
     *        regression is a sensitivity, as the flows' is a value.
     *
     * **Curve.** The script reads the curve at its events only, as df(e, T).
     * Move ln P(t, T) by q(T) with the state's draws held: ln df(e, T) moves
     * by q(T) − q(e) and the discounting of a flow paid at e by q(e). One
     * adjoint pass of Π = Σ_j D_j flow_j gives A(e, T) = ∂Π/∂ln df(e, T), so
     * that, seen from t, the bond to M carries
     *
     *   Σ_{j>t} D_j flow_j 1{t_j = M} + Σ_{e>t} Σ_T A(e, T) (1{T = M} − 1{e = M}),
     *
     * over D(t). An event at or before t is fixed: what it read is a number.
     *
     * **Volatility.** Moving σ by a relative ε between two events moves the
     * state x and its variance y at the second, and both carry on to the later
     * ones by the model's linear dynamics; the adjoints of x and y come from
     * the same pass, backward over the events. That gives one sensitivity per
     * interval, taken to expiries as a Bermudan's (bermudan_sensitivities.hpp).
     *
     * **A payoff that jumps.** A pathwise derivative does not see a condition
     * turn. On a path close to one, the script runs again with it turned, and
     * what that changes, times a kernel in place of the density of the gap,
     * weighs the gap's own derivative (scripting/branching_evaluator.hpp). The
     * width of the kernel is a fraction of the gap's dispersion over the
     * paths, or less when its nearest paths are closer: the units of a script
     * do not matter. An exercise decision is held
     * fixed: at an optimal boundary what is given up is worth what is taken.
     */
    class ScriptSensitivityPaths
    {
      public:
        static constexpr std::size_t kVertices = simm::vertices;
        /// By vertex of SIMM, seen from a date: what its bond is worth
        /// (BondExposure), then σ ∂V/∂σ of the options expiring there.
        static constexpr std::size_t kTargets = 2 * kVertices;

        /// @param smoothing half-width of the kernel, in standard deviations
        ///                  of the gap.
        ScriptSensitivityPaths(const std::string &script, const ValuationContext &ctx,
                               const HullWhiteCurveModel &model, const scripting::ExercisePolicy &policy, Real smoothing);

        /**
         * @brief Runs the adjoint pass on every path. Matrices are row by
         *        row, a row per path and a column per event.
         * @param state    of the model at each event.
         * @param weight   1 / numeraire there, up to a constant of the path.
         * @param flows    what the (hard) script pays there.
         * @param terminal the numeraire is the bond to this date.
         * @param regimes  a number per path and event, below the count of
         *                 regimes: what the path has decided by then. Empty:
         *                 nothing known.
         */
        void run(std::size_t paths, std::vector<Real> state, const std::vector<Real> &weight,
                 const std::vector<Real> &flows, Time terminal, std::vector<std::size_t> regimes = {});

        /**
         * @brief The targets seen from date t: kTargets a path.
         * @param state, weight, regime the paths at t.
         */
        std::vector<Real> targets(Time t, const std::vector<Real> &state, const std::vector<Real> &weight,
                                  std::vector<std::size_t> regime = {}) const;

        /// The bytes a path takes: what run() reads and keeps, and targets().
        std::size_t memory_per_path() const;

        /// The time of a vertex, from the date the targets are seen from.
        Time vertex(std::size_t v) const { return table_.vertex_years[v]; }

        void clear();

      private:
        std::string script_;
        ValuationContext ctx_;
        const HullWhiteCurveModel &model_;
        scripting::ExercisePolicy policy_;
        Real smoothing_;
        simm::MarginTable table_;
        TimeLine events_;
        std::vector<SampleDef> defline_;
        /// First of an event's amounts in a path's row, one past the last at
        /// the end: the event's own date, then the maturities it reads.
        std::vector<std::size_t> first_;
        std::vector<Time> maturity_;

        std::size_t paths_ = 0;
        Time terminal_ = 0.0;
        std::vector<Real> state_;
        std::vector<Real> amounts_;
        /// Adjoints of the state and of its variance at each event, the
        /// flows from that event on.
        std::vector<Real> on_state_, on_variance_;
        /// Per event, the sensitivity to the volatility since the one before.
        std::vector<Real> interval_;

        struct Step
        {
            /// x(t) = decay x(s) + drift + noise; `own`: the part of the
            /// drift this interval's volatility makes; `carry`: how y(s)
            /// enters it.
            Real decay, drift, own, carry, variance;
        };
        Step step(Time s, Time t) const;
        /// Σ of the interval's effects on one path: the relative move of the
        /// volatility over it.
        std::vector<Real> effects(const Step &step, std::size_t event, const Real *from, std::size_t stride,
                                  const std::vector<std::size_t> &group) const;
    };
} // namespace quantModeling

#endif // QM_ENGINES_XVA_SCRIPT_SENSITIVITIES_HPP
