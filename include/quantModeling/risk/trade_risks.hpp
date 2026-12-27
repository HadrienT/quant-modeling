#ifndef QM_RISK_TRADE_RISKS_HPP
#define QM_RISK_TRADE_RISKS_HPP

#include "quantModeling/instruments/credit/cds.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/risk/market_factors.hpp"

#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

/**
 * @file trade_risks.hpp
 * @brief Value of a vanilla trade and its derivatives in every market input it
 *        reads, by one backward sweep of the AAD tape
 *        (blueprint/wp/37-frtb-sa.md, lot 2).
 *
 * The trades are the ones a desk books, each in its own currency; the market
 * holds named inputs, and the value is in the market's valuation currency. The
 * closed forms are those of swap.cpp, cds.cpp and american_alo.cpp, on the
 * number type of the tape (src/engines/analytic/linear_legs.hpp).
 *
 * Two values are not a direct formula of their inputs, and neither is taped
 * through its iterations:
 *  - a CDS reads hazard rates bootstrapped from the issuer's par spreads. The
 *    derivatives in the spreads, and in the rates at constant spreads, follow
 *    from the implicit function theorem on the calibration (Giles and
 *    Glasserman 2006; Savine 2018, chapter 13): with F(h, s, r) = 0 the par
 *    conditions, solve F_h^T λ = V_h and take V - λ·F at constant h;
 *  - an American option has the exact delta of its price representation, and
 *    central differences of the converged price in the rate, the carry and
 *    the volatility, as BSAmericanAloEngine: the library has no adjoint of the
 *    exercise boundary.
 */

namespace quantModeling
{
    /// Zero rates, continuously compounded, on pillars; ln DF is linear between
    /// two of them and the zero rate is flat outside.
    struct ZeroRates
    {
        std::string currency;
        std::vector<Time> times;
        std::vector<Real> rates;
    };

    struct EquityQuote
    {
        std::string currency;
        Real spot = 0.0;
        Real repo = 0.0;
        Real dividend_yield = 0.0;
    };

    struct IssuerQuote
    {
        enum class Kind
        {
            ParCds,    ///< Par spreads of CDS paying quarterly, on `curve`.
            BondSpread ///< Zero spreads over the curve of the bond.
        };
        Kind kind = Kind::ParCds;
        std::string curve; ///< Discount curve of the calibration; ParCds only.
        std::vector<Time> tenors;
        std::vector<Real> spreads;
        Real recovery = 0.0;
        /// Years of premium a CDS quote accrues over a calendar year: ACT/360,
        /// as the standard contract.
        Real premium_year = 365.0 / 360.0;
    };

    struct VolatilityQuote
    {
        VolatilityOf of = VolatilityOf::Equity;
        std::string underlying;
        Time expiry = 0.0;
        Time underlying_tenor = 0.0;
        Real level = 0.0;
    };

    struct TradeMarket
    {
        std::string currency; ///< Of every value.
        std::map<std::string, ZeroRates> curves;
        std::map<std::string, EquityQuote> equities;
        std::map<std::string, Real> fx; ///< One unit of a currency, in `currency`.
        std::map<std::string, IssuerQuote> issuers;
        std::map<std::string, VolatilityQuote> volatilities;
    };

    struct CashTrade
    {
        std::string currency;
        Real amount = 0.0;
    };

    struct EquityTrade
    {
        std::string equity;
        Real quantity = 0.0;
    };

    /// Margined every day, so its value is quantity (F - strike), undiscounted.
    struct EquityFutureTrade
    {
        std::string equity;
        std::string curve;
        Real quantity = 0.0;
        Real strike = 0.0;
        Time expiry = 0.0;
    };

    struct AmericanOptionTrade
    {
        std::string equity;
        std::string curve;
        std::string volatility;
        Real quantity = 0.0;
        Real strike = 0.0;
        Time expiry = 0.0;
        bool is_call = true;
    };

    /// Receives one amount and pays the other at `time`: a forward, or with a
    /// `volatility` the right to do so, held (quantity 1) or sold (-1).
    struct FxTrade
    {
        std::string receive_currency, receive_curve;
        Real receive = 0.0;
        std::string pay_currency, pay_curve;
        Real pay = 0.0;
        Time time = 0.0;
        std::string volatility;
        Real quantity = 1.0;
    };

    using CashFlows = std::vector<std::pair<Time, Real>>;

    /**
     * A swap, of which the coupons still to fix are in `swap`; what is already
     * fixed is in `known`, signed for the holder. The coupon of an overnight
     * index in progress, accrued to a growth C and paid at t, is worth
     * N (C - P(t)): the flow (0, N C) and the flow (t, -N).
     */
    struct SwapTrade
    {
        std::string currency, discount, projection;
        InterestRateSwap swap;
        CashFlows known;
    };

    /// European, on a normal volatility; held (quantity 1) or sold (-1).
    struct SwaptionTrade
    {
        std::string currency, discount, projection, volatility;
        Swaption swaption;
        Real quantity = 1.0;
    };

    /// Fixed flows, discounted on `curve` and the issuer's bond spread; no
    /// issuer: on the curve alone.
    struct BondTrade
    {
        std::string currency, curve, issuer;
        CashFlows flows;
    };

    struct CdsTrade
    {
        std::string currency, curve, issuer;
        CreditDefaultSwap cds;
    };

    using Trade = std::variant<CashTrade, EquityTrade, EquityFutureTrade, AmericanOptionTrade, FxTrade, SwapTrade,
                               SwaptionTrade, BondTrade, CdsTrade>;

    /// @throws InvalidInput when the trade names an input the market does not
    ///         have.
    Real trade_value(const Trade &trade, const TradeMarket &market);

    /// The value and its derivatives, by one backward sweep.
    TradeRisks trade_risks(const Trade &trade, const TradeMarket &market);

    /// The same derivatives by central differences of trade_value: `step` for
    /// a rate or a spread, `step` times the level for the others. The check of
    /// trade_risks.
    TradeRisks bumped_trade_risks(const Trade &trade, const TradeMarket &market, Real step = 1e-4);

    /// Whether the trade holds an option.
    bool has_optionality(const Trade &trade);

    /// The market after a move.
    TradeMarket shocked(const TradeMarket &market, const MarketShock &shock);

} // namespace quantModeling

#endif // QM_RISK_TRADE_RISKS_HPP
