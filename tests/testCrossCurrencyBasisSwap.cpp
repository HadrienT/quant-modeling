#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/fx/cross_currency_basis_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

// #154 M4 and M6: the float-for-float cross-currency swap, with a basis and
// resets of its notional, and a second currency with two curves (€STR to
// discount, Euribor to project).

namespace quantModeling
{
    namespace
    {
        using Correlations = CrossCurrencyHullWhiteModel::Correlations;
        constexpr Real kSpot = 1.10;

        /// USD on one curve at 4 %; EUR discounted at 2.5 % and, with a
        /// `tenor_basis`, projected that much higher.
        CrossCurrencyHullWhiteModel model(Real tenor_basis = 0.0, Real domestic_basis = 0.0,
                                          Correlations rho = {0.35, 0.25, -0.40},
                                          SpotVolatility fx = SpotVolatility(0.09))
        {
            return CrossCurrencyHullWhiteModel(
                HullWhiteCurveModel(0.03, 0.010, DiscountCurve(0.04), DiscountCurve(0.04 + domestic_basis)),
                HullWhiteCurveModel(0.05, 0.008, DiscountCurve(0.025), DiscountCurve(0.025 + tenor_basis)), kSpot,
                std::move(fx), rho);
        }

        CrossCurrencyBasisSwap basis_swap(Time maturity, bool resets, Real spread = 0.0)
        {
            CrossCurrencyBasisSwap swap(maturity, 100.0, 100.0 * kSpot);
            swap.resets = resets;
            swap.foreign_spread = spread;
            return swap;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.keep_cashflows = true;
            return s;
        }

        /// The largest gap over the dates, in standard errors, between a
        /// trade's value today and the mean of its discounted value and of
        /// what it has paid by then.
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
                    const Real x = paid + w * cube.trade_values[trade][p * n + i] - cube.trade_values_today[trade];
                    sum[i] += x;
                    sum2[i] += x * x;
                }
            }
            Real worst = 0.0;
            const Real count = static_cast<Real>(N);
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real mean = sum[i] / count;
                const Real error = std::sqrt(std::max(sum2[i] / count - mean * mean, 0.0) / (count - 1.0));
                worst = std::max(worst, std::abs(mean) / std::max(error, 1e-13));
            }
            return worst;
        }

        std::size_t date_index(const std::vector<Time> &times, Time t)
        {
            const auto at = std::lower_bound(times.begin(), times.end(), t - 1e-9);
            EXPECT_NEAR(*at, t, 1e-9);
            return static_cast<std::size_t>(at - times.begin());
        }
    } // namespace

    // ── Value today ──────────────────────────────────────────────────────────

    TEST(CrossCurrencyBasisSwap, OnOneCurvePerCurrencyAFloatingLegIsWorthItsNotional)
    {
        const CrossCurrencyHullWhiteModel m = model();
        for (const bool resets : {false, true})
        {
            EXPECT_NEAR(make_cross_currency_basis_swap(basis_swap(7.0, resets), m)->value_today(), 0.0, 1e-11);
            // Covered parity on both discount curves: no basis.
            EXPECT_NEAR(par_cross_currency_basis(basis_swap(7.0, resets), m), 0.0, 1e-14);
            // A spread is an annuity of the euro curve.
            Real annuity = 0.0;
            for (int k = 1; k <= 28; ++k)
                annuity += 0.25 * m.foreign().discount().discount(0.25 * k);
            EXPECT_NEAR(make_cross_currency_basis_swap(basis_swap(7.0, resets, -0.002), m)->value_today(),
                        -0.002 * 100.0 * kSpot * annuity, 1e-11);
        }
    }

    TEST(CrossCurrencyBasisSwap, TheParBasisTakesTheSwapToZeroAndOffsetsTheTenorBasis)
    {
        // Euribor above €STR: a euro leg that pays Euribor is worth more than
        // its notional, and the basis that makes the swap fair is negative by
        // about that much. On €STR there is nothing to offset.
        const CrossCurrencyHullWhiteModel m = model(0.0030);
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap = basis_swap(5.0, resets);
            const Real basis = par_cross_currency_basis(swap, m);
            EXPECT_NEAR(basis, -0.0030, 5e-5);
            swap.foreign_spread = basis;
            EXPECT_NEAR(make_cross_currency_basis_swap(swap, m)->value_today(), 0.0, 1e-11);
            swap.foreign_index = FloatingIndex::Discount;
            EXPECT_NEAR(par_cross_currency_basis(swap, m), 0.0, 1e-14);
        }
    }

    TEST(CrossCurrencyBasisSwap, ADiscountCurveThatCarriesTheMarketBasisGivesItBack)
    {
        // The other use of two curves: €STR projects, and the discount curve
        // is the one the forward exchange rates imply, 20 bp lower. The
        // market's basis is then what the swap is quoted at.
        EXPECT_NEAR(par_cross_currency_basis(basis_swap(5.0, true), model(0.0020)), -0.0020, 5e-5);
        EXPECT_NEAR(par_cross_currency_basis(basis_swap(5.0, true), model(-0.0020)), 0.0020, 5e-5);
    }

    // ── On the paths ─────────────────────────────────────────────────────────

    TEST(CrossCurrencyBasisSwap, EveryLegIsAMartingaleOnceItsFlowsArePutBack)
    {
        // Two curves in each currency, large spreads on both legs, strong
        // correlations and a volatility that changes with time. The convexity
        // is too small to be seen here: it has the two tests below.
        const CrossCurrencyHullWhiteModel m =
            model(0.0040, 0.0030, {0.35, 0.50, -0.60}, SpotVolatility({1.0, 3.0}, {0.12, 0.20}));
        CrossCurrencyExposureEngine engine(m);
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap = basis_swap(6.0, resets, -0.0025);
            swap.frequency = 1;
            swap.domestic_spread = 0.05;
            engine.add(swap);
            swap.receive_foreign = false;
            swap.foreign_index = swap.domestic_index = FloatingIndex::Discount;
            engine.add(swap);
        }
        const ExposurePaths cube = engine.simulate(settings(40000));
        for (std::size_t k = 0; k < cube.trades(); ++k)
            EXPECT_LT(martingale_gap(cube, k), 4.0) << k;
    }

    TEST(CrossCurrencyBasisSwap, ASpotPaidLateHasTheConvexityOfTheSimulatedPaths)
    {
        // The convexity alone, against the paths: S(4) paid at 9, a late
        // payment long enough for the correction to stand far above the noise.
        const CrossCurrencyHullWhiteModel m = model(0.0, 0.0, {0.60, 0.50, -0.20}, SpotVolatility({2.0, 4.0}, {0.10, 0.25}));
        const Time s = 4.0, e = 9.0;
        const Real C = m.late_payment_convexity(0.0, s, e);
        EXPECT_LT(C, -0.01);
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(kSpot, s));
        engine.add(FXForward(kSpot, e));
        CrossCurrencyScenarios scenarios;
        const std::size_t N = 40000;
        const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
        const std::size_t n = cube.dates(), at = date_index(cube.times, s);
        Real sum = 0.0, sum2 = 0.0;
        for (std::size_t p = 0; p < N; ++p)
        {
            const Real x = cube.discount_weight[p * n + n - 1] * scenarios.spot[p * n + at];
            sum += x;
            sum2 += x * x;
        }
        const Real mean = sum / N, error = std::sqrt((sum2 / N - mean * mean) / N);
        const Real bond = m.domestic().discount().discount(e);
        EXPECT_NEAR(mean, bond * m.forward_fx(s) * std::exp(C), 4.0 * error);
        // Without it the gap would show.
        EXPECT_GT(std::abs(mean - bond * m.forward_fx(s)), 6.0 * error);

        // Paid at once, or already read, there is none; and it adds up.
        EXPECT_EQ(m.late_payment_convexity(0.0, s, s), 0.0);
        EXPECT_EQ(m.late_payment_convexity(s, s, e), 0.0);
        EXPECT_THROW(m.late_payment_convexity(5.0, s, e), InvalidInput);
        EXPECT_THROW(m.late_payment_convexity(0.0, e, s), InvalidInput);
    }

    TEST(CrossCurrencyBasisSwap, ASpreadOnTheResettingLegIsPaidOnEachPeriodsSpot)
    {
        // The spread of [s, e] is paid at e on the spot of s: the forward of
        // s, with the convexity of the late payment, discounted from e.
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyBasisSwap swap = basis_swap(6.0, true);
        swap.frequency = 1;
        const Real without = make_cross_currency_basis_swap(swap, m)->value_today();
        swap.domestic_spread = 0.05;
        const Real with = make_cross_currency_basis_swap(swap, m)->value_today();
        Real expected = 0.0, flat = 0.0;
        for (int k = 0; k < 6; ++k)
        {
            const Real paid = 0.05 * 100.0 * m.domestic().discount().discount(k + 1.0) * m.forward_fx(k);
            expected += paid * std::exp(m.late_payment_convexity(0.0, k, k + 1.0));
            flat += paid;
        }
        EXPECT_NEAR(without - with, expected, 1e-11);
        EXPECT_GT(std::abs(expected - flat), 1e-3);
    }

    TEST(CrossCurrencyBasisSwap, OnEveryPathTheValueIsThatOfTheSwapStartedAgain)
    {
        // At a reset date the swap left is a new one, on the curves and the
        // spot of the path: today's formula has to give the path's value.
        const Time T = 5.0;
        const CrossCurrencyHullWhiteModel m = model(0.0040, 0.0030);
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap = basis_swap(T, resets, -0.0025);
            swap.frequency = 2;
            swap.domestic_spread = 0.03;
            CrossCurrencyExposureEngine engine(m);
            engine.add(swap);
            CrossCurrencyScenarios scenarios;
            const std::size_t N = 20;
            const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
            const std::size_t n = cube.dates();
            for (const Time t : {0.5, 2.0, 4.5})
                for (std::size_t p = 0; p < N; ++p)
                {
                    const std::size_t at = p * n + date_index(cube.times, t);
                    const auto rates = [&](const HullWhiteCurveModel &r, Real x, Real basis)
                    {
                        std::vector<Time> pillars;
                        std::vector<Real> discount, projection;
                        for (Time u = 0.5; u <= T - t + 1e-9; u += 0.5)
                        {
                            pillars.push_back(u);
                            discount.push_back(r.zcb(t, t + u, x));
                            projection.push_back(discount.back() * std::exp(-basis * u));
                        }
                        return HullWhiteCurveModel(r.mean_reversion(), r.sigma(), DiscountCurve(pillars, discount),
                                                   DiscountCurve(pillars, projection));
                    };
                    const Real spot = scenarios.spot[at];
                    const CrossCurrencyHullWhiteModel then(rates(m.domestic(), scenarios.domestic[at], 0.0030),
                                                           rates(m.foreign(), scenarios.foreign[at], 0.0040), spot,
                                                           0.09, m.correlations());
                    CrossCurrencyBasisSwap left = swap;
                    left.maturity = T - t;
                    if (resets)
                        left.domestic_notional = 100.0 * spot;
                    ASSERT_NEAR(cube.trade_values[0][at], make_cross_currency_basis_swap(left, then)->value_today(),
                                1e-9)
                        << resets << " " << t;
                }
        }
    }

    TEST(CrossCurrencyBasisSwap, TheConvexityIsTheCovarianceOfTheForwardWithTheBonds)
    {
        // Each correlation has its own term, and the rate's own variance one:
        // small mean reversions make them polynomials. G(u, T) = T - u, so
        // G(u, e) - G(u, s) = e - s all along.
        const Real a = 1e-5, sd = 0.010, sf = 0.008, ss = 0.09, s = 4.0, e = 9.0;
        const auto convexity = [&](Correlations rho)
        {
            return CrossCurrencyHullWhiteModel(HullWhiteCurveModel(a, sd, DiscountCurve(0.04)),
                                               HullWhiteCurveModel(a, sf, DiscountCurve(0.025)), kSpot, ss, rho)
                .late_payment_convexity(0.0, s, e);
        };
        const Real own = -sd * sd * (e - s) * 0.5 * s * s;
        EXPECT_NEAR(convexity({0.0, 0.0, 0.0}), own, 1e-6);
        EXPECT_NEAR(convexity({0.0, 0.5, 0.0}), own - 0.5 * sd * ss * (e - s) * s, 1e-6);
        EXPECT_NEAR(convexity({0.5, 0.0, 0.0}), own + 0.5 * sd * sf * (e - s) * 0.5 * s * s, 1e-6);
    }

    TEST(CrossCurrencyBasisSwap, EachSideAndEachIndexIsReadWhereItIsWritten)
    {
        // Two curves in dollars too: a dollar leg on the overnight index is
        // worth its notional, one on the term index more.
        const CrossCurrencyHullWhiteModel m = model(0.0, 0.0030);
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap = basis_swap(5.0, resets);
            const Real term = make_cross_currency_basis_swap(swap, m)->value_today();
            // About 30 bp a year on 110 dollars, paid by the bank.
            EXPECT_LT(term, -1.0);
            swap.receive_foreign = false;
            EXPECT_DOUBLE_EQ(make_cross_currency_basis_swap(swap, m)->value_today(), -term);
            swap.domestic_index = FloatingIndex::Discount;
            EXPECT_NEAR(make_cross_currency_basis_swap(swap, m)->value_today(), 0.0, 1e-11);
        }
    }

    TEST(CrossCurrencyBasisSwap, TheGridFollowsTheExposureBetweenTwoResets)
    {
        // The default grid against a weekly one: with the quarter's ends
        // alone the CVA was a fifth too small.
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(basis_swap(6.0, true));
        XvaInputs in;
        in.counterparty = CreditCurve(0.02);
        ExposureSimulationSettings s = settings(8000);
        const Real by_default = xva_report(engine.simulate(s), in).cva.value;
        s.grid.weekly_until = s.grid.monthly_until = 6.0;
        const Real weekly = xva_report(engine.simulate(s), in).cva.value;
        EXPECT_LT(weekly, 0.0);
        EXPECT_NEAR(by_default / weekly, 1.0, 0.05);
    }

    TEST(CrossCurrencyBasisSwap, TheFlowsAreThoseOfTheTermSheet)
    {
        // Rebuilt from the factors of each path, without the engine's own
        // decomposition: a rate set at the start of each period, a dollar
        // notional reset at the spot, the difference paid.
        const CrossCurrencyHullWhiteModel m = model(0.0030);
        const Real b = -0.0015, tau = 0.5;
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap = basis_swap(3.0, resets, b);
            swap.frequency = 2;
            CrossCurrencyExposureEngine engine(m);
            engine.add(swap);
            CrossCurrencyScenarios scenarios;
            const std::size_t N = 50;
            const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
            const std::size_t n = cube.dates();
            const Real tenor_basis = std::exp(0.0030 * tau); // projection over discount growth
            for (std::size_t p = 0; p < N; ++p)
            {
                std::vector<Real> expected(n, 0.0);
                Real notional = 100.0 * kSpot, x_d = 0.0, x_f = 0.0;
                for (int k = 0; k < 6; ++k)
                {
                    const Time s = tau * k, e = tau * (k + 1);
                    const std::size_t at = p * n + date_index(cube.times, e);
                    const Real growth_f = tenor_basis / m.foreign().zcb(s, e, x_f);
                    const Real growth_d = 1.0 / m.domestic().zcb(s, e, x_d);
                    const Real spot = scenarios.spot[at];
                    const Real next = !resets ? notional : 100.0 * spot;
                    Real &flow = expected[at - p * n];
                    flow += spot * 100.0 * (growth_f - 1.0 + b * tau);
                    flow -= notional * (growth_d - 1.0);
                    if (k == 5)
                        flow += 100.0 * spot - notional;
                    else
                        flow -= notional - next;
                    notional = next;
                    x_d = scenarios.domestic[at];
                    x_f = scenarios.foreign[at];
                }
                for (std::size_t i = 0; i < n; ++i)
                    ASSERT_NEAR(cube.trade_cashflows[0][p * n + i], expected[i], 1e-9) << resets << " " << i;
                ASSERT_NEAR(cube.trade_values[0][p * n + n - 1], 0.0, 1e-12);
            }
        }
    }

    TEST(CrossCurrencyBasisSwap, ResetsTakeAwayTheExposureToTheExchangeRate)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(basis_swap(10.0, false));
        engine.add(basis_swap(10.0, true));
        const ExposurePaths cube = engine.simulate(settings(8000));
        const ExposureStatistics fixed = exposure_statistics(cube, {0}), reset = exposure_statistics(cube, {1});
        // A constant notional: the exposure of the final exchange, which
        // grows with the square root of time.
        const std::size_t year = date_index(cube.times, 1.0), late = date_index(cube.times, 9.0);
        EXPECT_GT(fixed.ee[late], 2.0 * fixed.ee[year]);
        // Reset every quarter: that of three months of the exchange rate,
        // at any date, and nothing at all right after a reset.
        const Real peak = *std::max_element(reset.ee.begin(), reset.ee.end());
        const Real quarter = 100.0 * kSpot * 0.09 * std::sqrt(0.25) / std::sqrt(2.0 * M_PI);
        EXPECT_LT(peak, 1.3 * quarter);
        EXPECT_GT(peak, 0.3 * quarter);
        EXPECT_LT(peak, 0.2 * fixed.ee[late]);
        const std::size_t n = cube.dates();
        for (std::size_t p = 0; p < 100; ++p)
            ASSERT_NEAR(cube.trade_values[1][p * n + late], 0.0, 1e-9);
    }

    TEST(CrossCurrencyBasisSwap, ASwapAlreadyRunningPaysTheCouponItWasSetAt)
    {
        // 2.1 years left of an annual swap: periods to 0.1, 1.1 and 2.1, the
        // first set 0.9 year ago.
        const CrossCurrencyHullWhiteModel m = model(0.0030);
        CrossCurrencyExposureEngine engine(m);
        for (const bool resets : {false, true})
        {
            CrossCurrencyBasisSwap swap(2.1, 100.0, 118.0);
            swap.frequency = 1;
            swap.resets = resets;
            swap.foreign_spread = -0.002;
            swap.domestic_spread = 0.001;
            EXPECT_THROW(engine.add(swap), InvalidInput);
            swap.foreign_fixing = 0.021;
            swap.domestic_fixing = 0.045;
            engine.add(swap);
        }
        const ExposurePaths cube = engine.simulate(settings(20000));
        const std::size_t n = cube.dates(), first = date_index(cube.times, 0.1);
        CrossCurrencyScenarios scenarios;
        engine.simulate(settings(10), nullptr, &scenarios);
        for (std::size_t p = 0; p < 10; ++p)
        {
            const Real spot = scenarios.spot[p * n + first];
            const Real coupons = spot * 100.0 * (0.021 - 0.002) - 118.0 * (0.045 + 0.001);
            EXPECT_NEAR(cube.trade_cashflows[0][p * n + first], coupons, 1e-10);
            EXPECT_NEAR(cube.trade_cashflows[1][p * n + first], coupons - 118.0 + 100.0 * spot, 1e-10);
        }
        EXPECT_LT(martingale_gap(cube, 0), 4.0);
        EXPECT_LT(martingale_gap(cube, 1), 4.0);
        // The last coupon of a swap with nothing else left.
        CrossCurrencyBasisSwap last(0.1, 100.0, 118.0);
        last.frequency = 1;
        last.foreign_fixing = 0.021;
        last.domestic_fixing = 0.045;
        const Real expected = kSpot * 102.1 * std::exp(-0.0025) - 118.0 * 1.045 * std::exp(-0.004);
        for (const bool resets : {false, true})
        {
            last.resets = resets;
            EXPECT_NEAR(make_cross_currency_basis_swap(last, m)->value_today(), expected, 1e-10);
        }
    }

    TEST(CrossCurrencyBasisSwap, WhatIsNotASwapIsRefused)
    {
        const CrossCurrencyHullWhiteModel m = model();
        const auto refused = [&](auto change)
        {
            CrossCurrencyBasisSwap swap = basis_swap(5.0, true);
            change(swap);
            EXPECT_THROW(make_cross_currency_basis_swap(swap, m), InvalidInput);
        };
        refused([](CrossCurrencyBasisSwap &s)
                { s.maturity = 0.0; });
        refused([](CrossCurrencyBasisSwap &s)
                { s.frequency = 0; });
        refused([](CrossCurrencyBasisSwap &s)
                { s.foreign_notional = -1.0; });
        refused([](CrossCurrencyBasisSwap &s)
                { s.domestic_notional = 0.0; });
        refused([](CrossCurrencyBasisSwap &s)
                { s.foreign_spread = std::nan(""); });
        // A period that begins today is set on today's curves.
        refused([](CrossCurrencyBasisSwap &s)
                { s.foreign_fixing = 0.02; });
    }

    TEST(CrossCurrencyBasisSwap, WhatItDoesNotGoWithSaysSo)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine reset(m), constant(m);
        reset.add(basis_swap(5.0, true));
        constant.add(basis_swap(5.0, false));

        // At default the notional in progress would be read on the jumped
        // spot of an earlier date.
        ExposureSimulationSettings s = settings(100);
        s.jump_at_default.emplace();
        s.jump_at_default->sizes = {-0.10};
        s.jump_at_default->counterparty = CreditCurve(0.02);
        EXPECT_THROW(reset.simulate(s), InvalidInput);
        EXPECT_NO_THROW(constant.simulate(s));

        // The adjoint run reads the constant notional alone.
        XvaRiskInputs inputs;
        inputs.counterparty = CreditCurve(0.03);
        inputs.own = CreditCurve(0.015);
        inputs.lgd_counterparty = inputs.lgd_own = 0.6;
        EXPECT_THROW(reset.xva_risks(settings(100), inputs), InvalidInput);
    }

    TEST(CrossCurrencyBasisSwap, WithAConstantNotionalTheSensitivitiesAreTheBumps)
    {
        XvaRiskInputs inputs;
        inputs.counterparty = CreditCurve(0.03);
        inputs.own = CreditCurve(0.015);
        inputs.lgd_counterparty = inputs.lgd_own = 0.6;
        const auto market = [](Real spot)
        {
            return CrossCurrencyHullWhiteModel(HullWhiteCurveModel(0.03, 0.010, DiscountCurve(0.04)),
                                               HullWhiteCurveModel(0.05, 0.008, DiscountCurve(0.025)), spot, 0.09,
                                               {0.35, 0.25, -0.40});
        };
        const CrossCurrencyHullWhiteModel m = market(kSpot);
        CrossCurrencyExposureEngine engine(m);
        engine.add(basis_swap(5.0, false, -0.002));
        ExposureSimulationSettings s = settings(2000);
        const XvaRisks risks = engine.xva_risks(s, inputs);
        const auto at = std::find(risks.factors.begin(), risks.factors.end(), XvaRiskFactor::Spot);
        ASSERT_NE(at, risks.factors.end());
        const auto cva = [&](Real spot)
        {
            const CrossCurrencyHullWhiteModel moved = market(spot);
            CrossCurrencyExposureEngine other(moved);
            other.add(basis_swap(5.0, false, -0.002));
            return other.xva_values(s, inputs)[XvaOutput::Cva].value;
        };
        const Real h = 1e-5;
        const Real bump = (cva(kSpot + h) - cva(kSpot - h)) / (2.0 * h);
        const auto factor = static_cast<std::size_t>(at - risks.factors.begin());
        EXPECT_NEAR(risks.risk(XvaOutput::Cva, factor).value, bump, 1e-3 * std::abs(bump));
    }

    // ── Two curves in the second currency ────────────────────────────────────

    TEST(CrossCurrencyTwoCurves, EuriborSwapsDiscountedOnTheOvernightCurveReprice)
    {
        // The euro side as the market gives it: €STR swaps for the discount
        // curve, Euribor swaps for the projection one, given the first.
        const std::vector<Time> tenors{1.0, 2.0, 5.0, 10.0};
        const std::vector<Real> estr{0.0200, 0.0210, 0.0235, 0.0265}, euribor{0.0222, 0.0231, 0.0252, 0.0279};
        std::vector<ParRateQuote> ois;
        std::vector<ProjectionSwapQuote> swaps;
        for (std::size_t k = 0; k < tenors.size(); ++k)
        {
            ois.push_back(make_ois_quote(tenors[k], estr[k]));
            swaps.push_back(make_projection_swap_quote(tenors[k], euribor[k], 1, 2));
        }
        const DiscountCurve discount = bootstrap_curve({}, ois);
        const DiscountCurve projection = bootstrap_projection_curve(discount, {}, swaps);
        const CrossCurrencyHullWhiteModel two(HullWhiteCurveModel(0.03, 0.010, DiscountCurve(0.04)),
                                              HullWhiteCurveModel(0.05, 0.008, discount, projection), kSpot, 0.09,
                                              {0.35, 0.25, -0.40});
        EXPECT_FALSE(two.foreign().single_curve());
        EXPECT_TRUE(two.domestic().single_curve());

        CrossCurrencyExposureEngine engine(two);
        for (std::size_t k = 0; k < tenors.size(); ++k)
            engine.add_foreign(make_swap(0.0, tenors[k], euribor[k], 1, 2, 100.0, true));
        engine.add_foreign(Swaption(make_swap(2.0, 5.0, 0.026, 1, 2, 100.0, true), 2.0));
        engine.add(FXForward(1.12, 5.0, 100.0));
        CrossCurrencyBasisSwap resetting = basis_swap(5.0, true, -0.0020);
        engine.add(resetting);
        const ExposurePaths cube = engine.simulate(settings(40000));
        for (std::size_t k = 0; k < tenors.size(); ++k)
            EXPECT_NEAR(cube.trade_values_today[k], 0.0, 1e-7) << tenors[k];
        for (std::size_t k = 0; k < cube.trades(); ++k)
            EXPECT_LT(martingale_gap(cube, k), 4.0) << k;
        // A forward knows nothing of Euribor: parity on the discount curves.
        EXPECT_NEAR(cube.trade_values_today[5],
                    100.0 * (kSpot * discount.discount(5.0) - 1.12 * std::exp(-0.04 * 5.0)), 1e-10);
        // The basis of a swap on Euribor is that of Euribor over €STR.
        EXPECT_NEAR(par_cross_currency_basis(resetting, two), -(euribor[2] - estr[2]), 2e-4);
    }

    TEST(CrossCurrencyTwoCurves, TheSensitivitiesAreRefusedWithTheReason)
    {
        const CrossCurrencyHullWhiteModel two = model(0.0030);
        CrossCurrencyExposureEngine engine(two);
        engine.add(FXForward(1.12, 5.0, 100.0));
        XvaRiskInputs inputs;
        inputs.counterparty = CreditCurve(0.03);
        inputs.own = CreditCurve(0.015);
        EXPECT_THROW(engine.xva_risks(settings(100), inputs), InvalidInput);
    }
} // namespace quantModeling
