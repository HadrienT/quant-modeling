#ifndef QM_RISK_INITIAL_MARGIN_HPP
#define QM_RISK_INITIAL_MARGIN_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/initial_margin_path.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace quantModeling
{

    /**
     * @file initial_margin.hpp
     * @brief Dynamic initial margin (DIM): the initial margin of a netting
     *        set on every path at every future date, by regression
     *        (blueprint/wp/23-xva.md §5.6, §10, lot X5).
     *
     * Initial margin covers, at a confidence level, the move of the netting
     * set's value over the margin period of risk (MPoR): what variation
     * margin, called on the value before the default, leaves uncovered.
     * Today it is a number; MVA and the exposure under initial margin need
     * it **in every scenario**.
     *
     * The method is the regression of Anfuso, Aziz, Giltinan & Loukopoulos
     * (2017): on the simulated paths, the move of the value over
     * (t, t + MPoR] is regressed on the value at t, which estimates its
     * conditional mean μ(t, V) -- the drift, all of the move once a swap's
     * last coupon is fixed -- and the squared residual is regressed on the
     * value too, which estimates the conditional variance σ²(t, V); the move
     * is taken as Gaussian around its drift, and one amount covers both
     * sides (lot X5 follow-up, B1/B2 of blueprint/wp/23-xva.md §20):
     *
     *   IM(t) = |μ(t, V(t))| + Φ⁻¹(confidence) × σ(t, V(t)).
     *
     * The side the drift points to is exceeded at 1 - confidence, the other
     * less often.
     *
     * This is a model of the margin, not the margin rule itself (ISDA SIMM
     * works from sensitivities): `im_today` anchors it, scaling the whole
     * profile so that it starts from the amount actually computed today.
     *
     * Like collateral, it is a post-processing of the cube (ADR-X2): it
     * depends on neither product nor model. The regression's own amount is
     * one figure for both parties: it bounds the move on either side. A
     * margin rule need not be: SIMM's curvature depends on the sign of the
     * sensitivities (simm::TwoSidedMargin), so the profile takes one anchor
     * for the margin **received** and one for the margin **posted** (#824).
     *
     * Who needs which (Gregory, The xVA Challenge; the margin received
     * covers our exposure, the margin posted the counterparty's):
     *   received  EE and PFE, hence CVA (wrong-way risk included) and the
     *             trades' shares of it; the EAD (NICA), hence KVA;
     *   posted    ENE, hence DVA; MVA, the cost of funding what is posted.
     * FCA, FBA and ColVA read neither: the margin is segregated.
     */

    /// Whose margin an amount is.
    enum class MarginSide
    {
        Received, ///< posted by the counterparty: covers our exposure
        Posted    ///< posted by us: covers the counterparty's exposure to us
    };

    struct DimSettings
    {
        /// One-sided confidence level of the margin; 99 % is the rule for
        /// non-cleared derivatives.
        Real confidence = 0.99;
        /// The regressions of the move and of the squared residual on the
        /// value: one quadratic each by default. Neither has a kink to
        /// follow, and buckets would only add noise.
        RegressionSettings regression{2, 1};
        /// The initial margin actually computed today (a SIMM amount, for
        /// instance): the profile is scaled to start from it. Unset: the
        /// model's own figure.
        std::optional<Real> im_today;
        /// The same for the margin posted, when it is not the one received.
        /// Unset: `im_today` for both. Needs a positive `im_today`.
        std::optional<Real> im_today_posted;
    };

    /// The initial margin of one netting set on the paths of a cube, one way:
    /// received or posted.
    struct InitialMargin
    {
        /// The dates of the collateralised cube: those whose lagged date
        /// t - MPoR is on the grid (collateral_reporting_dates).
        std::vector<Time> times;
        std::size_t paths = 0;
        /// The margin in place today.
        Real today = 0.0;
        /// The factor applied to the model to match DimSettings::im_today.
        Real scaling = 1.0;
        /// margin[p * times.size() + r]: the margin in place at times[r] on
        /// path p — set at times[r] - MPoR, when the last margin call was
        /// honoured.
        std::vector<Real> margin;
        /// E[IM(t)], under the t-forward measure like the exposure profiles.
        std::vector<Real> expected;
        /// E[D(t) IM(t)]: what MVA integrates.
        std::vector<Real> discounted_expected;
        /// Monte-Carlo standard error of `expected`, date by date: that of
        /// the mean of D(t) IM(t) over the paths, divided by P(0, t)
        /// (item P1 of blueprint/wp/23-xva.md §20). For a regression margin
        /// it holds the regression's own noise too (DynamicInitialMargin::
        /// margin, #154 P1); for SIMM on every path there is none.
        std::vector<Real> expected_error;
        /**
         * @brief influence[p * times.size() + r]: what path p adds, through
         *        the fitted coefficients, to the estimate of E[D(t_r) IM(t_r)]
         *        (#154 P1).
         *
         * Filled when the margin was evaluated on the very paths the
         * regression was fitted on (MarginPaths::Fitted), empty otherwise.
         * D(t_r) IM(t_r) + influence is the estimator's linearisation path
         * by path (the delta method, Glasserman 2003 §4.1.4 eq. 4.26): its
         * mean is `discounted_expected`, its dispersion the estimator's
         * error with the regression's noise -- what an adjustment summing
         * the margin over the dates (the MVA) takes its error from.
         */
        std::vector<Real> influence;
    };

    /// Whether the paths a regression margin is evaluated on are those it was
    /// fitted on.
    enum class MarginPaths
    {
        /// Paths drawn apart from the fit (a pilot on another stream, fresh
        /// paths for a backtest): the fit's noise is independent of theirs
        /// and adds to it.
        Independent,
        /// The fitting paths themselves (xva_report fits and evaluates on one
        /// cube): each path's share of the fit moves with its own margin.
        Fitted,
    };

    /**
     * @brief The fitted model: for each date, the conditional mean and
     *        standard deviation of the move over the MPoR as functions of
     *        the value.
     *
     * Fitted on one cube, it gives the margin on that cube or on any other
     * with the same grid — fresh paths for a backtest, or the scenarios of
     * the historical measure.
     */
    class DynamicInitialMargin
    {
      public:
        /**
         * @param paths  a simulation whose grid carries the lagged dates
         *               (ExposureGridSettings::margin_period_of_risk). With
         *               the trades' cash flows kept, the move is the clean
         *               one: value change plus the flows of the period.
         * @param trades the netted trades; empty means all.
         * @param pool   worker threads for the dates, each fitted on its own
         *               (#281 step 4); nullptr fits them on the calling
         *               thread. The same bits either way.
         * @param weight what weighs IM in the mean the influences are those
         *               of, E[W IM], like ExposurePaths::discount_weight,
         *               which nullptr takes: D(t) times a path's survival,
         *               for an adjustment read under wrong-way risk (#154
         *               C5). The fitted margin does not depend on it. To be
         *               given to margin() too.
         * @throws InvalidInput on an empty cube, a grid without the lagged
         *         dates, a confidence outside (0.5, 1), or a negative anchor.
         */
        static DynamicInitialMargin fit(const ExposurePaths &paths, Time margin_period_of_risk,
                                        const std::vector<std::size_t> &trades = {},
                                        const DimSettings &settings = {}, ThreadPool *pool = nullptr,
                                        const std::vector<Real> *weight = nullptr);

        /**
         * @brief fit(paths, mpor, trades, settings).scaled(scaling).margin(
         *        paths), the same amounts to the bit, for a caller that wants
         *        the margin and not its error: the shares of each trade, one
         *        fit per subset of the netting set (#154 B4).
         *
         * Each path's margin is read off the fit, which has evaluated the
         * regressions there already, and the fit's noise (#154 P1) is not
         * computed: `expected_error` and `influence` are left empty.
         */
        static InitialMargin fitted_margin(const ExposurePaths &paths, Time margin_period_of_risk,
                                           const std::vector<std::size_t> &trades, const DimSettings &settings,
                                           Real scaling);

        /**
         * @brief The margin on the paths of `paths`, which must have the grid
         *        the model was fitted on.
         *
         * The error of E[IM(t)] holds the regression's own noise (#154 P1):
         * the coefficients, today's margin and the anchor's scaling are
         * estimated on the fitting paths, and their noise moves the whole
         * profile, which the dispersion of D(t) IM(t) over the paths alone
         * does not see (at one date, 15 times the conditional error). Each
         * fitting path's influence on the estimate (the stacked least-squares
         * estimating equations linearised, the delta method: Glasserman
         * 2003 §4.1.4 eq. 4.26; the sandwich of White 1980, Tsay 2010 eq.
         * 2.49) is kept at the fit.
         *
         * @param sample MarginPaths::Fitted when `paths` is the cube the model
         *               was fitted on: the error is the dispersion of D IM +
         *               influence, path by path, and `influence` is filled.
         *               Independent: the fit's variance is added to the
         *               dispersion of D IM.
         * @param weight as in fit(): takes the place of D(t) in
         *               `discounted_expected`, `expected`, their error and
         *               `influence`.
         * @throws InvalidInput on another grid, or Fitted on another number
         *         of paths.
         */
        InitialMargin margin(const ExposurePaths &paths, MarginPaths sample = MarginPaths::Independent,
                             const std::vector<Real> *weight = nullptr) const;

        /**
         * @brief The variance the fit's noise adds to Σ_r w_r E[D(t_r) IM(t_r)]
         *        estimated on paths independent of the fit: Var(Σ_r w_r
         *        influence_r) over the fitting paths, divided by their
         *        number. One weight per reporting date (the MVA's, for
         *        instance); a single 1 at date r gives that date's.
         * @throws InvalidInput on a weight count other than the dates'.
         */
        Real fit_variance(const std::vector<Real> &weights) const;
        /// fit_variance() of each reporting date alone.
        std::vector<Real> fit_variance_by_date() const;

        /// Those of the margin received; posted() has the other side's.
        Real today() const { return scaling_ * today_; }
        Real scaling() const { return scaling_; }

        /// Whether the margin posted is another amount than the one received
        /// (DimSettings::im_today_posted).
        bool two_sided() const { return posted_scaling_ != scaling_; }
        /// The model of the margin posted: this one, on its own anchor.
        DynamicInitialMargin posted() const;

        /// The same model with another scaling, both ways: the netting set's
        /// factor applied to one of its subsets.
        DynamicInitialMargin scaled(Real scaling) const;

        /// The grid it was fitted on, and the netted trades.
        const std::vector<Time> &grid() const { return grid_; }
        const std::vector<std::size_t> &trades() const { return trades_; }

        /**
         * @brief The fitted model as plain arrays, for an evaluation on the
         *        device (risk/initial_margin_path.hpp): initial_margins_at()
         *        on the value at the lagged date gives what margin() gives.
         */
        InitialMarginTable table() const;

      private:
        /// fit(), or with `raw` (paths x reporting dates) the unscaled margin
        /// of every path at the dates with a regression written to it, in
        /// place of the fit's noise.
        static DynamicInitialMargin fit_paths(const ExposurePaths &paths, Time margin_period_of_risk,
                                              const std::vector<std::size_t> &trades, const DimSettings &settings,
                                              ThreadPool *pool, std::vector<Real> *raw,
                                              const std::vector<Real> *weight = nullptr);

        std::vector<Time> grid_;
        std::vector<std::size_t> trades_;
        Time mpor_ = 0.0;
        Real quantile_ = 0.0;
        /// Per reporting date: its index on the grid, that of its lagged
        /// date (npos: today), and the regressions of the move's mean and of
        /// its residual's variance on the value at the lagged date.
        struct Date
        {
            std::size_t index;
            std::size_t lagged;
            BucketedRegression mean;
            BucketedRegression variance;
            /// The residuals' average square: what stands in where the
            /// fitted variance is not positive.
            Real average_variance = 0.0;
        };
        std::vector<Date> dates_;
        /// Unscaled margin in place today.
        Real today_ = 0.0;
        Real scaling_ = 1.0;
        /// The factor of the margin posted.
        Real posted_scaling_ = 1.0;
        /// Whether scaling_ is DimSettings::im_today over today_, an estimate
        /// (scaled() sets a given factor instead).
        bool anchored_ = false;

        /// The fit's noise, path by path on the fitting cube (#154 P1).
        struct Influence
        {
            std::size_t paths = 0;
            /// unit[p * dates + r]: path p's influence on E[D IM] at date r
            /// through the regressions' coefficients, for a unit scaling.
            std::vector<Real> unit;
            /// Path p's influence on log today_, over the longest period that
            /// starts today; 0 without one.
            std::vector<Real> today;
            /// E[D raw IM] at each date on the fitting paths (unit scaling).
            std::vector<Real> expected;
        };
        /// Shared between the copies scaled() makes.
        std::shared_ptr<const Influence> influence_;

        /// Path p's influence at date r for this model's scaling and anchor,
        /// with `expected` E[D raw IM(t_r)].
        Real influence_at(std::size_t p, std::size_t r, Real expected) const;
    };

    /**
     * @brief The initial margin when it is ISDA SIMM, computed on every path
     *        by the simulation (ExposureSimulationSettings::simm): at each
     *        reporting date, the SIMM of the lagged date — the margin that
     *        was in place when the last call was honoured.
     *
     * The margin rule itself, from the sensitivities of each scenario, where
     * DynamicInitialMargin is a model of it. It is the SIMM of **all** the
     * trades of the cube.
     *
     * @param side ExposurePaths::simm or simm_posted.
     * @throws InvalidInput on a cube simulated without SIMM, or a grid
     *         without the lagged dates.
     */
    InitialMargin simm_initial_margin(const ExposurePaths &paths, Time margin_period_of_risk,
                                      MarginSide side = MarginSide::Received);

    /// How often the margin was not enough, date by date.
    struct MarginBacktest
    {
        std::vector<Time> times;
        /// Share of the paths on which the value rose by more than the margin
        /// over the MPoR: the bank left uncovered.
        std::vector<Real> uncovered_bank;
        /// The same for a fall: the counterparty left uncovered.
        std::vector<Real> uncovered_counterparty;
        /// Whether the period ending at times[r] is a full MPoR. The first
        /// dates are not (their period starts today): the margin, sized for
        /// a full period, covers them more often than its confidence level.
        std::vector<bool> full_period;
    };

    /**
     * @brief Backtest of a margin on simulated history, as Anfuso et al.
     *        describe: on each path and date, was the realised move over the
     *        MPoR within the margin that was in place?
     *
     * Run it on paths the model was **not** fitted on, and read each
     * frequency against 1 - confidence: the side the drift points to at
     * about that level, the other below it.
     */
    MarginBacktest backtest_initial_margin(const ExposurePaths &paths, const InitialMargin &margin,
                                           Time margin_period_of_risk,
                                           const std::vector<std::size_t> &trades = {});

} // namespace quantModeling

#endif // QM_RISK_INITIAL_MARGIN_HPP
