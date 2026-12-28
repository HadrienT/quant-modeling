#ifndef QM_RISK_EXPOSURE_PATHS_HPP
#define QM_RISK_EXPOSURE_PATHS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/simm.hpp"
#include "quantModeling/risk/xva.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{

    /// A Monte-Carlo estimate with its standard error.
    struct Estimate
    {
        Real value = 0.0;
        Real error = 0.0;
    };

    /// What the scenarios of a simulation are scenarios of (Gregory's
    /// distinction between pricing and risk measurement, blueprint §3.1).
    enum class ExposureMeasure
    {
        /// Calibrated to market prices: for what is a price — EE*, CVA, DVA, FVA.
        RiskNeutral,
        /// Calibrated to how the factors have really moved: for what is a
        /// risk measure — PFE, limits, EPE and EEPE. Nothing is discounted,
        /// and the profiles must not be fed to the xVA integrals.
        Historical
    };

    struct JumpAtDefaultPaths;

    /**
     * @brief The output of an exposure simulation: the value of every trade
     *        on every path at every date (blueprint/wp/23-xva.md §13.3).
     *
     * It carries no product and no model: netting, collateral, exposure
     * metrics and xVA are post-processing of this cube. Keeping the trades
     * apart is what lets one simulation answer for any netting set, for the
     * incremental exposure of a new trade and for the Euler allocation, all
     * on the **same paths**, so that differences are not drowned in
     * Monte-Carlo noise.
     *
     * Matrices are stored row by row: element (path p, date i) is at
     * `p * dates() + i`.
     */
    struct ExposurePaths
    {
        ExposureMeasure measure = ExposureMeasure::RiskNeutral;
        /// t_1 < ... < t_n; today is not on the grid.
        std::vector<Time> times;
        /// P(0, t_i), today's discount factors; all ones under the historical
        /// measure, where nothing is discounted.
        std::vector<Real> discount;
        std::size_t paths = 0;
        /// Paths of the pilot simulation that fitted the trades valued by
        /// regression; 0 when every trade has a closed form.
        std::size_t pilot_paths = 0;

        /**
         * @brief Stochastic discount weight w(p, i): for any payoff X known
         *        at t_i,
         *
         *   E^Q[D(t_i) X(t_i)] ≈ (1/paths) Σ_p w(p, i) X(p, i).
         *
         * It is the discount factor D(t_i) of the path when the simulation
         * runs under the risk-neutral measure, and P(0, T*) / P(t_i, T*) when
         * it runs under the T*-forward measure, as the Hull-White engine
         * does. Its mean is P(0, t_i). Under the historical measure it is 1:
         * the paths are equally likely and the statistics are plain ones.
         */
        std::vector<Real> discount_weight;

        /// Value today of each trade, times its quantity.
        std::vector<Real> trade_values_today;
        /// Monte-Carlo standard error of each, times |quantity|: 0 for a value
        /// in closed form or on a lattice, a script's own pricing error
        /// otherwise (#154 A6). Empty on a cube that was not simulated (a
        /// netting set reduced from another one).
        std::vector<Real> trade_values_today_error;
        /// Per trade: value at (path, date) of the cash flows strictly after
        /// that date, times the quantity.
        std::vector<std::vector<Real>> trade_values;
        /// Per trade: cash flow at (path, date), > 0 received. Empty unless
        /// the simulation was asked to keep them.
        std::vector<std::vector<Real>> trade_cashflows;
        /// Per trade: the underlying price P of an option's SA-CCR
        /// supervisory delta (CRE52.40) at (path, date), for one unit; empty
        /// for a trade with none, and for every trade unless the simulation
        /// was asked for them (ExposureSimulationSettings::option_underlying,
        /// #154 B5).
        std::vector<std::vector<Real>> option_underlying;
        /// With them, per trade: the date at which each path exercised an
        /// option that can be exercised early and is settled in cash
        /// (infinity: never), after which nothing is left of it. Empty for
        /// any other trade.
        std::vector<std::vector<Time>> option_exercised_at;

        /**
         * @brief ISDA SIMM of **all the trades together**, on each path at
         *        each date (lot X5b): the initial margin **received** that
         *        the sensitivities of that scenario call for. Empty unless the simulation was
         *        asked for it (ExposureSimulationSettings::simm).
         *
         * Unlike the values it is not kept per trade: a margin is not the
         * sum of the margins of its trades.
         */
        std::vector<Real> simm;
        /// The margin **posted**, on the same paths and dates: the SIMM of
        /// the opposite sensitivities (simm::TwoSidedMargin, #824). Equal to
        /// `simm`, bit for bit, where the trades have no option.
        std::vector<Real> simm_posted;
        /// The same today, with their three parts.
        simm::Margin simm_today;
        simm::Margin simm_today_posted;
        /// The version of the methodology both were computed under; empty
        /// when no SIMM was asked for.
        std::string simm_version;

        /**
         * @brief The level of rates at (path, date): the zero-coupon rate of
         *        the domestic curve in that scenario over the next
         *        `rate_level_tenor` years, continuously compounded. Empty
         *        unless the simulation was asked for it
         *        (ExposureSimulationSettings::rate_level_tenor, #154 C2): what
         *        a hazard that follows rates is read on.
         */
        std::vector<Real> rate_level;
        /// Its tenor; 0 when it was not kept.
        Time rate_level_tenor = 0.0;

        /// Where the paths were valued: "cpu" or "gpu" (lot X7).
        std::string device = "cpu";
        /// How many cards shared them; 0 on the CPU.
        int gpus = 0;
        /// Why the CPU ran a simulation that was left free to use the GPU;
        /// empty otherwise.
        std::string device_note;

        /// The same paths when the counterparty's default moves the exchange
        /// rate or the shares; null unless the simulation was asked for it
        /// (ExposureSimulationSettings::jump_at_default). Everything above is
        /// without it.
        std::shared_ptr<const JumpAtDefaultPaths> jump;

        std::size_t dates() const { return times.size(); }
        std::size_t trades() const { return trade_values.size(); }
    };

    /**
     * @brief The two cubes of a jump at the counterparty's default (#154 C1
     *        and M5), on the paths and dates of the cube that holds them: at
     *        (path, date t), what the trades are worth if the counterparty
     *        has not defaulted by t, and if it defaults at t.
     *
     * Values and cash flows alone: `simm`, `option_underlying` and `jump` are
     * empty in both.
     */
    struct JumpAtDefaultPaths
    {
        /// The relative jump of the exchange rate, or of each asset.
        std::vector<Real> sizes;
        /// S_C(t_i): the survival the drift is compensated with, which has to
        /// be that of the adjustments.
        std::vector<Real> survival;
        /**
         * @brief Per trade, what the drift before the default multiplies the
         *        underlying price of ExposurePaths::option_underlying by, date
         *        by date; empty for a trade whose underlying price is not a
         *        spot (a swaption) or was not kept.
         */
        std::vector<std::vector<Real>> underlying_factor;
        /// Not compensated: `alive` is the cube without the jump.
        bool compensated = true;
        /// The counterparty alive: the spots times S_C(t)^J. What the margin
        /// is called on, and what the bank's own default closes out at.
        ExposurePaths alive;
        /// The counterparty defaulting at t: the same spots times 1 + J.
        ExposurePaths at_default;
    };

    /**
     * @brief Exposure metrics of one netting set, with Gregory's names and
     *        signs (risk/exposure_metrics.hpp).
     *
     * Two families of profiles:
     *  - **discounted**, EE*(t) = E^Q[D(t) max(V(t), 0)]: what CVA, DVA and
     *    FVA integrate (risk/xva.hpp);
     *  - **undiscounted**, EE(t) = EE*(t) / P(0, t): the expectation under
     *    the t-forward measure, what limits (PFE) and regulatory capital
     *    (EEPE) are stated in.
     *
     * On a simulation under the **historical** measure there is one family
     * only: plain expectations and quantiles of V(t) over the real-world
     * scenarios. The "discounted" vectors then hold the same undiscounted
     * numbers and profile() refuses to hand them to the xVA integrals.
     */
    struct ExposureStatistics
    {
        ExposureMeasure measure = ExposureMeasure::RiskNeutral;
        std::vector<Time> times;
        /// The trades that were netted, as indices into ExposurePaths.
        std::vector<std::size_t> trades;
        Real value_today = 0.0;

        std::vector<Real> discounted_ee;
        std::vector<Real> discounted_ene;
        std::vector<Real> discounted_efv;
        /// Monte-Carlo standard errors of the three profiles above.
        std::vector<Real> discounted_ee_error;
        std::vector<Real> discounted_ene_error;
        std::vector<Real> discounted_efv_error;

        std::vector<Real> ee;
        std::vector<Real> ene;
        std::vector<Real> efv;

        /// PFE: max(quantile of V(t) under the t-forward measure, 0). Empty
        /// when the paths were reduced on a device, which keeps no quantile.
        std::vector<Real> pfe;
        Real pfe_confidence = 0.95;

        /**
         * @brief Quantiles of the netting set's value at each date, under
         *        the same measure as the PFE: value_quantiles[k][i] is the
         *        quantile `quantile_levels[k]` of V(t_i). The distribution
         *        the profiles summarise — the envelope of a chart, the
         *        surface of a 3D view. Empty unless levels were asked for.
         */
        std::vector<Real> quantile_levels;
        std::vector<std::vector<Real>> value_quantiles;

        /// EPE and Effective EPE of the undiscounted EE profile.
        Real epe = 0.0;
        Real eepe = 0.0;
        /**
         * @brief Monte-Carlo standard errors of EPE and Effective EPE, by
         *        batch means: the paths are cut into batches (at most 32),
         *        each gives its own figure, and their dispersion gives the
         *        error. Batches because the Effective EPE is not an average
         *        over paths (a running maximum of the profile). Zero with
         *        too few paths to make two batches of eight.
         */
        Real epe_error = 0.0;
        Real eepe_error = 0.0;
        /**
         * @brief Standard error of the PFE at each date, read off the order
         *        statistics: half the distance between the quantiles of
         *        levels α ± sqrt(α (1 - α) / N), N the effective number of
         *        paths (Σw)² / Σw². It needs no estimate of the density.
         */
        std::vector<Real> pfe_error;

        /**
         * @brief Euler allocation of EE* to the trades (blueprint §4.1):
         *        contribution of trade k at t_i = E[D V_k 1{V_NS > 0}].
         *
         * Read off the same paths as the total, to which the contributions
         * add up exactly. Row j is the trade `trades[j]`. A contribution can
         * be negative: the trade then reduces the exposure of the netting set.
         */
        std::vector<std::vector<Real>> discounted_ee_contributions;

        /// The profile that risk/xva.hpp integrates.
        /// @throws InvalidInput on a historical simulation: CVA is a price
        ///         and needs the risk-neutral exposure.
        ExposureProfile profile() const;
    };

    /**
     * @brief Nets the given trades path by path and computes the metrics.
     *
     * Close-out netting is the sum inside the positive part,
     * max(Σ_k V_k, 0) <= Σ_k max(V_k, 0): to measure what netting is worth,
     * call this once per trade and once for the set.
     *
     * The reductions run over the paths in index order, on one thread: the
     * result does not depend on how the simulation was parallelised.
     *
     * @param trades         indices of the netted trades; empty means all.
     * @param pfe_confidence quantile of the PFE, in (0, 1).
     * @param quantile_levels more quantiles of V(t) to report, each in (0, 1),
     *        increasing; they come out of the sort the PFE already pays for.
     * @throws InvalidInput on an empty simulation, an index out of range or
     *         a repeated index.
     */
    ExposureStatistics exposure_statistics(const ExposurePaths &paths,
                                           const std::vector<std::size_t> &trades = {},
                                           Real pfe_confidence = 0.95,
                                           const std::vector<Real> &quantile_levels = {});

    /// The PFE, its error and further quantiles of one date.
    struct WeightedQuantiles
    {
        Real pfe = 0.0;       ///< max(quantile, 0)
        Real pfe_error = 0.0; ///< see ExposureStatistics::pfe_error
        std::vector<Real> levels;
    };

    /**
     * @brief The quantiles of values sorted with their weights: the value at
     *        which the running sum of the weights reaches level x `weights`.
     *        What exposure_statistics() reads the PFE with, and what the
     *        device's reduction is read with once it has sorted its paths
     *        (engines/xva/exposure_engine.hpp, lot G3).
     * @param order    (value, weight), sorted by value; not empty.
     * @param weights  the sum of the weights; `weights2` of their squares.
     */
    WeightedQuantiles weighted_quantiles(const std::vector<std::pair<Real, Real>> &order, Real weights,
                                         Real weights2, Real pfe_confidence,
                                         const std::vector<Real> &quantile_levels);

    /**
     * @brief How many batches the paths are cut into to estimate the error of
     *        a figure that is not an average over paths: at most 32, at least
     *        eight paths each; 0 when there are too few paths for two.
     */
    std::size_t error_batches(std::size_t paths);

    /// The standard error of the mean of the batches' figures: their
    /// dispersion over sqrt(their number). 0 with fewer than two.
    Real batch_error(const std::vector<Real> &batch_values);

    /**
     * @brief The discounted profiles EE* and ENE* of the netted trades, and
     *        nothing else: what the xVA integrals need.
     *
     * The same sums as exposure_statistics(), in the same order — the same
     * bits — without the quantile of the PFE, which sorts the paths at every
     * date and is most of its cost, and without the allocation.
     *
     * @throws InvalidInput as exposure_statistics(), and on a historical
     *         simulation.
     */
    ExposureProfile exposure_profile(const ExposurePaths &paths,
                                     const std::vector<std::size_t> &trades = {});

} // namespace quantModeling

#endif // QM_RISK_EXPOSURE_PATHS_HPP
