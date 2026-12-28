#include <gtest/gtest.h>

#include "quantModeling/risk/cva_hedges.hpp"
#include "quantModeling/risk/xva.hpp"

#include <array>
#include <cmath>
#include <random>
#include <string>
#include <vector>

// The hedges of a CVA in the capital (#154 B6, blueprint/wp/23-xva.md §14.34):
// recognised by SA-CVA (MAR50.52, 50.53, 50.63 to 50.65), or capitalised as
// market risk (MAR50.11).

namespace quantModeling
{
    namespace
    {
        using ba_cva::CreditQuality;
        using ba_cva::Sector;

        sa_cva::Sensitivities a_cva()
        {
            sa_cva::Sensitivities s;
            s.sector = Sector::Financial;
            s.quality = CreditQuality::InvestmentGrade;
            s.interest_rate_delta = {1e5, -2e5, 8e5, 1.5e6, 2e5};
            s.interest_rate_vega = 4e4;
            s.credit_spread_delta = {2e4, 8e4, 3e5, 9e5, 1.2e6};
            return s;
        }

        Real norm(const std::array<Real, 5> &x)
        {
            Real sum = 0.0;
            for (const Real v : x)
                sum += v * v;
            return std::sqrt(sum);
        }

        /// MAR50.53 written again, factor by factor: each with its bucket, its
        /// name and what the correlations read.
        struct Reference
        {
            struct Factor
            {
                int bucket, name, tenor;
                bool related, high_yield;
                Real rw, cva, hedge;
            };
            std::vector<Factor> factors;

            Real capital() const
            {
                // Table 6, read from the text row by row.
                const Real t6[8][8] = {{1, .10, .20, .25, .20, .15, 0, .45}, {.10, 1, .05, .15, .20, .05, 0, .45}, {.20, .05, 1, .20, .25, .05, 0, .45}, {.25, .15, .20, 1, .25, .05, 0, .45}, {.20, .20, .25, .25, 1, .05, 0, .45}, {.15, .05, .05, .05, .05, 1, 0, .45}, {0, 0, 0, 0, 0, 0, 1, 0}, {.45, .45, .45, .45, .45, .45, 0, 1}};
                Real total = 0.0;
                std::array<Real, 9> s{};
                for (int b = 1; b <= 8; ++b)
                {
                    Real k2 = 0.0, sum = 0.0;
                    for (const Factor &f : factors)
                    {
                        if (f.bucket != b)
                            continue;
                        const Real ws = f.rw * (f.cva - f.hedge);
                        sum += ws;
                        k2 += 0.01 * f.rw * f.hedge * f.rw * f.hedge;
                        for (const Factor &g : factors)
                        {
                            if (g.bucket != b)
                                continue;
                            Real rho = f.tenor == g.tenor ? 1.0 : 0.9;
                            if (f.name != g.name)
                                rho *= b == 8 ? 0.8 : (f.related && g.related ? 0.9 : 0.5);
                            if (f.high_yield != g.high_yield)
                                rho *= 0.8;
                            k2 += rho * ws * g.rw * (g.cva - g.hedge);
                        }
                    }
                    const Real k = std::sqrt(std::max(k2, 0.0));
                    s[b] = std::max(-k, std::min(k, sum));
                    total += k * k;
                }
                for (int b = 1; b <= 8; ++b)
                    for (int c = 1; c <= 8; ++c)
                        if (b != c)
                            total += t6[b - 1][c - 1] * s[b] * s[c];
                return std::sqrt(std::max(total, 0.0));
            }
        };
    } // namespace

    TEST(SaCvaHedges, APerfectHedgeLeavesTheDisallowance)
    {
        const sa_cva::Sensitivities s = a_cva();
        const sa_cva::Capital none = sa_cva::capital(s);
        const sa_cva::Capital k = sa_cva::capital(with_hedges(s, {1.0, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0}));
        // sqrt(R Σ (WS^hdg)²), no correlation between the terms.
        std::array<Real, 5> ws{};
        for (std::size_t t = 0; t < 5; ++t)
            ws[t] = sa_cva::interest_rate_risk_weights[t] * s.interest_rate_delta[t];
        EXPECT_NEAR(k.interest_rate_delta, 0.1 * norm(ws), 1e-9 * none.interest_rate_delta);
        EXPECT_NEAR(k.interest_rate_vega, 0.1 * 4e4, 1e-9);
        EXPECT_NEAR(k.credit_spread_delta, 0.1 * 0.05 * norm(s.credit_spread_delta), 1e-9 * none.credit_spread_delta);
        EXPECT_LT(k.total(), 0.1 * none.total() * (1.0 + 1e-12));
    }

    TEST(SaCvaHedges, HalfAHedgeByHandAndTheBestRatio)
    {
        sa_cva::Sensitivities s;
        s.sector = Sector::Financial;
        s.quality = CreditQuality::InvestmentGrade;
        s.interest_rate_delta[2] = 1e6;
        const auto rates = [&s](Real ratio)
        { return sa_cva::capital(with_hedges(s, {ratio, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0})).interest_rate_delta; };
        EXPECT_NEAR(rates(0.5), 7400.0 * std::sqrt(0.25 + 0.01 * 0.25), 1e-9);
        // (1 - h)² + R h² is least at h = 1 / (1 + R).
        const Real best = 1.0 / 1.01;
        EXPECT_LT(rates(best), rates(best - 0.005));
        EXPECT_LT(rates(best), rates(best + 0.005));
        // The wrong way round it adds.
        EXPECT_GT(rates(-0.5), 1.5 * 7400.0);
    }

    TEST(SaCvaHedges, TheForeignRatesAreHedgedInTheirOwnBucket)
    {
        sa_cva::Sensitivities s = a_cva();
        s.foreign_interest_rate = {{"EUR", {0.0, 0.0, 5e5, 0.0, 0.0}, 1e4}, {"CHF", {1e5, 2e5, 0.0, 0.0, 0.0}, 0.0}};
        // Hedged in full abroad: what is left there is the disallowance.
        for (sa_cva::InterestRateSensitivity &f : s.foreign_interest_rate)
        {
            f.delta_hedge = f.delta;
            f.vega_hedge = f.vega;
        }
        sa_cva::Sensitivities home = a_cva();
        const Real k_home = sa_cva::capital(home).interest_rate_delta;
        const Real eur = 0.1 * 0.0074 * 5e5, chf = 0.1 * 0.0158 * 3e5;
        // S_b = 0 in both: no cross term.
        EXPECT_NEAR(sa_cva::capital(s).interest_rate_delta, std::sqrt(k_home * k_home + eur * eur + chf * chf),
                    1e-9 * k_home);
        EXPECT_NEAR(sa_cva::capital(s).interest_rate_vega, std::hypot(4e4, 0.1 * 1e4), 1e-8);
    }

    TEST(SaCvaHedges, CreditHedgesAgainstTheTextWrittenTwice)
    {
        std::mt19937 rng(154);
        std::normal_distribution<Real> normal;
        const std::array<Sector, 8> sectors{Sector::Sovereign, Sector::LocalGovernment, Sector::Financial,
                                            Sector::BasicMaterialsEnergyIndustrials,
                                            Sector::ConsumerTransportAdministrative,
                                            Sector::TechnologyTelecommunications,
                                            Sector::HealthCareUtilitiesProfessional, Sector::Other};
        // Buckets and weights of Tables 5 and 7, investment grade then not.
        const std::array<int, 8> bucket{1, 1, 2, 3, 4, 5, 6, 7};
        const Real weight[8][2] = {{.005, .02}, {.01, .04}, {.05, .12}, {.03, .07}, {.03, .085}, {.02, .055}, {.015, .05}, {.05, .12}};
        for (int trial = 0; trial < 60; ++trial)
        {
            const auto quality = [](bool hy)
            { return hy ? CreditQuality::HighYieldOrNotRated : CreditQuality::InvestmentGrade; };
            sa_cva::Sensitivities s;
            Reference reference;
            const std::size_t own = rng() % 8;
            const bool own_hy = rng() % 2 != 0;
            s.sector = sectors[own];
            s.quality = quality(own_hy);
            sa_cva::CreditSpreadHedge direct;
            for (int t = 0; t < 5; ++t)
            {
                s.credit_spread_delta[t] = 1e6 * std::abs(normal(rng));
                direct.delta[t] = trial % 3 == 0 ? 0.0 : 5e5 * normal(rng);
                reference.factors.push_back({bucket[own], 0, t, true, own_hy, weight[own][own_hy],
                                             s.credit_spread_delta[t], direct.delta[t]});
            }
            s.credit_hedges.push_back(direct);
            for (int name = 1; name <= 4; ++name)
            {
                const std::size_t at = name == 1 ? own : rng() % 8;
                sa_cva::CreditSpreadHedge h;
                h.name = "name " + std::to_string(name);
                h.legally_related = name <= 2;
                h.sector = sectors[at];
                const bool hy = rng() % 2 != 0;
                h.quality = quality(hy);
                for (int t = 0; t < 5; ++t)
                {
                    h.delta[t] = 5e5 * normal(rng);
                    reference.factors.push_back(
                        {bucket[at], name, t, h.legally_related, hy, weight[at][hy], 0.0, h.delta[t]});
                }
                // In two entries: they are one name.
                sa_cva::CreditSpreadHedge half = h;
                for (Real &x : half.delta)
                    x *= 0.5;
                s.credit_hedges.push_back(half);
                s.credit_hedges.push_back(half);
            }
            for (int index = 5; index <= 6; ++index)
            {
                sa_cva::CreditIndexHedge h;
                h.index = "index " + std::to_string(index);
                h.series = "1";
                const bool hy = index == 6;
                h.quality = quality(hy);
                for (int t = 0; t < 5; ++t)
                {
                    h.delta[t] = 1e6 * normal(rng);
                    reference.factors.push_back({8, index, t, false, hy, hy ? .05 : .015, 0.0, h.delta[t]});
                }
                s.credit_index_hedges.push_back(h);
            }
            const Real expected = reference.capital();
            EXPECT_NEAR(sa_cva::capital(s).credit_spread_delta, expected, 1e-9 * expected) << trial;
        }
    }

    TEST(SaCvaHedges, ADirectHedgeIsWorthMoreThanAProxyAndAnIndex)
    {
        const sa_cva::Sensitivities s = a_cva();
        const Real unhedged = sa_cva::capital(s).credit_spread_delta;
        const auto with_name = [&s](const std::string &name, bool related, Sector sector)
        {
            sa_cva::Sensitivities h = s;
            h.credit_hedges = {{name, related, sector, CreditQuality::InvestmentGrade, s.credit_spread_delta}};
            return sa_cva::capital(h).credit_spread_delta;
        };
        const Real direct = with_name("", false, Sector::Other);
        const Real related = with_name("parent", true, Sector::Financial);
        const Real same_sector = with_name("another bank", false, Sector::Financial);
        const Real elsewhere = with_name("a utility", false, Sector::HealthCareUtilitiesProfessional);
        EXPECT_LT(direct, related);
        EXPECT_LT(related, same_sector);
        // At 50 %, a hedge of the same size takes the risk to
        // sqrt(1 + 1 - 2 × 0.5) = 1: nothing gained, the disallowance lost.
        EXPECT_NEAR(same_sector / unhedged, 1.0, 0.01);
        EXPECT_GT(same_sector, unhedged);
        EXPECT_GT(elsewhere, unhedged);
        // Two series of an index at 90 %, two indices at 80 %.
        const auto two_indices = [&s](const std::string &b, const std::string &series)
        {
            sa_cva::Sensitivities h;
            h.sector = s.sector;
            h.quality = s.quality;
            std::array<Real, 5> bought{}, sold{};
            bought[3] = 1e6;
            sold[3] = -1e6;
            h.credit_index_hedges = {{"A", "41", CreditQuality::InvestmentGrade, bought},
                                     {b, series, CreditQuality::InvestmentGrade, sold}};
            return sa_cva::capital(h).credit_spread_delta;
        };
        const Real ws = 0.015 * 1e6;
        EXPECT_NEAR(two_indices("A", "42"), ws * std::sqrt(2.0 - 1.8 + 0.02), 1e-8);
        EXPECT_NEAR(two_indices("B", "41"), ws * std::sqrt(2.0 - 1.6 + 0.02), 1e-8);
    }

    TEST(SaCvaHedges, RejectsWhatIsMisfiled)
    {
        sa_cva::Sensitivities s = a_cva();
        s.credit_hedges = {{"x", false, Sector::Financial, CreditQuality::InvestmentGrade, {}},
                           {"x", true, Sector::Financial, CreditQuality::InvestmentGrade, {}}};
        EXPECT_THROW(sa_cva::capital(s), InvalidInput);
        s.credit_hedges.clear();
        s.credit_index_hedges.resize(1);
        EXPECT_THROW(sa_cva::capital(s), InvalidInput);
        s.credit_index_hedges.clear();
        s.interest_rate_delta_hedge[0] = std::nan("");
        EXPECT_THROW(sa_cva::capital(s), InvalidInput);
        EXPECT_THROW(with_hedges(a_cva(), {std::nan("")}), InvalidInput);
        EXPECT_THROW(sa_cva::credit_spread_cross_bucket_correlation(0, 1), InvalidInput);
    }

    TEST(CvaHedges, ARateHedgeAddsCapitalUnderTheBasicApproachAndTakesSomeOffUnderTheOther)
    {
        const sa_cva::Sensitivities hedged = with_hedges(a_cva(), {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
        ba_cva::Counterparty c;
        c.sector = Sector::Financial;
        c.quality = CreditQuality::InvestmentGrade;
        c.netting_sets = {{5e6, 5.0, false}};
        IneligibleHedges rates;
        rates.sensitivities = trading_book_sensitivities(hedged, "USD");
        ASSERT_EQ(rates.sensitivities.size(), 5u);
        const HedgedCvaCapital basic = basic_cva_capital({c}, {}, rates, frtb::basel_mar21(), "USD");
        EXPECT_DOUBLE_EQ(basic.cva, ba_cva::capital_reduced({c}));
        EXPECT_GT(basic.market_risk, 0.0);
        EXPECT_LT(basic.relief(), 0.0);
        EXPECT_DOUBLE_EQ(basic.total(), basic.cva + basic.market_risk);

        const HedgedCvaCapital standard = standardised_cva_capital(hedged, {}, frtb::basel_mar21(), "USD");
        EXPECT_DOUBLE_EQ(standard.cva_unhedged, sa_cva::capital(a_cva()).total());
        EXPECT_EQ(standard.market_risk, 0.0);
        EXPECT_GT(standard.relief(), 0.0);

        // Protection on the counterparty is let in by the full version, and
        // only it (MAR50.17).
        c.hedges = {{4e6, 5.0, c.sector, c.quality, ba_cva::HedgeRelation::Direct}};
        const HedgedCvaCapital full = basic_cva_capital({c}, {}, {}, frtb::basel_mar21(), "USD");
        EXPECT_DOUBLE_EQ(full.cva, ba_cva::capital_full({c}, {}));
        EXPECT_GT(full.relief(), 0.0);
    }

    TEST(CvaHedges, TheTradingBookReadsTheSameSensitivities)
    {
        sa_cva::Sensitivities s;
        s.interest_rate_delta[2] = 1e6;
        s = with_hedges(s, {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
        // One factor: RW |s|, 1.1 % at 5 years over sqrt(2) for the reporting
        // currency (MAR21.42, 21.44).
        const auto charge = [](const std::vector<frtb::Sensitivity> &x)
        { return frtb::capital(frtb::basel_mar21(), "USD", x, {}).requirement; };
        EXPECT_NEAR(charge(trading_book_sensitivities(s, "USD")), 0.011 / std::sqrt(2.0) * 1e6, 1e-6);

        sa_cva::Sensitivities other;
        other.fx = {{"EUR", 0.0, 0.0, 1e5, 0.0}};
        // 15 % over sqrt(2) for a liquid pair (MAR21.87, 21.88).
        EXPECT_NEAR(charge(trading_book_sensitivities(other, "USD")), 0.15 / std::sqrt(2.0) * 1e5, 1e-6);
        other.fx = {{"EUR", 0.0, 0.0, 0.0, 1e4}};
        EXPECT_NEAR(charge(trading_book_sensitivities(other, "USD")), 1e4, 1e-6);
        other.fx.clear();
        // Bucket 8 of Table 9: 50 % on the spot; large caps 77.78 % on the vega.
        other.equity = {{8, 0.0, 0.0, 1e5, 0.0}};
        EXPECT_NEAR(charge(trading_book_sensitivities(other, "USD")), 0.50 * 1e5, 1e-6);
        other.equity = {{8, 0.0, 0.0, 0.0, 1e4}};
        EXPECT_NEAR(charge(trading_book_sensitivities(other, "USD")), 0.7778 * 1e4, 1.0);
        other.equity.clear();
        other.interest_rate_vega_hedge = 1e4;
        other.foreign_interest_rate = {{"EUR", {}, 0.0, {0.0, 0.0, 0.0, 1e5, 0.0}, 0.0}};
        EXPECT_NEAR(charge(trading_book_sensitivities(other, "USD")), 1e4 + 0.011 / std::sqrt(2.0) * 1e5, 1e-6);
        EXPECT_TRUE(trading_book_sensitivities(a_cva(), "USD").empty()); // no hedge
    }

    TEST(SaCvaHedges, EachRatioHedgesItsOwnClass)
    {
        sa_cva::Sensitivities s = a_cva();
        s.foreign_interest_rate = {{"EUR", {0.0, 0.0, 5e5, 0.0, 0.0}, 1e4}};
        s.fx = {{"EUR", 3e5, 2e4}};
        s.equity = {{8, -2e5, 3e4}};
        const auto classes = [](const sa_cva::Capital &k)
        {
            return std::array<Real, 7>{k.interest_rate_delta, k.interest_rate_vega, k.credit_spread_delta, k.fx_delta,
                                       k.fx_vega, k.equity_delta, k.equity_vega};
        };
        const std::array<Real, 7> none = classes(sa_cva::capital(s));
        const std::array<CvaHedgeRatios, 7> ratios{{{1, 0, 0, 0, 0, 0, 0},
                                                    {0, 1, 0, 0, 0, 0, 0},
                                                    {0, 0, 1, 0, 0, 0, 0},
                                                    {0, 0, 0, 1, 0, 0, 0},
                                                    {0, 0, 0, 0, 1, 0, 0},
                                                    {0, 0, 0, 0, 0, 1, 0},
                                                    {0, 0, 0, 0, 0, 0, 1}}};
        for (std::size_t hedged = 0; hedged < 7; ++hedged)
        {
            const std::array<Real, 7> k = classes(sa_cva::capital(with_hedges(s, ratios[hedged])));
            for (std::size_t c = 0; c < 7; ++c)
            {
                ASSERT_GT(none[c], 0.0);
                if (c != hedged)
                    EXPECT_DOUBLE_EQ(k[c], none[c]) << hedged << " " << c;
                else if (c >= 3) // one factor: the disallowance is a tenth
                    EXPECT_NEAR(k[c], 0.1 * none[c], 1e-9 * none[c]) << c;
                else
                    EXPECT_LT(k[c], 0.2 * none[c]) << c;
            }
        }
    }

    TEST(SaCvaHedges, ACurrencyInTwoEntriesIsOneBucket)
    {
        sa_cva::Sensitivities one = a_cva(), two = a_cva();
        one.foreign_interest_rate = {
            {"EUR", {1e5, 0.0, 5e5, 0.0, 0.0}, 1e4, {2e4, 0.0, 3e5, 0.0, 1e5}, 6e3}};
        const sa_cva::InterestRateSensitivity first{"EUR", {1e5, 0.0, 2e5, 0.0, 0.0}, 4e3, {0.0, 0.0, 1e5, 0.0, 1e5}, 5e3};
        const sa_cva::InterestRateSensitivity second{"EUR", {0.0, 0.0, 3e5, 0.0, 0.0}, 6e3, {2e4, 0.0, 2e5, 0.0, 0.0}, 1e3};
        two.foreign_interest_rate = {first, second};
        EXPECT_NEAR(sa_cva::capital(two).interest_rate_delta, sa_cva::capital(one).interest_rate_delta, 1e-8);
        EXPECT_NEAR(sa_cva::capital(two).interest_rate_vega, sa_cva::capital(one).interest_rate_vega, 1e-8);
    }

    TEST(CvaHedges, EveryPartOfWhatIsNotEligibleIsCharged)
    {
        const frtb::RuleSet rules = frtb::basel_mar21();
        IneligibleHedges hedges;
        frtb::CurvatureExposure curvature;
        curvature.bucket = "USD";
        curvature.up = 3e4;
        curvature.down = -1e4;
        hedges.curvature = {curvature};
        frtb::DefaultExposure bond;
        bond.obligor = "a bank";
        bond.quality = "BBB";
        bond.value = 1e6;
        bond.notional = 1e6;
        bond.maturity = 5.0;
        hedges.defaults = {bond};
        const Real gamma = frtb::capital(rules, "USD", {}, {curvature}).requirement;
        const Real defaults = frtb::default_charge(rules, {bond}).requirement;
        ASSERT_GT(gamma, 0.0);
        ASSERT_GT(defaults, 0.0);
        const sa_cva::Sensitivities s = with_hedges(a_cva(), {0.5, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
        for (const HedgedCvaCapital &k : {basic_cva_capital({}, {}, hedges, rules, "USD"),
                                          standardised_cva_capital(s, hedges, rules, "USD")})
        {
            EXPECT_DOUBLE_EQ(k.market_risk, gamma);
            EXPECT_DOUBLE_EQ(k.default_risk, defaults);
            EXPECT_DOUBLE_EQ(k.total(), k.cva + gamma + defaults);
        }
        // The supervisor's multiplier is on the hedged charge as well.
        const HedgedCvaCapital one = standardised_cva_capital(s, {}, rules, "USD", 1.0);
        const HedgedCvaCapital more = standardised_cva_capital(s, {}, rules, "USD", 1.25);
        EXPECT_NEAR(more.cva, 1.25 * one.cva, 1e-9 * one.cva);
        EXPECT_NEAR(more.cva_unhedged, 1.25 * one.cva_unhedged, 1e-9 * one.cva_unhedged);
    }

    TEST(CvaHedges, AnIndexAloneCallsForTheFullVersion)
    {
        ba_cva::Counterparty c;
        c.sector = Sector::Financial;
        c.quality = CreditQuality::InvestmentGrade;
        c.netting_sets = {{5e6, 5.0, false}};
        const ba_cva::IndexHedge index{2e6, 5.0, 0.05};
        const HedgedCvaCapital k = basic_cva_capital({c}, {index}, {}, frtb::basel_mar21(), "USD");
        EXPECT_DOUBLE_EQ(k.cva, ba_cva::capital_full({c}, {index}));
        EXPECT_LT(k.cva, k.cva_unhedged);
    }

    TEST(CvaHedges, TheKvaWithAnotherCvaCapital)
    {
        CapitalProfile p;
        p.times = {1.0, 2.0, 3.0};
        p.discounted_default_capital = {4.0, 3.0, 1.0};
        p.discounted_cva_capital = {9.0, 5.0, 2.0};
        p.discounted_capital = {13.0, 8.0, 3.0};
        const CreditCurve c(0.02), own(0.01);
        const auto with = [&](const std::vector<CvaCapitalRatio> &r)
        { return kva_with_cva_capital(p, r, c, own, 0.1); };
        EXPECT_NEAR(with({{0.0, 1.0}}), kva(p.times, p.discounted_capital, c, own, 0.1), 1e-12);
        EXPECT_NEAR(with({{0.0, 0.0}}), kva(p.times, p.discounted_default_capital, c, own, 0.1), 1e-12);
        // Linear between its dates, flat outside them: 1.25, 1 and 0.75.
        EXPECT_NEAR(with({{1.5, 1.25}, {2.5, 0.75}}),
                    kva(p.times, {4.0 + 1.25 * 9.0, 3.0 + 1.0 * 5.0, 1.0 + 0.75 * 2.0}, c, own, 0.1), 1e-12);
        EXPECT_THROW(with({}), InvalidInput);
        EXPECT_THROW(with({{0.0, -1.0}}), InvalidInput);
        EXPECT_THROW(with({{1.0, 1.0}, {1.0, 2.0}}), InvalidInput);
    }

} // namespace quantModeling
