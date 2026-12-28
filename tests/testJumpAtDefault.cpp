#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

// blueprint/wp/23-xva.md (#154 C1 and M5): the exchange rate, or each share,
// jumps when the counterparty defaults, after the last margin call. The
// oracles are Black's formula without a CSA and a quadrature with one: neither
// reads the engine's paths.

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 1.10, kVolatility = 0.09;
        constexpr Time kMpor = 10.0 / 250.0;

        CrossCurrencyHullWhiteModel model(Real rates_volatility = 0.010)
        {
            return CrossCurrencyHullWhiteModel(
                HullWhiteCurveModel(0.03, rates_volatility, DiscountCurve(0.04)),
                HullWhiteCurveModel(0.05, 0.8 * rates_volatility, DiscountCurve(0.025)), kSpot, kVolatility,
                {0.35, 0.25, -0.40});
        }

        const CreditCurve &counterparty()
        {
            static const CreditCurve curve({1.0, 3.0}, {0.02, 0.05});
            return curve;
        }

        ExposureSimulationSettings settings(std::size_t paths, std::vector<Real> jumps, bool collateral = false)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.keep_cashflows = true;
            if (collateral)
                s.grid.margin_period_of_risk = kMpor;
            if (!jumps.empty())
                s.jump_at_default = JumpAtDefault{std::move(jumps), counterparty(), true};
            return s;
        }

        XvaInputs inputs(bool collateral = false)
        {
            XvaInputs in;
            in.counterparty = counterparty();
            in.own = CreditCurve(0.01);
            in.borrowing_spread = 0.004;
            in.lending_spread = 0.002;
            if (collateral)
            {
                in.csa = Csa{};
                in.csa->margin_period_of_risk = kMpor;
            }
            return in;
        }

        /// E[max(X - K, 0)], or the put, for a lognormal X of mean `forward`;
        /// a strike that is not positive leaves a forward or nothing.
        Real black(Real forward, Real strike, Real deviation, bool call)
        {
            if (strike <= 0.0)
                return call ? forward - strike : 0.0;
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                        : strike * norm_cdf(-d2) - forward * norm_cdf(-d1);
        }

        /// The CVA of a profile of discounted exposures given default.
        Real cva_of(const std::vector<Time> &times, const std::vector<Real> &exposure, const XvaInputs &in)
        {
            const std::vector<Real> w = first_to_default_weights(times, in.counterparty, in.own);
            Real sum = 0.0;
            for (std::size_t i = 0; i < times.size(); ++i)
                sum += w[i] * exposure[i];
            return -in.lgd_counterparty * sum;
        }

        void expect_same(const Estimate &a, const Estimate &b)
        {
            EXPECT_EQ(a.value, b.value);
            EXPECT_EQ(a.error, b.error);
        }

        /// The figures a jump must leave alone, and the independent ones.
        void expect_same_other_figures(const XvaReport &a, const XvaReport &b)
        {
            EXPECT_EQ(a.exposure.discounted_ee, b.exposure.discounted_ee);
            EXPECT_EQ(a.exposure.pfe, b.exposure.pfe);
            expect_same(a.cva_independent, b.cva_independent);
            expect_same(a.dva_independent, b.dva_independent);
            EXPECT_EQ(a.cva_unilateral, b.cva_unilateral);
            EXPECT_EQ(a.fca, b.fca);
            EXPECT_EQ(a.fba, b.fba);
            EXPECT_EQ(a.colva, b.colva);
            EXPECT_EQ(a.mva, b.mva);
            EXPECT_EQ(a.expected_initial_margin, b.expected_initial_margin);
        }

        /// A forward, a cross-currency swap and a dollar swap.
        void add_book(CrossCurrencyExposureEngine &engine)
        {
            engine.add(FXForward(1.08, 2.5, 100.0));
            engine.add(CrossCurrencySwap(3.0, 60.0, 66.0, 0.025, 0.04), -1.0);
            engine.add_domestic(make_swap(0.0, 3.0, 0.041, 1, 4, 100.0, true));
        }
    } // namespace

    TEST(JumpAtDefault, AJumpOfZeroIsNoJumpToTheBit)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        for (const int margin : {0, 1, 2, 3}) // none, variation, flows withheld, initial margin
        {
            const ExposurePaths plain = engine.simulate(settings(500, {}, margin > 0));
            const ExposurePaths with = engine.simulate(settings(500, {0.0}, margin > 0));
            ASSERT_TRUE(with.jump);
            EXPECT_FALSE(plain.jump);
            EXPECT_EQ(plain.trade_values, with.trade_values);
            EXPECT_EQ(plain.trade_values, with.jump->alive.trade_values);
            EXPECT_EQ(plain.trade_values, with.jump->at_default.trade_values);
            XvaInputs in = inputs(margin > 0);
            if (margin == 2)
                in.collateral.cashflows = MarginPeriodCashflows::Withheld;
            if (margin == 3)
                in.initial_margin = DimSettings{};
            const XvaReport a = xva_report(plain, in), b = xva_report(with, in);
            expect_same_other_figures(a, b);
            expect_same(a.cva, b.cva);
            expect_same(a.dva, b.dva);
            EXPECT_FALSE(a.exposure_at_default);
            ASSERT_TRUE(b.exposure_at_default);
            EXPECT_EQ(a.exposure.discounted_ee, b.exposure_at_default->discounted_ee);
            for (std::size_t j = 0; j < a.contributions.size(); ++j)
            {
                EXPECT_EQ(a.contributions[j].standalone_cva, b.contributions[j].standalone_cva);
                EXPECT_EQ(a.contributions[j].incremental_cva, b.contributions[j].incremental_cva);
                EXPECT_EQ(a.contributions[j].incremental_cva_error, b.contributions[j].incremental_cva_error);
                if (margin == 0)
                {
                    EXPECT_EQ(a.contributions[j].marginal_cva, b.contributions[j].marginal_cva);
                }
            }
        }
    }

    TEST(JumpAtDefault, TheJumpTouchesTheDefaultLegsAlone)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        XvaInputs in = inputs(true);
        in.collateral_spread = 0.001;
        in.initial_margin = DimSettings{};
        in.initial_margin_spread = 0.004;
        const XvaReport a = xva_report(engine.simulate(settings(500, {}, true)), in);
        const XvaReport b = xva_report(engine.simulate(settings(500, {-0.3}, true)), in);
        expect_same_other_figures(a, b);
        EXPECT_NE(a.cva.value, b.cva.value);
        // The bank's own default moves no spot: only the drift differs.
        EXPECT_NE(a.dva.value, b.dva.value);
        // Its size is checked in AnFxForwardWithoutCollateralIsBlacksFormula;
        // what the initial margin leaves of it is a tail.
        EXPECT_NEAR(a.dva.value, b.dva.value, 0.5 * std::abs(a.dva.value));
    }

    /**
     * V(t) = P_d(t, T) N (F(t, T) − K) for a forward to T, F a lognormal
     * martingale under the T-forward measure, of variance v(0, T) − v(t, T).
     * Given default at t the forward is F(0, T) S_C(t)^J (1 + J) on average:
     * the discounted exposure is P_d(0, T) times a Black price, rates
     * stochastic and correlated included.
     */
    TEST(JumpAtDefault, AnFxForwardWithoutCollateralIsBlacksFormula)
    {
        const CrossCurrencyHullWhiteModel m = model();
        const Time T = 5.0;
        const Real K = 1.15, N = 100.0;
        for (const Real quantity : {1.0, -1.0})
            for (const Real J : {-0.30, 0.25})
            {
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(K, T, N), quantity);
                const XvaInputs in = inputs();
                const XvaReport report = xva_report(engine.simulate(settings(20000, {J})), in);
                const ExposureStatistics &given = *report.exposure_at_default;
                std::vector<Real> exact;
                for (std::size_t i = 0; i < given.times.size(); ++i)
                {
                    const Time t = given.times[i];
                    const Real mean = m.forward_fx(T) * std::pow(counterparty().survival(t), J) * (1.0 + J);
                    const Real sd = std::sqrt(m.forward_variance(0.0, T) - m.forward_variance(t, T));
                    // The 2e-3 is for exposures so far in the tail that no
                    // path, or a few, reach them; the profile is of order 1.
                    // At T the forward has been paid: nothing is left.
                    exact.push_back(t > T - 1e-9 ? 0.0
                                                 : N * m.domestic().discount().discount(T) *
                                                       black(mean, K, sd, quantity > 0.0));
                    EXPECT_NEAR(given.discounted_ee[i], exact[i], 4.5 * given.discounted_ee_error[i] + 2e-3)
                        << "t=" << t << " J=" << J << " quantity=" << quantity;
                }
                EXPECT_NEAR(report.cva.value, cva_of(given.times, exact, in), 3.5 * report.cva.error);
                // The DVA: the counterparty is alive, its spot only drifts.
                std::vector<Real> alive;
                for (const Time t : given.times)
                    alive.push_back(t > T - 1e-9
                                        ? 0.0
                                        : -N * m.domestic().discount().discount(T) *
                                              black(m.forward_fx(T) * std::pow(counterparty().survival(t), J), K,
                                                    std::sqrt(m.forward_variance(0.0, T) - m.forward_variance(t, T)),
                                                    quantity < 0.0));
                const std::vector<Real> own = first_to_default_weights(given.times, in.own, in.counterparty);
                Real dva = 0.0;
                for (std::size_t i = 0; i < own.size(); ++i)
                    dva -= in.lgd_own * own[i] * alive[i];
                EXPECT_NEAR(report.dva.value, dva, 3.5 * report.dva.error);
            }
    }

    /**
     * Under a CSA without threshold the exposure given default at t is
     *
     *   N P_d(t, T) (F_s R m(t) (1 + J) − K) − N P_d(s, T) (F_s m(s) − K),
     *
     * s = t − MPoR, R the move of the forward over the margin period. Rates
     * that do not move leave F_s and R independent lognormals: Black over R,
     * then the trapezoid rule over the normal of F_s.
     */
    TEST(JumpAtDefault, AnFxForwardUnderACsaIsItsQuadrature)
    {
        const CrossCurrencyHullWhiteModel m = model(1e-9);
        const Time T = 3.0;
        const Real K = 1.12, N = 100.0;
        const DiscountCurve &domestic = m.domestic().discount();
        const auto bond = [&](Time t)
        { return domestic.discount(T) / domestic.discount(t); };
        for (const Real quantity : {1.0, -1.0})
            for (const Real J : {-0.30, 0.0, 0.25})
            {
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(K, T, N), quantity);
                const XvaInputs in = inputs(true);
                const XvaReport report = xva_report(engine.simulate(settings(20000, {J}, true)), in);
                const ExposureStatistics &given = *report.exposure_at_default;
                std::vector<Real> exact;
                for (const Time t : given.times)
                {
                    const Time s = std::max(t - kMpor, 0.0);
                    const auto spread = [&](Time u)
                    { return std::pow(counterparty().survival(u), J); };
                    // Paid at T: only the collateral is left to give back.
                    const Real now = t > T - 1e-9 ? 0.0 : bond(t);
                    const Real sd = kVolatility * std::sqrt(t - s);
                    Real sum = 0.0;
                    constexpr int kNodes = 400;
                    for (int k = 0; k <= kNodes; ++k)
                    {
                        const Real x = -8.0 + 16.0 * k / kNodes;
                        const Real Fs = m.forward_fx(T) * std::exp(kVolatility * std::sqrt(s) * x -
                                                                   0.5 * kVolatility * kVolatility * s);
                        const Real held = bond(s) * (Fs * spread(s) - K);
                        const Real value = now > 0.0 ? now * black(Fs * spread(t) * (1.0 + J), K + held / now, sd,
                                                                   quantity > 0.0)
                                                     : std::max(-quantity * held, 0.0);
                        sum += (k == 0 || k == kNodes ? 0.5 : 1.0) * std::exp(-0.5 * x * x) * value;
                    }
                    exact.push_back(N * domestic.discount(t) * sum * (16.0 / kNodes) / std::sqrt(2.0 * M_PI));
                    const std::size_t i = exact.size() - 1;
                    EXPECT_NEAR(given.discounted_ee[i], exact[i], 4.5 * given.discounted_ee_error[i] + 1e-5)
                        << "t=" << t << " J=" << J << " quantity=" << quantity;
                }
                EXPECT_NEAR(report.cva.value, cva_of(given.times, exact, in), 3.5 * report.cva.error);
            }
    }

    /// The compensator is what keeps today's price: over the default times,
    /// the forward given default at t and the forward delivered by a
    /// counterparty that never defaulted average to its value.
    TEST(JumpAtDefault, TheDriftBeforeDefaultKeepsTodaysPrice)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(1.15, 4.0, 100.0));
        for (const Real J : {-0.3, 0.25})
            for (const bool compensated : {true, false})
            {
                ExposureSimulationSettings s = settings(20000, {J});
                s.jump_at_default->compensated = compensated;
                const ExposurePaths cube = engine.simulate(s);
                const std::size_t n = cube.dates(), P = cube.paths;
                const std::vector<Real> w = first_to_default_weights(cube.times, counterparty(), CreditCurve(0.0));
                Real sum = 0.0, sum2 = 0.0;
                for (std::size_t p = 0; p < P; ++p)
                {
                    const auto at = [&](std::size_t i)
                    { return p * n + i; };
                    Real x = counterparty().survival(4.0) * cube.discount_weight[at(n - 1)] *
                             cube.jump->alive.trade_cashflows[0][at(n - 1)];
                    for (std::size_t i = 0; i < n; ++i)
                        x += w[i] * cube.discount_weight[at(i)] *
                             (cube.jump->at_default.trade_values[0][at(i)] +
                              cube.jump->at_default.trade_cashflows[0][at(i)]);
                    sum += x;
                    sum2 += x * x;
                }
                const Real mean = sum / static_cast<Real>(P);
                const Real error = std::sqrt((sum2 / static_cast<Real>(P) - mean * mean) / static_cast<Real>(P - 1));
                const Real gap = std::abs(mean - cube.trade_values_today[0]) / error;
                if (compensated)
                {
                    EXPECT_LT(gap, 3.5) << J;
                }
                else
                {
                    EXPECT_GT(gap, 15.0) << J;
                }
            }
    }

    TEST(JumpAtDefault, ADevaluationIsWrongWayForWhoeverSoldTheCurrency)
    {
        const CrossCurrencyHullWhiteModel m = model();
        for (const bool collateral : {false, true})
        {
            const auto cva = [&](Real quantity, Real J)
            {
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(m.forward_fx(3.0), 3.0, 100.0), quantity);
                const XvaReport r = xva_report(engine.simulate(settings(4000, {J}, collateral)), inputs(collateral));
                EXPECT_LE(r.cva.value, 0.0);
                return r.cva.value / r.cva_independent.value;
            };
            // The currency falls: who has sold it gains, and loses the gain.
            EXPECT_GT(cva(-1.0, -0.2), collateral ? 10.0 : 2.0);
            EXPECT_LT(cva(1.0, -0.2), collateral ? 0.01 : 0.5);
            // It rises: the other way round.
            EXPECT_GT(cva(1.0, 0.2), collateral ? 10.0 : 2.0);
            EXPECT_LT(cva(-1.0, 0.2), collateral ? 0.01 : 0.5);
            // And the more it falls the more it costs.
            EXPECT_GT(cva(-1.0, -0.3), cva(-1.0, -0.2));
        }
    }

    TEST(JumpAtDefault, TheTradesNetAfterTheJump)
    {
        const CrossCurrencyHullWhiteModel m = model();
        {
            // A forward and its opposite are worth nothing, jump or not.
            CrossCurrencyExposureEngine engine(m);
            engine.add(FXForward(1.12, 2.0, 100.0));
            engine.add(FXForward(1.12, 2.0, 100.0), -1.0);
            const XvaReport r = xva_report(engine.simulate(settings(500, {-0.3}, true)), inputs(true));
            EXPECT_EQ(r.cva.value, 0.0);
            EXPECT_LT(r.contributions[1].standalone_cva, 0.0);
        }
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        const ExposurePaths cube = engine.simulate(settings(1000, {-0.3}));
        const XvaReport r = xva_report(cube, inputs());
        Real shares = 0.0, alone = 0.0;
        for (std::size_t j = 0; j < 3; ++j)
        {
            const TradeContribution &c = r.contributions[j];
            shares += c.marginal_cva;
            alone += c.standalone_cva;
            XvaInputs in = inputs();
            in.trades = {j};
            EXPECT_NEAR(c.standalone_cva, xva_report(cube, in).cva.value, 1e-12);
            in.trades = {(j + 1) % 3, (j + 2) % 3};
            EXPECT_NEAR(c.incremental_cva, r.cva.value - xva_report(cube, in).cva.value, 1e-12);
        }
        EXPECT_NEAR(shares, r.cva.value, 1e-12);
        EXPECT_GT(r.cva.value, alone);
        // The dollar swap has no euro in it: alone, no jump moves it.
        XvaInputs dollars = inputs();
        dollars.trades = {2};
        const XvaReport swap = xva_report(cube, dollars);
        EXPECT_EQ(swap.cva.value, swap.cva_independent.value);
    }

    TEST(JumpAtDefault, EachShareHasItsOwn)
    {
        const HullWhiteCurveModel rate(0.03, 0.010, DiscountCurve(0.04));
        const MultiAssetHullWhiteModel m(rate, {{100.0, 0.02, 0.22, 0.30}, {50.0, 0.0, 0.35, -0.20}},
                                         {1.0, 0.45, 0.45, 1.0});
        const auto call = [](Real strike)
        {
            return VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, strike),
                                 std::make_shared<EuropeanExercise>(2.0), 10.0);
        };
        CrossCurrencyExposureEngine engine(m);
        engine.add_on_asset(0, call(100.0));
        engine.add_on_asset(1, call(50.0));
        const XvaReport r = xva_report(engine.simulate(settings(2000, {0.0, -0.4})), inputs());
        for (std::size_t k = 0; k < 2; ++k)
        {
            XvaInputs in = inputs();
            in.trades = {k};
            const Real independent =
                xva_report(engine.simulate(settings(2000, {})), in).contributions[0].standalone_cva;
            if (k == 0)
            {
                EXPECT_EQ(r.contributions[k].standalone_cva, independent);
            }
            else // a bought call is worth less when its share falls
            {
                EXPECT_GT(r.contributions[k].standalone_cva, 0.4 * independent);
            }
        }
    }

    /// The margin is called on one cube and the close-out read on the other,
    /// the flows of the margin period with it.
    TEST(JumpAtDefault, TheCloseoutIsReadAfterTheJumpAndTheMarginBefore)
    {
        ExposurePaths before;
        before.times = {0.96, 1.0};
        before.discount = {1.0, 1.0};
        before.paths = 1;
        before.discount_weight = {1.0, 1.0};
        before.trade_values_today = {5.0};
        before.trade_values = {{10.0, 7.0}};
        before.trade_cashflows = {{0.0, 4.0}};
        ExposurePaths after = before;
        after.trade_values = {{20.0, 14.0}};
        after.trade_cashflows = {{0.0, 8.0}};
        Csa csa;
        csa.margin_period_of_risk = 0.04;
        CollateralSettings withheld;
        withheld.cashflows = MarginPeriodCashflows::Withheld;
        EXPECT_DOUBLE_EQ(collateralise(before, csa).trade_values[0].back(), 7.0 - 10.0);
        EXPECT_DOUBLE_EQ(collateralise(before, csa, {}, {}, &after).trade_values[0].back(), 14.0 - 10.0);
        EXPECT_DOUBLE_EQ(collateralise(before, csa, {}, withheld, &after).trade_values[0].back(), 14.0 + 8.0 - 10.0);
        after.times.back() = 1.1;
        EXPECT_THROW(collateralise(before, csa, {}, {}, &after), InvalidInput);
    }

    TEST(JumpAtDefault, TheErrorIsTheDispersionBetweenSeeds)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        for (const bool collateral : {false, true})
        {
            constexpr int kSeeds = 40;
            Real sum = 0.0, sum2 = 0.0, variance = 0.0;
            for (int k = 0; k < kSeeds; ++k)
            {
                ExposureSimulationSettings s = settings(300, {-0.25}, collateral);
                s.seed = 1000 + static_cast<std::uint64_t>(k);
                const Estimate cva = xva_report(engine.simulate(s), inputs(collateral)).cva;
                sum += cva.value;
                sum2 += cva.value * cva.value;
                variance += cva.error * cva.error / kSeeds;
            }
            const Real mean = sum / kSeeds;
            const Real dispersion = std::sqrt((sum2 / kSeeds - mean * mean) * kSeeds / (kSeeds - 1.0));
            // A standard deviation on 40 draws is known to 11 %.
            EXPECT_NEAR(dispersion / std::sqrt(variance), 1.0, 0.4) << collateral;
        }
    }

    TEST(JumpAtDefault, WhatItCannotDoIsRefused)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        for (const std::vector<Real> &sizes :
             {std::vector<Real>{-1.0}, std::vector<Real>{-0.1, -0.1}, std::vector<Real>{std::nan("")}})
            EXPECT_THROW(engine.simulate(settings(10, sizes)), InvalidInput);
        {
            ExposureSimulationSettings none = settings(10, {0.0});
            none.jump_at_default->sizes.clear();
            EXPECT_THROW(engine.simulate(none), InvalidInput);
        }
        EXPECT_THROW(engine.xva_risks(settings(10, {-0.1}), XvaRiskInputs{}), InvalidInput);
        const ExposurePaths cube = engine.simulate(settings(100, {-0.1}));
        XvaInputs in = inputs();
        in.wrong_way_b = 1e-3;
        EXPECT_THROW(xva_report(cube, in), InvalidInput);
        in = inputs();
        in.counterparty = CreditCurve(0.03);
        EXPECT_THROW(xva_report(cube, in), InvalidInput);
        // An American option's exercise is decided on the spots before the jump.
        engine.add(VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Put, 1.1),
                                 std::make_shared<AmericanExercise>(2.0)));
        EXPECT_NO_THROW(engine.simulate(settings(100, {})));
        EXPECT_THROW(engine.simulate(settings(100, {-0.1})), InvalidInput);
        // One currency: there is nothing to jump, whatever the route.
        HullWhiteExposureEngine dollars(m.domestic());
        dollars.add(make_swap(0.0, 3.0, 0.04, 1, 4, 100.0, true));
        EXPECT_THROW(dollars.simulate(settings(10, {-0.1})), InvalidInput);
        EXPECT_THROW(dollars.simulate_netting_set(settings(10, {-0.1}), NettingSetRequest{}), InvalidInput);
        EXPECT_THROW(dollars.xva_risks(settings(10, {-0.1}), XvaRiskInputs{}), InvalidInput);
    }
} // namespace quantModeling
