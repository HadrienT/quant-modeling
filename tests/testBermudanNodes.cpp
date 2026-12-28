#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/bermudan_nodes.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/regression_future_value.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/hull_white_lattice_value.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// Issue #946, blueprint/wp/23-xva.md §14.31: the continuation value of
// a Hull-White Bermudan on nodes of the state. The lattice asked at every
// simulated state is the reference; the regression on a pilot, which knows
// neither the lattice nor the nodes, is the second opinion.

namespace quantModeling
{
    namespace
    {
        struct Contract
        {
            const char *name;
            Real mean_reversion = 0.03, sigma = 0.01;
            int tenor = 9;         ///< of the swap, from year 1
            int rights_a_year = 1; ///< until its end
            bool payer = true;
            Real off_the_money = 0.0; ///< added to the par rate
        };

        HullWhiteCurveModel model(const Contract &c = {""})
        {
            return HullWhiteCurveModel(c.mean_reversion, c.sigma, DiscountCurve(0.04));
        }

        BermudanSwaption bermudan(const HullWhiteCurveModel &m, const Contract &c = {""})
        {
            const Time tenor = static_cast<Time>(c.tenor);
            const Real par =
                value_swap(make_swap(1.0, tenor, 0.0, 4, 4), MultiCurve{m.discount(), m.projection()}).par_rate;
            BermudanSwaption b{make_swap(1.0, tenor, par + c.off_the_money, 4, 4, 100.0, c.payer), {}};
            for (int k = 0; k < c.tenor * c.rights_a_year; ++k)
                b.exercise_times.push_back(1.0 + static_cast<Real>(k) / static_cast<Real>(c.rights_a_year));
            return b;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 946;
            return s;
        }

        std::vector<std::size_t> dates_of(const std::vector<Time> &grid, const std::vector<Time> &times)
        {
            std::vector<std::size_t> out;
            for (const Time t : times)
                out.push_back(static_cast<std::size_t>(std::lower_bound(grid.begin(), grid.end(), t - 1e-9) - grid.begin()));
            return out;
        }

        /// The states within `reach` standard deviations of the start.
        StateRange around_zero(const HullWhiteCurveModel &m, const std::vector<Time> &grid, Real reach)
        {
            StateRange range;
            for (const Time t : grid)
            {
                range.from.push_back(-reach * std::sqrt(m.y(t)));
                range.to.push_back(reach * std::sqrt(m.y(t)));
            }
            return range;
        }

        std::vector<BucketedRegression> on_nodes(const BermudanSwaption &b, const HullWhiteCurveModel &m,
                                                 const std::vector<Time> &grid, const StateRange &range)
        {
            const HullWhiteBermudanLattice lattice(b, m);
            return bermudan_continuation(
                lattice, m, grid, dates_of(grid, b.exercise_times),
                [&](std::size_t k, Real x)
                {
                    Real value = 0.0;
                    for (const BondCashflow &c : swap_as_bonds(b.swap, b.exercise_times[k], m))
                        value += c.amount * m.zcb(b.exercise_times[k], c.time, x);
                    return value;
                },
                range);
        }

        Real worst(const std::vector<Real> &a, const std::vector<Real> &b)
        {
            Real out = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
                out = std::max(out, std::abs(a[i] - b[i]));
            return out;
        }
    } // namespace

    // The criterion of #946: within 1e-3 % of the value, at the simulated
    // states, the exercise dates included. Measured: 7e-4 % at most.
    TEST(BermudanNodes, TheyAreTheLatticeAtEverySimulatedState)
    {
        for (const Contract &c :
             {Contract{"payer"}, Contract{.name = "receiver", .payer = false},
              Contract{.name = "out of the money", .off_the_money = 0.02},
              Contract{.name = "in the money", .off_the_money = -0.02}, Contract{.name = "low vol", .sigma = 0.002},
              Contract{.name = "high vol", .sigma = 0.03}, Contract{.name = "fast reversion", .mean_reversion = 0.2},
              Contract{.name = "negative reversion", .mean_reversion = -0.02},
              Contract{.name = "30 years", .tenor = 29}, Contract{.name = "quarterly rights", .tenor = 4, .rights_a_year = 4}})
        {
            SCOPED_TRACE(c.name);
            const HullWhiteCurveModel m = model(c);
            const BermudanSwaption b = bermudan(m, c);
            HullWhiteExposureEngine engine(m);
            engine.add(b);
            engine.add(std::make_unique<testing_support::LatticeBermudanValue>(b, m));
            const ExposurePaths paths = engine.simulate(settings(300));
            const Real today = paths.trade_values_today[0];
            EXPECT_EQ(today, hull_white_bermudan_swaption(b, m));
            // A path exercised on another date would be off by far more.
            EXPECT_LT(worst(paths.trade_values[0], paths.trade_values[1]), 1e-5 * today);
        }
    }

    TEST(BermudanNodes, TheyFollowTheScenariosOfTheHistoricalMeasure)
    {
        // Rates pulled from 4 % to 1 % at twice the model's volatility: the
        // states are not where the pricing measure's are.
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        engine.add(std::make_unique<testing_support::LatticeBermudanValue>(b, m, 0.4));
        ExposureSimulationSettings s = settings(300);
        const ExposurePaths pricing = engine.simulate(s);
        s.historical = HistoricalRateDynamics{0.3, 0.01, 0.02};
        const ExposurePaths historical = engine.simulate(s);
        const Real today = historical.trade_values_today[0];
        EXPECT_LT(worst(historical.trade_values[0], historical.trade_values[1]), 1e-5 * today);
        // Back under the pricing measure, the first run's figures.
        s.historical.reset();
        EXPECT_EQ(engine.simulate(s).trade_values[0], pricing.trade_values[0]);
        // Beyond the default lattice altogether.
        s.historical = HistoricalRateDynamics{0.05, 0.10, 0.05};
        const ExposurePaths far = engine.simulate(s);
        EXPECT_TRUE(std::all_of(far.trade_values[0].begin(), far.trade_values[0].end(), [](Real v)
                                { return std::isfinite(v); }));
        EXPECT_LT(worst(far.trade_values[0], far.trade_values[1]), 1e-5 * today);
        // At a hundred times the model's volatility too: the wider lattice
        // opens its spacing instead of refusing.
        const HullWhiteCurveModel calm = model({.name = "calm", .sigma = 5e-4});
        HullWhiteExposureEngine quiet(calm);
        quiet.add(bermudan(calm));
        s.historical = HistoricalRateDynamics{0.05, 0.04, 0.05};
        const ExposurePaths extreme = quiet.simulate(s);
        EXPECT_TRUE(std::all_of(extreme.trade_values[0].begin(), extreme.trade_values[0].end(), [](Real v)
                                { return std::isfinite(v); }));
    }

    TEST(BermudanNodes, UnderACsaTheMoveOverTheMarginPeriodIsTheLattices)
    {
        // What a CSA leaves is the difference of two values ten days apart: a
        // continuation estimated date by date puts its own error in both. On
        // these dynamics the regression's EEPE is too high on every seed of
        // qm_bermudan_regression_bench margined.
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        Csa csa;
        ExposureSimulationSettings s = settings(2000);
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
        s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
        CollateralSettings withheld;
        withheld.cashflows = MarginPeriodCashflows::Withheld;
        const auto margined = [&](std::unique_ptr<FutureValue> trade)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(std::move(trade));
            return exposure_statistics(collateralise(engine.simulate(s), csa, {}, withheld));
        };
        const ExposureStatistics exact = margined(std::make_unique<testing_support::LatticeBermudanValue>(b, m, 0.3)),
                                 nodes = margined(make_future_value(b, m));
        EXPECT_GT(exact.eepe, 0.0);
        EXPECT_NEAR(nodes.eepe, exact.eepe, 1e-4 * exact.eepe);
        EXPECT_LT(worst(nodes.ee, exact.ee), 1e-3 * exact.eepe);
        EXPECT_LT(worst(nodes.pfe, exact.pfe), 1e-3 * *std::max_element(exact.pfe.begin(), exact.pfe.end()));
        s.pilot_paths = 40000;
        const ExposureStatistics fitted = margined(make_future_value(b, m, AmcSettings{}));
        EXPECT_GT(std::abs(fitted.eepe - exact.eepe), 100.0 * std::abs(nodes.eepe - exact.eepe));
    }

    TEST(BermudanNodes, WithOneRightTheyAreTheEuropeanSwaption)
    {
        const HullWhiteCurveModel m = model();
        const InterestRateSwap swap = make_swap(2.0, 8.0, 0.04, 1, 4, 100.0, true);
        HullWhiteExposureEngine engine(m);
        engine.add(Swaption{swap, 2.0});
        engine.add(BermudanSwaption{swap, {2.0}});
        ExposureSimulationSettings s = settings(2000);
        s.keep_cashflows = true;
        const ExposurePaths paths = engine.simulate(s);
        // The closed form knows nothing of the lattice.
        EXPECT_LT(worst(paths.trade_values[0], paths.trade_values[1]), 1e-4 * paths.trade_values_today[0]);
        EXPECT_LT(worst(paths.trade_cashflows[0], paths.trade_cashflows[1]), 1e-10);
    }

    TEST(BermudanNodes, TheRegressionOnAPilotAgreesWithinItsNoise)
    {
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        engine.add(make_future_value(b, m, AmcSettings{}));
        const ExposurePaths paths = engine.simulate(settings(20000));
        EXPECT_EQ(paths.pilot_paths, 80000u);
        const ExposureStatistics nodes = exposure_statistics(paths, {0}, 0.99), fitted = exposure_statistics(paths, {1}, 0.99);
        const Real today = paths.trade_values_today[0];
        EXPECT_LT(worst(nodes.ee, fitted.ee), 0.015 * today);
        EXPECT_LT(worst(nodes.pfe, fitted.pfe), 0.05 * *std::max_element(nodes.pfe.begin(), nodes.pfe.end()));
        EXPECT_GT(worst(nodes.ee, fitted.ee), 0.0);
    }

    TEST(BermudanNodes, NoPilotIsDrawnAndTheDiscountedValueIsAMartingale)
    {
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        ExposureSimulationSettings s = settings(40000);
        s.keep_cashflows = true;
        const ExposurePaths paths = engine.simulate(s);
        EXPECT_EQ(paths.pilot_paths, 0u);
        const std::size_t n = paths.dates(), N = paths.paths;
        std::vector<Real> paid(N, 0.0);
        for (std::size_t i = 0; i < n; ++i)
        {
            Real sum = 0.0, squares = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real w = paths.discount_weight[p * n + i];
                paid[p] += w * paths.trade_cashflows[0][p * n + i];
                const Real x = w * paths.trade_values[0][p * n + i] + paid[p];
                sum += x;
                squares += x * x;
            }
            const Real mean = sum / static_cast<Real>(N);
            const Real error = std::sqrt((squares / static_cast<Real>(N) - mean * mean) / static_cast<Real>(N));
            // The lattice price itself, not a sub-optimal holder's.
            EXPECT_NEAR(mean, paths.trade_values_today[0], 4.0 * error) << "date " << paths.times[i];
        }
    }

    // ── The pieces ───────────────────────────────────────────────────────────

    TEST(BermudanNodes, ThePiecesJoinAndRunOnAlongTheirTangents)
    {
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        const std::vector<Time> grid = engine.grid();
        const StateRange range = around_zero(m, grid, 6.0);
        const std::vector<BucketedRegression> value = on_nodes(b, m, grid, range);
        ASSERT_EQ(value.size(), grid.size());
        const std::size_t last = dates_of(grid, b.exercise_times).back();
        const Real today = hull_white_bermudan_swaption(b, m);
        for (std::size_t i = 0; i < grid.size(); ++i)
        {
            SCOPED_TRACE("date " + std::to_string(grid[i]));
            EXPECT_EQ(value[i].empty(), i >= last);
            if (value[i].empty())
                continue;
            EXPECT_LE(value[i].buckets(), 40u); // a linear search in the kernel
            // Neighbours share their node: no jump, and none of the slope
            // that would show in a sensitivity.
            for (std::size_t e = 0; e < value[i].edges().size(); ++e)
            {
                const Real x = value[i].edges()[e];
                EXPECT_NEAR(value[i].bucket(e)(&x), value[i].bucket(e + 1)(&x), 1e-9 * today);
            }
            // Twice as far as the range: finite, and a straight line.
            const Real step = range.to[i];
            const Real x1 = 1.5 * step, x2 = 2.0 * step, x3 = 2.5 * step;
            EXPECT_NEAR(value[i](&x3) - value[i](&x2), value[i](&x2) - value[i](&x1), 1e-9 * today);
            EXPECT_GT(value[i](&x2), value[i](&x1)); // a payer
        }
    }

    TEST(BermudanNodes, TheDayBeforeAnExerciseIsAsExactAsAnyOther)
    {
        // The trap of #946: a bend one day's move wide, in a range thirty
        // times wider. Around the boundary, node by node.
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        const std::vector<Time> grid = engine.grid();
        const std::vector<BucketedRegression> value = on_nodes(b, m, grid, around_zero(m, grid, 6.0));
        const HullWhiteBermudanLattice lattice(b, m);
        const Real today = lattice.today();
        for (const std::size_t e : dates_of(grid, b.exercise_times))
        {
            ASSERT_GT(e, 0u);
            const std::size_t i = e - 1;
            ASSERT_LT(grid[e] - grid[i], 2.0 / 365.0);
            const Real sd = std::sqrt(m.y(grid[i]));
            for (int k = -4000; k <= 4000; ++k)
            {
                const Real x = 4.0 * sd * static_cast<Real>(k) / 4000.0;
                ASSERT_NEAR(value[i](&x), lattice.value(grid[i], x), 1e-5 * today) << "t=" << grid[i] << " x=" << x;
            }
        }
    }

    TEST(BermudanNodes, WhatIsAskedMustMakeSense)
    {
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        const std::unique_ptr<FutureValue> trade = make_future_value(b, m);
        EXPECT_TRUE(trade->needs_range());
        EXPECT_FALSE(trade->needs_pilot());
        EXPECT_FALSE(trade->closed_form());
        EXPECT_TRUE(make_future_value(b.swap, m)->closed_form());
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        const std::vector<Time> grid = engine.grid();
        trade->bind(grid);
        const std::vector<Real> state(grid.size(), 0.0);
        EXPECT_THROW(trade->value(0, state.data()), InvalidInput); // no table yet
        EXPECT_EQ(trade->exercise_rule(), nullptr);
        StateRange range = around_zero(m, grid, 5.0);
        range.to.pop_back();
        EXPECT_THROW(trade->tabulate(range), InvalidInput);
        range = around_zero(m, grid, 5.0);
        range.to[3] = range.from[3];
        EXPECT_THROW(trade->tabulate(range), InvalidInput);
        range = around_zero(m, grid, 5.0);
        trade->tabulate(range);
        EXPECT_GT(trade->value(0, state.data()), 0.0);
        EXPECT_NE(trade->exercise_rule(), nullptr);
        trade->bind(grid); // a new grid forgets the table
        EXPECT_THROW(trade->value(0, state.data()), InvalidInput);
    }

    TEST(BermudanNodes, TheirRegressionTwinFollowsTheirRule)
    {
        // The twin regresses the cash flows the rule on nodes gives, on a
        // pilot that goes further than the run's own paths.
        const HullWhiteCurveModel m = model();
        const BermudanSwaption b = bermudan(m);
        HullWhiteExposureEngine engine(m);
        engine.add(b);
        engine.add(make_regression_future_value(make_future_value(b, m)));
        ExposureSimulationSettings s = settings(10000);
        s.keep_cashflows = true;
        s.pilot_dispersion = 0.02;
        const ExposurePaths paths = engine.simulate(s);
        EXPECT_EQ(paths.trade_cashflows[0], paths.trade_cashflows[1]);
        const ExposureStatistics nodes = exposure_statistics(paths, {0}, 0.99), twin = exposure_statistics(paths, {1}, 0.99);
        EXPECT_LT(worst(nodes.ee, twin.ee), 0.03 * *std::max_element(nodes.ee.begin(), nodes.ee.end()));
    }

    TEST(BermudanNodes, SameBitsWhateverTheNumberOfThreads)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(bermudan(m));
        const ExposurePaths serial = engine.simulate(settings(3000));
        ThreadPool many;
        many.start(4);
        EXPECT_EQ(engine.simulate(settings(3000), &many).trade_values, serial.trade_values);
    }

} // namespace quantModeling
