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
            return m;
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
        // maturities up to 10 years, plus the noise of the American price.
        const TradeMarket m = market();
        for (const auto &[name, trade] : trades())
        {
            const TradeRisks adjoint = trade_risks(trade, m), bumped = bumped_trade_risks(trade, m);
            EXPECT_NEAR(adjoint.value, trade_value(trade, m), 1e-12 * std::max(1.0, std::abs(adjoint.value)) * 1e2) << name;
            ASSERT_EQ(adjoint.risks.size(), bumped.risks.size()) << name;
            const auto b = table(bumped);
            std::map<MarketFactor, Real> scale;
            for (const FactorRisk &r : bumped.risks)
                scale[r.factor] = std::max(scale[r.factor], std::abs(r.derivative));
            for (const FactorRisk &r : adjoint.risks)
                EXPECT_NEAR(r.derivative, b.at({r.factor, r.name, r.time}), 1e-6 * scale[r.factor] + 1e-7)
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
