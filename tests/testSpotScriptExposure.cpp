#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/discrete_barrier.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/spot_script_future_value.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/regulatory/sa_ccr.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Digital, barrier, average and extremum options on a share in the exposure
// engine of a rate and several shares (#173, #154 M8, blueprint/wp/23-xva.md
// §14): the digital in closed form, the others as payoff scripts valued by
// regression on what the path remembers, read on the contract's dates.

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 100.0, kVol = 0.25;

        CrossCurrencyHullWhiteModel share(Real r, Real q, Real sigma_r = 0.01)
        {
            return make_asset_model(HullWhiteCurveModel(0.05, sigma_r, DiscountCurve(r)), kSpot, q, kVol, 0.3);
        }
        const Date kToday(2027, 1, 4);
        ValuationContext context()
        {
            return ValuationContext(kToday);
        }
        std::string day(int days)
        {
            return (kToday + days).to_iso();
        }

        std::unique_ptr<CrossCurrencyFutureValue> script(const std::string &text, const CrossCurrencyHullWhiteModel &m,
                                                         const SpotScriptSettings &s = {},
                                                         const std::map<Date, std::vector<double>> &fixings = {})
        {
            return make_spot_script_future_value(text, context(), fixings, m, s);
        }

        /// `each` on every multiple of `step` days before `last`, then `end`.
        std::string on_dates(int step, int last, const std::string &each, const std::string &end)
        {
            std::string out;
            for (int d = step; d < last; d += step)
                out += day(d) + "\n" + each;
            return out + day(last) + "\n" + each + end;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 11;
            s.keep_cashflows = true;
            return s;
        }

        std::size_t index_of(const std::vector<Time> &times, Time t)
        {
            return static_cast<std::size_t>(std::lower_bound(times.begin(), times.end(), t - 1e-9) - times.begin());
        }

        /// As in testEarlyExerciseExposure.cpp: the largest gap over the dates
        /// between V(0) and E[D V + Σ D CF], in standard errors.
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

        struct Gap
        {
            Real rms = 0.0, worst = 0.0, bias = 0.0;
            int count = 0;
            void add(Real x)
            {
                rms += x * x;
                bias += x;
                worst = std::max(worst, std::abs(x));
                ++count;
            }
            void close()
            {
                rms = std::sqrt(rms / count);
                bias /= count;
            }
        };

        std::string up_and_out(int step, int last, Real strike, Real barrier)
        {
            const std::string level = std::to_string(barrier), k = std::to_string(strike);
            return on_dates(step, last, "    knockOutAbove(" + level + ")\n", "    pays max(spot() - " + k + ", 0)\n");
        }
        std::string down_and_in_put(int step, int last, Real strike, Real barrier)
        {
            const std::string level = std::to_string(barrier), k = std::to_string(strike);
            return on_dates(step, last, "    if spot() <= " + level + " then ki = 1 endIf\n",
                            "    if ki = 1 then pays max(" + k + " - spot(), 0) endIf\n");
        }

        /// The discrete barrier from `spot` with `dates` dates left.
        Real barrier_price(BarrierType type, bool call, Real spot, Real strike, Real level, Time left, int dates, Real r,
                           Real q)
        {
            BarrierClosedFormTerms t;
            t.type = type;
            t.is_call = call;
            t.spot = spot;
            t.strike = strike;
            t.barrier = level;
            t.maturity = left;
            t.rate = r;
            t.dividend = q;
            t.vol = kVol;
            return discrete_barrier_quadrature(t, dates, false).npv;
        }

        Real vanilla(bool call, Real F, Real K, Real sd, Real df)
        {
            const Real d1 = std::log(F / K) / sd + 0.5 * sd, d2 = d1 - sd;
            return df * (call ? F * norm_cdf(d1) - K * norm_cdf(d2) : K * norm_cdf(-d2) - F * norm_cdf(-d1));
        }
    } // namespace

    // ── A barrier, against the exact price of discrete monitoring ────────────

    TEST(SpotScriptExposure, ABarrierIsTheExactPriceOfItsOwnDatesTodayAndOnAPath)
    {
        const Real r = 0.03, q = 0.01;
        const CrossCurrencyHullWhiteModel m = share(r, q, 1e-7);
        // Every week for a year: 52 dates of 7 days.
        const int step = 7, last = 364;
        CrossCurrencyExposureEngine engine(m);
        engine.add(script(up_and_out(step, last, 100.0, 140.0), m));
        engine.add(script(down_and_in_put(step, last, 100.0, 75.0), m));
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(20000), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        const Time T = last / 365.0;
        const Real out = barrier_price(BarrierType::UpAndOut, true, kSpot, 100.0, 140.0, T, 52, r, q);
        const Real in = barrier_price(BarrierType::DownAndIn, false, kSpot, 100.0, 75.0, T, 52, r, q);
        std::printf("[SpotScript] up-and-out call %.4f +- %.4f, exact %.4f; down-and-in put %.4f +- %.4f, exact %.4f; "
                    "%zu exposure dates\n",
                    cube.trade_values_today[0], cube.trade_values_today_error[0], out, cube.trade_values_today[1],
                    cube.trade_values_today_error[1], in, n);
        EXPECT_NEAR(cube.trade_values_today[0], out, 4.0 * cube.trade_values_today_error[0]);
        EXPECT_NEAR(cube.trade_values_today[1], in, 4.0 * cube.trade_values_today_error[1]);
        // On a path, on the exposure dates that are fixings too.
        Gap gap_out, gap_in;
        for (const int weeks : {4, 13, 26, 39, 47})
        {
            const Time t = weeks * step / 365.0;
            const std::size_t i = index_of(cube.times, t);
            if (std::abs(cube.times[i] - t) > 1e-3)
                continue;
            for (std::size_t p = 0; p < 200; ++p)
            {
                const Real s = scenarios.spot[p * n + i];
                if (const Real v = cube.trade_values[0][p * n + i]; v != 0.0)
                    gap_out.add(v - barrier_price(BarrierType::UpAndOut, true, s, 100.0, 140.0, T - t, 52 - weeks, r, q));
                // Not hit yet or hit, the value is one of the two prices.
                const Real v = cube.trade_values[1][p * n + i];
                const Real not_hit =
                    barrier_price(BarrierType::DownAndIn, false, s, 100.0, 75.0, T - t, 52 - weeks, r, q);
                const Real hit = vanilla(false, s * std::exp((r - q) * (T - t)), 100.0, kVol * std::sqrt(T - t),
                                         std::exp(-r * (T - t)));
                gap_in.add(std::abs(v - not_hit) < std::abs(v - hit) ? v - not_hit : v - hit);
            }
        }
        for (Gap *g : {&gap_out, &gap_in})
        {
            ASSERT_GT(g->count, 100);
            g->close();
            std::printf("[SpotScript] on %d (path, date): rms %.4f, worst %.4f, bias %.4f\n", g->count, g->rms, g->worst,
                        g->bias);
            EXPECT_LT(g->rms, 0.25);
            EXPECT_LT(std::abs(g->bias), 0.05);
        }
        // Its own dates, not the grid's: 52 fixings for a cube of a third.
        EXPECT_LT(n, 20u);
        const Real daily = barrier_price(BarrierType::UpAndOut, true, kSpot, 100.0, 140.0, T, 364, r, q);
        EXPECT_GT(std::abs(daily - out), 6.0 * cube.trade_values_today_error[0]);
    }

    TEST(SpotScriptExposure, TheDiscountedValueAndItsPaymentsAreAMartingale)
    {
        const CrossCurrencyHullWhiteModel m = share(0.04, 0.02);
        CrossCurrencyExposureEngine engine(m);
        engine.add(script(up_and_out(7, 728, 95.0, 140.0), m));
        engine.add(script(down_and_in_put(7, 728, 105.0, 75.0), m));
        const std::string average = on_dates(28, 728, "    acc = acc + spot()\n    n = n + 1\n",
                                             "    pays max(acc / n - 100, 0)\n");
        engine.add(script(average, m));
        const std::string extremum = "" + on_dates(7, 728, "    hi = max(hi, spot())\n", "    pays max(hi - 110, 0)\n");
        engine.add(script(extremum, m));
        // Redeemed early: a payment on a date of its own, then nothing.
        const std::string redeemed = day(364) + "\n    knockOutAbove(100, 107)\n" + day(728) +
                                     "\n    if spot() >= 70 then pays 114 else pays spot() endIf\n";
        engine.add(script(redeemed, m), -1.0);
        ThreadPool pool;
        pool.start(2);
        const ExposurePaths cube = engine.simulate(settings(20000), &pool);
        for (std::size_t k = 0; k < engine.trades(); ++k)
        {
            const Real gap = martingale_gap(cube, k);
            std::printf("[SpotScript] trade %zu: today %.4f +- %.4f, martingale %.2f errors\n", k,
                        cube.trade_values_today[k], cube.trade_values_today_error[k], gap);
            EXPECT_LT(gap, 4.0);
        }
    }

    // ── The digital, in closed form ──────────────────────────────────────────

    TEST(SpotScriptExposure, ADigitalIsTheSlopeOfTheEuropeanOnEveryPath)
    {
        const CrossCurrencyHullWhiteModel m = share(0.03, 0.02);
        CrossCurrencyExposureEngine engine(m);
        const Real K = 104.0, h = 1e-3, cash = 50.0;
        const Time T = 1.5;
        const auto exercise = std::make_shared<EuropeanExercise>(T);
        const auto payoff = [](bool call, Real strike)
        { return std::make_shared<PlainVanillaPayoff>(call ? OptionType::Call : OptionType::Put, strike); };
        for (const bool call : {true, false})
        {
            engine.add(DigitalOption(payoff(call, K), exercise, DigitalPayoffType::CashOrNothing, cash));
            engine.add(VanillaOption(payoff(call, K - h), exercise, cash));
            engine.add(VanillaOption(payoff(call, K + h), exercise, cash));
        }
        const ExposurePaths cube = engine.simulate(settings(4000));
        EXPECT_EQ(cube.pilot_paths, 0u);
        const std::size_t n = cube.dates(), at = index_of(cube.times, T);
        ASSERT_EQ(at, n - 1);
        for (std::size_t j = 0; j < 2; ++j)
        {
            const Real side = j == 0 ? 1.0 : -1.0; // a call falls with its strike
            const std::size_t k = 3 * j;
            const auto slope = [&](Real low, Real high)
            { return side * (low - high) / (2.0 * h); };
            EXPECT_NEAR(cube.trade_values_today[k], slope(cube.trade_values_today[k + 1], cube.trade_values_today[k + 2]),
                        1e-5 * cash);
            for (std::size_t c = 0; c < 4000 * n; ++c)
                if (c % n + 2 < n) // a day before the expiry the slope itself is steep
                {
                    ASSERT_NEAR(cube.trade_values[k][c],
                                slope(cube.trade_values[k + 1][c], cube.trade_values[k + 2][c]), 1e-3 * cash);
                }
            EXPECT_LT(martingale_gap(cube, k), 4.0);
        }
        for (std::size_t p = 0; p < 4000; ++p)
        {
            // One of the two pays, once, and nothing is left.
            const std::size_t c = p * n + at;
            EXPECT_EQ(cube.trade_cashflows[0][c] + cube.trade_cashflows[3][c], cash);
            EXPECT_EQ(cube.trade_values[0][c], 0.0);
        }
    }

    // ── An average, against the closed form of its geometric twin ────────────

    TEST(SpotScriptExposure, AGeometricAverageIsItsClosedFormOnAPath)
    {
        const Real r = 0.03, q = 0.01, K = 100.0;
        const CrossCurrencyHullWhiteModel m = share(r, q, 1e-7);
        const int step = 28, last = 364, fixings = 13;
        CrossCurrencyExposureEngine engine(m);
        engine.add(script(on_dates(step, last, "    acc = acc + log(spot())\n    n = n + 1\n    pays 0\n",
                                   "    pays max(exp(acc / n) - 100, 0)\n"),
                          m));
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings(20000), nullptr, &scenarios);
        // With `done` fixings whose logarithms add up to `sum`, the first of
        // the others `first` years away: a lognormal average.
        const auto price = [&](Real spot, Real sum, int done, Time first)
        {
            const int left = fixings - done;
            Real mean = sum, variance = 0.0;
            for (int j = 0; j < left; ++j)
            {
                mean += std::log(spot) + (r - q - 0.5 * kVol * kVol) * (first + j * step / 365.0);
                const Real weight = left - j; // of the move into the j-th
                variance += weight * weight * kVol * kVol * (j == 0 ? first : step / 365.0);
            }
            mean /= fixings;
            const Real sd = std::sqrt(variance) / fixings;
            return vanilla(true, std::exp(mean + 0.5 * sd * sd), K, sd, std::exp(-r * (first + (left - 1) * step / 365.0)));
        };
        const Real exact = price(kSpot, 0.0, 0, step / 365.0);
        const Real today = cube.trade_values_today[0], error = cube.trade_values_today_error[0];
        std::printf("[SpotScript] geometric average %.4f +- %.4f, exact %.4f\n", today, error, exact);
        EXPECT_NEAR(today, exact, 4.0 * error);
        EXPECT_LT(error, 0.01 * exact);

        // On a path, after k fixings: each pays 0, so that it is an exposure
        // date and the test knows the sum.
        const std::size_t n = cube.dates();
        Gap gap;
        for (std::size_t p = 0; p < 300; ++p)
        {
            Real sum = 0.0;
            for (int k = 1; k < fixings; ++k)
            {
                const std::size_t i = index_of(cube.times, k * step / 365.0);
                const Real spot = scenarios.spot[p * n + i];
                sum += std::log(spot);
                gap.add(cube.trade_values[0][p * n + i] - price(spot, sum, k, step / 365.0));
            }
        }
        ASSERT_GT(gap.count, 500);
        gap.close();
        std::printf("[SpotScript] after 1 to 12 fixings: rms %.4f, worst %.4f, bias %.4f\n", gap.rms, gap.worst, gap.bias);
        EXPECT_LT(gap.rms, 0.02 * exact);
        EXPECT_LT(gap.worst, 0.15 * exact);
    }

    TEST(SpotScriptExposure, AForwardAndADiscountFactorAreReadOnThePath)
    {
        // Paid at 182 days on the forward to 364, then discounted from there:
        // the share bought today and carried, less the strike.
        const Real r = 0.03, q = 0.01, K = 95.0;
        const CrossCurrencyHullWhiteModel m = share(r, q);
        CrossCurrencyExposureEngine engine(m);
        engine.add(script(day(182) + "\n    pays df(" + day(364) + ") * (fwd(" + day(364) + ") - 95)\n", m));
        const ExposurePaths cube = engine.simulate(settings(5000));
        const Real T = 364 / 365.0;
        EXPECT_NEAR(cube.trade_values_today[0], kSpot * std::exp(-q * T) - K * std::exp(-r * T),
                    4.0 * cube.trade_values_today_error[0]);
        EXPECT_LT(cube.trade_values_today_error[0], 0.02);
        EXPECT_LT(martingale_gap(cube, 0), 4.0);
    }

    TEST(SpotScriptExposure, APastFixingIsWhereTheProductStands)
    {
        const Real r = 0.03, q = 0.01;
        const CrossCurrencyHullWhiteModel m = share(r, q, 1e-7);
        const std::string text = day(-60) + "\n    s0 = spot()\n" + day(-30) + "\n    knockOutBelow(0.8 * s0)\n" + day(200) +
                                 "\n    knockOutBelow(0.8 * s0)\n    pays spot() - s0\n";
        const auto value = [&](Real close)
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add(script(text, m, {}, {{kToday + (-60), {110.0}}, {kToday + (-30), {close}}}));
            return engine.simulate(settings(20000));
        };
        // Knocked out a month ago: nothing, today and on every path.
        const ExposurePaths gone = value(85.0);
        EXPECT_EQ(gone.trade_values_today[0], 0.0);
        for (const Real v : gone.trade_values[0])
            ASSERT_EQ(v, 0.0);
        // Alive: one date left, a call struck at 88 and 22 less where it pays.
        const ExposurePaths alive = value(95.0);
        const Time T = 200 / 365.0;
        const Real F = kSpot * std::exp((r - q) * T), sd = kVol * std::sqrt(T), df = std::exp(-r * T);
        const Real exact = vanilla(true, F, 88.0, sd, df) - 22.0 * df * norm_cdf(std::log(F / 88.0) / sd - 0.5 * sd);
        EXPECT_NEAR(alive.trade_values_today[0], exact, 4.0 * alive.trade_values_today_error[0]);
        EXPECT_THROW(script(day(-60) + "\n    s0 = spot()\n" + day(200) + "\n    pays spot() - s0\n", m), InvalidInput);
    }

    // ── What is left after an event ──────────────────────────────────────────

    TEST(SpotScriptExposure, NothingIsLeftAfterAKnockOutOrARedemption)
    {
        const CrossCurrencyHullWhiteModel m = share(0.03, 0.01);
        CrossCurrencyExposureEngine engine(m);
        engine.add(script(up_and_out(7, 364, 90.0, 120.0), m));
        engine.add(script(day(182) + "\n    knockOutAbove(100, 107)\n" + day(364) + "\n    pays 114\n", m));
        // The same fixings, each a payment: every one an exposure date, where
        // the test reads whether the barrier has been touched.
        engine.add(script(on_dates(7, 364, "    if spot() >= 120 then pays 1 endIf\n", ""), m));
        const std::size_t N = 3000;
        const ExposurePaths cube = engine.simulate(settings(N));
        const std::size_t n = cube.dates();
        std::size_t out = 0, redeemed = 0, alive = 0;
        for (std::size_t p = 0; p < N; ++p)
        {
            bool touched = false, paid = false;
            for (std::size_t i = 0; i < n; ++i)
            {
                const std::size_t c = p * n + i;
                touched = touched || cube.trade_cashflows[2][c] != 0.0;
                if (touched)
                {
                    ASSERT_EQ(cube.trade_values[0][c], 0.0);
                    ASSERT_EQ(cube.trade_cashflows[0][c], 0.0);
                    ++out;
                }
                else if (cube.trade_values[0][c] > 0.0)
                    ++alive;
                ASSERT_GE(cube.trade_values[0][c], 0.0);
                paid = paid || cube.trade_cashflows[1][c] != 0.0;
                if (paid)
                {
                    ASSERT_EQ(cube.trade_values[1][c], 0.0);
                    ++redeemed;
                }
                else
                    ASSERT_GT(cube.trade_values[1][c], 90.0);
            }
        }
        EXPECT_GT(out, 1000u);
        EXPECT_GT(alive, 1000u);
        EXPECT_GT(redeemed, 1000u);
    }

    // ── In a netting set ─────────────────────────────────────────────────────

    TEST(SpotScriptExposure, ItIsTheSameWithOtherTradesAndAnyNumberOfThreads)
    {
        const HullWhiteCurveModel rates(0.05, 0.01, DiscountCurve(0.03));
        const MultiAssetHullWhiteModel m(rates, {{100.0, 0.01, 0.25, 0.3}, {50.0, 0.0, 0.4, 0.1}}, {1.0, 0.5, 0.5, 1.0});
        const auto run = [&](bool others, std::size_t threads)
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add_on_asset(1, script(up_and_out(7, 364, 50.0, 70.0), engine.asset_model(1)), 3.0);
            if (others)
            {
                engine.add_on_asset(0, script(down_and_in_put(7, 364, 100.0, 80.0), engine.asset_model(0)));
                engine.add_on_asset(0, VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 100.0),
                                                     std::make_shared<EuropeanExercise>(364 / 365.0), 1.0));
            }
            ThreadPool pool;
            if (threads > 0)
                pool.start(threads);
            return engine.simulate(settings(2000), threads > 0 ? &pool : nullptr);
        };
        const ExposurePaths alone = run(false, 0), beside = run(true, 0), threaded = run(true, 3);
        EXPECT_EQ(beside.trade_values, threaded.trade_values);
        EXPECT_EQ(beside.trade_values_today, threaded.trade_values_today);
        // The same dates here: the very same values.
        ASSERT_EQ(alone.times, beside.times);
        EXPECT_EQ(alone.trade_values[0], beside.trade_values[0]);
        EXPECT_NEAR(alone.trade_values_today[0], beside.trade_values_today[0],
                    4.0 * std::hypot(alone.trade_values_today_error[0], beside.trade_values_today_error[0]));
    }

    TEST(SpotScriptExposure, MoreTradesThanOnePilotHoldsAreFittedInSeveralOnesToTheSameValues)
    {
        const CrossCurrencyHullWhiteModel m = share(0.03, 0.01);
        const auto run = [&](std::size_t trades, std::size_t limit)
        {
            CrossCurrencyExposureEngine engine(m);
            for (std::size_t k = 0; k < trades; ++k)
                engine.add(script(up_and_out(7, 364, 90.0 + 5.0 * static_cast<Real>(k), 150.0), m));
            ExposureSimulationSettings s = settings(500);
            s.memory_limit_bytes = limit;
            return engine.simulate(s);
        };
        // What one trade needs, to the MiB: too little for six on one pilot.
        std::size_t limit = std::size_t{1} << 20;
        for (;; limit += std::size_t{1} << 20)
            try
            {
                run(1, limit);
                break;
            }
            catch (const InvalidInput &e)
            {
                ASSERT_NE(std::string(e.what()).find("trade 0: the pilot"), std::string::npos) << e.what();
            }
        const ExposurePaths together = run(6, std::size_t{4} << 30), apart = run(6, limit);
        EXPECT_EQ(together.trade_values, apart.trade_values);
        EXPECT_EQ(together.trade_values_today, apart.trade_values_today);
    }

    TEST(SpotScriptExposure, WhatTheEngineCannotDoIsRefusedByName)
    {
        const CrossCurrencyHullWhiteModel m = share(0.03, 0.01);
        const std::string pays = "\n    pays max(spot() - 100, 0)\n";
        EXPECT_THROW(script(day(100) + "\n    pays spot(1)\n", m), InvalidInput);
        EXPECT_THROW(script(day(100) + "\n    pays vol()\n", m), InvalidInput);
        EXPECT_THROW(script(day(100) + "\n    if exercise(spot()) then pays 1 endIf\n", m), InvalidInput);
        EXPECT_THROW(script(day(100) + "\n    pays survivalAbove(90)\n", m), InvalidInput);
        EXPECT_THROW(script(day(-100) + pays, m), InvalidInput);
        EXPECT_THROW(script(day(100) + pays, m, {{}, "acc", "n"}), InvalidInput);

        const auto message = [&](auto &&run)
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add(script(day(100) + pays, m));
            try
            {
                run(engine);
            }
            catch (const InvalidInput &e)
            {
                return std::string(e.what());
            }
            return std::string();
        };
        EXPECT_NE(message([](CrossCurrencyExposureEngine &e)
                          {
                              ExposureSimulationSettings s = settings(1000);
                              s.jump_at_default = JumpAtDefault{{-0.2}, CreditCurve({1.0}, {0.02}), true};
                              e.simulate(s); })
                      .find("trade 0 is a script on a share"),
                  std::string::npos);
        EXPECT_NE(message([](CrossCurrencyExposureEngine &e)
                          { e.xva_values(settings(1000), XvaRiskInputs{}); })
                      .find("a script on a share, valued by regression"),
                  std::string::npos);
        // Memory: said before the pilot is drawn.
        EXPECT_NE(message([](CrossCurrencyExposureEngine &e)
                          {
                              ExposureSimulationSettings s = settings(1000);
                              s.memory_limit_bytes = std::size_t{1} << 20;
                              e.simulate(s); })
                      .find("reduce the paths"),
                  std::string::npos);
    }

    // ── SA-CCR (CRE52.42) ────────────────────────────────────────────────────

    TEST(SpotScriptExposure, TheUnderlyingOfAnAverageIsItsCurrentValue)
    {
        const CrossCurrencyHullWhiteModel m = share(0.03, 0.01);
        CrossCurrencyExposureEngine engine(m);
        const std::string fix = "    acc = acc + spot()\n    n = n + 1\n";
        const std::string text = day(-30) + "\n" + fix + day(30) + "\n" + fix + "    pays 0\n" + day(200) + "\n" + fix +
                                 "    pays max(acc / n - 100, 0)\n";
        auto trade = script(text, m, {{}, "acc", "n"}, {{kToday + (-30), {80.0}}});
        EXPECT_EQ(trade->underlying_price_today(), 80.0);
        engine.add(std::move(trade));
        ExposureSimulationSettings s = settings(500);
        s.option_underlying = true;
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(s, nullptr, &scenarios);
        const std::size_t n = cube.dates(), at = index_of(cube.times, 30 / 365.0);
        for (std::size_t p = 0; p < 500; ++p)
        {
            EXPECT_EQ(cube.option_underlying[0][p * n], 80.0);
            EXPECT_NEAR(cube.option_underlying[0][p * n + at + 1], 0.5 * (80.0 + scenarios.spot[p * n + at]), 1e-9);
        }
    }

    TEST(SpotScriptExposure, ADigitalsAddOnIsItsCollarCappedByItsPayoff)
    {
        const Real S = 100.0, K = 98.0, cash = 1000.0, T = 0.5, sigma = 1.2;
        sa_ccr::Trade t;
        t.subclass = sa_ccr::SubClass::EquitySingleName;
        t.reference = "A";
        t.maturity = T;
        t.notional = sa_ccr::digital_units(cash, K) * S;
        t.option = sa_ccr::OptionTerms{sa_ccr::OptionType::Call, sa_ccr::OptionSide::Bought, S, K, T};
        t.option->digital_payoff = cash;
        const auto phi = [&](Real strike, Time left)
        { return norm_cdf(std::log(S / strike) / (sigma * std::sqrt(left)) + 0.5 * sigma * std::sqrt(left)); };
        const Real delta = phi(0.95 * K, T) - phi(1.05 * K, T);
        EXPECT_NEAR(sa_ccr::supervisory_delta(t), delta, 1e-14);
        EXPECT_NEAR(sa_ccr::add_ons({t}).equity, 0.32 * delta * cash / (0.1 * K) * S * std::sqrt(T), 1e-9);
        // The two legs as two trades of the same share: the same add-on.
        std::vector<sa_ccr::Trade> legs(2, t);
        for (sa_ccr::Trade &leg : legs)
            leg.option->digital_payoff = 0.0;
        legs[0].option->strike = 0.95 * K;
        legs[1].option->strike = 1.05 * K;
        legs[1].option->side = sa_ccr::OptionSide::Sold;
        EXPECT_NEAR(sa_ccr::add_ons({t}).equity, sa_ccr::add_ons(legs).equity, 1e-9);
        // The signs of CRE52.40: a bought put falls with the share.
        sa_ccr::Trade other = t;
        other.option->type = sa_ccr::OptionType::Put;
        EXPECT_NEAR(sa_ccr::supervisory_delta(other), -delta, 1e-14);
        other.option->side = sa_ccr::OptionSide::Sold;
        EXPECT_NEAR(sa_ccr::supervisory_delta(other), delta, 1e-14);
        // Close to the expiry under a long margin period the cap binds: the
        // add-on is the payoff.
        sa_ccr::Trade near = t;
        near.maturity = near.option->exercise = 1e-4;
        sa_ccr::MarginAgreement agreement;
        agreement.margin_period_of_risk = 20.0 / 250.0;
        EXPECT_NEAR(sa_ccr::add_ons({near}, agreement).equity, cash, 1e-9);
    }
} // namespace quantModeling
