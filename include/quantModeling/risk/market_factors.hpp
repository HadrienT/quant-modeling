#ifndef QM_RISK_MARKET_FACTORS_HPP
#define QM_RISK_MARKET_FACTORS_HPP

#include "quantModeling/core/types.hpp"

#include <string>
#include <vector>

/**
 * @file market_factors.hpp
 * @brief What the pricing side and a consumer of its risks (capital, limits)
 *        share: the market inputs a value was differentiated in, and the
 *        moves it can be revalued under. No pricing and no regulation here
 *        (blueprint/wp/37-frtb-sa.md, lot 2).
 */

namespace quantModeling
{
    enum class MarketFactor
    {
        ZeroRate,     ///< Continuously compounded zero rate at a curve's pillar.
        CreditSpread, ///< An issuer's spread at a pillar: par CDS spread, or bond spread over the curve.
        EquitySpot,
        RepoRate, ///< An equity's repo rate, flat: it lowers the forward as a dividend yield does.
        FxSpot,   ///< Value of one unit of a currency in the valuation currency.
        ImpliedVolatility,
    };

    /// What an implied volatility is of.
    enum class VolatilityOf
    {
        Equity, ///< Lognormal.
        Fx,     ///< Lognormal, of a pair of currencies.
        Rate,   ///< Normal, of a forward swap rate.
    };

    /// The derivative of a value in one market input.
    struct FactorRisk
    {
        MarketFactor factor = MarketFactor::ZeroRate;
        /// The curve, issuer, equity, currency or volatility.
        std::string name;
        /// Zero rates and rate volatilities: the currency. FX volatilities:
        /// the pair, "EUR_USD". Equity volatilities: the equity.
        std::string underlying;
        /// The pillar of a curve or an issuer, the expiry of a volatility.
        Time time = 0.0;
        /// Rate volatilities: maturity of the swap at the option's expiry.
        Time underlying_tenor = 0.0;
        VolatilityOf volatility_of = VolatilityOf::Equity;
        Real level = 0.0;      ///< The input itself.
        Real derivative = 0.0; ///< dV / d level.
    };

    struct TradeRisks
    {
        Real value = 0.0;
        /// Every input the value read, in the order it was first read.
        std::vector<FactorRisk> risks;
    };

    /// One move of the market, under which a trade can be revalued. The
    /// volatilities stay where they are at each strike.
    struct MarketShock
    {
        enum class Kind
        {
            Rates,   ///< Every zero rate of a currency, by `size`.
            Spreads, ///< Every spread of an issuer, by `size`.
            Equity,  ///< A spot, relative.
            Fx,      ///< A currency against the valuation currency, relative.
        };
        Kind kind = Kind::Rates;
        std::string name;
        Real size = 0.0;
    };
} // namespace quantModeling

#endif // QM_RISK_MARKET_FACTORS_HPP
