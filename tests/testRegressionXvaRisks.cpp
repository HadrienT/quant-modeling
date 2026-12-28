#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/regression_future_value.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include "support/early_exercise_cva.hpp"
#include "support/hull_white_lattice_value.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// blueprint/wp/23-xva.md §20, X8-A1: the sensitivities of a netting set that
// holds trades valued by regression. Two oracles: the same estimator bumped,
// its rule held (the adjoint is exact), and exposures that owe nothing to a
// regression, bumped widely (the approximation is right).

namespace quantModeling
{
    namespace
    {
        const std::vector<Time> kPillars{1.0, 2.0, 5.0, 10.0};

        /// Everything the paths depend on. One rate, or one rate and shares,
        /// or two currencies.
        struct Market
        {
            std::vector<Real> zero{0.031, 0.034, 0.037, 0.039};
            Real a = 0.04, sigma = 0.011;
            // The second factor.
            std::vector<Real> yields{0.025, 0.010}, spots{100.0, 60.0}, vols{0.24, 0.30}, rho_rate{0.30, -0.20};
            Real rho_shares = 0.45;
            Real zero_f = 0.022, a_f = 0.05, sigma_f = 0.008, fx = 1.10, fx_vol = 0.09;
        };

        DiscountCurve curve(const std::vector<Real> &zero)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < kPillars.size(); ++k)
                dfs.push_back(std::exp(-zero[k] * kPillars[k]));
            return DiscountCurve(kPillars, dfs, CurveExtrapolation::FlatForward);
        }
        HullWhiteCurveModel rate(const Market &m)
        {
            return HullWhiteCurveModel(m.a, m.sigma, curve(m.zero));
        }

        XvaRiskInputs inputs(bool csa, Real threshold = 5e4)
        {
            XvaRiskInputs in;
            in.counterparty = CreditCurve({2.0, 5.0, 10.0}, {0.012, 0.018, 0.025});
            in.own = CreditCurve(0.008);
            in.borrowing_spread = 0.004;
            in.lending_spread = 0.0015;
            if (csa)
            {
                Csa terms;
                terms.threshold_counterparty = threshold;
                in.csa = terms;
                in.cashflows = MarginPeriodCashflows::Withheld;
            }
            return in;
        }

        ExposureSimulationSettings settings(std::size_t paths, std::size_t pilot = 0)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.pilot_paths = pilot;
            s.seed = 20261227;
            return s;
        }

        // ── One rate ─────────────────────────────────────────────────────

        using RateBook = std::function<void(HullWhiteExposureEngine &, const HullWhiteCurveModel &)>;

        BermudanSwaption bermudan(Time tenor, Real strike, bool payer, std::size_t rights, bool cash = false)
        {
            std::vector<Time> dates;
            for (std::size_t k = 1; k <= rights; ++k)
                dates.push_back(static_cast<Time>(k));
            BermudanSwaption b{make_swap(1.0, tenor, strike, 1, 2, 1e7, payer), dates};
            b.cash_settled = cash;
            return b;
        }

        /// The regression, which the run differentiates, not the nodes the
        /// engine values a Bermudan on.
        std::unique_ptr<FutureValue> by_regression(const BermudanSwaption &b, const HullWhiteCurveModel &model)
        {
            return make_future_value(b, model, AmcSettings{});
        }

        /// Bermudans bought and sold, one of them cash settled, with a swap and
        /// a European swaption.
        void bermudans(HullWhiteExposureEngine &engine, const HullWhiteCurveModel &model)
        {
            engine.add(by_regression(bermudan(6.0, 0.037, true, 4), model));
            engine.add(make_swap(0.0, 7.0, 0.036, 1, 2, 5e6, true));
            engine.add(by_regression(bermudan(5.0, 0.036, false, 3, true), model), -1.0);
            engine.add(Swaption{make_swap(2.0, 4.0, 0.038, 1, 1, 6e6, false), 2.0});
        }

        template <class Run>
        auto on(const Market &m, const RateBook &book, const Run &run)
        {
            const HullWhiteCurveModel model = rate(m);
            HullWhiteExposureEngine engine(model);
            book(engine, model);
            return run(engine);
        }

        /// The inputs of the rate in the order the run reports them.
        std::vector<Real *> rate_factors(Market &m)
        {
            std::vector<Real *> out;
            for (Real &z : m.zero)
                out.push_back(&z);
            out.push_back(&m.a);
            out.push_back(&m.sigma);
            return out;
        }

        // ── One rate and shares, or two currencies ───────────────────────

        using ShareBook = std::function<void(CrossCurrencyExposureEngine &)>;

        VanillaOption option(Real strike, bool call, std::shared_ptr<const IExercise> exercise, Real units)
        {
            return VanillaOption(
                std::make_shared<PlainVanillaPayoff>(call ? OptionType::Call : OptionType::Put, strike),
                std::move(exercise), units);
        }
        VanillaOption american(Real strike, bool call, Time T, Real units)
        {
            return option(strike, call, std::make_shared<AmericanExercise>(T), units);
        }

        /// Americans and a Bermudan-style option on two shares, bought and
        /// sold, next to a European and a swap.
        void share_options(CrossCurrencyExposureEngine &engine)
        {
            engine.add_on_asset(0, american(105.0, false, 2.0, 1000.0));
            engine.add_on_asset(1, american(58.0, true, 1.5, 1500.0), -1.0);
            engine.add_on_asset(1, option(62.0, false, std::make_shared<BermudanExercise>(std::vector<Time>{1.0, 2.0, 3.0}), 1000.0));
            engine.add_on_asset(0, option(100.0, true, std::make_shared<EuropeanExercise>(2.0), 500.0));
            engine.add_domestic(make_swap(0.0, 3.0, 0.034, 1, 2, 5e5, true));
        }

        /// The foreign rate moves: three regressors.
        void currency_options(CrossCurrencyExposureEngine &engine)
        {
            engine.add(american(1.12, false, 2.0, 1e6));
            engine.add(american(1.05, true, 3.0, 5e5), -1.0);
            engine.add(FXForward(1.12, 2.0, 4e5));
        }

        template <class Run>
        auto on_shares(const Market &m, const ShareBook &book, const Run &run)
        {
            const HullWhiteCurveModel domestic = rate(m);
            const MultiAssetHullWhiteModel model(
                domestic,
                {{m.spots[0], m.yields[0], m.vols[0], m.rho_rate[0]}, {m.spots[1], m.yields[1], m.vols[1], m.rho_rate[1]}},
                {1.0, m.rho_shares, m.rho_shares, 1.0});
            CrossCurrencyExposureEngine engine(model);
            book(engine);
            return run(engine);
        }
        template <class Run>
        auto on_currencies(const Market &m, const ShareBook &book, const Run &run)
        {
            const CrossCurrencyHullWhiteModel model(
                rate(m), HullWhiteCurveModel(m.a_f, m.sigma_f, DiscountCurve(m.zero_f)), m.fx, m.fx_vol,
                {0.35, 0.25, -0.40});
            CrossCurrencyExposureEngine engine(model);
            book(engine);
            return run(engine);
        }

        /// Every named input of `adjoint` against a central difference of the
        /// same estimator: same scenarios, same pilot, same rule, same ramps.
        /// `values(market, inputs)` runs it on doubles.
        template <class Values>
        void expect_adjoint_is_the_bump(const XvaRisks &adjoint, const Market &base, XvaRiskInputs in,
                                        const std::vector<std::pair<std::size_t, std::function<Real &(Market &)>>> &probes,
                                        const Values &values)
        {
            in.smoothing_widths = adjoint.smoothing_widths;
            in.regressions = adjoint.regressions;
            ASSERT_NE(in.regressions, nullptr);
            const XvaValues same = values(base, in);
            std::size_t compared = 0;
            for (std::size_t o = 0; o < kXvaOutputs; ++o)
                EXPECT_NEAR(adjoint.values[o].value, same.values[o].value, 1e-10 * std::abs(same.values[o].value));
            for (const auto &[factor, of] : probes)
            {
                Market up = base, down = base;
                const Real level = of(up);
                EXPECT_NEAR(level, adjoint.levels[factor], 1e-14) << adjoint.labels[factor];
                const Real h = 1e-7 * std::max(std::abs(level), 0.01);
                of(up) += h;
                of(down) -= h;
                const XvaValues high = values(up, in), low = values(down, in);
                for (std::size_t o = 0; o < kXvaOutputs; ++o)
                {
                    const Real bump = (high.values[o].value - low.values[o].value) / (2.0 * h);
                    EXPECT_NEAR(adjoint.risks[o * adjoint.factors.size() + factor], bump,
                                2e-5 * std::abs(bump) + 1e-6 * std::abs(adjoint.values[o].value))
                        << adjoint.labels[factor] << ", output " << o;
                    if (std::abs(bump) > 0.0)
                        ++compared;
                }
            }
            EXPECT_GE(compared, 4 * probes.size());
        }

        std::vector<std::pair<std::size_t, std::function<Real &(Market &)>>> rate_probes(std::size_t zero, std::size_t a)
        {
            return {{zero, [](Market &m) -> Real &
                     { return m.zero[0]; }},
                    {zero + 1, [](Market &m) -> Real &
                     { return m.zero[1]; }},
                    {zero + 2, [](Market &m) -> Real &
                     { return m.zero[2]; }},
                    {a, [](Market &m) -> Real &
                     { return m.a; }},
                    {a + 1, [](Market &m) -> Real &
                     { return m.sigma; }}};
        }

        std::size_t factor_of(const XvaRisks &r, XvaRiskFactor factor, std::size_t asset = 0)
        {
            for (std::size_t j = 0; j < r.factors.size(); ++j)
                if (r.factors[j] == factor && (r.assets.empty() || r.assets[j][0] == asset))
                    return j;
            ADD_FAILURE() << "no such factor";
            return 0;
        }

        XvaRiskInputs keeping(XvaRiskInputs in)
        {
            in.keep_regressions = true;
            return in;
        }

        void expect_pricing_engine(const XvaValues &direct, const ExposurePaths &cube, const XvaRiskInputs &in)
        {
            CollateralSettings collateral;
            collateral.cashflows = in.cashflows;
            const ExposureProfile profile =
                in.csa ? exposure_profile(collateralise(cube, *in.csa, {}, collateral)) : exposure_profile(cube);
            const auto near = [](Real a, Real b)
            { EXPECT_NEAR(a, b, 1e-9 * std::abs(b)); };
            near(direct[XvaOutput::Cva].value, cva_bilateral(profile, in.counterparty, in.own, in.lgd_counterparty));
            near(direct[XvaOutput::Dva].value, dva(profile, in.counterparty, in.own, in.lgd_own));
            near(direct[XvaOutput::Fca].value, fca(profile, in.counterparty, in.own, in.borrowing_spread));
            near(direct[XvaOutput::CvaUnilateral].value, cva_unilateral(profile, in.counterparty, in.lgd_counterparty));
            EXPECT_LT(direct[XvaOutput::Cva].value, 0.0);
            EXPECT_GT(direct[XvaOutput::Dva].value, 0.0);
        }
    } // namespace

    TEST(RegressionXvaRisks, WithoutSmoothingTheValuesAreThePricingEngines)
    {
        const Market m;
        for (const bool csa : {false, true})
        {
            XvaRiskInputs in = inputs(csa);
            in.exercise_smoothing = 0.0;
            ExposureSimulationSettings s = settings(1000, 4000);
            s.keep_cashflows = true;
            if (csa)
                s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
            const auto check = [&](auto &engine)
            {
                expect_pricing_engine(engine.xva_values(settings(1000, 4000), in), engine.simulate(s), in);
                return true;
            };
            on(m, bermudans, check);
            on_shares(m, share_options, check);
            on_currencies(m, currency_options, check);
        }
    }

    TEST(RegressionXvaRisks, OnBermudansEveryAdjointSensitivityIsTheBump)
    {
        const Market m;
        for (const bool csa : {false, true})
        {
            const XvaRisks adjoint = on(m, bermudans, [&](auto &engine)
                                        { return engine.xva_risks(settings(128, 4000), keeping(inputs(csa))); });
            // One width per trade, then the four and the three rights.
            ASSERT_EQ(adjoint.smoothing_widths.size(), 4u + 4u + 3u);
            EXPECT_EQ(adjoint.smoothing_widths[0], 0.0);
            EXPECT_GT(adjoint.smoothing_widths[3], 0.0);
            for (std::size_t k = 4; k < 11; ++k)
                EXPECT_GT(adjoint.smoothing_widths[k], 0.0);
            expect_adjoint_is_the_bump(adjoint, m, inputs(csa), rate_probes(0, 4),
                                       [&](const Market &x, const XvaRiskInputs &in)
                                       { return on(x, bermudans, [&](auto &engine)
                                                   { return engine.xva_values(settings(128, 4000), in); }); });
        }
    }

    // The fitted value of a Bermudan is read by what is solved on all the
    // paths (path_adjustments.hpp): the margin, the expected exposure, a(t).
    TEST(RegressionXvaRisks, OnBermudansSoItIsUnderInitialMarginCapitalAndWrongWayRisk)
    {
        const Market m;
        XvaRiskInputs capital = inputs(true);
        capital.initial_margin.emplace();
        capital.initial_margin_spread = 0.003;
        XvaRiskInputs hazard = capital;
        capital.capital.emplace();
        capital.capital->method = ExposureMethod::InternalModel;
        capital.capital->pd = 0.012;
        hazard.wrong_way_b = 1.5e-6;
        hazard.own_wrong_way_b = 1e-6;
        hazard.wrong_way_everywhere = true;
        for (const XvaRiskInputs &in : {capital, hazard})
        {
            const XvaRisks adjoint = on(m, bermudans, [&](auto &engine)
                                        { return engine.xva_risks(settings(256, 4000), keeping(in)); });
            EXPECT_LT(adjoint.values[static_cast<std::size_t>(XvaOutput::Mva)].value, 0.0);
            expect_adjoint_is_the_bump(adjoint, m, in, rate_probes(0, 4),
                                       [&](const Market &x, const XvaRiskInputs &bumped)
                                       { return on(x, bermudans, [&](auto &engine)
                                                   { return engine.xva_values(settings(256, 4000), bumped); }); });
        }
    }

    TEST(RegressionXvaRisks, OnOptionsOnSharesEveryAdjointSensitivityIsTheBump)
    {
        const Market m;
        {
            const bool csa = true;
            const XvaRisks adjoint =
                on_shares(m, share_options, [&](auto &engine)
                          { return engine.xva_risks(settings(128, 2000), keeping(inputs(csa, 1000.0))); });
            auto probes = rate_probes(0, factor_of(adjoint, XvaRiskFactor::MeanReversion));
            for (const std::size_t k : {0u, 1u})
            {
                probes.emplace_back(factor_of(adjoint, XvaRiskFactor::Spot, k), [k](Market &x) -> Real &
                                    { return x.spots[k]; });
                probes.emplace_back(factor_of(adjoint, XvaRiskFactor::SpotVolatility, k), [k](Market &x) -> Real &
                                    { return x.vols[k]; });
                probes.emplace_back(factor_of(adjoint, XvaRiskFactor::ForeignZeroRate, k), [k](Market &x) -> Real &
                                    { return x.yields[k]; });
                probes.emplace_back(factor_of(adjoint, XvaRiskFactor::CorrelationDomesticSpot, k),
                                    [k](Market &x) -> Real &
                                    { return x.rho_rate[k]; });
            }
            expect_adjoint_is_the_bump(adjoint, m, inputs(csa, 1000.0), probes,
                                       [&](const Market &x, const XvaRiskInputs &in)
                                       { return on_shares(x, share_options, [&](auto &engine)
                                                          { return engine.xva_values(settings(128, 2000), in); }); });
        }
    }

    TEST(RegressionXvaRisks, OnOptionsOnAnExchangeRateEveryAdjointSensitivityIsTheBump)
    {
        const Market m;
        const XvaRisks adjoint = on_currencies(m, currency_options, [&](auto &engine)
                                               { return engine.xva_risks(settings(128, 4000), keeping(inputs(false))); });
        auto probes = rate_probes(0, factor_of(adjoint, XvaRiskFactor::MeanReversion));
        const auto probe = [&](XvaRiskFactor factor, Real Market::*of)
        { probes.emplace_back(factor_of(adjoint, factor), [of](Market &x) -> Real &
                              { return x.*of; }); };
        probe(XvaRiskFactor::ForeignZeroRate, &Market::zero_f);
        probe(XvaRiskFactor::ForeignMeanReversion, &Market::a_f);
        probe(XvaRiskFactor::ForeignSigma, &Market::sigma_f);
        probe(XvaRiskFactor::Spot, &Market::fx);
        probe(XvaRiskFactor::SpotVolatility, &Market::fx_vol);
        expect_adjoint_is_the_bump(adjoint, m, inputs(false), probes,
                                   [&](const Market &x, const XvaRiskInputs &in)
                                   { return on_currencies(x, currency_options, [&](auto &engine)
                                                          { return engine.xva_values(settings(128, 4000), in); }); });
    }
    TEST(RegressionXvaRisks, TheResultDoesNotDependOnTheThreads)
    {
        const Market m;
        const auto same = [](const XvaRisks &one, const XvaRisks &four)
        {
            EXPECT_EQ(four.risks, one.risks);
            EXPECT_EQ(four.errors, one.errors);
        };
        ThreadPool pool;
        pool.start(3);
        const auto run = [](ThreadPool *with)
        { return [with](auto &engine)
          { return engine.xva_risks(settings(300, 4000), inputs(true), with); }; };
        same(on(m, bermudans, run(nullptr)), on(m, bermudans, run(&pool)));
        same(on_shares(m, share_options, run(nullptr)), on_shares(m, share_options, run(&pool)));
        pool.stop();
    }

    // The exposure of a Bermudan valued on the lattice, exercised where it says
    // (tests/support/hull_white_lattice_value.hpp), bumped widely.
    TEST(RegressionXvaRisks, ABermudansSensitivitiesAreThoseOfTheLattice)
    {
        const Market m;
        const BermudanSwaption trade = bermudan(6.0, 0.039, true, 5);
        ThreadPool pool;
        pool.start(3);
        const ExposureSimulationSettings s = settings(64 * 125, 40000);
        const XvaRiskInputs in = inputs(false);
        const auto risks = [&](bool move)
        {
            return on(m, [&](HullWhiteExposureEngine &engine, const HullWhiteCurveModel &model)
                      { engine.add(by_regression(trade, model)); }, [&](auto &engine)
                      {
                          XvaRiskInputs with = in;
                          with.move_regressions = move;
                          return engine.xva_risks(s, with, &pool); });
        };
        const XvaRisks adjoint = risks(true), still = risks(false);
        const auto cva = [&](const Market &x)
        {
            const HullWhiteCurveModel model = rate(x);
            HullWhiteExposureEngine engine(model);
            engine.add(std::make_unique<testing_support::LatticeBermudanValue>(trade, model));
            return cva_bilateral(exposure_profile(engine.simulate(s, &pool)), in.counterparty, in.own,
                                 in.lgd_counterparty);
        };
        EXPECT_NEAR(adjoint[XvaOutput::Cva].value, cva(m), 0.01 * std::abs(cva(m)));
        // A parallel move of the curve, then σ. Measured: see the work package.
        const auto check = [&](const std::vector<std::size_t> &factors, Real h)
        {
            Market up = m, down = m;
            Real risk = 0.0, without = 0.0;
            for (const std::size_t j : factors)
            {
                *rate_factors(up)[j] += h;
                *rate_factors(down)[j] -= h;
                risk += adjoint.risks[j];
                without += still.risks[j];
            }
            const Real exact = (cva(up) - cva(down)) / (2.0 * h);
            EXPECT_NEAR(risk, exact, 0.03 * std::abs(exact)) << adjoint.labels[factors.front()];
            // The coefficients held still are not an approximation.
            EXPECT_GT(std::abs(without - exact), 0.20 * std::abs(exact)) << adjoint.labels[factors.front()];
        };
        check({0, 1, 2, 3}, 1e-3);
        check({5}, 5e-4);
        pool.stop();
    }

    // The CVA of an American under a rate that does not move, by backward
    // induction on the share alone (tests/support/early_exercise_cva.hpp).
    TEST(RegressionXvaRisks, AnAmericansSensitivitiesAreThoseOfTheBackwardInduction)
    {
        struct Known
        {
            Real spot = 100.0, r = 0.05, q = 0.01, vol = 0.25;
        };
        const Time T = 2.0;
        const Real strike = 105.0;
        const XvaRiskInputs in = inputs(false);
        ThreadPool pool;
        pool.start(3);
        std::vector<Time> dates;
        const auto risks = [&](bool move)
        {
            const Known k;
            const CrossCurrencyHullWhiteModel model = make_asset_model(
                HullWhiteCurveModel(0.05, 1e-8, DiscountCurve(k.r)), k.spot, k.q, k.vol, 0.0);
            CrossCurrencyExposureEngine engine(model);
            engine.add(american(strike, false, T, 1.0));
            dates = engine.grid();
            XvaRiskInputs with = in;
            with.move_regressions = move;
            return engine.xva_risks(settings(64 * 250, 64000), with, &pool);
        };
        const XvaRisks adjoint = risks(true), still = risks(false);
        const auto exact = [&](const Known &k)
        {
            return testing_support::early_exercise_cva({k.spot, k.r, k.q, k.vol, strike, false}, dates, in.counterparty,
                                                       in.own, in.lgd_counterparty);
        };
        const auto cva = [](const XvaRisks &r, XvaRiskFactor factor)
        { return r.risk(XvaOutput::Cva, factor_of(r, factor)); };
        const Real level = exact({});
        EXPECT_NEAR(adjoint[XvaOutput::Cva].value, level, 0.02 * std::abs(level));
        // Returns how far the coefficients held still are, relative to `bump`.
        const auto check = [&](XvaRiskFactor factor, Real Known::*of, Real h, Real tolerance)
        {
            Known up, down;
            up.*of += h;
            down.*of -= h;
            const Real bump = (exact(up) - exact(down)) / (2.0 * h);
            EXPECT_NEAR(cva(adjoint, factor).value, bump, tolerance) << static_cast<int>(factor);
            return std::abs(cva(still, factor).value / bump - 1.0);
        };
        // The deltas of the paths and of today's price nearly cancel: 1 % of
        // spot moves the CVA by 1.2 % of itself, and what is left of the
        // boundary's error is a tenth of that.
        check(XvaRiskFactor::Spot, &Known::spot, 0.5, 0.002 * std::abs(level));
        EXPECT_GT(check(XvaRiskFactor::SpotVolatility, &Known::vol, 0.005, 0.05 * 0.505), 0.5);
        EXPECT_GT(check(XvaRiskFactor::ZeroRate, &Known::r, 0.002, 0.05 * 1.223), 1.0);
        EXPECT_GT(check(XvaRiskFactor::ForeignZeroRate, &Known::q, 0.002, 0.05 * 0.936), 1.0);
        pool.stop();
    }

    TEST(RegressionXvaRisks, WhatHasNoFormulaIsStillRefused)
    {
        const Market m;
        const HullWhiteCurveModel model = rate(m);
        HullWhiteExposureEngine engine(model);
        engine.add(make_regression_future_value(make_future_value(make_swap(0.0, 5.0, 0.036, 1, 2, 1e6, true), model)));
        EXPECT_THROW(engine.xva_risks(settings(100), inputs(false)), InvalidInput);

        // More memory than the caller gives: said, not taken.
        ExposureSimulationSettings small = settings(64, 100);
        small.memory_limit_bytes = std::size_t{1} << 19;
        try
        {
            on(m, bermudans, [&](auto &e)
               { return e.xva_risks(small, inputs(true)); });
            ADD_FAILURE() << "not refused";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("differentiating the regressions"), std::string::npos) << e.what();
        }

        // Regressions held from another netting set, or another pilot.
        const XvaValues kept = on(m, bermudans, [&](auto &e)
                                  { return e.xva_values(settings(64, 2000), keeping(inputs(false))); });
        XvaRiskInputs in = inputs(false);
        in.regressions = kept.regressions;
        const RateBook one = [](HullWhiteExposureEngine &e, const HullWhiteCurveModel &rates)
        { e.add(by_regression(bermudan(6.0, 0.037, true, 4), rates)); };
        EXPECT_THROW(on(m, one, [&](auto &e)
                        { return e.xva_values(settings(64, 2000), in); }),
                     InvalidInput);
        EXPECT_THROW(on(m, bermudans, [&](auto &e)
                        { return e.xva_values(settings(64, 3000), in); }),
                     InvalidInput);
    }

} // namespace quantModeling
