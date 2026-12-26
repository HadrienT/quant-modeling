#include <gtest/gtest.h>

#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <set>

// The sensitivities-based method of the FRTB standardised approach (Basel
// MAR21; CRR and UK Art. 325d to 325ay; US §§ .206 to .209; blueprint/wp/37-frtb-sa.md). The figures are
// worked by hand from the text, paragraph by paragraph; the examples of the
// footnotes and of the FAQs are checked as printed. A second implementation and
// the EBA's published results are compared in api/tests/test_frtb_*.py.

namespace quantModeling
{
    namespace
    {
        using namespace frtb;

        const RuleSet &basel = basel_mar21();
        const RuleSet &eu = eu_crr();
        const RuleSet &uk = uk_pra_2027();
        const RuleSet &us = us_final_2028();

        Sensitivity yield(const std::string &ccy, Time tenor, Real amount, const std::string &curve = "OIS")
        {
            return {RiskClass::Girr, Measure::Delta, ccy, Factor::Yield, curve, tenor, 0.0, "", false, amount};
        }
        Sensitivity flat_rate(const std::string &ccy, Factor f, const std::string &name, Real amount)
        {
            return {RiskClass::Girr, Measure::Delta, ccy, f, name, 0.0, 0.0, "", false, amount};
        }
        Sensitivity credit(const std::string &bucket, const std::string &issuer, Factor f, Time tenor, Real amount,
                           bool best = false)
        {
            return {RiskClass::CsrNonSecuritisation, Measure::Delta, bucket, f, issuer, tenor, 0.0, "", best, amount};
        }
        Sensitivity equity(const std::string &bucket, const std::string &issuer, Real amount,
                           Factor f = Factor::Spot)
        {
            return {RiskClass::Equity, Measure::Delta, bucket, f, issuer, 0.0, 0.0, "", false, amount};
        }
        Sensitivity commodity(const std::string &bucket, const std::string &what, Time tenor,
                              const std::string &location, Real amount)
        {
            return {RiskClass::Commodity, Measure::Delta, bucket, Factor::None, what, tenor, 0.0, location, false,
                    amount};
        }
        Sensitivity fx(const std::string &ccy, Real amount)
        {
            return {RiskClass::Fx, Measure::Delta, ccy, Factor::None, "", 0.0, 0.0, "", false, amount};
        }
        Sensitivity vega(RiskClass c, const std::string &bucket, const std::string &name, Time maturity, Real amount)
        {
            return {c, Measure::Vega, bucket, Factor::None, name, maturity, 0.0, "", false, amount};
        }
        Sensitivity rate_vega(const std::string &ccy, Factor f, Time maturity, Time residual, Real amount,
                              const std::string &name = "USD")
        {
            return {RiskClass::Girr, Measure::Vega, ccy, f, f == Factor::Yield ? "" : name, maturity, residual, "", false, amount};
        }

        Real delta(const RuleSet &r, const std::vector<Sensitivity> &s, RiskClass c, Scenario x = Scenario::Medium)
        {
            return capital(r, "EUR", s, {}).of(x).of(c).delta.value;
        }
        Real vega_charge(const RuleSet &r, const std::vector<Sensitivity> &s, RiskClass c,
                         Scenario x = Scenario::Medium)
        {
            return capital(r, "EUR", s, {}).of(x).of(c).vega.value;
        }
        Charge curvature(const RuleSet &r, const std::vector<CurvatureExposure> &x, RiskClass c,
                         Scenario s = Scenario::Medium)
        {
            return capital(r, "EUR", {}, x).of(s).of(c).curvature;
        }

        /// Two weighted sensitivities of one bucket.
        Real pair(Real a, Real b, Real rho)
        {
            return std::sqrt(a * a + b * b + 2.0 * rho * a * b);
        }

        struct Book
        {
            std::vector<Sensitivity> linear;
            std::vector<CurvatureExposure> bent;
        };

        /// A random portfolio over the five classes, delta, vega and curvature.
        Book random_book(const RuleSet &r, unsigned seed)
        {
            std::mt19937 g(seed);
            std::normal_distribution<Real> n(0.0, 1e4);
            const auto pick = [&](const auto &v)
            { return v[g() % v.size()]; };
            const std::vector<std::string> ccys{"USD", "GBP", "PLN", "JPY"}, names{"A", "B", "C"};
            const std::vector<Factor> rate{Factor::Yield, Factor::Inflation, Factor::Basis};
            Book b;
            for (int i = 0; i < 12; ++i)
            {
                const Factor f = pick(rate);
                b.linear.push_back(f == Factor::Yield ? yield(pick(ccys), pick(r.girr.tenors), n(g), pick(names))
                                                      : flat_rate(pick(ccys), f, i % 2 ? "USD" : "EUR", n(g)));
                b.linear.push_back(credit(pick(r.csr.buckets).id, pick(names), i % 2 ? Factor::Bond : Factor::Cds,
                                          pick(r.csr.tenors), n(g)));
                b.linear.push_back(
                    equity(pick(r.equity.buckets).id, pick(names), n(g), i % 3 ? Factor::Spot : Factor::Repo));
                b.linear.push_back(commodity(pick(r.commodity.buckets).id, pick(names), pick(r.commodity.tenors),
                                             pick(names), n(g)));
                b.linear.push_back(fx(pick(ccys), n(g)));
                b.linear.push_back(rate_vega(pick(ccys), f, pick(r.vega.tenors),
                                             f == Factor::Yield ? pick(r.vega.tenors) : 0.0, n(g)));
                b.linear.push_back(
                    vega(RiskClass::Equity, pick(r.equity.buckets).id, pick(names), pick(r.vega.tenors), n(g)));
                b.linear.push_back(vega(RiskClass::Fx, pick(ccys) + "_EUR", "", pick(r.vega.tenors), n(g)));
                b.bent.push_back({RiskClass::Girr, pick(ccys), "", n(g), n(g)});
                b.bent.push_back({RiskClass::CsrNonSecuritisation, pick(r.csr.buckets).id, pick(names), n(g), n(g)});
                b.bent.push_back({RiskClass::Equity, pick(r.equity.buckets).id, pick(names), n(g), n(g)});
                b.bent.push_back({RiskClass::Fx, pick(ccys), "", n(g), n(g), i % 2 == 0});
            }
            return b;
        }
    } // namespace

    // ---- the parameters, against the printed tables ----

    TEST(FrtbRules, GirrTenorCorrelationsAreTable2)
    {
        // MAR21.46, Table 2, upper triangle row by row, in percent.
        const std::vector<std::vector<Real>> table{
            {97.0, 91.4, 81.1, 71.9, 56.6, 40.0, 40.0, 40.0, 40.0},
            {97.0, 91.4, 86.1, 76.3, 56.6, 41.9, 40.0, 40.0},
            {97.0, 94.2, 88.7, 76.3, 65.7, 56.6, 41.9},
            {98.5, 95.6, 88.7, 82.3, 76.3, 65.7},
            {98.0, 93.2, 88.7, 84.4, 76.3},
            {97.0, 94.2, 91.4, 86.1},
            {98.5, 97.0, 94.2},
            {99.0, 97.0},
            {98.5}};
        const auto &t = basel.girr.tenors;
        ASSERT_EQ(t.size(), 10u);
        for (std::size_t i = 0; i < table.size(); ++i)
            for (std::size_t j = 0; j < table[i].size(); ++j)
            {
                const Sensitivity a = yield("EUR", t[i], 1.0), b = yield("EUR", t[i + 1 + j], 1.0);
                EXPECT_NEAR(delta_correlation(basel, a, b), table[i][j] / 100.0, 1e-15) << t[i] << " " << t[i + 1 + j];
                EXPECT_NEAR(delta_correlation(us, a, b), table[i][j] / 100.0, 1e-15); // § .209(b)(1)(v)(B), Table 2
                // The CRR prescribes the formula, not its rounding (Art. 325af(2)),
                // and so does the UK.
                EXPECT_NEAR(delta_correlation(eu, a, b), table[i][j] / 100.0, 0.5e-3 + 1e-12);
                EXPECT_EQ(delta_correlation(uk, a, b), delta_correlation(eu, a, b));
            }
    }

    TEST(FrtbRules, EveryCorrelationIsSymmetricAndAtMostOne)
    {
        for (const RuleSet *r : {&basel, &eu, &eu_crr_relief_2026(), &uk, &us})
        {
            const auto check = [&](RiskClass c, const auto &buckets)
            {
                for (const auto &x : buckets)
                    for (const auto &y : buckets)
                    {
                        const Real g = cross_bucket_correlation(*r, c, x.id, y.id);
                        EXPECT_EQ(g, cross_bucket_correlation(*r, c, y.id, x.id));
                        EXPECT_GE(g, 0.0);
                        EXPECT_LE(g, 1.0);
                    }
            };
            check(RiskClass::CsrNonSecuritisation, r->csr.buckets);
            check(RiskClass::Equity, r->equity.buckets);
            check(RiskClass::Commodity, r->commodity.buckets);
        }
    }

    TEST(FrtbRules, CreditCrossBucketCorrelations)
    {
        const auto g = [](const RuleSet &r, const char *b, const char *c)
        { return cross_bucket_correlation(r, RiskClass::CsrNonSecuritisation, b, c); };
        // MAR21.57, Table 5, times 50 % between an IG and an HY sector bucket.
        EXPECT_DOUBLE_EQ(g(basel, "1", "2"), 0.75);
        EXPECT_DOUBLE_EQ(g(basel, "1", "9"), 0.50); // one sector, two qualities
        EXPECT_DOUBLE_EQ(g(basel, "1", "10"), 0.50 * 0.75);
        EXPECT_DOUBLE_EQ(g(basel, "3", "16"), 0.0);
        EXPECT_DOUBLE_EQ(g(basel, "11", "17"), 0.45); // no rating factor with an index
        EXPECT_DOUBLE_EQ(g(basel, "17", "18"), 0.75);
        // Art. 325aj, which numbers the buckets otherwise and extends the
        // rating factor to the index buckets, points (c) and (d).
        EXPECT_DOUBLE_EQ(g(eu, "1", "2"), 1.0); // both sovereigns
        EXPECT_DOUBLE_EQ(g(eu, "2", "11"), 0.50);
        EXPECT_DOUBLE_EQ(g(eu, "13", "19"), 0.50 * 0.45);
        EXPECT_DOUBLE_EQ(g(eu, "13", "20"), 0.45);
        EXPECT_DOUBLE_EQ(g(eu, "19", "20"), 0.50 * 0.75);
    }

    TEST(FrtbRules, LiquidCurrenciesAreDividedByTheSquareRootOfTwo)
    {
        const Real root2 = std::sqrt(2.0);
        EXPECT_DOUBLE_EQ(delta(basel, {yield("USD", 5.0, 1e6)}, RiskClass::Girr), 11000.0 / root2); // MAR21.44
        EXPECT_DOUBLE_EQ(delta(basel, {yield("PLN", 5.0, 1e6)}, RiskClass::Girr), 11000.0);
        // The reporting currency too, whatever it is.
        EXPECT_DOUBLE_EQ(capital(basel, "PLN", {yield("PLN", 5.0, 1e6)}, {}).requirement, 11000.0 / root2);
        EXPECT_DOUBLE_EQ(delta(basel, {fx("USD", 1e6)}, RiskClass::Fx), 150000.0 / root2); // MAR21.88
        EXPECT_DOUBLE_EQ(delta(basel, {fx("PLN", 1e6)}, RiskClass::Fx), 150000.0);
        // CHF is liquid for FX and not for interest rates.
        EXPECT_DOUBLE_EQ(delta(basel, {yield("CHF", 5.0, 1e6)}, RiskClass::Girr), 11000.0);
        EXPECT_DOUBLE_EQ(delta(basel, {fx("CHF", 1e6)}, RiskClass::Fx), 150000.0 / root2);
    }

    TEST(FrtbRules, EveryLiquidCurrency)
    {
        // MAR21.44: the seven of the interest rates. MAR21.88: the twenty of
        // foreign exchange, against each other, and no other currency.
        const Real root2 = std::sqrt(2.0);
        const std::set<std::string> rates{"EUR", "USD", "GBP", "AUD", "JPY", "SEK", "CAD"},
            exchange{"USD", "EUR", "JPY", "GBP", "AUD", "CAD", "CHF", "MXN", "CNY", "NZD",
                     "RUB", "HKD", "SGD", "TRY", "KRW", "SEK", "ZAR", "INR", "NOK", "BRL"};
        std::set<std::string> all = exchange;
        all.insert({"PLN", "CZK", "HUF", "ILS", "THB"});
        for (const RuleSet *r : {&basel, &eu})
            for (const std::string &c : all)
            {
                // Seen from a currency that is liquid in neither list.
                const Real rate = capital(*r, "HUF", {yield(c, 5.0, 1e6)}, {}).requirement;
                EXPECT_NEAR(rate, rates.contains(c) || c == "HUF" ? 11000.0 / root2 : 11000.0, 1e-9) << r->name << c;
                if (c != "HUF")
                {
                    EXPECT_NEAR(capital(*r, "HUF", {fx(c, 1e6)}, {}).requirement, 150000.0, 1e-9) << r->name << c;
                }
                if (c != "USD")
                {
                    EXPECT_NEAR(capital(*r, "USD", {fx(c, 1e6)}, {}).requirement,
                                exchange.contains(c) ? 150000.0 / root2 : 150000.0, 1e-9)
                        << r->name << c;
                }
            }
    }

    TEST(FrtbRules, ExchangeRateMechanismOfTheUnion)
    {
        const Real root2 = std::sqrt(2.0);
        EXPECT_DOUBLE_EQ(delta(eu, {fx("DKK", 1e6)}, RiskClass::Fx), 22500.0); // Art. 325av(3), the band
        EXPECT_DOUBLE_EQ(delta(basel, {fx("DKK", 1e6)}, RiskClass::Fx), 150000.0);
        // Against another currency than the euro, Annex II of 2022/2058.
        EXPECT_DOUBLE_EQ(capital(eu, "USD", {fx("DKK", 1e6)}, {}).requirement, 150000.0 / root2);
        EXPECT_DOUBLE_EQ(delta(eu, {yield("DKK", 5.0, 1e6)}, RiskClass::Girr), 11000.0 / root2); // 325bd(5a)
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(eu, RiskClass::Girr, "EUR", "DKK"), 0.80);     // 325ag(2)
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(eu, RiskClass::Girr, "USD", "DKK"), 0.50);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(basel, RiskClass::Girr, "EUR", "DKK"), 0.50);
        // The standard band: a third of the weight, and the ordinary 50 %.
        RuleSet earlier = eu;
        earlier.erm2.bands["BGN"] = 0.15;
        EXPECT_DOUBLE_EQ(delta(earlier, {fx("BGN", 1e6)}, RiskClass::Fx), 50000.0);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(earlier, RiskClass::Girr, "EUR", "BGN"), 0.50);
    }

    TEST(FrtbRules, CoveredBondsOfTheBestQuality)
    {
        const auto k = [](const RuleSet &r, const char *bucket, bool best)
        { return delta(r, {credit(bucket, "X", Factor::Bond, 5.0, 1e6, best)}, RiskClass::CsrNonSecuritisation); };
        EXPECT_DOUBLE_EQ(k(basel, "8", false), 25000.0); // MAR21.53, footnote 17
        EXPECT_DOUBLE_EQ(k(basel, "8", true), 15000.0);
        EXPECT_DOUBLE_EQ(k(eu, "10", false), 25000.0); // Art. 325ah(1), Table 4
        EXPECT_DOUBLE_EQ(k(eu, "10", true), 15000.0);
        EXPECT_DOUBLE_EQ(k(eu, "9", true), 10000.0);
    }

    // PRA2026/1, Art. 325ah(1), 325as and 325at(3); US § .209(b)(2)(ii),
    // (b)(5)(ii) and (b)(6)(ii), (iii)(A)(1): the printed tables, on one
    // position and on two names.
    TEST(FrtbRules, TablesOfTheUnitedKingdomAndOfTheUnitedStates)
    {
        struct Row
        {
            const char *bucket;
            Real weight, names; ///< In percent; -1: the absolute values add up.
        };
        const auto check = [](const RuleSet &r, RiskClass c, const std::vector<Row> &rows, auto position)
        {
            for (const Row &row : rows)
            {
                const Real w = row.weight / 100.0, rho = row.names < 0.0 ? 1.0 : row.names / 100.0;
                EXPECT_NEAR(delta(r, {position(row.bucket, "X")}, c), w, 1e-15) << r.name << row.bucket;
                EXPECT_NEAR(delta(r, {position(row.bucket, "X"), position(row.bucket, "Y")}, c), pair(w, w, rho), 1e-15)
                    << r.name << row.bucket;
            }
        };
        const auto bond = [](const std::string &b, const std::string &n)
        { return credit(b, n, Factor::Bond, 5.0, 1.0); };
        const std::vector<Row> uk_credit{{"1", 0.5, 35}, {"2", 1, 35}, {"3", 5, 35}, {"4", 3, 35}, {"5", 3, 35}, {"6", 2, 35}, {"7", 1.5, 35}, {"8", 2.5, 35}, {"9", 2, 35}, {"10", 4, 35}, {"11", 12, 35}, {"12", 7, 35}, {"13", 8.5, 35}, {"14", 5.5, 35}, {"15", 5, 35}, {"16", 12, -1}, {"17", 1.5, 80}, {"18", 5, 80}};
        const std::vector<Row> us_credit{{"1", 0.5, 35}, {"2", 1, 35}, {"3", 5, 35}, {"4", 3, 35}, {"5", 3, 35}, {"6", 2, 35}, {"7", 1.5, 35}, {"8", 1.5, 35}, {"9", 3, 35}, {"10", 4, 35}, {"11", 12, 35}, {"12", 7, 35}, {"13", 8.5, 35}, {"14", 5.5, 35}, {"15", 5, 35}, {"16", 2.5, 35}, {"17", 7, 35}, {"18", 12, -1}, {"19", 1.5, 80}, {"20", 5, 80}};
        check(uk, RiskClass::CsrNonSecuritisation, uk_credit, bond);
        check(us, RiskClass::CsrNonSecuritisation, us_credit, bond);
        EXPECT_EQ(uk.csr.buckets.size(), uk_credit.size());
        EXPECT_EQ(us.csr.buckets.size(), us_credit.size());

        const std::vector<Row> shares{{"1", 55, 15}, {"2", 60, 15}, {"3", 45, 15}, {"4", 55, 15}, {"5", 30, 25}, {"6", 35, 25}, {"7", 40, 25}, {"8", 50, 25}, {"9", 70, 7.5}, {"10", 50, 12.5}, {"11", 70, -1}, {"12", 15, 80}, {"13", 25, 80}};
        for (const RuleSet *r : {&uk, &us})
        {
            check(*r, RiskClass::Equity, shares, [](const std::string &b, const std::string &n)
                  { return equity(b, n, 1.0); });
            EXPECT_EQ(r->equity.buckets.size(), shares.size());
        }

        const auto good = [](const std::string &b, const std::string &n)
        { return commodity(b, n, 1.0, "", 1.0); };
        const std::vector<Row> uk_goods{{"1", 30, 55}, {"2", 35, 95}, {"3a", 60, 40}, {"3b", 60, 40}, {"4", 80, 80}, {"5", 40, 60}, {"6", 45, 65}, {"7", 20, 55}, {"8", 35, 45}, {"9", 25, 15}, {"10", 35, 40}, {"11", 50, 15}};
        const std::vector<Row> us_goods{{"1", 30, 55}, {"2", 35, 95}, {"3", 60, 40}, {"4", 80, 80}, {"5", 40, 60}, {"6", 45, 65}, {"7", 20, 55}, {"8", 35, 45}, {"9", 25, 15}, {"10", 35, 40}, {"11", 50, 15}, {"12", 30, 50}};
        check(uk, RiskClass::Commodity, uk_goods, good);
        check(us, RiskClass::Commodity, us_goods, good);
        EXPECT_EQ(uk.commodity.buckets.size(), uk_goods.size());
        EXPECT_EQ(us.commodity.buckets.size(), us_goods.size());
        EXPECT_THROW(delta(uk, {good("3", "X")}, RiskClass::Commodity), InvalidInput);
        // Two maturities, 99 %: UK Art. 325at(2) and (2A), US § .209(b)(6)(iii)(A)(2).
        for (const RuleSet *r : {&uk, &us})
            for (const CommodityBucket &b : r->commodity.buckets)
                EXPECT_DOUBLE_EQ(delta_correlation(*r, commodity(b.id, "X", 1.0, "", 1.0), commodity(b.id, "X", 2.0, "", 1.0)), 0.99)
                    << r->name << b.id;
        // UK Art. 325au, US § .209(b)(6)(iv).
        EXPECT_EQ(cross_bucket_correlation(uk, RiskClass::Commodity, "3a", "3b"), 0.20);
        EXPECT_EQ(cross_bucket_correlation(us, RiskClass::Commodity, "12", "1"), 0.20);
        EXPECT_EQ(cross_bucket_correlation(us, RiskClass::Commodity, "12", "11"), 0.0);
    }

    TEST(FrtbRules, CreditCorrelationsOfTheUnitedKingdomAndOfTheUnitedStates)
    {
        const auto g = [](const RuleSet &r, const char *b, const char *c)
        { return cross_bucket_correlation(r, RiskClass::CsrNonSecuritisation, b, c); };
        // UK Art. 325aj: the rating factor is not limited to buckets 1 to 15.
        EXPECT_DOUBLE_EQ(g(uk, "1", "9"), 0.50);
        EXPECT_DOUBLE_EQ(g(uk, "3", "17"), 0.45);
        EXPECT_DOUBLE_EQ(g(uk, "11", "17"), 0.50 * 0.45);
        EXPECT_DOUBLE_EQ(g(uk, "11", "18"), 0.45);
        EXPECT_DOUBLE_EQ(g(uk, "17", "18"), 0.50 * 0.75);
        // US § .209(b)(2)(iv): buckets 1 to 17, and one category for speculative
        // and sub-speculative grade.
        EXPECT_DOUBLE_EQ(g(us, "1", "9"), 0.50);
        EXPECT_DOUBLE_EQ(g(us, "9", "17"), 1.0);
        EXPECT_DOUBLE_EQ(g(us, "1", "17"), 0.50);
        EXPECT_DOUBLE_EQ(g(us, "8", "16"), 0.50);
        EXPECT_DOUBLE_EQ(g(us, "2", "17"), 0.50 * 0.75);
        EXPECT_DOUBLE_EQ(g(us, "11", "19"), 0.45);
        EXPECT_DOUBLE_EQ(g(us, "19", "20"), 0.75);
        EXPECT_DOUBLE_EQ(g(us, "3", "18"), 0.0);
        // The best covered bonds: UK bucket 8; one weight in the US.
        const auto k = [](const RuleSet &r, bool best)
        { return delta(r, {credit("8", "X", Factor::Bond, 5.0, 1e6, best)}, RiskClass::CsrNonSecuritisation); };
        EXPECT_DOUBLE_EQ(k(uk, true), 15000.0);
        EXPECT_DOUBLE_EQ(k(uk, false), 25000.0);
        EXPECT_DOUBLE_EQ(k(us, true), 15000.0);
        EXPECT_DOUBLE_EQ(k(us, false), 15000.0);
    }

    TEST(FrtbRules, LiquidCurrenciesOfTheUnitedKingdomAndOfTheUnitedStates)
    {
        const Real root2 = std::sqrt(2.0);
        const auto one = [](const RuleSet &r, const std::string &reporting, const Sensitivity &s)
        { return capital(r, reporting, {s}, {}).requirement; };
        for (const std::string c : {"EUR", "USD", "GBP", "AUD", "JPY", "SEK", "CAD"})
            for (const RuleSet *r : {&uk, &us})
                EXPECT_DOUBLE_EQ(one(*r, "CHF", yield(c, 5.0, 1e6)), 11000.0 / root2) << r->name << c;
        // The domestic currency: UK Art. 325ae(3); on no list of the US,
        // § .209(b)(1)(iv).
        EXPECT_DOUBLE_EQ(one(uk, "CHF", yield("CHF", 5.0, 1e6)), 11000.0 / root2);
        EXPECT_DOUBLE_EQ(one(us, "CHF", yield("CHF", 5.0, 1e6)), 11000.0);
        // UK Internal Model Approach Part, Art. 325bd(8)(b): twenty. US
        // § .209(b)(7)(ii): nineteen, no rouble.
        for (const std::string c : {"EUR", "JPY", "GBP", "AUD", "CAD", "CHF", "MXN", "CNY", "NZD", "HKD", "SGD", "TRY",
                                    "KRW", "SEK", "ZAR", "INR", "NOK", "BRL"})
            for (const RuleSet *r : {&uk, &us})
                EXPECT_DOUBLE_EQ(one(*r, "USD", fx(c, 1e6)), 150000.0 / root2) << r->name << c;
        EXPECT_DOUBLE_EQ(one(uk, "USD", fx("RUB", 1e6)), 150000.0 / root2);
        EXPECT_DOUBLE_EQ(one(us, "USD", fx("RUB", 1e6)), 150000.0);
        EXPECT_DOUBLE_EQ(one(uk, "EUR", fx("DKK", 1e6)), 150000.0); // no ERM II
        for (const RuleSet *r : {&uk, &us})
            EXPECT_EQ(r->multiplier, 1.0);
    }

    TEST(FrtbRules, TemporaryReliefOfTheUnion)
    {
        const RuleSet &relief = eu_crr_relief_2026();
        EXPECT_DOUBLE_EQ(capital(relief, "EUR", {fx("USD", 1e6)}, {}).requirement,
                         0.9 * capital(eu, "EUR", {fx("USD", 1e6)}, {}).requirement);
        // Art. 495r: a calendar spread of EU ETS carbon.
        const auto spread = [](const char *b)
        { return std::vector<Sensitivity>{commodity(b, "EUA", 1.0, "", 1.0), commodity(b, "EUA", 2.0, "", -1.0)}; };
        EXPECT_NEAR(delta(eu, spread("3a"), RiskClass::Commodity), 0.4 * std::sqrt(2.0 * 0.01), 1e-15);
        EXPECT_NEAR(delta(relief, spread("3a"), RiskClass::Commodity),
                    0.4 * std::sqrt(2.0 * (1.0 - 0.99 / 0.991)), 1e-14);
        EXPECT_DOUBLE_EQ(delta(relief, spread("3b"), RiskClass::Commodity),
                         delta(eu, spread("3b"), RiskClass::Commodity));
    }

    // ---- the examples the Basel text itself gives ----

    TEST(FrtbBaselExamples, Paragraph46Footnote13)
    {
        // "The correlation between a sensitivity to the one-year tenor and one
        // to the five-year tenor of the same curve."
        EXPECT_DOUBLE_EQ(delta_correlation(basel, yield("EUR", 1.0, 1.0), yield("EUR", 5.0, 1.0)), 0.887);
        // MAR21.47, footnote 14: the same between two curves.
        EXPECT_DOUBLE_EQ(delta_correlation(basel, yield("EUR", 1.0, 1.0, "OIS"), yield("EUR", 5.0, 1.0, "3M")),
                         0.887 * 0.999);
    }

    TEST(FrtbBaselExamples, Paragraph54Footnote18)
    {
        // A five-year Apple bond against a ten-year Google CDS.
        EXPECT_NEAR(delta_correlation(basel, credit("6", "AAPL", Factor::Bond, 5.0, 1.0),
                                      credit("6", "GOOG", Factor::Cds, 10.0, 1.0)),
                    0.35 * 0.65 * 0.999, 1e-16);
    }

    TEST(FrtbBaselExamples, Paragraph83Footnote21)
    {
        // One-year Brent in Le Havre against five-year WTI in Oklahoma.
        EXPECT_NEAR(delta_correlation(basel, commodity("2", "BRENT", 1.0, "LE HAVRE", 1.0),
                                      commodity("2", "WTI", 5.0, "OKLAHOMA", 1.0)),
                    0.95 * 0.99 * 0.999, 1e-15);
    }

    TEST(FrtbBaselExamples, Paragraph4SensitivitiesNetBeforeTheyAreWeighted)
    {
        // MAR21.4(2): the sensitivities of all the instruments to one factor
        // net first. A bucket that adds absolute values shows it, by delta and
        // by vega: 300 - 100 there, and not 300 + 100.
        EXPECT_NEAR(delta(basel, {equity("11", "X", 300.0), equity("11", "X", -100.0)}, RiskClass::Equity),
                    0.70 * 200.0, 1e-12);
        EXPECT_NEAR(vega_charge(basel, {vega(RiskClass::Equity, "11", "X", 1.0, 300.0), vega(RiskClass::Equity, "11", "X", 1.0, -100.0)},
                                RiskClass::Equity),
                    200.0, 1e-12);
    }

    TEST(FrtbBaselExamples, Paragraph101SquaresTheGirrCorrelation)
    {
        // MAR21.101: 50 % between two currencies becomes 25 %.
        const Real k = curvature(basel, {{RiskClass::Girr, "EUR", "", 3.0, -9.0}, {RiskClass::Girr, "USD", "", 4.0, -9.0}},
                                 RiskClass::Girr)
                           .value;
        EXPECT_DOUBLE_EQ(k, pair(3.0, 4.0, 0.25));
    }

    // ---- toy portfolios by hand ----

    TEST(FrtbDelta, GirrBucketAndCurrencies)
    {
        // CHF 5y and 10y, weights 1.1 %, 97.0 %: 11000 and -5500.
        const std::vector<Sensitivity> chf{yield("CHF", 5.0, 1e6), yield("CHF", 10.0, -5e5)};
        const Real k = pair(11000.0, -5500.0, 0.97);
        EXPECT_NEAR(delta(basel, chf, RiskClass::Girr), k, 1e-9);
        // Plus PLN 1y, 1.6 %: S = 5500 and 16000, γ = 50 %.
        std::vector<Sensitivity> both = chf;
        both.push_back(yield("PLN", 1.0, 1e6));
        EXPECT_NEAR(delta(basel, both, RiskClass::Girr), std::sqrt(k * k + 16000.0 * 16000.0 + 5500.0 * 16000.0),
                    1e-9);
    }

    TEST(FrtbDelta, InflationAndBasis)
    {
        // CHF: yield 5y 11000, inflation 16000, basis 16000; 40 % and 0 %.
        const std::vector<Sensitivity> s{yield("CHF", 5.0, 1e6), flat_rate("CHF", Factor::Inflation, "CPI", 1e6),
                                         flat_rate("CHF", Factor::Basis, "USD", 1e6)};
        EXPECT_NEAR(delta(basel, s, RiskClass::Girr),
                    std::sqrt(121e6 + 256e6 + 256e6 + 2.0 * 0.4 * 11000.0 * 16000.0), 1e-9);
        // The two bases of a currency are two factors, uncorrelated.
        EXPECT_NEAR(delta(basel,
                          {flat_rate("CHF", Factor::Basis, "USD", 1e6), flat_rate("CHF", Factor::Basis, "EUR", -1e6)},
                          RiskClass::Girr),
                    16000.0 * std::sqrt(2.0), 1e-9);
        // Two inflation curves: 99.90 % in Basel (MAR21.47 FAQ1), one net
        // factor in the CRR (Art. 325l(5)).
        const std::vector<Sensitivity> two{flat_rate("CHF", Factor::Inflation, "CPI", 1e6),
                                           flat_rate("CHF", Factor::Inflation, "RPI", -1e6)};
        EXPECT_NEAR(delta(basel, two, RiskClass::Girr), 16000.0 * std::sqrt(0.002), 1e-9);
        EXPECT_EQ(delta(eu, two, RiskClass::Girr), 0.0);
    }

    TEST(FrtbDelta, CreditIssuersTenorsAndBasis)
    {
        const auto k = [](Sensitivity a, Sensitivity b)
        { return delta(basel, {a, b}, RiskClass::CsrNonSecuritisation); };
        // Bucket 4, 3 %.
        const Sensitivity x = credit("4", "X", Factor::Bond, 5.0, 1e5);
        EXPECT_NEAR(k(x, credit("4", "Y", Factor::Bond, 5.0, -1e5)), pair(3000.0, -3000.0, 0.35), 1e-9);
        EXPECT_NEAR(k(x, credit("4", "X", Factor::Bond, 1.0, -1e5)), pair(3000.0, -3000.0, 0.65), 1e-9);
        EXPECT_NEAR(k(x, credit("4", "X", Factor::Cds, 5.0, -1e5)), pair(3000.0, -3000.0, 0.999), 1e-9);
        // An index bucket: 80 % (MAR21.55).
        EXPECT_NEAR(k(credit("17", "IG1", Factor::Cds, 5.0, 1e5), credit("17", "IG2", Factor::Cds, 5.0, -1e5)),
                    pair(1500.0, -1500.0, 0.80), 1e-9);
    }

    TEST(FrtbDelta, EquitySpotRepoAndIndices)
    {
        // Bucket 5: 30 % spot, 0.30 % repo; 99.90 % within an issuer, 25 % between two.
        EXPECT_NEAR(delta(basel, {equity("5", "X", 1e4), equity("5", "X", 1e6, Factor::Repo)}, RiskClass::Equity),
                    pair(3000.0, 3000.0, 0.999), 1e-9);
        EXPECT_NEAR(delta(basel, {equity("5", "X", 1e4), equity("5", "Y", 1e6, Factor::Repo)}, RiskClass::Equity),
                    pair(3000.0, 3000.0, 0.25 * 0.999), 1e-9);
        // Buckets 5, 12 and 13: 3000, 1500 and 2500; 45 % and 75 % (MAR21.80).
        EXPECT_NEAR(delta(basel, {equity("5", "X", 1e4), equity("12", "I", 1e4), equity("13", "J", 1e4)},
                          RiskClass::Equity),
                    std::sqrt(9e6 + 2.25e6 + 6.25e6 + 2.0 * (0.45 * 3000.0 * 1500.0 + 0.45 * 3000.0 * 2500.0 + 0.75 * 1500.0 * 2500.0)),
                    1e-9);
    }

    TEST(FrtbDelta, OtherSectorAddsAbsoluteValuesAndDiversifiesNothing)
    {
        // MAR21.79(1), 70 %; γ = 0 with the other buckets.
        EXPECT_NEAR(delta(basel, {equity("11", "X", 1e4), equity("11", "Y", -1e4), equity("5", "Z", 1e4)},
                          RiskClass::Equity),
                    std::sqrt(14000.0 * 14000.0 + 3000.0 * 3000.0), 1e-9);
        // One name still nets with itself.
        EXPECT_EQ(delta(basel, {equity("11", "X", 1e4), equity("11", "X", -1e4)}, RiskClass::Equity), 0.0);
        // MAR21.56(1), 12 %.
        EXPECT_NEAR(delta(basel, {credit("16", "X", Factor::Bond, 5.0, 1e4), credit("16", "X", Factor::Bond, 1.0, -1e4)},
                          RiskClass::CsrNonSecuritisation),
                    2400.0, 1e-9);
    }

    TEST(FrtbDelta, CommodityBuckets)
    {
        // Buckets 2 (35 %) and 7 (20 %) at 20 %, bucket 11 (50 %) apart.
        EXPECT_NEAR(delta(basel, {commodity("2", "BRENT", 0.0, "", 1e4), commodity("7", "GOLD", 0.0, "", 1e4), commodity("11", "X", 0.0, "", 1e4)},
                          RiskClass::Commodity),
                    std::sqrt(3500.0 * 3500.0 + 2000.0 * 2000.0 + 5000.0 * 5000.0 + 0.4 * 3500.0 * 2000.0), 1e-9);
    }

    TEST(FrtbDelta, AlternativeBucketSumsWhenTheAggregateIsNegative)
    {
        // Many names of 100 weighted each, long in bucket 9 (70 %, ρ = 7.5 %)
        // and short in bucket 10 (50 %, ρ = 12.5 %), γ = 15 %: |S_b| exceeds
        // K_b, and past some number of names the sum turns negative.
        std::vector<Sensitivity> s;
        for (int i = 0; i < 10; ++i)
        {
            s.push_back(equity("9", "L" + std::to_string(i), 100.0 / 0.70));
            s.push_back(equity("10", "S" + std::to_string(i), -100.0 / 0.50));
        }
        const Charge c = capital(basel, "EUR", s, {}).of(Scenario::Low).of(RiskClass::Equity).delta;
        // ρ in the low scenario: 0.75 of 7.5 % and of 12.5 %; γ: 0.75 of 15 %.
        const Real k9 = std::sqrt(10.0 * 1e4 + 90.0 * 0.05625 * 1e4), k10 = std::sqrt(10.0 * 1e4 + 90.0 * 0.09375 * 1e4);
        const Real sum = k9 * k9 + k10 * k10 - 2.0 * 0.1125 * 1000.0 * 1000.0;
        ASSERT_GT(sum, 0.0); // here the plain S_b are still used
        EXPECT_FALSE(c.alternative_s);
        EXPECT_NEAR(c.value, std::sqrt(sum), 1e-9);

        for (int i = 10; i < 50; ++i)
        {
            s.push_back(equity("9", "L" + std::to_string(i), 100.0 / 0.70));
            s.push_back(equity("10", "S" + std::to_string(i), -100.0 / 0.50));
        }
        const Charge d = capital(basel, "EUR", s, {}).of(Scenario::Low).of(RiskClass::Equity).delta;
        const Real a2 = 50.0 * 1e4 + 50.0 * 49.0 * 0.05625 * 1e4, b2 = 50.0 * 1e4 + 50.0 * 49.0 * 0.09375 * 1e4;
        ASSERT_LT(a2 + b2 - 2.0 * 0.1125 * 5000.0 * 5000.0, 0.0);
        EXPECT_TRUE(d.alternative_s);
        // MAR21.4(5)(b): S_b = ±K_b.
        EXPECT_NEAR(d.value, std::sqrt(a2 + b2 - 2.0 * 0.1125 * std::sqrt(a2 * b2)), 1e-8);
    }

    TEST(FrtbDelta, TheAlternativeSumCanStayNegative)
    {
        // Two index buckets long 2 each against the ten sector buckets short 1
        // each, one name per bucket, so that K_b = |S_b| and the alternative S_b
        // changes nothing. High scenario: 0.1875 between sectors, 0.9375 between
        // the indices, 0.5625 across. The text gives no value: 0 is taken.
        std::vector<Sensitivity> s;
        for (const EquityBucket &b : basel.equity.buckets)
            if (!b.other_sector)
                s.push_back(equity(b.id, "X", (b.index ? 2.0 : -1.0) / b.spot_risk_weight));
        const Capital k = capital(basel, "EUR", s, {});
        const Real high = 10.0 + 8.0 + 90.0 * 0.1875 + 8.0 * 0.9375 - 40.0 * 2.0 * 0.5625;
        ASSERT_NEAR(high, -2.625, 1e-12);
        EXPECT_EQ(k.of(Scenario::High).of(RiskClass::Equity).delta.value, 0.0);
        EXPECT_TRUE(k.of(Scenario::High).of(RiskClass::Equity).delta.alternative_s);
        EXPECT_TRUE(k.of(Scenario::High).of(RiskClass::Equity).delta.floored);
        EXPECT_FALSE(k.of(Scenario::Low).of(RiskClass::Equity).delta.floored);
        EXPECT_FALSE(k.of(Scenario::High).of(RiskClass::Girr).delta.floored);
        // The low scenario is the one that binds, and it is positive.
        EXPECT_EQ(k.binding, Scenario::Low);
        EXPECT_NEAR(k.requirement, std::sqrt(10.0 + 8.0 + 90.0 * 0.1125 + 8.0 * 0.5625 - 40.0 * 2.0 * 0.3375), 1e-12);
    }

    TEST(FrtbVega, MaturitiesNamesAndWeights)
    {
        const Real half = std::exp(-0.01 * (1.0 - 0.5) / 0.5); // MAR21.93
        // Equity: 77.78 % for large caps and indices, 100 % otherwise (Table 13).
        EXPECT_NEAR(vega_charge(basel, {vega(RiskClass::Equity, "5", "X", 1.0, 1e4)}, RiskClass::Equity), 7778.0, 1e-9);
        EXPECT_NEAR(vega_charge(basel, {vega(RiskClass::Equity, "9", "X", 1.0, 1e4)}, RiskClass::Equity), 1e4, 1e-9);
        // MAR21.94: the delta correlation of the names times the maturities'.
        EXPECT_NEAR(vega_charge(basel,
                                {vega(RiskClass::Equity, "9", "X", 0.5, 1e4), vega(RiskClass::Equity, "9", "Y", 1.0, -1e4)},
                                RiskClass::Equity),
                    pair(1e4, -1e4, 0.075 * half), 1e-9);
        // MAR21.93: the option maturity and the residual maturity.
        EXPECT_NEAR(vega_charge(basel,
                                {rate_vega("USD", Factor::Yield, 0.5, 5.0, 1e4), rate_vega("USD", Factor::Yield, 1.0, 10.0, -1e4)},
                                RiskClass::Girr),
                    pair(1e4, -1e4, half * std::exp(-0.01)), 1e-9);
        // Inflation has an option maturity only (MAR21.8 FAQ4). By the letter
        // of MAR21.93, nothing else enters.
        RuleSet letter = basel;
        letter.vega.girr_delta_correlation = false;
        EXPECT_NEAR(vega_charge(letter,
                                {rate_vega("USD", Factor::Yield, 0.5, 5.0, 1e4), rate_vega("USD", Factor::Inflation, 1.0, 0.0, -1e4)},
                                RiskClass::Girr),
                    pair(1e4, -1e4, half), 1e-9);
        // The default, the banks' practice: times 40 % with a yield, 0 % with a basis.
        const auto two = [&](Factor f, Factor g, Real b)
        { return vega_charge(basel, {rate_vega("USD", f, 0.5, f == Factor::Yield ? 5.0 : 0.0, 1e4), rate_vega("USD", g, 1.0, 0.0, b)}, RiskClass::Girr); };
        EXPECT_NEAR(two(Factor::Yield, Factor::Inflation, -1e4), pair(1e4, -1e4, 0.4 * half), 1e-9);
        EXPECT_NEAR(two(Factor::Yield, Factor::Basis, -1e4), 1e4 * std::sqrt(2.0), 1e-9);
        EXPECT_NEAR(two(Factor::Inflation, Factor::Inflation, -1e4), pair(1e4, -1e4, half), 1e-9);
        // Two bases are two delta factors at 0 %, two inflation curves at 99.90 %
        // in Basel and one factor in the CRR; by the letter, the maturity alone.
        const auto names = [&](const RuleSet &r, Factor f)
        { return vega_charge(r, {rate_vega("USD", f, 1.0, 0.0, 1e4, "USD"), rate_vega("USD", f, 1.0, 0.0, -1e4, "EUR")}, RiskClass::Girr); };
        EXPECT_NEAR(names(basel, Factor::Basis), 1e4 * std::sqrt(2.0), 1e-9);
        EXPECT_NEAR(names(basel, Factor::Inflation), pair(1e4, -1e4, 0.999), 1e-9);
        EXPECT_EQ(names(eu, Factor::Inflation), 0.0);
        EXPECT_EQ(names(letter, Factor::Basis), 0.0);
        EXPECT_THROW(vega_charge(basel, {rate_vega("USD", Factor::Basis, 1.0, 0.0, 1.0, "")}, RiskClass::Girr), InvalidInput);
        // The order of a pair of currencies does not matter.
        EXPECT_EQ(vega_charge(basel, {vega(RiskClass::Fx, "USD_EUR", "", 1.0, 1e4), vega(RiskClass::Fx, "EUR_USD", "", 1.0, -1e4)},
                              RiskClass::Fx),
                  0.0);
        EXPECT_NEAR(vega_charge(basel, {vega(RiskClass::Fx, "USD_EUR", "", 1.0, 1e4), vega(RiskClass::Fx, "EUR_GBP", "", 1.0, -1e4)},
                                RiskClass::Fx),
                    pair(1e4, -1e4, 0.6), 1e-9);
    }

    // ---- curvature ----

    TEST(FrtbCurvature, ALinearTradeHasNone)
    {
        // A forward on a share: V(S) = n (S - K), delta sensitivity n S.
        const Real n = 250.0, spot = 80.0, strike = 75.0;
        const Real rw = curvature_risk_weight(basel, "EUR", RiskClass::Equity, "5");
        EXPECT_DOUBLE_EQ(rw, 0.30);
        const auto value = [&](Real s)
        { return n * (s - strike); };
        const CurvatureLoss l =
            curvature_loss({value(spot), value(spot * (1.0 + rw)), value(spot * (1.0 - rw)), rw, n * spot});
        EXPECT_NEAR(l.up, 0.0, 1e-10);
        EXPECT_NEAR(l.down, 0.0, 1e-10);
    }

    TEST(FrtbCurvature, ShortConvexityIsALossOnBothSides)
    {
        // V = -c (S - S0)²: no delta, and c (rw S0)² lost either way.
        const Real c = 0.02;                                                            // S0 = 100, a shock of 20
        const Real rw = curvature_risk_weight(basel, "EUR", RiskClass::Commodity, "7"); // gold ±20 %, MAR21.23 FAQ1
        EXPECT_DOUBLE_EQ(rw, 0.20);
        const CurvatureLoss l = curvature_loss({0.0, -c * 400.0, -c * 400.0, rw, 0.0});
        EXPECT_DOUBLE_EQ(l.up, 8.0);
        EXPECT_DOUBLE_EQ(l.down, 8.0);
        EXPECT_DOUBLE_EQ(curvature(basel, {{RiskClass::Commodity, "7", "GOLD", l.up, l.down}}, RiskClass::Commodity).value,
                         8.0);
        // Long convexity costs nothing.
        EXPECT_EQ(curvature(basel, {{RiskClass::Commodity, "7", "GOLD", -8.0, -8.0}}, RiskClass::Commodity).value, 0.0);
    }

    TEST(FrtbCurvature, ShocksAreTheHighestDeltaWeight)
    {
        EXPECT_DOUBLE_EQ(curvature_risk_weight(basel, "EUR", RiskClass::Girr, "PLN"), 0.017); // MAR21.99
        EXPECT_DOUBLE_EQ(curvature_risk_weight(basel, "EUR", RiskClass::Girr, "USD"), 0.017 / std::sqrt(2.0));
        EXPECT_DOUBLE_EQ(curvature_risk_weight(basel, "EUR", RiskClass::Fx, "USD"), 0.15 / std::sqrt(2.0));
        EXPECT_DOUBLE_EQ(curvature_risk_weight(eu, "EUR", RiskClass::CsrNonSecuritisation, "15"), 0.085);
    }

    TEST(FrtbCurvature, SideSelectionPsiAndSquaredCorrelations)
    {
        // Bucket 5, ρ = 25 % squared. Up: 30 and -10; down: 5 and 20.
        const Real rho = 0.0625;
        const Charge c = curvature(basel, {{RiskClass::Equity, "5", "X", 30.0, 5.0}, {RiskClass::Equity, "5", "Y", -10.0, 20.0}},
                                   RiskClass::Equity);
        ASSERT_EQ(c.buckets.size(), 1u);
        EXPECT_TRUE(c.buckets[0].upward);
        EXPECT_DOUBLE_EQ(c.value, std::sqrt(900.0 - 2.0 * rho * 300.0)); // the gain offsets, its square does not add
        EXPECT_DOUBLE_EQ(c.buckets[0].s, 20.0);
        // ψ: two gains do not count at all.
        EXPECT_EQ(curvature(basel, {{RiskClass::Equity, "5", "X", -30.0, -5.0}, {RiskClass::Equity, "5", "Y", -10.0, -20.0}},
                            RiskClass::Equity)
                      .value,
                  0.0);
        // Two buckets whose S_b are both negative: ψ removes the cross term.
        const Charge d = curvature(basel,
                                   {{RiskClass::Equity, "5", "X", 1.0, 0.0}, {RiskClass::Equity, "5", "Y", -9.0, -9.0}, {RiskClass::Equity, "6", "X", 2.0, 0.0}, {RiskClass::Equity, "6", "Y", -9.0, -9.0}},
                                   RiskClass::Equity);
        const Real k5 = std::max(1.0 - 2.0 * rho * 9.0, 0.0), k6 = 4.0 - 2.0 * rho * 18.0;
        EXPECT_NEAR(d.value, std::sqrt(k5 + k6), 1e-12);
    }

    // US §§ .208(b)(3) and .209(d)(3)(i): two curves at 99.8 %, not squared.
    TEST(FrtbCurvature, TwoCurvesOfACurrencyInTheUnitedStates)
    {
        const auto curve = [](const std::string &name, Real up)
        { return CurvatureExposure{RiskClass::Girr, "USD", name, up, -up}; };
        const auto k = [&](const std::vector<CurvatureExposure> &x, Scenario s)
        { return curvature(us, x, RiskClass::Girr, s).value; };
        EXPECT_NEAR(k({curve("OIS", 3.0), curve("3M", 4.0)}, Scenario::Medium), pair(3.0, 4.0, 0.998), 1e-14);
        EXPECT_NEAR(k({curve("OIS", 3.0), curve("3M", 4.0)}, Scenario::Low), pair(3.0, 4.0, 0.996), 1e-14);
        EXPECT_NEAR(k({curve("OIS", 3.0), curve("3M", 4.0)}, Scenario::High), 7.0, 1e-14);
        // Exposures on one curve net; § .209(d)(1), one curve for the currency.
        EXPECT_NEAR(k({curve("OIS", 3.0), curve("OIS", 4.0)}, Scenario::Low), 7.0, 1e-14);
        EXPECT_NEAR(k({curve("", 3.0), curve("", 4.0)}, Scenario::Low), 7.0, 1e-14);
        EXPECT_THROW(k({curve("", 3.0), curve("OIS", 4.0)}, Scenario::Low), InvalidInput);
        EXPECT_THROW(k({curve("OIS", 3.0), curve("", 4.0)}, Scenario::Low), InvalidInput);
        // Another currency may do otherwise.
        CurvatureExposure euro = curve("", 1.0);
        euro.bucket = "EUR";
        EXPECT_NO_THROW(k({curve("OIS", 3.0), euro}, Scenario::Low));
        for (const RuleSet *r : {&basel, &eu, &uk}) // one factor per currency
            EXPECT_THROW(capital(*r, "EUR", {}, {curve("OIS", 3.0)}), InvalidInput) << r->name;
    }

    TEST(FrtbCurvature, ATieGoesToTheLargerSum)
    {
        // K+ = K- = 0 in bucket 5, S+ = -1 and S- = -7: the upward side is
        // selected (MAR21.5(3)(a)(iii)), and offsets 100 in bucket 6 by γ² = 15 % squared.
        const Charge c = curvature(basel, {{RiskClass::Equity, "5", "X", -1.0, -7.0}, {RiskClass::Equity, "6", "Y", 100.0, 0.0}},
                                   RiskClass::Equity);
        ASSERT_EQ(c.buckets.size(), 2u);
        EXPECT_TRUE(c.buckets[0].upward);
        EXPECT_NEAR(c.value, std::sqrt(1e4 - 2.0 * 0.0225 * 100.0), 1e-12);
    }

    TEST(FrtbCurvature, OtherSectorAndTheForeignExchangeScalar)
    {
        // MAR21.79(2): the losses add up, the gains are ignored.
        EXPECT_DOUBLE_EQ(curvature(basel, {{RiskClass::Equity, "11", "X", 3.0, 0.0}, {RiskClass::Equity, "11", "Y", 4.0, 0.0}, {RiskClass::Equity, "11", "Z", -9.0, 0.0}},
                                   RiskClass::Equity)
                             .value,
                         7.0);
        // MAR21.98: divided by 1.5 when the reporting currency is not referenced.
        EXPECT_DOUBLE_EQ(curvature(basel, {{RiskClass::Fx, "USD", "", 30.0, 0.0, true}}, RiskClass::Fx).value, 20.0);
    }

    // ---- properties ----

    TEST(FrtbProperties, HomogeneousAndSymmetric)
    {
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
            for (unsigned seed = 0; seed < 50; ++seed)
            {
                const Book b = random_book(*r, seed);
                const Real k = capital(*r, "EUR", b.linear, b.bent).requirement;
                ASSERT_GT(k, 0.0);
                Book scaled = b, opposite = b;
                for (Sensitivity &s : scaled.linear)
                    s.amount *= 3.0;
                for (CurvatureExposure &x : scaled.bent)
                    x.up *= 3.0, x.down *= 3.0;
                EXPECT_NEAR(capital(*r, "EUR", scaled.linear, scaled.bent).requirement, 3.0 * k, 1e-11 * k);
                // Delta and vega are even in the portfolio; curvature is not.
                for (Sensitivity &s : opposite.linear)
                    s.amount = -s.amount;
                EXPECT_NEAR(capital(*r, "EUR", opposite.linear, b.bent).requirement, k, 1e-11 * k);
            }
    }

    TEST(FrtbProperties, OrderAndSplitsOfThePositionsDoNotMatter)
    {
        std::mt19937 g(7);
        for (unsigned seed = 0; seed < 50; ++seed)
        {
            const Book b = random_book(eu, seed);
            const Real k = capital(eu, "EUR", b.linear, b.bent).requirement;
            Book other;
            for (Sensitivity s : b.linear)
            {
                s.amount *= 0.25;
                other.linear.push_back(s);
                s.amount *= 3.0;
                other.linear.push_back(s);
            }
            other.bent = b.bent;
            std::shuffle(other.linear.begin(), other.linear.end(), g);
            std::shuffle(other.bent.begin(), other.bent.end(), g);
            EXPECT_NEAR(capital(eu, "EUR", other.linear, other.bent).requirement, k, 1e-11 * k);
        }
    }

    TEST(FrtbProperties, EquivalentBucketsAreInterchangeable)
    {
        // Two equity buckets of one weight and one correlation (1 and 4), two
        // currencies of one weight: swapping them changes nothing.
        const auto book = [](const char *a, const char *b, const char *c, const char *d)
        {
            return std::vector<Sensitivity>{equity(a, "X", 1e4), equity(a, "Y", -3e3), equity(b, "Z", 7e3), equity("12", "I", -5e3),
                                            fx(c, 1e4), fx(d, -2e3), fx("PLN", 5e3)};
        };
        EXPECT_NEAR(capital(basel, "EUR", book("1", "4", "USD", "JPY"), {}).requirement,
                    capital(basel, "EUR", book("4", "1", "JPY", "USD"), {}).requirement, 1e-9);
    }

    TEST(FrtbProperties, APerfectHedgeCostsNothing)
    {
        for (unsigned seed = 0; seed < 20; ++seed)
        {
            Book b = random_book(basel, seed);
            const std::size_t n = b.linear.size(), m = b.bent.size();
            for (std::size_t i = 0; i < n; ++i)
            {
                Sensitivity s = b.linear[i];
                s.amount = -s.amount;
                b.linear.push_back(s);
            }
            for (std::size_t i = 0; i < m; ++i)
            {
                CurvatureExposure x = b.bent[i];
                x.up = -x.up, x.down = -x.down;
                b.bent.push_back(x);
            }
            // The sums cancel in another order than they were built.
            EXPECT_NEAR(capital(basel, "EUR", b.linear, b.bent).requirement, 0.0, 1e-7);
            // With 1 % of the hedge missing on every trade, 1 % of the charge.
            Book open = b;
            for (std::size_t i = n; i < 2 * n; ++i)
                open.linear[i].amount *= 0.99;
            for (std::size_t i = m; i < 2 * m; ++i)
                open.bent[i].up *= 0.99, open.bent[i].down *= 0.99;
            Book alone = b;
            alone.linear.resize(n);
            alone.bent.resize(m);
            const Real k = capital(basel, "EUR", alone.linear, alone.bent).requirement;
            EXPECT_NEAR(capital(basel, "EUR", open.linear, open.bent).requirement, 0.01 * k, 1e-9 * k);
        }
    }

    TEST(FrtbProperties, ScenariosOrderDirectionalAndHedgedBooks)
    {
        // All sensitivities of one sign: the charge grows with the correlations.
        const Capital up = capital(basel, "EUR", {equity("5", "X", 1e4), equity("5", "Y", 1e4), equity("6", "Z", 1e4)}, {});
        EXPECT_LT(up.of(Scenario::Low).total, up.of(Scenario::Medium).total);
        EXPECT_LT(up.of(Scenario::Medium).total, up.of(Scenario::High).total);
        EXPECT_EQ(up.binding, Scenario::High);
        // A hedged book: it falls with them.
        const Capital hedged = capital(basel, "EUR", {equity("5", "X", 1e4), equity("5", "Y", -1e4)}, {});
        EXPECT_GT(hedged.of(Scenario::Low).total, hedged.of(Scenario::Medium).total);
        EXPECT_GT(hedged.of(Scenario::Medium).total, hedged.of(Scenario::High).total);
        EXPECT_EQ(hedged.binding, Scenario::Low);
        // The three transforms themselves (MAR21.6).
        EXPECT_DOUBLE_EQ(scenario_correlation(0.9, Scenario::Low), 0.8);
        EXPECT_DOUBLE_EQ(scenario_correlation(0.4, Scenario::Low), 0.3);
        EXPECT_DOUBLE_EQ(scenario_correlation(0.4, Scenario::High), 0.5);
        EXPECT_DOUBLE_EQ(scenario_correlation(0.9, Scenario::High), 1.0);
    }

    TEST(FrtbProperties, TheScenarioIsChosenForTheWholePortfolio)
    {
        // MAR21.7(2): the largest of the three totals, not the sum of the
        // largest of each class.
        const std::vector<Sensitivity> directional{equity("5", "X", 1e4), equity("5", "Y", 1e4)};
        const std::vector<Sensitivity> hedged{commodity("2", "A", 1.0, "", 1e4), commodity("2", "B", 1.0, "", -1e4)};
        std::vector<Sensitivity> both = directional;
        both.insert(both.end(), hedged.begin(), hedged.end());
        const Capital k = capital(basel, "EUR", both, {});
        EXPECT_LT(k.requirement,
                  capital(basel, "EUR", directional, {}).requirement + capital(basel, "EUR", hedged, {}).requirement - 1.0);
        for (Scenario s : scenarios)
            EXPECT_GE(k.requirement, k.of(s).total);
    }

    // ---- refusals ----

    TEST(FrtbRefusals, WhatIsNotImplementedIsNamed)
    {
        const auto message = [](const char *name) -> std::string
        {
            try
            {
                risk_class_from_name(name);
            }
            catch (const InvalidInput &e)
            {
                return e.what();
            }
            return "";
        };
        EXPECT_NE(message("CSR_SEC_CTP").find("securitisations"), std::string::npos);
        EXPECT_NE(message("CSR_SEC_NON_CTP").find("not implemented"), std::string::npos);
        EXPECT_NE(message("DRC").find("default risk"), std::string::npos);
        EXPECT_NE(message("RRAO").find("residual risk add-on"), std::string::npos);
        EXPECT_NE(message("RATES").find("unknown"), std::string::npos);
        EXPECT_THROW(rule_set("CH"), InvalidInput);
        EXPECT_EQ(&rule_set("UK"), &uk);
        EXPECT_EQ(&rule_set("US"), &us);
    }

    TEST(FrtbRefusals, MalformedPositions)
    {
        const auto refused = [](const RuleSet &r, const Sensitivity &s)
        { EXPECT_THROW(capital(r, "EUR", {s}, {}), InvalidInput); };
        refused(basel, yield("EUR", 7.0, 1.0));     // not a prescribed tenor
        refused(basel, yield("EUR", 5.0, 1.0, "")); // no curve
        refused(basel, yield("euro", 5.0, 1.0));
        refused(basel, yield("EUR", 5.0, std::numeric_limits<Real>::quiet_NaN()));
        refused(basel, flat_rate("CHF", Factor::Basis, "JPY", 1.0));
        refused(basel, credit("19", "X", Factor::Bond, 5.0, 1.0)); // a bucket of the CRR only
        refused(basel, credit("4", "X", Factor::Spot, 5.0, 1.0));
        refused(basel, commodity("3a", "EUA", 1.0, "", 1.0));
        refused(basel, fx("EUR", 1.0)); // the reporting currency
        refused(basel, vega(RiskClass::Fx, "EURUSD", "", 1.0, 1.0));
        refused(basel, vega(RiskClass::Fx, "EUR_EUR", "", 1.0, 1.0));
        refused(basel, vega(RiskClass::Equity, "5", "X", 2.0, 1.0));
        EXPECT_THROW(capital(basel, "EUR", {}, {{RiskClass::Equity, "5", "", 1.0, 1.0}}), InvalidInput);
        EXPECT_THROW(capital(basel, "EUR", {}, {{RiskClass::Equity, "5", "X", 1.0, 1.0, true}}), InvalidInput);
        EXPECT_THROW(capital(basel, "EUR", {}, {{RiskClass::Fx, "EUR", "", 1.0, 1.0}}), InvalidInput);
        EXPECT_THROW(delta_correlation(basel, equity("5", "X", 1.0), equity("6", "X", 1.0)), InvalidInput);
    }

    TEST(FrtbRefusals, FieldsWithoutAMeaningForTheClass)
    {
        const auto refused = [](Sensitivity s, auto change)
        {
            EXPECT_NO_THROW(capital(basel, "EUR", {s}, {}));
            change(s);
            EXPECT_THROW(capital(basel, "EUR", {s}, {}), InvalidInput) << name(s.risk_class);
        };
        const auto tenor = [](Sensitivity &s)
        { s.tenor = 5.0; };
        const auto residual = [](Sensitivity &s)
        { s.underlying_tenor = 5.0; };
        const auto location = [](Sensitivity &s)
        { s.location = "ARA"; };
        const auto best = [](Sensitivity &s)
        { s.best_quality_covered_bond = true; };
        refused(fx("USD", 1.0), tenor);
        refused(fx("USD", 1.0), [](Sensitivity &s)
                { s.name = "USD"; });
        refused(equity("5", "X", 1.0), tenor);
        refused(equity("5", "X", 1.0), best);
        refused(flat_rate("CHF", Factor::Inflation, "CPI", 1.0), tenor);
        refused(yield("USD", 5.0, 1.0), residual);
        refused(yield("USD", 5.0, 1.0), location);
        refused(credit("8", "X", Factor::Bond, 5.0, 1.0), location);
        refused(commodity("2", "BRENT", 1.0, "ARA", 1.0), residual);
        refused(vega(RiskClass::Equity, "5", "X", 1.0, 1.0), residual);
        refused(rate_vega("USD", Factor::Inflation, 1.0, 0.0, 1.0), residual);
        EXPECT_THROW(capital(basel, "EUR", {}, {{RiskClass::Fx, "USD", "USD", 1.0, 1.0}}), InvalidInput);
    }

    TEST(FrtbRefusals, UnknownCurrencies)
    {
        for (const char *code : {"USB", "EURO", "eur", "", "AB ", "XYZ"})
        {
            EXPECT_THROW(capital(basel, "EUR", {fx(code, 1.0)}, {}), InvalidInput) << code;
            EXPECT_THROW(capital(basel, code, {fx("USD", 1.0)}, {}), InvalidInput) << code;
            RuleSet r = eu;
            r.erm2.bands[code] = 0.15;
            EXPECT_THROW(capital(r, "EUR", {fx("USD", 1.0)}, {}), InvalidInput) << code;
        }
        EXPECT_THROW(capital(basel, "EUR", {vega(RiskClass::Fx, "EUR_USB", "", 1.0, 1.0)}, {}), InvalidInput);
    }

    TEST(FrtbRefusals, AChargeThatOverflows)
    {
        // Each amount is finite and its square is not; a NaN would lose every
        // comparison and leave no scenario chosen.
        EXPECT_THROW(capital(basel, "EUR", {fx("USD", 1e200)}, {}), InvalidInput);
        EXPECT_THROW(capital(basel, "EUR", {equity("5", "X", 1e200), equity("6", "Y", -1e200)}, {}), InvalidInput);
        EXPECT_THROW(capital(basel, "EUR", {equity("5", "X", 1e308), equity("5", "X", 1e308), equity("5", "X", -1e308)}, {}),
                     InvalidInput);
        // The side that overflows is refused even when the other one is not.
        EXPECT_THROW(capital(basel, "EUR", {}, {{RiskClass::Equity, "5", "X", 1e200, 1.0}, {RiskClass::Equity, "5", "Y", -1e200, 1.0}}),
                     InvalidInput);
    }

} // namespace quantModeling
