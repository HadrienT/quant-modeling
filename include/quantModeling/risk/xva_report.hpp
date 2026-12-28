#ifndef QM_RISK_XVA_REPORT_HPP
#define QM_RISK_XVA_REPORT_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/leverage.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/collateral_choice.hpp"
#include "quantModeling/risk/initial_margin.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace quantModeling
{

    /**
     * @file xva_report.hpp
     * @brief From a simulated cube to the adjustments of one netting set
     *        (blueprint/wp/23-xva.md §7, §9, lot X3): exposure, CVA and DVA
     *        with their Monte-Carlo errors, funding adjustments, the costs of
     *        margin and capital (ColVA, MVA, KVA — lot X5), and the share of
     *        each trade.
     *
     * Everything is read off the same paths: the netting set with and
     * without a trade, with and without the CSA. Signs are Gregory's — a
     * cost is negative (risk/xva.hpp).
     */

    struct XvaInputs
    {
        /// The netted trades, as indices into the cube; empty means all.
        std::vector<std::size_t> trades;
        /// Collateral agreement; none for an uncollateralised netting set.
        /// The cube must then have been simulated with the lagged dates
        /// (ExposureGridSettings::margin_period_of_risk).
        std::optional<Csa> csa;
        CollateralSettings collateral;

        /// Survival curves and losses given default of the counterparty and
        /// of the bank itself.
        CreditCurve counterparty{0.0};
        CreditCurve own{0.0};
        Real lgd_counterparty = 0.6;
        Real lgd_own = 0.6;

        /// The bank's funding spreads over the risk-free rate, to borrow
        /// (FCA) and to lend (FBA).
        Real borrowing_spread = 0.0;
        Real lending_spread = 0.0;

        /// Also compute XvaReport::funding (#154 B7). No other figure moves.
        bool funding_detail = false;

        /// The collaterals each party may deliver: also compute
        /// XvaReport::collateral_choice (#154 B7). Needs a CSA. No other
        /// figure moves: `colva` stays that of `collateral_spread`.
        std::optional<CollateralChoice> collateral_choice;

        Real pfe_confidence = 0.95;
        /// More quantiles of the netting set's value to report with the
        /// exposure (ExposureStatistics::value_quantiles).
        std::vector<Real> quantile_levels;

        /**
         * @brief Wrong-way risk (lot X6, risk/wrong_way_risk.hpp): the
         *        counterparty's hazard is exp(a(t) + b V(t)), V the value of
         *        the netted trades before collateral. Per unit of currency;
         *        0 is independence, > 0 wrong-way, < 0 right-way.
         *
         * It changes CVA and DVA (the counterparty's survival weighs the
         * bank's own default). The funding, margin and capital adjustments
         * keep the market survival curve, unless `wrong_way_everywhere` asks
         * for them in XvaReport::wrong_way.
         */
        Real wrong_way_b = 0.0;
        /**
         * @brief Wrong-way risk through the level of rates (#154 C2,
         *        HazardDrivers::rates): the counterparty's hazard is
         *        exp(a(t) + b V(t) + c R(t)), R the zero-coupon rate the
         *        simulation kept (ExposureSimulationSettings::rate_level_tenor).
         *        Per unit of rate: 100 bp more multiply the hazard by
         *        exp(0.01 c).
         *
         * It reaches the figures `wrong_way_b` does, in the same way, and
         * adds to it. A payer swap is wrong-way with c > 0, a receiver
         * right-way. Alone, it gives each trade of the netting set and the
         * set itself the same survival. Not with a jump at default.
         */
        Real wrong_way_rates = 0.0;
        /**
         * @brief Also compute every adjustment under the scenario of wrong-way
         *        risk -- `wrong_way_b`, `wrong_way_rates`, or the jump at
         *        default of the cube -- into XvaReport::wrong_way (#154 C5).
         *        No other figure of the report moves. Not with a stressed
         *        simulation, whose paths are not those the hazard is solved
         *        on.
         */
        bool wrong_way_everywhere = false;
        /**
         * @brief The bank's own hazard as a function of the exposure, seen
         *        from the counterparty, whose value is -V: exp(a_I(t) -
         *        own_wrong_way_b V(t)), a_I solved on `own` as a is on
         *        `counterparty`. > 0: the bank defaults more often where it
         *        owes. The two parties default independently of each other
         *        given the path.
         *
         * Read by XvaReport::wrong_way alone: needs `wrong_way_everywhere`,
         * and no jump at default.
         */
        Real own_wrong_way_b = 0.0;
        /**
         * @brief Whether the errors of the CVA, the DVA and the trades'
         *        shares under wrong-way risk hold the noise of the
         *        calibration of a(t), which is solved on the same paths
         *        (hazard_calibration_influence(), #154 C4). false leaves
         *        them conditional on the calibrated a(t), the errors
         *        HullWhiteExposureEngine::simulate_netting_set reports. The
         *        values do not depend on it.
         */
        bool hazard_noise_in_errors = true;

        // ── Margin and capital (lot X5) ─────────────────────────────────

        /// Initial margin exchanged both ways, as the margin rules for
        /// non-cleared derivatives require -- each party's amount its own
        /// (risk/initial_margin.hpp says who reads which) --, by regression
        /// (risk/initial_margin.hpp). Needs a CSA. The cube should carry
        /// the cash flows (ExposureSimulationSettings::keep_cashflows).
        std::optional<DimSettings> initial_margin;
        /**
         * @brief Where the initial margin comes from (lot X5b). With either
         *        SIMM choice the cube must have been simulated with
         *        ExposureSimulationSettings::simm.
         */
        enum class MarginModel
        {
            /// The regression's own figure (or DimSettings::im_today).
            Regression,
            /// The regression's profile, scaled to start from today's SIMM:
            /// what the work package calls "calibrated on a SIMM today".
            RegressionOnSimm,
            /// SIMM itself, from the sensitivities of each path. For the
            /// netting set of all the cube's trades; the shares of each
            /// trade use the scaled regression.
            SimmPerPath
        };
        MarginModel margin_model = MarginModel::Regression;
        /// FS_B - s_IM: the bank's funding spread over what the segregated
        /// margin earns. MVA is zero when it is.
        Real initial_margin_spread = 0.0;
        /// r_c - r: what the CSA pays on cash collateral over the rate the
        /// trades are discounted at. ColVA is zero when it is.
        Real collateral_spread = 0.0;
        /// What the capital projection needs (risk/capital.hpp), its trades
        /// in the order of `trades`; none: no KVA.
        std::optional<CapitalInputs> capital;
        /// CC: the return required on the capital held, typically 10-15 %.
        Real cost_of_capital = 0.10;
        /**
         * @brief Fill XvaReport::leverage (risk/leverage.hpp, #154 B6). Needs
         *        `capital`, whose trades and margin agreement give the add-ons.
         *        The variation margin of `csa` is taken as cash that meets
         *        LEV30.24. No other figure depends on it.
         */
        std::optional<LeverageTerms> leverage;
    };

    struct TradeContribution
    {
        std::size_t trade = 0;
        /// CVA of the trade on its own, as if it were not netted.
        Real standalone_cva = 0.0;
        /**
         * @brief Incremental CVA: CVA(netting set) - CVA(netting set without
         *        the trade), under the same CSA. What the trade costs given
         *        what is already there — the price to charge for it. It can
         *        be positive: the trade then reduces the counterparty risk.
         *
         * Without its only trade the netting set is empty but keeps its CSA:
         * an independent amount the bank posted (Csa::independent_amount < 0)
         * is still an exposure, which the trade did not bring and which is
         * taken off (#903).
         */
        Real incremental_cva = 0.0;
        /**
         * @brief Marginal CVA (Euler allocation): the trade's share of the
         *        netting set's CVA, the shares adding up to it exactly.
         *        NaN under a CSA: with a threshold or a minimum transfer
         *        amount the exposure is no longer homogeneous in the trades
         *        and no exact allocation exists (Gregory, The xVA Challenge,
         *        §15.2.2, note 5).
         *
         * It is the derivative of the exposure with respect to the trade's
         * weight (§15.2.2), -LGD Σ_i E[D v_j 1{V > 0} PD_i], PD_i the
         * first-to-default probability of the period. Under wrong-way risk
         * PD_i is the path's own, λ = exp(a + b V) with V the whole set
         * (#154 C4): the weight is moved with the counterparty's default
         * probability of each scenario held, which is what keeps the shares
         * adding up to the CVA. Moving the hazard with the weight as well
         * would not: b is per unit of currency, so the CVA is homogeneous of
         * degree one in the trades and 1/b together, and those derivatives
         * add up to CVA + b ∂CVA/∂b. A hazard on rates alone
         * (XvaInputs::wrong_way_rates) does not hold the trades: the shares
         * are then the derivatives of the CVA itself.
         */
        Real marginal_cva = 0.0;
        /**
         * @brief Monte-Carlo standard errors of the three, from the CVA of
         *        each path (item P1 of blueprint/wp/23-xva.md §20), in
         *        xva_report() as in HullWhiteExposureEngine::
         *        simulate_netting_set with `contributions`: the incremental
         *        one is the error of the paired difference, path by path,
         *        not of two independent estimates. Under initial margin they
         *        are conditional on each subset's margin model, like the
         *        MVA's; under wrong-way risk they hold the calibration's
         *        noise (XvaInputs::hazard_noise_in_errors). NaN where the
         *        value is (the marginal CVA under a CSA).
         */
        Real standalone_cva_error = std::numeric_limits<Real>::quiet_NaN();
        Real incremental_cva_error = std::numeric_limits<Real>::quiet_NaN();
        Real marginal_cva_error = std::numeric_limits<Real>::quiet_NaN();
    };

    /// What the capital of the report was chosen among (#154 K1, K2).
    struct CapitalComparison
    {
        /// The projection and the KVA under each calibration of the exposure
        /// model alone; none without a stressed simulation.
        std::optional<CapitalProfile> current, stressed;
        std::optional<Estimate> kva_current, kva_stressed;
        /// Under FutureExposure::PathByPath, the KVA of the expected profile,
        /// on the same paths and calibrations: KVA - this is what the
        /// dispersion of the future capital costs.
        std::optional<Estimate> kva_expected_profile;
        /// KVA - kva_expected_profile, with the error of the paired difference.
        std::optional<Estimate> kva_dispersion;
    };

    /**
     * @brief Every adjustment under one scenario of wrong-way risk (#154 C5),
     *        for the totals to be read on one set of assumptions.
     *
     * Under a hazard that follows the value or the level of rates
     * (XvaInputs::wrong_way_b, wrong_way_rates, own_wrong_way_b) the
     * expectation of each integral holds the path's own survivals q_C and
     * q_I in place of the market's S_C and S_I:
     *
     *   CVA             -LGD_C Σ E[<D V+>_i q_I(t_{i-1}) (q_C(t_{i-1}) - q_C(t_i))]
     *   unilateral CVA  the same with q_I = 1
     *   DVA             -LGD_I Σ E[<D V->_i q_C(t_{i-1}) (q_I(t_{i-1}) - q_I(t_i))]
     *   FCA, FBA, ColVA, MVA, KVA
     *                   -rate Σ E[<D X q_C q_I>_i] Δt_i, X = V+, V-, C, IM, K
     *
     * Exposures, margins and capital are what they were on each path. Where
     * q_C falls with V, the bank funds less and holds less capital on the
     * paths where these are large: the FCA and the KVA shrink where the CVA
     * grows.
     *
     * Under a jump at default the hazard stays the market's, and what moves
     * is the value: every running cost and the DVA are read while the
     * counterparty is alive, on paths whose spot drifts by the compensator
     * (JumpAtDefaultPaths::alive), and both CVAs at the spot that has jumped.
     *
     * The errors hold the noise of a(t) (XvaInputs::hazard_noise_in_errors)
     * and, for the MVA, that of the margin's regression.
     */
    struct WrongWayAdjustments
    {
        Estimate cva, dva, cva_unilateral;
        Estimate fca, fba;
        /// FCA + FBA.
        Estimate fva;
        Estimate colva, mva, kva;
    };

    /**
     * @brief The funding adjustments on the collateral called on the day's
     *        value (#154 B7), and the FVA of a desk that funds it too.
     *
     * The lag of the margin period of risk is that of a default: while both
     * parties live the calls are answered, and what is left to fund at t is
     * V(t) - C(t), C(t) called on V(t) -- the threshold, the minimum transfer
     * amount --, not on V(t - MPoR). XvaReport::fca and fba keep the lagged
     * exposure. Calls are made on the dates of the simulation. Without a CSA
     * the first three are the report's own. Under the market's survival, on
     * the paths without a jump, whatever scenario of wrong-way risk is asked.
     */
    struct FundingDetail
    {
        Estimate fca, fba;
        /// FCA + FBA.
        Estimate fva;
        /// recursive_fva() (risk/funding.hpp) on the same V - C.
        Estimate fva_recursive;
    };

    struct XvaReport
    {
        /// Exposure of the netting set (after collateral when there is a CSA).
        ExposureStatistics exposure;

        /**
         * @brief With a jump at default (ExposurePaths::jump): the exposure
         *        given that the counterparty defaults at each date, after
         *        collateral when there is a CSA -- the trades at the spots
         *        that have jumped, the collateral called before.
         *
         * `cva` and the trades' shares are then read on it and `dva` on the
         * paths where the counterparty is alive: the bank's own default moves
         * nothing. `cva_independent`, `dva_independent` and every other
         * figure stay on the paths without the jump.
         */
        std::optional<ExposureStatistics> exposure_at_default;

        /// First-to-default CVA and DVA (each weighted by the survival of
        /// the other party), with their Monte-Carlo errors.
        Estimate cva;
        Estimate dva;
        /// The same two with the counterparty's default independent of the
        /// exposure: equal to `cva` and `dva` unless XvaInputs::wrong_way_b
        /// or wrong_way_rates is set or the cube has a jump at default.
        /// cva / cva_independent is the cost of the wrong-way risk.
        Estimate cva_independent;
        Estimate dva_independent;
        /// With XvaInputs::wrong_way_everywhere: every adjustment under the
        /// scenario. Its `cva` and `dva` are those above, unless the bank's
        /// own hazard moves as well (own_wrong_way_b); the figures below are
        /// the independent ones. Without any scenario it repeats them.
        std::optional<WrongWayAdjustments> wrong_way;
        /// CVA ignoring the bank's own default (and any wrong-way risk),
        /// with its Monte-Carlo error, from the CVA of each path.
        Real cva_unilateral = 0.0;
        Real cva_unilateral_error = 0.0;
        /// Funding cost and benefit; zero with zero spreads. Under initial
        /// margin they are those of the variation margin alone: segregated
        /// margin funds nothing, its cost is the MVA.
        Real fca = 0.0;
        Real fba = 0.0;
        /// With XvaInputs::funding_detail.
        std::optional<FundingDetail> funding;
        /// With XvaInputs::collateral_choice: the ColVA when the party that
        /// posts delivers the cheapest collateral, to be read in place of
        /// `colva`. Under the market's survival, on the paths without a jump,
        /// whatever scenario of wrong-way risk is asked.
        std::optional<CollateralChoiceCost> collateral_choice;
        /// Cost (< 0) or gain of the rate paid on the collateral; zero
        /// without a CSA.
        Real colva = 0.0;
        /// Cost of funding the initial margin posted; zero without one.
        Real mva = 0.0;
        /// Cost of the regulatory capital held; zero without capital inputs.
        Real kva = 0.0;

        /**
         * @brief Monte-Carlo standard errors of the adjustments above.
         *
         * FCA, FBA, their sum, ColVA and MVA are averages over the paths of
         * a sum over the dates: the dispersion of the per-path sums gives
         * the error, correlations between dates included (and between FCA
         * and FBA, for `fva_error`). The MVA's holds the regression
         * margin's own noise: each path's influence on the fitted
         * coefficients is added to its margin (InitialMargin::influence, the
         * delta method, #154 P1). The KVA's is by batch means (error_batches()): the capital of
         * the internal models method is a function of the whole expected
         * profile, not an average over paths.
         */
        Real fca_error = 0.0;
        Real fba_error = 0.0;
        Real fva_error = 0.0;
        Real colva_error = 0.0;
        Real mva_error = 0.0;
        Real kva_error = 0.0;

        /// The initial margin **received**, when there is one: in place
        /// today, and its expected profile on the dates of `exposure`. The
        /// CVA, the trades' shares of it and the KVA are under it.
        Real initial_margin_today = 0.0;
        std::vector<Real> expected_initial_margin;
        /// Its Monte-Carlo error, date by date (InitialMargin::expected_error).
        std::vector<Real> expected_initial_margin_error;
        /// The same for the margin **posted**: the DVA is under it, the MVA
        /// is its cost. Equal to the above but for a SIMM margin on options,
        /// whose curvature depends on the side (simm::TwoSidedMargin, #824).
        Real initial_margin_posted_today = 0.0;
        std::vector<Real> expected_initial_margin_posted;
        std::vector<Real> expected_initial_margin_posted_error;
        /// The capital projection behind the KVA, on the dates of `exposure`.
        std::optional<CapitalProfile> capital;
        /// The figures `capital` and `kva` were retained from, when there is
        /// a stressed calibration or an EAD path by path.
        std::optional<CapitalComparison> capital_comparison;
        /**
         * @brief With XvaInputs::leverage: the Tier 1 capital under the
         *        leverage ratio and its cost at cost_of_capital, on the cash
         *        variation margin of each date, not that of a margin period
         *        earlier. An alternative to leverage::tier1_share_of_total_capital
         *        of `kva`, not an addition to it (risk/leverage.hpp). Under
         *        the market's survival, on the paths without a jump.
         */
        std::optional<LeverageProfile> leverage;
        /// Gregory's rule of thumb, -spread × EPE × T with the spread
        /// LGD × average hazard: an order of magnitude to set against `cva`.
        Real cva_rule_of_thumb = 0.0;

        /// One row per netted trade.
        std::vector<TradeContribution> contributions;
    };

    /**
     * @brief Probability that `defaulter` defaults in (t_{i-1}, t_i] with
     *        `other` still alive at t_{i-1},
     *        S_other(t_{i-1}) (S_defaulter(t_{i-1}) - S_defaulter(t_i)),
     *        given per date: weights_of_dates() (risk/xva.hpp) shares each
     *        period between its two ends.
     *
     * The weights of the first-to-default sums: -LGD times them, applied to
     * the discounted positive exposure of a path, is the CVA of that path.
     */
    std::vector<Real> first_to_default_weights(const std::vector<Time> &times,
                                               const CreditCurve &defaulter, const CreditCurve &other);

    /**
     * @brief The weights of a running cost's per-path sum, per date:
     *        -rate S_C(t_i) S_I(t_i) times the length the date stands for,
     *        weights_of_dates() of the steps (risk/xva.hpp).
     *
     * Applied to a path's discounted funding need (or collateral held, or
     * margin posted) and summed over the dates, they give that path's
     * running_cost_adjustment(): with the borrowing and lending spreads on
     * the positive and negative parts, its FCA and FBA; with r_c - r on the
     * collateral, its ColVA.
     */
    std::vector<Real> running_cost_weights(const std::vector<Time> &times, const CreditCurve &counterparty,
                                           const CreditCurve &own, Real rate);

    /// XvaReport::cva_rule_of_thumb of an exposure profile: -spread × EPE × T.
    Real cva_rule_of_thumb(const ExposureStatistics &exposure, const XvaInputs &in);

    /**
     * @brief The capital projection of a netting set and its cost, as
     *        xva_report() computes them (§11.7): projected_capital() on all
     *        the paths, `cost` of it, and the error of that cost by batch
     *        means over error_batches() batches, on the pool.
     *
     * @param netting_set  V - C without initial margin, on the reporting dates.
     * @param grid         the simulation grid the paths of
     *                     CapitalInputs::option_underlying are on.
     * @param margin       the initial margin held on each path, or nullptr.
     * @param cost         the KVA of a profile.
     */
    std::pair<CapitalProfile, Estimate> capital_and_cost(const ExposurePaths &netting_set,
                                                         const std::vector<Time> &grid,
                                                         const CapitalInputs &inputs, const InitialMargin *margin,
                                                         const std::function<Real(const CapitalProfile &)> &cost,
                                                         ThreadPool *pool = nullptr);

    /**
     * @brief The report of a netting set.
     *
     * @param stressed the same trades, on the same dates and as many paths,
     *        simulated by the exposure model under its **stressed**
     *        calibration (CRE53.7 and 53.51, #154 K1): the capital and the
     *        KVA are then those of greater_of_calibrations(), and
     *        `capital_comparison` gives both. Only the capital reads it. The
     *        current exposure is that of `paths`, whatever the calibration
     *        (CRE53.51 and its FAQ: current exposure is on current market
     *        data), and so is the regression model of the initial margin. The
     *        internal models method only.
     * @throws InvalidInput on a cube simulated under the historical measure
     *         (xVA is a price), on a loss given default outside [0, 1], on
     *         initial margin without a CSA, on capital inputs that do not
     *         describe the netted trades, on a jump at default whose
     *         survival is not `counterparty`'s or that comes with a wrong-way
     *         hazard, on `own_wrong_way_b` without `wrong_way_everywhere`, on
     *         the latter with `stressed`, or on whatever exposure_statistics
     *         / collateralise reject.
     *
     * @param pool worker threads for the parts that are independent of each
     *        other (lot G2 of blueprint/wp/23-xva.md §20): the 2K netting
     *        sets of the trades' stand-alone and incremental CVA, each a
     *        collateralisation (and a margin regression) of its own, and the
     *        KVA's batches. nullptr runs on the calling thread. Each task
     *        writes its own slot: the worker count changes the wall time,
     *        never the numbers.
     */
    XvaReport xva_report(const ExposurePaths &paths, const XvaInputs &inputs,
                         ThreadPool *pool = nullptr, const ExposurePaths *stressed = nullptr);

    /**
     * @brief The risk measures of the netting set (EE, PFE, EPE, EEPE) on
     *        scenarios drawn under the historical measure, under the same
     *        CSA as the report and, when the inputs carry one, the same
     *        initial margin (blueprint/wp/23-xva.md §20, #154 B3).
     *
     * The initial margin is the dynamic model the report uses, fitted on the
     * pricing cube (DynamicInitialMargin::fit: the conditional drift and
     * spread of the move over the MPoR as functions of the value at the
     * lagged date), and read on each historical scenario at that scenario's
     * value: the margin a counterparty would post in that state of the
     * world, as the bank's margin model computes it whatever measure the
     * scenario was drawn under. Gregory, The xVA Challenge (4th ed.) §9.4:
     * PFE under initial margin is what the margin leaves of the move over
     * the MPoR, a small fraction of the PFE under variation margin alone.
     * With MarginModel::SimmPerPath the historical scenarios carry no SIMM,
     * and the margin there is the regression anchored on today's SIMM
     * (MarginModel::RegressionOnSimm).
     *
     * @param pricing    the risk-neutral cube the report is computed on.
     * @param real_world the same trades and grid under the historical
     *                   measure (ExposureSimulationSettings::historical).
     * @throws InvalidInput on cubes under the wrong measures, on different
     *         grids or trades, on initial margin without a CSA, or on what
     *         collateralise / exposure_statistics reject.
     */
    ExposureStatistics historical_exposure(const ExposurePaths &pricing, const ExposurePaths &real_world,
                                           const XvaInputs &inputs, ThreadPool *pool = nullptr);

} // namespace quantModeling

#endif // QM_RISK_XVA_REPORT_HPP
