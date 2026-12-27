#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/initial_margin.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include "support/xva_book.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// Lot X5 of blueprint/wp/23-xva.md: dynamic initial margin by regression,
// MVA and ColVA. The margin is backtested on paths it was not fitted on.

namespace quantModeling
{
    namespace
    {
        constexpr Time kMpor = 10.0 / 250.0;

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.04));
        }

        InterestRateSwap par_swap(const HullWhiteCurveModel &m, Time tenor, bool payer,
                                  Real notional = 100.0)
        {
            const Real par =
                value_swap(make_swap(0.0, tenor, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                    .par_rate;
            return make_swap(0.0, tenor, par, 1, 1, notional, payer);
        }

        /// A 10-year payer swap and a 5-year receiver, on a grid with the
        /// lagged dates and the cash flows kept.
        ExposurePaths simulate(const HullWhiteCurveModel &m, std::uint64_t seed, std::size_t paths = 20000,
                               Real quantity = 1.0)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(par_swap(m, 10.0, true), quantity);
            engine.add(par_swap(m, 5.0, false, 60.0), quantity);
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            s.keep_cashflows = true;
            s.grid.margin_period_of_risk = kMpor;
            return engine.simulate(s);
        }
    } // namespace

    // ── Values worth nothing are not ranked (#899) ───────────────────────────

    TEST(InitialMargin, ABucketIsNeverCutAmongTheRowsWorthNothing)
    {
        const RegressionSettings cubics{3, 6};
        const auto plan = [&](RowRange worthless)
        { return bucket_plan(6000, 1, cubics, worthless); };
        using Cuts = std::vector<std::size_t>;
        const Cuts equal{0, 1000, 2000, 3000, 4000, 5000, 6000};
        // No cut among them: the plan of any other fit.
        for (const RowRange none : {RowRange{}, RowRange{5100, 5900}, RowRange{4000, 5000}, RowRange{3000, 3000}})
        {
            EXPECT_EQ(plan(none).cut, equal);
            EXPECT_EQ(plan(none).degree, (std::vector<int>(6, 3)));
        }
        // One cut among them, at the end, at the start, in the middle.
        EXPECT_EQ(plan({4500, 6000}).cut, (Cuts{0, 1000, 2000, 3000, 4000, 4500, 6000}));
        EXPECT_EQ(plan({4500, 6000}).degree, (std::vector<int>{3, 3, 3, 3, 3, 0}));
        EXPECT_EQ(plan({0, 3500}).cut, (Cuts{0, 3500, 4000, 5000, 6000}));
        EXPECT_EQ(plan({0, 3500}).degree, (std::vector<int>{0, 3, 3, 3}));
        EXPECT_EQ(plan({2500, 3500}).cut, (Cuts{0, 1000, 2000, 2500, 3500, 4000, 5000, 6000}));
        EXPECT_EQ(plan({2500, 3500}).degree, (std::vector<int>{3, 3, 3, 0, 3, 3, 3}));
        // A neighbour too thin for a cubic takes the next one's rows.
        EXPECT_EQ(plan({4020, 6000}).cut, (Cuts{0, 1000, 2000, 3000, 4020, 6000}));
        EXPECT_EQ(plan({0, 2980}).cut, (Cuts{0, 2980, 4000, 5000, 6000}));
        // A side with few rows has a lower degree, down to the mean: it never
        // joins them, or its moves would be the margin of all of them.
        EXPECT_EQ(plan({9, 5995}).cut, (Cuts{0, 9, 5995, 6000}));
        EXPECT_EQ(plan({9, 5995}).degree, (std::vector<int>{0, 0, 0}));
        EXPECT_EQ(plan({25, 6000}).cut, (Cuts{0, 25, 6000}));
        EXPECT_EQ(plan({25, 6000}).degree, (std::vector<int>{1, 0}));
        // One bucket, the site's setting: nothing is cut, nothing changes.
        EXPECT_EQ(bucket_plan(6000, 1, {2, 1}, {1000, 6000}).cut, (Cuts{0, 6000}));
        EXPECT_EQ(bucket_plan(6000, 1, {2, 1}, {1000, 6000}).degree, (std::vector<int>{2}));
    }

    // A swaption alone, days before its expiry, is worth less than 1e-6 on a
    // thousand paths. Two cubes that differ by the rounding noise there is
    // between the CPU and the card give the same margins and the same CVA:
    // ranking those paths moved some margins by half the largest one and the
    // CVA by up to 1 %.
    TEST(InitialMargin, RoundingNoiseOnAnOptionWorthNothingDoesNotMoveItsMargin)
    {
        namespace book = test_support::xva_book;
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        book::fill(engine, m);
        const std::size_t swaption = 3;
        for (const std::uint64_t seed : {2026u, 1u, 2u, 3u})
            for (const RegressionSettings regression : {RegressionSettings{3, 6}, RegressionSettings{2, 4}})
            {
                SCOPED_TRACE("seed " + std::to_string(seed) + ", " + std::to_string(regression.buckets) + " buckets");
                ExposureSimulationSettings s;
                s.paths = 4873;
                s.seed = seed;
                s.keep_cashflows = true;
                s.grid.margin_period_of_risk = kMpor;
                const ExposurePaths cube = engine.simulate(s);
                ExposurePaths noisy = cube;
                std::uint64_t draw = 0;
                for (Real &v : noisy.trade_values[swaption])
                    if (v != 0.0)
                        v += 1.5e-8 * (2.0 * static_cast<Real>((draw++ * 0x9E3779B97F4A7C15ull) >> 11) * 0x1p-53 - 1.0);

                XvaInputs in;
                in.trades = {swaption};
                in.csa = Csa{};
                in.csa->margin_period_of_risk = kMpor;
                in.counterparty = CreditCurve(0.02);
                in.own = CreditCurve(0.01);
                in.initial_margin = DimSettings{};
                in.initial_margin->regression = regression;
                const auto margins = [&](const ExposurePaths &paths)
                { return DynamicInitialMargin::fit(paths, kMpor, in.trades, *in.initial_margin).margin(paths).margin; };
                const std::vector<Real> a = margins(cube), b = margins(noisy);
                Real largest = 0.0, gap = 0.0;
                for (std::size_t c = 0; c < a.size(); ++c)
                {
                    largest = std::max(largest, a[c]);
                    gap = std::max(gap, std::abs(a[c] - b[c]));
                }
                const Real cva = xva_report(cube, in).cva.value, cva_noisy = xva_report(noisy, in).cva.value;
                std::printf("[ margin    ] seed %d, %d buckets: CVA %.12g, moved by %.3g; largest margin %.6g, gap %.3g\n",
                            static_cast<int>(seed), regression.buckets, cva, cva_noisy - cva, largest, gap);
                EXPECT_LT(gap, 1e-9 * largest);
                EXPECT_NEAR(cva_noisy, cva, 1e-9 * std::abs(cva));
            }
    }

    // A payer swaption far out of the money, at its expiry: eight paths of
    // 4,873 are still worth something. Their moves are their own margin, not
    // that of the paths worth nothing: pooled, they gave each of those 1,500
    // and an expected margin of 1,500, against 64 and 69 on 200,000 paths.
    TEST(InitialMargin, TheFewPathsWorthSomethingDoNotMarginTheOthers)
    {
        namespace book = test_support::xva_book;
        const HullWhiteCurveModel m = book::model();
        const Time expiry = 3.0;
        HullWhiteExposureEngine engine(m);
        engine.add(Swaption{book::swap(m, expiry, 4.0, true, 0.06), expiry}, 1.0);
        ExposureSimulationSettings s;
        s.paths = 4873;
        s.seed = 1;
        s.grid.margin_period_of_risk = kMpor;
        const ExposurePaths cube = engine.simulate(s);
        const std::vector<MarginPeriod> periods = margin_periods(cube.times, kMpor);
        const std::size_t M = periods.size();
        std::size_t last = 0;
        while (last + 1 < M && cube.times[periods[last + 1].date] <= expiry + 1e-9)
            ++last;
        const auto value = [&](std::size_t p)
        { return cube.trade_values[0][p * cube.dates() + periods[last].lagged]; };
        Real squares = 0.0;
        for (std::size_t p = 0; p < cube.paths; ++p)
            squares += value(p) * value(p);
        const Real floor = kWorthless * std::sqrt(squares / static_cast<Real>(cube.paths));
        for (const RegressionSettings regression : {RegressionSettings{3, 6}, RegressionSettings{2, 4}})
        {
            DimSettings dim;
            dim.regression = regression;
            const auto fitted = DynamicInitialMargin::fit(cube, kMpor, {0}, dim).margin(cube);
            std::size_t live = 0;
            for (std::size_t p = 0; p < cube.paths; ++p)
                if (value(p) > floor)
                    ++live;
                else
                    EXPECT_LT(fitted.margin[p * M + last], 1e-3);
            EXPECT_EQ(live, 8u);
            EXPECT_GT(fitted.expected[last], 20.0);
            EXPECT_LT(fitted.expected[last], 200.0);
        }
    }

    // ── The margin against what it is meant to cover ─────────────────────────

    TEST(InitialMargin, BacktestOnFreshPathsTheMoveExceedsTheMarginOncePerHundred)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths fitted = simulate(m, 1), fresh = simulate(m, 2);
        const DynamicInitialMargin dim = DynamicInitialMargin::fit(fitted, kMpor);
        const InitialMargin im = dim.margin(fresh);
        const MarginBacktest backtest = backtest_initial_margin(fresh, im, kMpor);

        Real up = 0.0, down = 0.0;
        std::size_t dates = 0;
        for (std::size_t r = 0; r < backtest.times.size(); ++r)
        {
            if (!backtest.full_period[r])
            {
                // A shorter period under a margin sized for ten days: covered
                // more often than a full one.
                EXPECT_LT(backtest.uncovered_bank[r], 0.01);
                continue;
            }
            // After the last fixing of the 10-year swap its move is all drift
            // (the next test).
            if (backtest.times[r] > 9.0)
                continue;
            // 99 %: one path in a hundred on each side, date by date...
            EXPECT_GT(backtest.uncovered_bank[r], 0.005) << backtest.times[r];
            EXPECT_LT(backtest.uncovered_bank[r], 0.016) << backtest.times[r];
            EXPECT_GT(backtest.uncovered_counterparty[r], 0.005) << backtest.times[r];
            EXPECT_LT(backtest.uncovered_counterparty[r], 0.016) << backtest.times[r];
            up += backtest.uncovered_bank[r];
            down += backtest.uncovered_counterparty[r];
            ++dates;
        }
        ASSERT_GT(dates, 30u);
        // ...and on average over the dates and the two sides.
        const Real pooled = (up + down) / static_cast<Real>(2 * dates);
        EXPECT_NEAR(pooled, 0.01, 0.0015);
    }

    TEST(InitialMargin, TheDriftIsInTheMarginSoNeitherSideIsExceededMoreThanOncePerHundred)
    {
        // B1/B2 of blueprint/wp/23-xva.md §20: the margin is |drift| + z sd.
        // Over the whole profile neither side goes past 1 % by more than the
        // noise, and after the 10-year swap's last fixing -- its move all
        // drift -- the margin still covers it (13 to 40 % of exceedances
        // there when the drift was left out).
        const HullWhiteCurveModel m = model();
        const ExposurePaths fitted = simulate(m, 1), fresh = simulate(m, 2);
        const InitialMargin im = DynamicInitialMargin::fit(fitted, kMpor).margin(fresh);
        const MarginBacktest backtest = backtest_initial_margin(fresh, im, kMpor);
        Real up = 0.0, down = 0.0, late_worst = 0.0;
        std::size_t dates = 0, late = 0;
        for (std::size_t r = 0; r < backtest.times.size(); ++r)
        {
            if (!backtest.full_period[r])
                continue;
            const Real worst = std::max(backtest.uncovered_bank[r], backtest.uncovered_counterparty[r]);
            if (backtest.times[r] > 9.0)
            {
                late_worst = std::max(late_worst, worst);
                ++late;
                continue;
            }
            up += backtest.uncovered_bank[r];
            down += backtest.uncovered_counterparty[r];
            ++dates;
        }
        ASSERT_GT(late, 3u);
        RecordProperty("uncovered_up", std::to_string(up / static_cast<Real>(dates)));
        RecordProperty("uncovered_down", std::to_string(down / static_cast<Real>(dates)));
        RecordProperty("after_last_fixing_worst", std::to_string(late_worst));
        EXPECT_LT(up / static_cast<Real>(dates), 0.0115);
        EXPECT_LT(down / static_cast<Real>(dates), 0.0115);
        EXPECT_LT(late_worst, 0.02);
    }

    TEST(InitialMargin, ALowerConfidenceIsExceededMoreOften)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths fitted = simulate(m, 1, 10000), fresh = simulate(m, 2, 10000);
        DimSettings settings;
        settings.confidence = 0.95;
        const InitialMargin loose = DynamicInitialMargin::fit(fitted, kMpor, {}, settings).margin(fresh);
        const InitialMargin tight = DynamicInitialMargin::fit(fitted, kMpor).margin(fresh);
        EXPECT_NEAR(loose.today / tight.today, 1.6449 / 2.3263, 1e-3); // the two normal quantiles
        const MarginBacktest backtest = backtest_initial_margin(fresh, loose, kMpor);
        Real sum = 0.0;
        std::size_t dates = 0;
        for (std::size_t r = 0; r < backtest.times.size(); ++r)
            if (backtest.full_period[r] && backtest.times[r] <= 9.0)
            {
                sum += backtest.uncovered_bank[r] + backtest.uncovered_counterparty[r];
                dates += 2;
            }
        EXPECT_NEAR(sum / static_cast<Real>(dates), 0.05, 0.005);
    }

    // ── What the margin is a function of ─────────────────────────────────────

    TEST(InitialMargin, TheProfileRunsOffWithTheSwapsAndScalesWithThePosition)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1, 10000);
        const InitialMargin im = DynamicInitialMargin::fit(paths, kMpor).margin(paths);
        ASSERT_EQ(im.times.size(), collateral_reporting_dates(paths, kMpor).size());
        EXPECT_GT(im.today, 0.0);
        // Before the first lagged date, the margin is today's on every path.
        EXPECT_DOUBLE_EQ(im.margin[0], im.today);
        EXPECT_DOUBLE_EQ(im.expected[0] * paths.discount[0], im.discounted_expected[0]);
        // A swap's sensitivity runs off with its remaining coupons.
        const auto at = [&](Time t)
        {
            std::size_t r = 0;
            while (im.times[r] < t - 1e-9)
                ++r;
            return im.expected[r];
        };
        EXPECT_GT(at(6.5), at(8.5));
        EXPECT_GT(at(8.5), at(9.5));
        EXPECT_LT(im.expected.back(), 0.02 * im.today);
        for (const Real x : im.margin)
            ASSERT_GE(x, 0.0);

        // Twice the position, twice the margin, on every path.
        const ExposurePaths doubled = simulate(m, 1, 10000, 2.0);
        const InitialMargin twice = DynamicInitialMargin::fit(doubled, kMpor).margin(doubled);
        EXPECT_NEAR(twice.today, 2.0 * im.today, 1e-9 * im.today);
        for (std::size_t c = 0; c < im.margin.size(); c += 997)
            EXPECT_NEAR(twice.margin[c], 2.0 * im.margin[c], 1e-6 * im.today);

        // Netting: the receiver offsets the payer, so the set needs less
        // margin than the payer alone.
        EXPECT_LT(im.today, DynamicInitialMargin::fit(paths, kMpor, {0}).today());
    }

    TEST(InitialMargin, AnchoredOnTodaysAmountTheWholeProfileScales)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1, 5000);
        const DynamicInitialMargin plain = DynamicInitialMargin::fit(paths, kMpor);
        DimSettings settings;
        settings.im_today = 3.0; // a SIMM amount computed elsewhere
        const DynamicInitialMargin anchored = DynamicInitialMargin::fit(paths, kMpor, {}, settings);
        EXPECT_DOUBLE_EQ(anchored.today(), 3.0);
        EXPECT_DOUBLE_EQ(anchored.scaling(), 3.0 / plain.today());
        const InitialMargin a = plain.margin(paths), b = anchored.margin(paths);
        for (std::size_t r = 0; r < a.times.size(); ++r)
            EXPECT_NEAR(b.expected[r], anchored.scaling() * a.expected[r], 1e-12 * (1.0 + a.expected[r]));
        EXPECT_DOUBLE_EQ(plain.scaled(2.0).today(), 2.0 * plain.today());
    }

    TEST(InitialMargin, EachSideStartsFromItsOwnAmountToday)
    {
        // #824: SIMM asks two amounts of an option book.
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1, 3000);
        DimSettings settings;
        settings.im_today = 3.0;
        const DynamicInitialMargin one = DynamicInitialMargin::fit(paths, kMpor, {}, settings);
        EXPECT_FALSE(one.two_sided());
        settings.im_today_posted = 2.4;
        const DynamicInitialMargin two = DynamicInitialMargin::fit(paths, kMpor, {}, settings);
        ASSERT_TRUE(two.two_sided());
        EXPECT_DOUBLE_EQ(two.posted().today(), 2.4);
        EXPECT_FALSE(two.scaled(2.0).two_sided());
        // The margin received does not see the other anchor.
        const InitialMargin received = two.margin(paths, MarginPaths::Fitted);
        const InitialMargin posted = two.posted().margin(paths, MarginPaths::Fitted);
        EXPECT_EQ(received.margin, one.margin(paths, MarginPaths::Fitted).margin);
        // The margin posted is the profile anchored on its own amount, its
        // errors included.
        DimSettings alone;
        alone.im_today = 2.4;
        const InitialMargin want = DynamicInitialMargin::fit(paths, kMpor, {}, alone).margin(paths, MarginPaths::Fitted);
        EXPECT_EQ(posted.margin, want.margin);
        EXPECT_EQ(posted.expected_error, want.expected_error);
        // What a kernel evaluates.
        const InitialMarginTable table = two.table();
        const InitialMarginView v = view(table);
        const std::size_t dates = received.times.size(), n = paths.dates();
        for (std::size_t p = 0; p < paths.paths; p += 97)
            for (std::size_t r = 0; r < dates; ++r)
            {
                Real value = 0.0;
                if (table.lagged[r] >= 0)
                    for (const std::vector<Real> &trade : paths.trade_values)
                        value += trade[p * n + static_cast<std::size_t>(table.lagged[r])];
                const InitialMarginAmounts at = initial_margins_at(v, static_cast<int>(r), value);
                ASSERT_NEAR(at.received, received.margin[p * dates + r], 1e-12 * 3.0);
                ASSERT_NEAR(at.posted, posted.margin[p * dates + r], 1e-12 * 3.0);
            }
        // A posted amount alone, or of the wrong sign.
        settings.im_today_posted = -1.0;
        EXPECT_THROW(DynamicInitialMargin::fit(paths, kMpor, {}, settings), InvalidInput);
        settings.im_today_posted = 1.0;
        settings.im_today.reset();
        EXPECT_THROW(DynamicInitialMargin::fit(paths, kMpor, {}, settings), InvalidInput);
    }

    // ── The regression's own noise in the error (#154 P1) ───────────────────

    namespace
    {
        /// Standard deviation of estimates between seeds over their mean
        /// reported error.
        struct SeedSpread
        {
            std::vector<Real> values;
            Real reported = 0.0;
            void add(Real value, Real error)
            {
                values.push_back(value);
                reported += error;
            }
            Real ratio() const
            {
                const Real count = static_cast<Real>(values.size());
                Real mean = 0.0, variance = 0.0;
                for (const Real v : values)
                    mean += v / count;
                for (const Real v : values)
                    variance += (v - mean) * (v - mean) / (count - 1.0);
                return std::sqrt(variance) / (reported / count);
            }
        };
    } // namespace

    TEST(InitialMargin, EvaluatedOnItsOwnPathsTheMarginIsUnchangedAndTheInfluenceHasNoMean)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 3, 4000);
        DimSettings settings;
        settings.im_today = 3.0;
        for (const DynamicInitialMargin &dim :
             {DynamicInitialMargin::fit(paths, kMpor), DynamicInitialMargin::fit(paths, kMpor, {}, settings)})
        {
            const InitialMargin apart = dim.margin(paths), own = dim.margin(paths, MarginPaths::Fitted);
            // The margin itself does not depend on how its error is read.
            EXPECT_EQ(own.margin, apart.margin);
            EXPECT_EQ(own.expected, apart.expected);
            EXPECT_TRUE(apart.influence.empty());
            const std::size_t n = own.times.size(), N = own.paths;
            ASSERT_EQ(own.influence.size(), N * n);
            for (std::size_t r = 0; r < n; ++r)
            {
                // The least-squares normal equations: the influences sum to
                // zero, so the linearised estimator has the estimate's mean.
                Real sum = 0.0, scale = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    sum += own.influence[p * n + r];
                    scale += std::abs(own.influence[p * n + r]);
                }
                EXPECT_LE(std::abs(sum), 1e-9 * (scale + own.discounted_expected[r])) << r;
            }
        }
    }

    // The spread of E[IM(t)] between seeds against its reported error, on the
    // fitting paths (xva_report's case) and on paths apart from the fit (a
    // pilot's, the engine's case), anchored on today's amount: the anchor's
    // ratio im_today / today_ is an estimate too. With 24 runs the standard
    // deviation between them is known to about 1 / sqrt(2 x 23) = 15 %: three
    // of those around 1 is [0.56, 1.44], as in testXvaReport. Measured 0.90,
    // 0.76, 0.82 and 1.21 at 0.5, 2, 5 and 8 years on the fitting paths, the
    // same within 0.01 apart, 1.07 for the sum over the dates. On
    // testXvaReport's book anchored the same way, the dispersion of D IM
    // alone gave 23 to 59.
    TEST(InitialMargin, TheMarginAloneIsTheFittedModelsToTheBit)
    {
        // What the shares of each trade take (#154 B4): no noise, no second
        // evaluation, the same amounts.
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 42, 1500);
        for (const RegressionSettings &regression : {RegressionSettings{2, 1}, RegressionSettings{3, 4}})
            for (const std::vector<std::size_t> &trades : {std::vector<std::size_t>{}, std::vector<std::size_t>{1}})
            {
                DimSettings settings;
                settings.regression = regression;
                const InitialMargin full =
                    DynamicInitialMargin::fit(paths, kMpor, trades, settings).scaled(1.3).margin(paths, MarginPaths::Fitted);
                const InitialMargin alone = DynamicInitialMargin::fitted_margin(paths, kMpor, trades, settings, 1.3);
                EXPECT_EQ(alone.margin, full.margin);
                EXPECT_EQ(alone.times, full.times);
                EXPECT_EQ(alone.today, full.today);
                EXPECT_EQ(alone.scaling, full.scaling);
                EXPECT_EQ(alone.expected, full.expected);
                EXPECT_EQ(alone.discounted_expected, full.discounted_expected);
                EXPECT_TRUE(alone.influence.empty());
            }
        EXPECT_THROW(DynamicInitialMargin::fitted_margin(paths, kMpor, {}, {}, -1.0), InvalidInput);
    }

    TEST(InitialMargin, TheErrorOfTheProfileHoldsTheRegressionsNoiseBetweenSeeds)
    {
        const HullWhiteCurveModel m = model();
        DimSettings settings;
        settings.im_today = 3.0;
        const std::array<Time, 4> dates = {0.5, 2.0, 5.0, 8.0};
        std::array<SeedSpread, 4> own, apart;
        SeedSpread sum;
        for (std::uint64_t seed = 1; seed <= 24; ++seed)
        {
            const ExposurePaths paths = simulate(m, seed, 2000), fresh = simulate(m, 100 + seed, 2000);
            const DynamicInitialMargin dim = DynamicInitialMargin::fit(paths, kMpor, {}, settings);
            const InitialMargin a = dim.margin(paths, MarginPaths::Fitted), b = dim.margin(fresh);
            for (std::size_t k = 0; k < dates.size(); ++k)
            {
                const std::size_t r = static_cast<std::size_t>(
                    std::lower_bound(a.times.begin(), a.times.end(), dates[k] - 1e-9) - a.times.begin());
                own[k].add(a.expected[r], a.expected_error[r]);
                apart[k].add(b.expected[r], b.expected_error[r]);
            }
            // A sum over the dates, as the MVA weighs them, from the fit apart.
            const std::vector<Real> weights(b.times.size(), 1.0);
            Real total = 0.0, conditional = 0.0;
            for (const Real x : b.discounted_expected)
                total += x;
            {
                Real s = 0.0, s2 = 0.0;
                const std::size_t n = b.times.size(), grid = fresh.dates();
                std::vector<std::size_t> index(n);
                for (std::size_t r = 0; r < n; ++r)
                    index[r] = static_cast<std::size_t>(
                        std::lower_bound(fresh.times.begin(), fresh.times.end(), b.times[r] - 1e-12) -
                        fresh.times.begin());
                for (std::size_t p = 0; p < b.paths; ++p)
                {
                    Real x = 0.0;
                    for (std::size_t r = 0; r < n; ++r)
                        x += fresh.discount_weight[p * grid + index[r]] * b.margin[p * n + r];
                    s += x;
                    s2 += x * x;
                }
                const Real count = static_cast<Real>(b.paths), mean = s / count;
                conditional = (s2 / count - mean * mean) / (count - 1.0);
            }
            sum.add(total, std::sqrt(conditional + dim.fit_variance(weights)));
        }
        for (std::size_t k = 0; k < dates.size(); ++k)
        {
            EXPECT_GT(own[k].ratio(), 0.56) << dates[k];
            EXPECT_LT(own[k].ratio(), 1.44) << dates[k];
            EXPECT_GT(apart[k].ratio(), 0.56) << dates[k];
            EXPECT_LT(apart[k].ratio(), 1.44) << dates[k];
        }
        EXPECT_GT(sum.ratio(), 0.56);
        EXPECT_LT(sum.ratio(), 1.44);
    }

    TEST(InitialMargin, RejectsWhatItCannotUse)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1, 2000);
        DimSettings settings;
        settings.confidence = 0.4;
        EXPECT_THROW(DynamicInitialMargin::fit(paths, kMpor, {}, settings), InvalidInput);
        settings = {};
        settings.im_today = -1.0;
        EXPECT_THROW(DynamicInitialMargin::fit(paths, kMpor, {}, settings), InvalidInput);
        EXPECT_THROW(DynamicInitialMargin::fit(paths, kMpor, {5}), InvalidInput);
        EXPECT_THROW(DynamicInitialMargin::fit(paths, 0.0), InvalidInput);
        // A grid built without the lagged dates of this MPoR.
        EXPECT_THROW(DynamicInitialMargin::fit(paths, 0.0123), InvalidInput);
        const DynamicInitialMargin dim = DynamicInitialMargin::fit(paths, kMpor);
        EXPECT_THROW(dim.scaled(-1.0), InvalidInput);
        // Paths on another grid.
        HullWhiteExposureEngine engine(m);
        engine.add(par_swap(m, 3.0, true));
        ExposureSimulationSettings s;
        s.paths = 100;
        EXPECT_THROW(dim.margin(engine.simulate(s)), InvalidInput);
        // Fitted on 2 000 paths: another cube cannot be the fitting one.
        EXPECT_THROW(dim.margin(simulate(m, 2, 1000), MarginPaths::Fitted), InvalidInput);
        EXPECT_THROW(dim.fit_variance({1.0}), InvalidInput);
        InitialMargin wrong = dim.margin(paths);
        wrong.paths = 1;
        EXPECT_THROW(backtest_initial_margin(paths, wrong, kMpor), InvalidInput);
    }

    // ── Exposure under initial margin, MVA, ColVA ────────────────────────────

    TEST(InitialMargin, UnderInitialMarginTheExposureIsWhatTheMarginLeavesUncovered)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1);
        Csa csa; // zero thresholds, no minimum transfer amount: a perfect CSA
        csa.margin_period_of_risk = kMpor;
        // Flows of the period stay in the close-out: the move the margin was
        // sized on.
        CollateralSettings variation_only;
        variation_only.cashflows = MarginPeriodCashflows::Withheld;
        const InitialMargin im = DynamicInitialMargin::fit(paths, kMpor).margin(paths);
        CollateralSettings with_margin = variation_only;
        with_margin.initial_margin_received_paths = im.margin;
        with_margin.initial_margin_posted_paths = im.margin;

        const ExposurePaths vm = collateralise(paths, csa, {}, variation_only);
        const ExposurePaths vm_im = collateralise(paths, csa, {}, with_margin);
        const ExposureStatistics a = exposure_statistics(vm), b = exposure_statistics(vm_im);
        // Variation margin leaves the ten-day move; initial margin leaves the
        // tail of it beyond 99 %: a few percent of the exposure.
        const Real peak = *std::max_element(a.ee.begin(), a.ee.end());
        EXPECT_LT(*std::max_element(b.ee.begin(), b.ee.end()), 0.03 * peak);
        // On each date, some exposure is left on about one path in a hundred.
        const std::size_t dates = vm_im.dates();
        std::size_t checked = 0;
        for (std::size_t r = 0; r < dates; ++r)
        {
            if (vm_im.times[r] < kMpor || vm_im.times[r] > 9.0)
                continue;
            std::size_t exposed = 0;
            for (std::size_t p = 0; p < vm_im.paths; ++p)
                exposed += vm_im.trade_values[0][p * dates + r] > 0.0;
            const Real share = static_cast<Real>(exposed) / static_cast<Real>(vm_im.paths);
            EXPECT_GT(share, 0.004) << vm_im.times[r];
            EXPECT_LT(share, 0.018) << vm_im.times[r];
            ++checked;
        }
        EXPECT_GT(checked, 30u);
        // A path-dependent margin of the wrong shape is refused.
        with_margin.initial_margin_received_paths.pop_back();
        EXPECT_THROW(collateralise(paths, csa, {}, with_margin), InvalidInput);
    }

    TEST(InitialMargin, MvaIsTheFundingOfTheMarginPosted)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = simulate(m, 1, 5000);
        const InitialMargin im = DynamicInitialMargin::fit(paths, kMpor).margin(paths);
        const CreditCurve safe(0.0), risky(0.02);
        const Real spread = 0.005;
        // Without default: minus the spread times the time integral of the
        // discounted expected margin.
        Real integral = 0.0;
        Time previous = 0.0;
        for (std::size_t r = 0; r < im.times.size(); ++r)
        {
            integral += (r == 0 ? im.discounted_expected[0]
                                : 0.5 * (im.discounted_expected[r - 1] + im.discounted_expected[r])) *
                        (im.times[r] - previous);
            previous = im.times[r];
        }
        const Real cost = mva(im.times, im.discounted_expected, safe, safe, spread);
        EXPECT_NEAR(cost, -spread * integral, 1e-12 * integral);
        EXPECT_LT(cost, 0.0);
        EXPECT_EQ(mva(im.times, im.discounted_expected, safe, safe, 0.0), 0.0);
        // The cost stops when either party defaults.
        EXPECT_GT(mva(im.times, im.discounted_expected, risky, safe, spread), cost);
        // Order of magnitude: about today's margin funded over the weighted
        // life of the profile.
        EXPECT_GT(-cost, spread * im.today * 3.0);
        EXPECT_LT(-cost, spread * im.today * 10.0);
    }

    TEST(InitialMargin, ColvaIsTheCostOfTheRatePaidOnTheCollateralHeld)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        // A payer swap struck 1 % below the market: an asset, so the bank
        // holds collateral.
        InterestRateSwap swap = par_swap(m, 10.0, true);
        swap.fixed_rate -= 0.01;
        engine.add(swap);
        ExposureSimulationSettings s;
        s.paths = 5000;
        s.grid.margin_period_of_risk = kMpor;
        const ExposurePaths paths = engine.simulate(s);
        Csa csa;
        csa.margin_period_of_risk = kMpor;
        const std::vector<std::size_t> reporting = collateral_reporting_dates(paths, kMpor);
        std::vector<Time> times;
        for (const std::size_t i : reporting)
            times.push_back(paths.times[i]);

        const std::vector<Real> held = discounted_expected_collateral(paths, csa);
        ASSERT_EQ(held.size(), times.size());
        // Under a perfect CSA the collateral is the value ten days earlier:
        // its discounted expectation is that of the value at the lagged date,
        // up to ten days of discounting.
        const ExposureStatistics open = exposure_statistics(paths);
        const std::vector<MarginPeriod> periods = margin_periods(paths.times, kMpor);
        for (std::size_t r = 0; r < times.size(); r += 5)
            if (periods[r].lagged != MarginPeriod::kToday)
            {
                EXPECT_NEAR(held[r], open.discounted_efv[periods[r].lagged],
                            0.01 * paths.trade_values_today[0] +
                                4.0 * open.discounted_efv_error[periods[r].lagged]);
            }
        EXPECT_GT(held.front(), 0.0);

        const CreditCurve safe(0.0);
        // The CSA pays 25 bp above the discount rate on what the bank holds:
        // a cost. 25 bp below: a gain of the same size.
        const Real cost = colva(times, held, safe, safe, 0.0025);
        EXPECT_LT(cost, 0.0);
        EXPECT_DOUBLE_EQ(colva(times, held, safe, safe, -0.0025), -cost);
        EXPECT_EQ(colva(times, held, safe, safe, 0.0), 0.0);

        // No collateral agreement, no collateral, no ColVA.
        Csa none = Csa::uncollateralised();
        none.margin_period_of_risk = kMpor;
        for (const Real c : discounted_expected_collateral(paths, none))
            EXPECT_EQ(c, 0.0);
        // The receiver's side posts what the payer's side holds.
        HullWhiteExposureEngine mirror(m);
        mirror.add(swap, -1.0);
        const std::vector<Real> posted = discounted_expected_collateral(mirror.simulate(s), csa);
        for (std::size_t r = 0; r < times.size(); r += 7)
            EXPECT_NEAR(posted[r], -held[r], 1e-9 * std::abs(held[r]) + 1e-12);
    }

} // namespace quantModeling
