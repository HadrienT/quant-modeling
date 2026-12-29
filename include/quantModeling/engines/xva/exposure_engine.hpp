#ifndef QM_ENGINES_XVA_EXPOSURE_ENGINE_HPP
#define QM_ENGINES_XVA_EXPOSURE_ENGINE_HPP

#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/engines/xva/exercise_dual.hpp"
#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/engines/xva/regression_certificate.hpp"
#include "quantModeling/engines/xva/xva_risks.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/market/historical_rate_dynamics.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{

    /// Density of the exposure grid (blueprint/wp/23-xva.md §3.4).
    struct ExposureGridSettings
    {
        /// Weekly steps up to this date: where the margin period of risk and
        /// the one-year EEPE are decided.
        Time weekly_until = 1.0 / 12.0;
        /// Monthly steps up to this date, quarterly beyond.
        Time monthly_until = 2.0;
        /// When > 0, every date t of the grid brings its lagged date
        /// t - MPoR with it: collateralised exposure needs the value at both
        /// (risk/collateral.hpp). Set it to the CSA's margin period of risk.
        Time margin_period_of_risk = 0.0;
    };

    /**
     * @brief The dates at which exposure is measured: a regular grid that
     *        thins out with time, plus every event date of the trades
     *        (fixings, payments, exercise) up to the horizon.
     *
     * The value of a swap jumps at each payment: the grid has each event
     * date, the day before it and, with a margin period of risk, the last
     * day and the end of the period that follows it, during which the
     * collateral does not reflect the payment. Each side of a jump then
     * weighs what it lasts, not the step of the grid (#886).
     *
     * @param shape_times dates between two events where the exposure bends:
     *        on the grid as they are, without the day before each.
     * @return t_1 < ... < t_n = horizon, without today.
     * @throws InvalidInput unless horizon > 0.
     */
    std::vector<Time> exposure_grid(Time horizon, const std::vector<Time> &event_times,
                                    const ExposureGridSettings &settings = {},
                                    const std::vector<Time> &shape_times = {});

    /**
     * @brief A jump of the exchange rate or of the shares at the
     *        counterparty's default (#154 C1 and M5; blueprint/wp/23-xva.md
     *        §8 and §14): at its default time τ each spot S_k becomes
     *        S_k (1 + J_k), after the last margin call.
     *
     * Under the domestic pricing measure S_k still earns r − q_k on average,
     * so that before τ its drift carries −J_k λ(t), λ the counterparty's
     * hazard: dS/S = (r − q − J λ 1{t < τ}) dt + σ dW + J dN (Brigo, Pede &
     * Petrelli 2015, "Multi currency credit default swaps", arXiv:1512.07256,
     * §1.4, after Ehlers & Schönbucher 2006). λ is a known function of time
     * here, so the compensator is exact and costs nothing: the paths before τ
     * are those without the jump times exp(−J ∫_0^t λ) = S_C(t)^J, S_C the
     * survival curve.
     *
     * The options stay valued with Black's formula at the volatility of the
     * model, which is calibrated without a jump: neither the volatility nor
     * the value before τ is computed again for it.
     */
    struct JumpAtDefault
    {
        /// J_k > -1, one per asset of the engine (one with two currencies).
        std::vector<Real> sizes;
        /// The counterparty's survival curve, that of the adjustments.
        CreditCurve counterparty{0.0};
        /// false leaves the drift before the default as it is without the
        /// jump: what the compensator is measured against. The spots are then
        /// no longer martingales once discounted.
        bool compensated = true;
    };

    /// Where the pilot of the regressions starts under the historical
    /// measure, whose scenarios may go where the pricing measure does not
    /// (blueprint/wp/23-xva.md §20, A8). Nothing changes under the pricing
    /// measure.
    enum class PilotCoverage
    {
        /// Every path from N(0, s0²), s0 the smallest for which three
        /// standard deviations of the pilot cover four of the scenarios at
        /// every date. A starting state decays with the model's mean
        /// reversion, so the last dates can ask for an s0 that scatters the
        /// pilot far beyond the scenarios of all the others.
        OneDispersion,
        /**
         * The paths are dealt to the dates in turn: a path starts from the
         * law that covers the scenarios of its date (their mean and spread,
         * less what the pricing measure brings by then), and each date is
         * fitted on the paths, whichever date they were dealt to, that are
         * where its scenarios are -- widened by where the pricing measure
         * takes the scenarios of the dates before, which the rule fitted at
         * this date decides for.
         */
        PerDate
    };

    /// The rates SIMM's delta is a sensitivity to: the curve's zero rates, or
    /// the cash and par swap rates it is built from.
    enum class SimmRates
    {
        Zero,
        Market
    };

    struct ExposureSimulationSettings
    {
        std::size_t paths = 10000;
        std::uint64_t seed = 42;
        /// Also store the cash flows of each trade (they double the memory;
        /// the collateral model of lot X2 needs them).
        bool keep_cashflows = false;
        ExposureGridSettings grid;
        /// The cube takes trades × paths × dates × 8 bytes (twice that with
        /// cash flows). Above this limit simulate() refuses to run instead of
        /// exhausting a machine whose memory is shared. The pilot of the
        /// trades valued by regression counts against it too, with what
        /// their fits work in (FutureValue::fit_memory).
        std::size_t memory_limit_bytes = std::size_t{4} << 30;
        /**
         * @brief When set, the scenarios are drawn under the **historical**
         *        measure: the short rate follows these dynamics, estimated
         *        on its past (market/historical_rate_dynamics.hpp), from
         *        today's short rate.
         *
         * Each trade is still priced on each path by the risk-neutral model
         * — what it would be worth in that scenario is a market price. Only
         * the probability of the scenarios changes. The cube is then for
         * risk measures (PFE, EPE, EEPE), not for xVA.
         */
        std::optional<HistoricalRateDynamics> historical;
        /**
         * @brief The same for a netting set in two currencies (#154 M2): both
         *        short rates and the exchange rate follow these dynamics,
         *        from today's. Read by CrossCurrencyExposureEngine, which
         *        refuses `historical`; refused by the one-currency engine.
         *
         * With domestic dynamics equal to `historical` of a one-currency run,
         * a domestic trade has the same cube, bit for bit.
         */
        std::optional<HistoricalCurrencyDynamics> historical_currencies;
        /**
         * @brief Paths of the pilot simulation the regression-based trades
         *        are fitted on (lot X4); 0 picks four times the main paths,
         *        between 20 000 and 200 000. Ignored when every trade has a
         *        closed form.
         *
         * More than the main simulation, on purpose: a pilot path only
         * evaluates cash flows, and the noise of the fitted values — the
         * future cash flows of years are regressed on one number — is what
         * limits the accuracy of the exposure, not the bias of the basis.
         *
         * The pilot is independent of the main simulation (another seed)
         * and always drawn under the pricing measure. Under the historical
         * measure its paths start from a dispersed state, wide enough for
         * the fitted values to cover where the historical scenarios go:
         * a regression says nothing outside the range it was fitted on.
         */
        std::size_t pilot_paths = 0;
        /**
         * @brief Also compute ISDA SIMM (risk/simm.hpp) of the trades taken
         *        together, on every path at every date, received and posted:
         *        each trade gives its sensitivities in that scenario.
         *
         * Swaps, European and Bermudan swaptions (the latter on the CPU, from
         * tables: engines/xva/bermudan_sensitivities.hpp), and scripts, whose
         * sensitivities are regressed on the pilot as their value is
         * (ScriptExposureSettings::sensitivity_paths). simulate() refuses a
         * Bermudan valued by regression.
         */
        bool simm = false;
        /// What SIMM's delta is a sensitivity to. The methodology asks for
        /// Market (§22, risk/simm_market_rates.hpp), which runs on the CPU;
        /// Zero is what the margins were computed with before § #154 S2.
        SimmRates simm_rates = SimmRates::Zero;
        /// Also keep, for each option, the path of the underlying price P
        /// of its supervisory delta (ExposurePaths::option_underlying,
        /// FutureValue::underlying_price): what the capital projection
        /// takes the delta at future moneyness from (#154 B5). Computed on
        /// the CPU from the same draws when the values run on the GPU.
        bool option_underlying = false;
        /// The currency's SIMM group (§33 of the methodology); that of USD,
        /// EUR and GBP by default.
        simm::CurrencyGroup simm_currency_group = simm::CurrencyGroup::RegularWellTraded;
        /// The version of the methodology (risk/simm_parameters.hpp), kept in
        /// ExposurePaths::simm_version: a replay names the version it was
        /// recorded under.
        std::string simm_version = simm::default_version;
        /// Standard deviation of the state the pilot paths start from;
        /// unset is automatic: 0 under the pricing measure, what covers the
        /// scenarios under the historical one.
        std::optional<Real> pilot_dispersion;
        /// How the automatic dispersion covers the historical scenarios; not
        /// read when `pilot_dispersion` is given. PerDate is opt-in: it moves
        /// the PFE and EEPE of a netting set with a Bermudan or a script.
        PilotCoverage pilot_coverage = PilotCoverage::OneDispersion;
        /**
         * @brief Where the paths are valued (blueprint/wp/23-xva.md §14.11,
         *        lot X7). On the GPU every trade must be written in the terms of
         *        FutureValue::compile(): closed forms, and Bermudans, whose
         *        regressions are fitted on the CPU's pilot and evaluated on
         *        the card (#281 step 5). A trade replayed by a script stays on
         *        the CPU.
         *
         * Auto takes the GPU when a device is present and the simulation can
         * run there, the CPU otherwise, and says why in the result's
         * `device_note`. Gpu refuses to fall back.
         *
         * The scenarios are the CPU's (the same Philox draws); the values
         * agree to the last bits of exp and erfc, not bit for bit. The result
         * is the same bits on one card or two.
         */
        ComputeDevice device = ComputeDevice::Cpu;
        /// The cards a GPU run shares its paths between: the first
        /// `max_gpus` usable ones, all of them for 0.
        int max_gpus = 0;
        /// Logical blocks (2 048 paths) per GPU launch; 0 takes what half of
        /// the free device memory holds. The result does not depend on it.
        std::uint64_t gpu_blocks_per_launch = 0;
        /// Also value the trades with this jump at the counterparty's default
        /// (ExposurePaths::jump). It triples the memory, and is for
        /// CrossCurrencyExposureEngine alone: with one currency there is
        /// nothing to jump, and the one-currency engine refuses it.
        std::optional<JumpAtDefault> jump_at_default;
        /**
         * @brief Also keep the level of rates of each scenario, the
         *        zero-coupon rate of this tenor in years
         *        (ExposurePaths::rate_level): what
         *        XvaInputs::wrong_way_rates makes the hazard depend on (#154
         *        C2). One more matrix of paths × dates; nothing else of the
         *        cube moves. Computed on the CPU from the same draws when the
         *        values run on the GPU.
         *
         * With one factor every tenor is a line of the same state, of slope
         * G(t, t + tenor) / tenor: the tenor only sets the unit the
         * parameter is quoted in.
         */
        std::optional<Time> rate_level_tenor;
    };

    /// The level of rates at `t` as a line of the model's state x(t):
    /// -ln P(t, t + tenor) / tenor = at_zero + slope x.
    struct RateLevel
    {
        Real at_zero = 0.0, slope = 0.0;
        /// @throws InvalidInput unless the tenor is positive and finite.
        RateLevel(const HullWhiteCurveModel &model, Time t, Time tenor);
        Real operator()(Real x) const { return at_zero + slope * x; }
    };

    /**
     * @brief Wrong-way risk in the netting set's reduction (#281, end of lot
     *        G8; blueprint/wp/23-xva.md §20): the counterparty's hazard is
     *        exp(a(t) + b V(t)) on each path, V the netted trades' value
     *        before collateral, a(t) solved date by date so that the CDS
     *        of each period of the grid is repriced on the paths
     *        (risk/wrong_way_risk.hpp, Hull & White 2012; Gregory, The xVA
     *        Challenge, §17.6.3, gregory-2020-xva-challenge).
     *
     * With q_r the path's survival at reporting date r (q_{-1} = 1), the two
     * per-path sums
     *
     *   Σ_r α_r <D max(V, 0)>_r (q_{r-1} - q_r)   and   Σ_r β_r <D min(V, 0)>_r q_{r-1}
     *
     * over the reporting dates, <.>_r the mean over period r (period_mean(),
     * risk/xva.hpp), V the exposure after collateral and initial
     * margin. With α_r = -LGD_C S_I(t_{r-1}) and β_r = -LGD_I (S_I(t_{r-1}) -
     * S_I(t_r)) they are xva_report()'s CVA and DVA under wrong-way risk
     * (XvaInputs::wrong_way_b), path by path: their means and errors.
     */
    struct NettingSetWrongWay
    {
        /// Per unit of currency; 0 gives every path the market's survival.
        Real b = 0.0;
        /// The market survival a(t) is solved against.
        CreditCurve counterparty{0.0};
        /// Whether the sums' errors hold the noise of the calibration of
        /// a(t), solved on the same paths (#781), as xva_report()'s do with
        /// XvaInputs::hazard_noise_in_errors. false leaves them conditional
        /// on a(t). The values do not depend on it.
        bool hazard_noise_in_errors = true;
        /// Fills α and β, one value per reporting date.
        std::function<void(const std::vector<Time> &times, std::vector<Real> &on_positive,
                           std::vector<Real> &on_negative)>
            weights;
    };

    /**
     * @brief The regulatory capital of the netting set in the reduction (#281
     *        step 6; blueprint/wp/23-xva.md §20): projected_capital()
     *        (risk/capital.hpp) without the cube. KVA is what the bank asks
     *        for holding that capital over the life of the trades (Gregory,
     *        The xVA Challenge, §19, gregory-2020-xva-challenge).
     *
     * By SA-CCR each path's EAD is computed in the kernel, on V - C with the
     * path's initial margin (NettingSetRequest::margin_model) as NICA; by the
     * internal models method the capital is read off the expected exposures
     * the launch reduces anyway.
     */
    struct NettingSetCapital
    {
        /// The trades in the order of the netted ones. Its
        /// `option_underlying` is not read: the engine has the paths.
        CapitalInputs inputs;
        /// Take each option's supervisory delta at the path's own moneyness
        /// (ExposureSimulationSettings::option_underlying, #154 B5). False
        /// keeps today's.
        bool option_underlying = true;
        /// The weights k_r of the sum Σ_r k_r E[D K](t_r) over the reporting
        /// dates: with running_cost_weights() at the cost of capital, KVA.
        std::function<void(const std::vector<Time> &times, std::vector<Real> &on_capital)> weights;
    };

    /**
     * @brief Initial margin fitted on the run's own paths, on a device
     *        (#281): the margin xva_report() computes from the cube, for the
     *        netting set and, with the contributions, for each of the 2K
     *        subsets. The clean move over the margin period always counts
     *        the trades' flows, as on a cube that keeps them.
     */
    struct NettingSetMargin
    {
        /// The regression and today's amounts (risk/initial_margin.hpp).
        DimSettings settings;
        /// Today's amounts are the SIMM of today, received and posted
        /// (ExposureSimulationSettings::simm_version); `settings`' own are
        /// not read. Needs every trade in the netting set.
        bool anchored_on_simm = false;
        /// Besides, the netting set's margin is the SIMM of each path at the
        /// lagged date (the subsets keep the anchored regression).
        bool simm_per_path = false;
    };

    /// A netting set whose exposure is wanted without its cube
    /// (HullWhiteExposureEngine::simulate_netting_set).
    struct NettingSetRequest
    {
        /// The netted trades, as indices into the engine's; empty means all.
        std::vector<std::size_t> trades;
        /// The CSA, or none for an uncollateralised netting set. Its margin
        /// period of risk is put on the grid.
        std::optional<Csa> csa;
        /// The treatment of the flows of the margin period, and initial
        /// margin as profiles over the reporting dates. A margin that depends
        /// on the path is margin_fit or margin_model below, never the path
        /// amounts of these settings, which are laid out on a cube.
        CollateralSettings collateral;
        /**
         * @brief Optional weights a_r and b_r of the per-path sums
         *
         *   Σ_r a_r D max(V, 0)   and   Σ_r b_r D min(V, 0)
         *
         * over the reporting dates, which the function is called with:
         * it fills `on_positive` and `on_negative`, one value per date. With
         * a_r = -LGD × the default probability of (t_{r-1}, t_r] the first
         * sum is the CVA of the path; its mean is CVA and its dispersion the
         * Monte-Carlo error of CVA, correlations between dates included.
         */
        std::function<void(const std::vector<Time> &times, std::vector<Real> &on_positive,
                           std::vector<Real> &on_negative)>
            weights;
        /// Optional weights u_r of a second sum over the positive parts,
        /// Σ_r u_r D max(V, 0), one value per reporting date: with -LGD
        /// (S_C(t_{r-1}) - S_C(t_r)), the unilateral CVA (#281 step 7).
        std::function<void(const std::vector<Time> &times, std::vector<Real> &on_positive)> unilateral_weights;
        /// The PFE's quantile, and more quantiles of V(t) to report (each in
        /// (0, 1), increasing), as exposure_statistics() takes them.
        Real pfe_confidence = 0.95;
        std::vector<Real> quantile_levels;
        /**
         * @brief On a device: keep every path's value at every reporting date
         *        there, sorted, for the PFE and the quantiles (lot G3). One
         *        matrix of paths x dates; when it does not fit on the card
         *        the profiles come back without them and `device_note` says
         *        so. False skips it (a run of millions of paths for the
         *        profiles alone).
         */
        bool distribution = true;
        /**
         * @brief The share of each trade (lot G1, blueprint/wp/23-xva.md
         *        §20): its stand-alone and incremental sums and, without a
         *        CSA, its Euler share of the positive one -- with the CVA
         *        weights, the stand-alone, incremental and marginal CVA of
         *        xva_report(), with their errors. Needs `weights`, and no
         *        initial margin but `margin_fit`'s, which gives each subset
         *        its own. On a device the 2K subsets are netted in the same
         *        launch from each trade's values: no cube.
         */
        bool contributions = false;
        /**
         * @brief Optional weights of the running costs (#281 step 3,
         *        blueprint/wp/23-xva.md §20): c_r, d_r and e_r of the
         *        per-path sums
         *
         *   Σ_r c_r D max(U, 0),   Σ_r d_r D min(U, 0)   and   Σ_r e_r D C
         *
         * over the reporting dates, U the netting set's value after
         * variation margin and before any initial margin (segregated margin
         * funds nothing), C the collateral held (C(t - MPoR) plus the
         * independent amount; zero without a CSA). With
         * running_cost_weights() at the borrowing spread, the lending spread
         * and r_c - r: xva_report()'s FCA, FBA and ColVA, with their errors.
         * The function fills the three, one value per date (or leaves one
         * empty for zeros). On a device they are more sums of the same
         * launch.
         */
        std::function<void(const std::vector<Time> &times, std::vector<Real> &funding_positive,
                           std::vector<Real> &funding_negative, std::vector<Real> &collateral)>
            running_weights;
        /**
         * @brief Initial margin per path (#281 step 4, lot G8): a dynamic
         *        initial margin, fitted by fit_initial_margin() (or on any
         *        cube of the same grid and trades), received and posted on
         *        every path -- the same amount unless the model has an anchor
         *        for each side (DimSettings::im_today_posted) --, from the
         *        netting set's value at the lagged date. Needs the CSA; replaces the margin profiles of
         *        `collateral`; not with `contributions` (each subset would
         *        need its own model). On a device it is evaluated in the
         *        kernel: no cube.
         */
        std::optional<DynamicInitialMargin> margin_model;
        /// Or the margin fitted on this run's paths, which `contributions` go
        /// with; or the one another run fitted that way
        /// (NettingSetExposure::margin_table, on the same grid and trades,
        /// evaluated on these paths, historical ones included). Only one of
        /// the three. On a device alone: on the CPU, xva_report() reads the
        /// same margin off the cube.
        std::optional<NettingSetMargin> margin_fit;
        std::optional<InitialMarginTable> margin_table;
        /// With `margin_model` or `margin_fit`: weights m_r, one per reporting date, of the
        /// per-path sum Σ_r m_r D IM, IM the margin posted -- with running_cost_weights() at
        /// FS_B - s_IM, the MVA with its error.
        std::function<void(const std::vector<Time> &times, std::vector<Real> &on_margin)> margin_weights;
        /**
         * @brief Wrong-way risk (#281, end of lot G8): two more per-path
         *        sums, under the path's own survival. Under the pricing
         *        measure only. With `contributions`, each of the 2K subsets
         *        has its hazard driven by its own value and its own a(t), as
         *        xva_report() does, and the trades' rows are read off these
         *        sums; without a CSA each trade's Euler share is taken with
         *        the netting set's survival held, and the shares add up to
         *        the wrong-way CVA (#781). On a device a(t) is solved there,
         *        on all the paths, before the netting set's launch: no
         *        cube; the calibration's noise is a backward pass there too.
         */
        std::optional<NettingSetWrongWay> wrong_way;
        /// Regulatory capital and its cost (#281 step 6). Under the pricing
        /// measure only, and with initial margin as a model, not as profiles.
        std::optional<NettingSetCapital> capital;
        /// On a device or not at all, distribution included: throws
        /// gpu::GpuUnavailable where the run would otherwise fall back to the
        /// CPU's cube or come back without the PFE. For a caller that has its
        /// own use of the cube (engines/xva/netting_set_report.hpp).
        bool device_only = false;
    };

    /// The exposure of a netting set, reduced over the paths.
    struct NettingSetExposure
    {
        /// On the reporting dates. Reduced on a device it has no PFE when
        /// the distribution was not kept (NettingSetRequest::distribution).
        ExposureStatistics statistics;
        /// The two weighted sums of NettingSetRequest::weights.
        Estimate weighted_positive, weighted_negative;
        /// The sum of NettingSetRequest::unilateral_weights.
        Estimate weighted_unilateral;
        /// Quantity × value today of each trade of the engine, netted here or
        /// not, and its Monte-Carlo error (0 for a closed form).
        std::vector<Real> trade_values_today, trade_values_today_error;
        /// Paths of the pilot of the trades valued by regression (0: none).
        std::size_t pilot_paths = 0;
        /// With NettingSetRequest::contributions: one row per netted trade,
        /// the CVA fields read off the positive sums (the wrong-way ones
        /// with NettingSetRequest::wrong_way).
        std::vector<TradeContribution> contributions;
        /// The sums of NettingSetRequest::running_weights: the two funding
        /// sums (FCA and FBA), their sum path by path (FVA: its error is the
        /// pair's, smaller than the two added, cost and benefit coming from
        /// opposite scenarios), and the collateral's (ColVA). Zero without
        /// the weights.
        Estimate funding_positive, funding_negative, funding, weighted_collateral;
        /// With NettingSetRequest::margin_model: the margin received today,
        /// its E[D IM] per reporting date with its error and its E[IM]; the
        /// margin posted today and its E[IM] (the received one's times the
        /// ratio of today's amounts); and the sum over the margin posted (the
        /// MVA, with the margin weights).
        Real initial_margin_today = 0.0, initial_margin_posted_today = 0.0;
        std::vector<Real> discounted_expected_initial_margin, discounted_expected_initial_margin_error,
            expected_initial_margin, expected_initial_margin_posted;
        Estimate weighted_margin;
        /// With NettingSetRequest::margin_fit: the errors of E[IM], received
        /// and posted, the fit's noise included; the fitted model; and the
        /// SIMM of today its amounts come from, with its version.
        std::vector<Real> expected_initial_margin_error, expected_initial_margin_posted_error;
        InitialMarginTable margin_table;
        std::optional<simm::TwoSidedMargin> simm_today;
        std::string simm_version;
        /// With NettingSetRequest::wrong_way: its two sums (CVA and DVA
        /// under wrong-way risk with the weights of the report), and the
        /// netting set's a(t) on the simulation grid (empty when b = 0).
        Estimate wrong_way_positive, wrong_way_negative;
        std::vector<Real> wrong_way_a;
        /// With NettingSetRequest::capital: the projection, and its weighted
        /// sum (the KVA) with its error by batch means, as xva_report()'s.
        std::optional<CapitalProfile> capital;
        Estimate weighted_capital;
        std::size_t paths = 0;
        /// "cpu" or "gpu", how many cards, and why the CPU when the request
        /// left the choice.
        std::string device = "cpu";
        int gpus = 0;
        std::string device_note;
    };

    /**
     * @brief Exposure engine under one-factor Hull-White
     *        (blueprint/wp/23-xva.md §13.3, lot X1).
     *
     * The algorithm of Gregory's exposure chapter (and Pykhtin & Zhu 2007):
     * simulate the risk factor on a grid of dates, reprice every trade at
     * every date on every path. Here the factor is the Hull-White state
     * x(t) = r(t) - f(0, t), and repricing is exact (ADR-X1).
     *
     * **Measure.** x is simulated with its exact Gaussian transitions under
     * the T*-forward measure, T* the last date of the grid: the numeraire
     * P(t, T*) is a closed form of x(t), so the discounted exposure
     *
     *   EE*(t) = E^Q[D(t) max(V(t), 0)] = P(0, T*) E^{T*}[max(V(t), 0) / P(t, T*)]
     *
     * needs no simulated bank account and has no time-discretisation error.
     *
     * With `ExposureSimulationSettings::historical` the same state is driven
     * by the real-world dynamics of the short rate instead, x(t) = r(t) -
     * f(0, t), and nothing is discounted: scenarios for risk measures.
     *
     * **Reproducibility.** Draw j of path p is a pure function of
     * (seed, p, j) (Philox, as the GPU engines): the cube is the same, bit
     * for bit, on one thread or on fifty.
     *
     * The engine does not know what a swap is: it only sees FutureValue.
     * The model must outlive the engine.
     */
    class HullWhiteExposureEngine
    {
      public:
        explicit HullWhiteExposureEngine(const HullWhiteCurveModel &model);

        /// Adds a trade; a negative quantity is the opposite position (a
        /// sold swaption). Returns the index of the trade in the cube.
        /// @throws UnsupportedInstrument if the instrument has no future
        ///         value under this model.
        std::size_t add(const Instrument &instrument, Real quantity = 1.0);
        std::size_t add(std::unique_ptr<FutureValue> trade, Real quantity = 1.0);

        std::size_t trades() const { return trades_.size(); }

        /// The grid simulate() will use: exposure_grid() over the longest
        /// trade, with the event dates of all of them.
        std::vector<Time> grid(const ExposureGridSettings &settings = {}) const;

        /**
         * @brief Runs the simulation.
         * @param pool worker threads; nullptr runs on the calling thread.
         * @throws InvalidInput without any trade, with zero paths, or when
         *         the cube would exceed settings.memory_limit_bytes.
         */
        ExposurePaths simulate(const ExposureSimulationSettings &settings = {},
                               ThreadPool *pool = nullptr);

        /**
         * @brief Exposure of one netting set, collateralised or not, without
         *        keeping the cube: the trades are netted, the CSA applied and
         *        the profiles reduced path by path.
         *
         * On the GPU everything happens on the device and only the profiles
         * come back: the number of paths is bounded by neither the host's
         * memory nor the copy. On the CPU it is simulate(), collateralise()
         * and exposure_statistics() in a row — the reference the device is
         * tested against.
         *
         * @throws InvalidInput on an initial margin without a CSA or given
         *         per path, on a trade index out of range or repeated.
         */
        NettingSetExposure simulate_netting_set(ExposureSimulationSettings settings,
                                                const NettingSetRequest &request,
                                                ThreadPool *pool = nullptr);

        /**
         * @brief A dynamic initial margin for simulate_netting_set() (#281
         *        step 4): DynamicInitialMargin::fit() on a pilot cube of
         *        `pilot_paths` paths (0: the run's, between 10 000 and
         *        20 000), drawn on a stream the run never draws (the seed's
         *        complement) with the CSA's margin period on the grid and
         *        the cash flows kept. On the settings' device.
         *
         * @throws InvalidInput as fit() and simulate() do.
         */
        DynamicInitialMargin fit_initial_margin(ExposureSimulationSettings settings, const Csa &csa,
                                                const std::vector<std::size_t> &trades,
                                                const DimSettings &margin = {}, std::size_t pilot_paths = 0,
                                                ThreadPool *pool = nullptr);

        /**
         * @brief CVA, DVA, FCA and FBA of the netting set of all the trades,
         *        and their sensitivities to every input, by adjoint
         *        differentiation (engines/xva/xva_risks.hpp, lot X8).
         *
         * `settings` gives the paths, the seed and the grid; the CSA's margin
         * period of risk is put on the grid.
         *
         * @throws InvalidInput when a trade is valued by regression, when the
         *         model has two curves, or under the historical measure.
         */
        XvaRisks xva_risks(ExposureSimulationSettings settings, const XvaRiskInputs &inputs,
                           ThreadPool *pool = nullptr);

        /// The same estimator in plain doubles, without sensitivities: what
        /// xva_risks() is checked against by finite differences, and what its
        /// cost is measured against.
        XvaValues xva_values(ExposureSimulationSettings settings, const XvaRiskInputs &inputs,
                             ThreadPool *pool = nullptr);

        /**
         * @brief The pilot paths simulate() would fit its regressions on,
         *        with the sensitivities their pathwise differentials need
         *        (engines/xva/pilot_targets.hpp): the same paths, bit for
         *        bit. The trades are bound to the grid; none is fitted.
         */
        PilotPaths simulate_pilot(const ExposureSimulationSettings &settings = {});

        /// Paths of the pilot: settings.pilot_paths, or four times the main
        /// simulation's, between 20 000 and 200 000.
        static std::size_t pilot_paths(const ExposureSimulationSettings &settings);

        /**
         * @brief Lower and upper bounds of the price today of the
         *        early-exercise trade `trade`, under the very rule
         *        simulate(settings) fits (engines/xva/exercise_dual.hpp,
         *        Andersen & Broadie 2004): how far from optimal the holder
         *        of the simulated exposure is. For one unit; the paths are
         *        drawn under the pricing measure whatever the settings'.
         *
         * Opt-in: a nested simulation, seconds to minutes; nothing else of
         * the engine runs it.
         *
         * @throws InvalidInput for a trade without a fitted exercise rule.
         */
        ExerciseDualBound exercise_bounds(std::size_t trade, const ExposureSimulationSettings &settings = {},
                                          const ExerciseDualSettings &dual = {}, ThreadPool *pool = nullptr);

        /**
         * @brief How far the regressions simulate(settings) fits put the CVA
         *        of the netting set without a CSA from its value
         *        (engines/xva/regression_certificate.hpp, #947): the bias of
         *        Σ_i a_i E[D(t_i) V(t_i)⁺], which the simulation's error bar
         *        does not show.
         *
         * Opt-in: a nested simulation, to run on a new product or a new
         * regression; nothing else of the engine runs it.
         *
         * @param weights fills a_i, one per date of the grid it is given: with
         *        −LGD × the default probability of (t_{i−1}, t_i], CVA.
         * @throws InvalidInput when no trade is valued by regression, or under
         *         the historical measure: an adjustment is a price.
         */
        RegressionCertificate
        certify_regression(const std::function<void(const std::vector<Time> &times, std::vector<Real> &on_positive)> &weights,
                           const ExposureSimulationSettings &settings = {},
                           const RegressionCertificateSettings &certificate = {}, ThreadPool *pool = nullptr);

        /// Standard deviation of the pilot's starting state in the last
        /// simulate(): 0 unless the main simulation ran under the historical
        /// measure with a trade valued by regression. With
        /// PilotCoverage::PerDate, the largest of the dates'.
        Real pilot_dispersion() const { return pilot_dispersion_; }

      private:
        struct Trade
        {
            std::unique_ptr<FutureValue> value;
            Real quantity;
        };

        /// How the state moves on the grid: under the simulation's measure,
        /// and under the pricing measure (the pilot's, always).
        struct Dynamics
        {
            xva::StateDynamics main;
            xva::StateDynamics pricing;
        };

        /// The grid, the trades bound to it, and the dynamics: fills the
        /// dates, the measure and the discount factors of `out`.
        Dynamics prepare(const ExposureSimulationSettings &settings, ExposurePaths &out);

        /// Draws the pilot under the pricing measure and sets
        /// pilot_dispersion_.
        PilotPaths draw_pilot(const ExposureSimulationSettings &settings, const Dynamics &dynamics,
                              const std::vector<Time> &times, std::size_t paths);

        /// tabulate(), then fits the trades valued by regression on a pilot of their own,
        /// unless they still hold that very fit; `matrices`: how many
        /// matrices of paths × dates the caller will add to it under the
        /// memory limit. Returns the pilot's paths, 0 without such a trade.
        std::size_t fit_regressions(const ExposureSimulationSettings &settings, const Dynamics &dynamics,
                                    const std::vector<Time> &times, std::size_t matrices);

        /// Tells the trades valued on nodes where the scenarios go.
        void tabulate(const Dynamics &dynamics);

        /// True when the run can go to the device. Otherwise `note` says why
        /// — or, for a run that insisted on the GPU, the reason is thrown.
        /// `simm`: SIMM on every path is asked for.
        bool device_can_run(const ExposureSimulationSettings &settings, bool simm, std::string &note) const;

        /// ISDA SIMM of the trades taken together, today.
        /// @throws InvalidInput when a trade cannot give its sensitivities.
        simm::TwoSidedMargin simm_margin_today(const simm::MarginTable &table, SimmRates rates) const;

        /// The trades in the device's terms: bound, and fitted.
        xva::ExposureProgram compiled() const;

        /// What a run of xva_risks() or xva_values() is set up with
        /// (src/engines/xva/xva_risks.cpp).
        struct RiskRun;
        void prepare_risk_run(ExposureSimulationSettings &settings, const XvaRiskInputs &inputs,
                              RiskRun &run, bool slopes, ThreadPool *pool);

        const HullWhiteCurveModel &model_;
        std::vector<Trade> trades_;
        Real pilot_dispersion_ = 0.0;
        /// The grid the trades are bound to; empty after add().
        std::vector<Time> bound_;
        /// What the pilot the trades are fitted on was drawn with, on that
        /// grid, and its dispersion.
        struct PilotKey
        {
            std::size_t paths = 0;
            std::uint64_t seed = 0;
            std::optional<Real> dispersion;
            PilotCoverage coverage = PilotCoverage::OneDispersion;
            std::optional<std::array<Real, 3>> historical;
            /// Whether the fits hold the sensitivities too.
            bool sensitivities = false;
            bool operator==(const PilotKey &) const = default;
        };
        std::optional<std::pair<PilotKey, Real>> fitted_;
    };

} // namespace quantModeling

#endif // QM_ENGINES_XVA_EXPOSURE_ENGINE_HPP
