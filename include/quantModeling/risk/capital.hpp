#ifndef QM_RISK_CAPITAL_HPP
#define QM_RISK_CAPITAL_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/capital_path.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/initial_margin.hpp"
#include "quantModeling/risk/regulatory/ba_cva.hpp"
#include "quantModeling/risk/regulatory/sa_ccr.hpp"

#include <optional>
#include <utility>
#include <vector>

namespace quantModeling
{
    class ThreadPool;

    /**
     * @file capital.hpp
     * @brief The regulatory capital a netting set will tie up over its life,
     *        projected on the simulated paths — what KVA charges for
     *        (blueprint/wp/23-xva.md §11.7, lot X5; Green, Kenyon & Dennis
     *        2014).
     *
     * Two charges, both proportional to the SA-CCR exposure at default:
     *
     *   K(t) = K_IRB(PD, LGD, M(t)) EAD(t)          default risk (CRE31)
     *        + DS (RW / alpha) M(t) DF(M(t)) EAD(t)  CVA risk, reduced BA-CVA (MAR50)
     *
     * At a future date t the SA-CCR add-on depends on the trades that are
     * left — their remaining maturities, the same on every path — while the
     * replacement cost and the multiplier depend on the path's value. So
     * EAD(t) is computed path by path from the cube, with add-ons computed
     * once per date on the **aged** trades.
     *
     * The supervisory delta of an option (CRE52.40) takes the underlying
     * price P of the date the add-on is computed at: when the caller gives
     * the path of P (CapitalInputs::option_underlying, item B5 of
     * blueprint/wp/23-xva.md §20), the add-on is computed path by path, with
     * each path's P and the exercise date T still to run; past its last
     * exercise date a European is carried as its underlying where it ended
     * in the money and is gone where it did not. Without that path the
     * option keeps today's moneyness and, past its last exercise date, is
     * carried as its underlying swap, as if exercised. The market-risk
     * capital of the hedges is in risk/cva_hedges.hpp, the leverage ratio in
     * risk/leverage.hpp: neither is in the figures below.
     *
     * **The internal models method** (CRE53) is the other way to the
     * exposure at default: EAD = alpha × Effective EPE, read off the
     * simulated exposure itself. It needs no regulatory description of the
     * trades — the simulation is the description — which is what a trade
     * written as a payoff script has (Andreasen & Savine: the cash flows are
     * the one representation every calculation is run on, capital included).
     */

    /// How the exposure at default of the netting set is measured.
    enum class ExposureMethod
    {
        /// The standardised approach (CRE52): replacement cost and add-ons,
        /// from a supervisory description of each trade.
        SaCcr,
        /// The internal models method (CRE53): alpha × Effective EPE of the
        /// simulated exposure. CapitalInputs::trades is not read.
        InternalModel
    };

    /// What the internal models method takes for the exposure at default of a
    /// future date t (#154 K2). Today's is the same either way.
    enum class FutureExposure
    {
        /// The Effective EPE of the profile expected today, read from t on:
        /// one number for every scenario.
        ExpectedProfile,
        /// The Effective EPE of the year after t as seen from where each path
        /// is at t, by regression (path_by_path_capital in capital.cpp).
        PathByPath
    };

    /// Alpha of the internal models method (CRE53.14).
    inline constexpr Real internal_model_alpha = 1.4;

    /// What the internal models method reads off an exposure profile.
    struct InternalModelExposure
    {
        /// The average over the first year (or the life left, if shorter) of
        /// Effective EE, the running maximum of EE (CRE53.12-13).
        Real effective_epe = 0.0;
        /// M of CRE53.20, floored at one year and **not** capped: the
        /// default-risk charge caps it at five years, BA-CVA does not
        /// (MAR50.15).
        Time effective_maturity = 1.0;

        Real ead() const { return internal_model_alpha * effective_epe; }
    };

    /**
     * @brief Effective EPE and effective maturity of a netting set, seen
     *        from the date `from`, by the formulas of CRE53:
     *
     *   Effective EE(t_k) = max(Effective EE(t_{k-1}), EE(t_k)),
     *   Effective EPE = Σ_{t_k <= 1y} Effective EE(t_k) Δt_k / min(1y, life left),
     *   M = [Σ_{<= 1y} Effective EE Δt df + Σ_{> 1y} EE Δt df] / Σ_{<= 1y} Effective EE Δt df,
     *
     * with times counted from `from`, df the discount factor from `from`, and
     * Effective EE starting from the current exposure.
     *
     * @param times            t_1 < ... < t_n, the dates of the profile.
     * @param ee               undiscounted expected exposure at each date.
     * @param discount         P(0, t_k).
     * @param from             today (0) or a later date; dates up to it are
     *                         ignored.
     * @param current_exposure the exposure at `from`: max(V, 0) today.
     * @throws InvalidInput on sizes that do not match or a negative exposure.
     */
    InternalModelExposure internal_model_exposure(const std::vector<Time> &times,
                                                  const std::vector<Real> &ee,
                                                  const std::vector<Real> &discount, Time from,
                                                  Real current_exposure);

    /**
     * @brief The path of an option's underlying price P (CRE52.40: spot,
     *        forward...), for the supervisory delta at future moneyness
     *        (#154 B5).
     */
    struct OptionUnderlyingPaths
    {
        /// P at (path p, date i), at `p * dates + i` like the cube; the
        /// same quantity as OptionTerms::underlying_price (a forward swap
        /// rate for a swaption, the spot or forward for an equity option).
        std::vector<Real> values;
        /// Read the exercise state of each path off its moneyness at the
        /// last exercise date: true for a European, exercised exactly when
        /// it ends in the money. False keeps carrying an expired option as
        /// its underlying on every path, as for a Bermudan, which may have
        /// been exercised before its last date.
        bool exercise_by_moneyness = true;
        /// One date per path for an option settled in cash that can be
        /// exercised early (ExposurePaths::option_exercised_at): from that
        /// date the trade is gone, and adds nothing. Empty: no such option.
        std::vector<Time> exercised_at{};
    };

    /// The state of an option's underlying on one path, at one date.
    struct OptionPathState
    {
        /// P at the date.
        Real underlying = 0.0;
        /// P at the option's last exercise date, or the last grid date
        /// before it (today's P when there is none). Read only past it.
        Real underlying_at_exercise = 0.0;
        /// See OptionUnderlyingPaths::exercise_by_moneyness.
        bool exercise_by_moneyness = true;
        /// Exercised early and settled in cash, at or before the date.
        bool settled = false;
    };

    struct CapitalTerms
    {
        ExposureMethod method = ExposureMethod::SaCcr;
        /// The SA-CCR description of each netted trade **as of today**; not
        /// read by the internal models method.
        std::vector<sa_ccr::Trade> trades;
        /// The margin agreement, when the counterparty posts variation
        /// margin; its NICA is the independent amount (the initial margin of
        /// a path is added to it).
        std::optional<sa_ccr::MarginAgreement> margin;
        /// Internal models method only: how the EAD of a future date is
        /// taken (#154 K2).
        FutureExposure future_exposure = FutureExposure::ExpectedProfile;
        /// Fill CapitalProfile::discounted_capital_paths.
        bool keep_paths = false;

        /// One-year probability of default of the counterparty, before the
        /// floor of 0.05 % (CRE32.4).
        Real pd = 0.0;
        /// Regulatory loss given default: 40 % for a senior unsecured claim
        /// on a corporate under the foundation approach, 45 % on a financial
        /// institution (CRE32.6).
        Real lgd = 0.40;
        /// Asset correlation × 1.25 (CRE31.7).
        bool large_financial = false;

        /// The counterparty's row and column in the BA-CVA risk weights
        /// (MAR50.16).
        ba_cva::Sector sector = ba_cva::Sector::Other;
        ba_cva::CreditQuality quality = ba_cva::CreditQuality::HighYieldOrNotRated;
    };

    /// The terms, and what is known of each path: as many numbers as a cube of
    /// the options, which a batch of paths copies its own rows of.
    struct CapitalInputs : CapitalTerms
    {
        /**
         * @brief Empty, or one entry per trade (same order as `trades`):
         *        the path of the underlying price of an option, empty for a
         *        linear trade or an option left at today's moneyness. When
         *        any is given, the SA-CCR add-on of a future date is
         *        computed on each path (#154 B5). Not read by the internal
         *        models method.
         */
        std::vector<std::optional<OptionUnderlyingPaths>> option_underlying;

        /**
         * @brief Under FutureExposure::PathByPath with collateral: the value
         *        of the netted trades **before** collateral, at `p * dates +
         *        i` like the cube, one more regressor. The cube holds V - C,
         *        the move of the margin period, which does not say whether an
         *        option was exercised or where a second factor stands. Empty:
         *        the cube's own value alone (no CSA).
         */
        std::vector<Real> value_before_collateral;
    };

    struct CapitalProfile
    {
        std::vector<Time> times;
        /// Today's figures.
        Real ead_today = 0.0;
        Real default_capital_today = 0.0;
        Real cva_capital_today = 0.0;
        /// E[EAD(t)], under the t-forward measure like the exposure profiles.
        std::vector<Real> expected_ead;
        /**
         * @brief Monte-Carlo standard error of `expected_ead`, date by date
         *        (item P1 of blueprint/wp/23-xva.md §20). Under SA-CCR the
         *        EAD is a function of each path: the error of the mean of
         *        D(t) EAD(t) over the paths, divided by P(0, t). Under the
         *        internal models method it is a function of the whole
         *        expected profile (the Effective EPE of the year ahead): by
         *        batch means (error_batches()), like the Effective EPE's.
         *        Conditional on any initial margin model.
         */
        std::vector<Real> expected_ead_error;
        /// E[D(t) K(t)], by charge and in total: what KVA integrates.
        std::vector<Real> discounted_default_capital;
        std::vector<Real> discounted_cva_capital;
        std::vector<Real> discounted_capital;
        /**
         * @brief With CapitalInputs::keep_paths, D(t_i) K(t_i) on path p at
         *        `p * times.size() + i`, of mean `discounted_capital` (to
         *        rounding): what a KVA weighted by each path's own survival
         *        reads (#154 C5). Empty otherwise.
         *
         * The capital of a scenario under SA-CCR and
         * FutureExposure::PathByPath; under ExpectedProfile the one amount
         * of the date, discounted along the path (over the sample's mean
         * discount weight, so that the mean is the profile's).
         */
        std::vector<Real> discounted_capital_paths;
        /// Whether the figures of today, and of each date, are those of the
        /// stressed calibration (greater_of_calibrations()); empty when there
        /// is none.
        bool stressed_today = false;
        std::vector<bool> stressed;
    };

    /// The PD floor of CRE32.4.
    inline constexpr Real irb_pd_floor = 0.0005;

    /**
     * @brief Capital per unit of an internal model's EAD, default risk and
     *        CVA, for an effective maturity: the default charge caps it at
     *        five years, BA-CVA does not, and an internal model's EAD is not
     *        discounted again (MAR50.15). Both are affine in the maturity, the
     *        default one up to its cap, the CVA one proportional.
     */
    std::pair<Real, Real> internal_model_rates(const CapitalTerms &terms, Time maturity);

    /**
     * @brief A trade as SA-CCR sees it `t` years from now: maturities and the
     *        option's exercise date shortened by t. Empty once the trade has
     *        matured. An option past its last exercise date is its
     *        underlying, in the direction the option gave.
     */
    std::optional<sa_ccr::Trade> aged_trade(const sa_ccr::Trade &trade, Time t);

    /**
     * @brief The same trade on one path (#154 B5): an option still to be
     *        exercised takes the path's underlying price P in its
     *        supervisory delta (CRE52.40), with T the time left to its last
     *        exercise date (CRE52.42). Where P + λ <= 0 the delta is its
     *        limit: a call is worth no effective notional (the trade is
     *        dropped), a put is its underlying, short the risk factor when
     *        bought. Past its last exercise date, under
     *        OptionPathState::exercise_by_moneyness, the option is its
     *        underlying where P ended in the money (above the strike for a
     *        call, below for a put) and is gone otherwise. A linear trade
     *        is aged_trade(trade, t).
     */
    std::optional<sa_ccr::Trade> aged_trade(const sa_ccr::Trade &trade, Time t,
                                            const OptionPathState &state);

    /**
     * @brief The effective maturity of the netting set at t: the
     *        notional-weighted remaining maturity of its trades (CRE32.49),
     *        floored at one year (CRE32.46). The five-year cap of CRE32.46
     *        applies to the default-risk charge, not to BA-CVA (MAR50.15):
     *        the caller applies it. Zero when no trade is left.
     */
    Time effective_maturity(const std::vector<sa_ccr::Trade> &trades, Time t);

    /**
     * @brief Projects the capital of one netting set.
     *
     * @param netting_set a cube holding one "trade", the value of the netting
     *        set net of the variation margin held (V - C): the trades netted
     *        when there is no CSA, collateralise() without initial margin
     *        when there is one.
     * @param margin_received the initial margin held on each path, when
     *        there is one: it counts as collateral (it lowers V - C) and as
     *        NICA.
     *
     * Under the internal models method the exposure of a future date t is, by
     * default, alpha × the Effective EPE of the profile **from t on**,
     * starting from the expected exposure at t: the same number in every
     * scenario. The exposure a bank would compute at t depends on where the
     * market is by then. FutureExposure::PathByPath estimates that one, by
     * regression on the paths themselves instead of a simulation inside each
     * scenario. With E the exposure of a path and X the path's state at t,
     *
     *   EE(t_k | X) = E[D(t, t_k) E(t_k) | X] / P(t, t_k | X)   for t_k <= t + 1y,
     *
     * numerator and denominator each fitted on X, date by date; the Effective
     * EE of the path is the running maximum over k of these **conditional
     * expectations**, from the path's own exposure at t. The maximum is taken
     * after the expectation, as in CRE53.12: regressing the largest exposure
     * of the year on X instead would give E[max], which is larger. The
     * numerator of the effective maturity beyond the year is linear in the
     * exposures and takes one regression.
     *
     * X is the logarithm of the discount weight, which is the rate state of
     * the Hull-White engines up to an affine map, with V - C and, when given,
     * CapitalInputs::value_before_collateral. What is approximated: a
     * quadratic in each of four buckets of the rate state; a state that says
     * nothing of the coupons already fixed nor, with a second factor, of
     * more than its effect on V; and the running maximum of fitted values,
     * whose noise can only raise it (a bias in the number of paths). A
     * maximum of conditional expectations is on average at least the maximum
     * of their expectations: the expected EAD is above the default's. The
     * default risk charge need not be: its five-year cap on the maturity then
     * binds path by path.
     *
     * One calibration only: the stressed one of CRE53.7 is another cube, and
     * greater_of_calibrations() takes the larger.
     *
     * @param errors false leaves `expected_ead_error` at zero, for a caller
     *        that batches the paths itself.
     * @param pool worker threads for the dates of PathByPath; the numbers do
     *        not depend on it.
     * @throws InvalidInput on a cube with several trades or under the
     *         historical measure, a PD outside [0, 1), an LGD outside [0, 1],
     *         PathByPath under SA-CCR (whose EAD is path by path already), or
     *         whatever SA-CCR rejects in the trades.
     */
    CapitalProfile projected_capital(const ExposurePaths &netting_set, const CapitalInputs &inputs,
                                     const InitialMargin *margin_received = nullptr, bool errors = true,
                                     ThreadPool *pool = nullptr);

    /**
     * @brief The larger of the capital under the current and under the
     *        stressed calibration of the exposure model (CRE53.7, #154 K1),
     *        today and at each date.
     *
     * What the rule compares is the **default risk** capital requirement of
     * the whole portfolio, the CVA charge left out, and not counterparty by
     * counterparty. The calibration that wins gives all the figures of the
     * date, the CVA charge included: BA-CVA takes the EAD "calculated in the
     * same way as the bank calculates it for minimum capital requirements for
     * CCR" (MAR50.15). Equal: the current one. Here the portfolio is the one
     * netting set; a bank would decide once for all its counterparties.
     *
     * @throws InvalidInput on two profiles that are not on the same dates.
     */
    CapitalProfile greater_of_calibrations(const CapitalProfile &current, const CapitalProfile &stressed);

    // ── From a reduction, without the cube (#281 step 6) ─────────────────

    /**
     * @brief projected_capital() under the internal models method from the
     *        expected exposures alone: the method reads nothing else.
     *
     * @param ee               EE(t_k), undiscounted, net of all collateral.
     * @param batch_ee         the same profile on each of the
     *        error_batches() batches of paths, for `expected_ead_error`.
     * @param exposure_today   max(V - C - IM, 0) today.
     * @throws InvalidInput as projected_capital().
     */
    CapitalProfile internal_model_capital(const std::vector<Time> &times, const std::vector<Real> &discount,
                                          const std::vector<Real> &ee,
                                          const std::vector<std::vector<Real>> &batch_ee, Real exposure_today,
                                          const CapitalInputs &inputs);

    /**
     * @brief The SA-CCR projection as arrays a path is evaluated on
     *        (risk/capital_path.hpp, capital_path_ead()): the same EAD as
     *        projected_capital() on the paths of the same cube.
     *
     * @param inputs     `option_underlying` is not read.
     * @param times      the reporting dates.
     * @param on_path    one entry per trade: the option's index among those
     *        whose P the path gives, or -1 for a trade that is the same on
     *        every path. As OptionUnderlyingPaths::exercise_by_moneyness, a
     *        path's option is exercised where it ends in the money.
     * @param exercise_date per trade read on the path: the index of the last
     *        reporting date on or before its last exercise date, where P
     *        decides the exercise (-1: today's price does). Filled.
     * @throws InvalidInput as projected_capital(), and on a path-dependent
     *         trade that is not an interest rate option.
     */
    CapitalPathTable sa_ccr_path_table(const CapitalInputs &inputs, const std::vector<Time> &times,
                                       const std::vector<int> &on_path, std::vector<int> &exercise_date);

    /// Today's EAD and capital, on V - C before initial margin and the margin
    /// held: fills the three `_today` fields. SA-CCR only.
    void sa_ccr_capital_today(CapitalProfile &profile, const CapitalInputs &inputs, Real value_minus_collateral,
                              Real margin_held);

} // namespace quantModeling

#endif // QM_RISK_CAPITAL_HPP
