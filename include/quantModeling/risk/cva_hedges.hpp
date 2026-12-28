#ifndef QM_RISK_CVA_HEDGES_HPP
#define QM_RISK_CVA_HEDGES_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/regulatory/ba_cva.hpp"
#include "quantModeling/risk/regulatory/frtb_drc.hpp"
#include "quantModeling/risk/regulatory/frtb_sbm.hpp"
#include "quantModeling/risk/regulatory/sa_cva.hpp"

#include <string>
#include <vector>

/**
 * @file cva_hedges.hpp
 * @brief The capital of a CVA **and of its hedges**, by approach (#154 B6,
 *        blueprint/wp/23-xva.md §12; Basel framework MAR50.11, 50.17 to
 *        50.19, 50.37 to 50.39).
 *
 * An external hedge is capitalised once, in one of two places (MAR50.11):
 *  - **eligible**, it is in the CVA capital, and out of the market-risk one;
 *  - **ineligible**, it is a trading-book instrument, with the market-risk
 *    capital of MAR10 to MAR40, and the CVA capital does not see it.
 *
 * What is eligible depends on the approach. Under the basic one, credit
 * default swaps alone: single-name on the counterparty, on a legally related
 * name or on one of its sector and region, and index (MAR50.18, 50.19), and
 * only in its full version. Under the standardised one, whatever hedges the
 * spread or the **exposure** (MAR50.38). So a desk that hedges the rates of
 * its CVA lowers its capital under SA-CVA and **raises** it under BA-CVA: the
 * hedge has a market-risk charge and the risk it offsets is not in the
 * trading book.
 *
 * External hedges, on a bank whose trading book holds nothing else: what a
 * hedge adds to the market-risk capital of a real book depends on that book.
 * The counterparty risk of the hedge itself, another netting set, is left out.
 */

namespace quantModeling
{

    /// The share of each sensitivity of the CVA that the hedges offset.
    struct CvaHedgeRatios
    {
        Real interest_rate_delta = 0.0;
        Real interest_rate_vega = 0.0;
        Real credit_spread = 0.0; ///< By protection on the counterparty itself.
        Real fx_delta = 0.0;
        Real fx_vega = 0.0;
        Real equity_delta = 0.0;
        Real equity_vega = 0.0;
    };

    /// The sensitivities of a CVA with those of hedges that offset the given
    /// share of each, tenor by tenor. Hedges already in `cva` are replaced.
    /// @throws InvalidInput on a ratio that is not finite.
    sa_cva::Sensitivities with_hedges(sa_cva::Sensitivities cva, const CvaHedgeRatios &ratios);

    /// What the market-risk rules read of an option and an SA-CVA vega does
    /// not say: its expiry and the maturity left to its underlying then
    /// (MAR21.8(4)), each one of the prescribed tenors.
    struct HedgeOptionTenors
    {
        Time expiry = 1.0;
        Time underlying = 5.0;
    };

    /**
     * @brief The hedges of the **exposure** in `s` (interest rate, FX, equity)
     *        as the delta and vega sensitivities of trading-book instruments,
     *        for a bank whose approach does not let them into the CVA capital.
     *
     * The units are the same (MAR21.19 to 21.25, MAR50.56 to 50.73), and the
     * SA-CVA tenors are among those of MAR21.8(1). Its equity buckets are
     * those of MAR21.72, each here one name. No curvature: a hedge by options
     * has some, which the sensitivities of a CVA do not give.
     *
     * @param reporting_currency the currency of the first interest-rate bucket.
     */
    std::vector<frtb::Sensitivity> trading_book_sensitivities(const sa_cva::Sensitivities &s,
                                                              const std::string &reporting_currency,
                                                              const HedgeOptionTenors &options = {});

    /// The hedges that are not eligible, as the market-risk rules take them.
    struct IneligibleHedges
    {
        std::vector<frtb::Sensitivity> sensitivities;
        std::vector<frtb::CurvatureExposure> curvature;
        /// Of a credit hedge that is not eligible.
        std::vector<frtb::DefaultExposure> defaults;
    };

    struct HedgedCvaCapital
    {
        /// The CVA capital without any hedge.
        Real cva_unhedged = 0.0;
        /// With those that are eligible.
        Real cva = 0.0;
        /// Market-risk capital of those that are not: sensitivities-based, and
        /// default risk.
        Real market_risk = 0.0;
        Real default_risk = 0.0;

        Real total() const { return cva + market_risk + default_risk; }
        /// What hedging takes off the capital; negative when it adds some.
        Real relief() const { return cva_unhedged - total(); }
    };

    /**
     * @brief BA-CVA (MAR50.14 to 50.26) and the market risk of the rest: the
     *        full version when a counterparty has a credit hedge or there is
     *        an index one, the reduced version otherwise.
     */
    HedgedCvaCapital basic_cva_capital(const std::vector<ba_cva::Counterparty> &counterparties,
                                       const std::vector<ba_cva::IndexHedge> &index_hedges,
                                       const IneligibleHedges &ineligible, const frtb::RuleSet &market_risk_rules,
                                       const std::string &reporting_currency);

    /// SA-CVA with the hedges held in `s`, and the market risk of the rest.
    HedgedCvaCapital standardised_cva_capital(const sa_cva::Sensitivities &s, const IneligibleHedges &ineligible,
                                              const frtb::RuleSet &market_risk_rules,
                                              const std::string &reporting_currency,
                                              Real multiplier = sa_cva::default_multiplier);

    /// The CVA capital of a netting set at one date, over its reduced BA-CVA
    /// at the same date and in the same state of the market.
    struct CvaCapitalRatio
    {
        Time time = 0.0;
        Real ratio = 1.0;
    };

    /**
     * @brief KVA with another CVA capital than the projected one: SA-CVA,
     *        hedged or not, or BA-CVA with the capital of the hedges.
     *
     * The projection gives the CVA charge at each date by the reduced BA-CVA.
     * The sensitivities at a future date would take an adjoint run inside each
     * scenario; instead,
     *
     *   K_CVA(t) = ratio(t) × K_BA(t),
     *
     * the ratio read off a few dates, linear between them and flat outside.
     * One entry, today's, assumes that both charges age alike. They do not:
     * SA-CVA falls faster as the netting set matures (WP 23 §14.34 measures
     * it), so the ratio is better taken on the netting set aged along the
     * forward curve, by an adjoint run at each of a few dates. What is left
     * out then is how the ratio varies between the scenarios of one date.
     *
     * No Monte-Carlo error is returned: that of the sensitivities is not in
     * the profile.
     *
     * @throws InvalidInput without a ratio, on one that is negative or not
     *         finite, or on times that do not increase.
     */
    Real kva_with_cva_capital(const CapitalProfile &profile, const std::vector<CvaCapitalRatio> &ratios,
                              const CreditCurve &counterparty, const CreditCurve &own, Real cost_of_capital);

} // namespace quantModeling

#endif // QM_RISK_CVA_HEDGES_HPP
