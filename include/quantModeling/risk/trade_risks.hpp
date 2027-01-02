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
 *
 * An autocallable is a recursion of one-dimensional integrals with the jumps
 * of each date integrated in closed form, so what is left is smooth and the
 * tape goes through the quadrature.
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
        /// Set by shocked(): its spreads may then be zero or negative, which a
        /// quote's are refused.
        bool shocked = false;
    };

    struct VolatilityQuote
    {
        VolatilityOf of = VolatilityOf::Equity;
        std::string underlying;
        Time expiry = 0.0;
        Time underlying_tenor = 0.0;
        Real level = 0.0;
    };

    /// Forward prices at pillars, linear between two of them and flat outside.
    struct CommodityQuote
    {
        std::string currency;
        std::vector<Time> times;
        std::vector<Real> prices;
    };

    /// What funding in another currency adds to the zero rates of `currency`.
    struct BasisQuote
    {
        ZeroRates spreads;
        std::string over; ///< The other currency.
    };

    struct TradeMarket
    {
        std::string currency; ///< Of every value.
        std::map<std::string, ZeroRates> curves;
        std::map<std::string, EquityQuote> equities;
        std::map<std::string, Real> fx; ///< One unit of a currency, in `currency`.
        std::map<std::string, IssuerQuote> issuers;
        std::map<std::string, VolatilityQuote> volatilities;
        /// Zero breakeven rates of a price index, interpolated as a curve.
        std::map<std::string, ZeroRates> inflation;
        std::map<std::string, BasisQuote> basis;
        std::map<std::string, CommodityQuote> commodities;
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

    /// Black-Scholes on the forward: an index option, or an OTC option that the
    /// terms make European.
    struct EuropeanOptionTrade : AmericanOptionTrade
    {
    };

    /**
     * An autocallable note (phoenix, no memory) on one equity, held. At each
     * observation date the coupon is paid if the spot is at or above
     * `coupon_barrier`, and the note is repaid at par and stops if it is at or
     * above `autocall`. At the last date the capital comes back whole from
     * `protection` up and in proportion S / `initial` under it. The three
     * levels are fractions of `initial`.
     *
     * Black-Scholes with one volatility, quoted at the last observation date.
     */
    struct AutocallTrade
    {
        std::string equity, curve, volatility;
        Real notional = 0.0;
        Real initial = 0.0;
        Real coupon = 0.0;
        Real autocall = 1.0, coupon_barrier = 0.0, protection = 0.0;
        /// (observation, payment), increasing.
        std::vector<std::pair<Time, Time>> dates;
    };

    /// quantity (F(expiry) - strike), paid at the expiry.
    struct CommodityForwardTrade
    {
        std::string commodity, curve;
        Real quantity = 0.0;
        Real strike = 0.0;
        Time expiry = 0.0;
    };

    /// American, on the forward price at the expiry: no carry, so the rate
    /// enters through the discounting alone.
    struct CommodityOptionTrade
    {
        std::string commodity, curve, volatility;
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

    /**
     * Flows linked to a price index, and fixed ones: an inflation bond (with an
     * issuer) or swap (without). An indexed flow is an amount at today's index
     * level, which grows at the breakeven rate until its fixing. No deflation
     * floor.
     */
    struct InflationTrade
    {
        struct Flow
        {
            Time growth = 0.0; ///< From the last index known to the one of the fixing.
            Time payment = 0.0;
            Real amount = 0.0;
        };
        std::string currency, curve, inflation, issuer;
        std::vector<Flow> indexed;
        CashFlows fixed;
    };

    /**
     * A floating rate note with a cap and a floor on its coupon, held. Each
     * coupon still to fix is notional accrual min(max(F + margin, floor), cap),
     * on a normal volatility of its own; `known` holds the coupon in progress
     * and the principal. Discounted on `discount` and the issuer's spread.
     */
    struct CollaredNoteTrade
    {
        std::string currency, discount, projection, issuer;
        Real notional = 0.0;
        Real margin = 0.0, cap = 0.0, floor = 0.0;
        std::vector<CouponPeriod> coupons;
        std::vector<std::string> volatilities; ///< One per coupon, at its start.
        CashFlows known;
    };

    /**
     * A cross-currency swap of two compounded overnight legs, the notional of
     * the foreign one reset at the spot rate at each period's start, seen in
     * the currency of the constant notional. That leg is worth par at each
     * start, and so is the foreign one but for the basis b of its currency over
     * the first: the value is Σ N P(s_i) (e^{-(b(e_i) e_i - b(s_i) s_i)} - 1), for
     * the receiver of the foreign leg. No exchange rate enters before the first
     * period starts. The payment lag of two days is left out.
     */
    struct ResettingSwapTrade
    {
        std::string currency, curve, basis;
        Real notional = 0.0;
        bool receive_foreign = true;
        std::vector<std::pair<Time, Time>> periods; ///< None started.
    };

    struct CdsTrade
    {
        std::string currency, curve, issuer;
        CreditDefaultSwap cds;
    };

    /**
     * A European option on a CDS, by Black's formula on the forward spread,
     * with the risky annuity from the expiry as numeraire (O'Kane 2008, ch. 9
     * and 11). `cds` starts at the expiry (accrual and protection). On an index
     * (`front_end_protection`) the option does not knock out: a default before
     * the expiry is settled at it, and raises the forward by its expected loss.
     * The strike is a spread, exchanged through the forward annuity.
     */
    struct CdsOptionTrade
    {
        std::string currency, curve, issuer, volatility;
        CreditDefaultSwap cds; ///< protection_buyer: a payer.
        Real quantity = 1.0;
        bool front_end_protection = true;
    };

    using Trade = std::variant<CashTrade, EquityTrade, EquityFutureTrade, AmericanOptionTrade, FxTrade, SwapTrade,
                               SwaptionTrade, BondTrade, CdsTrade, EuropeanOptionTrade, AutocallTrade,
                               CommodityForwardTrade, CommodityOptionTrade, InflationTrade, CollaredNoteTrade,
                               ResettingSwapTrade, CdsOptionTrade>;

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
