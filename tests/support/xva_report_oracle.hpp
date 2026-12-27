#pragma once
/**
 * @file xva_report_oracle.hpp
 * @brief The report of the CPU's cube as the oracle of the one read off the
 *        reduction, on the book of xva_book.hpp (#281, step 7).
 */
#include "xva_book.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace quantModeling::test_support::xva_book
{
    /// xva_report() of the netting set on the engine's own cube of these
    /// settings, as bindings/python/bind_xva.cpp asks for it: the oracle of
    /// the report read off the reduction.
    inline XvaReport report_on_cube(HullWhiteExposureEngine &engine, ExposureSimulationSettings s, XvaInputs in)
    {
        s.keep_cashflows =
            in.csa && (in.initial_margin || in.collateral.cashflows != MarginPeriodCashflows::Paid);
        s.simm = in.initial_margin && in.margin_model != XvaInputs::MarginModel::Regression;
        s.option_underlying = in.capital && in.capital->method == ExposureMethod::SaCcr;
        const ExposurePaths cube = engine.simulate(s);
        if (s.option_underlying)
        {
            in.capital->option_underlying.resize(in.capital->trades.size());
            for (std::size_t j = 0; j < in.capital->trades.size(); ++j)
            {
                const std::size_t k = in.trades.empty() ? j : in.trades[j];
                if (in.capital->trades[j].option && !cube.option_underlying[k].empty())
                    in.capital->option_underlying[j] = OptionUnderlyingPaths{cube.option_underlying[k], true};
            }
        }
        return xva_report(cube, in);
    }

    /// Every figure of a report against the oracle's, `rel` relative: to the
    /// figure for a scalar, to the netting set's CVA for a trade's share, to
    /// the largest of its profile for a date's.
    inline void expect_same_report(const XvaReport &got, const XvaReport &want, Real rel)
    {
        const auto scalar = [rel](Real a, Real b, const char *what)
        { EXPECT_NEAR(a, b, rel * std::abs(b)) << what; };
        const auto estimate = [&](const Estimate &a, const Estimate &b, const char *what)
        {
            scalar(a.value, b.value, what);
            scalar(a.error, b.error, what);
        };
        const auto profile = [rel](const std::vector<Real> &a, const std::vector<Real> &b, const char *what)
        {
            ASSERT_EQ(a.size(), b.size()) << what;
            Real scale = 0.0;
            for (const Real v : b)
                scale = std::max(scale, std::abs(v));
            for (std::size_t i = 0; i < b.size(); ++i)
                EXPECT_NEAR(a[i], b[i], rel * scale) << what << ", date " << i;
        };
        const ExposureStatistics &g = got.exposure, &w = want.exposure;
        ASSERT_EQ(g.times, w.times);
        profile(g.ee, w.ee, "EE");
        profile(g.ene, w.ene, "ENE");
        profile(g.efv, w.efv, "EFV");
        profile(g.pfe, w.pfe, "PFE");
        profile(g.pfe_error, w.pfe_error, "error of the PFE");
        profile(g.discounted_ee, w.discounted_ee, "EE*");
        profile(g.discounted_ene, w.discounted_ene, "ENE*");
        profile(g.discounted_ee_error, w.discounted_ee_error, "error of EE*");
        profile(g.discounted_ene_error, w.discounted_ene_error, "error of ENE*");
        EXPECT_EQ(g.pfe_confidence, w.pfe_confidence);
        EXPECT_EQ(g.quantile_levels, w.quantile_levels);
        ASSERT_EQ(g.value_quantiles.size(), w.value_quantiles.size());
        for (std::size_t q = 0; q < w.value_quantiles.size(); ++q)
            profile(g.value_quantiles[q], w.value_quantiles[q], "quantile");
        scalar(g.epe, w.epe, "EPE");
        scalar(g.eepe, w.eepe, "EEPE");
        scalar(g.epe_error, w.epe_error, "error of the EPE");
        scalar(g.eepe_error, w.eepe_error, "error of the EEPE");
        scalar(g.value_today, w.value_today, "value today");

        estimate(got.cva, want.cva, "CVA");
        estimate(got.dva, want.dva, "DVA");
        estimate(got.cva_independent, want.cva_independent, "independent CVA");
        estimate(got.dva_independent, want.dva_independent, "independent DVA");
        scalar(got.cva_unilateral, want.cva_unilateral, "unilateral CVA");
        scalar(got.cva_unilateral_error, want.cva_unilateral_error, "error of the unilateral CVA");
        scalar(got.cva_rule_of_thumb, want.cva_rule_of_thumb, "rule of thumb");
        scalar(got.fca, want.fca, "FCA");
        scalar(got.fba, want.fba, "FBA");
        scalar(got.colva, want.colva, "ColVA");
        scalar(got.mva, want.mva, "MVA");
        scalar(got.kva, want.kva, "KVA");
        scalar(got.fca_error, want.fca_error, "error of the FCA");
        scalar(got.fba_error, want.fba_error, "error of the FBA");
        scalar(got.fva_error, want.fva_error, "error of the FVA");
        scalar(got.colva_error, want.colva_error, "error of the ColVA");
        scalar(got.mva_error, want.mva_error, "error of the MVA");
        scalar(got.kva_error, want.kva_error, "error of the KVA");

        scalar(got.initial_margin_today, want.initial_margin_today, "margin received today");
        scalar(got.initial_margin_posted_today, want.initial_margin_posted_today, "margin posted today");
        profile(got.expected_initial_margin, want.expected_initial_margin, "margin received");
        profile(got.expected_initial_margin_posted, want.expected_initial_margin_posted, "margin posted");
        profile(got.expected_initial_margin_error, want.expected_initial_margin_error, "error of the margin received");
        profile(got.expected_initial_margin_posted_error, want.expected_initial_margin_posted_error,
                "error of the margin posted");

        ASSERT_EQ(got.capital.has_value(), want.capital.has_value());
        if (want.capital)
        {
            const CapitalProfile &a = *got.capital, &b = *want.capital;
            EXPECT_EQ(a.times, b.times);
            scalar(a.ead_today, b.ead_today, "EAD today");
            scalar(a.default_capital_today, b.default_capital_today, "default capital today");
            scalar(a.cva_capital_today, b.cva_capital_today, "CVA capital today");
            profile(a.expected_ead, b.expected_ead, "EAD");
            profile(a.expected_ead_error, b.expected_ead_error, "error of the EAD");
            profile(a.discounted_capital, b.discounted_capital, "capital");
            profile(a.discounted_default_capital, b.discounted_default_capital, "default capital");
            profile(a.discounted_cva_capital, b.discounted_cva_capital, "CVA capital");
        }
        ASSERT_EQ(got.contributions.size(), want.contributions.size());
        const Real cva = std::abs(want.cva.value);
        for (std::size_t j = 0; j < want.contributions.size(); ++j)
        {
            const TradeContribution &a = got.contributions[j], &b = want.contributions[j];
            EXPECT_EQ(a.trade, b.trade);
            const auto share = [&](Real x, Real y, const char *what)
            {
                EXPECT_EQ(std::isnan(x), std::isnan(y)) << what << ", trade " << j;
                if (!std::isnan(y))
                {
                    EXPECT_NEAR(x, y, rel * cva) << what << ", trade " << j;
                }
            };
            share(a.standalone_cva, b.standalone_cva, "stand-alone CVA");
            share(a.incremental_cva, b.incremental_cva, "incremental CVA");
            share(a.marginal_cva, b.marginal_cva, "marginal CVA");
            share(a.standalone_cva_error, b.standalone_cva_error, "error of the stand-alone CVA");
            share(a.incremental_cva_error, b.incremental_cva_error, "error of the incremental CVA");
            share(a.marginal_cva_error, b.marginal_cva_error, "error of the marginal CVA");
        }
    }

    /// The inputs the site sends, by case: without a CSA, under one with
    /// either treatment of the margin period's flows, wrong-way risk or not,
    /// both capital methods, a subset of the trades.
    struct ReportCase
    {
        const char *name;
        XvaInputs inputs;
    };

    inline std::vector<ReportCase> report_cases(const std::vector<sa_ccr::Trade> &trades)
    {
        Csa terms;
        terms.threshold_counterparty = 1e5;
        terms.threshold_bank = 2e5;
        terms.minimum_transfer_amount = 2.5e4;
        terms.rounding = 1e3;
        terms.independent_amount = 1e4;
        XvaInputs open;
        open.counterparty = CreditCurve(0.02);
        open.own = CreditCurve(0.01);
        open.borrowing_spread = 0.012;
        open.lending_spread = 0.007;
        open.quantile_levels = {0.05, 0.5, 0.99};
        open.capital = capital(trades, ExposureMethod::SaCcr);
        open.cost_of_capital = 0.12;
        XvaInputs collateralised = open;
        collateralised.csa = terms;
        collateralised.collateral.cashflows = MarginPeriodCashflows::Withheld;
        collateralised.collateral_spread = 0.003;
        collateralised.capital->margin = agreement(terms);
        XvaInputs paid = collateralised;
        paid.collateral.cashflows = MarginPeriodCashflows::Paid;
        paid.capital->method = ExposureMethod::InternalModel;
        XvaInputs wrong_way = collateralised;
        wrong_way.wrong_way_b = 1e-6;
        XvaInputs open_wrong_way = open;
        open_wrong_way.wrong_way_b = -1e-6;
        XvaInputs one = open;
        one.trades = {2};
        one.capital->trades = {trades[2]};
        XvaInputs two = collateralised;
        two.trades = {0, 3};
        two.capital->trades = {trades[0], trades[3]};
        return {{"no CSA", open},
                {"CSA", collateralised},
                {"CSA, flows paid, internal model", paid},
                {"CSA, wrong-way risk", wrong_way},
                {"no CSA, right-way risk", open_wrong_way},
                {"one swaption", one},
                {"two trades, CSA", two}};
    }

    /// The same under initial margin (#281): the regression alone, anchored
    /// on an amount given for today or on today's SIMM, and SIMM on every
    /// path; with wrong-way risk; with the internal models method; on a
    /// subset of two trades.
    inline std::vector<ReportCase> margin_report_cases(const std::vector<sa_ccr::Trade> &trades)
    {
        const std::vector<ReportCase> base = report_cases(trades);
        const auto margined = [](XvaInputs in, XvaInputs::MarginModel model)
        {
            in.initial_margin = DimSettings{};
            in.margin_model = model;
            in.initial_margin_spread = 0.003;
            return in;
        };
        using Model = XvaInputs::MarginModel;
        XvaInputs given = margined(base[1].inputs, Model::Regression);
        given.initial_margin->im_today = 4e5;
        given.initial_margin->im_today_posted = 3e5;
        XvaInputs finer = margined(base[1].inputs, Model::Regression);
        finer.initial_margin->regression = {3, 6};
        // Without the last swaption: a day before its expiry more than a
        // thousand paths value it under 1e-6, and the sixth bucket ranks them
        // on rounding digits. The CPU's own fit then moves its stand-alone CVA
        // by 1 % between two cubes equal to 1e-8 (#899).
        finer.trades = {0, 1, 2};
        finer.capital->trades = {trades[0], trades[1], trades[2]};
        return {{"regression", margined(base[1].inputs, Model::Regression)},
                {"regression, amounts given", given},
                {"regression, six cubics", finer},
                {"regression, flows paid, internal model", margined(base[2].inputs, Model::Regression)},
                {"regression, wrong-way risk", margined(base[3].inputs, Model::Regression)},
                {"regression, two trades", margined(base[6].inputs, Model::Regression)},
                {"regression on SIMM", margined(base[1].inputs, Model::RegressionOnSimm)},
                {"SIMM", margined(base[1].inputs, Model::SimmPerPath)},
                {"SIMM, wrong-way risk", margined(base[3].inputs, Model::SimmPerPath)}};
    }
} // namespace quantModeling::test_support::xva_book
