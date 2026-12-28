#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/rates/smile_map.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The smile between the options on a share in the exposure engine (issue #173,
// blueprint/wp/23-xva.md): every option at its own implied volatility on one
// lognormal simulation.

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 100.0;

        /// An equity smile (raw SVI in ln(K / F)): 25 % at the money, steep
        /// below.
        Real smile_volatility(Real K, Real F, Time T)
        {
            const Real k = std::log(K / F), root = std::sqrt(T);
            const Real x = k / root - 0.05, w = 0.02 + 0.16 * (-0.6 * x + std::sqrt(x * x + 0.04));
            return std::sqrt(w * (1.0 + 0.1 / (1.0 + T)));
        }

        CrossCurrencyHullWhiteModel share(Real r = 0.04, Real q = 0.015, Real sigma_r = 0.01, Real vol = 0.25)
        {
            return make_asset_model(HullWhiteCurveModel(0.05, sigma_r, DiscountCurve(r)), kSpot, q, vol, 0.3);
        }

        using Smile = std::function<Real(Real strike, Real forward, Time expiry)>;

        std::shared_ptr<const SmileMap> map_of(const CrossCurrencyHullWhiteModel &m, Time T,
                                               const Smile &smile = smile_volatility)
        {
            const Real F = m.forward_fx(T);
            return make_smile_map(sample_smile([&](Real K)
                                               { return smile(K, F, T); }, F, T),
                                  T, m);
        }

        Real black(Real F, Real K, Real deviation, bool call)
        {
            const Real d1 = std::log(F / K) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? F * norm_cdf(d1) - K * norm_cdf(d2) : K * norm_cdf(-d2) - F * norm_cdf(-d1);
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

        ExposureSimulationSettings settings(std::size_t paths, std::size_t pilot = 0)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.pilot_paths = pilot;
            s.seed = 11;
            s.keep_cashflows = true;
            return s;
        }

        /// The largest gap over the dates between V(0) and E[D V + Σ D CF], in
        /// standard errors (testEarlyExerciseExposure.cpp).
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

    // ── The map ──────────────────────────────────────────────────────────────

    TEST(SmileMap, EveryStrikeIsWorthItsOwnVolatility)
    {
        for (const Time T : {1.0 / 12.0, 0.5, 2.0, 5.0})
            for (const Real vol : {0.18, 0.25, 0.40}) // that of the simulated share
            {
                const Real F = 103.0, s = vol * std::sqrt(T);
                const SmileMap map(sample_smile([&](Real K)
                                                { return smile_volatility(K, F, T); }, F, T),
                                   F, T, s);
                const SmileMap::Scale scale = map.scale(s);
                EXPECT_NEAR(scale.value, 1.0, 1e-4);
                EXPECT_NEAR(map.expected_forward(F, s, F, scale.value).value, F, 1e-10 * F);
                Real worst = 0.0;
                const Real atm = smile_volatility(F, F, T) * std::sqrt(T);
                for (Real z = -2.0; z <= 2.0; z += 0.07)
                {
                    const Real K = F * std::exp(atm * z), own = smile_volatility(K, F, T) * std::sqrt(T);
                    const Real d1 = std::log(F / K) / own + 0.5 * own;
                    const Real call = map.option(F, s, F, scale.value, K, true).value;
                    const Real put = map.option(F, s, F, scale.value, K, false).value;
                    worst = std::max(worst, std::abs(call - black(F, K, own, true)) /
                                                (F * norm_pdf(d1) * std::sqrt(T)));
                    EXPECT_NEAR(call - put, F - K, 1e-10 * F);
                    // The probability to end above: the slope of the prices.
                    const Real x = map.simulated_strike(K, F, scale.value), h = 1e-3 * K;
                    const auto price = [&](Real k)
                    { return black(F, k, smile_volatility(k, F, T) * std::sqrt(T), true); };
                    EXPECT_NEAR(norm_cdf(std::log(F / x) / s - 0.5 * s), (price(K - h) - price(K + h)) / (2.0 * h),
                                2.5e-3);
                }
                std::printf("[SmileMap] T=%.3f, simulated at %.0f %%: %zu pieces, worst volatility error %.2f bp\n",
                            T, 100.0 * vol, map.pieces(), 1e4 * worst);
                EXPECT_LT(worst, 1e-4);
            }
    }

    TEST(SmileMap, WithoutASmileItIsTheSimulatedShare)
    {
        const Real F = 100.0, T = 2.0, s = 0.25 * std::sqrt(T);
        const SmileMap map(sample_smile([](Real)
                                        { return 0.25; }, F, T),
                           F, T, s);
        for (const Real f : {40.0, 90.0, 100.0, 170.0})
            for (const Real left : {0.0, 0.1, s})
            {
                EXPECT_NEAR(map.option(f, left, F, 1.0, 95.0, true).value,
                            left > 0.0 ? black(f, 95.0, left, true) : std::max(f - 95.0, 0.0), 1e-9);
                EXPECT_NEAR(map.expected_forward(f, left, F, 1.0).value, f, 1e-9);
            }
    }

    TEST(SmileMap, ItsDerivativesAreTheBumps)
    {
        const Real F = 103.0, T = 1.0, s = 0.3;
        const SmileMap map(sample_smile([&](Real K)
                                        { return smile_volatility(K, F, T); }, F, T),
                           F, T, s);
        const Real h = 1e-6;
        EXPECT_NEAR(map.scale(s).slope, (map.scale(s + h).value - map.scale(s - h).value) / (2.0 * h), 1e-7);
        const auto check = [&](const std::function<SmileMap::Value(Real, Real, Real, Real)> &v, Real f, Real left)
        {
            const auto near = [](Real x, Real y)
            { EXPECT_NEAR(x, y, 1e-5 * std::max(1.0, std::abs(y))); };
            const SmileMap::Value at = v(f, left, F, 1.01);
            near(at.forward, (v(f + h, left, F, 1.01).value - v(f - h, left, F, 1.01).value) / (2.0 * h));
            near(at.forward_today, (v(f, left, F + h, 1.01).value - v(f, left, F - h, 1.01).value) / (2.0 * h));
            near(at.scale, (v(f, left, F, 1.01 + h).value - v(f, left, F, 1.01 - h).value) / (2.0 * h));
            if (left > 0.0)
                near(at.deviation, (v(f, left + h, F, 1.01).value - v(f, left - h, F, 1.01).value) / (2.0 * h));
        };
        for (const Real f : {70.0, 101.0, 140.0})
            for (const Real left : {0.0, 0.05, 0.3})
            {
                check([&](Real a, Real b, Real c, Real d)
                      { return map.expected_forward(a, b, c, d); }, f, left);
                for (const Real K : {60.0, 95.0, 130.0})
                    for (const bool call : {true, false})
                        check([&](Real a, Real b, Real c, Real d)
                              { return map.option(a, b, c, d, K, call); }, f, left);
            }
    }

    TEST(SmileMap, ItsCurveIsTheStrip)
    {
        const Real F = 100.0, T = 1.0, s = 0.25;
        const SmileMap map(sample_smile([&](Real K)
                                        { return smile_volatility(K, F, T); }, F, T),
                           F, T, s);
        for (const Real left : {0.001, 0.02, 0.1, 0.25})
        {
            const SmileCurve curve([&](Real f)
                                   { return map.option(f, left, F, 1.0, 90.0, false); },
                                   F, 1.5, left);
            for (Real f = 15.0; f < 600.0; f *= 1.0137)
                EXPECT_NEAR(curve(f), map.option(f, left, F, 1.0, 90.0, false).value, 1e-5 * F * left);
        }
    }

    TEST(SmileMap, RefusesAnArbitrageAndCutsOneInTheWing)
    {
        const Real F = 100.0, T = 1.0;
        const auto quotes = [&](const std::function<Real(Real)> &v)
        { return sample_smile(v, F, T); };
        // A kink down at the money: a butterfly that costs less than nothing.
        const auto kinked = quotes([&](Real K)
                                   { return 0.10 + 0.2 * std::exp(-8.0 * std::abs(std::log(K / F))); });
        EXPECT_THROW(SmileMap(kinked, F, T, 0.25), InvalidInput);
        // The same three deviations out: cut, and the body is untouched.
        const auto wing = quotes([&](Real K)
                                 { return 0.2 + 2.0 * std::pow(std::max(std::log(K / F) - 0.5, 0.0), 2.0); });
        const SmileMap cut(wing, F, T, 0.25);
        EXPECT_NEAR(cut.option(F, 0.25, F, cut.scale(0.25).value, 110.0, true).value, black(F, 110.0, 0.2, true),
                    1e-2);
        const auto good = quotes([](Real)
                                 { return 0.2; });
        EXPECT_THROW(SmileMap({good.begin(), good.begin() + 4}, F, T, 0.25), InvalidInput);
        EXPECT_THROW(SmileMap({good.rbegin(), good.rend()}, F, T, 0.25), InvalidInput);
        EXPECT_THROW(SmileMap(good, F, T, 0.0), InvalidInput);
        EXPECT_THROW(quotes([](Real)
                            { return 0.0; }),
                     InvalidInput);
    }

    // ── In the engine ────────────────────────────────────────────────────────

    TEST(SmileOptions, OnEveryPathTheyKeepTheBoundsOfTheirPayoffs)
    {
        const Time T = 2.0;
        const CrossCurrencyHullWhiteModel m = share();
        const auto smile = map_of(m, T);
        CrossCurrencyExposureEngine engine(m);
        engine.add(make_smile_option(european(80.0, true, T), m, smile));
        engine.add(make_smile_option(european(110.0, true, T), m, smile));
        engine.add(make_smile_option(european(80.0, false, T), m, smile));
        engine.add(make_smile_option(
            DigitalOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 95.0),
                          std::make_shared<EuropeanExercise>(T), DigitalPayoffType::CashOrNothing, 10.0, 1.0),
            m, smile));
        const Real h = 0.05;
        engine.add(make_smile_option(european(95.0 - h, true, T), m, smile));
        engine.add(make_smile_option(european(95.0 + h, true, T), m, smile));
        ExposureSimulationSettings s = settings(20000);
        s.option_underlying = true;
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(s, nullptr, &scenarios);
        const std::size_t n = cube.dates();

        // Today, the market's prices.
        const Real F = m.forward_fx(T), D = m.domestic().discount().discount(T);
        const auto market = [&](Real K, bool call)
        { return D * black(F, K, smile_volatility(K, F, T) * std::sqrt(T), call); };
        EXPECT_NEAR(cube.trade_values_today[0], market(80.0, true), 2e-3);
        EXPECT_NEAR(cube.trade_values_today[1], market(110.0, true), 2e-3);
        EXPECT_NEAR(cube.trade_values_today[2], market(80.0, false), 2e-3);
        EXPECT_NEAR(cube.trade_values_today[3], 10.0 * (market(94.9, true) - market(95.1, true)) / 0.2, 1.5e-2);
        for (std::size_t k = 0; k < 4; ++k)
            EXPECT_LT(martingale_gap(cube, k), 4.0) << k;

        std::size_t interior = 0;
        for (std::size_t p = 0; p < 2000; ++p)
            for (std::size_t i = 0; i < n; ++i)
            {
                const std::size_t at = p * n + i;
                const bool expired = i + 1 == n;
                const Real bond = expired ? 1.0 : m.domestic().zcb(cube.times[i], T, scenarios.domestic[at]);
                const Real dividends = expired ? 1.0 : m.foreign().zcb(cube.times[i], T, scenarios.foreign[at]);
                const auto value = [&](std::size_t k)
                { return cube.trade_values[k][at] + cube.trade_cashflows[k][at]; };
                // A call spread is worth between 0 and the bond of its width.
                const Real spread = value(0) - value(1);
                EXPECT_GE(spread, -1e-4);
                EXPECT_LE(spread, 30.0 * bond + 1e-4);
                // Call - put = forward, on the share SA-CCR is given.
                EXPECT_NEAR(value(0) - value(2), cube.option_underlying[0][at] * dividends - 80.0 * bond, 1e-4);
                // The digital is the slope of the calls.
                if (!expired)
                {
                    EXPECT_NEAR(value(3), 10.0 * (value(4) - value(5)) / (2.0 * h), 0.15);
                }
                interior += !expired && value(3) > 1.0 && value(3) < 9.0;
            }
        EXPECT_GT(interior, 10000u);
    }

    TEST(SmileOptions, TheCvaOfABoughtOptionIsItsPriceTimesTheDefaultProbability)
    {
        // Whatever the volatility the share is simulated with: a bought option
        // held to its expiry has its price for exposure at every date.
        const Time T = 1.0;
        for (const Real vol : {0.18, 0.35})
        {
            const CrossCurrencyHullWhiteModel m = share(0.04, 0.015, 0.01, vol);
            CrossCurrencyExposureEngine engine(m);
            engine.add(make_smile_option(european(75.0, false, T), m, map_of(m, T)));
            const ExposurePaths cube = engine.simulate(settings(100000));
            const ExposureStatistics stats = exposure_statistics(cube);
            const Real F = m.forward_fx(T);
            const Real price =
                m.domestic().discount().discount(T) * black(F, 75.0, smile_volatility(75.0, F, T), false);
            for (std::size_t i = 0; i + 1 < cube.dates(); ++i)
                EXPECT_NEAR(stats.discounted_ee[i], price, 4.0 * stats.discounted_ee_error[i] + 1e-3) << cube.times[i];
        }
    }

    TEST(SmileOptions, WithoutASmileTheyAreTheOptionsThereWere)
    {
        const Time T = 2.0;
        const CrossCurrencyHullWhiteModel m = share();
        const Real own = m.fx_implied_volatility(T);
        const auto flat = map_of(m, T, [own](Real, Real, Time)
                                 { return own; });
        CrossCurrencyExposureEngine with(m), without(m);
        with.add(make_smile_option(european(90.0, true, T), m, flat));
        with.add(make_smile_option(american(105.0, false, T), m, flat));
        without.add(european(90.0, true, T));
        without.add(american(105.0, false, T));
        const ExposurePaths x = with.simulate(settings(2000)), y = without.simulate(settings(2000));
        for (std::size_t k = 0; k < 2; ++k)
        {
            EXPECT_NEAR(x.trade_values_today[k], y.trade_values_today[k], 1e-5);
            for (std::size_t j = 0; j < x.trade_values[k].size(); ++j)
                ASSERT_NEAR(x.trade_values[k][j], y.trade_values[k][j], 1e-4);
        }
    }

    TEST(SmileOptions, AnAmericanAtAnotherVolatilityIsTheFiniteDifferencePriceAtThatVolatility)
    {
        // One volatility at every strike, 35 %, on a share simulated at 20 %:
        // the share of the option is then the lognormal one of 35 %, at every
        // date, and the American the one of that model.
        const Real r = 0.05, q = 0.02, K = 105.0, vol = 0.35;
        const Time T = 2.0;
        const CrossCurrencyHullWhiteModel m = share(r, q, 1e-7, 0.20);
        const auto flat = map_of(m, T, [&](Real, Real, Time)
                                 { return vol; });
        CrossCurrencyExposureEngine engine(m);
        engine.add(make_smile_option(american(K, false, T), m, flat));
        ExposureSimulationSettings s = settings(20000);
        s.option_underlying = true;
        const ExposurePaths cube = engine.simulate(s);
        const std::size_t n = cube.dates();
        const auto pde = [&](Real spot, std::vector<Time> dates)
        {
            PricingSettings p;
            p.pde_space_steps = 800;
            p.pde_time_steps = 400;
            PDEEngine1D fd(PricingContext{MarketView{}, p, std::make_shared<BlackScholesModel>(spot, r, q, vol)});
            return price(option(K, false, std::make_shared<BermudanExercise>(std::move(dates))), fd).npv;
        };
        const Real exact = pde(kSpot, cube.times);
        std::printf("[SmileAmerican] %.4f +- %.4f, finite differences %.4f\n", cube.trade_values_today[0],
                    cube.trade_values_today_error[0], exact);
        EXPECT_NEAR(cube.trade_values_today[0], exact, 4.0 * cube.trade_values_today_error[0] + 1e-3 * exact);
        const std::size_t i = static_cast<std::size_t>(
            std::lower_bound(cube.times.begin(), cube.times.end(), 1.0 - 1e-9) - cube.times.begin());
        std::vector<Time> left;
        for (std::size_t j = i + 1; j < n; ++j)
            left.push_back(cube.times[j] - cube.times[i]);
        Real sum2 = 0.0;
        int count = 0;
        for (std::size_t p = 0; p < 60; ++p)
        {
            const std::size_t at = p * n + i;
            if (cube.trade_values[0][at] == 0.0)
                continue; // exercised
            const Real gap = cube.trade_values[0][at] - pde(cube.option_underlying[0][at], left);
            sum2 += gap * gap;
            ++count;
        }
        ASSERT_GT(count, 25);
        EXPECT_LT(std::sqrt(sum2 / count), 0.006 * exact);
    }

    TEST(SmileOptions, AnAmericanOnTheSmileIsAMartingaleAboveItsEuropean)
    {
        const Time T = 2.0;
        const CrossCurrencyHullWhiteModel m = share(0.05, 0.0);
        const auto smile = map_of(m, T);
        CrossCurrencyExposureEngine engine(m);
        engine.add(make_smile_option(american(85.0, false, T), m, smile));
        engine.add(make_smile_option(european(85.0, false, T), m, smile));
        engine.add(make_smile_option(american(110.0, true, T), m, smile));
        engine.add(make_smile_option(european(110.0, true, T), m, smile));
        engine.add(make_smile_option(option(110.0, false, std::make_shared<BermudanExercise>(std::vector<Time>{T})), m,
                                     smile));
        engine.add(make_smile_option(european(110.0, false, T), m, smile));
        const ExposurePaths cube = engine.simulate(settings(40000));
        EXPECT_LT(martingale_gap(cube, 0), 4.0);
        EXPECT_GT(cube.trade_values_today[0], cube.trade_values_today[1] + 10.0 * cube.trade_values_today_error[0]);
        // No dividend: a call is never exercised early, on the smile either.
        EXPECT_NEAR(cube.trade_values_today[2], cube.trade_values_today[3], 1e-3 * cube.trade_values_today[3]);
        EXPECT_EQ(cube.trade_values[4], cube.trade_values[5]);
    }

    TEST(SmileOptions, WhatIsRefused)
    {
        const CrossCurrencyHullWhiteModel m = share();
        const auto smile = map_of(m, 1.0);
        EXPECT_THROW(make_smile_option(european(100.0, true, 2.0), m, smile), InvalidInput);
        EXPECT_THROW(make_smile_option(european(100.0, true, 1.0), m, nullptr), InvalidInput);
        EXPECT_THROW(make_smile_option(european(-1.0, true, 1.0), m, smile), InvalidInput);
        for (const bool early : {false, true})
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add(make_smile_option(early ? american(100.0, false, 1.0) : european(100.0, true, 1.0), m, smile));
            ExposureSimulationSettings s = settings(100);
            s.jump_at_default = JumpAtDefault{{-0.2}, CreditCurve(0.02)};
            EXPECT_THROW(engine.simulate(s), InvalidInput);
        }
    }

    // ── Sensitivities ────────────────────────────────────────────────────────

    namespace
    {
        struct Market
        {
            Real zero = 0.035, a = 0.05, sigma = 0.010;
            Real spots[2] = {100.0, 60.0}, yields[2] = {0.02, 0.0}, vols[2] = {0.25, 0.32};
            Real rho_rate[2] = {0.3, -0.2}, rho_shares = 0.5;
        };
        MultiAssetHullWhiteModel model(const Market &m)
        {
            return MultiAssetHullWhiteModel(HullWhiteCurveModel(m.a, m.sigma, DiscountCurve(m.zero)),
                                            {{m.spots[0], m.yields[0], m.vols[0], m.rho_rate[0]},
                                             {m.spots[1], m.yields[1], m.vols[1], m.rho_rate[1]}},
                                            {1.0, m.rho_shares, m.rho_shares, 1.0});
        }
        using Maps = std::vector<std::shared_ptr<const SmileMap>>;
        Maps maps(const MultiAssetHullWhiteModel &m)
        {
            return {map_of(m.asset(0), 2.0), map_of(m.asset(0), 1.0), map_of(m.asset(1), 1.5)};
        }
        /// Bought and sold, European and American, with a swap and an option at
        /// the simulated volatility.
        void book(CrossCurrencyExposureEngine &engine, const Maps &on)
        {
            const auto add = [&](std::size_t share, const VanillaOption &o, std::size_t map, Real quantity)
            { engine.add_on_asset(share, make_smile_option(o, engine.asset_model(share), on[map]), quantity); };
            add(0, european(80.0, false, 2.0, 1000.0), 0, 1.0);
            add(0, european(120.0, true, 2.0, 800.0), 0, -1.0);
            add(0, american(105.0, false, 1.0, 1000.0), 1, 1.0);
            add(1, american(52.0, false, 1.5, 1500.0), 2, -1.0);
            add(1, european(66.0, true, 1.5, 1500.0), 2, 1.0);
            engine.add_on_asset(0, european(100.0, true, 1.0, 300.0));
            engine.add_domestic(make_swap(0.0, 3.0, 0.034, 1, 2, 2e5, true));
        }
        XvaRiskInputs inputs(bool csa)
        {
            XvaRiskInputs in;
            in.counterparty = CreditCurve(0.02);
            in.own = CreditCurve(0.008);
            in.borrowing_spread = 0.004;
            in.lending_spread = 0.0015;
            if (csa)
            {
                Csa terms;
                terms.threshold_counterparty = 1000.0;
                in.csa = terms;
                in.cashflows = MarginPeriodCashflows::Withheld;
            }
            return in;
        }
    } // namespace

    TEST(SmileOptions, WithoutSmoothingTheAdjustmentsAreThePricingEngines)
    {
        const MultiAssetHullWhiteModel m = model(Market{});
        for (const bool csa : {false, true})
        {
            CrossCurrencyExposureEngine engine(m);
            book(engine, maps(m));
            XvaRiskInputs in = inputs(csa);
            in.exercise_smoothing = 0.0;
            const XvaValues direct = engine.xva_values(settings(1000, 4000), in);
            ExposureSimulationSettings s = settings(1000, 4000);
            if (csa)
                s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
            CollateralSettings collateral;
            collateral.cashflows = in.cashflows;
            const ExposurePaths cube = engine.simulate(s);
            const ExposureProfile profile =
                csa ? exposure_profile(collateralise(cube, *in.csa, {}, collateral)) : exposure_profile(cube);
            const Real cva = cva_bilateral(profile, in.counterparty, in.own, in.lgd_counterparty);
            const Real own = dva(profile, in.counterparty, in.own, in.lgd_own);
            // The strips themselves here, their curves in the engine.
            EXPECT_NEAR(direct[XvaOutput::Cva].value, cva, 1e-6 * std::abs(cva));
            EXPECT_NEAR(direct[XvaOutput::Dva].value, own, 1e-6 * std::abs(own));
            EXPECT_LT(cva, 0.0);
            EXPECT_GT(own, 0.0);
        }
    }

    TEST(SmileOptions, EveryAdjointSensitivityIsTheBump)
    {
        // The map stays, as a function of the share over its forward.
        const Market base;
        const MultiAssetHullWhiteModel m = model(base);
        const Maps on = maps(m);
        for (const bool csa : {false, true})
        {
            CrossCurrencyExposureEngine engine(m);
            book(engine, on);
            XvaRiskInputs in = inputs(csa);
            in.keep_regressions = true;
            const XvaRisks adjoint = engine.xva_risks(settings(128, 2000), in);
            in = inputs(csa);
            in.smoothing_widths = adjoint.smoothing_widths;
            in.regressions = adjoint.regressions;
            const auto input_of = [&](Market &x, std::size_t j) -> Real *
            {
                const auto [k, l] = adjoint.assets[j];
                switch (adjoint.factors[j])
                {
                    case XvaRiskFactor::ZeroRate:
                        return &x.zero;
                    case XvaRiskFactor::MeanReversion:
                        return &x.a;
                    case XvaRiskFactor::Sigma:
                        return &x.sigma;
                    case XvaRiskFactor::ForeignZeroRate:
                        return &x.yields[k];
                    case XvaRiskFactor::Spot:
                        return &x.spots[k];
                    case XvaRiskFactor::SpotVolatility:
                        return &x.vols[k];
                    case XvaRiskFactor::CorrelationDomesticSpot:
                        return &x.rho_rate[k];
                    case XvaRiskFactor::CorrelationOfAssets:
                        return &x.rho_shares;
                    default:
                        return nullptr;
                }
            };
            int compared = 0;
            for (std::size_t j = 0; j < adjoint.factors.size(); ++j)
            {
                Market up = base, down = base;
                Real *high = input_of(up, j), *low = input_of(down, j);
                if (high == nullptr)
                    continue;
                EXPECT_NEAR(*high, adjoint.levels[j], 1e-14) << adjoint.labels[j];
                const Real h = 1e-7 * std::max(std::abs(*high), 0.01);
                *high += h;
                *low -= h;
                const auto values = [&](const Market &x)
                {
                    const MultiAssetHullWhiteModel moved = model(x);
                    CrossCurrencyExposureEngine e(moved);
                    book(e, on);
                    return e.xva_values(settings(128, 2000), in);
                };
                const XvaValues x = values(up), y = values(down);
                for (std::size_t o = 0; o < kXvaOutputs; ++o)
                {
                    const Real bump = (x.values[o].value - y.values[o].value) / (2.0 * h);
                    EXPECT_NEAR(adjoint.risks[adjoint.index(static_cast<XvaOutput>(o), j)], bump,
                                2e-5 * std::abs(bump) + 2e-6 * std::abs(adjoint.values[o].value))
                        << adjoint.labels[j] << " of share " << adjoint.assets[j][0] << ", output " << o;
                    compared += std::abs(bump) > 0.0;
                }
            }
            EXPECT_GE(compared, 48);
        }
    }

    TEST(SmileOptions, TheVolatilityOfTheSimulationHardlyMattersToAEuropean)
    {
        // The vega of a CVA to the quote the share is calibrated on moves the
        // whole smile, forwards excepted: that of a forward is zero.
        const Time T = 1.0;
        const CrossCurrencyHullWhiteModel m = share();
        const auto smile = map_of(m, T);
        CrossCurrencyExposureEngine forward(m), call(m);
        for (auto *engine : {&forward, &call})
            engine->add(make_smile_option(european(20.0, true, T, 100.0), m, smile));
        forward.add(make_smile_option(european(20.0, false, T, 100.0), m, smile), -1.0);
        call.add(make_smile_option(european(100.0, true, T, 100.0), m, smile));
        const auto vega = [&](CrossCurrencyExposureEngine &engine)
        {
            const XvaRisks r = engine.xva_risks(settings(2000), inputs(false));
            for (std::size_t j = 0; j < r.factors.size(); ++j)
                if (r.factors[j] == XvaRiskFactor::SpotVolatility)
                    return r.risks[r.index(XvaOutput::Cva, j)];
            return 0.0;
        };
        EXPECT_LT(std::abs(vega(forward)), 0.05 * std::abs(vega(call)));
    }

    TEST(SmileOptions, TheSameBitsOnOneThreadOrMany)
    {
        const MultiAssetHullWhiteModel m = model(Market{});
        CrossCurrencyExposureEngine engine(m);
        book(engine, maps(m));
        ThreadPool pool;
        pool.start(3);
        const ExposurePaths x = engine.simulate(settings(2000, 4000));
        const ExposurePaths y = engine.simulate(settings(2000, 4000), &pool);
        EXPECT_EQ(x.trade_values, y.trade_values);
        EXPECT_EQ(x.trade_cashflows, y.trade_cashflows);
        EXPECT_EQ(engine.xva_risks(settings(300, 4000), inputs(true)).risks,
                  engine.xva_risks(settings(300, 4000), inputs(true), &pool).risks);
        pool.stop();
    }

} // namespace quantModeling
