#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/engines/analytic/cds.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/risk/regulatory/frtb_sensitivities.hpp"
#include "quantModeling/risk/trade_risks.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <map>
#include <numeric>
#include <random>

// Adjoint risks of vanilla trades, and the FRTB sensitivities made of them
// (blueprint/wp/37-frtb-sa.md, lot 2). The figures against the EBA's 2025
// exercise are in api/tests/test_frtb_trades.py.

namespace quantModeling
{
    namespace
    {
        using namespace frtb;

        /// The premium of a CDS quote accrues ACT/360.
        constexpr Real act360 = 365.0 / 360.0;

        TradeMarket market()
        {
            TradeMarket m;
            m.currency = "EUR";
            m.curves["EUR"] = {"EUR", {0.25, 1.0, 2.0, 5.0, 10.0, 30.0}, {0.019, 0.0185, 0.019, 0.022, 0.026, 0.028}};
            m.curves["USD"] = {"USD", {0.5, 1.0, 3.0, 7.0, 10.0}, {0.043, 0.041, 0.037, 0.038, 0.039}};
            m.curves["USD3M"] = {"USD", {0.5, 1.0, 3.0, 7.0, 10.0}, {0.045, 0.043, 0.039, 0.040, 0.041}};
            m.curves["JPY"] = {"JPY", {1.0, 10.0}, {0.005, 0.014}};
            m.equities["X"] = {"USD", 50.0, 0.004, 0.02};
            m.fx = {{"USD", 0.87}, {"JPY", 0.006}};
            m.issuers["CORP"] = {IssuerQuote::Kind::ParCds, "USD", {0.5, 1.0, 3.0, 5.0, 10.0}, {0.004, 0.005, 0.008, 0.011, 0.014}, 0.4};
            m.issuers["CORP BONDS"] = {IssuerQuote::Kind::BondSpread, "", {0.5, 1.0, 3.0, 5.0, 10.0}, {0.003, 0.004, 0.007, 0.009, 0.012}, 0.0};
            m.volatilities["X"] = {VolatilityOf::Equity, "X", 0.7, 0.0, 0.28};
            m.volatilities["EURUSD"] = {VolatilityOf::Fx, "EUR_USD", 0.63, 0.0, 0.08};
            m.volatilities["USDJPY"] = {VolatilityOf::Fx, "JPY_USD", 1.4, 0.0, 0.11};
            m.volatilities["2Yx5Y"] = {VolatilityOf::Rate, "USD", 2.0, 5.0, 0.0085};
            m.volatilities["X 4.6Y"] = {VolatilityOf::Equity, "X", 4.6, 0.0, 0.21};
            m.volatilities["GOLD"] = {VolatilityOf::Commodity, "GOLD", 1.1, 0.0, 0.17};
            m.volatilities["CORP"] = {VolatilityOf::Credit, "CORP", 0.5, 0.0, 0.45};
            for (int i = 1; i <= 12; ++i)
                m.volatilities["CAPLET " + std::to_string(i)] = {VolatilityOf::Rate, "USD", 0.25 * i, 0.25, 0.010};
            m.inflation["HICP"] = {"EUR", {1.0, 5.0, 10.0}, {0.018, 0.019, 0.021}};
            m.basis["USD"] = {{"USD", {1.0, 5.0}, {0.0006, 0.0011}}, "EUR"};
            m.commodities["GOLD"] = {"USD", {0.25, 1.0, 2.0}, {3400.0, 3500.0, 3600.0}};
            return m;
        }

        /// Six flat years of observations, for the note on X.
        AutocallTrade autocall()
        {
            AutocallTrade t{"X", "USD", "X 4.6Y", 1e6, 52.0, 0.06, 1.0, 0.6, 0.55, {}};
            for (int i = 0; i < 5; ++i)
                t.dates.push_back({0.6 + i, 0.63 + i});
            return t;
        }

        CollaredNoteTrade collared_note()
        {
            CollaredNoteTrade t{"USD", "USD", "USD3M", "CORP BONDS", 1e6, 0.015, 0.065, 0.035, {}, {}, {{0.25, 1.4e4}, {3.25, 1e6}}};
            for (int i = 1; i <= 12; ++i)
            {
                t.coupons.push_back({0.25 * i, 0.25 * (i + 1), 0.25 * (i + 1), 0.25});
                t.volatilities.push_back("CAPLET " + std::to_string(i));
            }
            return t;
        }

        /// Pays (1 + r)^5 - 1 and receives the growth of the index.
        InflationTrade inflation_swap()
        {
            return {"EUR", "EUR", "HICP", "", {{4.4, 4.5, 1.02e7}}, {{4.5, -1.1e7}}};
        }

        CdsOptionTrade cds_option(bool payer)
        {
            CreditDefaultSwap cds = make_cds(4.5, 0.009, 4, 1e7, payer);
            for (Time &t : cds.payment_times)
                t += 0.5;
            cds.accrual_start = cds.protection_start = 0.5;
            return {"USD", "USD", "CORP", "CORP", cds, -1.0, true};
        }

        CreditDefaultSwap seasoned_cds()
        {
            return to_time_axis(make_standard_cds(Date(2025, 6, 13), Date(2029, 12, 20), 0.01,
                                                  NullCalendar::instance(), 1e6));
        }

        std::map<std::string, Trade> trades()
        {
            CashFlows coupons;
            for (int i = 1; i <= 8; ++i)
                coupons.push_back({i - 0.3, i < 8 ? 3e4 : 1.03e6});
            const Real eur = 1e7, usd = 1.12e7;
            return {
                {"cash", CashTrade{"USD", 1e6}},
                {"shares", EquityTrade{"X", 1e4}},
                {"future", EquityFutureTrade{"X", "USD", -1e4, 48.0, 0.5}},
                {"american put", AmericanOptionTrade{"X", "USD", "X", 1e4, 52.0, 0.7, false}},
                {"american call", AmericanOptionTrade{"X", "USD", "X", -1e4, 52.0, 0.7, true}},
                {"forward", FxTrade{"USD", "USD", usd, "EUR", "EUR", eur, 0.5, "", 1.0}},
                {"fx call", FxTrade{"EUR", "EUR", eur, "USD", "USD", usd, 0.63, "EURUSD", -1.0}},
                {"cross", FxTrade{"JPY", "JPY", 1.5e9, "USD", "USD", eur, 1.4, "USDJPY", 1.0}},
                {"swap", SwapTrade{"USD", "USD", "USD3M", make_swap(0.3, 6.0, 0.038, 1, 4, 1e7, false), {{0.0, 1e5}, {0.3, -1e7}}}},
                {"swaption", SwaptionTrade{"USD", "USD", "USD3M", "2Yx5Y", Swaption(make_swap(2.0, 5.0, 0.04, 1, 4, 1e7, true), 2.0), -1.0}},
                {"bond", BondTrade{"USD", "USD", "CORP BONDS", coupons}},
                {"risk-free bond", BondTrade{"EUR", "EUR", "", coupons}},
                {"cds", CdsTrade{"USD", "USD", "CORP", seasoned_cds()}},
                {"european put", EuropeanOptionTrade{{"X", "USD", "X", 1e4, 52.0, 0.7, false}}},
                {"european call", EuropeanOptionTrade{{"X", "USD", "X", 1e4, 52.0, 0.7, true}}},
                {"autocall", autocall()},
                {"gold forward", CommodityForwardTrade{"GOLD", "USD", 3500.0, 3300.0, 0.6}},
                {"gold call", CommodityOptionTrade{"GOLD", "USD", "GOLD", 5000.0, 3450.0, 1.1, true}},
                {"gold put", CommodityOptionTrade{"GOLD", "USD", "GOLD", -5000.0, 3450.0, 1.1, false}},
                {"linker", InflationTrade{"EUR", "EUR", "HICP", "CORP BONDS", {{0.7, 0.9, 3e3}, {3.7, 3.9, 3e3}, {7.7, 7.9, 1.2e6}}, {}}},
                {"inflation swap", inflation_swap()},
                {"collared note", collared_note()},
                {"resetting swap", ResettingSwapTrade{"EUR", "EUR", "USD", 1e7, true, {{0.1, 0.35}, {0.35, 0.6}, {0.6, 4.1}, {4.1, 7.0}}}},
                {"cds payer option", cds_option(true)},
                {"cds receiver option", cds_option(false)},
            };
        }

        /// The derivative of each input, by kind, name and time.
        std::map<std::tuple<MarketFactor, std::string, Time>, Real> table(const TradeRisks &r)
        {
            std::map<std::tuple<MarketFactor, std::string, Time>, Real> out;
            for (const FactorRisk &x : r.risks)
                out[{x.factor, x.name, x.time}] = x.derivative;
            return out;
        }

        Real total(const TradeRisks &r, MarketFactor f)
        {
            Real sum = 0.0;
            for (const FactorRisk &x : r.risks)
                sum += x.factor == f ? x.derivative : 0.0;
            return sum;
        }

        FactorClasses classes()
        {
            FactorClasses c;
            c.equity_buckets["X"] = "5";
            c.issuers["CORP"] = {"6", "CORP", Factor::Cds, false};
            c.issuers["CORP BONDS"] = {"6", "CORP", Factor::Bond, false};
            c.commodity_buckets["GOLD"] = "7";
            return c;
        }

        DiscountCurve curve(const TradeMarket &m, const std::string &name)
        {
            const ZeroRates &z = m.curves.at(name);
            std::vector<Real> p;
            for (std::size_t i = 0; i < z.times.size(); ++i)
                p.push_back(std::exp(-z.times[i] * z.rates[i]));
            return DiscountCurve(z.times, p, CurveExtrapolation::FlatZeroRate);
        }

        std::vector<CurvatureExposure> bent(const Trade &t, const TradeMarket &m)
        {
            const TradeRisks r = trade_risks(t, m);
            return curvature(eu_crr(), m.currency, r.value, r.risks, classes(), [&](const MarketShock &s)
                             { return trade_value(t, shocked(m, s)); });
        }
    } // namespace

    // ---- the values are those of the library's pricers ----

    TEST(TradeValues, AreTheLibrarysPrices)
    {
        const TradeMarket m = market();
        const auto book = trades();
        const auto value = [&](const char *name)
        { return trade_value(book.at(name), m); };
        const DiscountCurve usd = curve(m, "USD"), usd3m = curve(m, "USD3M");
        const Real x = m.fx.at("USD");

        const auto &swap = std::get<SwapTrade>(book.at("swap"));
        EXPECT_NEAR(value("swap"), x * (value_swap(swap.swap, {usd, usd3m}).npv + 1e5 - 1e7 * usd.discount(0.3)), 1e-6);

        const auto &swaption = std::get<SwaptionTrade>(book.at("swaption"));
        const SwaptionForward f = swaption_forward(swaption.swaption, {usd, usd3m});
        EXPECT_NEAR(value("swaption"), -x * 1e7 * bachelier_swaption(true, f.forward, 0.04, 2.0, 0.0085, f.annuity), 1e-6);

        const IssuerQuote &q = m.issuers.at("CORP");
        std::vector<CdsQuote> quotes;
        for (std::size_t i = 0; i < q.tenors.size(); ++i)
            quotes.push_back({q.tenors[i], q.spreads[i] * act360});
        const CreditCurve credit = bootstrap_credit_curve(quotes, usd, 0.4);
        const CreditDefaultSwap cds = seasoned_cds();
        EXPECT_NEAR(value("cds"), x * cds_npv(cds, cds_legs(cds, usd, credit, 0.4)), 1e-7);

        const Real r = -std::log(usd.discount(0.7)) / 0.7;
        EXPECT_NEAR(value("american put"), x * 1e4 * alo_american_price(false, 50.0, 52.0, 0.7, r, 0.024, 0.28), 1e-6);

        // The receiver by parity: payer - receiver = the forward swap.
        SwaptionTrade receiver = swaption;
        receiver.quantity = 1.0;
        receiver.swaption.swap.payer = false;
        EXPECT_NEAR(-value("swaption") - trade_value(receiver, m), x * 1e7 * f.annuity * (f.forward - 0.04), 1e-6);

        // F = S e^{(r - repo - q) T}: 4.3 % - 0.4 % - 2 % over half a year.
        EXPECT_NEAR(value("future"), x * -1e4 * (50.0 * std::exp(0.5 * (0.043 - 0.004 - 0.02)) - 48.0), 1e-6);

        // Garman-Kohlhagen in dollars, turned into euros.
        const DiscountCurve eur = curve(m, "EUR");
        const Real S = 1.0 / x, K = 1.12, T = 0.63, sd = 0.08 * std::sqrt(T);
        const Real F = S * eur.discount(T) / usd.discount(T);
        const Real d1 = std::log(F / K) / sd + 0.5 * sd;
        const Real call = usd.discount(T) * (F * norm_cdf(d1) - K * norm_cdf(d1 - sd));
        EXPECT_NEAR(value("fx call"), -1e7 * call * x, 1e-6);
    }

    // ---- the adjoint ----

    TEST(TradeRisks, TheAdjointIsTheCentralDifference)
    {
        // Central differences of 1 bp, or 0.01 % of the level: they err by
        // h² V''' / 6, below 1e-6 of the largest risk of their kind for
        // maturities up to 10 years, plus the noise of the American price. An
        // option near its expiry bends within a few bp: 0.1 bp there.
        const TradeMarket m = market();
        for (const auto &[name, trade] : trades())
        {
            const TradeRisks adjoint = trade_risks(trade, m), bumped = bumped_trade_risks(trade, m, name == "collared note" || name.substr(0, 4) == "cds " ? 1e-5 : 1e-4);
            EXPECT_NEAR(adjoint.value, trade_value(trade, m), 1e-12 * std::max(1.0, std::abs(adjoint.value)) * 1e2) << name;
            ASSERT_EQ(adjoint.risks.size(), bumped.risks.size()) << name;
            const auto b = table(bumped);
            std::map<MarketFactor, Real> scale;
            for (const FactorRisk &r : bumped.risks)
                scale[r.factor] = std::max(scale[r.factor], std::abs(r.derivative));
            // An American price is differenced with that same step inside.
            const bool rough = name == "gold call" || name == "gold put";
            for (const FactorRisk &r : adjoint.risks)
                EXPECT_NEAR(r.derivative, b.at({r.factor, r.name, r.time}), (rough ? 2e-5 : 4e-6) * scale[r.factor] + 1e-7)
                    << name << " " << r.name << " " << r.time;
        }
    }

    TEST(TradeRisks, AQuotedCdsDependsOnItsOwnSpreadAlone)
    {
        // The contract of the 5-year quote is worth zero at any rate, and N
        // times its risky annuity times the move of its own quote: exact, and
        // through the implicit function only.
        const TradeMarket m = market();
        CreditDefaultSwap cds = make_cds(5.0, 0.011 * act360, 4);
        cds.notional = 1e6;
        const TradeRisks r = trade_risks(CdsTrade{"USD", "USD", "CORP", cds}, m);
        EXPECT_NEAR(r.value, 0.0, 1e-6);
        const IssuerQuote &q = m.issuers.at("CORP");
        std::vector<CdsQuote> quotes;
        for (std::size_t i = 0; i < q.tenors.size(); ++i)
            quotes.push_back({q.tenors[i], q.spreads[i] * act360});
        const DiscountCurve usd = curve(m, "USD");
        const Real annuity = cds_legs(cds, usd, bootstrap_credit_curve(quotes, usd, 0.4), 0.4).risky_annuity;
        for (const FactorRisk &x : r.risks)
        {
            const bool own_quote = x.factor == MarketFactor::CreditSpread && x.time == 5.0;
            if (x.factor != MarketFactor::FxSpot)
            {
                EXPECT_NEAR(x.derivative, own_quote ? 0.87e6 * act360 * annuity : 0.0, 1e-4) << x.name << " " << x.time;
            }
        }
    }

    TEST(TradeRisks, HomogeneousInTheExchangeRates)
    {
        // A trade between two foreign currencies: V is linear in the two rates
        // moved together, so Σ X ∂V/∂X = V (Euler).
        const TradeRisks r = trade_risks(trades().at("cross"), market());
        Real euler = 0.0;
        for (const FactorRisk &x : r.risks)
            euler += x.factor == MarketFactor::FxSpot ? x.level * x.derivative : 0.0;
        EXPECT_NEAR(euler, r.value, 1e-9 * std::abs(r.value));
    }

    TEST(TradeRisks, AFutureOnAShare)
    {
        // F = S e^{(r - repo - q) T}, undiscounted: the repo risk is the
        // opposite of the rate risk, and both are T times the spot's.
        const TradeRisks r = trade_risks(trades().at("future"), market());
        const Real spot = total(r, MarketFactor::EquitySpot) * 50.0;
        EXPECT_NEAR(total(r, MarketFactor::ZeroRate), 0.5 * spot, 1e-7);
        EXPECT_NEAR(total(r, MarketFactor::RepoRate), -0.5 * spot, 1e-7);
        EXPECT_LT(spot, 0.0);
    }

    // ---- the regulation's definitions ----

    TEST(FrtbSensitivities, TenorsShareASensitivity)
    {
        const auto &tenors = eu_crr().girr.tenors;
        for (Real t = 0.0; t < 40.0; t += 0.07)
        {
            Real sum = 0.0, mean = 0.0;
            for (const auto &[tenor, share] : assign_to_tenors(tenors, t))
            {
                EXPECT_GE(share, 0.0);
                sum += share;
                mean += share * tenor;
            }
            EXPECT_DOUBLE_EQ(sum, 1.0);
            // Linear: the shares keep the maturity, clamped to the ends.
            EXPECT_NEAR(mean, std::min(std::max(t, 0.25), 30.0), 1e-12);
        }
        ASSERT_EQ(assign_to_tenors(tenors, 5.0).size(), 1u);
        const auto four = assign_to_tenors(tenors, 4.5);
        ASSERT_EQ(four.size(), 2u);
        EXPECT_DOUBLE_EQ(four[0].second, 0.25); // 3 years
        EXPECT_DOUBLE_EQ(four[1].second, 0.75); // 5 years
        EXPECT_THROW(assign_to_tenors(tenors, -1.0), InvalidInput);
    }

    TEST(FrtbSensitivities, AreThePrescribedShifts)
    {
        // Each definition of Art. 325r and 325s, by the shift it prescribes and
        // by the adjoint: they differ by the convexity over the shift.
        const TradeMarket m = market();
        const auto book = trades();
        const auto sum = [&](const char *name, RiskClass c, Measure measure, Factor f)
        {
            Real s = 0.0;
            for (const Sensitivity &x : sensitivities(eu_crr(), trade_risks(book.at(name), m).risks, classes()))
                if (x.risk_class == c && x.measure == measure && x.factor == f)
                    s += x.amount;
            return s;
        };
        const auto shift = [&](const char *name, MarketShock s)
        { return (trade_value(book.at(name), shocked(m, s)) - trade_value(book.at(name), m)) / s.size; };
        using Kind = MarketShock::Kind;
        for (const char *name : {"swap", "swaption", "bond", "cds", "american put", "forward"})
        {
            const Real usd = shift(name, {Kind::Rates, "USD", 1e-4});
            Real own = 0.0;
            for (const Sensitivity &x : sensitivities(eu_crr(), trade_risks(book.at(name), m).risks, classes()))
                own += x.risk_class == RiskClass::Girr && x.measure == Measure::Delta && x.bucket == "USD" ? x.amount : 0.0;
            // The delta of an at-the-money swaption moves by about
            // 1 bp / (2 x 85 bp x sqrt(2 years)) = 0.4 % over half the shift.
            const Real convexity = std::string(name) == "swaption" ? 5e-3 : 2e-3;
            EXPECT_NEAR(own, usd, convexity * std::abs(usd) + 200.0) << name;
        }
        const Real cds = shift("cds", {Kind::Spreads, "CORP", 1e-4});
        EXPECT_NEAR(sum("cds", RiskClass::CsrNonSecuritisation, Measure::Delta, Factor::Cds), cds, 1e-3 * std::abs(cds));
        const Real bond = shift("bond", {Kind::Spreads, "CORP BONDS", 1e-4});
        EXPECT_NEAR(sum("bond", RiskClass::CsrNonSecuritisation, Measure::Delta, Factor::Bond), bond, 1e-3 * std::abs(bond));
        EXPECT_LT(bond, 0.0);
        EXPECT_GT(cds, 0.0); // protection bought
        EXPECT_NEAR(sum("shares", RiskClass::Equity, Measure::Delta, Factor::Spot), 0.87 * 50.0 * 1e4, 1e-6);
        const Real put = shift("american put", {Kind::Equity, "X", 0.01});
        EXPECT_NEAR(sum("american put", RiskClass::Equity, Measure::Delta, Factor::Spot), put, 0.05 * std::abs(put));
        EXPECT_NEAR(sum("cash", RiskClass::Fx, Measure::Delta, Factor::None), 0.87e6, 1e-6);
        // Vega, 1 % of the volatility: linear at the money.
        TradeMarket up = m;
        up.volatilities.at("2Yx5Y").level *= 1.01;
        const Real vega = (trade_value(book.at("swaption"), up) - trade_value(book.at("swaption"), m)) / 0.01;
        EXPECT_NEAR(sum("swaption", RiskClass::Girr, Measure::Vega, Factor::Yield), vega, 1e-3 * std::abs(vega));
    }

    TEST(FrtbSensitivities, VegaGoesToTheOptionAndResidualMaturities)
    {
        const auto s = sensitivities(eu_crr(), trade_risks(trades().at("swaption"), market()).risks, classes());
        std::map<std::pair<Time, Time>, Real> vega;
        for (const Sensitivity &x : s)
            if (x.measure == Measure::Vega)
                vega[{x.tenor, x.underlying_tenor}] = x.amount;
        // Expiry 2 years, half on 1 and half on 3; residual 5 years.
        ASSERT_EQ(vega.size(), 2u);
        const Real one = vega.at({1.0, 5.0}), three = vega.at({3.0, 5.0});
        EXPECT_DOUBLE_EQ(one, three);
        EXPECT_LT(one, 0.0); // sold
        // They feed the aggregation as they are.
        EXPECT_GT(capital(eu_crr(), "EUR", s, bent(trades().at("swaption"), market())).requirement, 0.0);
    }

    TEST(FrtbSensitivities, CurvatureOfOptions)
    {
        const TradeMarket m = market();
        const auto book = trades();
        const auto of = [](const std::vector<CurvatureExposure> &x, RiskClass c)
        {
            for (const CurvatureExposure &e : x)
                if (e.risk_class == c)
                    return e;
            throw std::runtime_error("no such exposure");
        };
        // Long convexity gains on both sides, short convexity loses on both.
        const CurvatureExposure put = of(bent(book.at("american put"), m), RiskClass::Equity);
        EXPECT_LT(put.up, 0.0);
        EXPECT_LT(put.down, 0.0);
        const CurvatureExposure sold = of(bent(book.at("fx call"), m), RiskClass::Fx);
        EXPECT_GT(sold.up, 0.0);
        EXPECT_GT(sold.down, 0.0);
        EXPECT_FALSE(sold.fx_without_reporting_currency);
        // A foreign share: linear in its currency.
        const CurvatureExposure currency = of(bent(book.at("american put"), m), RiskClass::Fx);
        EXPECT_NEAR(currency.up, 0.0, 1e-7);
        EXPECT_NEAR(currency.down, 0.0, 1e-7);
        // Yen against dollar seen from the euro: two factors, both over 1.5.
        int scaled = 0;
        for (const CurvatureExposure &e : bent(book.at("cross"), m))
            scaled += e.fx_without_reporting_currency;
        EXPECT_EQ(scaled, 2);
        // The forward left by a call bought and a put sold at one strike has none.
        FxTrade call = std::get<FxTrade>(book.at("fx call")), other = call;
        call.quantity = 1.0;
        std::swap(other.receive_currency, other.pay_currency);
        std::swap(other.receive_curve, other.pay_curve);
        std::swap(other.receive, other.pay);
        other.quantity = -1.0;
        const auto a = bent(call, m), b = bent(other, m);
        const CurvatureExposure fa = of(a, RiskClass::Fx), fb = of(b, RiskClass::Fx);
        EXPECT_NEAR(fa.up + fb.up, 0.0, 1e-6);
        EXPECT_NEAR(fa.down + fb.down, 0.0, 1e-6);
        EXPECT_LT(fa.up, -1e4);
    }

    TEST(MarketShocks, MoveOneInputByTheSizeAsked)
    {
        // Relative for a spot or a currency, V(x (1 + RW)) and not
        // V(x e^RW); absolute for rates and spreads (Art. 325g(1), 325ax).
        const TradeMarket m = market();
        using Kind = MarketShock::Kind;
        EXPECT_DOUBLE_EQ(shocked(m, {Kind::Equity, "X", 0.3}).equities.at("X").spot, 65.0);
        EXPECT_DOUBLE_EQ(shocked(m, {Kind::Fx, "USD", -0.1}).fx.at("USD"), 0.783);
        EXPECT_DOUBLE_EQ(shocked(m, {Kind::Fx, "USD", -0.1}).fx.at("JPY"), 0.006);
        const TradeMarket rates = shocked(m, {Kind::Rates, "USD", 0.01}), spreads = shocked(m, {Kind::Spreads, "CORP", 0.01});
        for (const char *curve : {"USD", "USD3M"})
            for (std::size_t i = 0; i < 5; ++i)
                EXPECT_NEAR(rates.curves.at(curve).rates[i], m.curves.at(curve).rates[i] + 0.01, 1e-15);
        EXPECT_EQ(rates.curves.at("EUR").rates, m.curves.at("EUR").rates);
        for (std::size_t i = 0; i < 5; ++i)
            EXPECT_NEAR(spreads.issuers.at("CORP").spreads[i], m.issuers.at("CORP").spreads[i] + 0.01, 1e-15);
        EXPECT_EQ(spreads.issuers.at("CORP BONDS").spreads, m.issuers.at("CORP BONDS").spreads);
    }

    TEST(FrtbSensitivities, CurvatureIsTheLossBeyondTheWholeDelta)
    {
        // Art. 325g(1), written out here: -(V(shocked) - V -/+ RW s), s the sum
        // of the deltas over every tenor. The weights are read from the printed
        // tables: equity bucket 5, 30 %; FX, 15 %; the highest rate weight of the
        // dollar, 1.7 % / sqrt 2 (Art. 325ae(1) and (3), 325ap, 325av, 325ax(6)).
        const TradeMarket m = market();
        const auto book = trades();
        const auto check = [&](const char *name, MarketShock::Kind kind, const std::string &what, RiskClass c, Real rw,
                               Real s)
        {
            const Trade &t = book.at(name);
            const Real v = trade_value(t, m);
            const Real up = -(trade_value(t, shocked(m, {kind, what, rw})) - v - rw * s);
            const Real down = -(trade_value(t, shocked(m, {kind, what, -rw})) - v + rw * s);
            ASSERT_GT(std::abs(up), 100.0) << name;
            int found = 0;
            for (const CurvatureExposure &e : bent(t, m))
                if (e.risk_class == c)
                {
                    ++found;
                    EXPECT_NEAR(e.up, up, 1e-3 * std::abs(up)) << name;
                    EXPECT_NEAR(e.down, down, 1e-3 * std::abs(down)) << name;
                }
            EXPECT_EQ(found, 1) << name;
        };
        // The deltas by bumps of the value, not by the code under test.
        const auto slope = [&](const char *name, MarketShock::Kind kind, const char *what)
        {
            const Real h = 1e-5;
            return (trade_value(book.at(name), shocked(m, {kind, what, h})) -
                    trade_value(book.at(name), shocked(m, {kind, what, -h}))) /
                   (2.0 * h);
        };
        using Kind = MarketShock::Kind;
        check("swaption", Kind::Rates, "USD", RiskClass::Girr, 0.017 / std::sqrt(2.0),
              slope("swaption", Kind::Rates, "USD"));
        check("american put", Kind::Equity, "X", RiskClass::Equity, 0.30, slope("american put", Kind::Equity, "X"));
        // EUR/USD is a liquid pair: 15 % / sqrt 2.
        check("fx call", Kind::Fx, "USD", RiskClass::Fx, 0.15 / std::sqrt(2.0), slope("fx call", Kind::Fx, "USD"));
    }

    TEST(FrtbSensitivities, CurvatureOfAnIssuersSpreads)
    {
        // No trade of the library is an option on a spread, so the value is a
        // formula: V = 5 (a + b) + 400 (a + b)^2 on two tenors moved together.
        // The loss keeps the square alone, 400 (2 RW)^2, whatever the slope.
        const auto value = [](Real move)
        { return 5e4 * 2.0 * move + 4e6 * 4.0 * move * move; };
        std::vector<FactorRisk> risks(2);
        for (std::size_t i = 0; i < 2; ++i)
        {
            risks[i].factor = MarketFactor::CreditSpread;
            risks[i].name = "CORP";
            risks[i].time = i == 0 ? 3.0 : 5.0;
            risks[i].derivative = 5e4;
        }
        const auto x = curvature(eu_crr(), "EUR", 0.0, risks, classes(), [&](const MarketShock &s)
                                 {
                                     EXPECT_EQ(s.kind, MarketShock::Kind::Spreads);
                                     EXPECT_EQ(s.name, "CORP");
                                     return value(s.size); });
        ASSERT_EQ(x.size(), 1u);
        EXPECT_EQ(x[0].risk_class, RiskClass::CsrNonSecuritisation);
        EXPECT_EQ(x[0].bucket, "6");
        const Real rw = curvature_risk_weight(eu_crr(), "EUR", RiskClass::CsrNonSecuritisation, "6");
        EXPECT_NEAR(x[0].up, -1.6e7 * rw * rw, 1e-6);
        EXPECT_NEAR(x[0].down, -1.6e7 * rw * rw, 1e-6);
    }

    TEST(FrtbSensitivities, WhatEachRowCarries)
    {
        TradeMarket m = market();
        // Quoted at 2 years, a tenor of the rates and not of the spreads.
        m.issuers.at("CORP").tenors = m.issuers.at("CORP BONDS").tenors = {0.5, 1.0, 2.0, 5.0, 10.0};
        const auto book = trades();
        const auto rows = [&](const char *name, const FactorClasses &c)
        { return sensitivities(eu_crr(), trade_risks(book.at(name), m).risks, c); };
        // FX vega: sigma dV/dsigma, by a bump of 1 % of the volatility.
        TradeMarket up = m, down = m;
        up.volatilities.at("EURUSD").level *= 1.01;
        down.volatilities.at("EURUSD").level *= 0.99;
        const Real vega = (trade_value(book.at("fx call"), up) - trade_value(book.at("fx call"), down)) / 0.02;
        Real fx = 0.0;
        for (const Sensitivity &s : rows("fx call", classes()))
            fx += s.measure == Measure::Vega ? s.amount : 0.0;
        EXPECT_NEAR(fx, vega, 1e-3 * std::abs(vega));
        // Repo: dV/drepo itself, for a share worth 50 dollars; -T times the spot's.
        Real spot = 0.0, repo = 0.0;
        for (const Sensitivity &s : rows("future", classes()))
        {
            spot += s.factor == Factor::Spot ? s.amount : 0.0;
            repo += s.factor == Factor::Repo ? s.amount : 0.0;
        }
        EXPECT_NEAR(repo, -0.5 * spot, 1e-7);
        // Credit: its own five tenors, not those of the rates (0.25, 2, 15...).
        FactorClasses covered = classes();
        covered.issuers.at("CORP BONDS").best_quality_covered_bond = true;
        covered.issuers.at("CORP BONDS").bucket = "8";
        int credit = 0;
        for (const char *name : {"cds", "bond"})
            for (const Sensitivity &s : rows(name, covered))
                if (s.risk_class == RiskClass::CsrNonSecuritisation)
                {
                    ++credit;
                    EXPECT_TRUE(s.tenor == 0.5 || s.tenor == 1.0 || s.tenor == 3.0 || s.tenor == 5.0 || s.tenor == 10.0)
                        << s.tenor;
                    EXPECT_EQ(s.best_quality_covered_bond, std::string(name) == "bond");
                }
        EXPECT_GE(credit, 10);
    }

    TEST(FrtbSensitivities, TheVegaOfAFourYearSwapIsSharedBetweenThreeAndFive)
    {
        TradeMarket m = market();
        m.volatilities["2Yx4Y"] = {VolatilityOf::Rate, "USD", 2.0, 4.5, 0.0085};
        const Swaption four(make_swap(2.0, 4.5, 0.04, 2, 4, 1e7, true), 2.0);
        const TradeRisks r = trade_risks(SwaptionTrade{"USD", "USD", "USD3M", "2Yx4Y", four, 1.0}, m);
        Real three = 0.0, five = 0.0, all = 0.0;
        for (const Sensitivity &s : sensitivities(eu_crr(), r.risks, classes()))
            if (s.measure == Measure::Vega)
            {
                all += s.amount;
                three += s.underlying_tenor == 3.0 ? s.amount : 0.0;
                five += s.underlying_tenor == 5.0 ? s.amount : 0.0;
            }
        ASSERT_GT(all, 0.0);
        EXPECT_NEAR(three, 0.25 * all, 1e-9 * all);
        EXPECT_NEAR(five, 0.75 * all, 1e-9 * all);
    }

    // ---- options of one date, notes, inflation, basis, commodities ----

    TEST(TradeValues, EuropeanOptions)
    {
        const TradeMarket m = market();
        const auto book = trades();
        const auto value = [&](const char *name)
        { return trade_value(book.at(name), m); };
        const DiscountCurve usd = curve(m, "USD");
        // C - P = S e^{-(repo + q) T} - K P(T); never worth more than the American one.
        EXPECT_NEAR(value("european call") - value("european put"),
                    0.87e4 * (50.0 * std::exp(-0.024 * 0.7) - 52.0 * usd.discount(0.7)), 1e-6);
        EXPECT_LT(value("european put"), value("american put"));
        EXPECT_LE(value("european call"), -value("american call") + 1e-6);

        // On a CDS: payer less receiver is the forward contract, the loss of a
        // default before the expiry included.
        const CdsOptionTrade payer = cds_option(true);
        const IssuerQuote &q = m.issuers.at("CORP");
        std::vector<CdsQuote> quotes;
        for (std::size_t i = 0; i < q.tenors.size(); ++i)
            quotes.push_back({q.tenors[i], q.spreads[i] * act360});
        const CreditCurve credit = bootstrap_credit_curve(quotes, usd, 0.4);
        const Real before = 1e7 * 0.6 * (1.0 - credit.survival(0.5)) * usd.discount(0.5);
        const Real forward = trade_value(CdsTrade{"USD", "USD", "CORP", payer.cds}, m) + 0.87 * before;
        EXPECT_NEAR(-value("cds payer option") + value("cds receiver option"), forward, 1e-5);
        CdsOptionTrade single_name = payer;
        single_name.front_end_protection = false;
        EXPECT_LT(-trade_value(single_name, m), -value("cds payer option"));
    }

    TEST(TradeValues, SpreadsBelowZero)
    {
        // A curvature shock may exceed an index's spread, and has no floor
        // (MAR21.8 FAQ7). The contract of a quote is worth zero on it, whatever
        // its sign; a receiver is then the forward contract and a payer nothing.
        TradeMarket m = shocked(market(), {MarketShock::Kind::Spreads, "CORP", -0.012});
        const IssuerQuote &q = m.issuers.at("CORP");
        for (std::size_t i = 0; i < q.tenors.size(); ++i)
        {
            CreditDefaultSwap cds = make_cds(q.tenors[i], q.spreads[i] * act360, 4);
            EXPECT_NEAR(trade_value(CdsTrade{"USD", "USD", "CORP", cds}, m), 0.0, 1e-11) << q.tenors[i];
        }
        m = shocked(market(), {MarketShock::Kind::Spreads, "CORP", -0.02});
        const Real receiver = trade_value(cds_option(false), m);
        EXPECT_EQ(trade_value(cds_option(true), m), 0.0);
        CdsOptionTrade knocked_out = cds_option(false);
        knocked_out.front_end_protection = false;
        EXPECT_NEAR(trade_value(knocked_out, m), trade_value(CdsTrade{"USD", "USD", "CORP", cds_option(true).cds}, m), 1e-4);
        EXPECT_LT(receiver, -4e5); // sold, 2 % away on four years
        // An inverted curve, as quoted, whose long end a shock takes lower
        // than positive hazard rates allow: the capital still needs a figure.
        m = market();
        m.issuers.at("CORP").tenors = {1.0, 5.0};
        m.issuers.at("CORP").spreads = {0.03, 0.02};
        EXPECT_TRUE(std::isfinite(trade_value(cds_option(false), m)));
        m = shocked(m, {MarketShock::Kind::Spreads, "CORP", -0.019});
        EXPECT_NEAR(trade_value(CdsTrade{"USD", "USD", "CORP", make_cds(5.0, 0.001 * act360, 4)}, m), 0.0, 1e-11);
        // Without a shock a zero spread is an error of the data.
        m = market();
        m.issuers.at("CORP").spreads.back() = 0.0;
        EXPECT_ANY_THROW(trade_value(cds_option(false), m));
    }

    TEST(TradeValues, CommoditiesAreForwards)
    {
        TradeMarket m = market();
        const auto book = trades();
        // Linear between 0.25 and 1 year: F(0.6) = 3400 + 100 (0.35 / 0.75).
        const Real F = 3400.0 + 100.0 * 0.35 / 0.75;
        EXPECT_NEAR(trade_value(book.at("gold forward"), m), 0.87 * 3500.0 * (F - 3300.0) * curve(m, "USD").discount(0.6), 1e-6);
        // Without a rate there is nothing to gain from an early exercise on a
        // forward: Black's price, and call less put is F - K.
        for (Real &rate : m.curves.at("USD").rates)
            rate = 1e-9;
        const Real f = 3510.0, sd = 0.17 * std::sqrt(1.1), d = std::log(f / 3450.0) / sd + 0.5 * sd;
        EXPECT_NEAR(trade_value(book.at("gold call"), m), 0.87 * 5000.0 * (f * norm_cdf(d) - 3450.0 * norm_cdf(d - sd)), 0.5);
        EXPECT_NEAR(trade_value(book.at("gold call"), m) + trade_value(book.at("gold put"), m), 0.87 * 5000.0 * 60.0, 0.5);
    }

    TEST(TradeValues, AnAutocallableIsItsMonteCarlo)
    {
        // The same note by simulating the spot at its dates.
        const TradeMarket m = market();
        const AutocallTrade t = autocall();
        const DiscountCurve usd = curve(m, "USD");
        std::mt19937_64 rng(7);
        std::normal_distribution<Real> normal;
        const int paths = 200000;
        Real sum = 0.0, squares = 0.0;
        for (int p = 0; p < paths; ++p)
        {
            Real spot = 50.0, before = 0.0, paid = 0.0;
            for (std::size_t k = 0; k < t.dates.size(); ++k)
            {
                const auto [seen, payment] = t.dates[k];
                const Real dt = seen - before;
                const Real growth = (k ? usd.discount(before) : 1.0) / usd.discount(seen) * std::exp(-0.024 * dt);
                spot *= growth * std::exp(-0.5 * 0.21 * 0.21 * dt + 0.21 * std::sqrt(dt) * normal(rng));
                before = seen;
                const Real level = spot / 52.0;
                Real flow = level >= 0.6 ? 0.06 : 0.0;
                const bool stops = level >= 1.0;
                if (stops || k + 1 == t.dates.size())
                    flow += level >= 0.55 ? 1.0 : level;
                paid += flow * usd.discount(payment);
                if (stops)
                    break;
            }
            sum += paid;
            squares += paid * paid;
        }
        const Real mean = sum / paths, error = std::sqrt((squares / paths - mean * mean) / paths);
        EXPECT_NEAR(trade_value(t, m) / 0.87e6, mean, 4.0 * error);
        EXPECT_LT(error, 1e-3);
    }

    TEST(TradeValues, AnAutocallableWithTwoCloseDates)
    {
        // Two dates two days apart, by a fine trapezoid over the first: what is
        // integrated there varies on the scale of the two days.
        const TradeMarket m = market();
        AutocallTrade t = autocall();
        t.dates = {{4.595, 4.6}, {4.6, 4.63}};
        const DiscountCurve usd = curve(m, "USD");
        const auto log_forward = [&](Time s)
        { return std::log(50.0 / 52.0) - 0.024 * s - std::log(usd.discount(s)); };
        const Real s1 = 0.21 * std::sqrt(4.595), s2 = 0.21 * std::sqrt(0.005);
        const Real m1 = log_forward(4.595) - 0.5 * s1 * s1, jump = log_forward(4.6) - log_forward(4.595) - 0.5 * s2 * s2;
        const auto above = [](Real mean, Real level, Real sd)
        { return norm_cdf((mean - std::log(level)) / sd); };
        const auto last = [&](Real x)
        {
            const Real mean = x + jump;
            return usd.discount(4.63) * (0.06 * above(mean, 0.6, s2) + above(mean, 0.55, s2) +
                                         std::exp(mean + 0.5 * s2 * s2) * norm_cdf((std::log(0.55) - mean) / s2 - s2));
        };
        Real expected = usd.discount(4.6) * (0.06 * above(m1, 0.6, s1) + above(m1, 1.0, s1));
        const int n = 400000;
        const Real low = m1 - 9.0 * s1, h = -low / n;
        for (int i = 0; i <= n; ++i)
        {
            const Real x = low + i * h, z = (x - m1) / s1;
            expected += (i == 0 || i == n ? 0.5 : 1.0) * h * last(x) * std::exp(-0.5 * z * z) / (s1 * std::sqrt(2.0 * M_PI));
        }
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * expected, 0.01);
    }

    TEST(TradeValues, AnAutocallableOfOneDateIsAFormula)
    {
        // c N(d(B)) + N(d(P)) + put part, d(x) = ln(F / x) / sd - sd / 2; and a
        // barrier never reached, or always, leaves the bond.
        TradeMarket m = market();
        AutocallTrade t = autocall();
        t.dates = {{4.6, 4.63}};
        const DiscountCurve usd = curve(m, "USD");
        const Real F = 50.0 / 52.0 * std::exp(-0.024 * 4.6) / usd.discount(4.6), sd = 0.21 * std::sqrt(4.6);
        const auto above = [&](Real x)
        { return norm_cdf(std::log(F / x) / sd - 0.5 * sd); };
        const Real expected = 0.06 * above(0.6) + above(0.55) + F * norm_cdf(std::log(0.55 / F) / sd - 0.5 * sd);
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * usd.discount(4.63) * expected, 1e-4);

        // A week before the first date, and the day before: the same note as
        // with that date's outcome known.
        t = autocall();
        t.dates[0] = {1e-6, 0.03};
        m.equities.at("X").spot = 60.0;
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * 1.06 * usd.discount(0.03), 1e-3);
        m.equities.at("X").spot = 50.0;
        AutocallTrade rest = t;
        rest.dates.erase(rest.dates.begin());
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * 0.06 * usd.discount(0.03) + trade_value(rest, m), 1.0);

        t = autocall();
        t.protection = t.coupon_barrier = 1e-7;
        t.autocall = 1e3;
        Real bond = usd.discount(4.63);
        for (const auto &[seen, payment] : t.dates)
            bond += 0.06 * usd.discount(payment);
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * bond, 1.0);
    }

    TEST(TradeValues, ACollaredNoteWithoutItsCollarIsAFloater)
    {
        TradeMarket m = market();
        CollaredNoteTrade t = collared_note();
        const Real collared = trade_value(t, m);
        t.floor = -1.0;
        const Real capped = trade_value(t, m);
        t.cap = 2.0;
        const Real plain = trade_value(t, m);
        EXPECT_GT(collared, capped); // the holder owns the floor and has sold the cap
        EXPECT_GT(plain, capped);
        // Projected and discounted on one curve, without margin nor spread: par at the first reset.
        t.margin = 0.0;
        t.projection = "USD";
        t.issuer.clear();
        t.known = {{3.25, 1e6}};
        EXPECT_NEAR(trade_value(t, m), 0.87e6 * curve(m, "USD").discount(0.25), 1e-5);
    }

    TEST(TradeRisks, InflationAndBasis)
    {
        TradeMarket m = market();
        // One growth at b(T) over T: dV/db is T times the indexed leg, whole.
        const TradeRisks r = trade_risks(inflation_swap(), m);
        const DiscountCurve eur = curve(m, "EUR");
        const Real growth = std::exp((1.0 * 0.018 * (5.0 - 4.4) + 5.0 * 0.019 * (4.4 - 1.0)) / 4.0);
        EXPECT_NEAR(r.value, (1.02e7 * growth - 1.1e7) * eur.discount(4.5), 1e-5);
        EXPECT_NEAR(total(r, MarketFactor::InflationRate), (1.0 * (5.0 - 4.4) + 5.0 * (4.4 - 1.0)) / 4.0 * 1.02e7 * growth * eur.discount(4.5), 1e-4);
        int inflation = 0, basis = 0;
        for (const Sensitivity &s : sensitivities(eu_crr(), r.risks, classes()))
            if (s.factor == Factor::Inflation)
            {
                ++inflation;
                EXPECT_EQ(s.bucket, "EUR");
                EXPECT_EQ(s.name, "HICP");
            }
        EXPECT_EQ(inflation, 3);

        // A resetting swap has no value without a basis, at any rate or exchange
        // rate, and none in the exchange rate with one.
        const Trade swap = trades().at("resetting swap");
        const TradeRisks x = trade_risks(swap, m);
        EXPECT_LT(x.value, 0.0); // receives the currency whose basis is positive
        EXPECT_EQ(total(x, MarketFactor::FxSpot), 0.0);
        for (const Sensitivity &s : sensitivities(eu_crr(), x.risks, classes()))
            if (s.factor == Factor::Basis)
            {
                ++basis;
                EXPECT_EQ(s.bucket, "USD");
                EXPECT_EQ(s.name, "EUR");
            }
        EXPECT_EQ(basis, 2);
        // All the factors feed the aggregation as they are.
        EXPECT_GT(capital(eu_crr(), "EUR", sensitivities(eu_crr(), x.risks, classes()), {}).requirement, 0.0);
        m.basis.at("USD").spreads.rates = {0.0, 0.0};
        EXPECT_EQ(trade_value(swap, m), 0.0);
    }

    TEST(FrtbSensitivities, CommoditiesAndCreditOptions)
    {
        const TradeMarket m = market();
        const auto book = trades();
        const TradeRisks gold = trade_risks(book.at("gold call"), m);
        const Real h = 1e-4;
        const auto moved = [&](Real size)
        { return trade_value(book.at("gold call"), shocked(m, {MarketShock::Kind::Commodity, "GOLD", size})); };
        Real delta = 0.0, vega = 0.0;
        for (const Sensitivity &s : sensitivities(eu_crr(), gold.risks, classes()))
            if (s.risk_class == RiskClass::Commodity)
            {
                EXPECT_EQ(s.bucket, "7");
                (s.measure == Measure::Vega ? vega : delta) += s.amount;
            }
        EXPECT_NEAR(delta, (moved(h) - moved(-h)) / (2.0 * h), 1e-4 * delta);
        TradeMarket up = m, down = m;
        up.volatilities.at("GOLD").level *= 1.01;
        down.volatilities.at("GOLD").level *= 0.99;
        EXPECT_NEAR(vega, (trade_value(book.at("gold call"), up) - trade_value(book.at("gold call"), down)) / 0.02, 1e-3 * vega);
        // The loss beyond the delta under the 20 % of precious metals (Art. 325as).
        int found = 0;
        for (const CurvatureExposure &e : bent(book.at("gold call"), m))
            if (e.risk_class == RiskClass::Commodity)
            {
                ++found;
                EXPECT_EQ(e.name, "GOLD");
                EXPECT_NEAR(e.up, -(moved(0.2) - moved(0.0) - 0.2 * delta), 1.0);
                EXPECT_NEAR(e.down, -(moved(-0.2) - moved(0.0) + 0.2 * delta), 1.0);
            }
        EXPECT_EQ(found, 1);

        Real credit = 0.0;
        for (const Sensitivity &s : sensitivities(eu_crr(), trade_risks(book.at("cds payer option"), m).risks, classes()))
            if (s.risk_class == RiskClass::CsrNonSecuritisation && s.measure == Measure::Vega)
            {
                EXPECT_EQ(s.bucket, "6");
                EXPECT_EQ(s.name, "CORP");
                credit += s.amount;
            }
        EXPECT_LT(credit, 0.0); // sold
        for (const char *name : {"gold call", "collared note", "autocall", "european put", "cds payer option", "linker"})
            EXPECT_GT(capital(eu_crr(), "EUR", sensitivities(eu_crr(), trade_risks(book.at(name), m).risks, classes()),
                              has_optionality(book.at(name)) ? bent(book.at(name), m) : std::vector<CurvatureExposure>{})
                          .requirement,
                      0.0)
                << name;
    }

    TEST(TradeRefusals, OfTheNotesAndTheNewInputs)
    {
        const TradeMarket m = market();
        const auto refused = [&](const Trade &t)
        {
            EXPECT_THROW(trade_value(t, m), InvalidInput);
            EXPECT_THROW(trade_risks(t, m), InvalidInput);
        };
        AutocallTrade note = autocall();
        note.dates[2].first = note.dates[1].first;
        refused(note);
        note = autocall();
        note.protection = 0.7; // above the coupon barrier
        refused(note);
        note = autocall();
        note.dates.clear();
        refused(note);
        CollaredNoteTrade floater = collared_note();
        floater.volatilities.pop_back();
        refused(floater);
        floater = collared_note();
        floater.cap = 0.01;
        refused(floater);
        InflationTrade swap = inflation_swap();
        swap.inflation = "RPI";
        refused(swap);
        swap = inflation_swap();
        swap.indexed[0].payment = -0.1;
        refused(swap);
        refused(ResettingSwapTrade{"USD", "USD", "USD", 1e7, true, {{0.1, 1.0}}}); // the basis is over the euro
        refused(ResettingSwapTrade{"EUR", "EUR", "USD", 1e7, true, {{-0.1, 1.0}}});
        refused(CommodityForwardTrade{"BRENT", "USD", 1.0, 70.0, 0.5});
        refused(CommodityOptionTrade{"GOLD", "USD", "X", 1.0, 3000.0, 0.7, true});
        CdsOptionTrade option = cds_option(true);
        option.cds.accrual_start = 0.0;
        refused(option);
        EXPECT_THROW(shocked(m, {MarketShock::Kind::Commodity, "BRENT", 0.1}), InvalidInput);
        auto put = std::get<EuropeanOptionTrade>(trades().at("european put"));
        put.strike = -50.0;
        refused(put);
        const auto refused_on = [](const char *name, const TradeMarket &wrong)
        { EXPECT_THROW(trade_risks(trades().at(name), wrong), InvalidInput) << name; };
        TradeMarket wrong = m;
        wrong.equities.at("X").spot = -50.0;
        refused_on("european put", wrong);
        refused_on("autocall", wrong);
        wrong = m;
        wrong.commodities.at("GOLD").prices[1] = std::nan("");
        refused_on("gold forward", wrong);
        wrong = m;
        wrong.commodities.at("GOLD").times = {0.25, 0.25, 2.0};
        refused_on("gold forward", wrong);
        for (const char *name : {"european put", "autocall", "gold call", "collared note", "cds payer option"})
            EXPECT_TRUE(has_optionality(trades().at(name))) << name;
        for (const char *name : {"gold forward", "linker", "inflation swap", "resetting swap"})
            EXPECT_FALSE(has_optionality(trades().at(name))) << name;
    }

    TEST(TradeRefusals, WhatIsPastOrQuotedForAnotherTrade)
    {
        const TradeMarket m = market();
        const auto book = trades();
        const auto refused = [&](const Trade &t, const TradeMarket &market)
        {
            EXPECT_THROW(trade_value(t, market), InvalidInput);
            EXPECT_THROW(trade_risks(t, market), InvalidInput);
        };
        FxTrade option = std::get<FxTrade>(book.at("fx call")), forward = std::get<FxTrade>(book.at("forward"));
        option.time = -0.1;
        refused(option, m);
        option.time = 0.0;
        refused(option, m);
        option.time = 0.8; // the quote is at 0.63
        refused(option, m);
        forward.time = -0.1;
        refused(forward, m);
        option = std::get<FxTrade>(book.at("fx call"));
        option.volatility = "EURJPY";
        TradeMarket other = m;
        other.volatilities["EURJPY"] = {VolatilityOf::Fx, "EUR_JPY", 0.63, 0.0, 0.08};
        refused(option, other);
        for (const Real level : {-0.08, 0.0, std::nan("")})
        {
            other = m;
            other.volatilities.at("EURUSD").level = level;
            refused(book.at("fx call"), other);
        }
        other = m;
        other.volatilities.at("X").underlying = "Y";
        refused(book.at("american put"), other);
        other = m;
        other.volatilities.at("2Yx5Y").underlying_tenor = 10.0;
        refused(book.at("swaption"), other);
        other = m;
        other.volatilities.at("2Yx5Y").underlying = "EUR";
        refused(book.at("swaption"), other);

        BondTrade bond = std::get<BondTrade>(book.at("bond"));
        bond.flows.push_back({-0.2, 3e4});
        refused(bond, m);
        bond.issuer.clear();
        refused(bond, m);
        EquityFutureTrade future = std::get<EquityFutureTrade>(book.at("future"));
        future.expiry = -0.01;
        refused(future, m);
        SwapTrade swap = std::get<SwapTrade>(book.at("swap"));
        swap.known.push_back({-0.1, 1.0});
        refused(swap, m);
        swap = std::get<SwapTrade>(book.at("swap"));
        swap.swap.fixed_leg.front().payment = -0.1;
        refused(swap, m);
        swap = std::get<SwapTrade>(book.at("swap"));
        swap.swap.floating_leg.front().start = -0.1; // already fixed: it belongs in `known`
        refused(swap, m);
    }

    TEST(TradeRefusals, WhatTheMarketDoesNotHave)
    {
        const TradeMarket m = market();
        EXPECT_THROW(trade_value(EquityTrade{"Y", 1.0}, m), InvalidInput);
        EXPECT_THROW(trade_value(CashTrade{"GBP", 1.0}, m), InvalidInput);
        EXPECT_THROW(trade_value(BondTrade{"USD", "EUR", "", {{1.0, 1.0}}}, m), InvalidInput); // a curve of another currency
        EXPECT_THROW(trade_value(CdsTrade{"USD", "USD", "CORP BONDS", seasoned_cds()}, m), InvalidInput);
        EXPECT_THROW(trade_risks(AmericanOptionTrade{"X", "USD", "EURUSD", 1.0, 50.0, 1.0, true}, m), InvalidInput);
        EXPECT_THROW(shocked(m, {MarketShock::Kind::Equity, "Y", 0.1}), InvalidInput);
        EXPECT_THROW(sensitivities(eu_crr(), trade_risks(EquityTrade{"X", 1.0}, m).risks, {}), InvalidInput);
        EXPECT_FALSE(has_optionality(trades().at("swap")));
        EXPECT_TRUE(has_optionality(trades().at("swaption")));
    }

} // namespace quantModeling
