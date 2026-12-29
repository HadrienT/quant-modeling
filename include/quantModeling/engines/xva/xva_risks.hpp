#ifndef QM_ENGINES_XVA_XVA_RISKS_HPP
#define QM_ENGINES_XVA_XVA_RISKS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/collateral_path.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/initial_margin.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/**
 * @file xva_risks.hpp
 * @brief The sensitivities of CVA, DVA, FVA, MVA and KVA of a netting set to
 *        every input of the model, by adjoint differentiation
 *        (blueprint/wp/23-xva.md §13.5 and §14.13, lot X8).
 *
 * The algorithm is the check-pointed adjoint Monte-Carlo of Savine (WP 17
 * §7), with the exposure engine in the place of the model and the product:
 *
 *  1. the inputs are leaves of the tape — the zero rate of each pillar of
 *     the curve, the mean reversion and the volatility of Hull-White, the
 *     hazard rates of both parties, the losses given default, the funding
 *     spreads;
 *  2. **before the mark**, once: everything the simulation is set up with is
 *     recorded as a function of them — the transitions of the state, the
 *     discount weights, every coefficient of every trade
 *     (engines/xva/exposure_program.hpp), the default probabilities;
 *  3. **after the mark**, path by path: the state, the value of each trade
 *     at each date, the netting, the collateral, and the path's own CVA, DVA,
 *     FCA and FBA; one backward pass carries the adjoints of all of them down
 *     to the mark, and the tape is rewound;
 *  4. per batch of 64 paths, the adjoints accumulated at the mark are
 *     propagated to the leaves: a batch's risks. Their dispersion over the
 *     batches is the Monte-Carlo error of each sensitivity.
 *
 * The same code runs on plain doubles (xva_values()), which is what the
 * sensitivities are checked against by finite differences, on the same
 * scenarios, and what the cost of the adjoint is measured against.
 *
 * What is differentiated is the path-by-path estimator, so what jumps is
 * smoothed or left out:
 *  - a swaption physically settled becomes a swap or nothing at its expiry.
 *    The indicator is replaced by a ramp over a narrow band of the swap's
 *    value (Savine's fuzzy logic), `exercise_smoothing` standard deviations
 *    wide; without it the sensitivities miss the paths that cross the
 *    exercise boundary;
 *  - a minimum transfer amount and a rounding make the collateral jump: they
 *    are differentiated as they are, which leaves their jumps out.
 *
 * An option exercised early (a Bermudan swaption; an American option in the
 * two-factor engine) is worth, until it is exercised, a regression on the
 * state (§20, X8-A1). Two things move with the market, and both are
 * differentiated:
 *  - the **fitted coefficients**, through the least squares themselves: the
 *    pilot is replayed once in a forward-mode number, its paths exercising
 *    on the dates they did. Where the rule is optimal the value does not
 *    depend on it to first order (the envelope theorem), so that holding
 *    it there is no approximation; a boundary that is a little off leaves
 *    an error proportional to how far it is (measured in WP 23, X8-A1);
 *  - the **date the scenarios exercise on**, by the ramp above, on what
 *    exercising is worth more than waiting: the exposure after the exercise
 *    is another trade's, so there the boundary's move does count.
 * XvaRisks::errors is then the error of the scenarios, the regression held.
 * The engine values a Bermudan on nodes of the state (bermudan_nodes.hpp),
 * which are not differentiated: add its regression to the engine for this
 * run, make_future_value(bermudan, model, AmcSettings{}).
 *
 * Covered: trades with a closed form (swaps, European swaptions) and
 * Bermudan swaptions by regression, under one curve, with or without variation margin,
 * and on top of it initial margin by regression, the capital (SA-CCR, or the
 * internal model on its expected profile) and a hazard that follows the value.
 * These hold numbers solved on all the paths (a regression, a(t), an expected
 * exposure): a path carries its share of their equations, so that it is still
 * differentiated alone (src/engines/xva/path_adjustments.hpp). Not
 * covered: the other trades valued by regression (scripts, the regression
 * twins), a margin that is SIMM.
 */

namespace quantModeling
{

    /// The regressions of a run, held for another on a bumped market: opaque
    /// (src/engines/xva/regression_adjoint.hpp).
    struct HeldRegressions;

    /// The adjustments differentiated together, in this order.
    enum class XvaOutput : std::size_t
    {
        Cva, ///< bilateral: first to default
        Dva,
        Fca,
        Fba,
        CvaUnilateral, ///< the bank assumed default-free: the regulatory CVA
        Mva,           ///< zero without XvaRiskInputs::initial_margin
        Kva            ///< zero without XvaRiskInputs::capital
    };
    inline constexpr std::size_t kXvaOutputs = 7;

    enum class XvaRiskFactor
    {
        ZeroRate,           ///< continuously compounded zero rate of a curve pillar
        MeanReversion,      ///< Hull-White a
        Sigma,              ///< Hull-White σ
        CounterpartyHazard, ///< hazard rate of one period of the counterparty's curve
        OwnHazard,
        CounterpartyLgd,
        OwnLgd,
        BorrowingSpread,
        LendingSpread,
        // The second factor of the two-currency engine (§14.17): the
        // foreign curve and rate model — or the dividend yield of an asset —,
        // the exchange rate (or the asset's price), its volatility, and the
        // three correlations.
        ForeignZeroRate,
        ForeignMeanReversion,
        ForeignSigma,
        Spot,
        SpotVolatility, ///< one per period when it changes with time
        CorrelationDomesticForeign,
        CorrelationDomesticSpot,
        CorrelationForeignSpot,
        CorrelationOfAssets, ///< of two assets of the netting set (§14.19)
        // Inputs of a run that asks for what reads them, after all the
        // others.
        InitialMarginSpread,
        CostOfCapital,
        WrongWayB,
        OwnWrongWayB
    };

    struct XvaRiskInputs
    {
        CreditCurve counterparty{0.0};
        CreditCurve own{0.0};
        Real lgd_counterparty = 0.6;
        Real lgd_own = 0.6;
        Real borrowing_spread = 0.0;
        Real lending_spread = 0.0;
        /// The CSA (variation margin), or none.
        std::optional<Csa> csa;
        MarginPeriodCashflows cashflows = MarginPeriodCashflows::Paid;

        // ── Margin, capital and wrong-way risk: as in XvaInputs ─────────

        /// Initial margin by regression, both ways; needs a CSA. The amounts
        /// of today it is scaled to, when given, are held.
        std::optional<DimSettings> initial_margin;
        Real initial_margin_spread = 0.0;
        /**
         * @brief Where the margin's fitted variance is not positive, the
         *        average variance of the date stands in for it, and the margin
         *        jumps: it becomes a ramp, for a fitted variance between 0 and
         *        this share of the average (MarginFit, path_adjustments.hpp).
         *        0 keeps the jump: the pricing report's margin, and
         *        sensitivities that miss it.
         */
        Real margin_smoothing = 0.05;
        /// Its trades in the order of the engine's for SA-CCR. The options'
        /// paths (`option_underlying`) are the run's own: it is not read.
        /// Not covered: FutureExposure::PathByPath; SA-CCR of an option with
        /// several exercise dates, or of an option of the two-factor engine.
        std::optional<CapitalInputs> capital;
        /// Under SA-CCR, one entry per trade of `capital`: whether its
        /// notional is an amount of the second currency converted at today's
        /// exchange rate (CRE52.35), and so moves with it. Needed with an
        /// exchange-rate trade; empty: no notional moves.
        std::vector<bool> capital_follows_spot;
        Real cost_of_capital = 0.10;
        /// The hazards that follow the value of the netting set: the CVA and
        /// the DVA alone, or `wrong_way_everywhere` every adjustment.
        Real wrong_way_b = 0.0;
        bool wrong_way_everywhere = false;
        Real own_wrong_way_b = 0.0; ///< needs `wrong_way_everywhere`

        /**
         * @brief Half-width of the ramp that replaces the exercise indicator
         *        of an option, in standard deviations of the underlying's
         *        value at the expiry. 0 keeps the indicator (the pricing
         *        engine's values, and sensitivities that miss the boundary).
         */
        Real exercise_smoothing = 0.05;
        /// The half-widths themselves, one per trade (0 for a trade that is
        /// not an option), then one per exercise date of each trade that has
        /// several: when given they replace the ones the run would compute, so
        /// that a bumped run smooths exactly as the base run did.
        std::vector<Real> smoothing_widths;
        /**
         * @brief XvaValues::regressions of a run on another market: this one's
         *        regressions are then that run's fit moved by the market
         *        alone, its pilot paths exercised when they were. Without it
         *        a bumped run fits its own, and its pilot paths change sides.
         */
        std::shared_ptr<const HeldRegressions> regressions;
        /// False holds the fitted coefficients still in xva_risks(), to
        /// measure what that leaves out: not an estimate of the sensitivities.
        bool move_regressions = true;
        /// Fills XvaValues::regressions: a byte per pilot path and date.
        bool keep_regressions = false;
    };

    struct XvaValues
    {
        /// Indexed by XvaOutput.
        std::array<Estimate, kXvaOutputs> values;
        /// The half-width used for each trade, in currency units, then for
        /// each exercise date of a trade that has several.
        std::vector<Real> smoothing_widths;
        /// With XvaRiskInputs::keep_regressions, for a netting set that has
        /// some.
        std::shared_ptr<const HeldRegressions> regressions;
        std::size_t paths = 0;
        std::size_t batches = 0;
        /// Wall time of the paths, set-up excluded.
        double seconds = 0.0;
        /// Before them, with trades valued by regression: the pilot and its
        /// fit (nothing when the engine still has them from another run),
        /// then for the sensitivities the pilot replayed.
        double fit_seconds = 0.0, replay_seconds = 0.0;

        const Estimate &operator[](XvaOutput o) const { return values[static_cast<std::size_t>(o)]; }
    };

    struct XvaRisks : XvaValues
    {
        std::vector<XvaRiskFactor> factors;
        /// The pillar of a zero rate, the end of a hazard period (0 for a
        /// flat curve) or of a period of a spot's volatility (0 when it is
        /// constant), 0 otherwise.
        std::vector<Time> tenors;
        std::vector<std::string> labels;
        /// In a run with a second factor: the asset each factor belongs to,
        /// twice, or the two assets of a correlation; {0, 0} for what
        /// belongs to none, or to the second currency. Empty otherwise.
        std::vector<std::array<std::size_t, 2>> assets;
        /// Whether asset 0 is the exchange rate of a second currency, the
        /// shares coming after it (a MultiAssetHullWhiteModel with one).
        bool currency_and_shares = false;
        /// The value of each factor.
        std::vector<Real> levels;
        /// d output / d factor and its Monte-Carlo error, at
        /// [output × factors.size() + factor].
        std::vector<Real> risks;
        std::vector<Real> errors;
        /// The risks of each batch, at [(batch × kXvaOutputs + output) ×
        /// factors.size() + factor]: what a linear map of the factors (to
        /// market quotes, say) is applied to, batch by batch, to carry the
        /// Monte-Carlo error through it.
        std::vector<Real> batch_risks;
        /// The paths of each batch: 64, but for the last; or, in a run that
        /// solves something on all its paths (initial margin, wrong-way risk,
        /// the internal model), a few groups of them, each holding
        /// what the sensitivities would be had it been solved on that group.
        std::vector<std::size_t> batch_paths;

        std::size_t index(XvaOutput o, std::size_t factor) const
        {
            return static_cast<std::size_t>(o) * factors.size() + factor;
        }
        Estimate risk(XvaOutput o, std::size_t factor) const
        {
            return {risks[index(o, factor)], errors[index(o, factor)]};
        }
    };

} // namespace quantModeling

#endif // QM_ENGINES_XVA_XVA_RISKS_HPP
