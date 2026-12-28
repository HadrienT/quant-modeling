#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/risk/regulatory/sa_ccr_path.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/thread_pool.hpp"

// Internal: the solve on a group of paths has no other door.
#include "../src/engines/xva/path_adjustments.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

// blueprint/wp/23-xva.md § « #154 X8-A6 »: the sensitivities under initial
// margin, of the capital, and under wrong-way risk. Two oracles: the pricing
// report for the values, and the same estimator bumped for the sensitivities,
// each bumped run solving its own regressions, a(t) and expected exposures.

namespace quantModeling
{
    namespace
    {
        const std::vector<Time> kPillars{1.0, 2.0, 5.0, 10.0};

        /// Everything a run depends on, in the order of XvaRisks::factors.
        struct Market
        {
            std::vector<Real> x{0.031, 0.033, 0.036, 0.038, // zero rates
                                0.04, 0.011,                // Hull-White
                                0.015, 0.025, 0.012,        // hazards: counterparty to 3 and 8 years, own
                                0.6, 0.55, 0.004, 0.0015};  // losses, funding spreads
            Real margin_spread = 0.003, cost_of_capital = 0.1, b = 0.0, own_b = 0.0;
        };

        struct Case
        {
            bool csa = false;
            bool margin = false;
            std::optional<Real> today, today_posted;
            std::optional<ExposureMethod> capital;
            Real b = 0.0, own_b = 0.0;
            bool everywhere = false;
            Real threshold = 5e4;
        };

        Market market(const Case &c)
        {
            Market m;
            m.b = c.b;
            m.own_b = c.own_b;
            return m;
        }

        /// The inputs a run differentiates to, in its order.
        std::vector<Real *> factors(Market &m, const Case &c)
        {
            std::vector<Real *> out;
            for (Real &x : m.x)
                out.push_back(&x);
            if (c.margin)
                out.push_back(&m.margin_spread);
            if (c.capital)
                out.push_back(&m.cost_of_capital);
            if (c.b != 0.0)
                out.push_back(&m.b);
            if (c.own_b != 0.0)
                out.push_back(&m.own_b);
            return out;
        }

        DiscountCurve curve(const Market &m)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < kPillars.size(); ++k)
                dfs.push_back(std::exp(-m.x[k] * kPillars[k]));
            return DiscountCurve(kPillars, dfs, CurveExtrapolation::FlatForward);
        }

        const InterestRateSwap kPayer = make_swap(0.0, 6.0, 0.036, 1, 2, 1e7, true);
        const InterestRateSwap kReceiver = make_swap(0.0, 3.0, 0.031, 1, 2, 4e6, false);
        const Swaption kBought{make_swap(2.0, 5.0, 0.037, 1, 2, 8e6, true), 2.0};
        const Swaption kSold{make_swap(1.0, 4.0, 0.035, 1, 1, 5e6, false), 1.0};

        void book(HullWhiteExposureEngine &engine)
        {
            engine.add(kPayer);
            engine.add(kReceiver);
            engine.add(kBought);
            engine.add(kSold, -1.0);
        }

        /// The book in the words of SA-CCR. Its terms are today's, whatever
        /// the market is bumped to.
        std::vector<sa_ccr::Trade> regulatory()
        {
            const auto trade = [](const InterestRateSwap &swap, bool long_rates)
            {
                sa_ccr::Trade t;
                t.subclass = sa_ccr::SubClass::InterestRate;
                t.hedging_set = "USD";
                t.notional = swap.notional;
                t.maturity = t.end = swap.maturity();
                t.start = swap.start();
                t.long_primary_risk_factor = long_rates;
                return t;
            };
            const auto option = [&trade](const Swaption &s, sa_ccr::OptionSide side)
            {
                sa_ccr::Trade t = trade(s.swap, true);
                sa_ccr::OptionTerms o;
                o.type = s.swap.payer ? sa_ccr::OptionType::Call : sa_ccr::OptionType::Put;
                o.side = side;
                o.underlying_price = 0.036;
                o.strike = s.swap.fixed_rate;
                o.exercise = s.expiry;
                t.option = o;
                return t;
            };
            return {trade(kPayer, true), trade(kReceiver, false), option(kBought, sa_ccr::OptionSide::Bought),
                    option(kSold, sa_ccr::OptionSide::Sold)};
        }

        /// The inputs the report and the sensitivities have in common.
        template <class Inputs>
        Inputs shared_inputs(const Market &m, const Case &c)
        {
            Inputs in;
            in.counterparty = CreditCurve({3.0, 8.0}, {m.x[6], m.x[7]});
            in.own = CreditCurve(m.x[8]);
            in.lgd_counterparty = m.x[9];
            in.lgd_own = m.x[10];
            in.borrowing_spread = m.x[11];
            in.lending_spread = m.x[12];
            if (c.csa)
            {
                Csa terms;
                terms.threshold_counterparty = c.threshold;
                in.csa = terms;
            }
            if (c.margin)
            {
                in.initial_margin.emplace();
                in.initial_margin->im_today = c.today;
                in.initial_margin->im_today_posted = c.today_posted;
            }
            in.initial_margin_spread = m.margin_spread;
            if (c.capital)
            {
                CapitalInputs capital;
                capital.method = *c.capital;
                capital.trades = regulatory();
                if (c.csa)
                {
                    sa_ccr::MarginAgreement agreement;
                    agreement.threshold = c.threshold;
                    capital.margin = agreement;
                }
                capital.pd = 0.012;
                in.capital = capital;
            }
            in.cost_of_capital = m.cost_of_capital;
            in.wrong_way_b = m.b;
            in.own_wrong_way_b = m.own_b;
            in.wrong_way_everywhere = c.everywhere;
            return in;
        }

        ExposureSimulationSettings settings(std::size_t paths, std::uint64_t seed = 20261228)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            return s;
        }

        /// A run on a market, the model and the engine rebuilt.
        template <class Result, class Run>
        Result on(const Market &m, const Run &run)
        {
            const HullWhiteCurveModel model(m.x[4], m.x[5], curve(m));
            HullWhiteExposureEngine engine(model);
            book(engine);
            return run(engine);
        }

        XvaRisks risks(const Market &m, const Case &c, std::size_t paths, std::uint64_t seed = 20261228,
                       ThreadPool *pool = nullptr)
        {
            return on<XvaRisks>(m, [&](HullWhiteExposureEngine &engine)
                                { return engine.xva_risks(settings(paths, seed), shared_inputs<XvaRiskInputs>(m, c), pool); });
        }

        XvaValues values(const Market &m, const Case &c, std::size_t paths, const std::vector<Real> &widths,
                         Real smoothing = 0.05)
        {
            return on<XvaValues>(m,
                                 [&](HullWhiteExposureEngine &engine)
                                 {
                                     XvaRiskInputs in = shared_inputs<XvaRiskInputs>(m, c);
                                     in.smoothing_widths = widths;
                                     in.exercise_smoothing = smoothing;
                                     if (smoothing == 0.0)
                                         in.margin_smoothing = 0.0;
                                     return engine.xva_values(settings(paths), in);
                                 });
        }

        Case margin_only()
        {
            Case c;
            c.csa = c.margin = true;
            return c;
        }

        const std::vector<std::pair<std::string, Case>> &cases()
        {
            static const std::vector<std::pair<std::string, Case>> all = []
            {
                std::vector<std::pair<std::string, Case>> out;
                Case c = margin_only();
                out.emplace_back("margin", c);
                c.today = 3e5;
                c.today_posted = 2e5;
                out.emplace_back("margin anchored, two amounts", c);
                c = {};
                c.capital = ExposureMethod::SaCcr;
                out.emplace_back("SA-CCR", c);
                c.csa = c.margin = true;
                out.emplace_back("SA-CCR margined, under initial margin", c);
                c = {};
                c.capital = ExposureMethod::InternalModel;
                out.emplace_back("internal model", c);
                c.csa = c.margin = true;
                out.emplace_back("internal model under initial margin", c);
                c = {};
                c.b = 2e-6;
                out.emplace_back("wrong-way", c);
                c = margin_only();
                c.capital = ExposureMethod::SaCcr;
                c.b = 1.5e-6;
                c.own_b = 1e-6;
                c.everywhere = true;
                out.emplace_back("everything, wrong-way everywhere", c);
                return out;
            }();
            return all;
        }

        class MarginCapitalRisks : public ::testing::TestWithParam<std::size_t>
        {
          protected:
            const std::string &name() const { return cases()[GetParam()].first; }
            const Case &value() const { return cases()[GetParam()].second; }
        };
    } // namespace

    TEST_P(MarginCapitalRisks, TheValuesAreThoseOfTheReport)
    {
        SCOPED_TRACE(name());
        const Case &c = value();
        const Market m = market(c);
        const std::size_t paths = 3000;
        const XvaValues direct = values(m, c, paths, {}, 0.0);

        const HullWhiteCurveModel model(m.x[4], m.x[5], curve(m));
        HullWhiteExposureEngine engine(model);
        book(engine);
        XvaInputs in = shared_inputs<XvaInputs>(m, c);
        ExposureSimulationSettings s = settings(paths);
        s.keep_cashflows = true;
        s.option_underlying = c.capital == ExposureMethod::SaCcr;
        if (c.csa)
            s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
        const ExposurePaths cube = engine.simulate(s);
        if (s.option_underlying)
            for (std::size_t k = 0; k < 4; ++k)
            {
                in.capital->option_underlying.emplace_back();
                if (!cube.option_underlying[k].empty())
                    in.capital->option_underlying.back() = OptionUnderlyingPaths{cube.option_underlying[k], true, {}};
            }
        const XvaReport report = xva_report(cube, in);

        const auto near = [&direct](XvaOutput o, Real expected)
        {
            EXPECT_NEAR(direct[o].value, expected, 1e-9 * std::abs(expected)) << "output " << static_cast<int>(o);
            EXPECT_GT(std::abs(expected), 0.0);
        };
        const auto each = [&](const Estimate &cva, const Estimate &dva, const Estimate &unilateral, Real fca, Real fba,
                              Real mva, Real kva)
        {
            near(XvaOutput::Cva, cva.value);
            near(XvaOutput::Dva, dva.value);
            near(XvaOutput::CvaUnilateral, unilateral.value);
            near(XvaOutput::Fca, fca);
            near(XvaOutput::Fba, fba);
            if (c.margin)
                near(XvaOutput::Mva, mva);
            else
                EXPECT_EQ(direct[XvaOutput::Mva].value, 0.0);
            if (c.capital)
                near(XvaOutput::Kva, kva);
            else
                EXPECT_EQ(direct[XvaOutput::Kva].value, 0.0);
        };
        if (c.everywhere)
        {
            const WrongWayAdjustments &w = *report.wrong_way;
            each(w.cva, w.dva, w.cva_unilateral, w.fca.value, w.fba.value, w.mva.value, w.kva.value);
        }
        else
            each(report.cva, report.dva, {report.cva_unilateral, 0.0}, report.fca, report.fba, report.mva, report.kva);
    }

    TEST_P(MarginCapitalRisks, TheAdjointIsTheBump)
    {
        SCOPED_TRACE(name());
        const Case &c = value();
        const Market base = market(c);
        const std::size_t paths = 640;
        const XvaRisks adjoint = risks(base, c, paths);
        const std::size_t P = adjoint.factors.size();
        Market listed = base;
        ASSERT_EQ(P, factors(listed, c).size());
        for (std::size_t j = 0; j < P; ++j)
        {
            Market up = base, down = base;
            const Real level = *factors(up, c)[j];
            EXPECT_DOUBLE_EQ(level, adjoint.levels[j]) << adjoint.labels[j];
            const Real h = 1e-6 * std::max(std::abs(level), j < 13 ? 0.01 : 0.0);
            *factors(up, c)[j] += h;
            *factors(down, c)[j] -= h;
            const XvaValues high = values(up, c, paths, adjoint.smoothing_widths);
            const XvaValues low = values(down, c, paths, adjoint.smoothing_widths);
            for (std::size_t o = 0; o < kXvaOutputs; ++o)
            {
                const Real bump = (high.values[o].value - low.values[o].value) / (2.0 * h);
                EXPECT_NEAR(adjoint.risks[o * P + j], bump,
                            2e-5 * std::abs(bump) + 1e-5 * std::abs(adjoint.values[o].value) / std::max(std::abs(level), 0.01))
                    << adjoint.labels[j] << ", output " << o;
            }
        }
    }

    INSTANTIATE_TEST_SUITE_P(Cases, MarginCapitalRisks, ::testing::Range(std::size_t{0}, std::size_t{8}));

    // The paths are read by ranges and summed in their order: what is solved
    // on them, and the sensitivities, do not depend on the threads.
    TEST(XvaRisksMarginCapital, TheThreadsDoNotMoveTheBits)
    {
        const Case &c = cases().back().second;
        ThreadPool pool;
        pool.start(3);
        const XvaRisks one = risks(market(c), c, 640), several = risks(market(c), c, 640, 20261228, &pool);
        EXPECT_EQ(one.risks, several.risks);
        EXPECT_EQ(one.errors, several.errors);
    }

    // A run that asks for none of this keeps its factors, and its outputs.
    TEST(XvaRisksMarginCapital, WhatIsNotAskedForIsNotAnInput)
    {
        const XvaRisks plain = risks(Market{}, Case{}, 64);
        EXPECT_EQ(plain.factors.size(), 13u);
        for (std::size_t j = 0; j < plain.factors.size(); ++j)
            for (const XvaOutput o : {XvaOutput::Mva, XvaOutput::Kva})
                EXPECT_EQ(plain.risk(o, j).value, 0.0);
        const Case &all = cases().back().second;
        const XvaRisks full = risks(market(all), all, 64);
        const std::vector<XvaRiskFactor> last(full.factors.end() - 4, full.factors.end());
        EXPECT_EQ(last, (std::vector<XvaRiskFactor>{XvaRiskFactor::InitialMarginSpread, XvaRiskFactor::CostOfCapital,
                                                    XvaRiskFactor::WrongWayB, XvaRiskFactor::OwnWrongWayB}));
    }

    // a(t) and the multipliers it is held with are solved on the run's own
    // paths: with their noise left out, the error of the hazards'
    // sensitivities was 0.18 of the dispersion over independent samples.
    TEST(XvaRisksMarginCapital, TheErrorIsTheDispersionOverSeeds)
    {
        Case c;
        c.b = 2e-6;
        constexpr std::size_t kSeeds = 24;
        std::vector<XvaRisks> runs;
        ThreadPool pool;
        pool.start(3);
        for (std::size_t k = 0; k < kSeeds; ++k)
            runs.push_back(risks(market(c), c, 1024, 100 + k, &pool));
        // A batch a group of paths, whose mean is the sensitivity.
        EXPECT_EQ(runs[0].batches, 8u);
        EXPECT_EQ(runs[0].batch_risks.size(), 8 * kXvaOutputs * runs[0].factors.size());
        for (const std::size_t j : {std::size_t{2}, std::size_t{6}, std::size_t{7}, std::size_t{8}})
        {
            for (const XvaOutput o : {XvaOutput::Cva, XvaOutput::Dva})
            {
                Real mean = 0.0, square = 0.0, reported = 0.0;
                for (const XvaRisks &run : runs)
                {
                    mean += run.risk(o, j).value / kSeeds;
                    reported += run.risk(o, j).error * run.risk(o, j).error / kSeeds;
                }
                for (const XvaRisks &run : runs)
                    square += (run.risk(o, j).value - mean) * (run.risk(o, j).value - mean) / (kSeeds - 1);
                const Real ratio = std::sqrt(reported / square);
                EXPECT_GT(ratio, 0.6) << "factor " << j << ", output " << static_cast<int>(o);
                EXPECT_LT(ratio, 1.8) << "factor " << j << ", output " << static_cast<int>(o);

                Real batches = 0.0;
                for (std::size_t b = 0; b < runs[0].batches; ++b)
                    batches += runs[0].batch_risks[(b * kXvaOutputs + static_cast<std::size_t>(o)) *
                                                       runs[0].factors.size() +
                                                   j] *
                               static_cast<Real>(runs[0].batch_paths[b]);
                EXPECT_NEAR(batches / 1024.0, runs[0].risk(o, j).value, 1e-9 * std::abs(runs[0].risk(o, j).value));
            }
        }
    }

    // Under initial margin a group's regression is noisier than its share of
    // the run's, and some errors come out too wide (document, « The errors »):
    // held from below only.
    TEST(XvaRisksMarginCapital, UnderInitialMarginTheErrorIsNotTooSmall)
    {
        Case c = margin_only();
        c.capital = ExposureMethod::InternalModel;
        constexpr std::size_t kSeeds = 12;
        std::vector<XvaRisks> runs;
        ThreadPool pool;
        pool.start(3);
        for (std::size_t k = 0; k < kSeeds; ++k)
            runs.push_back(risks(market(c), c, 512, 300 + k, &pool));
        for (std::size_t j = 0; j < runs[0].factors.size(); ++j)
            for (const XvaOutput o : {XvaOutput::Cva, XvaOutput::Dva, XvaOutput::Mva, XvaOutput::Kva})
            {
                Real mean = 0.0, square = 0.0, reported = 0.0;
                for (const XvaRisks &run : runs)
                {
                    mean += run.risk(o, j).value / kSeeds;
                    reported += run.risk(o, j).error * run.risk(o, j).error / kSeeds;
                }
                for (const XvaRisks &run : runs)
                    square += (run.risk(o, j).value - mean) * (run.risk(o, j).value - mean) / (kSeeds - 1);
                EXPECT_GE(std::sqrt(reported), 0.5 * std::sqrt(square))
                    << runs[0].labels[j] << ", output " << static_cast<int>(o);
            }
    }

    // The errors solve again on groups of paths. An output that a group gives
    // no reason to read the margin has no multipliers there, rather than the
    // previous group's, which belong to another regression.
    TEST(XvaRisksMarginCapital, SolvingAgainKeepsNothingOfTheOtherPaths)
    {
        using namespace xva_adjoint;
        XvaRiskInputs in;
        in.csa = Csa{};
        in.initial_margin.emplace();
        const std::vector<Time> times{0.46, 0.50, 0.96, 1.0};
        CollateralPlan collateral;
        collateral.lagged = {CollateralPlan::kMissing, 0, CollateralPlan::kMissing, 2};
        collateral.reporting = {1, 3};
        constexpr std::size_t kPaths = 256;
        // The second half of the paths has no exposure beyond any margin.
        const auto reader = []
        {
            return PathReader(
                [](std::size_t p, PathRows<Real> &row)
                {
                    RngFactory rngs(20261228);
                    Pcg32 rng = rngs.make(p);
                    NormalBoxMuller gauss;
                    Real v = 0.0;
                    for (std::size_t i = 0; i < 4; ++i)
                    {
                        v += 1e5 * gauss(rng);
                        row.value[i] = v;
                        row.flow[i] = 0.0;
                        row.weight[i] = 1.0;
                    }
                    for (Real &e : row.exposure)
                        e = p < kPaths ? 1e7 : 0.0;
                });
        };
        const auto setup = []
        {
            AdjustmentSetup<Real> s{};
            s.lgd_c = s.lgd_i = 0.6;
            s.margin_spread = 0.003;
            s.survival_c = s.survival_i = {0.99, 0.98};
            s.weights.cva = s.weights.dva = s.weights.unilateral = {0.01, 0.01};
            s.weights.alive = {0.98, 0.96};
            return s;
        };
        const auto solve = [&](PathAdjustments &a, std::size_t first)
        { solve_adjustments(a, {in, first, kPaths, std::size_t{1} << 30, {1.0, 1.0, 1.0, 1.0}}, setup, reader, nullptr); };
        PathAdjustments again = plan_adjustments(in, times, collateral, {}, {}), afresh = again;
        solve(again, 0);
        const std::size_t cva = static_cast<std::size_t>(XvaOutput::Cva), mva = static_cast<std::size_t>(XvaOutput::Mva);
        ASSERT_FALSE(again.multipliers[cva].mean.empty());
        solve(again, kPaths);
        solve(afresh, kPaths);
        EXPECT_TRUE(afresh.multipliers[cva].mean.empty());
        EXPECT_FALSE(afresh.multipliers[mva].mean.empty());
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
        {
            EXPECT_EQ(again.multipliers[o].mean, afresh.multipliers[o].mean) << o;
            EXPECT_EQ(again.multipliers[o].variance, afresh.multipliers[o].variance) << o;
            EXPECT_EQ(again.multipliers[o].average, afresh.multipliers[o].average) << o;
            EXPECT_EQ(again.multipliers[o].today, afresh.multipliers[o].today) << o;
        }
    }

    TEST(XvaRisksMarginCapital, WhatIsNotDifferentiatedIsRefusedByName)
    {
        const auto refused = [](const Case &c, const std::function<void(XvaRiskInputs &)> &change, const char *why)
        {
            const Market m = market(c);
            XvaRiskInputs in = shared_inputs<XvaRiskInputs>(m, c);
            change(in);
            const HullWhiteCurveModel model(m.x[4], m.x[5], curve(m));
            HullWhiteExposureEngine engine(model);
            book(engine);
            try
            {
                engine.xva_risks(settings(64), in);
                ADD_FAILURE() << "accepted: " << why;
            }
            catch (const InvalidInput &e)
            {
                EXPECT_NE(std::string(e.what()).find(why), std::string::npos) << e.what();
            }
        };
        const auto as_is = [](XvaRiskInputs &) {};
        Case c;
        c.margin = true;
        refused(c, as_is, "margin agreement");
        c = {};
        c.own_b = 1e-6;
        refused(c, as_is, "wrong_way_everywhere");
        c.everywhere = true;
        c.capital = ExposureMethod::InternalModel;
        refused(c, as_is, "internal model's capital");
        refused({}, [](XvaRiskInputs &in)
                { in.cost_of_capital = -0.1; }, "cost of capital");
        refused(margin_only(), [](XvaRiskInputs &in)
                { in.margin_smoothing = -1.0; }, "margin smoothing");
        // 0 asks for several.
        for (const int buckets : {0, 4})
            refused(margin_only(), [buckets](XvaRiskInputs &in)
                    { in.initial_margin->regression = {2, buckets}; }, "several buckets");
        for (const Real amount : {-1e5, std::nan("")})
        {
            refused(margin_only(), [amount](XvaRiskInputs &in)
                    { in.initial_margin->im_today = amount; }, "today's initial margin");
            refused(margin_only(), [amount](XvaRiskInputs &in)
                    { in.initial_margin->im_today = 1e5; in.initial_margin->im_today_posted = amount; }, "posted initial margin");
        }
        refused(margin_only(), [](XvaRiskInputs &in)
                { in.initial_margin->im_today_posted = 1e5; }, "posted initial margin");
        c = {};
        c.capital = ExposureMethod::InternalModel;
        refused(c, [](XvaRiskInputs &in)
                { in.capital->future_exposure = FutureExposure::PathByPath; }, "path by path");
        c.capital = ExposureMethod::SaCcr;
        refused(c, [](XvaRiskInputs &in)
                { in.capital->trades.pop_back(); }, "describe each trade");
        // Trade 0 is a swap in the engine.
        refused(c, [](XvaRiskInputs &in)
                { std::swap(in.capital->trades[0], in.capital->trades[2]); }, "delta of trade 0");
        for (const Real exercise : {1.5, 2.001})
            refused(c, [exercise](XvaRiskInputs &in)
                    { in.capital->trades[2].option->exercise = exercise; }, "exercise date of trade 2");
    }

    namespace
    {
        /// The two-factor engine: a swap in dollars, one in euros, a swaption
        /// and a forward on the exchange rate.
        struct TwoCurrencies
        {
            std::vector<Real> x{0.038, 0.042, 0.022, 0.028, // zero rates at 2 and 8 years, dollar and euro
                                0.03, 0.010, 0.05, 0.008, 1.10, 0.09, 0.35, 0.25, -0.40,
                                0.03, 0.015, 0.6, 0.55, 0.004, 0.002};
            Real margin_spread = 0.003, cost_of_capital = 0.1, b = 2e-6, own_b = 0.0;

            template <class Run>
            auto on(bool with_option, const Run &run) const
            {
                const auto curve = [this](std::size_t at)
                { return DiscountCurve({2.0, 8.0}, {std::exp(-2.0 * x[at]), std::exp(-8.0 * x[at + 1])}, CurveExtrapolation::FlatForward); };
                const CrossCurrencyHullWhiteModel model(HullWhiteCurveModel(x[4], x[5], curve(0)),
                                                        HullWhiteCurveModel(x[6], x[7], curve(2)), x[8], x[9],
                                                        {x[10], x[11], x[12]});
                CrossCurrencyExposureEngine engine(model);
                engine.add_domestic(make_swap(0.0, 5.0, 0.039, 1, 2, 5e6, true));
                engine.add_foreign(make_swap(0.0, 4.0, 0.025, 1, 1, 4e6, false));
                engine.add(FXForward(1.14, 3.0, 2e6));
                if (with_option)
                    engine.add_domestic(Swaption{make_swap(2.0, 4.0, 0.041, 1, 2, 5e6, true), 2.0});
                return run(engine);
            }

            template <class Inputs>
            Inputs inputs(ExposureMethod method) const
            {
                Inputs in;
                in.counterparty = CreditCurve(x[13]);
                in.own = CreditCurve(x[14]);
                in.lgd_counterparty = x[15];
                in.lgd_own = x[16];
                in.borrowing_spread = x[17];
                in.lending_spread = x[18];
                in.csa = Csa{};
                in.csa->threshold_counterparty = 3e4;
                in.initial_margin.emplace();
                in.initial_margin_spread = margin_spread;
                in.capital.emplace();
                in.capital->method = method;
                in.capital->pd = 0.02;
                in.cost_of_capital = cost_of_capital;
                in.wrong_way_b = b;
                in.own_wrong_way_b = own_b;
                in.wrong_way_everywhere = own_b != 0.0;
                sa_ccr::Trade t;
                t.subclass = sa_ccr::SubClass::InterestRate;
                t.hedging_set = "USD";
                t.notional = 5e6;
                t.maturity = t.end = 5.0;
                in.capital->trades.push_back(t);
                t.hedging_set = "EUR";
                t.notional = 4e6 * x[8]; // converted at the exchange rate
                t.maturity = t.end = 4.0;
                t.long_primary_risk_factor = false;
                in.capital->trades.push_back(t);
                t = {};
                t.subclass = sa_ccr::SubClass::ForeignExchange;
                t.hedging_set = "EURUSD";
                t.notional = 2e6 * x[8];
                t.maturity = 3.0;
                in.capital->trades.push_back(t);
                in.capital->margin = sa_ccr::MarginAgreement{};
                in.capital->margin->threshold = 3e4;
                if constexpr (std::is_same_v<Inputs, XvaRiskInputs>)
                    in.capital_follows_spot = {false, true, true};
                return in;
            }
        };
    } // namespace

    class TwoFactorMarginCapitalRisks : public ::testing::TestWithParam<bool>
    {
      protected:
        /// The internal model with a swaption, or SA-CCR on linear trades with
        /// both hazards read by every adjustment.
        bool sa_ccr_everywhere() const { return GetParam(); }
        ExposureMethod method() const
        {
            return sa_ccr_everywhere() ? ExposureMethod::SaCcr : ExposureMethod::InternalModel;
        }
        TwoCurrencies market() const
        {
            TwoCurrencies m;
            if (sa_ccr_everywhere())
                m.own_b = 1.5e-6;
            return m;
        }
        XvaValues values(const TwoCurrencies &m, std::size_t paths, const std::vector<Real> &widths,
                         Real smoothing = 0.05) const
        {
            XvaRiskInputs in = m.inputs<XvaRiskInputs>(method());
            in.smoothing_widths = widths;
            in.exercise_smoothing = smoothing;
            if (smoothing == 0.0)
                in.margin_smoothing = 0.0;
            return m.on(!sa_ccr_everywhere(), [&](CrossCurrencyExposureEngine &e)
                        { return e.xva_values(settings(paths), in); });
        }
    };

    TEST_P(TwoFactorMarginCapitalRisks, TheValuesAreThoseOfTheReport)
    {
        const TwoCurrencies m = market();
        const XvaValues direct = values(m, 2000, {}, 0.0);
        const XvaInputs in = m.inputs<XvaInputs>(method());
        ExposureSimulationSettings s = settings(2000);
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
        const XvaReport report = xva_report(m.on(!sa_ccr_everywhere(), [&](CrossCurrencyExposureEngine &e)
                                                 { return e.simulate(s); }),
                                            in);
        const std::array<Real, kXvaOutputs> expected =
            sa_ccr_everywhere()
                ? std::array<Real, kXvaOutputs>{report.wrong_way->cva.value, report.wrong_way->dva.value,
                                                report.wrong_way->fca.value, report.wrong_way->fba.value,
                                                report.wrong_way->cva_unilateral.value, report.wrong_way->mva.value,
                                                report.wrong_way->kva.value}
                : std::array<Real, kXvaOutputs>{report.cva.value, report.dva.value, report.fca, report.fba,
                                                report.cva_unilateral, report.mva, report.kva};
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
        {
            EXPECT_NEAR(direct.values[o].value, expected[o], 1e-9 * std::abs(expected[o])) << "output " << o;
            EXPECT_NE(expected[o], 0.0);
        }
    }

    TEST_P(TwoFactorMarginCapitalRisks, TheAdjointIsTheBump)
    {
        const TwoCurrencies base = market();
        const std::size_t paths = 512;
        const XvaRisks adjoint =
            base.on(!sa_ccr_everywhere(), [&](CrossCurrencyExposureEngine &e)
                    { return e.xva_risks(settings(paths), base.inputs<XvaRiskInputs>(method())); });
        const auto factors = [this](TwoCurrencies &m)
        {
            std::vector<Real *> out;
            for (Real &x : m.x)
                out.push_back(&x);
            for (Real *x : {&m.margin_spread, &m.cost_of_capital, &m.b})
                out.push_back(x);
            if (sa_ccr_everywhere())
                out.push_back(&m.own_b);
            return out;
        };
        TwoCurrencies listed = base;
        const std::size_t P = adjoint.factors.size();
        ASSERT_EQ(P, factors(listed).size());
        for (std::size_t j = 0; j < P; ++j)
        {
            TwoCurrencies up = base, down = base;
            const Real level = *factors(up)[j];
            EXPECT_DOUBLE_EQ(level, adjoint.levels[j]) << adjoint.labels[j];
            // Smaller than for one currency: a path of this sample changes
            // sides of its margin a few 1e-9 of a rate away.
            const Real h = 5e-8 * std::max(std::abs(level), j < base.x.size() ? 0.01 : 0.0);
            *factors(up)[j] += h;
            *factors(down)[j] -= h;
            const XvaValues high = values(up, paths, adjoint.smoothing_widths);
            const XvaValues low = values(down, paths, adjoint.smoothing_widths);
            for (std::size_t o = 0; o < kXvaOutputs; ++o)
            {
                const Real bump = (high.values[o].value - low.values[o].value) / (2.0 * h);
                EXPECT_NEAR(adjoint.risks[o * P + j], bump,
                            2e-5 * std::abs(bump) + 1e-5 * std::abs(adjoint.values[o].value) / std::max(std::abs(level), 0.01))
                    << adjoint.labels[j] << ", output " << o;
            }
        }
    }

    INSTANTIATE_TEST_SUITE_P(Cases, TwoFactorMarginCapitalRisks, ::testing::Bool());

    // Without collateral the capital is mostly its add-on, half of which is
    // converted at the exchange rate; so are the weights of the effective
    // maturity.
    TEST(TwoFactorCapitalRisks, TheAddOnsConvertedAtTheSpotMoveWithIt)
    {
        TwoCurrencies base;
        base.b = 0.0;
        const auto inputs = [](const TwoCurrencies &m)
        {
            XvaRiskInputs in = m.inputs<XvaRiskInputs>(ExposureMethod::SaCcr);
            in.csa.reset();
            in.initial_margin.reset();
            in.capital->margin.reset();
            return in;
        };
        const auto kva = [&](Real spot)
        {
            TwoCurrencies m = base;
            m.x[8] = spot;
            return m.on(false, [&](CrossCurrencyExposureEngine &e)
                        { return e.xva_values(settings(512), inputs(m)); })
                .values[static_cast<std::size_t>(XvaOutput::Kva)]
                .value;
        };
        const XvaRiskInputs in = inputs(base);
        const auto run = [&](const XvaRiskInputs &with)
        { return base.on(false, [&](CrossCurrencyExposureEngine &e)
                         { return e.xva_risks(settings(512), with); }); };
        const XvaRisks risks = run(in);
        const std::size_t spot = static_cast<std::size_t>(
            std::find(risks.factors.begin(), risks.factors.end(), XvaRiskFactor::Spot) - risks.factors.begin());
        const Real h = 1e-6, bump = (kva(base.x[8] + h) - kva(base.x[8] - h)) / (2.0 * h);
        EXPECT_NEAR(risks.risk(XvaOutput::Kva, spot).value, bump, 1e-5 * std::abs(bump));

        // Left out, or not one per trade, it is refused.
        XvaRiskInputs wrong = in;
        wrong.capital_follows_spot.clear();
        EXPECT_THROW(run(wrong), InvalidInput);
        wrong.capital_follows_spot = {false, true};
        EXPECT_THROW(run(wrong), InvalidInput);
    }

    namespace
    {
        /// A number and its derivative.
        struct WithSlope
        {
            Real v = 0.0, d = 0.0;
            WithSlope(Real value = 0.0, Real slope = 0.0)
                : v(value), d(slope) {}
            friend WithSlope operator+(WithSlope a, WithSlope b) { return {a.v + b.v, a.d + b.d}; }
            friend WithSlope operator*(WithSlope a, WithSlope b) { return {a.v * b.v, a.d * b.v + a.v * b.d}; }
            friend WithSlope operator/(WithSlope a, WithSlope b)
            {
                const Real q = a.v / b.v;
                return {q, (a.d - q * b.d) / b.v};
            }
            friend bool operator<(WithSlope a, WithSlope b) { return a.v < b.v; }
            friend WithSlope exp(WithSlope a) { return {std::exp(a.v), std::exp(a.v) * a.d}; }
        };
    } // namespace

    // An option about to expire far out of the money: its add-on underflows,
    // under a value well below the collateral. Slope 0 x inf before.
    TEST(SaCcrMultiplier, HasASlopeOnAVanishingAddOnAndTheSameValue)
    {
        for (const Real add_on : {1e4, 1.0, 1e-50, 1e-140, 1e-153, 1e-200, 1e-300})
        {
            const WithSlope m = sa_ccr::multiplier_of(WithSlope(-1e5, 1.0), WithSlope(add_on, 1.0));
            EXPECT_TRUE(std::isfinite(m.d)) << add_on;
            EXPECT_EQ(m.v, 0.05 + 0.95 * std::exp(-1e5 / (1.9 * add_on))) << add_on;
        }
        // Around the switch to the floor, no bit moves.
        for (Real x = 48.0; x < 52.0; x += 0.01)
            EXPECT_EQ(sa_ccr::multiplier_of(-1.9 * x, 1.0),
                      sa_ccr::multiplier_floor +
                          (1.0 - sa_ccr::multiplier_floor) *
                              std::exp(-1.9 * x / (2.0 * (1.0 - sa_ccr::multiplier_floor))));
    }
} // namespace quantModeling
