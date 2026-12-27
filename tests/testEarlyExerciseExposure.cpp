#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// American and Bermudan options on a share in the exposure engine of a rate
// and several shares (issue #173, blueprint/wp/23-xva.md §14): the
// early-exercise premium by regression over the European's closed form, and
// an exercise state on every path.

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 100.0;

        /// A share of volatility 25 % under a flat rate that moves by
        /// `sigma_r` a year, correlated by 0.3.
        CrossCurrencyHullWhiteModel share(Real r, Real q, Real sigma_r = 0.01, Real vol = 0.25)
        {
            return make_asset_model(HullWhiteCurveModel(0.05, sigma_r, DiscountCurve(r)), kSpot, q, vol, 0.3);
        }

        VanillaOption option(Real strike, bool call, std::shared_ptr<const IExercise> exercise, Real units = 1.0)
        {
            return VanillaOption(
                std::make_shared<PlainVanillaPayoff>(call ? OptionType::Call : OptionType::Put, strike),
                std::move(exercise), units);
        }
        VanillaOption european(Real strike, bool call, Time T, Real units = 1.0)
        {
            return option(strike, call, std::make_shared<EuropeanExercise>(T), units);
        }
        VanillaOption american(Real strike, bool call, Time T, Real units = 1.0)
        {
            return option(strike, call, std::make_shared<AmericanExercise>(T), units);
        }
        VanillaOption bermudan(Real strike, bool call, std::vector<Time> dates, Real units = 1.0)
        {
            return option(strike, call, std::make_shared<BermudanExercise>(std::move(dates)), units);
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 11;
            s.keep_cashflows = true;
            return s;
        }

        /// The library's finite-difference price under a constant rate.
        Real pde_price(const VanillaOption &o, Real spot, Real r, Real q, Real vol = 0.25)
        {
            PricingSettings s;
            s.pde_space_steps = 800;
            s.pde_time_steps = 400;
            PDEEngine1D engine(
                PricingContext{MarketView{}, s, std::make_shared<BlackScholesModel>(spot, r, q, vol)});
            return price(o, engine).npv;
        }

        std::size_t index_of(const std::vector<Time> &times, Time t)
        {
            return static_cast<std::size_t>(std::lower_bound(times.begin(), times.end(), t - 1e-9) - times.begin());
        }

        /// As in testCrossCurrencyExposure.cpp: the largest gap over the
        /// dates between V(0) and E[D V + Σ D CF], in standard errors.
        Real martingale_gap(const ExposurePaths &cube, std::size_t trade)
        {
            const std::size_t n = cube.dates(), N = cube.paths;
            std::vector<Real> sum(n, 0.0), sum2(n, 0.0);
            for (std::size_t p = 0; p < N; ++p)
            {
                Real paid = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real w = cube.discount_weight[p * n + i];
                    paid += w * cube.trade_cashflows[trade][p * n + i];
                    const Real x = paid + w * cube.trade_values[trade][p * n + i];
                    sum[i] += x;
                    sum2[i] += x * x;
                }
            }
            Real worst = 0.0;
            const Real count = static_cast<Real>(N);
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real mean = sum[i] / count;
                const Real error = std::hypot(std::sqrt(std::max(sum2[i] / count - mean * mean, 0.0) / (count - 1.0)),
                                              cube.trade_values_today_error[trade]);
                worst = std::max(worst, std::abs(mean - cube.trade_values_today[trade]) / error);
            }
            return worst;
        }
    } // namespace

    // ── Today's value, against prices that owe nothing to the simulation ─────

    TEST(EarlyExerciseExposure, UnderAKnownRateTodaysValueIsTheFiniteDifferencePrice)
    {
        struct Case
        {
            Real strike, r, q;
            bool call;
            Time T;
        };
        for (const Case c : {Case{100.0, 0.05, 0.0, false, 1.0}, Case{110.0, 0.05, 0.02, false, 2.0},
                             Case{90.0, 0.04, 0.0, false, 5.0}, Case{100.0, 0.03, 0.06, true, 2.0},
                             Case{100.0, 0.02, 0.05, true, 5.0}})
        {
            const CrossCurrencyHullWhiteModel m = share(c.r, c.q, 1e-7);
            CrossCurrencyExposureEngine engine(m);
            engine.add(american(c.strike, c.call, c.T));
            const ExposurePaths cube = engine.simulate(settings(20000));
            const Real value = cube.trade_values_today[0], error = cube.trade_values_today_error[0];
            // Exercised on the dates of the grid: the Bermudan on them.
            const Real on_grid = pde_price(bermudan(c.strike, c.call, cube.times), kSpot, c.r, c.q);
            const Real continuous = alo_american_price(c.call, kSpot, c.strike, c.T, c.r, c.q, 0.25);
            const Real euro = pde_price(european(c.strike, c.call, c.T), kSpot, c.r, c.q);
            std::printf("[American] K=%g r=%g q=%g %s T=%g: %.4f +- %.4f, grid dates %.4f, continuous %.4f, "
                        "European %.4f\n",
                        c.strike, c.r, c.q, c.call ? "call" : "put", c.T, value, error, on_grid, continuous, euro);
            EXPECT_NEAR(value, on_grid, 4.0 * error + 1e-3 * on_grid);
            EXPECT_LT(value, continuous + 4.0 * error);
            EXPECT_GT(value, 0.99 * continuous);
            EXPECT_GT(value, euro + 10.0 * error);
        }
    }

    TEST(EarlyExerciseExposure, UnderAKnownRateTheValueOnAPathIsTheFiniteDifferencePrice)
    {
        const Real K = 105.0, r = 0.05, q = 0.01;
        const Time T = 2.0;
        const CrossCurrencyHullWhiteModel m = share(r, q, 1e-7);
        CrossCurrencyExposureEngine engine(m);
        engine.add(american(K, false, T));
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(20000), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        Real worst = 0.0, sum2 = 0.0;
        int count = 0;
        for (const Time t : {0.25, 0.5, 1.0, 1.5, 1.75})
        {
            const std::size_t i = index_of(cube.times, t);
            std::vector<Time> left;
            for (std::size_t j = i + 1; j < n; ++j)
                left.push_back(cube.times[j] - cube.times[i]);
            for (std::size_t p = 0; p < 30; ++p)
            {
                const Real value = cube.trade_values[0][p * n + i];
                if (value == 0.0)
                    continue; // exercised
                const Real gap = value - pde_price(bermudan(K, false, left), scenarios.spot[p * n + i], r, q);
                worst = std::max(worst, std::abs(gap));
                sum2 += gap * gap;
                ++count;
            }
        }
        const Real rms = std::sqrt(sum2 / count), today = cube.trade_values_today[0];
        std::printf("[American] on %d (path, date): rms gap %.4f, worst %.4f, value today %.3f\n", count, rms, worst,
                    today);
        ASSERT_GT(count, 80);
        EXPECT_LT(rms, 0.005 * today);
        EXPECT_LT(worst, 0.025 * today);
    }

    // ── Under a rate that moves ──────────────────────────────────────────────

    TEST(EarlyExerciseExposure, TheDiscountedValueAndItsPaymentAreAMartingale)
    {
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        CrossCurrencyExposureEngine engine(m);
        engine.add(american(105.0, false, 3.0));
        engine.add(american(95.0, true, 3.0));
        engine.add(bermudan(105.0, false, {1.0, 2.0, 3.0}));
        const ExposurePaths cube = engine.simulate(settings(40000));
        EXPECT_EQ(cube.pilot_paths, 160000u);
        for (std::size_t k = 0; k < 3; ++k)
        {
            std::printf("[American] trade %zu: %.4f +- %.4f, martingale gap %.2f\n", k, cube.trade_values_today[k],
                        cube.trade_values_today_error[k], martingale_gap(cube, k));
            EXPECT_GT(cube.trade_values_today_error[k], 0.0);
            EXPECT_LT(martingale_gap(cube, k), 4.0);
        }
        // More dates to exercise on are worth more.
        EXPECT_GT(cube.trade_values_today[0], cube.trade_values_today[2]);
    }

    TEST(EarlyExerciseExposure, TheValueBeforeAnExerciseDateIsTheExpectationOfWhatItIsWorthThere)
    {
        // With two dates the option on the first one is the larger of the
        // payoff and the European: no regression in it. The value a year
        // earlier is its expectation given the share *and* the rate, so what
        // it misses is uncorrelated with both.
        const Real K = 105.0;
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02, 0.02);
        CrossCurrencyExposureEngine engine(m);
        engine.add(european(K, false, 6.0));
        engine.add(bermudan(K, false, {3.0, 6.0}));
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(40000), nullptr, &scenarios);
        const std::size_t n = cube.dates(), before = index_of(cube.times, 2.0), at = index_of(cube.times, 3.0);
        std::array<Real, 3> sum{}, sum2{};
        for (std::size_t p = 0; p < cube.paths; ++p)
        {
            const std::size_t i = p * n + before, j = p * n + at;
            const Real there = std::max(K - scenarios.spot[j], cube.trade_values[0][j]);
            const Real missed =
                cube.discount_weight[j] * there - cube.discount_weight[i] * cube.trade_values[1][i];
            const std::array<Real, 3> with{1.0, std::log(scenarios.spot[i] / K), scenarios.domestic[i]};
            for (std::size_t k = 0; k < with.size(); ++k)
            {
                sum[k] += missed * with[k];
                sum2[k] += missed * missed * with[k] * with[k];
            }
        }
        for (std::size_t k = 0; k < sum.size(); ++k)
        {
            const Real errors = sum[k] / std::sqrt(sum2[k]);
            std::printf("[American] what the value misses, against %s: %.2f standard errors\n",
                        k == 0 ? "1" : (k == 1 ? "the share" : "the rate"), errors);
            EXPECT_LT(std::abs(errors), 4.0);
        }
    }

    TEST(EarlyExerciseExposure, AnAmericanIsWorthMoreThanItsEuropeanUntilItIsExercised)
    {
        const Real K = 105.0;
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        CrossCurrencyExposureEngine engine(m);
        engine.add(european(K, false, 3.0));
        engine.add(american(K, false, 3.0));
        engine.add(american(K, false, 3.0), -2.0);
        CrossCurrencyScenarios scenarios;
        ExposureSimulationSettings s = settings(4000);
        s.option_underlying = true;
        const ExposurePaths cube = engine.simulate(s, nullptr, &scenarios);
        EXPECT_GT(cube.trade_values_today[1], cube.trade_values_today[0]);
        ASSERT_TRUE(cube.option_exercised_at[0].empty());
        ASSERT_EQ(cube.option_exercised_at[1].size(), cube.paths);
        const std::size_t n = cube.dates();
        std::size_t early = 0, never = 0;
        for (std::size_t p = 0; p < cube.paths; ++p)
        {
            const Time tau = cube.option_exercised_at[1][p];
            early += tau < 3.0 - 1e-9;
            never += std::isinf(tau);
            for (std::size_t i = 0; i < n; ++i)
            {
                const std::size_t at = p * n + i;
                const Real euro = cube.trade_values[0][at], value = cube.trade_values[1][at];
                const Real payoff = std::max(K - scenarios.spot[at], 0.0), flow = cube.trade_cashflows[1][at];
                if (cube.times[i] < tau)
                {
                    // Alive: worth the European at least, and more than the
                    // payoff, or it would have been exercised.
                    ASSERT_GE(value, euro);
                    ASSERT_TRUE(payoff == 0.0 || value > payoff);
                    ASSERT_EQ(flow, 0.0);
                }
                else
                {
                    ASSERT_EQ(value, 0.0);
                    ASSERT_EQ(flow, cube.times[i] == tau ? payoff : 0.0);
                }
                // A sold one is the opposite: the holder decides.
                ASSERT_EQ(cube.trade_values[2][at], -2.0 * value);
            }
        }
        EXPECT_GT(early, cube.paths / 10);
        EXPECT_GT(never, cube.paths / 10);
    }

    TEST(EarlyExerciseExposure, ACallOnAShareWithoutDividendIsTheEuropeanBitForBit)
    {
        // Waiting keeps the interest on the strike while the rate is
        // positive, and nothing is lost by it.
        const CrossCurrencyHullWhiteModel m = share(0.05, 0.0, 0.002);
        CrossCurrencyExposureEngine engine(m);
        engine.add(european(95.0, true, 2.0));
        engine.add(american(95.0, true, 2.0));
        const ExposurePaths cube = engine.simulate(settings(5000));
        EXPECT_EQ(cube.trade_values[0], cube.trade_values[1]);
        EXPECT_EQ(cube.trade_cashflows[0], cube.trade_cashflows[1]);
        EXPECT_EQ(cube.trade_values_today[0], cube.trade_values_today[1]);
        EXPECT_EQ(cube.trade_values_today_error[1], 0.0);
    }

    TEST(EarlyExerciseExposure, ABermudanWithOneDateIsTheEuropeanBitForBit)
    {
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        CrossCurrencyExposureEngine engine(m);
        engine.add(european(105.0, false, 1.3));
        engine.add(bermudan(105.0, false, {1.3}));
        const ExposurePaths cube = engine.simulate(settings(2000));
        EXPECT_EQ(cube.trade_values[0], cube.trade_values[1]);
        EXPECT_EQ(cube.trade_cashflows[0], cube.trade_cashflows[1]);
    }

    TEST(EarlyExerciseExposure, TheProfileGoesFromBermudanToEuropeanWithTheExerciseDates)
    {
        // The exposure to a bought option, its payment counted as paid, is
        // its price at every date; the expected exposure left falls on each
        // exercise date by what was paid on it, and nowhere else.
        const CrossCurrencyHullWhiteModel m = share(0.05, 0.0);
        CrossCurrencyExposureEngine engine(m);
        engine.add(bermudan(110.0, false, {1.0, 2.0}));
        const ExposurePaths cube = engine.simulate(settings(40000));
        const ExposureStatistics stats = exposure_statistics(cube);
        const std::size_t n = cube.dates();
        for (std::size_t i = 1; i < n; ++i)
        {
            Real paid = 0.0;
            for (std::size_t p = 0; p < cube.paths; ++p)
                paid += cube.discount_weight[p * n + i] * cube.trade_cashflows[0][p * n + i];
            paid /= static_cast<Real>(cube.paths);
            const bool exercise = i == index_of(cube.times, 1.0) || i + 1 == n;
            EXPECT_EQ(paid > 0.0, exercise) << cube.times[i];
            EXPECT_NEAR(stats.discounted_ee[i - 1], stats.discounted_ee[i] + paid,
                        3.0 * (stats.discounted_ee_error[i - 1] + stats.discounted_ee_error[i]));
        }
    }

    // ── The rest of the netting set ──────────────────────────────────────────

    TEST(EarlyExerciseExposure, TheOtherTradesDoNotSeeItAndTheThreadsDoNotMatter)
    {
        const MultiAssetHullWhiteModel m(HullWhiteCurveModel(0.05, 0.01, DiscountCurve(0.04)),
                                         {{100.0, 0.02, 0.25, 0.3}, {50.0, 0.0, 0.35, -0.2}},
                                         {1.0, 0.5, 0.5, 1.0});
        const auto book = [](CrossCurrencyExposureEngine &engine)
        {
            engine.add_domestic(make_swap(0.0, 3.0, 0.04, 1, 1, 100.0, true));
            engine.add_on_asset(0, european(100.0, true, 2.0));
            engine.add_on_asset(1, european(55.0, false, 3.0));
        };
        CrossCurrencyExposureEngine without(m), with(m);
        book(without);
        book(with);
        with.add_on_asset(1, american(52.0, false, 2.0));
        with.add_on_asset(0, american(100.0, false, 3.0));
        const ExposurePaths x = without.simulate(settings(3000)), y = with.simulate(settings(3000));
        EXPECT_EQ(x.pilot_paths, 0u);
        EXPECT_EQ(x.times, y.times);
        EXPECT_EQ(x.discount_weight, y.discount_weight);
        for (std::size_t k = 0; k < x.trades(); ++k)
        {
            EXPECT_EQ(x.trade_values[k], y.trade_values[k]);
            EXPECT_EQ(x.trade_cashflows[k], y.trade_cashflows[k]);
            EXPECT_EQ(x.trade_values_today[k], y.trade_values_today[k]);
            EXPECT_EQ(y.trade_values_today_error[k], 0.0);
        }
        ThreadPool pool;
        pool.start(3);
        const ExposurePaths z = with.simulate(settings(3000), &pool);
        EXPECT_EQ(y.trade_values, z.trade_values);
        EXPECT_EQ(y.trade_cashflows, z.trade_cashflows);
        EXPECT_EQ(y.trade_values_today, z.trade_values_today);
        EXPECT_EQ(y.trade_values_today_error, z.trade_values_today_error);

        // Nor does the other share of the netting set change the American.
        CrossCurrencyExposureEngine alone(m);
        alone.add_domestic(make_swap(0.0, 3.0, 0.04, 1, 1, 100.0, true));
        alone.add_on_asset(0, american(100.0, false, 3.0));
        const ExposurePaths a = alone.simulate(settings(3000));
        EXPECT_EQ(a.trade_values[1], y.trade_values[4]);
    }

    TEST(EarlyExerciseExposure, ItsCapitalStopsWithItsExercise)
    {
        // SA-CCR: the option of a European with the same latest exercise
        // date, until the path has exercised.
        const Time T = 2.0;
        sa_ccr::Trade t;
        t.subclass = sa_ccr::SubClass::EquitySingleName;
        t.reference = "A";
        t.notional = kSpot;
        t.maturity = T;
        sa_ccr::OptionTerms terms;
        terms.type = sa_ccr::OptionType::Put;
        terms.side = sa_ccr::OptionSide::Bought;
        terms.underlying_price = kSpot;
        terms.strike = 110.0;
        terms.exercise = T;
        t.option = terms;
        OptionPathState alive, settled;
        alive.underlying = settled.underlying = 60.0;
        settled.settled = true;
        EXPECT_TRUE(aged_trade(t, 1.0, alive).has_value());
        EXPECT_FALSE(aged_trade(t, 1.0, settled).has_value());

        const CrossCurrencyHullWhiteModel m = share(0.05, 0.0);
        CrossCurrencyExposureEngine engine(m);
        engine.add(american(110.0, false, T));
        ExposureSimulationSettings s = settings(4000);
        s.option_underlying = true;
        const ExposurePaths cube = engine.simulate(s);
        CapitalInputs in;
        in.trades = {t};
        in.pd = 0.01;
        OptionUnderlyingPaths u;
        u.values = cube.option_underlying[0];
        in.option_underlying = {u};
        const CapitalProfile as_european = projected_capital(cube, in);
        in.option_underlying[0]->exercised_at = cube.option_exercised_at[0];
        const CapitalProfile capital = projected_capital(cube, in);
        // The same today; then less and less of it on the exercised paths,
        // whose exposure is zero and whose add-on is no more.
        const std::size_t year = index_of(cube.times, 1.0);
        EXPECT_LT(capital.expected_ead[year], 0.9 * as_european.expected_ead[year]);
        EXPECT_GT(capital.expected_ead[year], 0.0);
        in.option_underlying[0]->exercised_at.pop_back();
        EXPECT_THROW(projected_capital(cube, in), InvalidInput);
    }

    // ── A currency whose rate moves, and what is refused ─────────────────────

    TEST(EarlyExerciseExposure, AnAmericanOnTheExchangeRateReadsBothRates)
    {
        const CrossCurrencyHullWhiteModel m(HullWhiteCurveModel(0.03, 0.010, DiscountCurve(0.02)),
                                            HullWhiteCurveModel(0.04, 0.012, DiscountCurve(0.05)), 1.10, 0.10,
                                            {0.4, -0.2, 0.3});
        CrossCurrencyExposureEngine engine(m);
        engine.add(european(1.10, true, 3.0, 100.0));
        engine.add(american(1.10, true, 3.0, 100.0));
        const ExposurePaths cube = engine.simulate(settings(20000));
        EXPECT_GT(cube.trade_values_today[1], 1.05 * cube.trade_values_today[0]);
        EXPECT_LT(martingale_gap(cube, 1), 4.0);
    }

    TEST(EarlyExerciseExposure, TheAdjointRefusesItByItsNameAndTheTermsAreChecked)
    {
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        XvaRiskInputs in;
        in.counterparty = CreditCurve(0.03);
        in.own = CreditCurve(0.01);
        const auto refusal = [&](const VanillaOption &o)
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add(european(100.0, true, 1.0));
            engine.add(o);
            try
            {
                engine.xva_risks(settings(200), in);
            }
            catch (const InvalidInput &e)
            {
                return std::string(e.what());
            }
            return std::string();
        };
        EXPECT_NE(refusal(american(100.0, false, 1.0)).find("trade 1 is an American option"), std::string::npos);
        EXPECT_NE(refusal(bermudan(100.0, false, {0.5, 1.0})).find("trade 1 is a Bermudan option"),
                  std::string::npos);

        CrossCurrencyExposureEngine engine(m);
        EXPECT_THROW(engine.add(american(-1.0, false, 1.0)), InvalidInput);
        EXPECT_THROW(engine.add(american(100.0, false, 0.0)), InvalidInput);
        EXPECT_THROW(engine.add(bermudan(100.0, false, {})), InvalidInput);
        EXPECT_THROW(engine.add(bermudan(100.0, false, {0.5, 0.5})), InvalidInput);
        engine.add(american(100.0, false, 1.0));
        ExposureSimulationSettings tight = settings(1000);
        tight.memory_limit_bytes = std::size_t{4} << 20;
        EXPECT_THROW(engine.simulate(tight), InvalidInput);
    }

    TEST(EarlyExerciseExposure, WhatFitsInMemoryDoesNotDependOnTheThreads)
    {
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        CrossCurrencyExposureEngine engine(m);
        for (const Real strike : {90.0, 100.0, 110.0, 120.0})
            engine.add(american(strike, false, 1.0));
        // The least memory one fit at a time runs in.
        ExposureSimulationSettings s = settings(1000);
        std::optional<ExposurePaths> serial;
        for (std::size_t mib = 8; !serial && mib < 1024; mib += 2)
        {
            s.memory_limit_bytes = mib << 20;
            try
            {
                serial = engine.simulate(s);
            }
            catch (const InvalidInput &)
            {
            }
        }
        ASSERT_TRUE(serial);
        ThreadPool pool;
        pool.start(3);
        const ExposurePaths together = engine.simulate(s, &pool);
        EXPECT_EQ(together.trade_values, serial->trade_values);
        EXPECT_EQ(together.trade_values_today, serial->trade_values_today);
    }

    TEST(EarlyExerciseExposure, AnAmericanDeepInTheMoneyIsWorthItsPayoffToday)
    {
        const CrossCurrencyHullWhiteModel m = share(0.06, 0.0);
        CrossCurrencyExposureEngine engine(m);
        engine.add(american(250.0, false, 1.0));
        const ExposurePaths cube = engine.simulate(settings(1000));
        EXPECT_EQ(cube.trade_values_today[0], 150.0);
        for (const Real v : cube.trade_values[0])
            ASSERT_EQ(v, 0.0); // exercised on the first date of the grid
    }
} // namespace quantModeling
