// Values and adjoint risks of vanilla trades (risk/trade_risks.hpp), and the
// FRTB sensitivities made of them (risk/regulatory/frtb_sensitivities.hpp),
// WP 37 lot 2. Trades and markets are plain dictionaries.

#include "common.hpp"
#include "dictionaries.hpp"

#include "quantModeling/instruments/credit/standard_cds.hpp"
#include "quantModeling/risk/regulatory/frtb_sensitivities.hpp"
#include "quantModeling/risk/trade_risks.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace
{
    using namespace dictionaries;
    namespace frtb = qm_::frtb;
    using qm_::Real;
    using qm_::Time;

    template <class T>
    T get(const py::dict &d, const char *key)
    {
        return py::cast<T>(need(d, key));
    }

    /// The value of an enumeration by its name in the dictionaries.
    template <class E>
    E named(const std::map<std::string, E> &names, const std::string &wanted, const char *what)
    {
        const auto it = names.find(wanted);
        if (it == names.end())
            throw qm_::InvalidInput(std::string("unknown ") + what + " '" + wanted + "'");
        return it->second;
    }

    const std::map<std::string, qm_::VolatilityOf> volatility_of{
        {"EQUITY", qm_::VolatilityOf::Equity}, {"FX", qm_::VolatilityOf::Fx}, {"RATE", qm_::VolatilityOf::Rate}, {"COMMODITY", qm_::VolatilityOf::Commodity}, {"CREDIT", qm_::VolatilityOf::Credit}};

    template <class F>
    void each(const py::dict &d, const char *key, F f)
    {
        if (d.contains(key))
            for (const auto &item : py::cast<py::dict>(d[key]))
                f(text(item.first), item.second);
    }

    qm_::TradeMarket market_of(const py::dict &d)
    {
        check_keys(d, {"currency", "curves", "equities", "fx", "issuers", "volatilities", "inflation", "basis",
                       "commodities"});
        qm_::TradeMarket m;
        m.currency = get<std::string>(d, "currency");
        const auto zeros = [](const py::dict &x) -> qm_::ZeroRates
        { return {get<std::string>(x, "currency"), get<std::vector<Time>>(x, "times"),
                  get<std::vector<Real>>(x, "rates")}; };
        each(d, "curves", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"currency", "times", "rates"});
            m.curves[name] = zeros(x); });
        each(d, "inflation", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"currency", "times", "rates"});
            m.inflation[name] = zeros(x); });
        each(d, "basis", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"currency", "over", "times", "rates"});
            m.basis[name] = {zeros(x), get<std::string>(x, "over")}; });
        each(d, "commodities", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"currency", "times", "prices"});
            m.commodities[name] = {get<std::string>(x, "currency"), get<std::vector<Time>>(x, "times"),
                                   get<std::vector<Real>>(x, "prices")}; });
        each(d, "equities", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"currency", "spot", "repo", "dividend_yield"});
            m.equities[name] = {get<std::string>(x, "currency"), get<Real>(x, "spot"), optional<Real>(x, "repo", 0.0),
                                optional<Real>(x, "dividend_yield", 0.0)}; });
        each(d, "fx", [&](const std::string &name, const py::handle &h)
             { m.fx[name] = py::cast<Real>(h); });
        each(d, "issuers", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"kind", "curve", "tenors", "spreads", "recovery"});
            qm_::IssuerQuote q;
            q.kind = named<qm_::IssuerQuote::Kind>(
                {{"CDS", qm_::IssuerQuote::Kind::ParCds}, {"BOND", qm_::IssuerQuote::Kind::BondSpread}},
                get<std::string>(x, "kind"), "kind of issuer");
            q.tenors = get<std::vector<Time>>(x, "tenors");
            q.spreads = get<std::vector<Real>>(x, "spreads");
            if (q.kind == qm_::IssuerQuote::Kind::ParCds)
            {
                q.curve = get<std::string>(x, "curve");
                q.recovery = get<Real>(x, "recovery");
            }
            m.issuers[name] = q; });
        each(d, "volatilities", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"of", "underlying", "expiry", "underlying_tenor", "level"});
            m.volatilities[name] = {named(volatility_of, get<std::string>(x, "of"), "kind of volatility"),
                                    get<std::string>(x, "underlying"), get<Time>(x, "expiry"),
                                    optional<Time>(x, "underlying_tenor", 0.0), get<Real>(x, "level")}; });
        return m;
    }

    using Period = std::tuple<Time, Time, Time, Real>;

    std::vector<qm_::CouponPeriod> leg(const py::dict &d, const char *key)
    {
        std::vector<qm_::CouponPeriod> out;
        for (const auto &[start, end, payment, accrual] : get<std::vector<Period>>(d, key))
            out.push_back({start, end, payment, accrual});
        return out;
    }

    qm_::InterestRateSwap swap_of(const py::dict &d)
    {
        qm_::InterestRateSwap s;
        s.fixed_leg = leg(d, "fixed_leg");
        s.floating_leg = leg(d, "floating_leg");
        s.fixed_rate = get<Real>(d, "fixed_rate");
        s.notional = get<Real>(d, "notional");
        s.payer = get<bool>(d, "payer");
        return s;
    }

    qm_::AmericanOptionTrade option_of(const py::dict &d)
    {
        check_keys(d, {"type", "equity", "curve", "volatility", "quantity", "strike", "expiry", "is_call"});
        return {get<std::string>(d, "equity"), get<std::string>(d, "curve"), get<std::string>(d, "volatility"),
                get<Real>(d, "quantity"), get<Real>(d, "strike"), get<Time>(d, "expiry"), get<bool>(d, "is_call")};
    }

    /// The ISDA standard contract entered on `expiry`, on the time axis of
    /// `valuation`; its first coupon accrues from the expiry, what the clean
    /// price of the exercise pays for.
    qm_::CreditDefaultSwap forward_cds(const qm_::Date &valuation, const qm_::Date &expiry, const qm_::Date &maturity,
                                       Real strike, Real notional, bool payer)
    {
        qm_::CreditDefaultSwap cds = qm_::to_time_axis(
            qm_::make_standard_cds(expiry, maturity, strike, qm_::NullCalendar::instance(), notional, payer));
        const Time shift = (expiry.serial() - valuation.serial()) / 365.0;
        for (std::vector<Time> *times : {&cds.payment_times, &cds.period_ends})
            for (Time &t : *times)
                t += shift;
        cds.accruals.front() *= (cds.period_end(0) - shift) / (cds.period_end(0) - shift - cds.accrual_start);
        cds.accrual_start = cds.protection_start = shift;
        return cds;
    }

    qm_::Trade trade_of(const py::dict &d)
    {
        const auto str = [&](const char *key)
        { return get<std::string>(d, key); };
        const auto num = [&](const char *key)
        { return get<Real>(d, key); };
        const std::map<std::string, std::function<qm_::Trade()>> readers{
            {"CASH", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "amount"});
                 return qm_::CashTrade{str("currency"), num("amount")};
             }},
            {"EQUITY", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "equity", "quantity"});
                 return qm_::EquityTrade{str("equity"), num("quantity")};
             }},
            {"EQUITY_FUTURE", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "equity", "curve", "quantity", "strike", "expiry"});
                 return qm_::EquityFutureTrade{str("equity"), str("curve"), num("quantity"), num("strike"), num("expiry")};
             }},
            {"AMERICAN_OPTION", [&]() -> qm_::Trade
             { return option_of(d); }},
            {"FX", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "receive_currency", "receive_curve", "receive", "pay_currency", "pay_curve",
                                "pay", "time", "volatility", "quantity"});
                 return qm_::FxTrade{str("receive_currency"), str("receive_curve"), num("receive"),
                                     str("pay_currency"), str("pay_curve"), num("pay"), num("time"),
                                     optional<std::string>(d, "volatility", ""), optional<Real>(d, "quantity", 1.0)};
             }},
            {"SWAP", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "discount", "projection", "fixed_leg", "floating_leg",
                                "fixed_rate", "notional", "payer", "known"});
                 return qm_::SwapTrade{str("currency"), str("discount"), str("projection"), swap_of(d),
                                       optional<qm_::CashFlows>(d, "known", {})};
             }},
            {"SWAPTION", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "discount", "projection", "volatility", "fixed_leg",
                                "floating_leg", "fixed_rate", "notional", "payer", "expiry", "quantity"});
                 return qm_::SwaptionTrade{str("currency"), str("discount"), str("projection"), str("volatility"),
                                           qm_::Swaption(swap_of(d), num("expiry")), num("quantity")};
             }},
            {"BOND", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "curve", "issuer", "flows"});
                 return qm_::BondTrade{str("currency"), str("curve"), optional<std::string>(d, "issuer", ""),
                                       get<qm_::CashFlows>(d, "flows")};
             }},
            {"EUROPEAN_OPTION", [&]() -> qm_::Trade
             { return qm_::EuropeanOptionTrade{option_of(d)}; }},
            {"AUTOCALL", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "equity", "curve", "volatility", "notional", "initial", "coupon", "autocall",
                                "coupon_barrier", "protection", "dates"});
                 return qm_::AutocallTrade{str("equity"), str("curve"), str("volatility"), num("notional"),
                                           num("initial"), num("coupon"), num("autocall"), num("coupon_barrier"),
                                           num("protection"), get<std::vector<std::pair<Time, Time>>>(d, "dates")};
             }},
            {"COMMODITY_FORWARD", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "commodity", "curve", "quantity", "strike", "expiry"});
                 return qm_::CommodityForwardTrade{str("commodity"), str("curve"), num("quantity"), num("strike"),
                                                   num("expiry")};
             }},
            {"COMMODITY_OPTION", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "commodity", "curve", "volatility", "quantity", "strike", "expiry", "is_call"});
                 return qm_::CommodityOptionTrade{str("commodity"), str("curve"), str("volatility"), num("quantity"),
                                                  num("strike"), num("expiry"), get<bool>(d, "is_call")};
             }},
            {"INFLATION", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "curve", "inflation", "issuer", "indexed", "fixed"});
                 qm_::InflationTrade t{str("currency"), str("curve"), str("inflation"), optional<std::string>(d, "issuer", ""), {}, optional<qm_::CashFlows>(d, "fixed", {})};
                 for (const auto &[growth, payment, amount] : get<std::vector<std::tuple<Time, Time, Real>>>(d, "indexed"))
                     t.indexed.push_back({growth, payment, amount});
                 return t;
             }},
            {"COLLARED_NOTE", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "discount", "projection", "issuer", "notional", "margin", "cap",
                                "floor", "coupons", "volatilities", "known"});
                 return qm_::CollaredNoteTrade{str("currency"), str("discount"), str("projection"),
                                               optional<std::string>(d, "issuer", ""), num("notional"), num("margin"),
                                               num("cap"), num("floor"), leg(d, "coupons"),
                                               get<std::vector<std::string>>(d, "volatilities"),
                                               optional<qm_::CashFlows>(d, "known", {})};
             }},
            {"RESETTING_SWAP", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "curve", "basis", "notional", "receive_foreign", "periods"});
                 return qm_::ResettingSwapTrade{str("currency"), str("curve"), str("basis"), num("notional"),
                                                get<bool>(d, "receive_foreign"),
                                                get<std::vector<std::pair<Time, Time>>>(d, "periods")};
             }},
            {"CDS_OPTION", [&]() -> qm_::Trade
             {
                 check_keys(d, {"type", "currency", "curve", "issuer", "volatility", "valuation", "expiry", "maturity",
                                "strike", "notional", "payer", "quantity", "front_end_protection"});
                 return qm_::CdsOptionTrade{
                     str("currency"), str("curve"), str("issuer"), str("volatility"),
                     forward_cds(qm_::Date::from_iso(str("valuation")), qm_::Date::from_iso(str("expiry")),
                                 qm_::Date::from_iso(str("maturity")), num("strike"), num("notional"),
                                 get<bool>(d, "payer")),
                     num("quantity"), optional<bool>(d, "front_end_protection", true)};
             }},
            {"CDS", [&]() -> qm_::Trade
             {
                 // The ISDA standard contract as it stands on `valuation`.
                 check_keys(d, {"type", "currency", "curve", "issuer", "valuation", "maturity", "coupon", "notional",
                                "protection_buyer"});
                 const qm_::DatedCds cds = qm_::make_standard_cds(
                     qm_::Date::from_iso(str("valuation")), qm_::Date::from_iso(str("maturity")), num("coupon"),
                     qm_::NullCalendar::instance(), num("notional"), get<bool>(d, "protection_buyer"));
                 return qm_::CdsTrade{str("currency"), str("curve"), str("issuer"), qm_::to_time_axis(cds)};
             }}};
        return named(readers, str("type"), "type of trade")();
    }

    py::dict risks_dict(const qm_::TradeRisks &r)
    {
        static const std::map<qm_::MarketFactor, const char *> names{
            {qm_::MarketFactor::ZeroRate, "ZERO_RATE"}, {qm_::MarketFactor::CreditSpread, "CREDIT_SPREAD"}, {qm_::MarketFactor::EquitySpot, "EQUITY_SPOT"}, {qm_::MarketFactor::RepoRate, "REPO_RATE"}, {qm_::MarketFactor::FxSpot, "FX_SPOT"}, {qm_::MarketFactor::ImpliedVolatility, "VOLATILITY"}, {qm_::MarketFactor::InflationRate, "INFLATION_RATE"}, {qm_::MarketFactor::CrossCurrencyBasis, "CROSS_CURRENCY_BASIS"}, {qm_::MarketFactor::CommodityForward, "COMMODITY_FORWARD"}};
        py::list risks;
        for (const qm_::FactorRisk &x : r.risks)
        {
            py::dict d;
            d["factor"] = names.at(x.factor);
            d["name"] = x.name;
            d["time"] = x.time;
            d["level"] = x.level;
            d["derivative"] = x.derivative;
            risks.append(d);
        }
        py::dict out;
        out["value"] = r.value;
        out["risks"] = risks;
        return out;
    }

    frtb::FactorClasses classes_of(const py::dict &d)
    {
        check_keys(d, {"equities", "issuers", "commodities"});
        frtb::FactorClasses c;
        each(d, "equities", [&](const std::string &name, const py::handle &h)
             { c.equity_buckets[name] = text(h); });
        each(d, "commodities", [&](const std::string &name, const py::handle &h)
             { c.commodity_buckets[name] = text(h); });
        each(d, "issuers", [&](const std::string &name, const py::handle &h)
             {
            const auto x = py::cast<py::dict>(h);
            check_keys(x, {"bucket", "name", "factor", "best_quality_covered_bond"});
            c.issuers[name] = {get<std::string>(x, "bucket"), get<std::string>(x, "name"),
                               named<frtb::Factor>({{"BOND", frtb::Factor::Bond}, {"CDS", frtb::Factor::Cds}},
                                                   get<std::string>(x, "factor"), "credit factor"),
                               optional<bool>(x, "best_quality_covered_bond", false)}; });
        return c;
    }

    py::dict sensitivity_dict(const frtb::Sensitivity &s)
    {
        static const std::map<frtb::Factor, const char *> factors{
            {frtb::Factor::None, ""}, {frtb::Factor::Yield, "YIELD"}, {frtb::Factor::Inflation, "INFLATION"}, {frtb::Factor::Basis, "XCCY"}, {frtb::Factor::Bond, "BOND"}, {frtb::Factor::Cds, "CDS"}, {frtb::Factor::Spot, "SPOT"}, {frtb::Factor::Repo, "REPO"}};
        py::dict d;
        d["risk_class"] = frtb::name(s.risk_class);
        d["measure"] = s.measure == frtb::Measure::Delta ? "DELTA" : "VEGA";
        d["bucket"] = s.bucket;
        d["factor"] = factors.at(s.factor);
        d["name"] = s.name;
        // A commodity has a spot tenor, 0; elsewhere it means none.
        if (s.tenor > 0.0 || (s.risk_class == frtb::RiskClass::Commodity && s.measure == frtb::Measure::Delta))
            d["tenor"] = s.tenor;
        if (s.underlying_tenor > 0.0)
            d["underlying_tenor"] = s.underlying_tenor;
        if (s.best_quality_covered_bond)
            d["best_quality_covered_bond"] = true;
        d["amount"] = s.amount;
        return d;
    }

    py::dict frtb_trade_sensitivities(const std::vector<py::dict> &trades, const py::dict &market,
                                      const py::dict &classes, const std::string &rules)
    {
        const qm_::TradeMarket m = market_of(market);
        const frtb::FactorClasses c = classes_of(classes);
        const frtb::RuleSet &r = frtb::rule_set(rules);
        py::list linear, bent, values;
        for (const py::dict &d : trades)
        {
            const qm_::Trade trade = trade_of(d);
            const qm_::TradeRisks risks = qm_::trade_risks(trade, m);
            values.append(risks.value);
            for (const frtb::Sensitivity &s : frtb::sensitivities(r, risks.risks, c))
                linear.append(sensitivity_dict(s));
            if (!qm_::has_optionality(trade)) // MAR21.2(3), Art. 325e(2)
                continue;
            for (const frtb::CurvatureExposure &x :
                 frtb::curvature(r, m.currency, risks.value, risks.risks, c, [&](const qm_::MarketShock &shock)
                                 { return qm_::trade_value(trade, qm_::shocked(m, shock)); }))
            {
                py::dict e;
                e["risk_class"] = frtb::name(x.risk_class);
                e["bucket"] = x.bucket;
                e["name"] = x.name;
                e["up"] = x.up;
                e["down"] = x.down;
                e["fx_without_reporting_currency"] = x.fx_without_reporting_currency;
                bent.append(e);
            }
        }
        py::dict out;
        out["values"] = values;
        out["sensitivities"] = linear;
        out["curvature"] = bent;
        return out;
    }
} // namespace

void register_trade_risks(py::module_ &m)
{
    m.def(
        "trade_risks",
        [](const py::dict &trade, const py::dict &market, bool bumped)
        {
            const qm_::Trade t = trade_of(trade);
            const qm_::TradeMarket k = market_of(market);
            return risks_dict(bumped ? qm_::bumped_trade_risks(t, k) : qm_::trade_risks(t, k));
        },
        py::arg("trade"), py::arg("market"), py::arg("bumped") = false,
        "Value of a vanilla trade in the market's currency and its derivatives in every input it reads, by one "
        "backward sweep of the tape (bumped: by central differences, the check of the former).\n\n"
        "trade: a dict with a type: CASH, EQUITY, EQUITY_FUTURE, AMERICAN_OPTION, EUROPEAN_OPTION, AUTOCALL, FX, SWAP, "
        "SWAPTION, COLLARED_NOTE, BOND, INFLATION, RESETTING_SWAP, CDS, CDS_OPTION, COMMODITY_FORWARD, COMMODITY_OPTION.\n"
        "market: currency, curves {name: currency, times, rates}, equities {name: currency, spot, repo, "
        "dividend_yield}, fx {currency: value of one unit}, issuers {name: kind (CDS, BOND), curve, tenors, spreads, "
        "recovery}, volatilities {name: of (EQUITY, FX, RATE, COMMODITY, CREDIT), underlying, expiry, underlying_tenor, "
        "level}, inflation {name: currency, times, rates}, basis {name: currency, over, times, rates}, commodities "
        "{name: currency, times, prices}.");
    m.def("frtb_trade_sensitivities", &frtb_trade_sensitivities, py::arg("trades"), py::arg("market"),
          py::arg("classes"), py::kw_only(), py::arg("rules"),
          "The FRTB delta, vega and curvature positions of a list of trades, in the format of frtb_sbm_capital; the "
          "market's currency is the reporting currency. The trades and the market are those of trade_risks.\n\n"
          "classes: equities {name: bucket}, issuers {name: bucket, name, factor (BOND, CDS)}, commodities {name: bucket}.");
}
