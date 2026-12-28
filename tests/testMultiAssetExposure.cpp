#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/xva_market_risks.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

// blueprint/wp/23-xva.md §14.19 (issue #173): options on several assets in
// one netting set. With one asset, everything is that of the engine of lot
// X14, to the bit; with several, each keeps its own law and they move
// together as their correlations say.

namespace quantModeling
{
    namespace
    {
        /// MultiAssetHullWhiteModel::Asset with a volatility that is a number,
        /// so that it can be bumped.
        struct Share
        {
            Real spot, dividend_yield, volatility, rate_correlation;
        };

        /// Everything a run depends on, so that any of it can be bumped.
        struct Market
        {
            std::vector<Time> pillars{1.0, 2.0, 5.0, 10.0};
            std::vector<Real> zero{0.038, 0.040, 0.042, 0.043};
            Real a = 0.03, sigma = 0.010;
            std::vector<Share> assets{
                {100.0, 0.02, 0.22, 0.30}, {50.0, 0.00, 0.35, -0.20}, {400.0, 0.013, 0.16, 0.10}};
            /// Pairs (0,1), (0,2), (1,2).
            std::vector<Real> rho{0.45, 0.70, 0.25};
            Real hazard_c = 0.03, hazard_i = 0.015;
            Real lgd_c = 0.6, lgd_i = 0.55, spread_b = 0.004, spread_l = 0.002;
        };

        HullWhiteCurveModel rate(const Market &m)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < m.pillars.size(); ++k)
                dfs.push_back(std::exp(-m.zero[k] * m.pillars[k]));
            return HullWhiteCurveModel(m.a, m.sigma, DiscountCurve(m.pillars, dfs, CurveExtrapolation::FlatForward));
        }

        /// The first `count` assets of the market.
        MultiAssetHullWhiteModel model(const Market &m, std::size_t count = 3)
        {
            std::vector<Real> matrix(count * count, 1.0);
            for (std::size_t k = 1; k < count; ++k)
                for (std::size_t j = 0; j < k; ++j)
                    matrix[j * count + k] = matrix[k * count + j] = m.rho[k * (k - 1) / 2 + j];
            std::vector<MultiAssetHullWhiteModel::Asset> assets;
            for (std::size_t k = 0; k < count; ++k)
                assets.push_back({m.assets[k].spot, m.assets[k].dividend_yield, m.assets[k].volatility,
                                  m.assets[k].rate_correlation});
            return MultiAssetHullWhiteModel(rate(m), assets, matrix);
        }

        VanillaOption option(Real strike, Time expiry, bool call, Real units)
        {
            return VanillaOption(
                std::make_shared<PlainVanillaPayoff>(call ? OptionType::Call : OptionType::Put, strike),
                std::make_shared<EuropeanExercise>(expiry), units);
        }

        ExposureSimulationSettings settings(std::size_t paths, bool cashflows = false)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 7;
            s.keep_cashflows = cashflows;
            return s;
        }

        using Book = std::function<void(CrossCurrencyExposureEngine &)>;

        /// Options on the first asset only, next to a swap and a swaption.
        void one_asset_book(CrossCurrencyExposureEngine &engine)
        {
            engine.add_domestic(make_swap(0.0, 5.0, 0.040, 1, 1, 400.0, true));
            engine.add_domestic(Swaption{make_swap(1.0, 4.0, 0.042, 1, 1, 300.0, false), 1.0});
            engine.add_on_asset(0, option(105.0, 2.0, true, 3.0));
            engine.add_on_asset(0, option(95.0, 4.0, false, 4.0), -1.0);
        }

        /// The same with options on the two other assets, bought and sold.
        void three_asset_book(CrossCurrencyExposureEngine &engine)
        {
            one_asset_book(engine);
            engine.add_on_asset(1, option(52.0, 3.0, true, 6.0));
            engine.add_on_asset(2, option(410.0, 2.0, true, 0.8), -1.0);
            engine.add_on_asset(1, option(45.0, 5.0, false, 5.0), -1.0);
            engine.add_on_asset(2, option(380.0, 4.0, false, 1.0));
        }

        XvaRiskInputs inputs(const Market &m, bool csa = false)
        {
            XvaRiskInputs in;
            if (csa)
            {
                Csa terms;
                terms.threshold_counterparty = 2.0;
                terms.independent_amount = 0.5;
                in.csa = terms;
                in.cashflows = MarginPeriodCashflows::Withheld;
            }
            in.counterparty = CreditCurve(m.hazard_c);
            in.own = CreditCurve(m.hazard_i);
            in.lgd_counterparty = m.lgd_c;
            in.lgd_own = m.lgd_i;
            in.borrowing_spread = m.spread_b;
            in.lending_spread = m.spread_l;
            return in;
        }

        Real sum_of(const std::vector<Real> &x)
        {
            Real s = 0.0;
            for (const Real v : x)
                s += v;
            return s;
        }

        /// ∫_0^T G(u, T) du and ∫_0^T G(u, T)² du of a Hull-White rate.
        std::pair<Real, Real> bond_integrals(Real a, Time T)
        {
            const Real e1 = -std::expm1(-a * T) / a, e2 = -std::expm1(-2.0 * a * T) / (2.0 * a);
            return {(T - e1) / a, (T - 2.0 * e1 + e2) / (a * a)};
        }
    } // namespace

    // ── One asset: the engine of lot X14, to the bit ─────────────────────────

    TEST(MultiAssetExposure, WithOneAssetTheCubeIsThatOfTheAssetAloneBitForBit)
    {
        const Market m;
        const MultiAssetHullWhiteModel several = model(m, 1);
        const auto &a = m.assets.front();
        const CrossCurrencyHullWhiteModel alone =
            make_asset_model(rate(m), a.spot, a.dividend_yield, a.volatility, a.rate_correlation);
        CrossCurrencyExposureEngine with(several), without(alone);
        one_asset_book(with);
        one_asset_book(without);
        ExposureSimulationSettings s = settings(500, true);
        s.option_underlying = true;
        const ExposurePaths x = with.simulate(s), y = without.simulate(s);
        EXPECT_EQ(x.times, y.times);
        EXPECT_EQ(x.trade_values, y.trade_values);
        EXPECT_EQ(x.trade_cashflows, y.trade_cashflows);
        EXPECT_EQ(x.discount_weight, y.discount_weight);
        EXPECT_EQ(x.trade_values_today, y.trade_values_today);
        EXPECT_EQ(x.option_underlying, y.option_underlying);
    }

    TEST(MultiAssetExposure, WithOneAssetTheSensitivitiesAreThoseOfTheAssetAloneBitForBit)
    {
        const Market m;
        const MultiAssetHullWhiteModel several = model(m, 1);
        const auto &a = m.assets.front();
        const CrossCurrencyHullWhiteModel alone =
            make_asset_model(rate(m), a.spot, a.dividend_yield, a.volatility, a.rate_correlation);
        CrossCurrencyExposureEngine with(several), without(alone);
        one_asset_book(with);
        one_asset_book(without);
        const XvaRisks x = with.xva_risks(settings(256), inputs(m, true));
        const XvaRisks y = without.xva_risks(settings(256), inputs(m, true));
        EXPECT_EQ(x.factors, y.factors);
        EXPECT_EQ(x.labels, y.labels);
        EXPECT_EQ(x.levels, y.levels);
        EXPECT_EQ(x.batch_risks, y.batch_risks);
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
            EXPECT_EQ(x.values[o].value, y.values[o].value);
    }

    TEST(MultiAssetExposure, AnAssetAddedToTheNettingSetChangesNoOtherTradeOnAnyPath)
    {
        // The new option expires on a date the grid already has: the same
        // dates, the same measure, and so the same bits.
        const Market m;
        const MultiAssetHullWhiteModel two = model(m, 2), three = model(m, 3);
        CrossCurrencyExposureEngine before(two), after(three);
        for (CrossCurrencyExposureEngine *engine : {&before, &after})
        {
            one_asset_book(*engine);
            engine->add_on_asset(1, option(52.0, 2.0, true, 6.0));
        }
        after.add_on_asset(2, option(410.0, 4.0, true, 0.8));
        const ExposurePaths x = before.simulate(settings(300)), y = after.simulate(settings(300));
        ASSERT_EQ(x.times, y.times);
        EXPECT_EQ(x.discount_weight, y.discount_weight);
        for (std::size_t k = 0; k < x.trade_values.size(); ++k)
            EXPECT_EQ(x.trade_values[k], y.trade_values[k]) << "trade " << k;
    }

    // ── The joint law ────────────────────────────────────────────────────────

    TEST(MultiAssetModel, TheCovarianceOfTwoForwardsIsItsClosedForm)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m);
        const Time T = 7.0;
        const auto [g1, g2] = bond_integrals(m.a, T);
        for (std::size_t j = 0; j < 3; ++j)
            for (std::size_t k = 0; k < 3; ++k)
            {
                const auto &a = m.assets[j], &b = m.assets[k];
                const Real closed =
                    mm.correlation(j, k) * a.volatility * b.volatility * T +
                    m.sigma * g1 * (a.rate_correlation * a.volatility + b.rate_correlation * b.volatility) +
                    m.sigma * m.sigma * g2;
                EXPECT_NEAR(mm.forward_covariance(j, k, 0.0, T, T), closed, 1e-13);
                // An asset with itself: the variance its options are priced with.
                if (j == k)
                {
                    EXPECT_NEAR(closed, mm.asset(j).forward_variance(0.0, T), 1e-12);
                }
                // Over two periods, the sum.
                EXPECT_NEAR(mm.forward_covariance(j, k, 0.0, 2.5, T) + mm.forward_covariance(j, k, 2.5, T, T),
                            closed, 1e-13);
            }
    }

    TEST(MultiAssetModel, TheStepsGiveTheCovarianceBack)
    {
        // Z of the rate and of the residuals, put together: the covariance
        // of any two forwards over the step, and with the rate.
        const MultiAssetHullWhiteModel mm = model(Market{});
        const Time s = 1.0, t = 1.7, T = 6.0;
        const MultiAssetHullWhiteModel::Transition step = mm.transition(s, t, T);
        for (std::size_t j = 0; j < 3; ++j)
            for (std::size_t k = 0; k <= j; ++k)
            {
                Real c = step.assets[j].cholesky[2][0] * step.assets[k].cholesky[2][0];
                for (std::size_t i = 0; i <= k; ++i)
                    c += step.residual[j * 3 + i] * step.residual[k * 3 + i];
                EXPECT_NEAR(c, mm.forward_covariance(j, k, s, t, T), 1e-14) << j << ", " << k;
            }
    }

    TEST(MultiAssetExposure, ThePricesHaveTheirJointLawAtTheHorizon)
    {
        // At T* the forward price is the price: ln S_k(T*) is Gaussian, of
        // mean ln F_k - v_kk / 2, the covariances those of the model, under
        // the measure the paths are drawn in.
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m);
        CrossCurrencyExposureEngine engine(mm);
        three_asset_book(engine);
        CrossCurrencyScenarios scenarios;
        const std::size_t N = 40000;
        const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        const Time T = cube.times.back();
        ASSERT_EQ(scenarios.other_spots.size(), 2u);
        const std::vector<Real> *spots[3] = {&scenarios.spot, &scenarios.other_spots[0], &scenarios.other_spots[1]};
        const auto log_move = [&](std::size_t k, std::size_t p)
        { return std::log((*spots[k])[p * n + n - 1] / mm.asset(k).forward_fx(T)); };
        for (std::size_t j = 0; j < 3; ++j)
        {
            const Real vj = mm.forward_covariance(j, j, 0.0, T, T);
            Real mean = 0.0;
            for (std::size_t p = 0; p < N; ++p)
                mean += log_move(j, p) / static_cast<Real>(N);
            EXPECT_NEAR(mean, -0.5 * vj, 4.0 * std::sqrt(vj / static_cast<Real>(N)));
            for (std::size_t k = 0; k <= j; ++k)
            {
                const Real vk = mm.forward_covariance(k, k, 0.0, T, T), c = mm.forward_covariance(j, k, 0.0, T, T);
                Real sum = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                    sum += (log_move(j, p) + 0.5 * vj) * (log_move(k, p) + 0.5 * vk);
                // The variance of a product of two Gaussians: v_j v_k + c².
                EXPECT_NEAR(sum / static_cast<Real>(N), c, 4.0 * std::sqrt((vj * vk + c * c) / static_cast<Real>(N)))
                    << j << ", " << k;
            }
        }
    }

    TEST(MultiAssetExposure, EveryOptionIsAMartingaleOnceItsPayoffIsPutBack)
    {
        const MultiAssetHullWhiteModel mm = model(Market{});
        CrossCurrencyExposureEngine engine(mm);
        three_asset_book(engine);
        const std::size_t N = 20000;
        const ExposurePaths cube = engine.simulate(settings(N, true));
        const std::size_t n = cube.dates();
        for (std::size_t k = 0; k < engine.trades(); ++k)
        {
            std::vector<Real> sum(n, 0.0), squares(n, 0.0);
            for (std::size_t p = 0; p < N; ++p)
            {
                Real paid = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real w = cube.discount_weight[p * n + i];
                    paid += w * cube.trade_cashflows[k][p * n + i];
                    const Real x = paid + w * cube.trade_values[k][p * n + i];
                    sum[i] += x;
                    squares[i] += x * x;
                }
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real mean = sum[i] / N, error = std::sqrt((squares[i] / N - mean * mean) / (N - 1.0));
                EXPECT_LT(std::abs(mean - cube.trade_values_today[k]), 4.5 * error) << "trade " << k << ", date " << i;
            }
        }
    }

    // ── What the correlation does to a netting set ───────────────────────────

    TEST(MultiAssetExposure, BoughtOptionsHaveTheSumOfTheirExposuresWhateverTheCorrelation)
    {
        // Assets only: nothing nets. The expected exposure adds up and the
        // correlation moves the quantiles alone, up when it rises.
        Real quantile = 0.0;
        for (const Real rho : {-0.60, 0.0, 0.60})
        {
            Market m;
            m.rho[0] = rho;
            const MultiAssetHullWhiteModel mm = model(m, 2);
            CrossCurrencyExposureEngine engine(mm);
            engine.add_on_asset(0, option(100.0, 3.0, true, 1.0));
            engine.add_on_asset(1, option(50.0, 3.0, true, 2.0));
            const ExposurePaths cube = engine.simulate(settings(8000));
            const std::vector<Real> ee = exposure_profile(cube).discounted_ee;
            const std::size_t n = cube.dates(), N = cube.paths;
            std::vector<Real> last(N);
            for (std::size_t i = 0; i < n; ++i)
            {
                Real sum = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real v = cube.trade_values[0][p * n + i] + cube.trade_values[1][p * n + i];
                    sum += cube.discount_weight[p * n + i] * v;
                    if (i + 2 == n)
                        last[p] = v;
                }
                EXPECT_NEAR(ee[i], sum / static_cast<Real>(N), 1e-10 * ee[0]);
            }
            std::sort(last.begin(), last.end());
            const Real q = last[static_cast<std::size_t>(0.95 * static_cast<Real>(N))];
            EXPECT_GT(q, quantile);
            quantile = q;
        }
    }

    TEST(MultiAssetExposure, AnOptionBoughtAgainstOneSoldHedgesMoreAsTheAssetsMoveTogether)
    {
        // The same share twice, bought once and sold once: the exposure falls
        // as the correlation rises, and nothing is left when they are one.
        Real previous = 1e300, first = 0.0;
        for (const Real rho : {-0.5, 0.0, 0.5, 0.9, 0.999999})
        {
            Market m;
            m.assets[1] = m.assets[0];
            m.rho[0] = rho;
            const MultiAssetHullWhiteModel mm = model(m, 2);
            CrossCurrencyExposureEngine engine(mm);
            engine.add_on_asset(0, option(100.0, 3.0, true, 1.0));
            engine.add_on_asset(1, option(100.0, 3.0, true, 1.0), -1.0);
            const Real total = sum_of(exposure_profile(engine.simulate(settings(8000))).discounted_ee);
            EXPECT_LT(total, previous);
            previous = total;
            if (first == 0.0)
                first = total;
        }
        EXPECT_LT(previous, 2e-3 * first);
    }

    TEST(MultiAssetExposure, TheOrderOfTheAssetsDoesNotMatter)
    {
        // Other draws, the same law: the CVA agrees within its error.
        const Market m;
        Market reversed = m;
        std::reverse(reversed.assets.begin(), reversed.assets.end());
        reversed.rho = {m.rho[2], m.rho[1], m.rho[0]};
        const auto run = [](const Market &market, const std::array<std::size_t, 3> &place)
        {
            const MultiAssetHullWhiteModel mm = model(market);
            CrossCurrencyExposureEngine engine(mm);
            engine.add_domestic(make_swap(0.0, 5.0, 0.040, 1, 1, 400.0, true));
            engine.add_on_asset(place[0], option(105.0, 2.0, true, 3.0));
            engine.add_on_asset(place[1], option(52.0, 3.0, true, 6.0), -1.0);
            engine.add_on_asset(place[2], option(380.0, 4.0, false, 1.0));
            return engine.xva_values(settings(20000), inputs(market));
        };
        const XvaValues x = run(m, {0, 1, 2}), y = run(reversed, {2, 1, 0});
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
            EXPECT_NEAR(x.values[o].value, y.values[o].value, 4.0 * std::hypot(x.values[o].error, y.values[o].error));
    }

    TEST(MultiAssetExposure, TheSameBitsOnOneThreadOrMany)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m);
        CrossCurrencyExposureEngine engine(mm);
        three_asset_book(engine);
        ThreadPool pool;
        pool.start(3);
        EXPECT_EQ(engine.simulate(settings(700)).trade_values, engine.simulate(settings(700), &pool).trade_values);
        EXPECT_EQ(engine.xva_risks(settings(200), inputs(m)).batch_risks,
                  engine.xva_risks(settings(200), inputs(m), &pool).batch_risks);
    }

    TEST(MultiAssetModel, RefusesWhatIsNotAModel)
    {
        const HullWhiteCurveModel r = rate(Market{});
        const MultiAssetHullWhiteModel::Asset a{100.0, 0.02, 0.2, 0.0};
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {}, {}), InvalidInput);
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {a, a}, {1.0}), InvalidInput);
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {a, a}, {1.0, 0.3, 0.2, 1.0}), InvalidInput);
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {a, a}, {0.9, 0.3, 0.3, 1.0}), InvalidInput);
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {a, a}, {1.0, 1.0, 1.0, 1.0}), InvalidInput);
        // Each pair is a correlation; the three together are not.
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {a, a, a}, {1.0, 0.9, 0.9, 0.9, 1.0, -0.9, 0.9, -0.9, 1.0}),
                     InvalidInput);
        // Neither do two assets tied to the rate in opposite directions
        // while moving together.
        const MultiAssetHullWhiteModel::Asset up{100.0, 0.02, 0.2, 0.9}, down{100.0, 0.02, 0.2, -0.9};
        EXPECT_THROW(MultiAssetHullWhiteModel(r, {up, down}, {1.0, 0.5, 0.5, 1.0}), InvalidInput);

        const MultiAssetHullWhiteModel mm = model(Market{}, 2);
        CrossCurrencyExposureEngine engine(mm);
        EXPECT_THROW(engine.add_on_asset(2, option(100.0, 1.0, true, 1.0)), InvalidInput);
        EXPECT_EQ(engine.trades(), 0u);
    }

    // ── The sensitivities ────────────────────────────────────────────────────

    TEST(MultiAssetXvaRisks, TheValuesAreThePricingEngines)
    {
        const Market m;
        for (const bool csa : {false, true})
        {
            XvaRiskInputs in = inputs(m, csa);
            in.exercise_smoothing = 0.0; // the pricing engine exercises on the sign
            const MultiAssetHullWhiteModel mm = model(m);
            CrossCurrencyExposureEngine engine(mm);
            three_asset_book(engine);
            const XvaValues direct = engine.xva_values(settings(2000), in);
            ExposureSimulationSettings s = settings(2000, true);
            if (csa)
                s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
            const ExposurePaths cube = engine.simulate(s);
            CollateralSettings collateral;
            collateral.cashflows = in.cashflows;
            const ExposureProfile profile =
                csa ? exposure_profile(collateralise(cube, *in.csa, {}, collateral)) : exposure_profile(cube);
            const auto near = [](Real x, Real y)
            { EXPECT_NEAR(x, y, 1e-9 * std::abs(y)); };
            near(direct[XvaOutput::Cva].value, cva_bilateral(profile, in.counterparty, in.own, m.lgd_c));
            near(direct[XvaOutput::Dva].value, dva(profile, in.counterparty, in.own, m.lgd_i));
            near(direct[XvaOutput::Fca].value, fca(profile, in.counterparty, in.own, m.spread_b));
            near(direct[XvaOutput::Fba].value, fba(profile, in.counterparty, in.own, m.spread_l));
            EXPECT_LT(direct[XvaOutput::Cva].value, 0.0);
            EXPECT_GT(direct[XvaOutput::Dva].value, 0.0);
        }
    }

    namespace
    {
        /// The input behind factor j of a run, or nullptr for those of a
        /// yield's rate, which does not move.
        Real *input_of(Market &m, const XvaRisks &r, std::size_t j)
        {
            const auto [first, second] = r.assets[j];
            auto &asset = m.assets[first];
            const auto at = [&](const std::vector<Time> &pillars)
            { return static_cast<std::size_t>(std::find(pillars.begin(), pillars.end(), r.tenors[j]) - pillars.begin()); };
            switch (r.factors[j])
            {
                case XvaRiskFactor::ZeroRate:
                    return &m.zero[at(m.pillars)];
                case XvaRiskFactor::MeanReversion:
                    return &m.a;
                case XvaRiskFactor::Sigma:
                    return &m.sigma;
                case XvaRiskFactor::ForeignZeroRate:
                    return &asset.dividend_yield;
                case XvaRiskFactor::Spot:
                    return &asset.spot;
                case XvaRiskFactor::SpotVolatility:
                    return &asset.volatility;
                case XvaRiskFactor::CorrelationDomesticSpot:
                    return &asset.rate_correlation;
                case XvaRiskFactor::CorrelationOfAssets:
                    return &m.rho[second * (second - 1) / 2 + first];
                case XvaRiskFactor::CounterpartyHazard:
                    return &m.hazard_c;
                case XvaRiskFactor::OwnHazard:
                    return &m.hazard_i;
                case XvaRiskFactor::CounterpartyLgd:
                    return &m.lgd_c;
                case XvaRiskFactor::OwnLgd:
                    return &m.lgd_i;
                case XvaRiskFactor::BorrowingSpread:
                    return &m.spread_b;
                case XvaRiskFactor::LendingSpread:
                    return &m.spread_l;
                default:
                    return nullptr;
            }
        }
    } // namespace

    TEST(MultiAssetXvaRisks, EveryAdjointSensitivityIsTheBump)
    {
        const Market base;
        for (const bool csa : {false, true})
        {
            const auto values = [&](const Market &m, const std::vector<Real> &widths)
            {
                const MultiAssetHullWhiteModel mm = model(m);
                CrossCurrencyExposureEngine engine(mm);
                three_asset_book(engine);
                XvaRiskInputs in = inputs(m, csa);
                in.smoothing_widths = widths;
                return engine.xva_values(settings(256), in);
            };
            const MultiAssetHullWhiteModel mm = model(base);
            CrossCurrencyExposureEngine engine(mm);
            three_asset_book(engine);
            const XvaRisks adjoint = engine.xva_risks(settings(256), inputs(base, csa));
            std::array<int, 3> of_asset{};
            int correlations = 0, compared = 0;
            for (std::size_t j = 0; j < adjoint.factors.size(); ++j)
            {
                Market up = base, down = base;
                Real *high = input_of(up, adjoint, j), *low = input_of(down, adjoint, j);
                if (high == nullptr)
                    continue;
                EXPECT_NEAR(*high, adjoint.levels[j], 1e-15) << adjoint.labels[j];
                if (adjoint.factors[j] == XvaRiskFactor::Spot)
                    ++of_asset[adjoint.assets[j][0]];
                correlations += adjoint.factors[j] == XvaRiskFactor::CorrelationOfAssets;
                // Small: the estimator has a kink wherever a path's exposure
                // changes sign.
                const Real h = 2e-8 * std::max(std::abs(*high), 0.01);
                *high += h;
                *low -= h;
                const XvaValues x = values(up, adjoint.smoothing_widths), y = values(down, adjoint.smoothing_widths);
                for (std::size_t o = 0; o < kXvaOutputs; ++o)
                {
                    const Real bump = (x.values[o].value - y.values[o].value) / (2.0 * h);
                    EXPECT_NEAR(adjoint.risks[adjoint.index(static_cast<XvaOutput>(o), j)], bump,
                                2e-5 * std::abs(bump) + 1e-5 * std::abs(adjoint.values[o].value))
                        << adjoint.labels[j] << " of asset " << adjoint.assets[j][0] << ", output " << o;
                    compared += std::abs(bump) > 0.0;
                }
            }
            EXPECT_EQ(of_asset, (std::array<int, 3>{1, 1, 1}));
            EXPECT_EQ(correlations, 3);
            EXPECT_GT(compared, 90); // not a comparison of zeros
        }
    }

    TEST(MultiAssetXvaRisks, AtFixedMarketVolatilitiesTheRateMovesTheVolatilityOfEveryAsset)
    {
        const std::array<Time, 3> expiry{4.0, 5.0, 4.0};
        const std::array<Real, 3> quoted{0.24, 0.36, 0.18};
        const auto market = [&](Real sigma, const std::array<Real, 3> &vols)
        {
            Market m;
            m.sigma = sigma;
            const HullWhiteCurveModel still(m.a, kDeterministicRateVolatility, DiscountCurve(0.0));
            for (std::size_t k = 0; k < 3; ++k)
                m.assets[k].volatility = calibrated_fx_volatility(
                    rate(m), still, {0.0, m.assets[k].rate_correlation, 0.0}, expiry[k], vols[k]);
            return m;
        };
        const Market base = market(0.010, quoted);
        const MultiAssetHullWhiteModel mm = model(base);
        CrossCurrencyExposureEngine engine(mm);
        three_asset_book(engine);
        XvaRisks r = engine.xva_risks(settings(256), inputs(base));
        for (std::size_t k = 0; k < 3; ++k)
            fold_spot_volatility_calibration(r, mm.asset(k), expiry[k], quoted[k], k);

        const auto cva = [&](const Market &m)
        {
            const MultiAssetHullWhiteModel moved = model(m);
            CrossCurrencyExposureEngine e(moved);
            three_asset_book(e);
            XvaRiskInputs in = inputs(m);
            in.smoothing_widths = r.smoothing_widths;
            return e.xva_values(settings(256), in)[XvaOutput::Cva].value;
        };
        const Real h = 1e-7;
        for (std::size_t j = 0; j < r.factors.size(); ++j)
        {
            Real bump = 0.0;
            if (r.factors[j] == XvaRiskFactor::Sigma)
                bump = (cva(market(0.010 + h, quoted)) - cva(market(0.010 - h, quoted))) / (2.0 * h);
            else if (r.factors[j] == XvaRiskFactor::SpotVolatility)
            {
                std::array<Real, 3> up = quoted, down = quoted;
                up[r.assets[j][0]] += h;
                down[r.assets[j][0]] -= h;
                EXPECT_DOUBLE_EQ(r.levels[j], quoted[r.assets[j][0]]);
                bump = (cva(market(0.010, up)) - cva(market(0.010, down))) / (2.0 * h);
            }
            else
                continue;
            EXPECT_NEAR(r.risk(XvaOutput::Cva, j).value, bump, 1e-4 * std::abs(bump)) << r.labels[j];
        }
        // Another asset's quote is not this one's.
        EXPECT_THROW(fold_spot_volatility_calibration(r, mm.asset(1), expiry[0], quoted[0], 0), InvalidInput);
    }

    TEST(MultiAssetXvaRisks, TheEquityClassOfSaCvaIsTheOneOfBumpedRevaluations)
    {
        const std::array<Time, 3> expiry{4.0, 5.0, 4.0};
        const std::array<Real, 3> quoted{0.24, 0.36, 0.18};
        // The market with the spots and the market volatilities scaled.
        const auto market = [&](const std::array<Real, 3> &spots, const std::array<Real, 3> &vols)
        {
            Market m;
            const HullWhiteCurveModel still(m.a, kDeterministicRateVolatility, DiscountCurve(0.0));
            for (std::size_t k = 0; k < 3; ++k)
            {
                m.assets[k].spot *= spots[k];
                m.assets[k].volatility =
                    calibrated_fx_volatility(rate(m), still, {0.0, m.assets[k].rate_correlation, 0.0}, expiry[k],
                                             quoted[k] * vols[k]);
            }
            return m;
        };
        constexpr std::array<Real, 3> kept{1.0, 1.0, 1.0};
        const Market base = market(kept, kept);
        const MultiAssetHullWhiteModel mm = model(base);
        CrossCurrencyExposureEngine engine(mm);
        three_asset_book(engine);
        XvaRisks r = engine.xva_risks(settings(256), inputs(base));
        // σ_S of the model is not a volatility of the text.
        EXPECT_THROW(sa_cva_equity_sensitivities(r, {5, 5, 8}), InvalidInput);
        for (std::size_t k = 0; k < 3; ++k)
            fold_spot_volatility_calibration(r, mm.asset(k), expiry[k], quoted[k], k);
        EXPECT_THROW(sa_cva_equity_sensitivities(r, {5, 5}), InvalidInput);
        EXPECT_THROW(sa_cva_fx_sensitivity(r, "EUR"), InvalidInput);

        const auto cva = [&](const Market &m)
        {
            const MultiAssetHullWhiteModel moved = model(m);
            CrossCurrencyExposureEngine e(moved);
            three_asset_book(e);
            XvaRiskInputs in = inputs(m);
            in.smoothing_widths = r.smoothing_widths;
            return e.xva_values(settings(256), in)[XvaOutput::CvaUnilateral].value;
        };
        // Every name of `names` shifted together, spots or volatilities.
        const auto bump = [&](const std::vector<std::size_t> &names, bool spots)
        {
            constexpr Real h = 1e-7;
            std::array<Real, 3> up = kept, down = kept;
            for (const std::size_t k : names)
            {
                up[k] += h;
                down[k] -= h;
            }
            return (spots ? cva(market(up, kept)) - cva(market(down, kept))
                          : cva(market(kept, up)) - cva(market(kept, down))) /
                   (2.0 * h);
        };
        const auto capital = [&](const std::vector<int> &buckets)
        {
            sa_cva::Sensitivities s;
            s.equity = sa_cva_equity_sensitivities(r, buckets);
            return sa_cva::capital(s);
        };
        const auto near = [](Real x, Real hand)
        {
            EXPECT_GT(hand, 0.0);
            EXPECT_NEAR(x, hand, 2e-4 * hand);
        };
        const Real d0 = bump({0}, true), d1 = bump({1}, true), d2 = bump({2}, true);
        const Real v0 = bump({0}, false), v1 = bump({1}, false), v2 = bump({2}, false);

        // One bucket: the three names are one factor, at 70 % and 100 %.
        near(capital({11, 11, 11}).equity_delta, 0.70 * std::abs(bump({0, 1, 2}, true)));
        near(capital({11, 11, 11}).equity_vega, std::abs(bump({0, 1, 2}, false)));

        // Two names in bucket 5 (30 %, 78 %), one in bucket 8 (50 %, 78 %),
        // γ = 15 %.
        const Real a = 0.30 * bump({0, 1}, true), b = 0.50 * d2;
        near(capital({5, 5, 8}).equity_delta, std::sqrt(a * a + b * b + 2.0 * 0.15 * a * b));
        const Real va = 0.78 * bump({0, 1}, false), vb = 0.78 * v2;
        near(capital({5, 5, 8}).equity_vega, std::sqrt(va * va + vb * vb + 2.0 * 0.15 * va * vb));

        // Three buckets: 5, an index in 12 (15 %, 78 %; γ = 45 %) and the
        // other sector (70 %, 100 %; γ = 0).
        const Real x = 0.30 * d0, y = 0.70 * d1, z = 0.15 * d2;
        near(capital({5, 11, 12}).equity_delta, std::sqrt(x * x + y * y + z * z + 2.0 * 0.45 * x * z));
        const Real vx = 0.78 * v0, vy = v1, vz = 0.78 * v2;
        near(capital({5, 11, 12}).equity_vega, std::sqrt(vx * vx + vy * vy + vz * vz + 2.0 * 0.45 * vx * vz));

        // The two buckets are not what one alone gives, in either direction.
        EXPECT_GT(std::abs(capital({11, 11, 11}).equity_delta - capital({11, 11, 12}).equity_delta),
                  1e-3 * capital({11, 11, 11}).equity_delta);
    }

} // namespace quantModeling
