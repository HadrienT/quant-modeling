#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/leverage.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

// The leverage ratio of a netting set and its cost (#154 B6,
// blueprint/wp/23-xva.md §11.6, §14.34).

namespace quantModeling
{
    namespace
    {
        constexpr Time kMpor = 10.0 / 250.0;
        constexpr Real kNotional = 100.0;

        sa_ccr::Trade swap_trade(Time tenor = 10.0)
        {
            sa_ccr::Trade t;
            t.subclass = sa_ccr::SubClass::InterestRate;
            t.hedging_set = "USD";
            t.notional = kNotional;
            t.long_primary_risk_factor = true;
            t.maturity = tenor;
            t.end = tenor;
            return t;
        }

        CapitalInputs inputs()
        {
            CapitalInputs in;
            in.trades = {swap_trade()};
            in.pd = 0.01;
            in.sector = ba_cva::Sector::Financial;
            in.quality = ba_cva::CreditQuality::InvestmentGrade;
            return in;
        }

        CapitalInputs margined_inputs()
        {
            CapitalInputs in = inputs();
            in.margin.emplace();
            in.margin->margin_period_of_risk = kMpor;
            return in;
        }

        ExposurePaths simulate(std::size_t paths = 2000, std::uint64_t seed = 42)
        {
            const HullWhiteCurveModel m(0.03, 0.01, DiscountCurve(0.04));
            const Real par =
                value_swap(make_swap(0.0, 10.0, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()}).par_rate;
            HullWhiteExposureEngine engine(m);
            engine.add(make_swap(0.0, 10.0, par, 1, 1, kNotional, true));
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            s.keep_cashflows = true;
            s.grid.margin_period_of_risk = kMpor;
            return engine.simulate(s);
        }

        /// The aggregate add-on at t, on the trades aged by hand.
        Real add_on(Time t, const std::optional<sa_ccr::MarginAgreement> &margin = std::nullopt)
        {
            const auto aged = aged_trade(swap_trade(), t);
            return aged ? sa_ccr::add_ons({*aged}, margin).aggregate() : 0.0;
        }

        const CreditCurve kCounterparty(0.02), kOwn(0.01);
        constexpr Real kCostOfCapital = 0.10;

        std::vector<Real> weights(const ExposurePaths &cube)
        {
            return running_cost_weights(cube.times, kCounterparty, kOwn, kCostOfCapital);
        }
    } // namespace

    TEST(LeverageRatio, TheExposureMeasureIsTheOneOfTheText)
    {
        // LEV30.14 to 30.16, RC = max(V - CVMr + CVMp, 0).
        EXPECT_DOUBLE_EQ(leverage::derivative_exposure(100.0, 30.0, 10.0), 1.4 * (70.0 + 10.0));
        EXPECT_DOUBLE_EQ(leverage::derivative_exposure(-100.0, -130.0, 10.0), 1.4 * (30.0 + 10.0));
        // Out of the money the add-on is kept whole: no multiplier.
        EXPECT_DOUBLE_EQ(leverage::derivative_exposure(-1e6, 0.0, 10.0), 14.0);
        EXPECT_DOUBLE_EQ(leverage::minimum_ratio, 0.03);
        EXPECT_DOUBLE_EQ(leverage::tier1_share_of_total_capital, 0.75);
    }

    TEST(LeverageProjection, WithoutMarginItIsTheExpectedExposureAndTheAddOn)
    {
        const ExposurePaths cube = simulate();
        const LeverageProfile out = projected_leverage(cube, inputs());
        EXPECT_DOUBLE_EQ(out.exposure_today, 1.4 * (std::max(cube.trade_values_today[0], 0.0) + add_on(0.0)));
        EXPECT_DOUBLE_EQ(out.tier1_today, 0.03 * out.exposure_today);
        const ExposureStatistics statistics = exposure_statistics(cube);
        const ExposureProfile profile = statistics.profile();
        // The mean of D (max(V, 0) + add-on), the add-on the same on every path.
        for (std::size_t i = 0; i < cube.dates(); ++i)
        {
            Real mean_weight = 0.0;
            for (std::size_t p = 0; p < cube.paths; ++p)
                mean_weight += cube.discount_weight[p * cube.dates() + i];
            mean_weight /= static_cast<Real>(cube.paths);
            const Real expected = 1.4 * (profile.discounted_ee[i] + mean_weight * add_on(cube.times[i]));
            EXPECT_NEAR(out.discounted_tier1[i], 0.03 * expected, 1e-12 * kNotional);
            EXPECT_NEAR(out.expected_exposure[i], expected / cube.discount[i], 1e-10 * kNotional);
        }
        // The multiplier of SA-CCR is at most one: the EAD is below.
        const CapitalProfile capital = projected_capital(cube, inputs());
        for (std::size_t i = 0; i + 1 < cube.dates(); ++i)
            EXPECT_LE(capital.expected_ead[i], out.expected_exposure[i] * (1.0 + 1e-12));
        EXPECT_NEAR(out.expected_exposure.back(), 0.0, 1e-12);
    }

    TEST(LeverageProjection, UnderAPerfectMarginOnlyTheAddOnIsLeft)
    {
        const ExposurePaths paths = simulate();
        Csa csa;
        csa.margin_period_of_risk = kMpor;
        const ExposurePaths cube = cash_margined(paths, csa);
        const CapitalInputs in = margined_inputs();
        const LeverageProfile out = projected_leverage(cube, in);
        for (std::size_t i = 0; i < cube.dates(); ++i)
        {
            const Time t = cube.times[i];
            // The margined maturity factor may be used, and is where it helps:
            // not in the last days of a trade.
            const Real expected = 1.4 * std::min(add_on(t), add_on(t, in.margin));
            Real mean_weight = 0.0;
            for (std::size_t p = 0; p < cube.paths; ++p)
                mean_weight += cube.discount_weight[p * cube.dates() + i];
            mean_weight /= static_cast<Real>(cube.paths);
            EXPECT_NEAR(out.expected_exposure[i], expected * mean_weight / cube.discount[i], 1e-10 * kNotional) << t;
        }
        EXPECT_DOUBLE_EQ(out.exposure_today, 1.4 * add_on(0.0, in.margin));

        // An independent amount is not variation margin, nor is initial
        // margin: neither changes anything.
        Csa with_amount = csa;
        with_amount.independent_amount = 25.0;
        CapitalInputs with_nica = in;
        with_nica.margin->nica = 25.0;
        const LeverageProfile same = projected_leverage(cash_margined(paths, with_amount), with_nica);
        EXPECT_EQ(same.discounted_tier1, out.discounted_tier1);
        EXPECT_EQ(same.exposure_today, out.exposure_today);
        // A threshold leaves what is under it uncollateralised.
        Csa threshold = csa;
        threshold.threshold_counterparty = 2.0;
        const LeverageProfile more = projected_leverage(cash_margined(paths, threshold), in);
        for (std::size_t i = 0; i + 1 < cube.dates(); ++i)
            EXPECT_GT(more.expected_exposure[i], out.expected_exposure[i]);
        // One the bank enjoys leaves the liability unmargined: no exposure.
        Csa one_way = csa;
        one_way.threshold_bank = 1e9;
        EXPECT_EQ(projected_leverage(cash_margined(paths, one_way), in).discounted_tier1, out.discounted_tier1);
    }

    TEST(LeverageProjection, TheCostIsThatOfAProjectedCapitalAndItsErrorItsDispersion)
    {
        std::vector<Real> costs;
        Real error = 0.0;
        const int seeds = 40;
        for (int seed = 1; seed <= seeds; ++seed)
        {
            const ExposurePaths cube = simulate(400, static_cast<std::uint64_t>(seed));
            const LeverageProfile out = projected_leverage(cube, inputs(), {}, weights(cube));
            EXPECT_NEAR(out.cost.value, kva(out.times, out.discounted_tier1, kCounterparty, kOwn, kCostOfCapital),
                        1e-12);
            EXPECT_LT(out.cost.value, 0.0);
            costs.push_back(out.cost.value);
            error += out.cost.error / seeds;
        }
        Real mean = 0.0, variance = 0.0;
        for (const Real c : costs)
            mean += c / seeds;
        for (const Real c : costs)
            variance += (c - mean) * (c - mean) / (seeds - 1);
        // 40 seeds: the dispersion is known to about 11 %.
        EXPECT_NEAR(std::sqrt(variance) / error, 1.0, 0.4);
    }

    TEST(LeverageProjection, AnOptionIsReadAtTheMoneynessOfEachPath)
    {
        // Two paths, two dates, a payer swaption exercised between them.
        sa_ccr::Trade swaption = swap_trade(6.0);
        swaption.start = 1.0;
        swaption.option.emplace();
        swaption.option->type = sa_ccr::OptionType::Call;
        swaption.option->side = sa_ccr::OptionSide::Bought;
        swaption.option->underlying_price = 0.04;
        swaption.option->strike = 0.04;
        swaption.option->exercise = 1.0;
        CapitalInputs in = inputs();
        in.trades = {swaption};
        ExposurePaths cube;
        cube.times = {1.0, 2.0};
        cube.discount = {1.0, 1.0};
        cube.paths = 2;
        cube.discount_weight.assign(4, 1.0);
        cube.trade_values_today = {1.0};
        cube.trade_values = {{3.0, 2.0, 0.0, 0.0}};
        OptionUnderlyingPaths underlying;
        underlying.values = {0.05, 0.05, 0.03, 0.03};
        in.option_underlying = {underlying};
        const LeverageProfile out = projected_leverage(cube, in);
        // At 2 years the first path holds the swap; the second nothing.
        const auto held = aged_trade(swaption, 2.0, {0.05, 0.05, true, false});
        ASSERT_TRUE(held.has_value());
        EXPECT_FALSE(aged_trade(swaption, 2.0, {0.03, 0.03, true, false}).has_value());
        EXPECT_NEAR(out.expected_exposure[1], 0.5 * 1.4 * (2.0 + sa_ccr::add_ons({*held}).aggregate()), 1e-12);
        // Without the paths the option is carried as its underlying on both.
        in.option_underlying.clear();
        EXPECT_NEAR(projected_leverage(cube, in).expected_exposure[1],
                    1.4 * (1.0 + sa_ccr::add_ons({*held}).aggregate()), 1e-12);
    }

    TEST(LeverageProjection, TheReportAddsItAndMovesNothingElse)
    {
        const ExposurePaths paths = simulate();
        XvaInputs in;
        in.counterparty = kCounterparty;
        in.own = kOwn;
        in.csa.emplace();
        in.csa->margin_period_of_risk = kMpor;
        in.csa->threshold_counterparty = 1.0;
        in.borrowing_spread = 0.01;
        in.cost_of_capital = kCostOfCapital;
        in.capital = margined_inputs();
        in.capital->margin->threshold = 1.0;
        const XvaReport plain = xva_report(paths, in);
        EXPECT_FALSE(plain.leverage.has_value());
        in.leverage.emplace();
        const XvaReport out = xva_report(paths, in);
        EXPECT_EQ(out.cva.value, plain.cva.value);
        EXPECT_EQ(out.kva, plain.kva);
        EXPECT_EQ(out.fca, plain.fca);
        EXPECT_EQ(out.capital->discounted_capital, plain.capital->discounted_capital);
        ASSERT_TRUE(out.leverage.has_value());
        const ExposurePaths cube = cash_margined(paths, *in.csa);
        const LeverageProfile expected = projected_leverage(cube, *in.capital, {}, weights(cube));
        EXPECT_EQ(out.leverage->cost.value, expected.cost.value);
        EXPECT_LT(out.leverage->cost.value, 0.0);
        // Twice the ratio, twice the cost.
        in.leverage->ratio = 0.06;
        EXPECT_NEAR(xva_report(paths, in).leverage->cost.value, 2.0 * expected.cost.value, 1e-12);

        in.capital.reset();
        EXPECT_THROW(xva_report(paths, in), InvalidInput);
        EXPECT_NE(reduction_obstacle(in), "");
    }

    TEST(LeverageProjection, RejectsWhatItCannotUse)
    {
        const ExposurePaths cube = simulate(16);
        CapitalInputs none = inputs();
        none.trades.clear();
        EXPECT_THROW(projected_leverage(cube, none), InvalidInput);
        EXPECT_THROW(projected_leverage(cube, inputs(), {0.0}), InvalidInput);
        EXPECT_THROW(projected_leverage(cube, inputs(), {1.0}), InvalidInput);
        EXPECT_THROW(projected_leverage(cube, inputs(), {}, {1.0}), InvalidInput);
        ExposurePaths historical = cube;
        historical.measure = ExposureMeasure::Historical;
        EXPECT_THROW(projected_leverage(historical, inputs()), InvalidInput);
        ExposurePaths two = cube;
        two.trade_values.push_back(two.trade_values[0]);
        EXPECT_THROW(projected_leverage(two, inputs()), InvalidInput);
    }

} // namespace quantModeling
