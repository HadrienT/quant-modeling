#ifndef QM_RISK_CAPITAL_HPP
#define QM_RISK_CAPITAL_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/capital_path.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/initial_margin.hpp"
#include "quantModeling/risk/regulatory/ba_cva.hpp"
#include "quantModeling/risk/regulatory/sa_ccr.hpp"

#include <optional>
#include <vector>

namespace quantModeling
{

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
     * capital of the hedges and the leverage ratio are left out.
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

    struct CapitalInputs
    {
        ExposureMethod method = ExposureMethod::SaCcr;
        /// The SA-CCR description of each netted trade **as of today**; not
        /// read by the internal models method.
        std::vector<sa_ccr::Trade> trades;
        /// The margin agreement, when the counterparty posts variation
        /// margin; its NICA is the independent amount (the initial margin of
        /// a path is added to it).
        std::optional<sa_ccr::MarginAgreement> margin;
        /**
         * @brief Empty, or one entry per trade (same order as `trades`):
         *        the path of the underlying price of an option, empty for a
         *        linear trade or an option left at today's moneyness. When
         *        any is given, the SA-CCR add-on of a future date is
         *        computed on each path (#154 B5). Not read by the internal
         *        models method.
         */
        std::vector<std::optional<OptionUnderlyingPaths>> option_underlying;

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
    };

    /// The PD floor of CRE32.4.
    inline constexpr Real irb_pd_floor = 0.0005;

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
     * Under the internal models method the exposure of a future date t is
     * alpha × the Effective EPE of the profile **from t on**, starting from
     * the expected exposure at t: the same number in every scenario. The
     * exposure a bank would compute at t depends on where the market is by
     * then, which only a simulation inside each scenario would give; the
     * expected profile is the usual stand-in. The stressed calibration the
     * rule also asks for (CRE53.7) is not run.
     * @throws InvalidInput on a cube with several trades or under the
     *         historical measure, a PD outside [0, 1), an LGD outside [0, 1],
     *         or whatever SA-CCR rejects in the trades.
     */
    CapitalProfile projected_capital(const ExposurePaths &netting_set, const CapitalInputs &inputs,
                                     const InitialMargin *margin_received = nullptr);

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
