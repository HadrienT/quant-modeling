#include <gtest/gtest.h>

#include "quantModeling/risk/simm.hpp"
#include "quantModeling/risk/simm_portfolio.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <random>

// WP 38 lot 1: ISDA SIMM of a whole portfolio, version 2.9+2606. The expected
// values are worked by hand from the paragraphs cited, with the numbers of the
// public document written out. The comparison with an independent
// implementation is scripts/compare_simm_oracle.py.

namespace quantModeling
{
    using namespace simm;

    namespace
    {
        const std::string v29 = "2.9+2606";

        CrifRecord row(const std::string &product, const std::string &type, const std::string &qualifier,
                       const std::string &bucket, const std::string &label1, const std::string &label2, Real usd)
        {
            return {product, type, qualifier, bucket, label1, label2, usd, "USD", usd};
        }

        /// The margin collected, unless said otherwise.
        PortfolioMargin margin(const std::vector<CrifRecord> &rows, const std::string &currency = "USD",
                               Side side = Side::Collect)
        {
            return portfolio_margin(rows, currency, v29, side);
        }

        RiskClassMargin risk(const std::vector<CrifRecord> &rows, RiskClass r, ProductClass p,
                             const std::string &currency = "USD")
        {
            return margin(rows, currency).of(p).of(r);
        }

        std::string refusal(const std::vector<CrifRecord> &rows, const std::string &version = v29,
                            const std::string &currency = "USD")
        {
            try
            {
                portfolio_margin(rows, currency, version, Side::Collect);
            }
            catch (const InvalidInput &e)
            {
                return e.what();
            }
            return "";
        }

        // Φ⁻¹(99.5 %) and σ = RW sqrt(365/14) / Φ⁻¹(99 %) (§10b).
        constexpr Real q995 = 2.5758293035489004;
        constexpr Real q99 = 2.3263478740408408;
        const Real vol_scale = std::sqrt(365.0 / 14.0) / q99;

        /// SF of §11a for a tenor of `days`.
        Real sf(Real days)
        {
            return 0.5 * std::min(1.0, 14.0 / days);
        }

        /// A book with every risk type, below every threshold when scale = 1.
        std::vector<CrifRecord> everything(unsigned seed, Real scale)
        {
            std::mt19937_64 rng(seed);
            std::normal_distribution<Real> gauss;
            const auto pick = [&rng](const std::vector<std::string> &from)
            { return from[rng() % from.size()]; };
            const std::vector<std::string> products = {"RatesFX", "Credit", "Equity", "Commodity"};
            const std::vector<std::string> tenors = {"2w", "1m", "3m", "6m", "1y", "2y",
                                                     "3y", "5y", "10y", "15y", "20y", "30y"};
            const std::vector<std::string> credit = {"1y", "2y", "3y", "5y", "10y"};
            const std::vector<std::string> currencies = {"USD", "EUR", "JPY", "BRL", "SEK", "ZAR"};
            std::vector<CrifRecord> rows;
            for (int i = 0; i < 20; ++i)
            {
                const int id = static_cast<int>(rng() % 40);
                const std::string p = pick(products), name = "N" + std::to_string(id);
                // A name keeps its bucket and its group.
                const auto bucket = [id](int n, bool residual)
                {
                    const int b = id % (n + (residual ? 1 : 0));
                    return b == n ? std::string("Residual") : std::to_string(b + 1);
                };
                const std::string group = id % 2 == 0 ? "CMBX" : "ABX";
                const auto add = [&](const char *type, const std::string &qualifier, const std::string &b,
                                     const std::string &l1, const std::string &l2)
                { rows.push_back(row(p, type, qualifier, b, l1, l2, scale * 1000.0 * gauss(rng))); };
                add("Risk_IRCurve", pick(currencies), "", pick(tenors), pick({"OIS", "Libor3m", "Libor6m"}));
                add("Risk_IRVol", pick(currencies), "", pick(tenors), "");
                add("Risk_Inflation", pick(currencies), "", "", "");
                add("Risk_InflationVol", pick(currencies), "", pick(tenors), "");
                add("Risk_XCcyBasis", pick(currencies), "", "", "");
                add("Risk_CreditQ", name, bucket(12, true), pick(credit), pick({"USD", "EUR"}));
                add("Risk_CreditVol", name, bucket(12, true), pick(credit), pick({"USD", "EUR"}));
                add("Risk_BaseCorr", pick({"CDX IG", "CDX HY", "iTraxx Main"}), "", "", "");
                add("Risk_CreditNonQ", name, bucket(2, true), pick(credit), group);
                add("Risk_CreditVolNonQ", name, bucket(2, true), pick(credit), group);
                add("Risk_Equity", name, bucket(12, true), "", "");
                add("Risk_EquityVol", name, bucket(12, true), pick(tenors), "");
                add("Risk_Commodity", name, bucket(17, false), "", "");
                add("Risk_CommodityVol", name, bucket(17, false), pick(tenors), "");
                add("Risk_FX", pick(currencies), "", "", "");
                add("Risk_FXVol", pick({"USDJPY", "EURUSD", "USDBRL", "ZARSEK"}), "", pick(tenors), "");
            }
            return rows;
        }

        void expect_same(const PortfolioMargin &a, const PortfolioMargin &b, Real factor, Real tolerance)
        {
            const auto near = [&](Real x, Real y)
            { EXPECT_NEAR(x, factor * y, tolerance * (1.0 + std::fabs(x))); };
            for (std::size_t p = 0; p < product_classes; ++p)
            {
                for (std::size_t r = 0; r < risk_classes; ++r)
                {
                    const RiskClassMargin &x = a.product[p].risk[r], &y = b.product[p].risk[r];
                    near(x.delta, y.delta);
                    near(x.vega, y.vega);
                    near(x.curvature, y.curvature);
                    near(x.base_correlation, y.base_correlation);
                }
                near(a.product[p].simm, b.product[p].simm);
            }
            near(a.total(), b.total());
        }
    } // namespace

    // ── The parameters ──────────────────────────────────────────────────

    TEST(SimmPortfolio, ParametersAreThoseOfVersion2_9_2606)
    {
        // Read again from the pages of the PDF, away from the extraction.
        const ParameterSet &set = parameter_set(v29);
        EXPECT_EQ(set.effective_date, "2026-12-05");
        const RatesParameters &r = set.rates;
        const std::array<Real, vertices> regular = {100, 93, 83, 68, 60, 57, 54, 51, 49, 51, 54, 63},
                                         low = {21, 22, 12, 11, 15, 21, 23, 25, 26, 24, 26, 28},
                                         high = {306, 61, 56, 74, 92, 95, 96, 94, 99, 95, 97, 95};
        EXPECT_EQ(r.groups[0].risk_weight, regular);
        EXPECT_EQ(r.groups[1].risk_weight, regular);
        EXPECT_EQ(r.groups[2].risk_weight, low);
        EXPECT_EQ(r.groups[3].risk_weight, high);
        EXPECT_EQ(r.groups[3].delta_concentration_threshold, 17e6);     // §74
        EXPECT_EQ(r.groups[1].vega_concentration_threshold, 540e6);     // §81
        EXPECT_EQ(r.vega_risk_weight, 0.17);                            // §35
        EXPECT_EQ(r.historical_volatility_ratio, 0.80);                 // §34
        EXPECT_EQ(r.group_of("CNY"), CurrencyGroup::RegularLessTraded); // §33 (1)
        EXPECT_EQ(r.correlation[0][11], 0.11);
        EXPECT_EQ(r.correlation[10][11], 0.99);

        ASSERT_TRUE(set.portfolio.has_value());
        const PortfolioParameters &p = *set.portfolio;
        EXPECT_EQ(p.credit_qualifying.risk_weight[10], 345.0);                // §39
        EXPECT_EQ(p.credit_qualifying.bucket_correlation[10][7], 0.24);       // §43
        EXPECT_EQ(p.credit_qualifying.delta_concentration_threshold[6], 1e6); // §76, bucket 7
        EXPECT_EQ(p.credit_non_qualifying.risk_weight[1], 2700.0);            // §46
        EXPECT_EQ(p.equity.bucket_correlation[11][10], 0.41);                 // §60
        EXPECT_EQ(p.equity.vega_risk_weight[11], 0.73);                       // §58
        EXPECT_EQ(p.commodity.bucket_correlation[1][2], 0.94);                // §65
        EXPECT_EQ(p.commodity.vega_concentration_threshold[16], 56e6);        // §85
        EXPECT_EQ(p.fx.high_volatility.size(), 37u);                          // §67
        EXPECT_EQ(p.risk_class_correlation[0][4], 0.42);                      // §88
        for (const BucketedParameters *b : {&p.credit_qualifying, &p.credit_non_qualifying, &p.equity, &p.commodity})
        {
            const std::size_t size = b->buckets + (b->residual ? 1 : 0);
            EXPECT_EQ(b->risk_weight.size(), size);
            EXPECT_EQ(b->vega_concentration_threshold.size(), size);
            for (std::size_t i = 0; i < b->buckets; ++i)
                for (std::size_t j = 0; j < b->buckets; ++j)
                    EXPECT_EQ(b->bucket_correlation[i][j], b->bucket_correlation[j][i]);
        }
    }

    // ── One class at a time, by hand ────────────────────────────────────

    TEST(SimmPortfolio, RatesDeltaAcrossCurvesInflationBasisAndCurrencies)
    {
        // USD: 10y on two sub-curves, inflation and basis; EUR: 5y.
        const std::vector<CrifRecord> rows = {
            row("RatesFX", "Risk_IRCurve", "USD", "1", "10y", "OIS", 1000.0),
            row("RatesFX", "Risk_IRCurve", "USD", "1", "10y", "Libor3m", -500.0),
            row("RatesFX", "Risk_Inflation", "USD", "", "", "", 200.0),
            row("RatesFX", "Risk_XCcyBasis", "USD", "", "", "", 300.0),
            row("RatesFX", "Risk_IRCurve", "EUR", "", "5y", "OIS", 2000.0),
        };
        const Real a = 49.0 * 1000.0, b = -49.0 * 500.0, i = 46.0 * 200.0, x = 21.0 * 300.0; // §33
        const Real squares = a * a + b * b + i * i + x * x + 2.0 * 0.972 * a * b +
                             2.0 * 0.44 * i * (a + b) - 2.0 * 0.09 * x * (a + b + i); // §36
        const Real K = std::sqrt(squares), S = std::min(a + b + i + x, K);
        const Real eur = 51.0 * 2000.0;
        EXPECT_NEAR(risk(rows, RiskClass::InterestRate, ProductClass::RatesFx).delta,
                    std::sqrt(K * K + eur * eur + 2.0 * 0.30 * S * eur), 1e-6); // §37
    }

    TEST(SimmPortfolio, TheBasisIsNeitherConcentratedNorCounted)
    {
        // §7b: inflation counts in the concentration, the basis does not.
        const auto delta = [](const std::vector<CrifRecord> &rows)
        { return risk(rows, RiskClass::InterestRate, ProductClass::RatesFx).delta; };
        const Real big = 4.0 * 220e6;
        EXPECT_NEAR(delta({row("RatesFX", "Risk_XCcyBasis", "USD", "", "", "", big)}), 21.0 * big, 1.0);
        EXPECT_NEAR(delta({row("RatesFX", "Risk_Inflation", "USD", "", "", "", big)}), 2.0 * 46.0 * big, 1.0);
        // The factor g between currencies (§7d): CR 2 against 1.
        const Real usd = 2.0 * 49.0 * big, eur = 49.0 * 1e8;
        EXPECT_NEAR(delta({row("RatesFX", "Risk_IRCurve", "USD", "", "10y", "OIS", big),
                           row("RatesFX", "Risk_IRCurve", "EUR", "", "10y", "OIS", 1e8)}),
                    std::sqrt(usd * usd + eur * eur + 2.0 * 0.30 * 0.5 * usd * eur), 1.0);
    }

    TEST(SimmPortfolio, RatesVegaAndCurvatureWithInflation)
    {
        const std::vector<CrifRecord> rows = {
            row("RatesFX", "Risk_IRVol", "USD", "", "1y", "", 50000.0),
            row("RatesFX", "Risk_InflationVol", "USD", "", "1y", "", 10000.0),
            row("RatesFX", "Risk_InflationVol", "USD", "", "5y", "", 20000.0),
        };
        const RiskClassMargin m = risk(rows, RiskClass::InterestRate, ProductClass::RatesFx);
        const Real v = 0.17 * 50000.0, w = 0.17 * 30000.0; // one inflation factor (§10c)
        EXPECT_NEAR(m.vega, std::sqrt(v * v + w * w + 2.0 * 0.44 * v * w), 1e-8);
        const Real c = sf(365.0) * 50000.0, d = sf(365.0) * 10000.0 + sf(5.0 * 365.0) * 20000.0;
        const Real K = std::sqrt(c * c + d * d + 2.0 * 0.44 * 0.44 * c * d);
        EXPECT_NEAR(m.curvature, (c + d + (q995 * q995 - 1.0) * K) / (0.80 * 0.80), 1e-8); // §11d
    }

    TEST(SimmPortfolio, CreditQualifying)
    {
        // Issuer A in two vertices and two payment currencies, B beside it,
        // C in another bucket, D in the residual one.
        const std::vector<CrifRecord> rows = {
            row("Credit", "Risk_CreditQ", "A", "2", "5y", "USD", 100.0),
            row("Credit", "Risk_CreditQ", "A", "2", "10y", "EUR", -40.0),
            row("Credit", "Risk_CreditQ", "B", "2", "5y", "USD", 60.0),
            row("Credit", "Risk_CreditQ", "C", "9", "1y", "USD", 30.0),
            row("Credit", "Risk_CreditQ", "D", "Residual", "5y", "USD", 5.0),
            row("Credit", "Risk_CreditQ", "E", "Residual", "5y", "USD", -2.0),
        };
        const Real a = 75.0 * 100.0, a2 = -75.0 * 40.0, b = 75.0 * 60.0, c = 130.0 * 30.0;
        const Real K2 = std::sqrt(a * a + a2 * a2 + b * b + 2.0 * 0.92 * a * a2 + 2.0 * 0.45 * (a + a2) * b);
        const Real d = 345.0 * 5.0, e = -345.0 * 2.0;
        EXPECT_NEAR(risk(rows, RiskClass::CreditQualifying, ProductClass::Credit).delta,
                    std::sqrt(K2 * K2 + c * c + 2.0 * 0.39 * std::min(a + a2 + b, K2) * c) +
                        std::sqrt(d * d + e * e + 2.0 * 0.50 * d * e),
                    1e-8);

        // The concentration of an issuer sums its vertices and currencies
        // (§8b): 0.38 M on a threshold of 0.19 M; B is not concentrated, and
        // f = 1 / sqrt(2) between them (§8c).
        const std::vector<CrifRecord> big = {
            row("Credit", "Risk_CreditQ", "A", "3", "5y", "USD", 0.30e6),
            row("Credit", "Risk_CreditQ", "A", "3", "3y", "EUR", 0.08e6),
            row("Credit", "Risk_CreditQ", "B", "3", "5y", "USD", 0.10e6),
        };
        const Real cr = std::sqrt(2.0);
        const Real x = 75.0 * 0.30e6 * cr, y = 75.0 * 0.08e6 * cr, z = 75.0 * 0.10e6;
        EXPECT_NEAR(risk(big, RiskClass::CreditQualifying, ProductClass::Credit).delta,
                    std::sqrt(x * x + y * y + z * z + 2.0 * 0.92 * x * y + 2.0 * 0.45 / cr * (x + y) * z), 1e-3);

        // Vega and curvature: an expiry is a risk factor (§10a).
        const std::vector<CrifRecord> vol = {
            row("Credit", "Risk_CreditVol", "A", "2", "1y", "USD", 1000.0),
            row("Credit", "Risk_CreditVol", "A", "2", "2y", "USD", 500.0),
        };
        const RiskClassMargin m = risk(vol, RiskClass::CreditQualifying, ProductClass::Credit);
        EXPECT_NEAR(m.vega, 0.44 * std::sqrt(1000.0 * 1000.0 + 500.0 * 500.0 + 2.0 * 0.92 * 1000.0 * 500.0), 1e-9);
        const Real s = sf(365.0) * 1000.0, t = sf(730.0) * 500.0;
        EXPECT_NEAR(m.curvature, s + t + (q995 * q995 - 1.0) * std::sqrt(s * s + t * t + 2.0 * 0.92 * 0.92 * s * t),
                    1e-9);
    }

    TEST(SimmPortfolio, BaseCorrelation)
    {
        const std::vector<CrifRecord> rows = {
            row("Credit", "Risk_BaseCorr", "CDX IG", "", "", "", 100.0),
            row("Credit", "Risk_BaseCorr", "iTraxx Main", "", "", "", 50.0),
        };
        const RiskClassMargin m = risk(rows, RiskClass::CreditQualifying, ProductClass::Credit);
        EXPECT_NEAR(m.base_correlation, 9.7 * std::sqrt(100.0 * 100.0 + 50.0 * 50.0 + 2.0 * 0.12 * 100.0 * 50.0), 1e-9);
        EXPECT_EQ(m.delta, 0.0);
        EXPECT_EQ(m.total(), m.base_correlation);
    }

    TEST(SimmPortfolio, CreditNonQualifyingGroupsItsTranches)
    {
        // Two CMBX tranches, 85 % together, and an ABX one, 50 % (§48).
        const std::vector<CrifRecord> rows = {
            row("Credit", "Risk_CreditNonQ", "CMBX.AAA.6", "1", "5y", "CMBX", 100.0),
            row("Credit", "Risk_CreditNonQ", "CMBX.AA.6", "1", "5y", "CMBX", 50.0),
            row("Credit", "Risk_CreditNonQ", "ABX.AAA", "1", "5y", "ABX", 20.0),
            row("Credit", "Risk_CreditNonQ", "ABX.B", "2", "5y", "ABX", 10.0),
        };
        const Real a = 210.0 * 100.0, b = 210.0 * 50.0, c = 210.0 * 20.0, d = 2700.0 * 10.0;
        const Real K = std::sqrt(a * a + b * b + c * c + 2.0 * 0.85 * a * b + 2.0 * 0.50 * (a + b) * c);
        EXPECT_NEAR(risk(rows, RiskClass::CreditNonQualifying, ProductClass::Credit).delta,
                    std::sqrt(K * K + d * d + 2.0 * 0.78 * std::min(a + b + c, K) * d), 1e-8);
    }

    TEST(SimmPortfolio, Equity)
    {
        const std::vector<CrifRecord> rows = {
            row("Equity", "Risk_Equity", "AAPL", "8", "", "", 1000.0),
            row("Equity", "Risk_Equity", "MSFT", "8", "", "", -400.0),
            row("Equity", "Risk_Equity", "SPX", "11", "", "", 2000.0),
            row("Equity", "Risk_Equity", "X", "Residual", "", "", 10.0),
            row("Equity", "Risk_Equity", "Y", "Residual", "", "", 10.0),
        };
        const Real a = 31.0 * 1000.0, b = -31.0 * 400.0, c = 16.0 * 2000.0, d = 44.0 * 10.0;
        const Real K = std::sqrt(a * a + b * b + 2.0 * 0.30 * a * b);
        EXPECT_NEAR(risk(rows, RiskClass::Equity, ProductClass::Equity).delta,
                    std::sqrt(K * K + c * c + 2.0 * 0.33 * std::min(a + b, K) * c) + std::sqrt(2.0) * d, 1e-8);
        // Concentration per name (§8b): four times the 20 M of bucket 8.
        EXPECT_NEAR(risk({row("Equity", "Risk_Equity", "AAPL", "8", "", "", -80e6)}, RiskClass::Equity,
                         ProductClass::Equity)
                        .delta,
                    2.0 * 31.0 * 80e6, 1e-3);

        // Vega: σ from the risk weight, HVR in the vega and not in the
        // curvature (§10b, §10c, §11a); the expiries of a name net.
        const std::vector<CrifRecord> vol = {
            row("Equity", "Risk_EquityVol", "SPX", "11", "3m", "", 100.0),
            row("Equity", "Risk_EquityVol", "SPX", "11", "2w", "", -30.0),
        };
        const RiskClassMargin m = risk(vol, RiskClass::Equity, ProductClass::Equity);
        const Real sigma = 16.0 * vol_scale;
        EXPECT_NEAR(m.vega, 0.29 * 0.55 * sigma * 70.0, 1e-9);
        const Real cvr = sigma * (sf(365.0 / 4.0) * 100.0 - sf(14.0) * 30.0);
        EXPECT_LT(cvr, 0.0);
        EXPECT_NEAR(m.curvature, 0.0, 1e-9); // one negative factor: θ = -1, λ = 1

        // Volatility indexes: their own vega weight, no curvature (§58, §11b).
        const RiskClassMargin vix = risk({row("Equity", "Risk_EquityVol", "VIX", "12", "3m", "", 100.0)},
                                         RiskClass::Equity, ProductClass::Equity);
        EXPECT_NEAR(vix.vega, 0.73 * 0.55 * sigma * 100.0, 1e-9);
        EXPECT_EQ(vix.curvature, 0.0);
    }

    TEST(SimmPortfolio, Commodity)
    {
        const std::vector<CrifRecord> rows = {
            row("Commodity", "Risk_Commodity", "WTI", "2", "", "", 1000.0),
            row("Commodity", "Risk_Commodity", "Brent", "2", "", "", -800.0),
            row("Commodity", "Risk_Commodity", "Gold", "12", "", "", 500.0),
            row("Commodity", "Risk_Commodity", "Weather", "16", "", "", 100.0),
        };
        const Real a = 23.0 * 1000.0, b = -23.0 * 800.0, c = 22.0 * 500.0, d = 55.0 * 100.0;
        const Real K = std::sqrt(a * a + b * b + 2.0 * 0.96 * a * b);
        EXPECT_NEAR(risk(rows, RiskClass::Commodity, ProductClass::Commodity).delta,
                    std::sqrt(K * K + c * c + d * d + 2.0 * 0.24 * std::min(a + b, K) * c), 1e-8);
        const RiskClassMargin m = risk({row("Commodity", "Risk_CommodityVol", "WTI", "2", "1y", "", 50.0)},
                                       RiskClass::Commodity, ProductClass::Commodity);
        const Real sigma = 23.0 * vol_scale;
        EXPECT_NEAR(m.vega, 0.35 * 0.75 * sigma * 50.0, 1e-9);
        EXPECT_NEAR(m.curvature, q995 * q995 * sf(365.0) * sigma * 50.0, 1e-9);
    }

    TEST(SimmPortfolio, FxDependsOnTheCalculationCurrency)
    {
        const std::vector<CrifRecord> rows = {
            row("RatesFX", "Risk_FX", "USD", "", "", "", 5000.0),
            row("RatesFX", "Risk_FX", "EUR", "", "", "", 1000.0),
            row("RatesFX", "Risk_FX", "ZAR", "", "", "", 300.0),
        };
        const auto delta = [&rows](const std::string &currency)
        { return risk(rows, RiskClass::Fx, ProductClass::RatesFx, currency).delta; };
        // In USD, the USD row is no risk factor (§19); EUR regular, ZAR high.
        Real a = 7.2 * 1000.0, b = 11.3 * 300.0;
        EXPECT_NEAR(delta("USD"), std::sqrt(a * a + b * b + 2.0 * 0.32 * a * b), 1e-9);
        // In EUR, USD takes its place.
        a = 7.2 * 5000.0;
        EXPECT_NEAR(delta("EUR"), std::sqrt(a * a + b * b + 2.0 * 0.32 * a * b), 1e-9);
        // In ZAR, a high-volatility currency: the other column and table.
        a = 11.3 * 5000.0, b = 11.3 * 1000.0;
        EXPECT_NEAR(delta("ZAR"), std::sqrt(a * a + b * b + 2.0 * 0.79 * a * b), 1e-9);
    }

    TEST(SimmPortfolio, FxVegaIsPerPairWhateverItsOrder)
    {
        const std::vector<CrifRecord> rows = {
            row("RatesFX", "Risk_FXVol", "USDJPY", "", "1y", "", 100.0),
            row("RatesFX", "Risk_FXVol", "JPYUSD", "", "1y", "", 50.0),
            row("RatesFX", "Risk_FXVol", "USDBRL", "", "1m", "", 40.0),
        };
        const RiskClassMargin m = risk(rows, RiskClass::Fx, ProductClass::RatesFx);
        const Real sigma = 7.2 * vol_scale; // BRL is in the regular group (§67)
        const Real a = sigma * 150.0, b = sigma * 40.0;
        EXPECT_NEAR(m.vega, 0.33 * 0.66 * std::sqrt(a * a + b * b + 2.0 * 0.50 * a * b), 1e-9);
        const Real c = sf(365.0) * a, d = sf(365.0 / 12.0) * b;
        EXPECT_NEAR(m.curvature, c + d + (q995 * q995 - 1.0) * std::sqrt(c * c + d * d + 2.0 * 0.25 * c * d), 1e-9);
        // A pair of categories 1 and 2: 1,500 M (§86).
        const Real vega = 4.0 * 1500e6 / (0.66 * sigma);
        EXPECT_NEAR(risk({row("RatesFX", "Risk_FXVol", "BRLUSD", "", "1y", "", vega)}, RiskClass::Fx,
                         ProductClass::RatesFx)
                        .vega,
                    2.0 * 0.33 * 4.0 * 1500e6, 1.0);
    }

    // ── Where a correlation or a threshold applies ──────────────────────
    // One case for each fault a review planted in the aggregation and the
    // cases above let through (#817).

    TEST(SimmPortfolio, TheBasisStaysOutOfTheConcentrationOfItsCurrency)
    {
        // CR = 2 from the 10y; the basis is weighted without it (§7b).
        const Real big = 4.0 * 220e6;
        const Real a = 2.0 * 49.0 * big, x = 21.0 * big;
        EXPECT_NEAR(risk({row("RatesFX", "Risk_IRCurve", "USD", "", "10y", "OIS", big),
                          row("RatesFX", "Risk_XCcyBasis", "USD", "", "", "", big)},
                         RiskClass::InterestRate, ProductClass::RatesFx)
                        .delta,
                    std::sqrt(a * a + x * x - 2.0 * 0.09 * a * x), 1.0);
    }

    TEST(SimmPortfolio, RatesVegaConcentrationAndItsFactorBetweenCurrencies)
    {
        const Real T = 3800e6; // USD and EUR (§81)
        const auto of = [](const std::vector<CrifRecord> &rows)
        { return risk(rows, RiskClass::InterestRate, ProductClass::RatesFx); };
        // Inflation counts (§10d): 2 T and 2 T make VCR = 2.
        const Real v = 2.0 * 0.17 * 2.0 * T;
        EXPECT_NEAR(of({row("RatesFX", "Risk_IRVol", "USD", "", "1y", "", 2.0 * T),
                        row("RatesFX", "Risk_InflationVol", "USD", "", "1y", "", 2.0 * T)})
                        .vega,
                    v * std::sqrt(2.0 + 2.0 * 0.44), 1.0);
        // g = 1/2 between VCR 2 and 1 (§7d), and γ² in the curvature (§11d).
        const RiskClassMargin m = of({row("RatesFX", "Risk_IRVol", "USD", "", "1y", "", 4.0 * T),
                                      row("RatesFX", "Risk_IRVol", "EUR", "", "1y", "", T)});
        const Real usd = 2.0 * 0.17 * 4.0 * T, eur = 0.17 * T;
        EXPECT_NEAR(m.vega, std::sqrt(usd * usd + eur * eur + 2.0 * 0.30 * 0.5 * usd * eur), 1.0);
        const Real c = sf(365.0) * 4.0 * T, d = sf(365.0) * T;
        EXPECT_NEAR(m.curvature,
                    (c + d + (q995 * q995 - 1.0) * std::sqrt(c * c + d * d + 2.0 * 0.30 * 0.30 * c * d)) /
                        (0.80 * 0.80),
                    1.0);
    }

    TEST(SimmPortfolio, EquityCurvatureAcrossBucketsAndTheResidualApart)
    {
        const auto of = [](const std::vector<CrifRecord> &rows)
        { return risk(rows, RiskClass::Equity, ProductClass::Equity).curvature; };
        const Real a = sf(365.0) * 31.0 * vol_scale * 100.0, b = sf(365.0) * 16.0 * vol_scale * 200.0;
        const CrifRecord apple = row("Equity", "Risk_EquityVol", "AAPL", "8", "1y", "", 100.0);
        EXPECT_NEAR(of({apple, row("Equity", "Risk_EquityVol", "SPX", "11", "1y", "", 200.0)}),
                    a + b + (q995 * q995 - 1.0) * std::sqrt(a * a + b * b + 2.0 * 0.33 * 0.33 * a * b), 1e-7);
        // The residual bucket is charged on its own (§11d): a long there adds
        // its whole charge, a short takes nothing off.
        const Real r = sf(365.0) * 44.0 * vol_scale * 60.0;
        EXPECT_NEAR(of({apple, row("Equity", "Risk_EquityVol", "X", "Residual", "1y", "", 60.0)}),
                    q995 * q995 * (a + r), 1e-7);
        EXPECT_NEAR(of({apple, row("Equity", "Risk_EquityVol", "X", "Residual", "1y", "", -60.0)}),
                    q995 * q995 * a, 1e-7);
    }

    TEST(SimmPortfolio, ConcentrationBetweenNamesOfABucket)
    {
        // Two names of one bucket, VCR 2 and 1, measured before VRW (§10d):
        // f = 1/2 (§10e).
        const auto expected = [](Real vrw, Real rho, Real T)
        {
            const Real a = 2.0 * vrw * 4.0 * T, b = vrw * T;
            return std::sqrt(a * a + b * b + 2.0 * rho * 0.5 * a * b);
        };
        Real T = 1100e6; // §84, bucket 8
        Real unit = T / (0.55 * 31.0 * vol_scale);
        EXPECT_NEAR(risk({row("Equity", "Risk_EquityVol", "AAPL", "8", "1y", "", 4.0 * unit),
                          row("Equity", "Risk_EquityVol", "MSFT", "8", "1y", "", 0.999999999 * unit)},
                         RiskClass::Equity, ProductClass::Equity)
                        .vega,
                    expected(0.29, 0.30, T), 10.0);
        T = 2200e6; // §85, bucket 2
        unit = T / (0.75 * 23.0 * vol_scale);
        EXPECT_NEAR(risk({row("Commodity", "Risk_CommodityVol", "WTI", "2", "1y", "", 4.0 * unit),
                          row("Commodity", "Risk_CommodityVol", "Brent", "2", "1y", "", 0.999999999 * unit)},
                         RiskClass::Commodity, ProductClass::Commodity)
                        .vega,
                    expected(0.35, 0.96, T), 10.0);
    }

    TEST(SimmPortfolio, FxConcentrationByCategoryAndBetweenFactors)
    {
        const auto of = [](const std::vector<CrifRecord> &rows)
        { return risk(rows, RiskClass::Fx, ProductClass::RatesFx); };
        // EUR in category 1 (2,100 M), CNY in 2 (710 M), THB in 3 (120 M)
        // (§79, §80); all in the regular group (§67).
        const Real eur = 2100e6, cny = 710e6, thb = 120e6;
        for (const auto &[currency, T] : {std::pair{"EUR", eur}, std::pair{"CNY", cny}, std::pair{"THB", thb}})
            EXPECT_NEAR(of({row("RatesFX", "Risk_FX", currency, "", "", "", 4.0 * T)}).delta, 2.0 * 7.2 * 4.0 * T, 10.0);
        // f = 1/2 between CR 2 and 1 (§8c).
        Real a = 2.0 * 7.2 * 4.0 * eur, b = 7.2 * cny;
        EXPECT_NEAR(of({row("RatesFX", "Risk_FX", "EUR", "", "", "", 4.0 * eur),
                        row("RatesFX", "Risk_FX", "CNY", "", "", "", cny)})
                        .delta,
                    std::sqrt(a * a + b * b + 2.0 * 0.50 * 0.5 * a * b), 10.0);
        // The same for the vega: EURUSD 2,900 M, USDTHB 840 M (§86).
        const Real scale = 0.66 * 7.2 * vol_scale;
        a = 2.0 * 0.33 * 4.0 * 2900e6, b = 0.33 * 840e6;
        EXPECT_NEAR(of({row("RatesFX", "Risk_FXVol", "EURUSD", "", "1y", "", 4.0 * 2900e6 / scale),
                        row("RatesFX", "Risk_FXVol", "USDTHB", "", "1y", "", 0.999999999 * 840e6 / scale)})
                        .vega,
                    std::sqrt(a * a + b * b + 2.0 * 0.50 * 0.5 * a * b), 10.0);
    }

    // ── The whole ───────────────────────────────────────────────────────

    TEST(SimmPortfolio, ProductClassesDoNotOffsetAndRiskClassesDiversify)
    {
        // §6: ψ within a product class, a plain sum across them.
        const std::vector<CrifRecord> rows = {
            row("Equity", "Risk_Equity", "SPX", "11", "", "", 1000.0),
            row("Equity", "Risk_IRCurve", "USD", "", "10y", "OIS", 100.0),
            row("RatesFX", "Risk_IRCurve", "USD", "", "10y", "OIS", -100.0),
        };
        const PortfolioMargin m = margin(rows);
        const Real e = 16000.0, r = 4900.0;
        EXPECT_NEAR(m.of(ProductClass::Equity).simm, std::sqrt(e * e + r * r + 2.0 * 0.06 * e * r), 1e-9);
        EXPECT_NEAR(m.of(ProductClass::RatesFx).simm, r, 1e-9);
        EXPECT_NEAR(m.simm, m.of(ProductClass::Equity).simm + r, 1e-9);
        EXPECT_EQ(m.total(), m.simm);
        EXPECT_EQ(m.version, v29);
        EXPECT_EQ(m.calculation_currency, "USD");
    }

    TEST(SimmPortfolio, AdditionalMarginOfSectionL)
    {
        std::vector<CrifRecord> rows = {
            row("Equity", "Risk_Equity", "SPX", "11", "", "", 1000.0),
            row("", "Param_ProductClassMultiplier", "Equity", "", "", "", 1.5),
            row("", "Param_AddOnFixedAmount", "", "", "", "", 700.0),
            row("", "Param_AddOnNotionalFactor", "FlexiCallable", "", "", "", 5.0), // 5 %
            row("", "Notional", "FlexiCallable", "", "", "", 1000.0),
            row("", "Notional", "FlexiCallable", "", "", "", -3000.0), // absolute
        };
        const PortfolioMargin m = margin(rows);
        EXPECT_NEAR(m.simm, 16000.0, 1e-9);
        EXPECT_NEAR(m.add_on, 700.0 + 0.05 * 4000.0, 1e-9);
        EXPECT_NEAR(m.additional, m.add_on + 0.5 * 16000.0, 1e-9);
        EXPECT_NEAR(m.total(), 1.5 * 16000.0 + 900.0, 1e-9);
        // The add-ons have no sign: the same on both sides.
        EXPECT_NEAR(margin(rows, "USD", Side::Post).additional, m.additional, 1e-9);
        std::vector<CrifRecord> no_factor = rows;
        no_factor.erase(no_factor.begin() + 3);
        EXPECT_NE(refusal(no_factor).find("no Param_AddOnNotionalFactor row"), std::string::npos);
        rows.resize(4); // a factor and no notional
        EXPECT_NE(refusal(rows).find("no Notional row"), std::string::npos);
    }

    // ── Properties ──────────────────────────────────────────────────────

    TEST(SimmPortfolio, HomogeneousBelowTheThresholdsAndMoreAboveThem)
    {
        for (unsigned seed = 1; seed <= 20; ++seed)
        {
            const PortfolioMargin m = margin(everything(seed, 1.0));
            EXPECT_GT(m.total(), 0.0);
            expect_same(margin(everything(seed, 3.0)), m, 3.0, 1e-12);
            // The curvature has no concentration, the rest has: at a scale
            // where every threshold is crossed the margin grows faster.
            EXPECT_GT(margin(everything(seed, 1e7)).total(), 1.5 * 1e7 * m.total());
        }
    }

    TEST(SimmPortfolio, IndependentOfTheOrderAndOfHowRowsAreSplit)
    {
        std::mt19937_64 rng(7);
        for (unsigned seed = 1; seed <= 20; ++seed)
        {
            std::vector<CrifRecord> rows = everything(seed, 1e4); // some concentrated
            const PortfolioMargin m = margin(rows);
            std::shuffle(rows.begin(), rows.end(), rng);
            expect_same(margin(rows), m, 1.0, 1e-12);
            std::vector<CrifRecord> halves;
            for (CrifRecord r : rows)
            {
                r.amount *= 0.25;
                *r.amount_usd *= 0.25;
                halves.push_back(r);
                r.amount *= 3.0;
                *r.amount_usd *= 3.0;
                halves.push_back(r);
            }
            expect_same(margin(halves), m, 1.0, 1e-12);
        }
    }

    TEST(SimmPortfolio, OppositePositionsLeaveNothing)
    {
        std::vector<CrifRecord> rows = everything(3, 1.0);
        const std::size_t n = rows.size();
        for (std::size_t i = 0; i < n; ++i)
        {
            CrifRecord r = rows[i];
            r.amount = -r.amount;
            *r.amount_usd = -*r.amount_usd;
            rows.push_back(r);
        }
        EXPECT_NEAR(margin(rows).total(), 0.0, 1e-9);
        EXPECT_EQ(margin({}).total(), 0.0);
    }

    TEST(SimmPortfolio, TheMarginPostedIsThatOfTheOppositeBook)
    {
        const std::vector<CrifRecord> rows = everything(5, 1e4);
        std::vector<CrifRecord> opposite = rows;
        for (CrifRecord &r : opposite)
        {
            r.amount = -r.amount;
            *r.amount_usd = -*r.amount_usd;
        }
        const PortfolioMargin a = margin(rows), b = margin(rows, "USD", Side::Post);
        EXPECT_EQ(a.side, Side::Collect);
        EXPECT_EQ(b.side, Side::Post);
        // What one party posts, the other collects, on the opposite amounts.
        expect_same(b, margin(opposite), 1.0, 1e-15);
        expect_same(a, margin(opposite, "USD", Side::Post), 1.0, 1e-15);
        // The two sides differ by the curvature only.
        for (std::size_t p = 0; p < product_classes; ++p)
            for (std::size_t r = 0; r < risk_classes; ++r)
            {
                const RiskClassMargin &x = a.product[p].risk[r], &y = b.product[p].risk[r];
                EXPECT_NEAR(x.delta, y.delta, 1e-9 * (1.0 + x.delta));
                EXPECT_NEAR(x.vega, y.vega, 1e-9 * (1.0 + x.vega));
                EXPECT_NEAR(x.base_correlation, y.base_correlation, 1e-9 * (1.0 + x.base_correlation));
            }
        // The holder of an index option of one month, 100,000 USD of vega a
        // point, collects 5.92 M and posts 0.56 M: the curvature is a loss
        // its writer can cause and it cannot (§11d).
        const std::vector<CrifRecord> option = {row("Equity", "Risk_EquityVol", "SPX", "11", "1m", "", 1e5)};
        const Real sigma = 16.0 * vol_scale;
        const Real vega = 0.29 * 0.55 * sigma * 1e5, curvature = q995 * q995 * sf(365.0 / 12.0) * sigma * 1e5;
        EXPECT_NEAR(margin(option).total(), vega + curvature, 1e-6);
        EXPECT_NEAR(margin(option, "USD", Side::Post).total(), vega, 1e-6);
        EXPECT_NEAR(margin(option).total(), 5.92e6, 5e3);
        EXPECT_NEAR(margin(option, "USD", Side::Post).total(), 0.56e6, 5e3);
        EXPECT_EQ(side_named("post"), Side::Post);
        EXPECT_THROW(side_named("Call"), InvalidInput);
    }

    /// Of the aggregation: the curvature of each vertex is given here. How the
    /// per-path engine finds it from an option is the next test.
    TEST(SimmPortfolio, OneCurrencyIsAggregatedAsOnThePaths)
    {
        const std::array<const char *, vertices> tenors = {"2w", "1m", "3m", "6m", "1y", "2y",
                                                           "3y", "5y", "10y", "15y", "20y", "30y"};
        std::mt19937_64 rng(11);
        std::normal_distribution<Real> gauss;
        for (const ParameterSet &set : parameter_sets())
            for (const std::string currency : {"USD", "SEK", "JPY", "BRL"})
                for (const Real scale : {1e3, 1e8}) // below and above the thresholds
                {
                    Sensitivities s;
                    std::vector<CrifRecord> rows;
                    for (std::size_t k = 0; k < vertices; ++k)
                    {
                        const Real d = scale * gauss(rng), v = 10.0 * scale * gauss(rng);
                        s.delta[k] = d;
                        s.vega[k] = v;
                        s.curvature[k] = scaling_function(set.rates.vertex_years[k]) * v;
                        rows.push_back(row("RatesFX", "Risk_IRCurve", currency, "", tenors[k], "OIS", d));
                        rows.push_back(row("RatesFX", "Risk_IRVol", currency, "", tenors[k], "", v));
                    }
                    const Margin old = interest_rate_margin(
                        s, margin_table(set.rates.group_of(currency), set.version));
                    const PortfolioMargin m = portfolio_margin(rows, "USD", set.version, Side::Collect);
                    const RiskClassMargin &r = m.of(ProductClass::RatesFx).of(RiskClass::InterestRate);
                    EXPECT_NEAR(r.delta, old.delta, 1e-13 * old.delta);
                    EXPECT_NEAR(r.vega, old.vega, 1e-13 * old.vega);
                    EXPECT_NEAR(r.curvature, old.curvature, 1e-12 * old.total());
                    EXPECT_NEAR(m.total(), old.total(), 1e-13 * old.total());
                }
    }

    TEST(SimmPortfolio, AnOptionBetweenTwoTenorsHasTheCurvatureOfItsRows)
    {
        // The per-path engine through add_vega against the rows the same
        // options are sent as: the vega split over the standard tenors (ISDA
        // Risk Data Standards, section 2.8), SF at each tenor (§11a). Scaling
        // at the true expiry instead gave up to 22 % less (#825).
        const std::array<const char *, vertices> tenors = {"2w", "1m", "3m", "6m", "1y", "2y",
                                                           "3y", "5y", "10y", "15y", "20y", "30y"};
        struct Option
        {
            Time expiry;
            Real vega;
        };
        const auto check = [&](const std::vector<Option> &book, const std::string &version)
        {
            const auto &years = parameter_set(version).rates.vertex_years;
            Sensitivities s;
            std::vector<CrifRecord> rows;
            for (const Option &o : book)
            {
                s.add_vega(o.expiry, o.vega);
                // The split written again here, not read from the engine.
                std::size_t k = 0;
                while (k + 1 < vertices && years[k + 1] <= o.expiry)
                    ++k;
                const Real up = k + 1 == vertices || o.expiry <= years[0]
                                    ? 0.0
                                    : (o.expiry - years[k]) / (years[k + 1] - years[k]);
                rows.push_back(row("RatesFX", "Risk_IRVol", "USD", "", tenors[k], "", (1.0 - up) * o.vega));
                if (up > 0.0)
                    rows.push_back(row("RatesFX", "Risk_IRVol", "USD", "", tenors[k + 1], "", up * o.vega));
            }
            const TwoSidedMargin path = two_sided_interest_rate_margin(
                s, margin_table(CurrencyGroup::RegularWellTraded, version));
            const auto rates = [&](Side side)
            {
                return portfolio_margin(rows, "USD", version, side)
                    .of(ProductClass::RatesFx)
                    .of(RiskClass::InterestRate);
            };
            const RiskClassMargin collected = rates(Side::Collect), posted = rates(Side::Post);
            Real gross = 0.0;
            for (const Option &o : book)
                gross += std::fabs(o.vega);
            EXPECT_NEAR(path.received.vega, collected.vega, 1e-12 * gross);
            EXPECT_NEAR(path.received.curvature, collected.curvature, 1e-12 * gross);
            EXPECT_NEAR(path.posted.curvature, posted.curvature, 1e-12 * gross);
            return path.received.curvature;
        };
        std::mt19937_64 rng(825);
        std::uniform_real_distribution<Real> log_expiry(std::log(0.02), std::log(35.0));
        std::normal_distribution<Real> gauss;
        for (const ParameterSet &set : parameter_sets())
        {
            for (const Time t : set.rates.vertex_years)
                check({{t, 1e5}}, set.version);
            for (const Time t : {0.01, 45.0 / 365.0, 4.0 / 12.0, 0.75, 1.5, 2.5, 4.0, 7.0, 40.0})
                EXPECT_GT(check({{t, 1e5}}, set.version), 0.0) << t;
            for (int trial = 0; trial < 200; ++trial)
            {
                std::vector<Option> book(1 + trial % 6);
                for (Option &o : book)
                    o = {std::exp(log_expiry(rng)), 1e5 * (gauss(rng) + trial % 3 - 1.0)};
                check(book, set.version);
            }
        }
        // The amount of one option of 45 days: 2.2947 times its vega (#825,
        // a separate calculation), where the scale at 45 days gave 1.8016.
        EXPECT_NEAR(check({{45.0 / 365.0, 1.0}}, "2.8+2512"), 2.2947, 5e-5);
    }

    // ── An independent implementation ───────────────────────────────────

    TEST(SimmPortfolio, TheFiguresOfAnIndependentImplementation)
    {
        // Synthetic portfolios, each margin computed on both sides by a
        // program written from the public document alone (WP 38, section 6).
        // Written by scripts/compare_simm_oracle.py --fixture, which compares
        // thousands more.
        const auto read = [](const std::string &name)
        {
            std::ifstream in(std::string(QM_TEST_DATA_DIR) + "/simm_oracle/" + name);
            std::vector<std::vector<std::string>> lines;
            for (std::string line; std::getline(in, line);)
            {
                std::vector<std::string> cells(1);
                for (const char c : line)
                    if (c == ',')
                        cells.emplace_back();
                    else
                        cells.back() += c;
                lines.push_back(cells);
            }
            if (!lines.empty())
                lines.erase(lines.begin()); // the header
            return lines;
        };
        struct Portfolio
        {
            std::string currency;
            std::vector<CrifRecord> rows;
        };
        std::map<std::string, Portfolio> portfolios;
        for (const auto &x : read("sensitivities.csv"))
        {
            ASSERT_EQ(x.size(), 9u);
            Portfolio &p = portfolios[x[0]];
            p.currency = x[1];
            p.rows.push_back(row(x[2], x[3], x[4], x[5], x[6], x[7], std::stod(x[8])));
        }
        std::map<std::array<std::string, 5>, Real> expected; // the others are zero
        for (const auto &x : read("margins.csv"))
        {
            ASSERT_EQ(x.size(), 6u);
            expected[{x[0], x[1], x[2], x[3], x[4]}] = std::stod(x[5]);
        }
        EXPECT_GE(portfolios.size(), 100u);

        std::size_t found = 0;
        for (const auto &[id, p] : portfolios)
            for (const Side side : {Side::Collect, Side::Post})
            {
                const PortfolioMargin m = margin(p.rows, p.currency, side);
                const auto same = [&](const std::string &product, const std::string &risk_class,
                                      const std::string &type, Real value)
                {
                    const auto at = expected.find({id, name_of(side), product, risk_class, type});
                    const Real other = at == expected.end() ? 0.0 : at->second;
                    found += at != expected.end();
                    EXPECT_NEAR(value, other, 1e-9 * std::max(1.0, std::fabs(other)))
                        << id << " " << name_of(side) << " " << product << " " << risk_class << " " << type;
                };
                for (std::size_t i = 0; i < product_classes; ++i)
                {
                    const auto product = static_cast<ProductClass>(i);
                    for (std::size_t r = 0; r < risk_classes; ++r)
                    {
                        const std::string name = name_of(static_cast<RiskClass>(r));
                        const RiskClassMargin &x = m.product[i].risk[r];
                        same(name_of(product), name, "delta", x.delta);
                        same(name_of(product), name, "vega", x.vega);
                        same(name_of(product), name, "curvature", x.curvature);
                        same(name_of(product), name, "base_correlation", x.base_correlation);
                    }
                    same(name_of(product), "", "simm", m.product[i].simm);
                }
                same("", "", "simm", m.simm);
                same("", "", "total", m.total());
            }
        // Every figure of the file has been met.
        EXPECT_EQ(found, expected.size());
    }

    // ── What is refused ─────────────────────────────────────────────────

    TEST(SimmPortfolio, RefusesWhatTheMethodologyDoesNotDescribe)
    {
        const auto refused = [](const CrifRecord &r, const std::string &why)
        {
            const std::string message = refusal({row("RatesFX", "Risk_FX", "EUR", "", "", "", 1.0), r});
            EXPECT_NE(message.find(why), std::string::npos) << message;
            EXPECT_NE(message.find("row 2"), std::string::npos) << message;
        };
        refused(row("Bonds", "Risk_FX", "EUR", "", "", "", 1.0), "unknown product class 'Bonds'");
        refused(row("", "Risk_FX", "EUR", "", "", "", 1.0), "unknown product class ''");
        refused(row("RatesFX", "Risk_Vol", "EUR", "", "", "", 1.0), "unknown risk type 'Risk_Vol'");
        refused(row("RatesFX", "Risk_IRCurve", "USD", "", "7y", "OIS", 1.0), "unknown tenor '7y'");
        refused(row("RatesFX", "Risk_IRCurve", "USD", "", "", "OIS", 1.0), "unknown tenor ''");
        refused(row("RatesFX", "Risk_IRCurve", "USD", "", "5y", "SOFR", 1.0), "unknown sub-curve 'SOFR'");
        refused(row("RatesFX", "Risk_IRCurve", "EUR", "", "5y", "Prime", 1.0), "for USD only");
        refused(row("RatesFX", "Risk_IRCurve", "USD", "3", "5y", "OIS", 1.0), "bucket '3' is not that of USD");
        refused(row("RatesFX", "Risk_IRVol", "Usd", "", "5y", "", 1.0), "must be an ISO currency");
        refused(row("Credit", "Risk_CreditQ", "A", "13", "5y", "USD", 1.0), "unknown bucket '13'");
        refused(row("Credit", "Risk_CreditQ", "A", "2", "6m", "USD", 1.0), "unknown tenor '6m'");
        refused(row("Credit", "Risk_CreditQ", "A", "2", "5y", "dollars", 1.0), "payment currency");
        refused(row("Credit", "Risk_CreditNonQ", "A", "3", "5y", "CMBX", 1.0), "unknown bucket '3'");
        refused(row("Credit", "Risk_CreditNonQ", "A", "1", "5y", "", 1.0), "group name of the tranche");
        // Three capitals are not a currency: any of these would have had the
        // high-volatility risk weights.
        for (const std::string code : {"UDS", "XXX", "GBX", "D C", "XAU"})
            refused(row("RatesFX", "Risk_IRCurve", code, "", "10y", "OIS", 1.0), "must be an ISO currency");
        refused(row("RatesFX", "Risk_FXVol", "USDXYZ", "", "1y", "", 1.0), "pair of currencies");
        refused(row("Equity", "Notional", "FlexiCallable", "", "", "", 1.0), "has no product class, not 'Equity'");
        refused(row("Bonds", "Param_AddOnFixedAmount", "", "", "", "", 1.0), "has no product class, not 'Bonds'");
        refused(row("Equity", "Risk_Equity", "", "3", "", "", 1.0), "the qualifier is empty");
        refused(row("Equity", "Risk_Equity", "A", "", "", "", 1.0), "unknown bucket ''");
        refused(row("Equity", "Risk_Equity", "A", "3", "5y", "", 1.0), "has no Label1");
        refused(row("Commodity", "Risk_Commodity", "A", "Residual", "", "", 1.0), "unknown bucket 'Residual'");
        refused(row("RatesFX", "Risk_FXVol", "USDUSD", "", "1y", "", 1.0), "pair of currencies");
        refused(row("RatesFX", "Risk_FX", "EUR", "1", "", "", 1.0), "has no bucket");
        refused(row("", "Param_ProductClassMultiplier", "Equity", "", "", "", 0.9), "below 1");
        refused(row("", "Param_AddOnFixedAmount", "", "", "", "", -1.0), "negative");
        refused(row("RatesFX", "Risk_FX", "EUR", "", "", "", std::numeric_limits<Real>::quiet_NaN()), "not finite");

        // Two amounts that are not one.
        CrifRecord two = row("RatesFX", "Risk_FX", "EUR", "", "", "", -5000.0);
        two.amount_usd = 1000.0;
        refused(two, "should be the same");
        two.amount_currency = "EUR";
        refused(two, "opposite signs");
        two.amount_currency = "EUX";
        refused(two, "unknown currency of the amount 'EUX'");
        two = row("", "Param_ProductClassMultiplier", "Equity", "", "", "", 1.5);
        two.amount_usd = 1.2;
        refused(two, "should be the same");

        CrifRecord euros = row("RatesFX", "Risk_FX", "EUR", "", "", "", 1.0);
        euros.amount_currency = "EUR";
        euros.amount_usd.reset();
        refused(euros, "needs its value in USD");
        // In dollars, the amount is its own value.
        euros.amount_currency = "USD";
        EXPECT_NEAR(margin({euros}).total(), 7.2, 1e-12);
        EXPECT_NE(refusal({}, v29, "dollar").find("ISO code"), std::string::npos);
        EXPECT_NE(refusal({}, v29, "XYZ").find("ISO code"), std::string::npos);
        EXPECT_NE(refusal({}, "2.7").find("unknown version '2.7' (2.8+2512, 2.9+2606)"), std::string::npos);
    }

    TEST(SimmPortfolio, ANameHasOneBucketAndATrancheOneGroup)
    {
        // +1 and -1 of one name in two buckets would leave a margin.
        const auto refused = [](const CrifRecord &a, const CrifRecord &b, const std::string &why)
        {
            const std::string message = refusal({a, b});
            EXPECT_NE(message.find(why), std::string::npos) << message;
            EXPECT_NE(message.find("row 2"), std::string::npos) << message;
        };
        refused(row("Equity", "Risk_Equity", "AAPL", "8", "", "", 1.0),
                row("Equity", "Risk_EquityVol", "AAPL", "7", "1y", "", 1.0), "in bucket '7' here and '8'");
        refused(row("Credit", "Risk_CreditQ", "A", "2", "5y", "USD", 1.0),
                row("Equity", "Risk_CreditVol", "A", "Residual", "5y", "USD", 1.0), "in bucket 'Residual' here and '2'");
        refused(row("Credit", "Risk_CreditNonQ", "T", "1", "5y", "CMBX", 1.0),
                row("Credit", "Risk_CreditVolNonQ", "T", "1", "5y", "ABX", 1.0), "in group 'ABX' here and 'CMBX'");
        refused(row("Commodity", "Risk_Commodity", "WTI", "2", "", "", 1.0),
                row("Commodity", "Risk_CommodityVol", "WTI", "3", "1y", "", 1.0), "in bucket '3' here and '2'");
        // The classes have their own names: a share and its issuer.
        EXPECT_EQ(refusal({row("Equity", "Risk_Equity", "AAPL", "8", "", "", 1.0),
                           row("Equity", "Risk_CreditQ", "AAPL", "5", "5y", "USD", 1.0),
                           row("Equity", "Risk_CreditNonQ", "AAPL", "1", "5y", "ABX", 1.0)}),
                  "");
    }

    TEST(SimmPortfolio, AVersionTranscribedForRatesRefusesTheRest)
    {
        const std::string v28 = "2.8+2512";
        const CrifRecord usd = row("RatesFX", "Risk_IRCurve", "USD", "", "10y", "OIS", 100.0);
        EXPECT_NEAR(portfolio_margin({usd}, "USD", v28, Side::Collect).total(), 6000.0, 1e-9);
        EXPECT_NE(refusal({usd, row("RatesFX", "Risk_FX", "EUR", "", "", "", 1.0)}, v28).find("not covered"),
                  std::string::npos);
        EXPECT_NE(refusal({usd, row("RatesFX", "Risk_IRCurve", "EUR", "", "10y", "OIS", 1.0)}, v28)
                      .find("one currency and one sub-curve"),
                  std::string::npos);
        EXPECT_NE(refusal({usd, row("RatesFX", "Risk_IRCurve", "USD", "", "10y", "Libor3m", 1.0)}, v28)
                      .find("one currency and one sub-curve"),
                  std::string::npos);
    }

} // namespace quantModeling
