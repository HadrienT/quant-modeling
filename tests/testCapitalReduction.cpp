#include <gtest/gtest.h>

#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include "support/cpu_gpu_tolerance.hpp"
#include "support/xva_book.hpp"
#include "support/xva_report_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

// #281 step 6 (blueprint/wp/23-xva.md §20), the part that needs no GPU: the
// arrays a kernel computes a path's EAD from give projected_capital()'s, and
// the netting set's reduction gives xva_report()'s capital and KVA. The card
// is held to this CPU route in tests/gpu/testGpuExposure.cpp.

namespace quantModeling
{
    namespace
    {
        namespace book = test_support::xva_book;

        Csa csa()
        {
            Csa c;
            c.threshold_counterparty = 1e5;
            c.threshold_bank = 2e5;
            c.minimum_transfer_amount = 2.5e4;
            c.rounding = 1e3;
            c.independent_amount = 1e4;
            return c;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 2026;
            return s;
        }
    } // namespace

    TEST(CapitalReduction, ThePathTableGivesTheEadOfTheAgedTrades)
    {
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        std::vector<sa_ccr::Trade> trades = book::fill(engine, m);
        trades[1].hedging_set = "EUR"; // two hedging sets
        ExposureSimulationSettings s = settings(400);
        s.option_underlying = true;
        const ExposurePaths cube = engine.simulate(s);
        const std::size_t n = cube.dates();
        ExposurePaths netted = cube;
        netted.option_underlying.clear();
        netted.trade_values.resize(1);
        for (std::size_t k = 1; k < cube.trades(); ++k)
            for (std::size_t j = 0; j < netted.trade_values[0].size(); ++j)
                netted.trade_values[0][j] += cube.trade_values[k][j];
        netted.trade_values_today = {cube.trade_values_today[0] + cube.trade_values_today[1] +
                                     cube.trade_values_today[2] + cube.trade_values_today[3]};

        for (const bool margined : {false, true})
        {
            CapitalInputs in = book::capital(trades, ExposureMethod::SaCcr);
            if (margined)
                in.margin = book::agreement(csa());
            std::vector<int> exercise_date;
            const CapitalPathTable table = sa_ccr_path_table(in, cube.times, {-1, -1, 0, 1}, exercise_date);
            ASSERT_EQ(table.dates(), n);
            const CapitalPathView v = view(table);

            CapitalInputs on_paths = in;
            on_paths.option_underlying.resize(4);
            on_paths.option_underlying[2] = OptionUnderlyingPaths{cube.option_underlying[2], true};
            on_paths.option_underlying[3] = OptionUnderlyingPaths{cube.option_underlying[3], true};
            const CapitalProfile want = projected_capital(netted, on_paths);

            for (std::size_t r = 0; r < n; ++r)
            {
                Real sum = 0.0;
                for (std::size_t p = 0; p < cube.paths; ++p)
                    sum += cube.discount_weight[p * n + r] *
                           capital_path_ead(v, static_cast<int>(r), netted.trade_values[0][p * n + r], 0.0,
                                            [&](const CapitalPathOption &o)
                                            {
                                                const std::size_t k = 2 + static_cast<std::size_t>(o.option);
                                                const std::size_t at =
                                                    o.mode == CapitalPathOption::Exercised
                                                        ? static_cast<std::size_t>(exercise_date[k])
                                                        : r;
                                                return cube.option_underlying[k][p * n + at];
                                            });
                const Real ead = sum / static_cast<Real>(cube.paths) / cube.discount[r];
                EXPECT_NEAR(ead, want.expected_ead[r], 1e-12 * (1.0 + want.expected_ead[r])) << "date " << r;
                EXPECT_NEAR((table.default_rate[r] + table.cva_rate[r]) * ead * cube.discount[r],
                            want.discounted_capital[r], 1e-12 * (1.0 + want.discounted_capital[r]));
            }
        }
    }

    TEST(CapitalReduction, TheCapitalAndItsCostAreThoseOfTheReport)
    {
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        const std::vector<sa_ccr::Trade> trades = book::fill(engine, m);
        const CreditCurve counterparty(0.02), own(0.01);
        constexpr Real cost_of_capital = 0.12;

        enum class Case
        {
            Open,
            Csa,
            InitialMargin
        };
        for (const ExposureMethod method : {ExposureMethod::SaCcr, ExposureMethod::InternalModel})
            for (const Case c : {Case::Open, Case::Csa, Case::InitialMargin})
            {
                SCOPED_TRACE(static_cast<int>(c) + 10 * static_cast<int>(method));
                CapitalInputs capital = book::capital(trades, method);
                ExposureSimulationSettings s = settings(3000);
                XvaInputs in;
                in.counterparty = counterparty;
                in.own = own;
                in.cost_of_capital = cost_of_capital;
                NettingSetRequest request;
                if (c != Case::Open)
                {
                    capital.margin = book::agreement(csa());
                    in.csa = request.csa = csa();
                    s.grid.margin_period_of_risk = csa().margin_period_of_risk;
                    s.keep_cashflows = c == Case::InitialMargin;
                }
                s.option_underlying = true;
                const ExposurePaths cube = engine.simulate(s);
                if (c == Case::InitialMargin)
                {
                    in.initial_margin = DimSettings{};
                    request.margin_model = DynamicInitialMargin::fit(cube, csa().margin_period_of_risk, {0, 1, 2, 3});
                }
                in.capital = capital;
                if (method == ExposureMethod::SaCcr)
                {
                    in.capital->option_underlying.resize(4);
                    in.capital->option_underlying[2] = OptionUnderlyingPaths{cube.option_underlying[2], true};
                    in.capital->option_underlying[3] = OptionUnderlyingPaths{cube.option_underlying[3], true};
                }
                const XvaReport report = xva_report(cube, in);

                request.capital = NettingSetCapital{};
                request.capital->inputs = capital;
                request.capital->weights = [&](const std::vector<Time> &times, std::vector<Real> &on_capital)
                { on_capital = running_cost_weights(times, counterparty, own, cost_of_capital); };
                const NettingSetExposure direct = engine.simulate_netting_set(settings(3000), request);

                ASSERT_TRUE(direct.capital.has_value());
                const CapitalProfile &got = *direct.capital, &want = *report.capital;
                ASSERT_EQ(got.times, want.times);
                EXPECT_NEAR(got.ead_today, want.ead_today, 1e-9 * want.ead_today);
                EXPECT_NEAR(got.default_capital_today, want.default_capital_today, 1e-9 * want.default_capital_today);
                EXPECT_NEAR(got.cva_capital_today, want.cva_capital_today, 1e-9 * want.cva_capital_today);
                for (std::size_t r = 0; r < want.times.size(); ++r)
                {
                    EXPECT_NEAR(got.expected_ead[r], want.expected_ead[r], 1e-9 * (1.0 + want.expected_ead[r])) << r;
                    EXPECT_NEAR(got.expected_ead_error[r], want.expected_ead_error[r],
                                1e-9 * (1.0 + want.expected_ead_error[r]))
                        << r;
                    EXPECT_NEAR(got.discounted_capital[r], want.discounted_capital[r],
                                1e-9 * (1.0 + want.discounted_capital[r]))
                        << r;
                }
                EXPECT_LT(report.kva, 0.0); // a cost
                EXPECT_NEAR(direct.weighted_capital.value, report.kva, 1e-9 * std::abs(report.kva));
                EXPECT_NEAR(direct.weighted_capital.error, report.kva_error, 1e-9 * report.kva_error);
            }
    }

    TEST(CapitalReduction, WhatTheReductionCannotDoIsRefused)
    {
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        std::vector<sa_ccr::Trade> trades = book::fill(engine, m);
        NettingSetRequest request;
        request.capital = NettingSetCapital{};
        request.capital->inputs = book::capital(trades, ExposureMethod::SaCcr);
        ExposureSimulationSettings historical = settings(64);
        historical.historical = HistoricalRateDynamics{0.25, 0.03, 0.012};
        EXPECT_THROW(engine.simulate_netting_set(historical, request), InvalidInput);
        NettingSetRequest profiles = request;
        profiles.csa = csa();
        profiles.collateral.initial_margin_received = {1.0};
        EXPECT_THROW(engine.simulate_netting_set(settings(64), profiles), InvalidInput);
        request.capital->inputs.trades.pop_back();
        EXPECT_THROW(engine.simulate_netting_set(settings(64), request), InvalidInput);
    }

    // #281 step 7: every figure of the report, read off the reduction.
    TEST(NettingSetReport, TheReportOfTheReductionIsTheReportOfTheCube)
    {
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        const std::vector<sa_ccr::Trade> trades = book::fill(engine, m);
        for (const book::ReportCase &c : book::report_cases(trades))
        {
            SCOPED_TRACE(c.name);
            ExposureSimulationSettings s = settings(2000);
            // Without a CSA too: the grid of the collateralised report.
            s.grid.margin_period_of_risk = csa().margin_period_of_risk;
            const XvaReport want = book::report_on_cube(engine, s, c.inputs);
            EXPECT_LT(want.kva, 0.0);
            const NettingSetExposure reduced = engine.simulate_netting_set(s, netting_set_request(c.inputs));
            book::expect_same_report(xva_report(reduced, c.inputs), want, 1e-9);
            EXPECT_EQ(reduced.trade_values_today, engine.simulate(s).trade_values_today);
        }
    }

    TEST(NettingSetReport, WhatNeedsTheCubeSaysWhy)
    {
        const HullWhiteCurveModel m = book::model();
        HullWhiteExposureEngine engine(m);
        const std::vector<sa_ccr::Trade> trades = book::fill(engine, m);
        XvaInputs in = book::report_cases(trades)[1].inputs;
        in.initial_margin = DimSettings{};
        EXPECT_NE(reduction_obstacle(in).find("initial margin"), std::string::npos);
        EXPECT_THROW(netting_set_request(in), InvalidInput);
        const ReducedXvaReport margined = reduced_xva_report(engine, settings(64), in);
        EXPECT_FALSE(margined.report.has_value());
        EXPECT_EQ(margined.reason, reduction_obstacle(in));

        // Never the CPU by itself.
        in.initial_margin.reset();
        EXPECT_EQ(reduction_obstacle(in), "");
        const ReducedXvaReport cpu = reduced_xva_report(engine, settings(64), in);
        EXPECT_FALSE(cpu.report.has_value());
        EXPECT_FALSE(cpu.reason.empty());
        NettingSetRequest request = netting_set_request(in);
        request.device_only = true;
        EXPECT_THROW(engine.simulate_netting_set(settings(64), request), gpu::GpuUnavailable);
    }
} // namespace quantModeling
