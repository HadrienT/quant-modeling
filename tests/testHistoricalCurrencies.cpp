#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/market/historical_rate_dynamics.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

// #154 M2: the historical measure of a netting set in two currencies. Two
// rates and the exchange rate estimated together, simulated together, and
// every trade still priced on each path by the risk-neutral model.

namespace quantModeling
{
    namespace
    {
        constexpr Time kWeek = 7.0 / 365.25;

        CrossCurrencyHullWhiteModel model()
        {
            return CrossCurrencyHullWhiteModel(HullWhiteCurveModel(0.03, 0.010, DiscountCurve(0.04)),
                                               HullWhiteCurveModel(0.05, 0.008, DiscountCurve(0.025)),
                                               1.10, 0.09, {0.35, 0.25, -0.40});
        }

        HistoricalCurrencyDynamics dynamics()
        {
            HistoricalCurrencyDynamics d;
            d.domestic = {0.25, 0.02, 0.007};
            d.foreign = {0.10, 0.015, 0.006};
            d.spot_drift = 0.0;
            d.spot_volatility = 0.08;
            d.domestic_foreign = 0.5;
            d.domestic_spot = -0.2;
            d.foreign_spot = 0.3;
            return d;
        }

        struct History
        {
            std::vector<Real> domestic, foreign, spot;
        };

        /// An exactly simulated history, weekly by default.
        History history(const HistoricalCurrencyDynamics &d, std::size_t n, std::uint64_t seed, Time dt = kWeek)
        {
            PhiloxGaussianSource gaussian(seed);
            const auto l = d.cholesky(dt);
            const auto step_d = d.domestic.step(dt), step_f = d.foreign.step(dt);
            History h{{0.03}, {0.02}, {1.2}};
            for (std::size_t k = 1; k < n; ++k)
            {
                const Real z0 = gaussian.next(), z1 = gaussian.next(), z2 = gaussian.next();
                h.domestic.push_back(step_d.decay * h.domestic.back() + step_d.level + l[0][0] * z0);
                h.foreign.push_back(step_f.decay * h.foreign.back() + step_f.level + l[1][0] * z0 + l[1][1] * z1);
                h.spot.push_back(h.spot.back() *
                                 std::exp((d.spot_drift - 0.5 * d.spot_volatility * d.spot_volatility) * dt +
                                          l[2][0] * z0 + l[2][1] * z1 + l[2][2] * z2));
            }
            return h;
        }

        InterestRateSwap swap(const HullWhiteCurveModel &m, Time tenor)
        {
            const MultiCurve curves{m.discount(), m.projection()};
            return make_swap(0.0, tenor, value_swap(make_swap(0.0, tenor, 0.0), curves).par_rate, 1, 4, 100.0, true);
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.historical_currencies = dynamics();
            return s;
        }

        std::size_t index_of(const std::vector<Time> &grid, Time t)
        {
            for (std::size_t i = 0; i < grid.size(); ++i)
                if (std::abs(grid[i] - t) < 1e-9)
                    return i;
            ADD_FAILURE() << "date " << t << " is not on the grid";
            return 0;
        }
    } // namespace

    // ── The estimate ─────────────────────────────────────────────────────────

    TEST(HistoricalCurrencies, TheEstimateRecoversWhatGeneratedTheHistory)
    {
        HistoricalCurrencyDynamics truth = dynamics();
        truth.domestic.mean_reversion = 0.8;
        truth.foreign.mean_reversion = 0.5;
        truth.spot_drift = 0.03;
        const std::size_t n = 5000;
        const History h = history(truth, n, 7);
        const HistoricalCurrencyEstimate e =
            estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, kWeek);
        const HistoricalCurrencyDynamics &d = e.dynamics;
        EXPECT_EQ(e.observations, n);
        EXPECT_TRUE(e.domestic_reverts && e.foreign_reverts);
        EXPECT_NEAR(d.domestic.mean_reversion, truth.domestic.mean_reversion, 4.0 * e.domestic_mean_reversion_error);
        EXPECT_NEAR(d.foreign.mean_reversion, truth.foreign.mean_reversion, 4.0 * e.foreign_mean_reversion_error);
        EXPECT_NEAR(d.domestic.long_run_rate, truth.domestic.long_run_rate, 4.0 * e.domestic_long_run_rate_error);
        EXPECT_NEAR(d.foreign.long_run_rate, truth.foreign.long_run_rate, 4.0 * e.foreign_long_run_rate_error);
        EXPECT_NEAR(d.domestic.sigma, truth.domestic.sigma, 4.0 * e.domestic_sigma_error);
        EXPECT_NEAR(d.foreign.sigma, truth.foreign.sigma, 4.0 * e.foreign_sigma_error);
        EXPECT_NEAR(d.spot_volatility, truth.spot_volatility, 4.0 * e.spot_volatility_error);
        EXPECT_NEAR(d.spot_drift, truth.spot_drift, 4.0 * e.spot_drift_error);
        const auto within = [n](Real estimate, Real rho)
        { EXPECT_NEAR(estimate, rho, 4.0 * (1.0 - rho * rho) / std::sqrt(static_cast<Real>(n))); };
        within(d.domestic_foreign, truth.domestic_foreign);
        within(d.domestic_spot, truth.domestic_spot);
        within(d.foreign_spot, truth.foreign_spot);
        // Nearly a century of weeks, and the drift of the exchange rate is
        // still not known to within half a percent a year.
        EXPECT_GT(e.spot_drift_error, 0.005);
    }

    TEST(HistoricalCurrencies, TheErrorsReportedAreTheSpreadBetweenHistories)
    {
        HistoricalCurrencyDynamics truth = dynamics();
        truth.domestic.mean_reversion = 1.5;
        truth.foreign.mean_reversion = 1.0;
        const int histories = 200;
        std::vector<Real> a, theta, sigma, mu;
        Real a_error = 0.0, theta_error = 0.0, sigma_error = 0.0, mu_error = 0.0;
        for (int i = 0; i < histories; ++i)
        {
            const History h = history(truth, 1500, 1000 + static_cast<std::uint64_t>(i));
            const auto e = estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, kWeek);
            a.push_back(e.dynamics.foreign.mean_reversion);
            theta.push_back(e.dynamics.foreign.long_run_rate);
            sigma.push_back(e.dynamics.foreign.sigma);
            mu.push_back(e.dynamics.spot_drift);
            a_error += e.foreign_mean_reversion_error / histories;
            theta_error += e.foreign_long_run_rate_error / histories;
            sigma_error += e.foreign_sigma_error / histories;
            mu_error += e.spot_drift_error / histories;
        }
        const auto spread = [](const std::vector<Real> &x)
        {
            Real mean = 0.0, sum = 0.0;
            for (const Real v : x)
                mean += v / static_cast<Real>(x.size());
            for (const Real v : x)
                sum += (v - mean) * (v - mean);
            return std::sqrt(sum / static_cast<Real>(x.size() - 1));
        };
        // Two hundred histories give a spread to 5 %, four times that here.
        EXPECT_NEAR(spread(a) / a_error, 1.0, 0.2);
        EXPECT_NEAR(spread(theta) / theta_error, 1.0, 0.2);
        EXPECT_NEAR(spread(sigma) / sigma_error, 1.0, 0.2);
        EXPECT_NEAR(spread(mu) / mu_error, 1.0, 0.2);
    }

    TEST(HistoricalCurrencies, LongStepsAndALargeVolatilityAreMappedBackExactly)
    {
        // Quarterly steps, fast reversions, 60 % of volatility: the drift's
        // half variance and the decay inside the covariances are then large.
        HistoricalCurrencyDynamics truth = dynamics();
        truth.domestic.mean_reversion = 3.0;
        truth.foreign.mean_reversion = 2.0;
        truth.spot_volatility = 0.6;
        const Time quarter = 0.25;
        const std::size_t n = 10000;
        const History h = history(truth, n, 12, quarter);
        const auto e = estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, quarter);
        const Real error = 1.0 / std::sqrt(static_cast<Real>(n));
        EXPECT_NEAR(e.dynamics.spot_drift, 0.0, 4.0 * e.spot_drift_error);
        EXPECT_LT(e.spot_drift_error, 0.1 * 0.5 * 0.6 * 0.6);
        // Mean reversions this fast are estimated too: twice the error.
        EXPECT_NEAR(e.dynamics.domestic_foreign, truth.domestic_foreign, 8.0 * error);
        EXPECT_NEAR(e.dynamics.domestic_spot, truth.domestic_spot, 8.0 * error);
        EXPECT_NEAR(e.dynamics.foreign_spot, truth.foreign_spot, 8.0 * error);
        EXPECT_NEAR(e.dynamics.domestic.sigma, truth.domestic.sigma, 8.0 * error * truth.domestic.sigma);
    }

    TEST(HistoricalCurrencies, ALevelFarFromTheSampleIsKnownByTheSpeedOfTheReturn)
    {
        // The rate is seen on its way back, far above its level: the error of
        // the level is then that of the speed, which the slope term carries.
        HistoricalCurrencyDynamics truth = dynamics();
        truth.foreign = {0.5, -0.20, 0.004};
        std::vector<Real> theta;
        Real reported = 0.0, mean = 0.0, sum = 0.0;
        const int histories = 200;
        for (int i = 0; i < histories; ++i)
        {
            const History h = history(truth, 60, 5000 + static_cast<std::uint64_t>(i));
            const auto e = estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, kWeek);
            ASSERT_TRUE(e.foreign_reverts);
            theta.push_back(e.dynamics.foreign.long_run_rate);
            reported += e.foreign_long_run_rate_error / histories;
            mean += theta.back() / histories;
        }
        for (const Real t : theta)
            sum += (t - mean) * (t - mean);
        EXPECT_NEAR(std::sqrt(sum / (histories - 1)) / reported, 1.0, 0.25);
    }

    TEST(HistoricalCurrencies, EstimatedTogetherARateIsKnownBetterThanAlone)
    {
        // The other rate tells which part of the residuals was common.
        HistoricalCurrencyDynamics truth = dynamics();
        truth.domestic.mean_reversion = truth.foreign.mean_reversion = 1.0;
        truth.domestic_foreign = 0.95;
        truth.domestic_spot = truth.foreign_spot = 0.0;
        const History h = history(truth, 1500, 3);
        const auto together = estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, kWeek);
        const auto alone = estimate_historical_rate_dynamics(h.foreign, kWeek);
        EXPECT_LT(together.foreign_mean_reversion_error, 0.8 * alone.mean_reversion_std_error);
        EXPECT_NEAR(together.dynamics.foreign.sigma, alone.dynamics.sigma, 0.01 * alone.dynamics.sigma);

        // Nothing in common: the estimate alone, but for the chance
        // correlations of the sample.
        truth.domestic_foreign = 0.0;
        const History apart = history(truth, 1500, 4);
        const auto joint = estimate_historical_currency_dynamics(apart.domestic, apart.foreign, apart.spot, kWeek);
        const auto single = estimate_historical_rate_dynamics(apart.domestic, kWeek);
        EXPECT_NEAR(joint.dynamics.domestic.mean_reversion, single.dynamics.mean_reversion,
                    0.2 * single.mean_reversion_std_error);
        EXPECT_NEAR(joint.dynamics.domestic.long_run_rate, single.dynamics.long_run_rate,
                    0.2 * single.long_run_rate_std_error);
        EXPECT_NEAR(joint.dynamics.domestic.sigma, single.dynamics.sigma, 1e-3 * single.dynamics.sigma);
    }

    TEST(HistoricalCurrencies, ARateWithoutMeasurableReversionIsARandomWalk)
    {
        const HistoricalCurrencyDynamics truth = dynamics();
        History h = history(truth, 1200, 5);
        // The foreign rate climbs all along: no level to revert to.
        for (std::size_t k = 0; k < h.foreign.size(); ++k)
            h.foreign[k] += 1e-4 * static_cast<Real>(k);
        const auto e = estimate_historical_currency_dynamics(h.domestic, h.foreign, h.spot, kWeek);
        EXPECT_FALSE(e.foreign_reverts);
        EXPECT_EQ(e.dynamics.foreign.mean_reversion, 0.0);
        EXPECT_EQ(e.foreign_mean_reversion_error, 0.0);
        EXPECT_NEAR(e.dynamics.foreign.sigma, truth.foreign.sigma, 0.1 * truth.foreign.sigma);
        EXPECT_NEAR(e.dynamics.domestic_foreign, truth.domestic_foreign, 0.1);
        // The two rates are read the same way.
        const auto swapped = estimate_historical_currency_dynamics(h.foreign, h.domestic, h.spot, kWeek);
        EXPECT_FALSE(swapped.domestic_reverts);
        EXPECT_NEAR(swapped.dynamics.domestic.sigma, e.dynamics.foreign.sigma, 1e-12);
        EXPECT_NEAR(swapped.dynamics.domestic_foreign, e.dynamics.domestic_foreign, 1e-9);
        EXPECT_NEAR(swapped.dynamics.foreign_spot, e.dynamics.domestic_spot, 1e-9);
    }

    TEST(HistoricalCurrencies, TheEstimateRefusesWhatItCannotRead)
    {
        const History h = history(dynamics(), 200, 6);
        const auto estimate = [](const std::vector<Real> &d, const std::vector<Real> &f, const std::vector<Real> &s,
                                 Time dt = kWeek)
        { return estimate_historical_currency_dynamics(d, f, s, dt); };
        std::vector<Real> shorter(h.foreign.begin(), h.foreign.end() - 1), flat(200, 0.02), negative = h.spot;
        negative[7] = -1.0;
        EXPECT_NO_THROW(estimate(h.domestic, h.foreign, h.spot));
        EXPECT_THROW(estimate(h.domestic, shorter, h.spot), InvalidInput);
        EXPECT_THROW(estimate(h.domestic, flat, h.spot), InvalidInput);
        EXPECT_THROW(estimate(h.domestic, h.domestic, h.spot), InvalidInput);
        EXPECT_THROW(estimate(h.domestic, h.foreign, negative), InvalidInput);
        EXPECT_THROW(estimate(h.domestic, h.foreign, h.spot, 0.0), InvalidInput);
        EXPECT_THROW(estimate({0.01, 0.02}, {0.01, 0.02}, {1.0, 1.1}), InvalidInput);
    }

    // ── The scenarios ────────────────────────────────────────────────────────

    TEST(HistoricalCurrencies, TheScenariosHaveTheMomentsOfTheirDynamics)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(CrossCurrencySwap(10.0, 100.0, 110.0, 0.02, 0.03));
        const std::size_t N = 40000;
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        const HistoricalCurrencyDynamics d = dynamics();
        // After a hundred steps, the law of one step: transitions are exact.
        for (const Time t : {1.0, 10.0})
        {
            const std::size_t i = index_of(cube.times, t);
            Real mean[3] = {}, second[3][3] = {}, spot = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                // Flat curves: f(0, ·) is the curve's rate.
                const Real x[3] = {scenarios.domestic[p * n + i] + 0.04, scenarios.foreign[p * n + i] + 0.025,
                                   std::log(scenarios.spot[p * n + i] / 1.10)};
                spot += scenarios.spot[p * n + i] / N;
                for (int a = 0; a < 3; ++a)
                {
                    mean[a] += x[a] / N;
                    for (int b = 0; b < 3; ++b)
                        second[a][b] += x[a] * x[b] / N;
                }
            }
            const auto l = d.cholesky(t);
            const Real expected[3] = {0.02 + (0.04 - 0.02) * std::exp(-0.25 * t),
                                      0.015 + (0.025 - 0.015) * std::exp(-0.10 * t), -0.5 * 0.08 * 0.08 * t};
            Real covariance[3][3];
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    covariance[a][b] = l[a][0] * l[b][0] + l[a][1] * l[b][1] + l[a][2] * l[b][2];
            for (int a = 0; a < 3; ++a)
            {
                EXPECT_NEAR(mean[a], expected[a], 4.0 * std::sqrt(covariance[a][a] / N)) << a << " at " << t;
                for (int b = 0; b < 3; ++b)
                    EXPECT_NEAR(second[a][b] - mean[a] * mean[b], covariance[a][b],
                                4.0 * std::sqrt(2.0 * covariance[a][a] * covariance[b][b] / N))
                        << a << " with " << b << " at " << t;
            }
            // No change is expected of an exchange rate without a drift.
            EXPECT_NEAR(spot, 1.10, 4.0 * 1.10 * 0.08 * std::sqrt(t / N));
        }
    }

    TEST(HistoricalCurrencies, AForwardIsStillPricedByTheRiskNeutralModel)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(1.12, 3.0, 100.0));
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(500), nullptr, &scenarios);
        EXPECT_EQ(cube.measure, ExposureMeasure::Historical);
        const std::size_t n = cube.dates();
        for (const Real w : cube.discount_weight)
            ASSERT_EQ(w, 1.0);
        for (const Real P : cube.discount)
            ASSERT_EQ(P, 1.0);
        for (std::size_t p = 0; p < 500; ++p)
            for (std::size_t i = 0; i < n && cube.times[i] < 3.0 - 1e-9; ++i)
            {
                const Time t = cube.times[i];
                const std::size_t at = p * n + i;
                const Real expected = 100.0 * (scenarios.spot[at] * m.foreign().zcb(t, 3.0, scenarios.foreign[at]) -
                                               1.12 * m.domestic().zcb(t, 3.0, scenarios.domestic[at]));
                ASSERT_NEAR(cube.trade_values[0][at], expected, 1e-9);
            }
        // Its value today is a price: the measure does not touch it.
        ExposureSimulationSettings pricing = settings(10);
        pricing.historical_currencies.reset();
        EXPECT_EQ(cube.trade_values_today[0], engine.simulate(pricing).trade_values_today[0]);
    }

    TEST(HistoricalCurrencies, ADomesticTradeHasTheCubeOfTheOneCurrencyEngine)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine two(m);
        two.add_domestic(swap(m.domestic(), 7.0));
        HullWhiteExposureEngine one(m.domestic());
        one.add(swap(m.domestic(), 7.0));
        const ExposureSimulationSettings s = settings(300);
        ExposureSimulationSettings alone = s;
        alone.historical_currencies.reset();
        alone.historical = s.historical_currencies->domestic;
        const ExposurePaths a = two.simulate(s), b = one.simulate(alone);
        ASSERT_EQ(a.times, b.times);
        EXPECT_EQ(a.trade_values, b.trade_values); // to the bit
        EXPECT_EQ(a.discount_weight, b.discount_weight);
    }

    TEST(HistoricalCurrencies, ARandomWalkIsTheLimitOfASlowReversion)
    {
        for (const Real a : {1e-5, 1e-9, 1e-14, 1e-17})
            EXPECT_NEAR(HistoricalRateDynamics({a, 0.02, 0.006}).step(0.1).sd, 0.006 * std::sqrt(0.1), 1e-8) << a;
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(CrossCurrencySwap(5.0, 100.0, 110.0, 0.02, 0.03));
        ExposureSimulationSettings walk = settings(200);
        walk.historical_currencies->foreign = {0.0, 0.0, 0.006};
        ExposureSimulationSettings slow = walk;
        slow.historical_currencies->foreign = {1e-7, 0.02, 0.006};
        const ExposurePaths a = engine.simulate(walk), b = engine.simulate(slow);
        for (std::size_t j = 0; j < a.trade_values[0].size(); ++j)
            ASSERT_NEAR(a.trade_values[0][j], b.trade_values[0][j], 1e-4);
    }

    TEST(HistoricalCurrencies, TheRiskProfilesCarryTheirQuantilesAndTheirCsa)
    {
        // What the page draws: the fan and the surface under this measure.
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(CrossCurrencySwap(5.0, 100.0, 110.0, 0.02, 0.03));
        engine.add_foreign(swap(m.foreign(), 4.0));
        XvaInputs in;
        in.counterparty = in.own = CreditCurve(0.02);
        in.quantile_levels = {0.05, 0.5, 0.95};
        ExposureSimulationSettings pricing = settings(4000);
        pricing.keep_cashflows = true;
        pricing.grid.margin_period_of_risk = 10.0 / 250.0;
        const ExposureSimulationSettings scenarios = pricing;
        pricing.historical_currencies.reset();
        ThreadPool pool;
        pool.start(3);
        const ExposurePaths under_q = engine.simulate(pricing), under_p = engine.simulate(scenarios, &pool);
        EXPECT_EQ(under_p.trade_values, engine.simulate(scenarios).trade_values);

        const ExposureStatistics open = historical_exposure(under_q, under_p, in);
        EXPECT_EQ(open.measure, ExposureMeasure::Historical);
        ASSERT_EQ(open.value_quantiles.size(), 3u);
        for (std::size_t i = 0; i < open.times.size(); ++i)
        {
            EXPECT_LE(open.value_quantiles[0][i], open.value_quantiles[1][i]);
            EXPECT_LE(open.value_quantiles[1][i], open.value_quantiles[2][i]);
            EXPECT_EQ(open.pfe[i], std::max(open.value_quantiles[2][i], 0.0));
        }
        in.csa = Csa{};
        const ExposureStatistics covered = historical_exposure(under_q, under_p, in);
        EXPECT_LT(covered.epe, 0.5 * open.epe);
        // An adjustment is a price: not on these scenarios.
        EXPECT_THROW(xva_report(under_p, in), InvalidInput);
    }

    TEST(HistoricalCurrencies, WhatTheMeasureDoesNotCoverIsRefused)
    {
        const CrossCurrencyHullWhiteModel m = model();
        const auto forward = [](CrossCurrencyExposureEngine &e)
        { e.add(FXForward(1.1, 1.0, 100.0)); };
        CrossCurrencyExposureEngine engine(m);
        forward(engine);
        const auto refuses = [&engine](const std::function<void(HistoricalCurrencyDynamics &)> &change)
        {
            ExposureSimulationSettings s = settings(10);
            change(*s.historical_currencies);
            EXPECT_THROW(engine.simulate(s), InvalidInput);
        };
        refuses([](auto &d)
                { d.domestic.mean_reversion = -0.1; });
        refuses([](auto &d)
                { d.foreign.sigma = 0.0; });
        refuses([](auto &d)
                { d.spot_volatility = 0.0; });
        refuses([](auto &d)
                { d.domestic_foreign = 0.99, d.domestic_spot = 0.99, d.foreign_spot = -0.99; });
        ExposureSimulationSettings jump = settings(10);
        jump.jump_at_default = JumpAtDefault{{-0.1}, CreditCurve(0.02), true};
        EXPECT_THROW(engine.simulate(jump), InvalidInput);

        // An option exercised early is fitted on pricing scenarios.
        CrossCurrencyExposureEngine american(m);
        american.add(VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Put, 1.1),
                                   std::make_shared<AmericanExercise>(1.0), 100.0));
        EXPECT_THROW(american.simulate(settings(10)), InvalidInput);

        // A share, and the engine of one currency.
        const MultiAssetHullWhiteModel share(m.domestic(), {{100.0, 0.01, 0.2, 0.1}}, {1.0});
        CrossCurrencyExposureEngine shares(share);
        shares.add_on_asset(0, VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 100.0),
                                             std::make_shared<EuropeanExercise>(1.0), 1.0));
        EXPECT_THROW(shares.simulate(settings(10)), InvalidInput);
        HullWhiteExposureEngine one(m.domestic());
        one.add(swap(m.domestic(), 2.0));
        EXPECT_THROW(one.simulate(settings(10)), InvalidInput);
    }
} // namespace quantModeling
