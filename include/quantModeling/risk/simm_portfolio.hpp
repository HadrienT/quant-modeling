#ifndef QM_RISK_SIMM_PORTFOLIO_HPP
#define QM_RISK_SIMM_PORTFOLIO_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/simm_parameters.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace quantModeling::simm
{

    /**
     * @file simm_portfolio.hpp
     * @brief ISDA SIMM of a whole portfolio, from a list of sensitivities:
     *        six risk classes, four product classes, delta, vega, curvature
     *        and base correlation, concentration, and the additional margin
     *        of section L (blueprint/wp/38-simm.md). The paragraphs cited are
     *        those of the methodology, version 2.9+2606.
     *
     * The list follows the layout firms exchange (ISDA's Common Risk
     * Interchange Format): one row is one sensitivity of one risk type. What
     * each risk type reads of a row is in simm_portfolio.cpp, `risk_types`.
     * What a row means:
     *
     *   Risk_IRCurve, Risk_Inflation, Risk_XCcyBasis, Risk_CreditQ,
     *   Risk_CreditNonQ      value change for +1 bp (§22, §23)
     *   Risk_BaseCorr        value change for +1 point of correlation (§25)
     *   Risk_Equity, Risk_Commodity, Risk_FX
     *                        value change for +1 % of the price (§26 to §28)
     *   Risk_IRVol, Risk_InflationVol, Risk_CreditVolQ, Risk_CreditVolNonQ
     *                        σ ∂V/∂σ, the vega times its volatility (§10a)
     *   Risk_EquityVol, Risk_CommodityVol, Risk_FXVol
     *                        ∂V/∂σ for +1 point of lognormal volatility
     *                        (§30); σ comes from the risk weight (§10b)
     *   Param_ProductClassMultiplier, Param_AddOnFixedAmount,
     *   Param_AddOnNotionalFactor (a percentage), Notional
     *                        the terms of section L
     *
     * Margins are in USD, the currency of the concentration thresholds
     * (section J). The calculation currency decides which FX risk factor does
     * not exist (§19) and the FX risk weights and correlations (§69, §72).
     *
     * A row the methodology does not describe is refused, never ignored: a
     * dropped sensitivity is a margin that looks right.
     */

    /// One row. Fields a risk type does not use must be empty.
    struct CrifRecord
    {
        std::string product_class; ///< RatesFX, Credit, Equity, Commodity
        std::string risk_type;
        std::string qualifier;
        std::string bucket;
        std::string label1;
        std::string label2;
        Real amount = 0.0; ///< in amount_currency
        std::string amount_currency;
        /// The amount in USD; may be left out when amount_currency is USD.
        std::optional<Real> amount_usd;
    };

    /// In the order of §88.
    enum class RiskClass
    {
        InterestRate,
        CreditQualifying,
        CreditNonQualifying,
        Equity,
        Commodity,
        Fx
    };

    /// In the order of §6.
    enum class ProductClass
    {
        RatesFx,
        Credit,
        Equity,
        Commodity
    };
    inline constexpr std::size_t product_classes = 4;

    const char *name_of(RiskClass r);
    const char *name_of(ProductClass p);

    /// IM_X of one risk class within one product class (§5).
    struct RiskClassMargin
    {
        Real delta = 0.0;
        Real vega = 0.0;
        Real curvature = 0.0;
        Real base_correlation = 0.0; ///< credit qualifying only
        Real total() const { return delta + vega + curvature + base_correlation; }
    };

    struct ProductClassMargin
    {
        std::array<RiskClassMargin, risk_classes> risk; ///< by RiskClass
        Real simm = 0.0;                                ///< §6, before the multiplier
        Real multiplier = 1.0;                          ///< MS, section L

        const RiskClassMargin &of(RiskClass r) const { return risk[static_cast<std::size_t>(r)]; }
    };

    struct PortfolioMargin
    {
        std::string version; ///< of the methodology
        std::string calculation_currency;
        std::array<ProductClassMargin, product_classes> product; ///< by ProductClass
        Real simm = 0.0;                                         ///< the sum over product classes (§6)
        /// AddOn IM: the fixed amount plus the notional-based add-ons.
        Real add_on = 0.0;
        /// Additional Initial Margin (section L): add_on and what the
        /// multipliers add.
        Real additional = 0.0;
        Real total() const { return simm + additional; }

        const ProductClassMargin &of(ProductClass p) const { return product[static_cast<std::size_t>(p)]; }
    };

    /**
     * @brief The SIMM of a portfolio.
     * @param calculation_currency ISO code.
     * @param version which has to be named: there is no silent choice here.
     * @throws InvalidInput naming the row, on an unknown product class, risk
     *         type, bucket, tenor, sub-curve or currency, a label the risk
     *         type does not read, an amount that is not finite, or a risk
     *         the version's parameters do not cover.
     */
    PortfolioMargin portfolio_margin(const std::vector<CrifRecord> &records,
                                     const std::string &calculation_currency, const std::string &version);

} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_PORTFOLIO_HPP
