#ifndef QM_ENGINES_XVA_FUTURE_VALUE_HPP
#define QM_ENGINES_XVA_FUTURE_VALUE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include <cstddef>
#include <memory>
#include <vector>

namespace quantModeling
{
    namespace xva
    {
        struct ExposureProgram;
    }
    class ExerciseRule; // engines/xva/exercise_dual.hpp

    /**
     * @brief Independent paths of the model state on which the trades valued
     *        by regression are fitted before the main simulation (American
     *        Monte-Carlo, blueprint/wp/23-xva.md §13.4, lot X4).
     *
     * They are drawn under the pricing measure whatever the measure of the
     * main simulation: a regression estimates a price, E[future flows |
     * state], and a price is an expectation under the pricing measure. Only
     * the *ratio* of two deflators of a path is meaningful: the value at
     * t_i of a flow X paid at t_j is E[X deflator(j) / deflator(i) | t_i].
     *
     * Matrices are stored row by row: element (path p, date i) is at
     * `p * dates() + i`.
     */
    struct PilotPaths
    {
        std::size_t paths = 0;
        /// The exposure grid, t_1 < ... < t_n.
        std::vector<Time> times;
        /// The model state at each date.
        std::vector<Real> state;
        /// 1 / numeraire, up to a constant: P(0, T*) / P(t_i, T*) under the
        /// T*-forward measure.
        std::vector<Real> deflator;

        // What the pathwise differentials of the pilot are computed from
        // (engines/xva/pilot_targets.hpp, blueprint/wp/25-ml.md §3.4). Both
        // are empty when the simulation that drew the paths does not give
        // them, and one number per date otherwise: a Gaussian state moves
        // linearly, and the deflator is log-linear in it.
        /// ∂state(t_i) / ∂state(t_{i-1}) with the path's draws held fixed;
        /// the first one is from the starting state.
        std::vector<Real> state_decay;
        /// ∂ ln deflator(t_i) / ∂state(t_i).
        std::vector<Real> deflator_slope;

        /// Per date, the states a fit may take its paths from; empty: all of
        /// them (PilotCoverage::PerDate). Leaving paths out by their state at
        /// the date changes no expectation given that state.
        std::vector<Real> fit_from, fit_to;

        /// Whether path p is in the sample of date i's regressions.
        bool fits(std::size_t p, std::size_t i) const
        {
            if (fit_from.empty())
                return true;
            const Real x = state_row(p)[i];
            return x >= fit_from[i] && x <= fit_to[i];
        }

        std::size_t dates() const { return times.size(); }
        bool has_sensitivities() const
        {
            return !times.empty() && state_decay.size() == times.size() &&
                   deflator_slope.size() == times.size();
        }
        const Real *state_row(std::size_t p) const { return state.data() + p * dates(); }
        const Real *deflator_row(std::size_t p) const { return deflator.data() + p * dates(); }
    };

    /// Per date of the exposure grid, the model states the scenarios reach.
    struct StateRange
    {
        std::vector<Real> from, to;
        bool operator==(const StateRange &) const = default;
    };

    /// A dependence of a value on today's curve seen from a date t: the
    /// value moves by `amount` times the relative move of P(t, maturity).
    /// For a cash flow c paid at T it is c P(t, T): its present value.
    struct BondExposure
    {
        Time maturity;
        Real amount;
    };

    /// One partial derivative of a cash flow: with respect to the state at
    /// grid date `date`.
    struct StateDerivative
    {
        std::size_t date;
        Real value;
    };

    /// A dependence on an implied volatility: vega times that volatility
    /// (σ ∂V/∂σ, the quantity SIMM works with), for an option expiring at
    /// `expiry`.
    struct VolExposure
    {
        Time expiry;
        Real vega_times_vol;
    };

    /**
     * @brief The "future value" of one trade: what it is worth at each date
     *        of the exposure grid on one simulated path
     *        (blueprint/wp/23-xva.md §13.2, lot X1).
     *
     * This is the seam that keeps the exposure engine free of any product:
     * the engine simulates the model state and asks each trade for its value;
     * it never learns what the trade is. One implementation exists per
     * (instrument, model) pair — closed form when there is one (ADR-X1),
     * regression otherwise (lot X4).
     *
     * `state` is the path of the model state on the grid: state[j] is the
     * state at grid[j], valid for j <= i when the method is called for date
     * i. Earlier dates are needed because a trade can be path-dependent in
     * the plainest way: a floating coupon is fixed before it is paid, a
     * swaption has been exercised or not.
     *
     * After bind() — and fit(), for a trade valued by regression — value()
     * and cashflow() are const and touch no shared state: they are called
     * from several threads at once.
     */
    class FutureValue
    {
      public:
        virtual ~FutureValue() = default;

        /// Dates the grid has to contain: fixings, payments, exercise.
        /// Missing a payment date means missing the jump of the exposure
        /// around it (blueprint §3.3).
        virtual std::vector<Time> event_times() const = 0;

        /// Last date at which the trade can still pay.
        virtual Time maturity() const = 0;

        /// Value today, in closed form (a script's is a Monte-Carlo price).
        virtual Real value_today() const = 0;

        /// Monte-Carlo standard error of value_today(); 0 when it is not
        /// simulated (#154 A6).
        virtual Real value_today_error() const { return 0.0; }

        /// Called once by the engine, before any path, with the final grid
        /// (t_1 < ... < t_n; today, t = 0, is not on it).
        /// @throws InvalidInput if one of event_times() is not on the grid.
        virtual void bind(const std::vector<Time> &grid) = 0;

        /// Value at grid[i] of the cash flows **strictly after** grid[i]:
        /// what would have to be replaced if the counterparty defaulted just
        /// after the payment of that date.
        virtual Real value(std::size_t i, const Real *state) const = 0;

        /// Cash flow at grid[i]: > 0 received by the bank, < 0 paid.
        virtual Real cashflow(std::size_t i, const Real *state) const = 0;

        /**
         * @brief The partial derivatives of cashflow(i, state) with respect
         *        to the state at each date it reads (dates <= i), appended to
         *        `out`: what the pathwise differentials of the pilot are
         *        built from (engines/xva/pilot_targets.hpp).
         *
         * The regime is held fixed: an exercise decision is not
         * differentiated. At an optimal exercise the value given up and the
         * value taken are equal, so the term left out has no expectation.
         *
         * @return false, leaving `out` untouched, when the trade cannot give
         *         them (the default).
         */
        virtual bool cashflow_gradient(std::size_t /*i*/, const Real * /*state*/,
                                       std::vector<StateDerivative> & /*out*/) const
        {
            return false;
        }

        // ── A whole path at once ────────────────────────────────────────

        /// What one thread needs to value paths one after the other, for a
        /// trade whose evaluation is sequential and keeps state (a script
        /// replays its events in order).
        struct Workspace
        {
            virtual ~Workspace() = default;
        };

        /// One per worker thread; nullptr for a trade that needs none.
        virtual std::unique_ptr<Workspace> make_workspace() const { return nullptr; }

        /**
         * @brief The values and cash flows of one path at every grid date:
         *        what the engine calls. The default asks value() and
         *        cashflow() date by date.
         * @param values    grid-size output.
         * @param cashflows grid-size output, or nullptr when not wanted.
         * @param workspace this thread's make_workspace(), or nullptr.
         */
        virtual void evaluate_path(const Real *state, std::size_t dates, Real *values,
                                   Real *cashflows, Workspace * /*workspace*/) const
        {
            for (std::size_t i = 0; i < dates; ++i)
                values[i] = value(i, state);
            if (cashflows != nullptr)
                for (std::size_t i = 0; i < dates; ++i)
                    cashflows[i] = cashflow(i, state);
        }

        /// The cash flows of one path alone, for a caller that replays many
        /// of them (engines/xva/regression_certificate.hpp). `scratch`: grid-size,
        /// overwritten. The default is evaluate_path().
        virtual void path_cashflows(const Real *state, std::size_t dates, Real *cashflows, Real *scratch,
                                    Workspace *workspace) const
        {
            evaluate_path(state, dates, scratch, cashflows, workspace);
        }

        // ── On a device (lot X7) ────────────────────────────────────────

        /**
         * @brief Appends the trade to `program`, in the flat terms a GPU
         *        evaluates (engines/xva/exposure_program.hpp). Called after
         *        bind(), for one unit of the trade.
         *
         * The default says the trade has no such form: a value replayed by
         * a script stays on the CPU.
         *
         * @return false, leaving the program untouched, when the trade cannot
         *         be written that way.
         */
        virtual bool compile(xva::ExposureProgram & /*program*/) const { return false; }

        /// Whether compile() can be asked for, once fit() has run for a
        /// trade that needs a pilot: known before the pilot is drawn.
        virtual bool has_program() const { return !needs_pilot(); }

        // ── Sensitivities (lot X5b) ─────────────────────────────────────

        /**
         * @brief What the value at grid[i] is sensitive to, on this path:
         *        its exposures to the zero-coupon bonds of the curve at that
         *        date and to implied volatilities — the inputs of an initial
         *        margin computed from sensitivities (risk/simm.hpp).
         *
         * Appends to both vectors. The default says the trade cannot give
         * them: a value estimated by regression is a function of the model's
         * state, not of each point of the curve.
         *
         * @return false when the sensitivities are not available.
         */
        virtual bool sensitivities(std::size_t /*i*/, const Real * /*state*/,
                                   std::vector<BondExposure> & /*bonds*/,
                                   std::vector<VolExposure> & /*vols*/) const
        {
            return false;
        }

        /// The same today.
        virtual bool sensitivities_today(std::vector<BondExposure> & /*bonds*/,
                                         std::vector<VolExposure> & /*vols*/) const
        {
            return false;
        }

        /// Called by the engine before fit(): whether the sensitivities will
        /// be asked for. A trade that regresses them needs the pilot for it.
        virtual void request_sensitivities(bool /*wanted*/) {}

        /**
         * @brief Called by the engine once the trade can be valued (after
         *        bind(), tabulate() and fit()) and before sensitivities() on
         *        any path: a trade that reads them off tables builds them
         *        here. Called again, it keeps those that still hold.
         */
        virtual void prepare_sensitivities() {}

        /// What the path's sensitivities depend on beyond the date and the
        /// state, worked out once per path for sensitivities_in(): the right
        /// a Bermudan exercised.
        virtual std::size_t path_regime(const Real * /*state*/, std::size_t /*dates*/) const { return 0; }

        /// sensitivities(), given path_regime() of the whole path.
        virtual bool sensitivities_in(std::size_t /*path_regime*/, std::size_t i, const Real *state,
                                      std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols) const
        {
            return sensitivities(i, state, bonds, vols);
        }

        /// What the engine calls, on the path evaluate_path() has just run
        /// with this workspace: a trade that replays a path keeps there what
        /// it has decided.
        virtual bool sensitivities_on_path(const Workspace * /*workspace*/, std::size_t path_regime, std::size_t i,
                                           const Real *state, std::vector<BondExposure> &bonds,
                                           std::vector<VolExposure> &vols) const
        {
            return sensitivities_in(path_regime, i, state, bonds, vols);
        }

        /// Whether a kernel can compute the sensitivities from compile()'s
        /// program (engines/xva/simm_program.hpp).
        virtual bool has_sensitivity_program() const { return has_program(); }

        // ── Supervisory delta (#154 B5) ─────────────────────────────────

        /// True when the trade is an option whose SA-CCR supervisory delta
        /// reads an underlying price P (CRE52.40): underlying_price() then
        /// gives P on the path.
        virtual bool has_underlying_price() const { return false; }

        /**
         * @brief The underlying price P of the option at grid[i] on this
         *        path, for one unit: the forward swap rate of the swap a
         *        European swaption exercises into. Called after bind(), only
         *        when has_underlying_price().
         */
        virtual Real underlying_price(std::size_t /*i*/, const Real * /*state*/) const { return 0.0; }

        /// P today; the same quantity as sa_ccr::OptionTerms::underlying_price.
        virtual Real underlying_price_today() const { return 0.0; }

        // ── Valuation on nodes (#946) ─────────────────────────────────

        /// True when value() is read off a table of the state that
        /// tabulate() must build first.
        virtual bool needs_range() const { return false; }

        /// Called by the engine after bind() and before fit() or any path,
        /// when needs_range(): the states to cover, date by date. Called
        /// again without a bind() when another run on the same grid goes
        /// elsewhere.
        virtual void tabulate(const StateRange & /*range*/) {}

        /// Whether value() is a formula of the state, with nothing to
        /// estimate or tabulate: what the pathwise sensitivities need.
        bool closed_form() const { return !needs_pilot() && !needs_range(); }

        // ── Valuation by regression (lot X4) ────────────────────────────

        /// True when value() is a regression that fit() must estimate first.
        virtual bool needs_pilot() const { return false; }

        /// Called by the engine after bind() and before any path of the main
        /// simulation, when needs_pilot(). Called again without a bind() when
        /// another run on the same grid draws another pilot (the historical
        /// scenarios after the pricing ones): it replaces the earlier fit.
        virtual void fit(const PilotPaths & /*pilot*/) {}

        /**
         * @brief The most memory, in bytes, fit() holds at once on a pilot of
         *        `paths` paths on the bound grid, the pilot's own two
         *        matrices apart (#154 A7). Called after bind().
         *
         * A script keeps every path's flows by date and its variables after
         * each event: several times the pilot for a long script, which the
         * engine adds to the pilot before it draws it
         * (ExposureSimulationSettings::memory_limit_bytes).
         */
        virtual std::size_t fit_memory(std::size_t /*paths*/) const { return 0; }

        /// The rule by which the trade's holder exercises, once fit() has
        /// run: what the bounds of its price are computed from
        /// (HullWhiteExposureEngine::exercise_bounds). nullptr for a trade
        /// without one, or not fitted.
        virtual const ExerciseRule *exercise_rule() const { return nullptr; }

        /// Most regressors one date can have.
        static constexpr std::size_t kMaxRegressors = quantModeling::kMaxRegressors;

        /**
         * @brief What the value at grid[i] depends on, beyond the trade's
         *        terms: a discrete regime and continuous regressors. A
         *        regression of the trade's future cash flows on the
         *        regressors, regime by regime, estimates value().
         *
         * The regime is what a polynomial cannot follow: a swaption that was
         * exercised is a swap, one that was not is nothing. The regressors
         * are what the value is a smooth function of: the state today, and
         * whatever was fixed earlier and is still to be paid.
         *
         * Defaults: one regime, and the state at grid[i] — a trade whose
         * value is a function of today's state alone.
         */
        virtual std::size_t regime(std::size_t /*i*/, const Real * /*state*/) const { return 0; }

        /// Writes the regressors at grid[i] to `out` (room for
        /// kMaxRegressors) and returns how many.
        virtual std::size_t regressors(std::size_t i, const Real *state, Real *out) const
        {
            out[0] = state[i];
            return 1;
        }
    };

} // namespace quantModeling

#endif // QM_ENGINES_XVA_FUTURE_VALUE_HPP
