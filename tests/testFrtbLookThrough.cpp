#include <gtest/gtest.h>

#include "quantModeling/risk/regulatory/frtb_look_through.hpp"

#include <cmath>
#include <functional>

// Indices and funds in the FRTB standardised approach (MAR21.31 to 21.38, 22.5,
// 22.8; CRR and UK Art. 325i, 325j; US § .205(d), (e);
// blueprint/wp/37-frtb-sa.md §14).

namespace quantModeling
{
    namespace
    {
        using namespace frtb;
        using T = FundTreatment;

        const RuleSet &basel = basel_mar21();
        const RuleSet &eu = eu_crr();
        const RuleSet &relief = eu_crr_relief_2026();
        const RuleSet &uk = uk_pra_2027();
        const RuleSet &us = us_final_2028();

        /// `n` equal constituents, the first `in_sector` of them in bucket 5.
        Index equity_index(int n, int in_sector = 0)
        {
            Index x{"INDEX", RiskClass::Equity, {}, true, 50e9};
            for (int i = 0; i < n; ++i)
                x.constituents.push_back({"N" + std::to_string(i), 1.0 / n, i < in_sector ? "5" : (i % 2 ? "6" : "7"), true,
                                          DefaultBucket::Corporate, "UNRATED"});
            return x;
        }
        /// The first weights as given, the rest shared equally among `n` names.
        Index weighted(std::vector<Real> first, int n)
        {
            Index x = equity_index(n);
            Real left = 1.0;
            for (Real w : first)
                left -= w;
            for (int i = 0; i < n; ++i)
                x.constituents[i].weight = i < static_cast<int>(first.size()) ? first[i] : left / (n - static_cast<int>(first.size()));
            return x;
        }
        void refused(const std::function<void()> &f, const std::string &why)
        {
            try
            {
                f();
                ADD_FAILURE() << "accepted: " << why;
            }
            catch (const InvalidInput &e)
            {
                EXPECT_NE(std::string(e.what()).find(why), std::string::npos) << e.what();
            }
        }
        Real equity_delta(const RuleSet &r, const std::vector<Sensitivity> &s)
        {
            return capital(r, "EUR", s, {}).of(Scenario::Medium).of(RiskClass::Equity).delta.value;
        }
        Sensitivity spot(const std::string &bucket, const std::string &name, Real amount)
        {
            return {RiskClass::Equity, Measure::Delta, bucket, Factor::Spot, name, 0.0, 0.0, "", false, amount};
        }
    } // namespace

    // MAR21.31; Art. 325i(3); US § .205(d)(1)(i).
    TEST(FrtbIndex, WhenItMayBeOneName)
    {
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
            EXPECT_EQ(single_name_refusal(*r, equity_index(20)), "") << r->name;
        Index private_index = equity_index(50);
        private_index.listed = false;
        for (const RuleSet *r : {&basel, &eu, &uk})
        {
            EXPECT_NE(single_name_refusal(*r, equity_index(19)).find("fewer than 20"), std::string::npos);
            EXPECT_NE(single_name_refusal(*r, private_index).find("not listed"), std::string::npos);
            EXPECT_EQ(single_name_refusal(*r, weighted({0.25}, 40)), "");
            EXPECT_NE(single_name_refusal(*r, weighted({0.251}, 40)).find("one constituent"), std::string::npos);
            // A tenth of 21, rounded up, is three names.
            EXPECT_EQ(single_name_refusal(*r, weighted({0.2, 0.2, 0.19}, 21)), "");
            EXPECT_NE(single_name_refusal(*r, weighted({0.2, 0.2, 0.21}, 21)).find("largest tenth"), std::string::npos);
        }
        // Exactly 60 %: "less than" in Basel, "no more than" in the CRR and the UK.
        EXPECT_NE(single_name_refusal(basel, weighted({0.2, 0.2, 0.2}, 21)), "");
        EXPECT_EQ(single_name_refusal(eu, weighted({0.2, 0.2, 0.2}, 21)), "");
        EXPECT_EQ(single_name_refusal(uk, weighted({0.2, 0.2, 0.2}, 21)), "");
        // USD and EUR 40 billion, GBP 32 billion.
        Index small = equity_index(20);
        small.capitalisation = 39.9e9;
        EXPECT_EQ(single_name_refusal(basel, small), "the capitalisation is under 40 billion USD");
        EXPECT_EQ(single_name_refusal(eu, small), "the capitalisation is under 40 billion EUR");
        EXPECT_EQ(single_name_refusal(uk, small), "");
        small.capitalisation = 31.9e9;
        EXPECT_EQ(single_name_refusal(uk, small), "the capitalisation is under 32 billion GBP");
        // In the US, none of these.
        Index any = weighted({0.9}, 5);
        any.listed = false;
        any.capitalisation = 0.0;
        EXPECT_EQ(single_name_refusal(us, any), "");
    }

    // MAR21.33; Art. 325i(2); US § .205(d)(1)(i)(B)(1) to (3).
    TEST(FrtbIndex, Bucket)
    {
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
        {
            EXPECT_EQ(index_bucket(*r, equity_index(100, 76)), "5");
            EXPECT_EQ(index_bucket(*r, equity_index(100, 74)), "12");
        }
        // Exactly 75 %: "more than" everywhere but in the US, "at least".
        for (const RuleSet *r : {&basel, &eu, &uk})
            EXPECT_EQ(index_bucket(*r, equity_index(100, 75)), "12");
        EXPECT_EQ(index_bucket(us, equity_index(100, 75)), "5");

        Index x = equity_index(100);
        for (int i = 0; i < 25; ++i)
            x.constituents[i].upper_quality = false;
        EXPECT_EQ(index_bucket(basel, x), "12"); // at least 75 %
        x.constituents[25].upper_quality = false;
        EXPECT_EQ(index_bucket(basel, x), "13");

        x.risk_class = RiskClass::CsrNonSecuritisation;
        EXPECT_EQ(index_bucket(basel, x), "18");
        EXPECT_EQ(index_bucket(us, x), "20");
        // "A majority" in Table 4 of the CRR and of the UK: 74 %, 51 %, not 50 %.
        for (int i = 25; i < 51; ++i)
        {
            EXPECT_EQ(index_bucket(uk, x), i < 50 ? "17" : "18") << i;
            EXPECT_EQ(index_bucket(eu, x), i < 50 ? "19" : "20") << i;
            EXPECT_EQ(index_bucket(basel, x), "18");
            if (i < 50)
                x.constituents[i].upper_quality = false;
        }
        for (int i = 25; i < 50; ++i)
            x.constituents[i].upper_quality = true;
        EXPECT_EQ(index_bucket(basel, x), "17");
        EXPECT_EQ(index_bucket(eu, x), "19");
        EXPECT_EQ(index_bucket(us, x), "19");
    }

    // MAR21.34(2) and FAQ1; Art. 325i(1)(a), 495t.
    TEST(FrtbIndex, InTheCorrelationTradingPortfolio)
    {
        Index x = equity_index(4, 3); // 75 % in one sector, too few names for the other test
        x.risk_class = RiskClass::CsrSecuritisationCtp;
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
            EXPECT_EQ(single_name_refusal(*r, x), "");
        // "at least, 75 %" in the FAQ of Basel; "more than" in Art. 325i(2)(a).
        EXPECT_EQ(index_bucket(basel, x), "5");
        EXPECT_EQ(index_bucket(us, x), "5");
        EXPECT_EQ(index_bucket(eu, x), "18");
        EXPECT_EQ(index_bucket(uk, x), "16");
        const Sensitivity s{RiskClass::CsrSecuritisationCtp, Measure::Delta, "5", Factor::Cds, "INDEX", 5.0, 0.0, "", false, 1.0};
        for (const RuleSet *r : {&basel, &eu, &uk})
            refused([&]
                    { look_through(*r, x, s); }, "one risk factor");
        // § .205(d)(1)(i)(A), and the definition, which names these positions.
        EXPECT_EQ(look_through(us, x, s).size(), 4u);
        EXPECT_EQ(look_through(relief, x, s).size(), 4u);
        refused([&]
                { look_through_default(basel, x, 1.0, 1.0, [](const auto &, Real)
                                       { return 0.0; }); },
                "charge of its own");
    }

    // MAR21.34(1), Art. 325i(1)(b): the constituents net with the names.
    TEST(FrtbIndex, LookThroughNetsWithTheNames)
    {
        const Index x = weighted({0.3, 0.1}, 10);
        std::vector<Sensitivity> book = look_through(basel, x, spot("12", "INDEX", 1000.0));
        ASSERT_EQ(book.size(), 10u);
        EXPECT_EQ(book[0].name, "N0");
        EXPECT_EQ(book[0].bucket, x.constituents[0].bucket);
        EXPECT_DOUBLE_EQ(book[0].amount, 300.0);
        Real sum = 0.0;
        for (const Sensitivity &s : book)
            sum += s.amount;
        EXPECT_NEAR(sum, 1000.0, 1e-12);
        const Real alone = equity_delta(basel, book);
        EXPECT_GT(alone, 0.0);
        for (const IndexConstituent &c : x.constituents)
            book.push_back(spot(c.bucket, c.name, -1000.0 * c.weight));
        EXPECT_NEAR(equity_delta(basel, book), 0.0, 1e-12);

        // The tenor and the curve of a credit sensitivity stay.
        Index credit = x;
        credit.risk_class = RiskClass::CsrNonSecuritisation;
        const Sensitivity cds{RiskClass::CsrNonSecuritisation, Measure::Delta, "17", Factor::Cds, "INDEX", 3.0, 0.0, "", false, 10.0};
        EXPECT_DOUBLE_EQ(look_through(basel, credit, cds)[1].tenor, 3.0);
        EXPECT_EQ(look_through(basel, credit, cds)[1].factor, Factor::Cds);

        refused([&]
                { look_through(basel, credit, spot("12", "INDEX", 1.0)); }, "another risk class");
        Sensitivity vega = spot("12", "INDEX", 1.0);
        vega.measure = Measure::Vega;
        refused([&]
                { look_through(basel, x, vega); }, "one sensitivity");
    }

    // MAR21.31 for curvature: V = x² / 2 on an index at 1 has a delta of 1 and loses
    // -(w RW)² / 2 beyond it on each side.
    TEST(FrtbIndex, Curvature)
    {
        const Index x = weighted({0.4}, 5);
        const auto square = [](Real move)
        { return 0.5 * (1.0 + move) * (1.0 + move); };
        const std::vector<CurvatureExposure> k = look_through_curvature(basel, x, 0.5, 1.0, square);
        ASSERT_EQ(k.size(), 5u);
        for (std::size_t i = 0; i < k.size(); ++i)
        {
            const Real shock = x.constituents[i].weight * (x.constituents[i].bucket == "6" ? 0.35 : 0.40);
            EXPECT_NEAR(k[i].up, -0.5 * shock * shock, 1e-15);
            EXPECT_NEAR(k[i].down, -0.5 * shock * shock, 1e-15);
            EXPECT_EQ(k[i].name, x.constituents[i].name);
        }
        for (const CurvatureExposure &e : look_through_curvature(basel, x, 3.0, 3.0, [](Real move)
                                                                 { return 3.0 * (1.0 + move); }))
            EXPECT_NEAR(e.up, 0.0, 1e-15);
    }

    // MAR22.5 FAQ1; Art. 325v(3); US § .205(d)(3)(i).
    TEST(FrtbIndex, DefaultOfOneConstituentAtATime)
    {
        const Index shares = weighted({0.4}, 5);
        // 1,000 held in the index: each name costs its share of it.
        const auto held = [](const IndexConstituent &c, Real loss)
        { return 1000.0 * (1.0 - c.weight * loss); };
        const std::vector<DefaultExposure> x = look_through_default(basel, shares, 1000.0, 1.0, held);
        ASSERT_EQ(x.size(), 5u);
        EXPECT_EQ(x[0].seniority, Seniority::Equity);
        EXPECT_NEAR(gross_jump_to_default(basel, x[0]), 400.0, 1e-12);
        EXPECT_NEAR(default_charge(basel, x).requirement, 0.15 * 1000.0, 1e-10);
        // A short of one of the names offsets its share.
        std::vector<DefaultExposure> book = x;
        DefaultExposure share;
        share.obligor = "N0";
        share.quality = "UNRATED";
        share.seniority = Seniority::Equity;
        share.instrument = DefaultInstrument::Equity;
        share.value = -400.0;
        book.push_back(share);
        EXPECT_NEAR(default_charge(basel, book).requirement, 0.15 * 600.0, 1e-10);
        // A put bought on the index gains on a default: a short exposure.
        const auto put = [](const IndexConstituent &c, Real loss)
        { return std::max(1000.0 - 1000.0 * (1.0 - c.weight * loss), 0.0) + 10.0; };
        EXPECT_NEAR(gross_jump_to_default(basel, look_through_default(basel, shares, 10.0, 1.0, put)[0]), -400.0, 1e-12);

        // Senior debt: no recovery in Basel, 75 % lost in the US.
        Index credit = shares;
        credit.risk_class = RiskClass::CsrNonSecuritisation;
        EXPECT_NEAR(gross_jump_to_default(basel, look_through_default(basel, credit, 1000.0, 1.0, held)[0]), 400.0, 1e-12);
        for (IndexConstituent &c : credit.constituents)
            c.quality = "SPECULATIVE";
        EXPECT_NEAR(gross_jump_to_default(us, look_through_default(us, credit, 1000.0, 1.0, held)[0]), 300.0, 1e-12);
        EXPECT_NEAR(gross_jump_to_default(us, look_through_default(us, shares, 1000.0, 1.0, held)[0]), 400.0, 1e-12);
    }

    TEST(FrtbIndex, MalformedIndices)
    {
        Index x = equity_index(20);
        x.constituents[0].weight = 0.1;
        refused([&]
                { index_bucket(basel, x); }, "not to 1");
        x = equity_index(20);
        x.constituents[3].bucket = "14";
        refused([&]
                { index_bucket(basel, x); }, "no EQUITY bucket '14'");
        x = equity_index(20);
        x.constituents.clear();
        refused([&]
                { single_name_refusal(basel, x); }, "not known");
        x = equity_index(20);
        x.constituents[0].weight = -0.05;
        refused([&]
                { single_name_refusal(us, x); }, "positive weight");
        x = equity_index(20);
        x.risk_class = RiskClass::Fx;
        refused([&]
                { single_name_refusal(basel, x); }, "not of FX");
    }

    // MAR21.35 to 21.37; Art. 325j, 104(8), 495o(1); UK Art. 325j; US § .205(e).
    TEST(FrtbFund, Treatments)
    {
        const std::vector<T> whole{T::LookThrough}, part{T::PartialLookThrough}, none{T::BankingBook},
            followed{T::MandatePortfolio, T::OtherSectorEquity};
        for (const RuleSet *r : {&basel, &eu, &relief, &uk, &us})
            EXPECT_EQ(fund_treatments(*r, {1.0}), whole) << r->name;

        const FundFacts half{0.5, false, 0.0, true, true}, less{0.49, false, 0.0, true, true}, blind{0.0};
        EXPECT_EQ(fund_treatments(basel, half), followed);
        EXPECT_EQ(fund_treatments(eu, half), followed);
        // Art. 495o(1): institutions "may look through".
        EXPECT_EQ(fund_treatments(relief, half), (std::vector<T>{T::PartialLookThrough, T::MandatePortfolio, T::OtherSectorEquity}));
        EXPECT_EQ(fund_treatments(relief, less), followed);
        EXPECT_EQ(fund_treatments(uk, half), part);
        EXPECT_EQ(fund_treatments(uk, less), (std::vector<T>{T::MandatePortfolio, T::ThirdPartyWeight, T::OtherSectorEquity}));
        EXPECT_EQ(fund_treatments(us, less), part);
        for (const RuleSet *r : {&basel, &eu, &relief, &uk})
        {
            EXPECT_EQ(fund_treatments(*r, blind), none);
            EXPECT_EQ(fund_treatments(*r, {0.0, false, 0.0, true, false}), none);
            EXPECT_EQ(fund_treatments(*r, {0.0, false, 0.0, false, true}), none);
            // Below 1 %, in absolute value.
            EXPECT_EQ(fund_treatments(*r, {0.0, true, -0.0099}), std::vector<T>{T::TrackedIndex});
            EXPECT_EQ(fund_treatments(*r, {0.0, true, 0.01}), none);
            EXPECT_EQ(fund_treatments(*r, {0.0, true, -0.02}), none);
        }
        EXPECT_EQ(fund_treatments(us, blind), std::vector<T>{T::OtherSectorEquity});
        EXPECT_EQ(fund_treatments(us, {0.0, true, 0.02}), (std::vector<T>{T::TrackedIndex, T::OtherSectorEquity}));
        // US § .205(e)(3): for what cannot be looked through; elsewhere a choice.
        EXPECT_EQ(fund_treatments(us, {1.0, true, 0.0}), whole);
        EXPECT_EQ(fund_treatments(eu, {1.0, true, 0.0}), (std::vector<T>{T::LookThrough, T::TrackedIndex}));
        EXPECT_THROW(fund_treatments(basel, {1.1}), InvalidInput);
        EXPECT_THROW(fund_treatments(basel, {std::nan("")}), InvalidInput);
    }

    // MAR21.36(3), 22.8; Art. 325j(1)(b)(i), (1a); US § .205(e)(3)(iii).
    TEST(FrtbFund, AsOneShare)
    {
        struct Case
        {
            const RuleSet *rules;
            Real weight;
            bool sensitivities_apart, default_apart;
        };
        for (const Case &c : {Case{&basel, 0.15, false, true}, {&eu, 0.15, true, true}, {&relief, 0.15, true, true}, {&uk, 0.15, false, false}, {&us, 0.50, false, false}})
        {
            const FundAsEquity x = fund_as_equity(*c.rules, "FUND", 1000.0);
            EXPECT_NEAR(equity_delta(*c.rules, {x.delta}), 700.0, 1e-12) << c.rules->name; // bucket 11: 70 %
            EXPECT_NEAR(default_charge(*c.rules, {x.exposure}).requirement, 1000.0 * c.weight, 1e-12) << c.rules->name;
            EXPECT_EQ(x.sensitivities_apart, c.sensitivities_apart) << c.rules->name;
            EXPECT_EQ(x.default_apart, c.default_apart) << c.rules->name;
        }
        EXPECT_THROW(fund_as_equity(basel, "", 1.0), InvalidInput);
    }

    // MAR22.8: defaulted first, then CCC, B and BB.
    TEST(FrtbFund, WeightFromTheMandate)
    {
        EXPECT_DOUBLE_EQ(fund_default_weight(basel, {}), 0.15);
        EXPECT_NEAR(fund_default_weight(basel, {{"DEFAULTED", 0.1}, {"CCC", 0.3}}), 0.1 + 0.15 + 0.6 * 0.15, 1e-15);
        // The limits add up to more than the fund: B gets what is left.
        EXPECT_NEAR(fund_default_weight(basel, {{"B", 1.0}, {"CCC", 0.6}, {"BB", 1.0}}), 0.3 + 0.4 * 0.3, 1e-15);
        refused([]
                { fund_default_weight(basel, {{"A", 0.5}}); }, "DEFAULTED, CCC, B and BB");
        refused([]
                { fund_default_weight(eu, {{"CCC", 0.5}}); }, "from its mandate");
    }

} // namespace quantModeling
