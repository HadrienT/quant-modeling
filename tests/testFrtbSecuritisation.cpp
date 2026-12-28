#include <gtest/gtest.h>

#include "quantModeling/risk/regulatory/frtb_sbm.hpp"
#include "quantModeling/risk/regulatory/frtb_securitisation.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>
#include <random>

// Securitisations in the FRTB standardised approach (blueprint/wp/37-frtb-sa.md
// §14): the two credit spread classes (MAR21.58 to 21.71), the banking book's
// weights (CRE40 to CRE44) and the two default risk charges (MAR22.27 to 22.45).
// Figures worked by hand from the texts; a second writing of the formulas is
// compared in api/tests/test_frtb_securitisation_reference.py.

namespace quantModeling
{
    namespace
    {
        using namespace frtb;

        const RuleSet &basel = basel_mar21();
        const RuleSet &eu = eu_crr();
        const RuleSet &uk = uk_pra_2027();
        const RuleSet &us = us_final_2028();
        constexpr auto NonCtp = RiskClass::CsrSecuritisationNonCtp;
        constexpr auto Ctp = RiskClass::CsrSecuritisationCtp;

        Sensitivity spread(RiskClass c, const std::string &bucket, const std::string &name, Real amount = 1.0,
                           Time tenor = 5.0, Factor f = Factor::Bond)
        {
            return {c, Measure::Delta, bucket, f, name, tenor, 0.0, "", false, amount};
        }
        Sensitivity vega(RiskClass c, const std::string &bucket, const std::string &name, Real amount, Time maturity = 1.0)
        {
            return {c, Measure::Vega, bucket, Factor::None, name, maturity, 0.0, "", false, amount};
        }
        const ClassCharges charges(const RuleSet &r, const std::vector<Sensitivity> &s,
                                   const std::vector<CurvatureExposure> &x = {})
        {
            RiskClass c = s.empty() ? x.front().risk_class : s.front().risk_class;
            return capital(r, "EUR", s, x).of(Scenario::Medium).of(c);
        }
        Real delta(const RuleSet &r, const std::vector<Sensitivity> &s)
        {
            return charges(r, s).delta.value;
        }
        /// sqrt(x² + y² + 2 ρ x y)
        Real pair(Real rho, Real x, Real y)
        {
            return std::sqrt(x * x + y * y + 2.0 * rho * x * y);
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
    } // namespace

    // MAR21.59, Table 6; Art. 325ak, Table 6; US § .209(b)(3)(ii), Table 5.
    TEST(FrtbSecuritisationSpreads, WeightsOfTheCorrelationTradingPortfolio)
    {
        const std::vector<Real> of_basel{4, 4, 8, 5, 4, 3, 2, 6, 13, 13, 16, 10, 12, 12, 12, 13};
        const std::vector<Real> of_eu{4, 4, 4, 8, 5, 4, 3, 2, 3, 6, 13, 13, 16, 10, 12, 12, 12, 13};
        const std::vector<Real> of_us{4, 4, 8, 5, 4, 3, 2, 13, 13, 16, 10, 12, 12, 12, 16, 13};
        for (const auto &[rules, weights] : {std::pair{&basel, &of_basel}, {&uk, &of_basel}, {&eu, &of_eu}, {&us, &of_us}})
        {
            ASSERT_EQ(rules->csr_ctp.buckets.size(), weights->size());
            for (std::size_t i = 0; i < weights->size(); ++i)
                EXPECT_NEAR(delta(*rules, {spread(Ctp, std::to_string(i + 1), "X", 100.0)}), (*weights)[i], 1e-12)
                    << rules->name << " " << i + 1;
        }
    }

    // MAR21.64 to 21.67; Art. 325am, Table 7; US § .209(b)(4)(ii), Table 7.
    TEST(FrtbSecuritisationSpreads, WeightsOfTheOtherTranches)
    {
        const std::vector<Real> products{0.9, 1.5, 2.0, 2.0, 0.8, 1.2, 1.2, 1.4,
                                         1.125, 1.875, 2.5, 2.5, 1.0, 1.5, 1.5, 1.75,
                                         1.575, 2.625, 3.5, 3.5, 1.4, 2.1, 2.1, 2.45, 3.5};
        std::vector<Real> printed = products;
        printed[8] = 1.13;
        printed[9] = 1.88;
        printed[16] = 1.58;
        printed[17] = 2.63;
        for (const auto &[rules, weights] : {std::pair{&basel, &products}, {&eu, &products}, {&uk, &products}, {&us, &printed}})
        {
            ASSERT_EQ(rules->csr_non_ctp.buckets.size(), 25u);
            for (std::size_t i = 0; i < 25; ++i)
                EXPECT_NEAR(delta(*rules, {spread(NonCtp, std::to_string(i + 1), "X", 100.0)}), (*weights)[i], 1e-12)
                    << rules->name << " " << i + 1;
        }
    }

    // MAR21.60 (99.00 %), 21.61; Art. 325al.
    TEST(FrtbSecuritisationSpreads, CorrelationsOfTheCorrelationTradingPortfolio)
    {
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
        {
            const Sensitivity x = spread(Ctp, "3", "X");
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(Ctp, "3", "X", 1.0, 5.0, Factor::Cds)), 0.99);
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(Ctp, "3", "X", 1.0, 10.0)), 0.65);
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(Ctp, "3", "Y")), 0.35);
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(Ctp, "3", "Y", 1.0, 10.0, Factor::Cds)), 0.35 * 0.65 * 0.99);
            EXPECT_DOUBLE_EQ(vega_correlation(*r, vega(Ctp, "3", "X", 1.0), vega(Ctp, "3", "Y", 1.0)), 0.35);
        }
        // The class next to it keeps its own basis.
        EXPECT_DOUBLE_EQ(delta_correlation(basel, spread(RiskClass::CsrNonSecuritisation, "3", "X"),
                                           spread(RiskClass::CsrNonSecuritisation, "3", "X", 1.0, 5.0, Factor::Cds)),
                         0.999);
        // Sovereigns and financials: 10 %, half of it across qualities.
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(basel, Ctp, "1", "3"), 0.10);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(basel, Ctp, "1", "11"), 0.05);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(eu, Ctp, "1", "13"), 0.05);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(us, Ctp, "1", "10"), 0.05);
        // US: speculative and sub-speculative sovereigns, one sector and one category.
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(us, Ctp, "8", "15"), 1.0);
        EXPECT_DOUBLE_EQ(cross_bucket_correlation(us, Ctp, "1", "15"), 0.5);
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
        {
            const std::string other = r->name == "EU" ? "18" : "16";
            EXPECT_DOUBLE_EQ(cross_bucket_correlation(*r, Ctp, "1", other), 0.0);
            EXPECT_NEAR(delta(*r, {spread(Ctp, other, "X"), spread(Ctp, other, "Y", -1.0)}), 0.26, 1e-15);
        }
    }

    // MAR21.68 to 21.71; Art. 325an, 325ao; US § .209(b)(4)(iii), (iv).
    TEST(FrtbSecuritisationSpreads, CorrelationsOfTheOtherTranches)
    {
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
        {
            const Sensitivity x = spread(NonCtp, "4", "X");
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(NonCtp, "4", "X", 1.0, 5.0, Factor::Cds)), 0.999);
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(NonCtp, "4", "X", 1.0, 3.0)), 0.80);
            EXPECT_DOUBLE_EQ(delta_correlation(*r, x, spread(NonCtp, "4", "Y")), 0.40);
            EXPECT_NEAR(delta(*r, {x, spread(NonCtp, "4", "Y")}), pair(0.40, 0.02, 0.02), 1e-15);
            for (const char *b : {"1", "12", "20", "25"}) // 4, 12 and 20 are all commercial mortgages
                EXPECT_DOUBLE_EQ(cross_bucket_correlation(*r, NonCtp, "4", b), 0.0);
            // Curvature: 40 % squared.
            const CurvatureExposure loss{NonCtp, "4", "X", 3.0, -1.0};
            CurvatureExposure other = loss;
            other.name = "Y";
            EXPECT_NEAR(charges(*r, {}, {loss, other}).curvature.value, pair(0.16, 3.0, 3.0), 1e-14);
            EXPECT_DOUBLE_EQ(curvature_risk_weight(*r, "EUR", NonCtp, "4"), 0.02);
        }
    }

    // MAR21.71, Art. 325ao(2): a simple sum; US § .209(b)(4)(iv): 0 % like the others.
    TEST(FrtbSecuritisationSpreads, TheOtherSectorOfTranchesIsAddedExceptInTheUs)
    {
        const std::vector<Sensitivity> s{spread(NonCtp, "1", "X", 100.0), spread(NonCtp, "2", "Y", -100.0),
                                         spread(NonCtp, "25", "Z", 100.0), spread(NonCtp, "25", "T", -100.0)};
        const Real rest = pair(0.0, 0.9, 1.5);
        for (const RuleSet *r : {&basel, &eu, &uk})
            EXPECT_NEAR(delta(*r, s), rest + 7.0, 1e-14) << r->name;
        EXPECT_NEAR(delta(us, s), pair(0.0, rest, 7.0), 1e-14);

        const std::vector<Sensitivity> v{vega(NonCtp, "1", "X", 3.0), vega(NonCtp, "25", "Z", 4.0)};
        EXPECT_NEAR(charges(basel, v).vega.value, 7.0, 1e-15);
        EXPECT_NEAR(charges(us, v).vega.value, 5.0, 1e-15);
        const std::vector<CurvatureExposure> x{{NonCtp, "1", "X", 3.0, 0.0}, {NonCtp, "25", "Z", 4.0, 0.0}};
        EXPECT_NEAR(charges(basel, {}, x).curvature.value, 7.0, 1e-15);
        EXPECT_NEAR(charges(us, {}, x).curvature.value, 5.0, 1e-15);
        // Every bucket is still in the result.
        EXPECT_EQ(charges(basel, v).vega.buckets.size(), 2u);
        // The non-securitisations have a root with 0 % instead (MAR21.57).
        EXPECT_NEAR(delta(basel, {spread(RiskClass::CsrNonSecuritisation, "3", "X", 60.0), spread(RiskClass::CsrNonSecuritisation, "16", "Y", 100.0 / 3.0)}),
                    5.0, 1e-14);
    }

    // The classes add up (MAR21.7(1)): a tranche does not hedge a name.
    TEST(FrtbSecuritisationSpreads, NoOffsetBetweenTheCreditClasses)
    {
        const Capital k = capital(basel, "EUR",
                                  {spread(RiskClass::CsrNonSecuritisation, "3", "X", 100.0), spread(Ctp, "3", "X", -100.0),
                                   spread(NonCtp, "3", "X", -100.0)},
                                  {});
        EXPECT_NEAR(k.requirement, 5.0 + 8.0 + 2.0, 1e-13);
    }

    TEST(FrtbSecuritisationSpreads, WhatTheClassesDoNotHave)
    {
        refused([]
                { delta(basel, {spread(Ctp, "17", "X")}); }, "no CSR_SEC_CTP bucket '17'");
        refused([]
                { delta(eu, {spread(Ctp, "19", "X")}); }, "no CSR_SEC_CTP bucket '19'");
        refused([]
                { delta(basel, {spread(NonCtp, "26", "X")}); }, "no CSR_SEC_NON_CTP bucket '26'");
        refused([]
                { delta(basel, {spread(NonCtp, "1", "")}); }, "names no tranche");
        refused([]
                { delta(basel, {spread(NonCtp, "1", "X", 1.0, 2.0)}); }, "prescribed tenors");
        Sensitivity covered = spread(Ctp, "8", "X");
        covered.best_quality_covered_bond = true;
        refused([&]
                { delta(basel, {covered}); }, "covered bond of the best quality");
        refused([]
                { capital(basel, "EUR", {}, {{NonCtp, "1", "", 1.0, 1.0}}); }, "no name");
        EXPECT_THROW(credit_rules(basel, RiskClass::Equity), InvalidInput);
    }

    // CRE41.8, 41.11 to 41.13: K = 8 %, p = 1, a = -12.5.
    TEST(FrtbTrancheWeight, StandardisedByHand)
    {
        const SecuritisedPool pool{0.08};
        // [10 %, 20 %]: (e^{-0.25} - e^{-1.5}) / 1.25 = 0.4445365
        EXPECT_NEAR(standardised_tranche_weight(basel, {0.10, 0.20}, pool), 12.5 * 0.444536498, 1e-8);
        // [0, 16 %]: half under K, half over it with (1 - e^{-1}) / 1
        EXPECT_NEAR(standardised_tranche_weight(eu, {0.0, 0.16}, pool), 12.5 * (0.5 + 0.5 * 0.632120559), 1e-8);
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(uk, {0.0, 0.08}, pool), 12.5);
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(basel, {0.03, 0.05}, pool), 12.5);
        // US: p = 0.5, a = -25: (e^{-0.5} - e^{-3}) / 2.5
        EXPECT_NEAR(standardised_tranche_weight(us, {0.10, 0.20}, pool), 12.5 * (0.606530660 - 0.049787068) / 2.5, 1e-8);
        // W = 10 %: K_A = 0.9 x 8 % + 5 % = 12.2 %
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(basel, {0.05, 0.122}, {0.08, 0.10}), 12.5);
        EXPECT_LT(standardised_tranche_weight(basel, {0.05, 0.123}, {0.08, 0.10}), 12.5);
        // 4 % of the pool unknown: K_A = 0.96 x 8 % + 4 % = 11.68 %; over 5 %, 1250 %.
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(basel, {0.05, 0.1168}, {0.08, 0.0, 0.04}), 12.5);
        EXPECT_LT(standardised_tranche_weight(basel, {0.05, 0.1169}, {0.08, 0.0, 0.04}), 12.5);
        EXPECT_LT(standardised_tranche_weight(basel, {0.9, 1.0}, {0.08, 0.0, 0.05}), 12.5);
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(basel, {0.9, 1.0}, {0.08, 0.0, 0.0501}), 12.5);
    }

    // CRE41.15, 41.18, 41.21, 41.22; Art. 261(1), 262, 269(1); US § .133(a)(4), (5).
    TEST(FrtbTrancheWeight, FloorsAndSupervisoryParameter)
    {
        const SecuritisedPool pool{0.08};
        const Tranche top{0.6, 1.0, true}, simple{0.6, 1.0, true, true}, again{0.6, 1.0, true, false, true};
        for (const RuleSet *r : {&basel, &eu, &uk})
        {
            EXPECT_DOUBLE_EQ(standardised_tranche_weight(*r, top, pool), 0.15);
            EXPECT_DOUBLE_EQ(standardised_tranche_weight(*r, simple, pool), 0.10);
            EXPECT_DOUBLE_EQ(standardised_tranche_weight(*r, {0.6, 1.0, false, true}, pool), 0.15);
            EXPECT_DOUBLE_EQ(standardised_tranche_weight(*r, again, pool), 1.0);
            // p = 0.5 is what the US gives to any securitisation.
            EXPECT_DOUBLE_EQ(standardised_tranche_weight(*r, {0.1, 0.2, false, true}, pool),
                             standardised_tranche_weight(us, {0.1, 0.2}, pool));
            // p = 1.5: a = -25/3
            EXPECT_NEAR(standardised_tranche_weight(*r, {0.10, 0.20, false, false, true}, pool),
                        12.5 * (std::exp(-0.5 / 3.0) - std::exp(-1.0)) / (2.5 / 3.0), 1e-12);
        }
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(us, top, pool), 0.20);
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(us, again, pool), 1.0);
        refused([&]
                { standardised_tranche_weight(us, simple, pool); }, "no simple securitisation");
        refused([&]
                { standardised_tranche_weight(us, top, {0.08, 0.0, 0.01}); }, "unknown delinquency");
        for (const RuleSet *r : {&basel, &eu, &uk})
            refused([&]
                    { standardised_tranche_weight(*r, again, {0.08, 0.01}); }, "W is 0");
        // US § .133(b)(1): the other assets of the pool may be. K_A = 0.8 x 8 % + 10 %.
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(us, {0.1, 0.164, false, false, true}, {0.08, 0.20}), 12.5);
        EXPECT_LT(standardised_tranche_weight(us, {0.1, 0.165, false, false, true}, {0.08, 0.20}), 12.5);
    }

    // CRE44.17, 44.28; Art. 259(1), 260.
    TEST(FrtbTrancheWeight, InternalRatingsBased)
    {
        // The weight of [10 %, 20 %] over K = 6 % for a given p.
        const auto expected = [](Real p)
        { return 12.5 * p * 0.06 * (std::exp(-0.04 / (p * 0.06)) - std::exp(-0.14 / (p * 0.06))) / 0.10; };
        struct Case
        {
            bool senior, retail;
            Real n, p;
        };
        const std::vector<Case> cases{
            {true, false, 25.0, 0.55 * 0.9 + 3.56 / 25.0 - 1.85 * 0.06 + 0.07},
            {true, false, 24.0, 0.11 + 2.61 / 24.0 - 2.91 * 0.06 + 0.68 * 0.9 + 0.07},
            {false, false, 25.0, 0.16 + 2.87 / 25.0 - 1.03 * 0.06 + 0.21 * 0.9 + 0.07},
            {false, false, 24.0, 0.22 + 2.35 / 24.0 - 2.46 * 0.06 + 0.48 * 0.9 + 0.07},
            {true, true, 24.0, -7.48 * 0.06 + 0.71 * 0.9 + 0.24},
            {false, true, 1000.0, -5.78 * 0.06 + 0.55 * 0.9 + 0.27},
        };
        for (const RuleSet *r : {&basel, &eu, &uk})
            for (const Case &c : cases)
            {
                const SecuritisedPool pool{0.06, 0.0, 0.0, c.n, 0.9, c.retail};
                ASSERT_GT(c.p, 0.3);
                EXPECT_NEAR(internal_tranche_weight(*r, {0.10, 0.20, c.senior}, pool), expected(c.p), 1e-12);
                EXPECT_NEAR(internal_tranche_weight(*r, {0.10, 0.20, c.senior, true}, pool),
                            std::max(expected(std::max(0.3, 0.5 * c.p)), c.senior ? 0.10 : 0.15), 1e-12);
            }
        // p is not under 0.3.
        EXPECT_NEAR(internal_tranche_weight(basel, {0.10, 0.20, true}, {0.06, 0.0, 0.0, 50.0, 0.45}), expected(0.3), 1e-12);
        const SecuritisedPool pool{0.06, 0.0, 0.0, 50.0, 0.45};
        refused([&]
                { internal_tranche_weight(us, {0.1, 0.2}, pool); }, "no internal ratings-based approach");
        refused([&]
                { internal_tranche_weight(basel, {0.1, 0.2, false, false, true}, pool); }, "standardised approach");
        refused([&]
                { internal_tranche_weight(basel, {0.1, 0.2}, {0.06}); }, "effective number");
        refused([&]
                { internal_tranche_weight(basel, {0.1, 0.2}, {0.06, 0.01, 0.0, 50.0, 0.45}); }, "delinquent share");
    }

    // UK Securitisation (CRR) Part, Art. 261(1) and 262, as of 1 January 2027.
    TEST(FrtbTrancheWeight, TheUkTakesPFromThePoolIfTheBankChooses)
    {
        const auto weight = [](Real n, Real lgd, bool simple, bool from_pool)
        { return standardised_tranche_weight(uk, {0.10, 0.20, false, simple}, {0.08, 0.0, 0.0, n, lgd, false, from_pool ? 1.0 : SecuritisedPool::absent}, from_pool); };
        const auto expected = [](Real p)
        { return 12.5 * p * 0.08 * (std::exp(-0.02 / (p * 0.08)) - std::exp(-0.12 / (p * 0.08))) / 0.10; };
        // 0.16 + 2.87/100 - 1.03 x 8 % + 0.21 x 100 % + 0.07 = 0.3863: bounded at 0.5
        EXPECT_NEAR(weight(100.0, 1.0, false, true), expected(0.5), 1e-12);
        // 0.22 + 2.35/10 - 2.46 x 8 % + 0.48 x 75 % + 0.07 = 0.6882
        EXPECT_NEAR(weight(10.0, 0.75, false, true), expected(0.6882), 1e-12);
        EXPECT_NEAR(weight(10.0, 0.75, true, true), expected(0.3441), 1e-12);
        EXPECT_NEAR(weight(2.0, 1.0, false, true), expected(1.0), 1e-12);
        EXPECT_NEAR(weight(100.0, 0.2, true, true), expected(0.3), 1e-12);
        EXPECT_NEAR(weight(2.0, 1.0, true, true), expected(0.5), 1e-12);
        EXPECT_NEAR(weight(10.0, 0.75, false, false), expected(1.0), 1e-12);
        for (const RuleSet *r : {&basel, &eu, &us})
            refused([&]
                    { standardised_tranche_weight(*r, {0.1, 0.2}, {0.08, 0.0, 0.0, 10.0, 0.75, false, 1.0}, true); }, "prescribes p");
        // Five years: 0.16 + 2.87/50 - 1.03 x 8 % + 0.21 x 80 % + 0.07 x 5 = 0.653,
        // against 0.5, the bound, at one.
        const SecuritisedPool pool{0.08, 0.0, 0.0, 50.0, 0.8, false, 5.0};
        EXPECT_NEAR(standardised_tranche_weight(uk, {0.10, 0.20}, pool, true), expected(0.653), 1e-12);
        for (const Real years : {0.9, 5.1, SecuritisedPool::absent})
            refused([&]
                    { standardised_tranche_weight(uk, {0.1, 0.2}, {0.08, 0.0, 0.0, 50.0, 0.8, false, years}, true); }, "one to five years");
        refused([&]
                { standardised_tranche_weight(uk, {0.1, 0.2}, pool); }, "counts only for p from the pool");
        refused([&]
                { internal_tranche_weight(uk, {0.1, 0.2}, pool); }, "the maturity is one year");
    }

    // CRE42.2 to 42.7 and 42.12 to 42.14; Art. 263, 264.
    TEST(FrtbTrancheWeight, ExternalRatingsBased)
    {
        const std::vector<std::string> letters{"AAA", "AA+", "AA", "AA-", "A+", "A", "A-", "BBB+", "BBB", "BBB-", "BB+", "BB", "BB-", "B+", "B", "B-", "CCC", "BELOW_CCC"};
        const std::vector<std::vector<Real>> percent{
            {15, 15, 25, 30, 40, 50, 60, 75, 90, 120, 140, 160, 200, 250, 310, 380, 460, 1250},
            {15, 15, 30, 40, 60, 80, 120, 170, 220, 330, 470, 620, 750, 900, 1050, 1130, 1250, 1250},
            {10, 10, 15, 15, 20, 30, 35, 45, 55, 70, 120, 135, 170, 225, 280, 340, 415, 1250},
            {15, 15, 15, 25, 35, 60, 95, 150, 180, 270, 405, 535, 645, 810, 945, 1015, 1250, 1250},
        };
        for (std::size_t i = 0; i < letters.size(); ++i)
        {
            const std::string step = i < 17 ? "CQS" + std::to_string(i + 1) : "OTHER";
            for (const auto &[r, rating] : {std::pair{&basel, letters[i]}, {&eu, step}, {&uk, step}})
                for (const bool simple : {false, true})
                {
                    const Real senior = percent[simple ? 2 : 0][i] / 100.0, thin = percent[simple ? 3 : 1][i] / 100.0;
                    EXPECT_DOUBLE_EQ(external_tranche_weight(*r, {0.1, 0.9, true, simple}, rating), senior) << rating;
                    // A thickness of 10 %, then of 60 %, read as 50 %.
                    EXPECT_DOUBLE_EQ(external_tranche_weight(*r, {0.1, 0.2, false, simple}, rating),
                                     std::max({thin * 0.9, senior, 0.15}))
                        << rating;
                    EXPECT_DOUBLE_EQ(external_tranche_weight(*r, {0.1, 0.7, false, simple}, rating),
                                     std::max({thin * 0.5, senior, 0.15}))
                        << rating;
                }
        }
        const Tranche t{0.1, 0.2, true}, simple{0.1, 0.2, true, true};
        for (const auto &[rating, weight, stc] : {std::tuple{"A-1", 0.15, 0.10}, {"A-2", 0.50, 0.30}, {"A-3", 1.00, 0.60}, {"OTHER", 12.5, 12.5}})
        {
            EXPECT_DOUBLE_EQ(external_tranche_weight(basel, t, rating, true), weight);
            EXPECT_DOUBLE_EQ(external_tranche_weight(basel, simple, rating, true), stc);
        }
        EXPECT_DOUBLE_EQ(external_tranche_weight(eu, simple, "CQS2", true), 0.30);
        refused([&]
                { external_tranche_weight(us, t, "AAA"); }, "no external ratings-based approach");
        refused([&]
                { external_tranche_weight(eu, t, "AAA"); }, "no rating 'AAA'");
        refused([&]
                { external_tranche_weight(basel, {0.1, 0.2, true, false, true}, "AAA"); }, "standardised approach");
    }

    // The weight of a tranche is the average, over its thickness, of what each
    // slice of the pool is charged: cutting it changes nothing before the floor.
    TEST(FrtbTrancheWeight, IsAdditiveAcrossTheStructure)
    {
        RuleSet r = basel;
        r.securitisation.floor = 0.0;
        std::mt19937 rng(37);
        std::uniform_real_distribution<Real> u(0.0, 1.0);
        for (int i = 0; i < 200; ++i)
        {
            const SecuritisedPool pool{0.01 + 0.3 * u(rng), 0.1 * u(rng)};
            std::vector<Real> cuts{0.0, 1.0, u(rng), u(rng), u(rng), u(rng)};
            std::sort(cuts.begin(), cuts.end());
            Real sum = 0.0;
            for (std::size_t j = 1; j < cuts.size(); ++j)
                if (cuts[j] > cuts[j - 1])
                    sum += (cuts[j] - cuts[j - 1]) * standardised_tranche_weight(r, {cuts[j - 1], cuts[j]}, pool);
            const Real whole = standardised_tranche_weight(r, {0.0, 1.0}, pool);
            EXPECT_NEAR(sum, whole, 1e-11);
            // At least the capital of the pool, which a tranching cannot reduce.
            EXPECT_GE(whole, 12.5 * pool.capital_charge);
        }
    }

    TEST(FrtbTrancheWeight, IsMonotonicAndContinuous)
    {
        Real previous = 12.5;
        for (int i = 0; i < 100; ++i) // more subordination, less weight
        {
            const Real a = 0.01 * i;
            const Real weight = standardised_tranche_weight(basel, {a, a + 0.01}, {0.08});
            EXPECT_LE(weight, previous);
            previous = weight;
        }
        previous = 0.15;
        for (int i = 0; i <= 100; ++i) // a worse pool, more weight
        {
            const Real weight = standardised_tranche_weight(basel, {0.10, 0.20}, {0.01 * i});
            EXPECT_GE(weight, previous);
            previous = weight;
        }
        // Without thickness: 12.5 e^{a u}, the limit of a thin tranche.
        const Real limit = standardised_tranche_weight(uk, {0.10, 0.10}, {0.08});
        EXPECT_NEAR(limit, 12.5 * std::exp(-0.25), 1e-12);
        EXPECT_NEAR(standardised_tranche_weight(uk, {0.10, 0.10 + 1e-9}, {0.08}), limit, 1e-6);
        // On each side of A = K and of D = K.
        EXPECT_NEAR(standardised_tranche_weight(basel, {0.08 - 1e-9, 0.2}, {0.08}),
                    standardised_tranche_weight(basel, {0.08 + 1e-9, 0.2}, {0.08}), 1e-6);
        EXPECT_NEAR(standardised_tranche_weight(basel, {0.0, 0.08 + 1e-9}, {0.08}), 12.5, 1e-6);
        EXPECT_DOUBLE_EQ(standardised_tranche_weight(basel, {0.0, 0.1}, {0.0}), 0.15);
    }

    // CRE40.50, 40.51; Art. 267(1), (4); US § .132(k).
    TEST(FrtbTrancheWeight, CapOfTheSeniorTranche)
    {
        const Tranche top{0.2, 1.0, true};
        EXPECT_DOUBLE_EQ(senior_tranche_cap(basel, top, 0.60, 0.35), 0.35);
        EXPECT_DOUBLE_EQ(senior_tranche_cap(eu, top, 0.15, 0.10), 0.10); // under the floor
        EXPECT_DOUBLE_EQ(senior_tranche_cap(uk, top, 0.15, 0.35), 0.15);
        EXPECT_DOUBLE_EQ(senior_tranche_cap(us, top, 0.60, 0.10), 0.20);
        refused([]
                { senior_tranche_cap(basel, {0.1, 0.2}, 0.6, 0.3); }, "senior tranche");
        refused([]
                { senior_tranche_cap(basel, {0.1, 1.0, true, false, true}, 1.6, 0.3); }, "senior tranche");
    }

    TEST(FrtbTrancheWeight, MalformedTranches)
    {
        for (const Tranche &t : {Tranche{0.2, 0.1}, Tranche{-0.1, 0.1}, Tranche{0.1, 1.1}, Tranche{0.0, 0.0},
                                 Tranche{0.1, 0.2, false, true, true}, Tranche{std::nan(""), 0.1}})
            EXPECT_THROW(standardised_tranche_weight(basel, t, {0.08}), InvalidInput);
        for (const SecuritisedPool &p : {SecuritisedPool{8.0}, SecuritisedPool{-0.1}, SecuritisedPool{0.08, 1.1}, SecuritisedPool{std::nan("")}})
            EXPECT_THROW(standardised_tranche_weight(basel, {0.1, 0.2}, p), InvalidInput);
    }

    // MAR22.38, Art. 325ac(3): the second to default of a basket of five.
    TEST(FrtbSecuritisationDefault, NthToDefault)
    {
        const auto [a, d] = nth_to_default_points(2, 5);
        EXPECT_DOUBLE_EQ(a, 0.2);
        EXPECT_DOUBLE_EQ(d, 0.4);
        EXPECT_THROW(nth_to_default_points(0, 5), InvalidInput);
        EXPECT_THROW(nth_to_default_points(6, 5), InvalidInput);
    }

    // MAR22.27 to 22.35; Art. 325z, 325aa; US § .210(c).
    TEST(FrtbSecuritisationDefault, OutsideTheCorrelationTradingPortfolio)
    {
        const SecuritisationExposure a{"P1", "A", "RMBS", "EUROPE", 100.0, 5.0, 0.15},
            b{"P1", "B", "RMBS", "EUROPE", -50.0, 5.0, 2.0}, c{"P2", "A", "CLO", "NORTH_AMERICA", 10.0, 5.0, 12.5};
        for (const RuleSet *r : {&basel, &eu, &uk, &us})
        {
            // 8 % of the weight; the weight of 1250 % takes the whole value.
            EXPECT_NEAR(securitisation_default_charge(*r, {a}).requirement, 1.2, 1e-14);
            EXPECT_NEAR(securitisation_default_charge(*r, {c}).requirement, 10.0, 1e-14);
            // Two tranches of a pool do not offset: HBR = 100 / 150.
            const SecuritisationCharge k = securitisation_default_charge(*r, {a, b, c});
            ASSERT_EQ(k.buckets.size(), 2u);
            EXPECT_EQ(k.buckets[0].bucket, "CLO/NORTH_AMERICA");
            EXPECT_EQ(k.buckets[1].bucket, "RMBS/EUROPE");
            EXPECT_NEAR(k.buckets[1].charge.hedge_benefit_ratio, 2.0 / 3.0, 1e-15);
            EXPECT_DOUBLE_EQ(k.buckets[1].charge.requirement, 0.0); // 1.2 - 2/3 x 8 < 0
            EXPECT_NEAR(k.requirement, 10.0, 1e-14);                // no hedge between buckets
            // A short that weighs as much is worth its share only: 1.2 - 2/3 x 0.6.
            SecuritisationExposure light = b;
            light.risk_weight = 0.15;
            EXPECT_NEAR(securitisation_default_charge(*r, {a, light}).requirement, 0.8, 1e-14);
            // The same tranche at two maturities: 100 against 50 x 0.5, then x 0.25.
            SecuritisationExposure hedge = a;
            hedge.value = -50.0;
            hedge.maturity = 0.5;
            EXPECT_NEAR(securitisation_default_charge(*r, {a, hedge}).requirement, 0.012 * 75.0, 1e-14);
            hedge.maturity = 0.1;
            EXPECT_NEAR(securitisation_default_charge(*r, {a, hedge}).requirement, 0.012 * 87.5, 1e-14);
        }
    }

    TEST(FrtbSecuritisationDefault, MalformedExposures)
    {
        const SecuritisationExposure good{"P", "A", "RMBS", "EUROPE", 100.0, 5.0, 0.15};
        const auto with = [&](auto change)
        {
            SecuritisationExposure x = good;
            change(x);
            return x;
        };
        const auto bad = [&](std::vector<SecuritisationExposure> x, const std::string &why)
        { refused([&]
                  { securitisation_default_charge(basel, x); }, why); };
        bad({with([](auto &x)
                  { x.region = "MARS"; })},
            "unknown region");
        bad({with([](auto &x)
                  { x.asset_class = "BOATS"; })},
            "unknown asset class");
        bad({with([](auto &x)
                  { x.asset_class = "CORPORATE"; })},
            "all the regions");
        bad({with([](auto &x)
                  { x.risk_weight = 15.0; })},
            "12.5 is 1250 %");
        bad({with([](auto &x)
                  { x.risk_weight = std::nan(""); })},
            "12.5 is 1250 %");
        bad({with([](auto &x)
                  { x.maturity = std::nan(""); })},
            "maturity");
        bad({with([](auto &x)
                  { x.tranche = ""; })},
            "names of its pool");
        bad({with([](auto &x)
                  { x.value = std::nan(""); })},
            "not finite");
        bad({good, with([](auto &x)
                        { x.risk_weight = 0.2; })},
            "two weights");
        bad({good, with([](auto &x)
                        { x.region = "ASIA"; })},
            "two buckets");
        EXPECT_NO_THROW(securitisation_default_charge(basel, {with([](auto &x)
                                                                   { x.asset_class = "CORPORATE"; x.region = ""; })}));
    }

    // The example of MAR22.45: +100 in one index and -100 in another give 50.
    TEST(FrtbSecuritisationDefault, TheExampleOfTheCorrelationTradingPortfolio)
    {
        // 15 % of 2000/3 is 100. The ratio is (2000/3) / (2000/3 + 2000/7) = 0.7, and
        // 0.7 x 50 % x 2000/7 = 100.
        const std::vector<CorrelationTradingExposure> x{
            {"CDX.NA.IG", "S40", 2000.0 / 3.0, 5.0, DefaultExposure::absent, DefaultBucket::Corporate, "UNRATED"},
            {"SOVEREIGN", "S5", -2000.0 / 7.0, 5.0, DefaultExposure::absent, DefaultBucket::Sovereign, "CCC"}};
        const SecuritisationCharge k = correlation_trading_default_charge(basel, x);
        ASSERT_EQ(k.buckets.size(), 2u);
        EXPECT_NEAR(k.buckets[0].charge.hedge_benefit_ratio, 0.7, 1e-15);
        EXPECT_DOUBLE_EQ(k.buckets[1].charge.hedge_benefit_ratio, k.buckets[0].charge.hedge_benefit_ratio);
        EXPECT_NEAR(k.buckets[0].charge.requirement, 100.0, 1e-12);
        EXPECT_NEAR(k.buckets[1].charge.requirement, -100.0, 1e-12);
        EXPECT_NEAR(k.requirement, 50.0, 1e-12);
        // Art. 325ad(3) of the UK floors the bucket.
        const SecuritisationCharge floored = correlation_trading_default_charge(uk, x);
        EXPECT_DOUBLE_EQ(floored.buckets[1].charge.requirement, 0.0);
        EXPECT_NEAR(floored.requirement, 100.0, 1e-12);
    }

    // MAR22.36 to 22.44; Art. 325ac, 325ad; US § .210(d).
    TEST(FrtbSecuritisationDefault, TranchesAndTheirHedges)
    {
        const CorrelationTradingExposure tranche{"ITRX", "S40 3-6", 100.0, 5.0, 5.0};
        CorrelationTradingExposure index{"ITRX", "S40", -100.0, 5.0, DefaultExposure::absent, DefaultBucket::Corporate, "CQS3"};
        // 40 % x 100 - 1/2 x 6 % x 100
        EXPECT_NEAR(correlation_trading_default_charge(eu, {tranche, index}).requirement, 40.0 - 3.0, 1e-13);
        // A short alone is not charged, and earns nothing.
        EXPECT_DOUBLE_EQ(correlation_trading_default_charge(eu, {index}).requirement, 0.0);
        // The same series at two maturities offset; two series do not.
        CorrelationTradingExposure long_side = index;
        long_side.value = 100.0;
        EXPECT_DOUBLE_EQ(correlation_trading_default_charge(eu, {index, long_side}).requirement, 0.0);
        long_side.name = "S39";
        EXPECT_NEAR(correlation_trading_default_charge(eu, {index, long_side}).requirement, 3.0, 1e-13);
        // US: 4.1 % x 75 % for senior corporate debt of investment grade.
        CorrelationTradingExposure name{"CDX", "X", 100.0, 5.0, DefaultExposure::absent, DefaultBucket::Corporate, "INVESTMENT_GRADE"};
        EXPECT_NEAR(correlation_trading_default_charge(us, {name}).requirement, 4.1 * 0.75, 1e-13);
        name.seniority = Seniority::NonSenior;
        EXPECT_NEAR(correlation_trading_default_charge(us, {name}).requirement, 4.1, 1e-13);
        // Defaulted: 100 %, whatever the seniority (§ .210(b)(1)(iv)(A)).
        name = {"CDX", "X", 100.0, 5.0, DefaultExposure::absent, DefaultBucket::Defaulted, "DEFAULTED", Seniority::CoveredBond};
        EXPECT_NEAR(correlation_trading_default_charge(us, {name}).requirement, 100.0, 1e-13);

        // The 0 % weight of a sovereign (MAR22.7, Art. 325y(2), US § .210(b)(3)(iv)).
        CorrelationTradingExposure state{"SOV", "X", 100.0, 5.0, DefaultExposure::absent, DefaultBucket::Sovereign, "CQS1", Seniority::Senior, true};
        EXPECT_DOUBLE_EQ(correlation_trading_default_charge(eu, {state}).requirement, 0.0);
        // It is still a long position, which the hedge benefit ratio counts: 1/2.
        EXPECT_NEAR(correlation_trading_default_charge(eu, {state, tranche, index}).requirement, 40.0 - 4.0, 1e-13);
        state.quality = "INVESTMENT_GRADE";
        EXPECT_DOUBLE_EQ(correlation_trading_default_charge(us, {state}).requirement, 0.0);
        state.bucket = DefaultBucket::Corporate;
        refused([&]
                { correlation_trading_default_charge(us, {state}); }, "0 % weight");
        state = {"ITRX", "X", 100.0, 5.0, 5.0};
        state.zero_weight = true;
        refused([&]
                { correlation_trading_default_charge(eu, {state}); }, "0 % weight");

        CorrelationTradingExposure both = tranche;
        both.quality = "CQS3";
        refused([&]
                { correlation_trading_default_charge(eu, {both}); }, "not both");
        both = index;
        both.quality = "";
        refused([&]
                { correlation_trading_default_charge(eu, {both}); }, "not both");
        both.quality = "BBB";
        refused([&]
                { correlation_trading_default_charge(eu, {both}); }, "no credit quality 'BBB'");
        both.quality = "CQS3";
        both.bucket = DefaultBucket::PseGse;
        refused([&]
                { correlation_trading_default_charge(eu, {both}); }, "no bucket PSE_GSE");
    }

    TEST(FrtbSecuritisationDefault, ScalesAndDoesNotDependOnTheOrder)
    {
        std::mt19937 rng(38);
        std::uniform_real_distribution<Real> u(0.0, 1.0);
        for (int i = 0; i < 100; ++i)
        {
            std::vector<CorrelationTradingExposure> x;
            for (int j = 0; j < 12; ++j)
                x.push_back({"I" + std::to_string(j % 3), "T" + std::to_string(j % 5), u(rng) - 0.5, 2.0 * u(rng), 1.0 + j % 5});
            const Real k = correlation_trading_default_charge(eu, x).requirement;
            EXPECT_GE(k, 0.0);
            std::shuffle(x.begin(), x.end(), rng);
            EXPECT_NEAR(correlation_trading_default_charge(eu, x).requirement, k, 1e-14);
            for (CorrelationTradingExposure &e : x)
                e.value *= 1000.0;
            EXPECT_NEAR(correlation_trading_default_charge(eu, x).requirement, 1000.0 * k, 1e-11);
            // A floor by bucket can only ask for more.
            EXPECT_GE(correlation_trading_default_charge(uk, x).requirement, 1000.0 * k - 1e-11);
        }
    }

} // namespace quantModeling
