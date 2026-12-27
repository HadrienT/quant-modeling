#include <gtest/gtest.h>

#include "quantModeling/risk/regulatory/frtb_drc.hpp"
#include "quantModeling/risk/regulatory/frtb_rrao.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <tuple>

// The default risk charge (Basel MAR22; CRR and UK Art. 325v to 325y; US § .210)
// and the residual risk add-on (MAR23; Art. 325u; US § .211) of the FRTB standardised approach
// (blueprint/wp/37-frtb-sa.md, lot 3). The figures are worked by hand from the
// text. A second implementation is compared in
// api/tests/test_frtb_drc_reference.py.

namespace quantModeling
{
    namespace
    {
        using namespace frtb;
        using I = DefaultInstrument;

        const RuleSet &basel = basel_mar21();
        const RuleSet &eu = eu_crr();
        const RuleSet &relief = eu_crr_relief_2026();
        const RuleSet &uk = uk_pra_2027();
        const RuleSet &us = us_final_2028();

        DefaultExposure bond(const std::string &who, Real face, Real value, Time maturity,
                             const std::string &quality = "UNRATED", Seniority rank = Seniority::Senior)
        {
            DefaultExposure x;
            x.obligor = who;
            x.quality = quality;
            x.seniority = rank;
            x.instrument = I::Bond;
            x.value = value;
            x.notional = face;
            x.maturity = maturity;
            return x;
        }
        DefaultExposure cds(const std::string &who, Real sold, Real value, Time maturity,
                            const std::string &quality = "UNRATED", Seniority rank = Seniority::Senior)
        {
            DefaultExposure x = bond(who, sold, value, maturity, quality, rank);
            x.instrument = I::Cds;
            return x;
        }
        DefaultExposure share(const std::string &who, Real value, const std::string &quality = "UNRATED")
        {
            DefaultExposure x;
            x.obligor = who;
            x.quality = quality;
            x.seniority = Seniority::Equity;
            x.instrument = I::Equity;
            x.value = value;
            return x;
        }
        DefaultExposure option(const std::string &who, Real value, Real at_zero, Time maturity)
        {
            DefaultExposure x = share(who, value);
            x.instrument = I::EquityDerivative;
            x.value_at_zero = at_zero;
            x.maturity = maturity;
            return x;
        }
        DefaultExposure debt_option(Real value, Real at_zero, Real at_recovery, Seniority rank = Seniority::Senior)
        {
            DefaultExposure x = bond("X", 1.0, 1.0, 1.0, "UNRATED", rank);
            x.instrument = I::DebtDerivative;
            x.value = value;
            x.notional = DefaultExposure::absent;
            x.value_at_zero = at_zero;
            x.value_at_recovery = at_recovery;
            return x;
        }

        Real charge(const RuleSet &r, const std::vector<DefaultExposure> &x, const DefaultOptions &o = {})
        {
            return default_charge(r, x, o).requirement;
        }
        /// Net long and net short of a book of corporates.
        std::pair<Real, Real> net(const RuleSet &r, const std::vector<DefaultExposure> &x, const DefaultOptions &o = {})
        {
            const DefaultBucketCharge c = default_charge(r, x, o).of(DefaultBucket::Corporate);
            return {c.net_long, c.net_short};
        }
        using Net = std::pair<Real, Real>;
    } // namespace

    // MAR22.12; Art. 325w(3) and (6).
    TEST(FrtbDefaultRisk, LossGivenDefault)
    {
        for (const RuleSet *r : {&basel, &eu, &relief, &uk, &us})
        {
            EXPECT_EQ(loss_given_default(*r, Seniority::CoveredBond), 0.25);
            EXPECT_EQ(loss_given_default(*r, Seniority::Senior), 0.75);
            EXPECT_EQ(loss_given_default(*r, Seniority::NonSenior), 1.0);
            EXPECT_EQ(loss_given_default(*r, Seniority::Equity), 1.0);
        }
    }

    // MAR22.24, Table 2; Art. 325y(1), Table 2: the printed tables, on a share of 100.
    TEST(FrtbDefaultRisk, RiskWeightsAreThePrintedTables)
    {
        const std::vector<std::pair<const char *, Real>> printed_basel{
            {"AAA", 0.5}, {"AA", 2}, {"A", 3}, {"BBB", 6}, {"BB", 15}, {"B", 30}, {"CCC", 50}, {"UNRATED", 15}, {"DEFAULTED", 100}};
        const std::vector<std::pair<const char *, Real>> printed_eu{
            {"CQS1", 0.5}, {"CQS2", 3}, {"CQS3", 6}, {"CQS4", 15}, {"CQS5", 30}, {"CQS6", 50}, {"UNRATED", 15}, {"DEFAULTED", 100}};
        for (const auto &[quality, weight] : printed_basel)
        {
            EXPECT_NEAR(charge(basel, {share("X", 100.0, quality)}), weight, 1e-12) << quality;
            EXPECT_NEAR(charge(uk, {share("X", 100.0, quality)}), weight, 1e-12) << quality; // Art. 325y(1), Table 2
        }
        for (const auto &[quality, weight] : printed_eu)
        {
            EXPECT_NEAR(charge(eu, {share("X", 100.0, quality)}), weight, 1e-12) << quality;
            EXPECT_NEAR(charge(relief, {share("X", 100.0, quality)}), weight, 1e-12) << quality;
        }
        const auto rows = [](const RuleSet &r)
        { return r.default_risk.risk_weights.at(DefaultBucket::Corporate).size(); };
        EXPECT_EQ(rows(basel), printed_basel.size());
        EXPECT_EQ(rows(uk), printed_basel.size());
        EXPECT_EQ(rows(eu), printed_eu.size());
        EXPECT_THROW(charge(basel, {share("X", 100.0, "CQS1")}), InvalidInput);
        EXPECT_THROW(charge(eu, {share("X", 100.0, "AAA")}), InvalidInput);
    }

    // US § .210(b)(3)(i) and (ii), Table 1: by bucket and by quality.
    TEST(FrtbDefaultRisk, WeightsOfTheUnitedStates)
    {
        using B = DefaultBucket;
        const std::vector<std::tuple<B, const char *, Real>> printed{
            {B::Sovereign, "INVESTMENT_GRADE", 0.6}, {B::Sovereign, "SPECULATIVE", 22}, {B::Sovereign, "SUB_SPECULATIVE", 50}, {B::PseGse, "INVESTMENT_GRADE", 2.1}, {B::PseGse, "SPECULATIVE", 22}, {B::PseGse, "SUB_SPECULATIVE", 50}, {B::Corporate, "INVESTMENT_GRADE", 4.1}, {B::Corporate, "SPECULATIVE", 22}, {B::Corporate, "SUB_SPECULATIVE", 50}, {B::Defaulted, "DEFAULTED", 100}};
        for (const auto &[bucket, quality, weight] : printed)
        {
            DefaultExposure x = cds("X", 100.0, 0.0, 5.0, quality, Seniority::NonSenior);
            x.bucket = bucket;
            EXPECT_NEAR(charge(us, {x}), weight, 1e-12) << name(bucket) << quality;
            // (b)(3)(iv): 0 % for a sovereign only.
            x.zero_weight = true;
            if (bucket == B::Sovereign)
                EXPECT_EQ(charge(us, {x}), 0.0);
            else
                EXPECT_THROW(charge(us, {x}), InvalidInput);
        }
        const auto refused = [](const RuleSet &r, B bucket, const char *quality)
        {
            DefaultExposure x = share("X", 100.0, quality);
            x.bucket = bucket;
            EXPECT_THROW(charge(r, {x}), InvalidInput) << r.name << name(bucket) << quality;
        };
        refused(us, B::Corporate, "DEFAULTED"); // it has its own bucket
        refused(us, B::Defaulted, "SPECULATIVE");
        refused(us, B::LocalGovernment, "INVESTMENT_GRADE");
        refused(us, B::Corporate, "UNRATED");
        for (const RuleSet *r : {&basel, &uk})
        {
            refused(*r, B::PseGse, "AAA");
            refused(*r, B::Defaulted, "DEFAULTED");
        }
    }

    // US § .202: a GSE's shares are not "GSE debt"; § .210(b)(2): they offset it.
    TEST(FrtbDefaultRisk, SharesOfAGovernmentSponsoredEnterprise)
    {
        DefaultExposure debt = cds("G", 200.0, 0.0, 5.0, "INVESTMENT_GRADE"); // jumps by 150
        debt.bucket = DefaultBucket::PseGse;
        DefaultExposure stock = share("G", -100.0, "INVESTMENT_GRADE");
        for (const auto &book : {std::vector{debt, stock}, std::vector{stock, debt}})
        {
            const DefaultCharge c = default_charge(us, book);
            EXPECT_EQ(c.of(DefaultBucket::PseGse).net_long, 50.0);
            EXPECT_EQ(c.of(DefaultBucket::Corporate).net_short, 0.0);
            EXPECT_NEAR(c.requirement, 0.021 * 50.0, 1e-12);
        }
        stock.value = 100.0; // nothing offsets: each in its bucket
        EXPECT_NEAR(charge(us, {debt, stock}), 0.021 * 150.0 + 0.041 * 100.0, 1e-12);
        stock.bucket = DefaultBucket::PseGse;
        EXPECT_THROW(charge(us, {stock}), InvalidInput);
        stock.bucket = DefaultBucket::Sovereign;
        EXPECT_THROW(charge(us, {debt, stock}), InvalidInput);
    }

    // US § .210(b)(1)(iv)(A), (D) and (E).
    TEST(FrtbDefaultRisk, LossesOfTheUnitedStatesByIssuer)
    {
        const auto gross = [](Seniority rank, IssuerClass issuer, const std::string &quality)
        {
            DefaultExposure x = cds("X", 100.0, 0.0, 5.0, quality, rank);
            x.bucket = quality == "DEFAULTED" ? DefaultBucket::Defaulted : DefaultBucket::PseGse;
            x.issuer = issuer;
            return gross_jump_to_default(us, x);
        };
        EXPECT_EQ(gross(Seniority::Senior, IssuerClass::Ordinary, "SPECULATIVE"), 75.0);
        EXPECT_EQ(gross(Seniority::Senior, IssuerClass::UsPse, "SPECULATIVE"), 50.0);
        EXPECT_EQ(gross(Seniority::Senior, IssuerClass::GseGuaranteed, "SPECULATIVE"), 25.0);
        EXPECT_THROW(gross(Seniority::NonSenior, IssuerClass::UsPse, "SPECULATIVE"), InvalidInput);
        for (Seniority rank : {Seniority::CoveredBond, Seniority::Senior, Seniority::NonSenior})
            EXPECT_EQ(gross(rank, IssuerClass::Ordinary, "DEFAULTED"), 100.0);
        EXPECT_EQ(gross(Seniority::Senior, IssuerClass::UsPse, "DEFAULTED"), 100.0);
        for (DefaultBucket b : {DefaultBucket::Corporate, DefaultBucket::Sovereign})
        {
            DefaultExposure elsewhere = cds("X", 100.0, 0.0, 5.0, "SPECULATIVE");
            elsewhere.bucket = b;
            elsewhere.issuer = IssuerClass::GseGuaranteed;
            EXPECT_THROW(gross_jump_to_default(us, elsewhere), InvalidInput);
        }
        DefaultExposure x = cds("X", 100.0, 0.0, 5.0, "DEFAULTED", Seniority::CoveredBond);
        for (const RuleSet *r : {&basel, &uk}) // they say nothing of a defaulted bond's loss
            EXPECT_EQ(gross_jump_to_default(*r, x), 25.0);
        x.seniority = Seniority::Senior;
        x.issuer = IssuerClass::UsPse;
        for (const RuleSet *r : {&basel, &eu, &uk})
            EXPECT_THROW(gross_jump_to_default(*r, x), InvalidInput);
    }

    // MAR22.11 to 22.14 and Table 1; Art. 325w; Del. Reg. 2022/2257.
    TEST(FrtbDefaultRisk, GrossJumpByInstrument)
    {
        const auto gross = [](const DefaultExposure &x)
        {
            EXPECT_EQ(gross_jump_to_default(basel, x), gross_jump_to_default(eu, x));
            return gross_jump_to_default(basel, x);
        };
        // A bond: 75 % of 100, less the 10 already lost.
        EXPECT_DOUBLE_EQ(gross(bond("X", 100.0, 90.0, 5.0)), 65.0);
        EXPECT_DOUBLE_EQ(gross(bond("X", 100.0, 108.0, 5.0)), 83.0);
        EXPECT_DOUBLE_EQ(gross(bond("X", 100.0, 90.0, 5.0, "UNRATED", Seniority::NonSenior)), 90.0);
        EXPECT_DOUBLE_EQ(gross(bond("X", 100.0, 90.0, 5.0, "UNRATED", Seniority::CoveredBond)), 15.0);
        EXPECT_DOUBLE_EQ(gross(bond("X", -100.0, -90.0, 5.0)), -65.0);
        // Worth less than the recovery: no loss left, and no gain (the max and the min).
        EXPECT_EQ(gross(bond("X", 100.0, 20.0, 5.0)), 0.0);
        EXPECT_EQ(gross(bond("X", -100.0, -20.0, 5.0)), 0.0);
        // Protection sold on 100, 4 lost already; the same bought.
        EXPECT_DOUBLE_EQ(gross(cds("X", 100.0, -4.0, 5.0)), 71.0);
        EXPECT_DOUBLE_EQ(gross(cds("X", -100.0, 4.0, 5.0)), -71.0);
        EXPECT_EQ(gross(cds("X", 100.0, -80.0, 5.0)), 0.0);
        // Shares, at their value.
        EXPECT_EQ(gross(share("X", 30.0)), 30.0);
        EXPECT_EQ(gross(share("X", -30.0)), -30.0);
        // A bought call loses its premium; a bought put struck at 40 gains the rest.
        EXPECT_EQ(gross(option("X", 5.0, 0.0, 0.5)), 5.0);
        EXPECT_EQ(gross(option("X", 5.0, 40.0, 0.5)), -35.0);
        EXPECT_EQ(gross(option("X", -5.0, -40.0, 0.5)), 35.0);
        // A sold put on a bond of 100 struck at 95, worth -6: Table 1 gives
        // 75 + (95 - 6) - 100 = 64. In default it costs 95 - 25 = 70 (95 with no recovery).
        EXPECT_DOUBLE_EQ(gross(debt_option(-6.0, -95.0, -70.0)), 64.0);
        // A bought call on it: what it is worth.
        EXPECT_DOUBLE_EQ(gross(debt_option(6.0, 0.0, 0.0)), 6.0);
        // A put struck under the recovery: long, with nothing left to lose.
        EXPECT_EQ(gross(debt_option(-1.0, -20.0, 0.0)), 0.0);
        // Non-senior debt: the recovery is not read (Art. 3(1)(b)).
        EXPECT_DOUBLE_EQ(gross(debt_option(-6.0, -95.0, -95.0, Seniority::NonSenior)), 89.0);
        EXPECT_DOUBLE_EQ(gross(debt_option(-6.0, -95.0, -70.0, Seniority::NonSenior)), 89.0);
        // A pay-off not linked to the recovery: no LGD, whatever the seniority.
        DefaultExposure hybrid = option("X", 12.0, 2.0, 0.5);
        hybrid.instrument = I::Unlinked;
        hybrid.seniority = Seniority::Senior;
        EXPECT_EQ(gross(hybrid), 10.0);
        hybrid.seniority = Seniority::Equity;
        EXPECT_EQ(gross(hybrid), 10.0);
    }

    // MAR22.15 to 22.18; Art. 325x(3) and (4).
    TEST(FrtbDefaultRisk, MaturityScaling)
    {
        for (const RuleSet *r : {&basel, &eu, &relief})
        {
            const auto [one, half] = std::pair(cds("X", 100.0, 0.0, 1.0), cds("X", 100.0, 0.0, 0.5));
            EXPECT_EQ(net(*r, {one}), Net(75.0, 0.0));
            EXPECT_EQ(net(*r, {cds("X", 100.0, 0.0, 7.0)}), Net(75.0, 0.0));
            EXPECT_EQ(net(*r, {half}), Net(37.5, 0.0));
            // Under three months, alone: the floor.
            EXPECT_EQ(net(*r, {cds("X", 100.0, 0.0, 0.1)}), Net(18.75, 0.0));
            EXPECT_EQ(net(*r, {cds("X", -100.0, 0.0, 0.0)}), Net(0.0, 18.75));
            // A share: a year, or three months for all.
            EXPECT_EQ(net(*r, {share("X", 100.0)}), Net(100.0, 0.0));
            EXPECT_EQ(net(*r, {share("X", 100.0)}, {.shares_at_three_months = true}), Net(25.0, 0.0));
            EXPECT_EQ(net(*r, {one}, {.shares_at_three_months = true}), Net(75.0, 0.0));
        }
    }

    // MAR22.15 FAQ1: a future of one month against the shares, "1/4*10 - 1/4*10 = 0".
    // The same under the CRR, EBA Q&A 2024_7129: "regardless of whether offsetting
    // is possible or not".
    TEST(FrtbDefaultRisk, TheFloorWhenPositionsOffset)
    {
        const DefaultExposure future = option("X", 0.0, 10.0, 1.0 / 12.0); // sold: gains 10
        const DefaultOptions three{.shares_at_three_months = true};
        for (const RuleSet *r : {&basel, &eu, &relief})
        {
            EXPECT_EQ(net(*r, {share("X", 10.0), future}, three), Net(0.0, 0.0));
            // A short of one unit does not take the floor away from the long.
            const Net n = net(*r, {cds("X", 100.0, 0.0, 1.0 / 12.0), cds("X", -1.0, 0.0, 1.0 / 12.0)});
            EXPECT_NEAR(n.first, 0.75 * 0.25 * 99.0, 1e-12);
        }
        // The letter of Art. 325x(2)(b) and (3) alone, kept as a switch.
        RuleSet letter = eu;
        letter.default_risk.floor_when_offsetting = false;
        EXPECT_DOUBLE_EQ(net(letter, {share("X", 10.0), future}, three).first, 2.5 - 10.0 / 12.0);
        // Nothing to offset: a long and a more senior short, another obligor, two longs.
        const DefaultExposure protection = cds("X", -100.0, 0.0, 0.1);
        EXPECT_EQ(net(eu, {share("X", 10.0), protection}), Net(10.0, 18.75));
        EXPECT_EQ(net(eu, {share("Y", 10.0), future}), Net(10.0, 2.5));
        EXPECT_EQ(net(eu, {cds("X", 100.0, 0.0, 0.1), share("X", 10.0)}), Net(28.75, 0.0));
    }

    // Art. 495q.
    TEST(FrtbDefaultRisk, TheMaturityChoicesOfTheRelief)
    {
        DefaultExposure hedging = share("X", 10.0);
        hedging.hedged_maturity = 1.0 / 12.0;
        const DefaultExposure future = option("X", 0.0, 10.0, 1.0 / 12.0);
        EXPECT_EQ(net(relief, {hedging, future}), Net(0.0, 0.0));
        EXPECT_EQ(net(relief, {share("X", 10.0), future}), Net(7.5, 0.0));
        EXPECT_EQ(net(relief, {hedging}), Net(2.5, 0.0));
        EXPECT_THROW(net(eu, {hedging}), InvalidInput);
        EXPECT_THROW(net(basel, {hedging}), InvalidInput);

        const DefaultOptions three{.equity_derivatives_at_three_months = true};
        EXPECT_EQ(net(relief, {option("X", 10.0, 0.0, 5.0)}, three), Net(2.5, 0.0));
        EXPECT_EQ(net(relief, {cds("X", 100.0, 0.0, 5.0)}, three), Net(75.0, 0.0));
        EXPECT_EQ(net(relief, {share("X", 10.0)}, three), Net(10.0, 0.0));
        EXPECT_THROW(net(eu, {future}, three), InvalidInput);
        EXPECT_THROW(net(basel, {future}, three), InvalidInput);

        // UK Art. 325x(4): the second only. US § .210(a)(2)(iii)(A)(1) and (2):
        // the first, for a bond that can be delivered too.
        EXPECT_EQ(net(uk, {option("X", 10.0, 0.0, 5.0)}, three), Net(2.5, 0.0));
        EXPECT_THROW(net(uk, {hedging}), InvalidInput);
        hedging.quality = "SPECULATIVE";
        EXPECT_EQ(net(us, {hedging}), Net(2.5, 0.0));
        EXPECT_THROW(net(us, {}, three), InvalidInput);
        DefaultExposure delivered = bond("X", 100.0, 100.0, 5.0, "SPECULATIVE");
        delivered.hedged_maturity = 0.5;
        EXPECT_EQ(net(us, {delivered}), Net(37.5, 0.0));
        delivered.quality = "UNRATED";
        for (const RuleSet *r : {&basel, &uk})
            EXPECT_THROW(net(*r, {delivered}), InvalidInput);
    }

    // MAR22.19 and 22.20; Art. 325x(1) and (2).
    TEST(FrtbDefaultRisk, WhatOffsetsWhat)
    {
        const std::array<Seniority, 3> ranks{Seniority::CoveredBond, Seniority::Senior, Seniority::NonSenior};
        for (const RuleSet *r : {&basel, &eu, &relief})
        {
            for (Seniority l : ranks)
                for (Seniority s : ranks)
                {
                    // Each side jumps by 100 whatever its LGD.
                    const Real long_face = 100.0 / loss_given_default(*r, l), short_face = 100.0 / loss_given_default(*r, s);
                    const Net n = net(*r, {cds("X", long_face, 0.0, 5.0, "UNRATED", l), cds("X", -short_face, 0.0, 5.0, "UNRATED", s)});
                    EXPECT_EQ(n, s >= l ? Net(0.0, 0.0) : Net(100.0, 100.0));
                }
            // The text's example: a share short against a bond long, not the reverse.
            EXPECT_EQ(net(*r, {share("X", -75.0), cds("X", 100.0, 0.0, 5.0)}), Net(0.0, 0.0));
            EXPECT_EQ(net(*r, {share("X", 75.0), cds("X", -100.0, 0.0, 5.0)}), Net(75.0, 75.0));
            // Two obligors never offset.
            EXPECT_EQ(net(*r, {share("X", 75.0), share("Y", -75.0)}), Net(75.0, 75.0));
            // The text's other example: three months short against more than a year.
            EXPECT_EQ(net(*r, {cds("X", 100.0, 0.0, 2.0), cds("X", -100.0, 0.0, 0.25)}), Net(56.25, 0.0));
            // Both under a year, both scaled (MAR22.20).
            EXPECT_EQ(net(*r, {cds("X", 100.0, 0.0, 0.5), cds("X", -100.0, 0.0, 0.25)}), Net(18.75, 0.0));
        }
    }

    // A share short can hedge the share or the bond; a bond short only the bond.
    // The largest offset uses each where nothing else can.
    TEST(FrtbDefaultRisk, TheOffsetIsTheLargestPossible)
    {
        const std::vector<DefaultExposure> book{cds("X", 100.0, 0.0, 5.0), share("X", 75.0), share("X", -75.0),
                                                cds("X", -100.0, 0.0, 5.0)};
        EXPECT_EQ(net(eu, book), Net(0.0, 0.0));
        // The bond long takes the bond short first and leaves the share short,
        // at its own weight: 100 non-hedged longs of Y at 15 %, HBR = 100 / 175.
        std::vector<DefaultExposure> mixed{cds("X", 100.0, 0.0, 5.0, "CQS5"), cds("X", -100.0, 0.0, 5.0, "CQS5"),
                                           share("X", -75.0, "CQS2"), share("Y", 100.0)};
        EXPECT_NEAR(charge(eu, mixed), 15.0 - 100.0 / 175.0 * 0.03 * 75.0, 1e-12);
        // A share short offsets the share, at 3 %, before the bond, at 30 %.
        EXPECT_NEAR(charge(eu, {cds("X", 100.0, 0.0, 5.0, "CQS5"), share("X", 75.0, "CQS2"), share("X", -75.0, "CQS2")}),
                    0.30 * 75.0, 1e-12);
        // What is left of one rank is shared between its exposures: 150 long at
        // 30 % and 3 %, half of it offset.
        EXPECT_NEAR(charge(eu, {share("X", 50.0, "CQS5"), share("X", 100.0, "CQS2"), share("X", -75.0, "CQS2")}),
                    0.5 * (15.0 + 3.0), 1e-12);
    }

    // MAR22.23, 22.25, 22.26; Art. 325y(4), (5).
    TEST(FrtbDefaultRisk, BucketsByHand)
    {
        std::vector<DefaultExposure> book{share("A", 300.0, "BBB"), share("B", 100.0, "B"), share("C", -100.0, "CCC")};
        const DefaultCharge c = default_charge(basel, book);
        const DefaultBucketCharge &corporates = c.of(DefaultBucket::Corporate);
        // Longs 400, shorts 100: HBR 0.8, not risk-weighted; 18 + 30 - 0.8 x 50.
        EXPECT_DOUBLE_EQ(corporates.net_long, 400.0);
        EXPECT_DOUBLE_EQ(corporates.net_short, 100.0);
        EXPECT_DOUBLE_EQ(corporates.hedge_benefit_ratio, 0.8);
        EXPECT_NEAR(corporates.requirement, 8.0, 1e-12);

        // The other buckets have their own ratio, and a hedge in one is worth
        // nothing in another.
        book[2].bucket = DefaultBucket::Sovereign;
        DefaultExposure city = share("D", 10.0, "BB");
        city.bucket = DefaultBucket::LocalGovernment;
        book.push_back(city);
        const DefaultCharge split = default_charge(basel, book);
        EXPECT_NEAR(split.of(DefaultBucket::Corporate).requirement, 48.0, 1e-12);
        EXPECT_EQ(split.of(DefaultBucket::Sovereign).requirement, 0.0);
        EXPECT_EQ(split.of(DefaultBucket::Sovereign).net_short, 100.0);
        EXPECT_NEAR(split.of(DefaultBucket::LocalGovernment).requirement, 1.5, 1e-12);
        EXPECT_NEAR(split.requirement, 49.5, 1e-12);

        // The floor: 100 at 3 % against 100 at 50 %.
        EXPECT_EQ(charge(basel, {share("A", 100.0, "A"), share("B", -100.0, "CCC")}), 0.0);
        // Shorts only, and nothing.
        EXPECT_EQ(charge(basel, {share("A", -100.0, "A")}), 0.0);
        EXPECT_EQ(charge(basel, {}), 0.0);
    }

    // Worked by an independent reviewer from the texts before opening this code.
    // Jumps of BBB senior debt unless said otherwise.
    TEST(FrtbDefaultRisk, TheReviewersCases)
    {
        const auto jump = [](const char *who, Real j, Time t = 5.0, int step = 3, Seniority rank = Seniority::Senior,
                             DefaultBucket bucket = DefaultBucket::Corporate, bool zero = false)
        {
            DefaultExposure x = option(who, j, 0.0, t);
            x.instrument = I::Unlinked;
            x.seniority = rank;
            x.quality = "CQS" + std::to_string(step);
            x.bucket = bucket;
            x.zero_weight = zero;
            return x;
        };
        const auto equity = [](Real v)
        { return share("X", v, "CQS3"); };
        const auto state = DefaultBucket::Sovereign;
        const Seniority senior = Seniority::Senior;
        const std::vector<DefaultExposure> three{jump("A", 200, 5, 2), jump("B", 100, 5, 4), jump("C", -150)};
        const auto with = [&](DefaultExposure x)
        {
            std::vector<DefaultExposure> book = three;
            book.push_back(x);
            return book;
        };
        const std::vector<std::pair<std::vector<DefaultExposure>, Real>> cases{
            {{bond("X", 100, 98, 5, "CQS3"), jump("X", -40, 2)}, 1.98},
            {{jump("X", 100), jump("X", -100, 0.5)}, 3.0},
            {{jump("X", 100), jump("X", -100, 1.0 / 12)}, 4.5},
            {{jump("X", 100, 1.0 / 12), jump("X", -100, 1.0 / 12)}, 0.0},
            {{jump("X", 100, 1.0 / 12), jump("X", -100, 2.0 / 12)}, 0.0},
            {{jump("X", 100, 2.0 / 12), jump("X", -100, 1.0 / 12)}, 0.0},
            {{equity(100), jump("X", -60)}, 3.75},
            {{jump("X", 100), equity(-60)}, 2.4},
            {{jump("X", 10, 5, 3, Seniority::CoveredBond), jump("X", 50), equity(20), jump("X", -30),
              jump("X", -40, 5, 3, Seniority::NonSenior)},
             0.8},
            {{equity(-50), jump("X", -50), equity(50), jump("X", 50)}, 0.0},
            {three, 15.0},
            {with(jump("S", -100, 5, 3, senior, state)), 15.0},
            {with(jump("S", 100, 5, 4, senior, state)), 30.0},
            {{jump("DE", 1000, 5, 1, senior, state, true), jump("TR", 100, 5, 4, senior, state),
              jump("BR", -100, 5, 4, senior, state)},
             1.25},
            {{jump("A", 100, 1.0 / 365)}, 1.5},
        };
        const std::map<std::string, std::string> rating{{"CQS1", "AAA"}, {"CQS2", "A"}, {"CQS3", "BBB"}, {"CQS4", "BB"}};
        for (std::size_t i = 0; i < cases.size(); ++i)
        {
            std::vector<DefaultExposure> book = cases[i].first;
            EXPECT_NEAR(charge(eu, book), cases[i].second, 1e-12) << i;
            for (DefaultExposure &x : book)
                x.quality = rating.at(x.quality);
            EXPECT_NEAR(charge(basel, book), cases[i].second, 1e-12) << i;
        }
    }

    // MAR22.7, Art. 325y(2): the weight is 0 and the amount still counts in the ratio.
    TEST(FrtbDefaultRisk, ZeroWeights)
    {
        DefaultExposure state = cds("S", 100.0, 0.0, 5.0, "CQS3");
        state.bucket = DefaultBucket::Sovereign;
        DefaultExposure free = state;
        free.obligor = "F";
        free.zero_weight = true;
        EXPECT_NEAR(charge(eu, {state}), 4.5, 1e-12);
        EXPECT_EQ(charge(eu, {free}), 0.0);
        DefaultExposure hedge = cds("H", -100.0, 0.0, 5.0, "CQS2");
        hedge.bucket = DefaultBucket::Sovereign;
        EXPECT_NEAR(charge(eu, {state, hedge}), 4.5 - 0.5 * 2.25, 1e-12);
        EXPECT_NEAR(charge(eu, {state, hedge, free}), 4.5 - 2.0 / 3.0 * 2.25, 1e-12);
    }

    // Random books: order, size, splitting; more shorts never add capital
    // through the net long side; the net amounts keep long minus short.
    TEST(FrtbDefaultRisk, Properties)
    {
        std::mt19937 rng(37);
        std::uniform_int_distribution<int> pick(0, 1000);
        std::uniform_real_distribution<Real> size(1.0, 100.0);
        const std::array<const char *, 4> qualities{"CQS1", "CQS3", "CQS5", "UNRATED"};
        for (int trial = 0; trial < 300; ++trial)
        {
            const RuleSet &r = trial % 2 ? eu : relief;
            std::vector<DefaultExposure> book;
            Real balance = 0.0;
            for (int i = 0; i < 12; ++i)
            {
                const std::string who(1, static_cast<char>('A' + pick(rng) % 3));
                const Real sign = pick(rng) % 2 ? 1.0 : -1.0;
                const char *quality = qualities[static_cast<std::size_t>(pick(rng) % 4)];
                const Time t = 0.25 + 0.01 * (pick(rng) % 150);
                book.push_back(pick(rng) % 3 == 0 ? share(who, sign * size(rng), quality)
                                                  : cds(who, sign * size(rng), 0.0, t, quality,
                                                        static_cast<Seniority>(pick(rng) % 3)));
                balance += gross_jump_to_default(r, book.back()) *
                           (std::isnan(book.back().maturity) ? 1.0 : std::min(1.0, t));
            }
            const Real k = charge(r, book);
            const Net n = net(r, book);
            EXPECT_GE(k, 0.0);
            EXPECT_NEAR(n.first - n.second, balance, 1e-10);

            std::vector<DefaultExposure> other = book;
            std::shuffle(other.begin(), other.end(), rng);
            EXPECT_NEAR(charge(r, other), k, 1e-10);
            for (DefaultExposure &x : other)
            {
                x.value *= 3.0;
                x.notional *= 3.0;
            }
            EXPECT_NEAR(charge(r, other), 3.0 * k, 1e-9);
            other = book;
            other.push_back(other[0]);
            for (DefaultExposure *x : {&other.front(), &other.back()})
            {
                x->value *= 0.5;
                x->notional *= 0.5;
            }
            EXPECT_NEAR(charge(r, other), k, 1e-10);
        }
    }

    TEST(FrtbDefaultRisk, Refusals)
    {
        const auto refused = [](DefaultExposure x, auto change)
        {
            change(x);
            EXPECT_THROW(charge(relief, {x}), InvalidInput);
        };
        const DefaultExposure b = bond("X", 100.0, 90.0, 5.0), s = share("X", 1.0), o = option("X", 1.0, 0.0, 1.0);
        for (const DefaultExposure &x : {b, s, o})
        {
            refused(x, [](auto &e)
                    { e.obligor.clear(); });
            refused(x, [](auto &e)
                    { e.quality = "BBB+"; });
            refused(x, [](auto &e)
                    { e.value = std::numeric_limits<Real>::infinity(); });
            refused(x, [](auto &e)
                    { e.value_at_recovery = 1.0; });
        }
        refused(b, [](auto &e)
                { e.notional = DefaultExposure::absent; });
        refused(b, [](auto &e)
                { e.value_at_zero = 0.0; });
        refused(b, [](auto &e)
                { e.maturity = DefaultExposure::absent; });
        refused(b, [](auto &e)
                { e.maturity = -1.0; });
        refused(b, [](auto &e)
                { e.notional = -100.0; });
        refused(b, [](auto &e)
                { e.seniority = Seniority::Equity; });
        refused(b, [](auto &e)
                { e.hedged_maturity = 1.0; });
        refused(b, [](auto &e)
                { e.notional = e.value = 0.0; });
        refused(b, [](auto &e)
                { e.notional = 1e6; }); // 90 is a price per 100
        refused(b, [](auto &e)
                { e.zero_weight = true; e.quality = "DEFAULTED"; });
        const DefaultExposure c = cds("X", 100.0, 0.0, 5.0);
        refused(c, [](auto &e)
                { e.notional = 0.0; });
        refused(c, [](auto &e)
                { e.value = -101.0; });
        EXPECT_EQ(charge(eu, {bond("X", 100.0, 0.0, 5.0)}), 0.0); // worthless is not a mistake
        refused(s, [](auto &e)
                { e.seniority = Seniority::Senior; });
        refused(s, [](auto &e)
                { e.notional = 1.0; });
        refused(s, [](auto &e)
                { e.maturity = 1.0; });
        refused(s, [](auto &e)
                { e.hedged_maturity = -1.0; });
        refused(o, [](auto &e)
                { e.value_at_zero = DefaultExposure::absent; });
        refused(debt_option(1.0, 0.0, 0.0), [](auto &e)
                { e.value_at_recovery = DefaultExposure::absent; });

        DefaultExposure state = b;
        state.bucket = DefaultBucket::Sovereign;
        EXPECT_THROW(charge(eu, {b, state}), InvalidInput);
        EXPECT_THROW(charge(eu, {share("X", 1e308), share("Y", 1e308)}), InvalidInput);

        for (DefaultBucket k : default_buckets)
            EXPECT_EQ(default_bucket_from_name(name(k)), k);
        EXPECT_THROW(default_bucket_from_name("BANK"), InvalidInput);
        try
        {
            default_bucket_from_name("SECURITISATION");
            FAIL();
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("understates"), std::string::npos);
        }
    }

    // MAR23.3 to 23.8; Art. 325u, Del. Reg. 2022/2328, Art. 495p.
    TEST(FrtbResidualRisk, EveryRiskUnderEveryText)
    {
        struct Expected
        {
            const char *risk;
            Real weight;
            bool relieved;
        };
        const std::vector<Expected> all{
            {"LONGEVITY", 0.01, false},
            {"WEATHER", 0.01, false},
            {"NATURAL_DISASTER", 0.01, false},
            {"FUTURE_REALISED_VOLATILITY", 0.01, true},
            {"OTHER_EXOTIC", 0.01, false},
            {"PATH_DEPENDENT", 0.001, false},
            {"DISCONTINUOUS", 0.001, false},
            {"FORWARD_START", 0.001, false},
            {"COMPOUND", 0.001, false},
            {"HOLDER_MODIFIES_TERMS", 0.001, false},
            {"BERMUDAN", 0.001, true},
            {"QUANTO", 0.001, false},
            {"MULTI_UNDERLYING", 0.001, false},
            {"SAME_CURRENCY_CMS_SPREAD", 0.001, true},
            {"BEHAVIOURAL", 0.001, false},
            {"CORRELATION_TRADING", 0.001, false},
        };
        EXPECT_EQ(residual_risks().size(), all.size());
        for (const Expected &e : all)
        {
            const bool exotic = e.weight == 0.01;
            ResidualInstrument x{1.0, {e.risk}};
            EXPECT_EQ(residual_risk_weight(basel, x), e.weight) << e.risk;
            EXPECT_EQ(residual_risk_weight(eu, x), e.weight) << e.risk;
            EXPECT_EQ(residual_risk_weight(relief, x), e.relieved ? 0.0 : e.weight) << e.risk;
            for (const RuleSet *r : {&uk, &us}) // UK Art. 325u(3) to (5); US § .211(b), (c)(1)
            {
                EXPECT_EQ(residual_risk_weight(*r, x), e.weight) << r->name << e.risk;
                ResidualInstrument y = x;
                y.listed = true;
                EXPECT_EQ(residual_risk_weight(*r, y), exotic ? 0.01 : 0.0) << r->name << e.risk;
                y = x;
                y.clearable = true;
                EXPECT_EQ(residual_risk_weight(*r, y), exotic ? 0.01 : 0.0) << r->name << e.risk;
                y.back_to_back = true;
                EXPECT_EQ(residual_risk_weight(*r, y), 0.0) << r->name << e.risk;
            }
            // US § .211(b)(1)(iii), no such case elsewhere.
            ResidualInstrument simple = x;
            simple.simple_option = true;
            EXPECT_EQ(residual_risk_weight(us, simple), exotic ? 0.01 : 0.0) << e.risk;
            for (const RuleSet *r : {&basel, &eu, &relief, &uk})
                EXPECT_THROW(residual_risk_weight(*r, simple), InvalidInput) << r->name;
            // "for other reasons": a second risk brings the add-on back.
            const ResidualInstrument two{1.0, {e.risk, "QUANTO"}}, reversed{1.0, {"QUANTO", e.risk}};
            EXPECT_EQ(residual_risk_weight(relief, two), e.weight) << e.risk;
            EXPECT_EQ(residual_risk_weight(relief, reversed), e.weight) << e.risk;
            // MAR23.7: listing exempts the other residual risks only; Art. 325u(4): both.
            for (bool listed : {true, false})
            {
                ResidualInstrument y = x;
                (listed ? y.listed : y.clearable) = true;
                EXPECT_EQ(residual_risk_weight(basel, y), exotic ? 0.01 : 0.0) << e.risk;
                EXPECT_EQ(residual_risk_weight(eu, y), 0.0) << e.risk;
            }
            // Recital 11 of Regulation 2026/1221, "only for those reasons".
            EXPECT_EQ(residual_risk_weight(relief, {1.0, {e.risk, "BERMUDAN"}}), e.relieved ? 0.0 : e.weight) << e.risk;
            EXPECT_EQ(residual_risk_weight(relief, {1.0, {"BERMUDAN", e.risk}}), e.relieved ? 0.0 : e.weight) << e.risk;
            x.back_to_back = true;
            EXPECT_EQ(residual_risk_weight(basel, x), 0.0) << e.risk;
            EXPECT_EQ(residual_risk_weight(eu, x), 0.0) << e.risk;
        }
    }

    TEST(FrtbResidualRisk, AddOnIsASum)
    {
        const std::vector<ResidualInstrument> book{
            {1e6, {"WEATHER"}}, {2e6, {"QUANTO"}}, {5e6, {}}, {3e6, {"BERMUDAN"}}};
        EXPECT_NEAR(residual_risk_add_on(basel, book), 10000.0 + 2000.0 + 3000.0, 1e-9);
        EXPECT_NEAR(residual_risk_add_on(relief, book), 10000.0 + 2000.0, 1e-9);
        EXPECT_EQ(residual_risk_add_on(eu, {}), 0.0);
        for (const ResidualInstrument &bad : std::vector<ResidualInstrument>{
                 {-1.0, {"QUANTO"}}, {0.0, {"QUANTO"}}, {1.0, {"GAP"}}, {std::numeric_limits<Real>::infinity(), {}}})
            EXPECT_THROW(residual_risk_add_on(eu, {bad}), InvalidInput);
        EXPECT_THROW(residual_risk_add_on(basel, {{1e308, {}}, {-1e308, {}}}), InvalidInput);
    }
} // namespace quantModeling
