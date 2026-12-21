#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/risk/regulatory/sa_ccr.hpp"

#include <cmath>
#include <memory>
#include <vector>

// Item B5 of #154 (blueprint/wp/23-xva.md §20): the exposure engines export
// the underlying price P of each option's supervisory delta (CRE52.40) on
// every path, and the capital projection reads it.

namespace quantModeling
{
    namespace
    {
        constexpr Real kNotional = 100.0;
        constexpr Time kExpiry = 1.0;
        constexpr Time kTenor = 5.0;

        HullWhiteCurveModel model(Real sigma = 0.01)
        {
            return HullWhiteCurveModel(0.03, sigma, DiscountCurve(0.04));
        }

        Real par_rate(const HullWhiteCurveModel &m, const InterestRateSwap &swap)
        {
            return value_swap(swap, MultiCurve{m.discount(), m.projection()}).par_rate;
        }

        /// A 1Y-into-5Y payer swaption struck 25 bp below the forward.
        Swaption payer_swaption(const HullWhiteCurveModel &m)
        {
            const Real forward = par_rate(m, make_swap(kExpiry, kTenor, 0.0, 1, 1, kNotional, true));
            return Swaption(make_swap(kExpiry, kTenor, forward - 0.0025, 1, 1, kNotional, true), kExpiry);
        }

        /// The swaption as SA-CCR describes it (bindings/python/bind_xva.cpp).
        sa_ccr::Trade regulatory(const HullWhiteCurveModel &m, const Swaption &s)
        {
            sa_ccr::Trade t;
            t.subclass = sa_ccr::SubClass::InterestRate;
            t.hedging_set = "USD";
            t.notional = kNotional;
            t.maturity = s.swap.maturity();
            t.start = s.swap.start();
            t.end = s.swap.maturity();
            sa_ccr::OptionTerms o;
            o.type = sa_ccr::OptionType::Call;
            o.side = sa_ccr::OptionSide::Bought;
            o.underlying_price = par_rate(m, s.swap);
            o.strike = s.swap.fixed_rate;
            o.exercise = s.expiry;
            t.option = o;
            return t;
        }

        sa_ccr::Trade regulatory_swap(const InterestRateSwap &swap)
        {
            sa_ccr::Trade t;
            t.subclass = sa_ccr::SubClass::InterestRate;
            t.hedging_set = "USD";
            t.notional = swap.notional;
            t.long_primary_risk_factor = swap.payer;
            t.maturity = swap.maturity();
            t.start = swap.start();
            t.end = swap.maturity();
            return t;
        }

        /// The netting set of every trade of the cube, as one trade.
        ExposurePaths netted(const ExposurePaths &cube)
        {
            ExposurePaths out = cube;
            std::vector<Real> sum(cube.paths * cube.dates(), 0.0);
            Real today = 0.0;
            for (std::size_t k = 0; k < cube.trades(); ++k)
            {
                for (std::size_t j = 0; j < sum.size(); ++j)
                    sum[j] += cube.trade_values[k][j];
                today += cube.trade_values_today[k];
            }
            out.trade_values = {sum};
            out.trade_values_today = {today};
            out.trade_cashflows.clear();
            out.option_underlying.clear();
            return out;
        }

        CapitalInputs inputs(std::vector<sa_ccr::Trade> trades)
        {
            CapitalInputs in;
            in.trades = std::move(trades);
            in.pd = 0.01;
            in.lgd = 0.40;
            in.sector = ba_cva::Sector::Financial;
            in.quality = ba_cva::CreditQuality::InvestmentGrade;
            return in;
        }
    } // namespace

    // Today's P of a swaption is the par rate of the swap it exercises into.
    TEST(CapitalUnderlyingPaths, ForwardSwapRateTodayIsTheParRate)
    {
        const HullWhiteCurveModel m = model();
        const Swaption s = payer_swaption(m);
        const auto value = make_future_value(s, m);
        ASSERT_TRUE(value->has_underlying_price());
        EXPECT_NEAR(value->underlying_price_today(), par_rate(m, s.swap), 1e-12);
        // A swap is not an option.
        EXPECT_FALSE(make_future_value(s.swap, m)->has_underlying_price());
    }

    // Without volatility every path is today's curve: P is the par rate on
    // every date before the expiry.
    TEST(CapitalUnderlyingPaths, DeterministicPathsKeepTodaysForwardSwapRate)
    {
        const HullWhiteCurveModel m = model(1e-10);
        const Swaption s = payer_swaption(m);
        HullWhiteExposureEngine engine(m);
        engine.add(s);
        engine.add(s.swap, -1.0);
        ExposureSimulationSettings settings;
        settings.paths = 8;
        settings.option_underlying = true;
        const ExposurePaths cube = engine.simulate(settings);
        ASSERT_EQ(cube.option_underlying.size(), 2u);
        EXPECT_TRUE(cube.option_underlying[1].empty());
        const std::size_t n = cube.dates();
        ASSERT_EQ(cube.option_underlying[0].size(), cube.paths * n);
        const Real par = par_rate(m, s.swap);
        for (std::size_t p = 0; p < cube.paths; ++p)
            for (std::size_t i = 0; i < n && cube.times[i] <= kExpiry + 1e-12; ++i)
                EXPECT_NEAR(cube.option_underlying[0][p * n + i], par, 1e-9) << p << " " << i;
    }

    // Asking for P changes nothing else in the cube, and is not kept unasked.
    TEST(CapitalUnderlyingPaths, TheUnderlyingLeavesTheCubeAlone)
    {
        const HullWhiteCurveModel m = model();
        const Swaption s = payer_swaption(m);
        HullWhiteExposureEngine engine(m);
        engine.add(s);
        ExposureSimulationSettings settings;
        settings.paths = 64;
        const ExposurePaths plain = engine.simulate(settings);
        EXPECT_TRUE(plain.option_underlying.empty());
        settings.option_underlying = true;
        const ExposurePaths with = engine.simulate(settings);
        EXPECT_EQ(plain.trade_values, with.trade_values);
        EXPECT_EQ(plain.discount_weight, with.discount_weight);
        // P moves with the rate: a payer swaption's value rises with it.
        const std::size_t n = with.dates();
        std::size_t agree = 0, pairs = 0;
        for (std::size_t p = 1; p < with.paths; ++p)
        {
            const std::size_t i = 0;
            const Real dp = with.option_underlying[0][p * n + i] - with.option_underlying[0][i];
            const Real dv = with.trade_values[0][p * n + i] - with.trade_values[0][i];
            if (dp != 0.0)
            {
                ++pairs;
                agree += (dp > 0.0) == (dv > 0.0);
            }
        }
        EXPECT_EQ(agree, pairs);
    }

    // The capital of the wired route is SA-CCR's on each path's trades: the
    // oracle of CapitalFutureDelta.PathEadIsSaCcrOnThePathTrades, on paths
    // the engine drew, before and after the exercise.
    TEST(CapitalUnderlyingPaths, WiredCapitalMatchesThePathOracle)
    {
        const HullWhiteCurveModel m = model();
        const Swaption s = payer_swaption(m);
        const InterestRateSwap hedge = make_swap(0.0, 3.0, 0.04, 1, 1, 50.0, false);
        HullWhiteExposureEngine engine(m);
        engine.add(s);
        engine.add(hedge);
        ExposureSimulationSettings settings;
        settings.paths = 200;
        settings.option_underlying = true;
        const ExposurePaths cube = engine.simulate(settings);
        const ExposurePaths net = netted(cube);
        const std::size_t N = cube.paths, n = cube.dates();

        const sa_ccr::Trade option = regulatory(m, s);
        const sa_ccr::Trade linear = regulatory_swap(hedge);
        CapitalInputs in = inputs({option, linear});
        in.option_underlying = {OptionUnderlyingPaths{cube.option_underlying[0], true}, std::nullopt};
        const CapitalProfile profile = projected_capital(net, in);

        std::size_t exercise = 0;
        for (std::size_t i = 0; i < n; ++i)
            if (cube.times[i] <= kExpiry + 1e-12)
                exercise = i;
        bool some_exercised = false, some_lapsed = false;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time t = cube.times[i];
            Real sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                std::vector<sa_ccr::Trade> live;
                const Real P = cube.option_underlying[0][p * n + i];
                if (t < kExpiry - 1e-12)
                {
                    if (P > 0.0)
                    {
                        sa_ccr::Trade o = option;
                        o.option->underlying_price = P;
                        live.push_back(*aged_trade(o, t));
                    }
                }
                else if (cube.option_underlying[0][p * n + exercise] > option.option->strike)
                {
                    some_exercised = true;
                    if (auto a = aged_trade(option, t))
                        live.push_back(*a);
                }
                else
                    some_lapsed = true;
                if (auto a = aged_trade(linear, t))
                    live.push_back(*a);
                const Real add_on = live.empty() ? 0.0 : sa_ccr::add_ons(live).aggregate();
                sum += net.discount_weight[p * n + i] *
                       sa_ccr::exposure_at_default(net.trade_values[0][p * n + i], add_on);
            }
            const Real expected = sum / static_cast<Real>(N) / net.discount[i];
            EXPECT_NEAR(profile.expected_ead[i], expected, 1e-12 * std::max(1.0, expected)) << i;
        }
        EXPECT_TRUE(some_exercised);
        EXPECT_TRUE(some_lapsed);
        // Today's moneyness is another profile.
        const CapitalProfile today = projected_capital(net, inputs({option, linear}));
        EXPECT_DOUBLE_EQ(profile.ead_today, today.ead_today);
        EXPECT_NE(profile.expected_ead[exercise + 1], today.expected_ead[exercise + 1]);
    }

    // Under a CSA the report's netting set leaves the margin period's dates
    // out: the underlying is read on the dates that are left, the same as
    // the projection on the collateralised cube.
    TEST(CapitalUnderlyingPaths, TheReportReadsTheUnderlyingOnItsDates)
    {
        constexpr Time kMpor = 10.0 / 250.0;
        const HullWhiteCurveModel m = model();
        const Swaption s = payer_swaption(m);
        HullWhiteExposureEngine engine(m);
        engine.add(s);
        ExposureSimulationSettings settings;
        settings.paths = 400;
        settings.keep_cashflows = true;
        settings.option_underlying = true;
        settings.grid.margin_period_of_risk = kMpor;
        const ExposurePaths cube = engine.simulate(settings);

        Csa csa;
        csa.margin_period_of_risk = kMpor;
        XvaInputs in;
        in.counterparty = CreditCurve(0.02);
        in.own = CreditCurve(0.01);
        in.csa = csa;
        CapitalInputs capital = inputs({regulatory(m, s)});
        capital.option_underlying = {OptionUnderlyingPaths{cube.option_underlying[0], true}};
        in.capital = capital;
        const XvaReport report = xva_report(cube, in);
        ASSERT_TRUE(report.capital);

        const ExposurePaths collateralised = collateralise(cube, csa);
        ASSERT_LT(collateralised.dates(), cube.dates());
        CapitalInputs picked = capital;
        std::vector<Real> &u = picked.option_underlying[0]->values;
        u.clear();
        for (std::size_t p = 0; p < cube.paths; ++p)
            for (const Time t : collateralised.times)
                for (std::size_t i = 0; i < cube.dates(); ++i)
                    if (cube.times[i] == t)
                        u.push_back(cube.option_underlying[0][p * cube.dates() + i]);
        const CapitalProfile expected = projected_capital(collateralised, picked);
        ASSERT_EQ(report.capital->expected_ead.size(), expected.expected_ead.size());
        for (std::size_t r = 0; r < expected.expected_ead.size(); ++r)
            EXPECT_DOUBLE_EQ(report.capital->expected_ead[r], expected.expected_ead[r]) << r;
        EXPECT_TRUE(std::isfinite(report.kva));
    }

    // The rate-plus-asset engine: P of an equity option is the asset's spot
    // on the path, today's spot today.
    TEST(CapitalUnderlyingPaths, EquityOptionUnderlyingIsTheSpot)
    {
        const HullWhiteCurveModel rates = model();
        const CrossCurrencyHullWhiteModel m = make_asset_model(rates, 100.0, 0.01, 0.25, 0.1);
        CrossCurrencyExposureEngine engine(m);
        engine.add(VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 105.0),
                                 std::make_shared<EuropeanExercise>(1.0), 1.0));
        engine.add_domestic(make_swap(0.0, 2.0, 0.04, 1, 1, 10.0, true));
        ExposureSimulationSettings settings;
        settings.paths = 32;
        settings.option_underlying = true;
        CrossCurrencyScenarios scenarios;
        const ExposurePaths cube = engine.simulate(settings, nullptr, &scenarios);
        ASSERT_EQ(cube.option_underlying.size(), 2u);
        EXPECT_EQ(cube.option_underlying[0], scenarios.spot);
        EXPECT_TRUE(cube.option_underlying[1].empty());
        const auto option = make_cross_currency_future_value(
            VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, 105.0),
                          std::make_shared<EuropeanExercise>(1.0), 1.0),
            m);
        EXPECT_DOUBLE_EQ(option->underlying_price_today(), 100.0);
    }

} // namespace quantModeling
