#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/simm_program.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

// Lot X7 of blueprint/wp/23-xva.md, the part that needs no GPU: a trade
// written as a flat program is the trade, and the exposure of a netting set
// asked for without its cube is the one read off the cube. The device runs
// the same functions (tests/gpu/testGpuExposure.cpp).

namespace quantModeling
{
    namespace
    {
        constexpr Real kA = 0.03, kSigma = 0.01;

        DiscountCurve curve(Real level, Real slope)
        {
            std::vector<Time> times;
            std::vector<Real> dfs;
            for (int k = 1; k <= 160; ++k)
            {
                const Time t = 0.25 * k;
                times.push_back(t);
                dfs.push_back(std::exp(-(level + slope * (1.0 - std::exp(-t / 5.0))) * t));
            }
            return DiscountCurve(times, dfs, CurveExtrapolation::FlatForward);
        }

        /// Two curves: the projection curve sits above the discount curve.
        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(kA, kSigma, curve(0.035, 0.004), curve(0.038, 0.005));
        }

        InterestRateSwap swap(const HullWhiteCurveModel &m, Time start, Time tenor, bool payer,
                              Real moneyness = 0.0, Real spread = 0.0)
        {
            const Real par = value_swap(make_swap(start, tenor, 0.0, 1, 2),
                                        MultiCurve{m.discount(), m.projection()})
                                 .par_rate;
            return make_swap(start, tenor, par + moneyness, 1, 2, 1e7, payer, spread);
        }

        /// A book with every kind of term: swaps on both sides (one started,
        /// one forward, one with a spread), swaptions bought and sold.
        void fill(HullWhiteExposureEngine &engine, const HullWhiteCurveModel &m)
        {
            engine.add(swap(m, 0.0, 10.0, true));
            engine.add(swap(m, 1.0, 6.0, false, 0.004, 0.001), 2.0);
            engine.add(Swaption{swap(m, 2.0, 5.0, true, 0.002), 2.0});
            engine.add(Swaption{swap(m, 3.0, 4.0, false, -0.001), 3.0}, -1.5);
        }

        /// Wrong-way risk with the weights of xva_report(): α_r = -LGD_C
        /// S_I(t_{r-1}), β_r = -LGD_I (S_I(t_{r-1}) - S_I(t_r)).
        NettingSetWrongWay wrong_way(Real b, const CreditCurve &counterparty, const CreditCurve &own, Real lgd)
        {
            NettingSetWrongWay w;
            w.b = b;
            w.counterparty = counterparty;
            w.weights = [own, lgd](const std::vector<Time> &times, std::vector<Real> &on_positive,
                                   std::vector<Real> &on_negative)
            {
                on_positive.resize(times.size());
                on_negative.resize(times.size());
                Time previous = 0.0;
                for (std::size_t r = 0; r < times.size(); ++r)
                {
                    const Real before = own.survival(previous);
                    on_positive[r] = -lgd * before;
                    on_negative[r] = -lgd * (before - own.survival(times[r]));
                    previous = times[r];
                }
            };
            return w;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 2026;
            s.keep_cashflows = true;
            return s;
        }
    } // namespace

    TEST(ExposureProgram, ACompiledTradeGivesItsOwnValuesAndCashFlows)
    {
        const HullWhiteCurveModel m = model();
        std::vector<std::unique_ptr<FutureValue>> trades;
        trades.push_back(make_future_value(swap(m, 0.0, 10.0, true), m));
        trades.push_back(make_future_value(swap(m, 1.0, 6.0, false, 0.004, 0.001), m));
        trades.push_back(make_future_value(Swaption{swap(m, 2.0, 5.0, true, 0.002), 2.0}, m));
        trades.push_back(make_future_value(Swaption{swap(m, 3.0, 4.0, false, -0.001), 3.0}, m));
        std::vector<Time> events;
        for (const auto &trade : trades)
            for (const Time t : trade->event_times())
                events.push_back(t);
        const std::vector<Time> grid = exposure_grid(10.0, events);
        xva::ExposureProgram program;
        for (const auto &trade : trades)
        {
            trade->bind(grid);
            ASSERT_TRUE(trade->compile(program));
        }
        ASSERT_EQ(program.trades.size(), trades.size());
        ASSERT_EQ(program.dates, grid.size());
        const xva::ProgramView view = program.view();

        // A random walk wide enough to exercise some swaptions and not others.
        const int n = static_cast<int>(grid.size());
        std::vector<Real> state(grid.size());
        std::size_t exercised_paths = 0, compared = 0;
        for (std::uint64_t p = 0; p < 64; ++p)
        {
            PhiloxGaussianSource gaussian(7, p);
            Real x = 0.0;
            Time previous = 0.0;
            for (std::size_t i = 0; i < grid.size(); ++i)
            {
                x += kSigma * std::sqrt(grid[i] - previous) * gaussian.next();
                state[i] = x;
                previous = grid[i];
            }
            for (std::size_t k = 0; k < trades.size(); ++k)
            {
                const xva::ProgramTrade &trade = program.trades[k];
                const bool exercised = xva::program_exercised(view, trade, state.data());
                if (trade.expiry >= 0 && exercised)
                    ++exercised_paths;
                for (int i = 0; i < n; ++i)
                {
                    const std::size_t date = static_cast<std::size_t>(i);
                    const Real value = trades[k]->value(date, state.data());
                    const Real flow = trades[k]->cashflow(date, state.data());
                    // The same sums in the same order: the last bits at most.
                    EXPECT_NEAR(xva::program_value(view, trade, i, state.data(), exercised), value,
                                1e-12 * (1.0 + std::abs(value)))
                        << "trade " << k << ", date " << i;
                    EXPECT_NEAR(xva::program_cashflow(view, trade, i, state.data(), exercised), flow,
                                1e-12 * (1.0 + std::abs(flow)))
                        << "trade " << k << ", date " << i;
                    ++compared;
                }
            }
        }
        EXPECT_GT(compared, 10000u);
        // Both branches of the gate were taken.
        EXPECT_GT(exercised_paths, 20u);
        EXPECT_LT(exercised_paths, 108u);
    }

    // #281 step 5: the fitted rule and the swaps it exercises into, as the
    // Bermudan itself evaluates them, settled either way.
    TEST(ExposureProgram, ABermudanOnNodesOrFittedGivesItsOwnValuesAndCashFlows)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        std::vector<std::unique_ptr<FutureValue>> trades;
        // The physical one on nodes, the cash-settled one by regression.
        // A swap on each side: the entered swaps do not take the place of a
        // trade of the netting set.
        for (int copy = 0; copy < 2; ++copy)
        {
            BermudanSwaption physical{swap(m, 1.0, 5.0, true), {1.0, 2.0, 3.0}};
            BermudanSwaption cash{swap(m, 1.0, 6.0, false, 0.002), {1.0, 3.0, 4.0}};
            cash.cash_settled = true;
            const auto add = [&](const auto &instrument)
            {
                if (copy == 0)
                    engine.add(instrument);
                else
                    trades.push_back(make_hull_white_future_value(instrument, m));
            };
            add(swap(m, 0.0, 4.0, true));
            add(physical);
            if (copy == 0)
                engine.add(cash);
            else
                trades.push_back(make_future_value(cash, m, AmcSettings{}));
            add(swap(m, 0.0, 7.0, false));
        }
        ExposureSimulationSettings s;
        s.pilot_paths = 20000;
        const PilotPaths pilot = engine.simulate_pilot(s);
        xva::ExposureProgram program;
        for (const auto &trade : trades)
        {
            trade->bind(pilot.times);
            EXPECT_TRUE(trade->has_program());
            if (!trade->closed_form())
            {
                EXPECT_FALSE(trade->compile(program)); // not before the fit
                if (trade->needs_pilot())
                    trade->fit(pilot);
                else
                    trade->tabulate({std::vector<Real>(pilot.dates(), -0.15), std::vector<Real>(pilot.dates(), 0.15)});
            }
            ASSERT_TRUE(trade->compile(program));
        }
        ASSERT_EQ(program.trades.size(), trades.size());
        ASSERT_EQ(program.today.size(), trades.size());
        ASSERT_EQ(program.entered.size(), 6u);
        const xva::ProgramView view = program.view();
        const std::size_t n = pilot.dates();
        std::vector<Real> values(n), flows(n);
        std::vector<std::size_t> outcomes(4, 0);
        for (std::size_t p = 0; p < 400; ++p)
        {
            const Real *state = pilot.state_row(p);
            for (std::size_t k = 0; k < trades.size(); ++k)
            {
                const xva::ProgramTrade &trade = program.trades[k];
                const auto workspace = trades[k]->make_workspace();
                trades[k]->evaluate_path(state, n, values.data(), flows.data(), workspace.get());
                const int exercised = xva::program_exercised(view, trade, state);
                if (k == 1)
                    ++outcomes[static_cast<std::size_t>(exercised)];
                for (std::size_t i = 0; i < n; ++i)
                {
                    const int date = static_cast<int>(i);
                    EXPECT_NEAR(xva::program_value(view, trade, date, state, exercised), values[i],
                                1e-12 * (1.0 + std::abs(values[i])))
                        << "trade " << k << ", date " << i;
                    EXPECT_NEAR(xva::program_cashflow(view, trade, date, state, exercised), flows[i],
                                1e-12 * (1.0 + std::abs(flows[i])))
                        << "trade " << k << ", date " << i;
                }
            }
        }
        // Every outcome happened: never exercised, and on each date.
        for (const std::size_t count : outcomes)
            EXPECT_GT(count, 5u);
    }

    // #281 step 4 (lot G5): the SIMM a kernel reads off the program is the one
    // of the trades' own sensitivities(), options before and after their
    // expiry included.
    TEST(ExposureProgram, TheSimmOfTheProgramIsThatOfTheTradesSensitivities)
    {
        const HullWhiteCurveModel m = model();
        std::vector<std::unique_ptr<FutureValue>> trades;
        trades.push_back(make_future_value(swap(m, 0.0, 10.0, true), m));
        trades.push_back(make_future_value(swap(m, 1.0, 6.0, false, 0.004, 0.001), m));
        trades.push_back(make_future_value(Swaption{swap(m, 2.0, 5.0, true, 0.002), 2.0}, m));
        trades.push_back(make_future_value(Swaption{swap(m, 3.0, 4.0, false, -0.001), 3.0}, m));
        trades.push_back(make_cash_flow_future_value(0.4, 2.5e5, m));
        const std::vector<Real> quantity{1.0, 2.0, 1.0, -1.5, 1.0};
        std::vector<Time> events;
        for (const auto &trade : trades)
            for (const Time t : trade->event_times())
                events.push_back(t);
        const std::vector<Time> grid = exposure_grid(10.0, events);
        xva::ExposureProgram program;
        for (std::size_t k = 0; k < trades.size(); ++k)
        {
            trades[k]->bind(grid);
            ASSERT_TRUE(trades[k]->compile(program));
            program.trades.back().quantity = quantity[k];
        }
        const xva::ProgramView view = program.view();
        const xva::SimmMaturities maturities(program, grid);
        const simm::MarginTable table = simm::margin_table();

        std::vector<Real> state(grid.size()), want, got;
        for (std::uint64_t p = 0; p < 64; ++p)
        {
            PhiloxGaussianSource gaussian(7, p);
            Real x = 0.0;
            Time previous = 0.0;
            for (std::size_t i = 0; i < grid.size(); ++i)
            {
                x += kSigma * std::sqrt(grid[i] - previous) * gaussian.next();
                state[i] = x;
                previous = grid[i];
            }
            for (std::size_t i = 0; i < grid.size(); ++i)
            {
                simm::Sensitivities s;
                for (std::size_t k = 0; k < trades.size(); ++k)
                {
                    std::vector<BondExposure> bonds;
                    std::vector<VolExposure> vols;
                    ASSERT_TRUE(trades[k]->sensitivities(i, state.data(), bonds, vols));
                    for (const BondExposure &b : bonds)
                        if (b.maturity > grid[i])
                            s.add_delta(b.maturity - grid[i],
                                        -(b.maturity - grid[i]) * quantity[k] * b.amount * 1e-4);
                    for (const VolExposure &v : vols)
                        s.add_vega(v.expiry - grid[i], quantity[k] * v.vega_times_vol);
                }
                const simm::TwoSidedMargin sides = simm::two_sided_interest_rate_margin(s, table);
                want.push_back(sides.received.total());
                want.push_back(sides.posted.total());
                const xva::SimmTotals both = xva::program_simm(
                    view, maturities.view(), table, static_cast<int>(i), state.data(),
                    [&](int k)
                    { return xva::program_exercised(view, view.trades[k], state.data()); });
                got.push_back(both.received);
                got.push_back(both.posted);
            }
        }
        const Real largest = *std::max_element(want.begin(), want.end());
        EXPECT_GT(largest, 1e5);
        // A risk's tolerance (tests/support/cpu_gpu_tolerance.hpp): the
        // volatility implied by an option's time value amplifies the rounding
        // of its price. The worst here is about 1e-12.
        for (std::size_t j = 0; j < want.size(); ++j)
            ASSERT_NEAR(got[j], want[j], 1e-10 * largest) << j;
    }

    // The regressions are fitted once for the same pilot, and again when the
    // seed, the grid or the trades change: the figures are those of an engine
    // of its own every time.
    TEST(ExposureProgram, AnEngineUsedAgainGivesTheFiguresOfAFreshOne)
    {
        const HullWhiteCurveModel m = model();
        const auto fill = [&](HullWhiteExposureEngine &engine)
        {
            const BermudanSwaption b{swap(m, 1.0, 5.0, true), {1.0, 2.0, 3.0}};
            engine.add(b);
            engine.add(make_future_value(b, m, AmcSettings{}));
            engine.add(swap(m, 0.0, 4.0, false));
        };
        HullWhiteExposureEngine reused(m);
        fill(reused);
        ExposureSimulationSettings first;
        first.paths = 200;
        first.pilot_paths = 4000;
        ExposureSimulationSettings seed = first, grid = first, historical = first, pilot = first;
        seed.seed = 7;
        grid.grid.margin_period_of_risk = 0.04;
        historical.historical = HistoricalRateDynamics{0.25, 0.03, 0.012};
        pilot.pilot_paths = 5000;
        for (const ExposureSimulationSettings &s : {first, first, seed, grid, historical, first, pilot, first})
        {
            HullWhiteExposureEngine fresh(m);
            fill(fresh);
            const ExposurePaths want = fresh.simulate(s), got = reused.simulate(s);
            EXPECT_EQ(got.trade_values, want.trade_values);
            EXPECT_EQ(got.pilot_paths, want.pilot_paths);
            EXPECT_EQ(reused.pilot_dispersion(), fresh.pilot_dispersion());
        }
        HullWhiteExposureEngine fresh(m);
        fill(fresh);
        fresh.add(swap(m, 0.0, 9.0, true));
        reused.add(swap(m, 0.0, 9.0, true));
        EXPECT_EQ(reused.simulate(first).trade_values, fresh.simulate(first).trade_values);
    }

    TEST(ExposureProgram, ATradeNotFittedHasNoProgram)
    {
        const HullWhiteCurveModel m = model();
        const auto bermudan =
            make_hull_white_future_value(BermudanSwaption{swap(m, 1.0, 5.0, true), {1.0, 2.0, 3.0}}, m);
        xva::ExposureProgram program;
        EXPECT_FALSE(bermudan->compile(program));
        EXPECT_TRUE(program.trades.empty());
        EXPECT_TRUE(program.date_records.empty());
    }

    TEST(ExposureProgram, TheCollateralPlanIsTheOneOfTheCube)
    {
        Csa csa;
        csa.threshold_counterparty = 2e5;
        csa.minimum_transfer_amount = 5e4;
        csa.margin_period_of_risk = 0.04;
        const std::vector<Time> times{0.02, 0.04, 0.06, 0.08, 0.10};
        const CollateralPlan plan = collateral_plan(times, csa, 3.5e5);
        // 0.02 and 0.04 look back to today; 0.06 to 0.02, 0.08 to 0.04, 0.10 to 0.06.
        EXPECT_EQ(plan.lagged, (std::vector<int>{CollateralPlan::kToday, CollateralPlan::kToday, 0, 1, 2}));
        EXPECT_EQ(plan.reporting, (std::vector<int>{0, 1, 2, 3, 4}));
        EXPECT_EQ(plan.is_call_date, (std::vector<unsigned char>{1, 1, 1, 0, 0}));
        // Today's call: 350 000 - 200 000 of threshold, above the MTA.
        EXPECT_DOUBLE_EQ(plan.held_today, 1.5e5);
        // A grid without the lagged dates is refused, as collateralise() does.
        EXPECT_THROW(collateral_plan({0.5, 1.0}, csa, 0.0), InvalidInput);
    }

    TEST(ExposureProgram, ANettingSetWithoutItsCubeIsTheOneReadOffTheCube)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.threshold_bank = 2e5;
        csa.minimum_transfer_amount = 2.5e4;
        csa.rounding = 1e3;
        csa.independent_amount = 1e4;

        const CreditCurve counterparty(0.02), own(0.01);
        NettingSetRequest request;
        request.trades = {0, 2, 3};
        request.csa = csa;
        request.collateral.cashflows = MarginPeriodCashflows::Withheld;
        request.weights = [&](const std::vector<Time> &times, std::vector<Real> &on_positive,
                              std::vector<Real> &on_negative)
        {
            on_positive = first_to_default_weights(times, counterparty, own);
            on_negative = first_to_default_weights(times, own, counterparty);
            for (Real &w : on_positive)
                w *= -0.6;
            for (Real &w : on_negative)
                w *= -0.6;
        };
        const NettingSetExposure direct = engine.simulate_netting_set(settings(2000), request);
        EXPECT_EQ(direct.device, "cpu");
        EXPECT_EQ(direct.gpus, 0);

        ExposureSimulationSettings s = settings(2000);
        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
        const ExposurePaths cube = engine.simulate(s);
        const ExposurePaths netted = collateralise(cube, csa, request.trades, request.collateral);
        const ExposureStatistics expected = exposure_statistics(netted);
        ASSERT_EQ(direct.statistics.times, expected.times);
        EXPECT_EQ(direct.statistics.discounted_ee, expected.discounted_ee);
        EXPECT_EQ(direct.statistics.discounted_ene, expected.discounted_ene);
        EXPECT_EQ(direct.statistics.pfe, expected.pfe);
        EXPECT_DOUBLE_EQ(direct.statistics.value_today, expected.value_today);
        EXPECT_EQ(direct.statistics.trades, request.trades);

        // The mean of the per-path sums is the integral of the profiles: the
        // CVA and the DVA of risk/xva.hpp.
        Real cva = 0.0, dva = 0.0;
        const std::vector<Real> pd_c = first_to_default_weights(expected.times, counterparty, own);
        const std::vector<Real> pd_i = first_to_default_weights(expected.times, own, counterparty);
        for (std::size_t r = 0; r < expected.times.size(); ++r)
        {
            cva -= 0.6 * pd_c[r] * expected.discounted_ee[r];
            dva -= 0.6 * pd_i[r] * expected.discounted_ene[r];
        }
        EXPECT_LT(cva, 0.0);
        EXPECT_GT(dva, 0.0);
        EXPECT_NEAR(direct.weighted_positive.value, cva, 1e-9 * std::abs(cva));
        EXPECT_NEAR(direct.weighted_negative.value, dva, 1e-9 * std::abs(dva));
        EXPECT_GT(direct.weighted_positive.error, 0.0);
        EXPECT_LT(direct.weighted_positive.error, 0.2 * std::abs(cva));
    }

    TEST(ExposureProgram, WithoutACsaTheNettingSetIsThePlainSum)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        const NettingSetExposure direct = engine.simulate_netting_set(settings(1000), {});
        const ExposureStatistics expected = exposure_statistics(engine.simulate(settings(1000)));
        ASSERT_EQ(direct.statistics.times, expected.times);
        for (std::size_t i = 0; i < expected.times.size(); ++i)
        {
            EXPECT_NEAR(direct.statistics.discounted_ee[i], expected.discounted_ee[i],
                        1e-9 * (1.0 + expected.discounted_ee[i]));
            EXPECT_NEAR(direct.statistics.pfe[i], expected.pfe[i], 1e-9 * (1.0 + expected.pfe[i]));
        }
        EXPECT_NEAR(direct.statistics.eepe, expected.eepe, 1e-9 * expected.eepe);
    }

    // Lot G1 (blueprint/wp/23-xva.md §20): the trades' stand-alone,
    // incremental and marginal CVA of the netting set are xva_report()'s on
    // the same paths -- the reference the device's reduction is held to.
    TEST(ExposureProgram, TheTradesContributionsAreThoseOfTheReport)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.threshold_bank = 2e5;
        csa.minimum_transfer_amount = 2.5e4;
        csa.rounding = 1e3;
        csa.independent_amount = 1e4;
        const CreditCurve counterparty(0.02), own(0.01);
        const std::size_t paths = 3000;

        for (const bool collateralised : {false, true})
        {
            NettingSetRequest request;
            request.trades = {0, 2, 3, 1};
            if (collateralised)
            {
                request.csa = csa;
                request.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
            }
            request.weights = [&](const std::vector<Time> &times, std::vector<Real> &on_positive,
                                  std::vector<Real> &on_negative)
            {
                on_positive = first_to_default_weights(times, counterparty, own);
                on_negative = first_to_default_weights(times, own, counterparty);
                for (Real &w : on_positive)
                    w *= -0.6;
                for (Real &w : on_negative)
                    w *= -0.6;
            };
            request.contributions = true;
            const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);
            ASSERT_EQ(direct.contributions.size(), request.trades.size());

            ExposureSimulationSettings s = settings(paths);
            if (collateralised)
                s.grid.margin_period_of_risk = csa.margin_period_of_risk;
            const ExposurePaths cube = engine.simulate(s);
            XvaInputs in;
            in.trades = request.trades;
            if (collateralised)
            {
                in.csa = csa;
                in.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
            }
            in.counterparty = counterparty;
            in.own = own;
            const XvaReport report = xva_report(cube, in);
            EXPECT_NEAR(direct.weighted_positive.value, report.cva.value, 1e-9 * std::abs(report.cva.value));

            Real marginal_sum = 0.0;
            for (std::size_t j = 0; j < request.trades.size(); ++j)
            {
                const TradeContribution &got = direct.contributions[j], &want = report.contributions[j];
                const Real scale = std::abs(report.cva.value);
                EXPECT_EQ(got.trade, want.trade);
                EXPECT_NEAR(got.standalone_cva, want.standalone_cva, 1e-9 * scale) << "trade " << j;
                EXPECT_NEAR(got.incremental_cva, want.incremental_cva, 1e-9 * scale) << "trade " << j;
                EXPECT_GT(got.standalone_cva_error, 0.0);
                EXPECT_GE(got.incremental_cva_error, 0.0);
                // The report's errors (item P1 of blueprint/wp/23-xva.md §20)
                // are the same per-path sums: equal to rounding.
                EXPECT_NEAR(got.standalone_cva_error, want.standalone_cva_error,
                            1e-9 * got.standalone_cva_error)
                    << "trade " << j;
                EXPECT_NEAR(got.incremental_cva_error, want.incremental_cva_error,
                            1e-9 * got.incremental_cva_error + 1e-12 * scale)
                    << "trade " << j;
                if (collateralised)
                {
                    EXPECT_TRUE(std::isnan(got.marginal_cva));
                    EXPECT_TRUE(std::isnan(want.marginal_cva));
                    EXPECT_TRUE(std::isnan(want.marginal_cva_error));
                }
                else
                {
                    EXPECT_NEAR(got.marginal_cva, want.marginal_cva, 1e-9 * scale) << "trade " << j;
                    EXPECT_GT(got.marginal_cva_error, 0.0);
                    EXPECT_NEAR(got.marginal_cva_error, want.marginal_cva_error, 1e-9 * got.marginal_cva_error)
                        << "trade " << j;
                    marginal_sum += got.marginal_cva;
                }
            }
            // Euler: the shares add up to the netting set's CVA.
            if (!collateralised)
            {
                EXPECT_NEAR(marginal_sum, direct.weighted_positive.value,
                            1e-12 * std::abs(direct.weighted_positive.value));
            }
        }
    }

    // #903: a netting set without its only trade is empty, but its CSA still
    // stands. What the bank posted as an independent amount is an exposure of
    // its own, -LGD Σ_i E[D(t_i)] |IA| PD_i, that the trade did not bring:
    // the report and the reduction both take it off the incremental CVA, with
    // the hazard's market survival under wrong-way risk (nothing moves it).
    // It is also the limit of a set whose other trade vanishes.
    TEST(ExposureProgram, TheOnlyTradeOfASetDoesNotBearTheIndependentAmountTheBankPosted)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        engine.add(swap(m, 0.0, 10.0, true), 1e-9);
        const CreditCurve counterparty(0.02), own(0.01);
        const Real lgd = 0.6;
        const std::size_t paths = 2000, trade = 0, vanishing = 4;

        for (const Real amount : {-5e4, 5e4})
            for (const Real b : {0.0, 2e-6})
                for (const bool margined : {false, true})
                {
                    SCOPED_TRACE(std::to_string(amount) + ", b = " + std::to_string(b) +
                                 (margined ? ", initial margin" : ""));
                    Csa csa;
                    csa.threshold_counterparty = 1e5;
                    csa.threshold_bank = 2e5;
                    csa.minimum_transfer_amount = 2.5e4;
                    csa.independent_amount = amount;
                    ExposureSimulationSettings s = settings(paths);
                    s.grid.margin_period_of_risk = csa.margin_period_of_risk;
                    const ExposurePaths cube = engine.simulate(s);
                    XvaInputs in;
                    in.trades = {trade};
                    in.csa = csa;
                    in.counterparty = counterparty;
                    in.own = own;
                    in.lgd_counterparty = lgd;
                    in.lgd_own = lgd;
                    in.wrong_way_b = b;
                    if (margined)
                        in.initial_margin = DimSettings{};
                    const XvaReport report = xva_report(cube, in);
                    const TradeContribution &alone = report.contributions[0];

                    // The empty set's CVA, in closed form on the paths' discount.
                    const std::vector<Real> pd = first_to_default_weights(report.exposure.times, counterparty, own);
                    const std::vector<std::size_t> dates =
                        collateral_reporting_dates(cube, csa.margin_period_of_risk);
                    ASSERT_EQ(dates.size(), pd.size());
                    Real empty = 0.0;
                    for (std::size_t r = 0; r < pd.size(); ++r)
                    {
                        Real discount = 0.0;
                        for (std::size_t p = 0; p < paths; ++p)
                            discount += cube.discount_weight[p * cube.dates() + dates[r]];
                        empty -= lgd * pd[r] * std::max(-amount, 0.0) * discount / static_cast<Real>(paths);
                    }
                    EXPECT_EQ(empty < 0.0, amount < 0.0);
                    const Real scale = std::abs(report.cva.value);
                    EXPECT_NEAR(alone.standalone_cva, report.cva.value, 1e-9 * scale);
                    EXPECT_NEAR(alone.incremental_cva, report.cva.value - empty, 1e-9 * scale);
                    EXPECT_GT(alone.incremental_cva_error, 0.0);

                    XvaInputs with_nothing = in;
                    with_nothing.trades = {trade, vanishing};
                    const TradeContribution limit = xva_report(cube, with_nothing).contributions[0];
                    EXPECT_NEAR(alone.incremental_cva, limit.incremental_cva, 1e-6 * scale);
                    EXPECT_NEAR(alone.incremental_cva_error, limit.incremental_cva_error, 1e-6 * scale);

                    if (margined)
                        continue;
                    NettingSetRequest request;
                    request.trades = {trade};
                    request.csa = csa;
                    request.contributions = true;
                    request.weights = [&](const std::vector<Time> &times, std::vector<Real> &on_positive,
                                          std::vector<Real> &on_negative)
                    {
                        on_positive = first_to_default_weights(times, counterparty, own);
                        on_negative = first_to_default_weights(times, own, counterparty);
                        for (Real &w : on_positive)
                            w *= -lgd;
                        for (Real &w : on_negative)
                            w *= -lgd;
                    };
                    if (b != 0.0)
                        request.wrong_way = wrong_way(b, counterparty, own, lgd);
                    const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);
                    ASSERT_EQ(direct.contributions.size(), 1u);
                    EXPECT_NEAR(direct.contributions[0].incremental_cva, alone.incremental_cva, 1e-9 * scale);
                    EXPECT_NEAR(direct.contributions[0].incremental_cva_error, alone.incremental_cva_error,
                                1e-9 * scale);
                }
    }

    // #281 step 3 (blueprint/wp/23-xva.md §20): the running costs read off
    // the netting set's paths are xva_report()'s FCA, FBA, FVA and ColVA,
    // with their errors -- the reference the device's sums are held to.
    TEST(ExposureProgram, TheRunningCostsAreThoseOfTheReport)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.threshold_bank = 2e5;
        csa.minimum_transfer_amount = 2.5e4;
        csa.rounding = 1e3;
        csa.independent_amount = 1e4;
        const CreditCurve counterparty(0.02), own(0.01);
        const Real borrowing = 0.012, lending = 0.007, collateral_spread = 0.003;
        const std::size_t paths = 3000;

        for (const bool collateralised : {false, true})
        {
            NettingSetRequest request;
            request.trades = {0, 2, 3, 1};
            if (collateralised)
            {
                request.csa = csa;
                request.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
            }
            request.running_weights = [&](const std::vector<Time> &times, std::vector<Real> &funding_positive,
                                          std::vector<Real> &funding_negative, std::vector<Real> &on_collateral)
            {
                funding_positive = running_cost_weights(times, counterparty, own, borrowing);
                funding_negative = running_cost_weights(times, counterparty, own, lending);
                on_collateral = running_cost_weights(times, counterparty, own, collateral_spread);
            };
            const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);

            ExposureSimulationSettings s = settings(paths);
            if (collateralised)
                s.grid.margin_period_of_risk = csa.margin_period_of_risk;
            const ExposurePaths cube = engine.simulate(s);
            XvaInputs in;
            in.trades = request.trades;
            if (collateralised)
            {
                in.csa = csa;
                in.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
            }
            in.counterparty = counterparty;
            in.own = own;
            in.borrowing_spread = borrowing;
            in.lending_spread = lending;
            in.collateral_spread = collateral_spread;
            const XvaReport report = xva_report(cube, in);

            const auto near = [](const Real got, const Real want, const char *what)
            { EXPECT_NEAR(got, want, 1e-9 * (1.0 + std::abs(want))) << what; };
            near(direct.funding_positive.value, report.fca, "FCA");
            near(direct.funding_negative.value, report.fba, "FBA");
            near(direct.funding.value, report.fca + report.fba, "FVA");
            near(direct.funding_positive.error, report.fca_error, "error of FCA");
            near(direct.funding_negative.error, report.fba_error, "error of FBA");
            near(direct.funding.error, report.fva_error, "error of FVA");
            near(direct.weighted_collateral.value, report.colva, "ColVA");
            near(direct.weighted_collateral.error, report.colva_error, "error of ColVA");
            EXPECT_LT(direct.funding_positive.value, 0.0);
            EXPECT_GT(direct.funding_negative.value, 0.0);
            // Cost and benefit come from opposite scenarios: the pair's
            // error is below the two added.
            EXPECT_LT(direct.funding.error, direct.funding_positive.error + direct.funding_negative.error);
            if (collateralised)
            {
                EXPECT_NE(direct.weighted_collateral.value, 0.0);
                EXPECT_GT(direct.weighted_collateral.error, 0.0);

                // Segregated initial margin funds nothing: it moves neither
                // the funding nor the collateral sums.
                NettingSetRequest margined = request;
                margined.collateral.initial_margin_received.assign(direct.statistics.times.size(), 3e5);
                margined.collateral.initial_margin_posted.assign(direct.statistics.times.size(), 2e5);
                const NettingSetExposure with_margin = engine.simulate_netting_set(settings(paths), margined);
                EXPECT_EQ(with_margin.funding.value, direct.funding.value);
                EXPECT_EQ(with_margin.funding.error, direct.funding.error);
                EXPECT_EQ(with_margin.weighted_collateral.value, direct.weighted_collateral.value);
                EXPECT_NE(with_margin.statistics.epe, direct.statistics.epe);
            }
            else
            {
                EXPECT_EQ(direct.weighted_collateral.value, 0.0);
            }
        }
    }

    // #281 step 4 (lot G8): the initial margin of every path, from a model
    // the request carries. Fitted on the cube xva_report() sees, it gives
    // the report's exposure, margin profile and MVA, with its error.
    TEST(ExposureProgram, TheInitialMarginModelGivesTheReportsMarginAndMva)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.threshold_bank = 2e5;
        csa.minimum_transfer_amount = 2.5e4;
        csa.rounding = 1e3;
        const CreditCurve counterparty(0.02), own(0.01);
        const Real margin_spread = 0.009;
        const std::size_t paths = 3000;
        const std::vector<std::size_t> trades = {0, 2, 3, 1};

        ExposureSimulationSettings s = settings(paths);
        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
        s.keep_cashflows = true;
        const ExposurePaths cube = engine.simulate(s);
        DimSettings dim;
        // An amount for each side (#824).
        dim.im_today = 4e5;
        dim.im_today_posted = 3e5;
        const DynamicInitialMargin fitted = DynamicInitialMargin::fit(cube, csa.margin_period_of_risk, trades, dim);

        XvaInputs in;
        in.trades = trades;
        in.csa = csa;
        in.counterparty = counterparty;
        in.own = own;
        in.initial_margin = dim;
        in.initial_margin_spread = margin_spread;
        const XvaReport report = xva_report(cube, in);

        NettingSetRequest request;
        request.trades = trades;
        request.csa = csa;
        request.margin_model = fitted;
        request.margin_weights = [&](const std::vector<Time> &times, std::vector<Real> &on_margin)
        { on_margin = running_cost_weights(times, counterparty, own, margin_spread); };
        const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);

        const ExposureStatistics &got = direct.statistics, &want = report.exposure;
        ASSERT_EQ(got.times, want.times);
        for (std::size_t r = 0; r < want.times.size(); ++r)
        {
            EXPECT_NEAR(got.discounted_ee[r], want.discounted_ee[r], 1e-9 * (1.0 + want.discounted_ee[r])) << r;
            EXPECT_NEAR(got.discounted_ene[r], want.discounted_ene[r], 1e-9 * (1.0 - want.discounted_ene[r])) << r;
            EXPECT_NEAR(direct.expected_initial_margin[r], report.expected_initial_margin[r],
                        1e-9 * report.expected_initial_margin[r])
                << r;
            EXPECT_NEAR(direct.expected_initial_margin_posted[r], report.expected_initial_margin_posted[r],
                        1e-9 * report.expected_initial_margin_posted[r])
                << r;
            EXPECT_GT(direct.discounted_expected_initial_margin_error[r], 0.0) << r;
        }
        EXPECT_NEAR(direct.initial_margin_posted_today, 3e5, 1e-9 * 3e5);
        EXPECT_NEAR(report.initial_margin_posted_today, 3e5, 1e-9 * 3e5);
        EXPECT_NEAR(direct.initial_margin_today, report.initial_margin_today, 1e-9 * report.initial_margin_today);
        EXPECT_NEAR(direct.weighted_margin.value, report.mva, 1e-9 * std::abs(report.mva));

        // The errors (#154 P1). The engine takes the model as fitted on a
        // pilot apart from its paths (fit_initial_margin): the fit's variance
        // adds to the dispersion over the run's paths. Here the model was
        // fitted on these very paths, so the engine's reading is the
        // independent one, computed below from the model; the report knows
        // its model was fitted on its cube and links both noises path by
        // path.
        // The profile is that of the margin received, the MVA's sum that of
        // the margin posted.
        const InitialMargin on_cube = fitted.margin(cube), posted = fitted.posted().margin(cube);
        const std::size_t dates = on_cube.times.size(), grid_dates = cube.dates();
        const std::vector<Real> weights = running_cost_weights(on_cube.times, counterparty, own, margin_spread);
        const std::vector<Real> fit_by_date = fitted.fit_variance_by_date();
        std::vector<std::size_t> grid(dates);
        for (std::size_t r = 0; r < dates; ++r)
            grid[r] = static_cast<std::size_t>(
                std::lower_bound(cube.times.begin(), cube.times.end(), on_cube.times[r] - 1e-12) - cube.times.begin());
        Real sum = 0.0, sum2 = 0.0;
        std::vector<Real> by_date(dates, 0.0), by_date2(dates, 0.0);
        for (std::size_t p = 0; p < cube.paths; ++p)
        {
            Real x = 0.0;
            for (std::size_t r = 0; r < dates; ++r)
            {
                const Real d = cube.discount_weight[p * grid_dates + grid[r]] * on_cube.margin[p * dates + r];
                by_date[r] += d;
                by_date2[r] += d * d;
                x += weights[r] * (cube.discount_weight[p * grid_dates + grid[r]] * posted.margin[p * dates + r]);
            }
            sum += x;
            sum2 += x * x;
        }
        const Real count = static_cast<Real>(cube.paths);
        const auto variance_of_mean = [count](Real total, Real squares)
        { return (squares / count - (total / count) * (total / count)) / (count - 1.0); };
        for (std::size_t r = 0; r < dates; ++r)
        {
            const Real want_error = std::sqrt(variance_of_mean(by_date[r], by_date2[r]) + fit_by_date[r]);
            EXPECT_NEAR(direct.discounted_expected_initial_margin_error[r], want_error, 1e-6 * want_error) << r;
        }
        const Real want_sum = std::sqrt(variance_of_mean(sum, sum2) + fitted.posted().fit_variance(weights));
        EXPECT_NEAR(direct.weighted_margin.error, want_sum, 1e-6 * want_sum);
        // The fit's noise is no small part: the conditional error alone is
        // well below (the profile's dates move together with the fit).
        EXPECT_GT(direct.weighted_margin.error, 1.5 * std::sqrt(variance_of_mean(sum, sum2)));
        // Both noises in one, path by path, on the report's side.
        EXPECT_GT(report.mva_error, 1.5 * std::sqrt(variance_of_mean(sum, sum2)));
        EXPECT_LT(direct.weighted_margin.value, 0.0);

        // Margin both ways takes exposure off both sides.
        NettingSetRequest bare = request;
        bare.margin_model.reset();
        const NettingSetExposure without = engine.simulate_netting_set(settings(paths), bare);
        EXPECT_LT(direct.statistics.epe, without.statistics.epe);
        EXPECT_EQ(without.weighted_margin.value, 0.0);

        // A model needs a CSA, the trades it was fitted on, and no profile
        // beside it.
        NettingSetRequest no_csa = request;
        no_csa.csa.reset();
        EXPECT_THROW(engine.simulate_netting_set(settings(100), no_csa), InvalidInput);
        NettingSetRequest other_trades = request;
        other_trades.trades = {0, 1, 2, 3};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), other_trades), InvalidInput);
        NettingSetRequest both = request;
        both.collateral.initial_margin_received = {1.0};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), both), InvalidInput);

        // The pilot fit: a model on the run's grid and trades, from paths
        // the run does not draw.
        const DynamicInitialMargin pilot = engine.fit_initial_margin(settings(paths), csa, trades, dim, 2000);
        EXPECT_EQ(pilot.trades(), trades);
        EXPECT_EQ(pilot.grid(), cube.times);
        EXPECT_NEAR(pilot.today(), 4e5, 1e-6);
        NettingSetRequest piloted = request;
        piloted.margin_model = pilot;
        const NettingSetExposure from_pilot = engine.simulate_netting_set(settings(paths), piloted);
        // Another fit of the same model: close, not equal.
        EXPECT_NE(from_pilot.weighted_margin.value, direct.weighted_margin.value);
        EXPECT_NEAR(from_pilot.weighted_margin.value, direct.weighted_margin.value,
                    0.1 * std::abs(direct.weighted_margin.value));
    }

    // #281, end of lot G8 (blueprint/wp/23-xva.md §20): wrong-way risk in the
    // netting set's reduction. The CPU engine solves a(t) with the report's
    // own wrong_way_survival() and sums the paths with the survival of each:
    // xva_report()'s CVA and DVA under wrong-way risk, with their errors,
    // and the trades' stand-alone and incremental CVA, each subset's hazard
    // driven by its own value -- the reference the device is held to. The
    // errors hold the calibration's noise or not, as the report's (#781), and
    // without a CSA each trade has its Euler share.
    TEST(ExposureProgram, TheWrongWayRiskOfTheNettingSetIsThatOfTheReport)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.threshold_bank = 2e5;
        csa.minimum_transfer_amount = 2.5e4;
        csa.rounding = 1e3;
        const CreditCurve counterparty(0.02), own(0.01);
        const Real lgd = 0.6;
        const std::size_t paths = 3000;
        const std::vector<std::size_t> trades = {0, 2, 3, 1};

        for (const bool collateralised : {false, true})
            for (const Real b : {2e-6, -1e-6, 0.0})
                for (const bool noise : {true, false})
                {
                    NettingSetRequest request;
                    request.trades = trades;
                    if (collateralised)
                    {
                        request.csa = csa;
                        request.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
                    }
                    request.weights = [&](const std::vector<Time> &times, std::vector<Real> &on_positive,
                                          std::vector<Real> &on_negative)
                    {
                        on_positive = first_to_default_weights(times, counterparty, own);
                        on_negative = first_to_default_weights(times, own, counterparty);
                        for (Real &w : on_positive)
                            w *= -lgd;
                        for (Real &w : on_negative)
                            w *= -lgd;
                    };
                    request.contributions = true;
                    request.wrong_way = wrong_way(b, counterparty, own, lgd);
                    request.wrong_way->hazard_noise_in_errors = noise;
                    const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);

                    ExposureSimulationSettings s = settings(paths);
                    if (collateralised)
                        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
                    const ExposurePaths cube = engine.simulate(s);
                    XvaInputs in;
                    in.trades = trades;
                    if (collateralised)
                    {
                        in.csa = csa;
                        in.collateral.cashflows = MarginPeriodCashflows::OnlyBankPays;
                    }
                    in.counterparty = counterparty;
                    in.own = own;
                    in.lgd_counterparty = lgd;
                    in.lgd_own = lgd;
                    in.wrong_way_b = b;
                    in.hazard_noise_in_errors = noise;
                    const XvaReport report = xva_report(cube, in);
                    const std::string what = (collateralised ? "CSA, b = " : "no CSA, b = ") + std::to_string(b) +
                                             (noise ? ", with the calibration's noise" : ", a(t) known");

                    // The same sums, in another order: equal to rounding.
                    const Real scale = std::abs(report.cva.value);
                    EXPECT_NEAR(direct.wrong_way_positive.value, report.cva.value, 1e-9 * scale) << what;
                    EXPECT_NEAR(direct.wrong_way_negative.value, report.dva.value, 1e-9 * std::abs(report.dva.value))
                        << what;
                    EXPECT_NEAR(direct.wrong_way_positive.error, report.cva.error, 1e-9 * report.cva.error) << what;
                    EXPECT_NEAR(direct.wrong_way_negative.error, report.dva.error, 1e-9 * report.dva.error) << what;
                    EXPECT_NEAR(direct.weighted_positive.value, report.cva_independent.value,
                                1e-9 * std::abs(report.cva_independent.value))
                        << what;
                    // a(t): the report's own solve on the same cube, to the bit.
                    EXPECT_EQ(direct.wrong_way_a, wrong_way_survival(cube, trades, counterparty, b).a) << what;

                    ASSERT_EQ(direct.contributions.size(), trades.size());
                    for (std::size_t j = 0; j < trades.size(); ++j)
                    {
                        const TradeContribution &got = direct.contributions[j], &want = report.contributions[j];
                        EXPECT_NEAR(got.standalone_cva, want.standalone_cva, 1e-9 * scale) << what << ", trade " << j;
                        EXPECT_NEAR(got.incremental_cva, want.incremental_cva, 1e-9 * scale) << what << ", trade " << j;
                        EXPECT_NEAR(got.standalone_cva_error, want.standalone_cva_error,
                                    1e-9 * want.standalone_cva_error)
                            << what << ", trade " << j;
                        EXPECT_NEAR(got.incremental_cva_error, want.incremental_cva_error,
                                    1e-9 * want.incremental_cva_error + 1e-12 * scale)
                            << what << ", trade " << j;
                        // The Euler share without a CSA, none under one.
                        if (collateralised)
                        {
                            EXPECT_TRUE(std::isnan(got.marginal_cva)) << what;
                            continue;
                        }
                        EXPECT_NEAR(got.marginal_cva, want.marginal_cva, 1e-9 * scale) << what << ", trade " << j;
                        EXPECT_NEAR(got.marginal_cva_error, want.marginal_cva_error, 1e-9 * want.marginal_cva_error)
                            << what << ", trade " << j;
                    }
                    if (!collateralised)
                    {
                        // The shares add up to the netting set's CVA.
                        Real shares = 0.0;
                        for (const TradeContribution &c : direct.contributions)
                            shares += c.marginal_cva;
                        EXPECT_NEAR(shares, direct.wrong_way_positive.value, 1e-12 * scale) << what;
                    }

                    if (b == 0.0)
                    {
                        // Independence: the market survival on every path, the
                        // first-to-default sums of the CVA weights.
                        EXPECT_TRUE(direct.wrong_way_a.empty());
                        EXPECT_NEAR(direct.wrong_way_positive.value, direct.weighted_positive.value, 1e-12 * scale);
                        EXPECT_NEAR(direct.wrong_way_negative.value, direct.weighted_negative.value,
                                    1e-12 * std::abs(direct.weighted_negative.value));
                    }
                    else if (!collateralised)
                    {
                        // Default probability moved towards the paths where the
                        // counterparty owes the most (b > 0) or the least.
                        EXPECT_EQ(direct.wrong_way_a.size(), cube.dates());
                        if (b > 0.0)
                            EXPECT_LT(direct.wrong_way_positive.value, direct.weighted_positive.value) << what;
                        else
                            EXPECT_GT(direct.wrong_way_positive.value, direct.weighted_positive.value) << what;
                    }
                }
    }

    // Under a dynamic initial margin the wrong-way sums read the exposure
    // net of it, as the report's CVA does; and what the report refuses, the
    // engine refuses before simulating.
    TEST(ExposureProgram, TheWrongWaySumsUnderInitialMarginAreTheReports)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        Csa csa;
        csa.threshold_counterparty = 1e5;
        csa.minimum_transfer_amount = 2.5e4;
        const CreditCurve counterparty(0.02), own(0.01);
        const std::size_t paths = 2000;
        const std::vector<std::size_t> trades = {0, 2, 3, 1};
        const Real b = 2e-6;

        ExposureSimulationSettings s = settings(paths);
        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
        const ExposurePaths cube = engine.simulate(s);
        DimSettings dim;
        dim.im_today = 4e5;
        XvaInputs in;
        in.trades = trades;
        in.csa = csa;
        in.counterparty = counterparty;
        in.own = own;
        in.initial_margin = dim;
        in.wrong_way_b = b;
        const XvaReport report = xva_report(cube, in);

        NettingSetRequest request;
        request.trades = trades;
        request.csa = csa;
        request.margin_model = DynamicInitialMargin::fit(cube, csa.margin_period_of_risk, trades, dim);
        request.wrong_way = wrong_way(b, counterparty, own, 0.6);
        const NettingSetExposure direct = engine.simulate_netting_set(settings(paths), request);
        EXPECT_NEAR(direct.wrong_way_positive.value, report.cva.value, 1e-9 * std::abs(report.cva.value));
        EXPECT_NEAR(direct.wrong_way_negative.value, report.dva.value, 1e-9 * std::abs(report.dva.value));
        EXPECT_NEAR(direct.wrong_way_positive.error, report.cva.error, 1e-9 * report.cva.error);

        NettingSetRequest historical = request;
        historical.margin_model.reset();
        ExposureSimulationSettings real_world = settings(100);
        real_world.historical = HistoricalRateDynamics{0.1, 0.03, 0.01};
        EXPECT_THROW(engine.simulate_netting_set(real_world, historical), InvalidInput);
        NettingSetRequest infinite = historical;
        infinite.wrong_way->b = std::numeric_limits<Real>::infinity();
        EXPECT_THROW(engine.simulate_netting_set(settings(100), infinite), InvalidInput);
        NettingSetRequest no_weights = historical;
        no_weights.wrong_way->weights = nullptr;
        EXPECT_THROW(engine.simulate_netting_set(settings(100), no_weights), InvalidInput);
    }

    TEST(ExposureProgram, WhatTheNettingSetCannotDoWithoutTheCubeIsRefused)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        NettingSetRequest margin_without_csa;
        margin_without_csa.collateral.initial_margin_received = {1.0};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), margin_without_csa), InvalidInput);
        NettingSetRequest pathwise;
        pathwise.csa = Csa{};
        pathwise.collateral.initial_margin_received_paths = {1.0};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), pathwise), InvalidInput);
        NettingSetRequest twice;
        twice.trades = {1, 1};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), twice), InvalidInput);
        NettingSetRequest out_of_range;
        out_of_range.trades = {4};
        EXPECT_THROW(engine.simulate_netting_set(settings(100), out_of_range), InvalidInput);
        // The contributions are read off the weighted sums, and a subset's
        // initial margin is a model of its own.
        NettingSetRequest no_weights;
        no_weights.contributions = true;
        EXPECT_THROW(engine.simulate_netting_set(settings(100), no_weights), InvalidInput);
        // A running-cost weight that is not one per reporting date.
        NettingSetRequest short_running;
        short_running.running_weights = [](const std::vector<Time> &, std::vector<Real> &a, std::vector<Real> &,
                                           std::vector<Real> &)
        { a = {1.0}; };
        EXPECT_THROW(engine.simulate_netting_set(settings(100), short_running), InvalidInput);
        NettingSetRequest margined;
        margined.csa = Csa{};
        margined.collateral.initial_margin_received = {1.0};
        margined.contributions = true;
        margined.weights = [](const std::vector<Time> &t, std::vector<Real> &a, std::vector<Real> &b)
        {
            a.assign(t.size(), 1.0);
            b.assign(t.size(), 1.0);
        };
        EXPECT_THROW(engine.simulate_netting_set(settings(100), margined), InvalidInput);
    }

    TEST(ExposureProgram, WithoutADeviceAutoRunsOnTheCpuAndSaysWhy)
    {
        if (gpu::device_count() > 0)
            GTEST_SKIP() << "this build has a CUDA device: see tests/gpu/testGpuExposure.cpp";
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        fill(engine, m);
        ExposureSimulationSettings s = settings(200);
        const ExposurePaths cpu = engine.simulate(s);
        EXPECT_EQ(cpu.device, "cpu");
        EXPECT_TRUE(cpu.device_note.empty());

        s.device = ComputeDevice::Auto;
        const ExposurePaths automatic = engine.simulate(s);
        EXPECT_EQ(automatic.device, "cpu");
        EXPECT_FALSE(automatic.device_note.empty());
        EXPECT_EQ(automatic.trade_values, cpu.trade_values);
        EXPECT_FALSE(engine.simulate_netting_set(s, {}).device_note.empty());

        s.device = ComputeDevice::Gpu;
        EXPECT_THROW(engine.simulate(s), gpu::GpuUnavailable);
        EXPECT_THROW(engine.simulate_netting_set(s, {}), gpu::GpuUnavailable);
    }

} // namespace quantModeling
