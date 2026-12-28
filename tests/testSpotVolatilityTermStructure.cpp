#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/xva_market_risks.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// blueprint/wp/23-xva.md §20 M1 (#154): the volatility of the exchange rate
// and of each share, constant by period, fitted expiry by expiry. The oracles
// are the model of one volatility on each period, Black's formula at the
// quoted volatility, a finite-difference scheme written here, and bumps.

namespace quantModeling
{
    namespace
    {
        using Quotes = std::vector<SpotVolatilityQuote>;
        using Correlations = CrossCurrencyHullWhiteModel::Correlations;

        const Quotes kFxQuotes{{0.25, 0.061}, {0.5, 0.066}, {1.0, 0.072}, {2.0, 0.080}, {5.0, 0.094}};
        /// Falling volatilities, whose variance still grows.
        const Quotes kShareQuotes{{0.3, 0.38}, {1.0, 0.30}, {2.2, 0.26}, {4.0, 0.245}};

        /// Everything an exchange-rate run depends on.
        struct FxMarket
        {
            Real a_d = 0.03, sigma_d = 0.010, a_f = 0.05, sigma_f = 0.008;
            Real rate_d = 0.040, rate_f = 0.025, spot = 1.10;
            Correlations rho{0.35, 0.25, -0.40};
            Quotes quotes = kFxQuotes;
        };
        HullWhiteCurveModel domestic(const FxMarket &m)
        {
            return HullWhiteCurveModel(m.a_d, m.sigma_d, DiscountCurve(m.rate_d));
        }
        HullWhiteCurveModel foreign(const FxMarket &m)
        {
            return HullWhiteCurveModel(m.a_f, m.sigma_f, DiscountCurve(m.rate_f));
        }
        CrossCurrencyHullWhiteModel with(const FxMarket &m, const SpotVolatility &volatility)
        {
            return CrossCurrencyHullWhiteModel(domestic(m), foreign(m), m.spot, volatility, m.rho);
        }
        CrossCurrencyHullWhiteModel fitted(const FxMarket &m)
        {
            return with(m, calibrated_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes));
        }

        /// Three shares, each with its own expiries.
        struct SharesMarket
        {
            Real a = 0.03, sigma = 0.010, rate = 0.04;
            std::array<Real, 3> spot{100.0, 50.0, 400.0}, yield{0.02, 0.0, 0.013}, rate_rho{0.30, -0.20, 0.10};
            std::array<Quotes, 3> quotes{kShareQuotes, Quotes{{0.5, 0.33}, {3.0, 0.36}}, Quotes{{2.0, 0.17}}};
            std::vector<Real> rho{1.0, 0.45, 0.70, 0.45, 1.0, 0.25, 0.70, 0.25, 1.0};
        };
        SpotVolatility share_volatility(const SharesMarket &m, std::size_t k)
        {
            return calibrated_spot_volatility(HullWhiteCurveModel(m.a, m.sigma, DiscountCurve(m.rate)),
                                              HullWhiteCurveModel(m.a, kDeterministicRateVolatility, DiscountCurve(0.0)),
                                              {0.0, m.rate_rho[k], 0.0}, m.quotes[k]);
        }
        MultiAssetHullWhiteModel with(const SharesMarket &m, const std::vector<SpotVolatility> &volatility)
        {
            std::vector<MultiAssetHullWhiteModel::Asset> assets;
            for (std::size_t k = 0; k < 3; ++k)
                assets.push_back({m.spot[k], m.yield[k], volatility[k], m.rate_rho[k]});
            return MultiAssetHullWhiteModel(HullWhiteCurveModel(m.a, m.sigma, DiscountCurve(m.rate)), assets, m.rho);
        }
        MultiAssetHullWhiteModel fitted(const SharesMarket &m)
        {
            return with(m, {share_volatility(m, 0), share_volatility(m, 1), share_volatility(m, 2)});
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

        XvaRiskInputs inputs(bool csa)
        {
            XvaRiskInputs in;
            if (csa)
            {
                Csa terms;
                terms.threshold_counterparty = 2.0;
                in.csa = terms;
                in.cashflows = MarginPeriodCashflows::Withheld;
            }
            in.counterparty = CreditCurve(0.03);
            in.own = CreditCurve(0.015);
            in.borrowing_spread = 0.004;
            in.lending_spread = 0.002;
            return in;
        }

        using Book = std::function<void(CrossCurrencyExposureEngine &)>;

        /// None of the periods' ends is a date of these trades.
        void fx_book(CrossCurrencyExposureEngine &engine)
        {
            engine.add(FXForward(1.15, 4.0, 100.0), -1.0);
            engine.add(option(1.15, 1.7, true, 150.0));
            engine.add(option(1.05, 3.1, false, 120.0), -1.0);
            engine.add(option(1.25, 6.0, true, 90.0));
            engine.add(CrossCurrencySwap(5.0, 50.0, 54.0, 0.025, 0.041, 1, false));
        }
        void share_book(CrossCurrencyExposureEngine &engine)
        {
            engine.add_domestic(make_swap(0.0, 5.0, 0.040, 1, 1, 400.0, true));
            engine.add_on_asset(0, option(105.0, 1.6, true, 3.0));
            engine.add_on_asset(0, option(95.0, 4.4, false, 4.0), -1.0);
            engine.add_on_asset(1, option(52.0, 2.7, true, 6.0));
            engine.add_on_asset(2, option(410.0, 2.3, true, 0.8), -1.0);
        }

        /// Undiscounted Black.
        Real black(Real forward, Real strike, Real deviation, bool call)
        {
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                        : strike * norm_cdf(-d2) - forward * norm_cdf(-d1);
        }

        /// Of the three increments of a transition: Σ L L'.
        std::array<std::array<Real, 3>, 3> covariance(const CrossCurrencyHullWhiteModel::Transition &t)
        {
            std::array<std::array<Real, 3>, 3> c{};
            for (std::size_t i = 0; i < 3; ++i)
                for (std::size_t j = 0; j < 3; ++j)
                    for (std::size_t k = 0; k < 3; ++k)
                        c[i][j] += t.cholesky[i][k] * t.cholesky[j][k];
            return c;
        }

        /// The largest gap over the dates between V(0) and
        /// E[D V + Σ D CF], in standard errors.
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

        template <class ModelT>
        XvaValues values(const ModelT &m, const Book &book, std::size_t paths, bool csa,
                         const std::vector<Real> &widths = {})
        {
            CrossCurrencyExposureEngine engine(m);
            book(engine);
            XvaRiskInputs in = inputs(csa);
            in.smoothing_widths = widths;
            return engine.xva_values(settings(paths), in);
        }
        template <class ModelT>
        XvaRisks risks(const ModelT &m, const Book &book, std::size_t paths, bool csa)
        {
            CrossCurrencyExposureEngine engine(m);
            book(engine);
            return engine.xva_risks(settings(paths), inputs(csa));
        }

        void expect_risk(const XvaRisks &r, std::size_t factor, const XvaValues &up, const XvaValues &down, Real h,
                         Real tolerance)
        {
            for (std::size_t o = 0; o < kXvaOutputs; ++o)
            {
                const Real bump = (up.values[o].value - down.values[o].value) / (2.0 * h);
                EXPECT_NEAR(r.risks[o * r.factors.size() + factor], bump,
                            tolerance * std::abs(bump) + 0.5 * tolerance * std::abs(r.values[o].value))
                    << r.labels[factor] << " at " << r.tenors[factor] << " of asset " << r.assets[factor][0]
                    << ", output " << o;
            }
        }
    } // namespace

    // ── The calibration ──────────────────────────────────────────────────────

    TEST(SpotVolatilityTermStructure, EveryExpiryIsRepriced)
    {
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel m = fitted(fx);
        ASSERT_EQ(m.spot_volatility().values().size(), fx.quotes.size());
        for (std::size_t k = 0; k < fx.quotes.size(); ++k)
        {
            const auto [T, vol] = fx.quotes[k];
            EXPECT_EQ(m.spot_volatility().ends()[k], T);
            EXPECT_NEAR(m.fx_implied_volatility(T), vol, 1e-10);
            // The price of the option itself.
            const auto trade = make_cross_currency_future_value(option(1.12, T, true, 1.0), m);
            const Real price = std::exp(-fx.rate_d * T) * black(m.forward_fx(T), 1.12, vol * std::sqrt(T), true);
            EXPECT_NEAR(trade->value_today(), price, 1e-10);
        }
        const SharesMarket shares;
        const MultiAssetHullWhiteModel mm = fitted(shares);
        for (std::size_t k = 0; k < 3; ++k)
            for (const auto &[T, vol] : shares.quotes[k])
                EXPECT_NEAR(mm.asset(k).fx_implied_volatility(T), vol, 1e-10) << k << ", " << T;
    }

    TEST(SpotVolatilityTermStructure, OneQuoteIsTheSingleVolatilityToTheBit)
    {
        const FxMarket m;
        for (const auto &[T, vol] : kFxQuotes)
        {
            const SpotVolatility one = calibrated_spot_volatility(domestic(m), foreign(m), m.rho, {{T, vol}});
            ASSERT_TRUE(one.constant());
            EXPECT_EQ(one.values().front(), calibrated_fx_volatility(domestic(m), foreign(m), m.rho, T, vol));
        }
    }

    TEST(SpotVolatilityTermStructure, AnExpiryThatNeedsANegativeVarianceIsReportedNotClipped)
    {
        // 12 % at one year is 0.0144 of variance; 8 % at two years, 0.0128.
        FxMarket m;
        m.quotes = {{0.5, 0.11}, {1.0, 0.12}, {2.0, 0.08}, {4.0, 0.11}};
        const SpotVolatilityFit fit = fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes);
        ASSERT_EQ(fit.left_out.size(), 1u);
        EXPECT_EQ(fit.left_out[0].quote.expiry, 2.0);
        EXPECT_GT(fit.left_out[0].lowest, 0.08);
        ASSERT_EQ(fit.fitted.size(), 3u);
        // The others are repriced, the last one over a period of three years.
        const CrossCurrencyHullWhiteModel model = with(m, fit.volatility);
        for (const auto &[T, vol] : fit.fitted)
            EXPECT_NEAR(model.fx_implied_volatility(T), vol, 1e-10);
        EXPECT_GT(model.fx_implied_volatility(2.0), fit.left_out[0].lowest);
        try
        {
            calibrated_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes);
            FAIL() << "a negative variance was accepted";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("expiry of 2 years"), std::string::npos) << e.what();
        }
        // The bound is the bound: just above it there is a volatility.
        const Real lowest = fit.left_out[0].lowest;
        m.quotes[2].volatility = lowest * (1.0 + 1e-6);
        EXPECT_TRUE(fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes).left_out.empty());
        m.quotes[2].volatility = lowest * (1.0 - 1e-6);
        EXPECT_EQ(fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes).left_out.size(), 1u);
        // The same with rates and correlations that leave no minimum inside.
        m.rho = {0.35, 0.25, 0.40};
        m.quotes[2].volatility = 0.08;
        const Real other = fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes).left_out.at(0).lowest;
        m.quotes[2].volatility = other * (1.0 + 1e-6);
        EXPECT_TRUE(fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes).left_out.empty());
        // Nothing fits: an error.
        m.quotes = {{10.0, 0.01}};
        EXPECT_THROW(fit_spot_volatility(domestic(m), foreign(m), m.rho, m.quotes), InvalidInput);
    }

    TEST(SpotVolatilityTermStructure, RefusesWhatIsNotAVolatility)
    {
        EXPECT_THROW(SpotVolatility(0.0), InvalidInput);
        EXPECT_THROW(SpotVolatility({1.0, 1.0}, {0.1, 0.1}), InvalidInput);
        EXPECT_THROW(SpotVolatility({0.0, 1.0}, {0.1, 0.1}), InvalidInput);
        EXPECT_THROW(SpotVolatility({1.0, 2.0}, {0.1, -0.1}), InvalidInput);
        EXPECT_THROW(SpotVolatility({1.0}, {0.1, 0.1}), InvalidInput);
        const FxMarket m;
        EXPECT_THROW(fit_spot_volatility(domestic(m), foreign(m), m.rho, {}), InvalidInput);
        EXPECT_THROW(fit_spot_volatility(domestic(m), foreign(m), m.rho, {{2.0, 0.1}, {1.0, 0.1}}), InvalidInput);
        // A formula of one number does not read the first of several.
        EXPECT_THROW(fitted(m).fx_volatility(), InvalidInput);
        const SpotVolatility v({1.0, 2.0}, {0.1, 0.2});
        EXPECT_EQ(v.at(0.0), 0.1);
        EXPECT_EQ(v.at(1.0), 0.1);
        EXPECT_EQ(v.at(1.5), 0.2);
        EXPECT_EQ(v.at(9.0), 0.2);
    }

    // ── The transitions ──────────────────────────────────────────────────────

    TEST(SpotVolatilityTermStructure, AStepIsTheStepsOfTheConstantModelsOfItsPeriods)
    {
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel m = fitted(fx);
        const Time T = 8.0;
        for (const auto &[s, t] : std::vector<std::pair<Time, Time>>{{0.0, 0.2}, {0.1, 0.6}, {0.3, 6.0}, {5.5, 8.0}})
        {
            std::array<std::array<Real, 3>, 3> c{};
            std::array<Real, 3> mean{};
            Real variance = 0.0;
            Time from = s;
            for (std::size_t k = 0; k < fx.quotes.size() && from < t; ++k)
            {
                const bool last = k + 1 == fx.quotes.size();
                if (!last && fx.quotes[k].expiry <= from)
                    continue;
                const Time to = last ? t : std::min(t, fx.quotes[k].expiry);
                const CrossCurrencyHullWhiteModel constant = with(fx, m.spot_volatility().values()[k]);
                const auto step = constant.transition(from, to, T);
                const std::array<Real, 3> decay{step.decay[0], step.decay[1], 1.0};
                const auto add = covariance(step);
                for (std::size_t i = 0; i < 3; ++i)
                {
                    mean[i] = decay[i] * mean[i] + step.drift[i];
                    for (std::size_t j = 0; j < 3; ++j)
                        c[i][j] = decay[i] * decay[j] * c[i][j] + add[i][j];
                }
                variance += constant.forward_variance(from, T) - constant.forward_variance(to, T);
                from = to;
            }
            const auto step = m.transition(s, t, T);
            const auto whole = covariance(step);
            for (std::size_t i = 0; i < 3; ++i)
            {
                EXPECT_NEAR(step.drift[i], mean[i], 1e-14) << s << " to " << t << ", " << i;
                for (std::size_t j = 0; j < 3; ++j)
                    EXPECT_NEAR(whole[i][j], c[i][j], 1e-14) << s << " to " << t << ", " << i << ", " << j;
            }
            EXPECT_NEAR(m.forward_variance(s, T) - m.forward_variance(t, T), variance, 1e-13);
        }
    }

    TEST(SpotVolatilityTermStructure, SharesWithDifferentPeriodsHaveTheCovarianceOfEachPiece)
    {
        const SharesMarket shares;
        const MultiAssetHullWhiteModel m = fitted(shares);
        const Time s = 0.2, t = 4.6, T = 6.0;
        std::vector<Time> cuts{s, t};
        for (const Quotes &q : shares.quotes)
            for (std::size_t e = 0; e + 1 < q.size(); ++e)
                cuts.push_back(q[e].expiry);
        std::sort(cuts.begin(), cuts.end());
        std::vector<Real> expected(9, 0.0);
        for (std::size_t c = 0; c + 1 < cuts.size(); ++c)
        {
            const Time middle = 0.5 * (cuts[c] + cuts[c + 1]);
            const MultiAssetHullWhiteModel constant =
                with(shares, {m.asset(0).spot_volatility().at(middle), m.asset(1).spot_volatility().at(middle),
                              m.asset(2).spot_volatility().at(middle)});
            for (std::size_t j = 0; j < 3; ++j)
                for (std::size_t k = 0; k < 3; ++k)
                    expected[j * 3 + k] += constant.forward_covariance(j, k, cuts[c], cuts[c + 1], T);
        }
        const MultiAssetHullWhiteModel::Transition step = m.transition(s, t, T);
        for (std::size_t j = 0; j < 3; ++j)
            for (std::size_t k = 0; k < 3; ++k)
            {
                EXPECT_NEAR(m.forward_covariance(j, k, s, t, T), expected[j * 3 + k], 1e-14) << j << ", " << k;
                // And the simulated step has it: what the rate explains, and
                // the residuals.
                Real c = step.assets[j].cholesky[2][0] * step.assets[k].cholesky[2][0];
                for (std::size_t i = 0; i <= std::min(j, k); ++i)
                    c += step.residual[j * 3 + i] * step.residual[k * 3 + i];
                EXPECT_NEAR(c, expected[j * 3 + k], 1e-13) << j << ", " << k;
            }
    }

    TEST(SpotVolatilityTermStructure, PeriodsOfOneVolatilityAreTheConstantModel)
    {
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel constant = with(fx, 0.09), split = with(fx, SpotVolatility({0.7, 2.3, 4.0}, {0.09, 0.09, 0.09}));
        const auto cube = [](const CrossCurrencyHullWhiteModel &m)
        {
            CrossCurrencyExposureEngine engine(m);
            fx_book(engine);
            return engine.simulate(settings(200));
        };
        const ExposurePaths a = cube(constant), b = cube(split);
        for (std::size_t k = 0; k < a.trade_values.size(); ++k)
            for (std::size_t i = 0; i < a.trade_values[k].size(); ++i)
                ASSERT_NEAR(a.trade_values[k][i], b.trade_values[k][i], 1e-10);
        // A constant one keeps its bits however it is given.
        const ExposurePaths c = cube(with(fx, SpotVolatility({3.0}, {0.09})));
        EXPECT_EQ(a.trade_values, c.trade_values);
    }

    // ── The simulation ───────────────────────────────────────────────────────

    TEST(SpotVolatilityTermStructure, TheSimulatedOptionOfEachExpiryIsBlacksAtItsQuote)
    {
        // The payment alone, on the paths: neither the closed form of the
        // engine nor its forward variance is read.
        const std::size_t N = 40000;
        const auto check = [&](const ExposurePaths &cube, std::size_t trade, Real price)
        {
            const std::size_t n = cube.dates();
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real paid = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                    paid += cube.discount_weight[p * n + i] * cube.trade_cashflows[trade][p * n + i];
                sum += paid;
                sum2 += paid * paid;
            }
            const Real mean = sum / N, error = std::sqrt((sum2 / N - mean * mean) / N);
            EXPECT_LT(error, 0.02 * price);
            EXPECT_NEAR(mean, price, 4.0 * error) << trade;
            EXPECT_LT(martingale_gap(cube, trade), 4.5) << trade;
        };
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel m = fitted(fx);
        CrossCurrencyExposureEngine engine(m);
        for (const auto &[T, vol] : fx.quotes)
            engine.add(option(m.forward_fx(T), T, true, 100.0));
        engine.add(FXForward(1.12, 5.0, 100.0));
        const ExposurePaths cube = engine.simulate(settings(N, true));
        for (std::size_t k = 0; k < fx.quotes.size(); ++k)
        {
            const auto [T, vol] = fx.quotes[k];
            const Real F = m.forward_fx(T);
            check(cube, k, 100.0 * std::exp(-fx.rate_d * T) * black(F, F, vol * std::sqrt(T), true));
        }
        EXPECT_LT(martingale_gap(cube, fx.quotes.size()), 4.5);

        const SharesMarket shares;
        const MultiAssetHullWhiteModel mm = fitted(shares);
        CrossCurrencyExposureEngine several(mm);
        std::vector<Real> prices;
        for (std::size_t k = 0; k < 3; ++k)
            for (const auto &[T, vol] : shares.quotes[k])
            {
                const Real F = mm.asset(k).forward_fx(T);
                several.add_on_asset(k, option(F, T, false, 1.0));
                prices.push_back(std::exp(-shares.rate * T) * black(F, F, vol * std::sqrt(T), false));
            }
        const ExposurePaths both = several.simulate(settings(N, true));
        for (std::size_t k = 0; k < prices.size(); ++k)
            check(both, k, prices[k]);
    }

    TEST(SpotVolatilityTermStructure, SharesWithDifferentPeriodsMoveTogetherAsTheModelSays)
    {
        const SharesMarket shares;
        const MultiAssetHullWhiteModel m = fitted(shares);
        CrossCurrencyExposureEngine engine(m);
        share_book(engine);
        CrossCurrencyScenarios scenarios;
        const std::size_t N = 40000;
        const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        const Time T = cube.times.back();
        const std::vector<Real> *spots[3] = {&scenarios.spot, &scenarios.other_spots[0], &scenarios.other_spots[1]};
        for (std::size_t j = 0; j < 3; ++j)
            for (std::size_t k = 0; k <= j; ++k)
            {
                const Real vj = m.forward_covariance(j, j, 0.0, T, T), vk = m.forward_covariance(k, k, 0.0, T, T);
                const Real c = m.forward_covariance(j, k, 0.0, T, T);
                Real sum = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                    sum += (std::log((*spots[j])[p * n + n - 1] / m.asset(j).forward_fx(T)) + 0.5 * vj) *
                           (std::log((*spots[k])[p * n + n - 1] / m.asset(k).forward_fx(T)) + 0.5 * vk);
                EXPECT_NEAR(sum / N, c, 4.0 * std::sqrt((vj * vk + c * c) / N)) << j << ", " << k;
            }
    }

    // ── What is built on it ──────────────────────────────────────────────────

    namespace
    {
        /// An American put on the dates given, the volatility changing with
        /// time, by Crank-Nicolson in the logarithm of the share: written
        /// here, it reads nothing of the engine.
        Real put_by_finite_differences(Real spot, Real strike, Real r, Real q, const SpotVolatility &volatility,
                                       const std::vector<Time> &dates)
        {
            const int M = 1200, steps_per_year = 400;
            const Real width = 2.5, dx = 2.0 * width / M;
            std::vector<Real> payoff(M + 1), v, a(M + 1), b(M + 1), c(M + 1), d(M + 1);
            for (int i = 0; i <= M; ++i)
                payoff[static_cast<std::size_t>(i)] = std::max(strike - spot * std::exp(-width + i * dx), 0.0);
            v = payoff;
            for (std::size_t k = dates.size(); k-- > 0;)
            {
                if (k + 1 < dates.size())
                    for (std::size_t i = 0; i < v.size(); ++i)
                        v[i] = std::max(v[i], payoff[i]);
                // Back to the date before, cut where the volatility changes.
                std::vector<Time> cuts{k == 0 ? 0.0 : dates[k - 1], dates[k]};
                for (const Time e : volatility.ends())
                    if (e > cuts.front() && e < dates[k])
                        cuts.push_back(e);
                std::sort(cuts.begin(), cuts.end());
                for (std::size_t j = cuts.size() - 1; j-- > 0;)
                {
                    const Real s = volatility.at(0.5 * (cuts[j] + cuts[j + 1]));
                    const int steps = std::max(4, static_cast<int>(std::ceil((cuts[j + 1] - cuts[j]) * steps_per_year)));
                    const Real h = (cuts[j + 1] - cuts[j]) / steps;
                    const Real diffusion = 0.5 * s * s / (dx * dx), drift = 0.5 * (r - q - 0.5 * s * s) / dx;
                    const Real down = diffusion - drift, up = diffusion + drift, middle = -2.0 * diffusion - r;
                    for (int n = 0; n < steps; ++n)
                    {
                        // Two implicit half-steps first: the payoff has a kink.
                        const int parts = n < 2 ? 2 : 1;
                        const Real theta = n < 2 ? 1.0 : 0.5, dt = h / parts;
                        for (int part = 0; part < parts; ++part)
                        {
                            for (std::size_t i = 1; i < v.size() - 1; ++i)
                            {
                                a[i] = -theta * dt * down;
                                b[i] = 1.0 - theta * dt * middle;
                                c[i] = -theta * dt * up;
                                d[i] = v[i] + (1.0 - theta) * dt * (down * v[i - 1] + middle * v[i] + up * v[i + 1]);
                            }
                            b[0] = b.back() = 1.0;
                            a[0] = c[0] = a.back() = c.back() = 0.0;
                            d[0] = v[0] * std::exp(-r * dt); // deep in the money, the strike dominates
                            d.back() = 0.0;
                            for (std::size_t i = 1; i < v.size(); ++i)
                            {
                                const Real w = a[i] / b[i - 1];
                                b[i] -= w * c[i - 1];
                                d[i] -= w * d[i - 1];
                            }
                            v.back() = d.back() / b.back();
                            for (std::size_t i = v.size() - 1; i-- > 0;)
                                v[i] = (d[i] - c[i] * v[i + 1]) / b[i];
                        }
                    }
                }
            }
            return v[static_cast<std::size_t>(M / 2)];
        }
    } // namespace

    TEST(SpotVolatilityTermStructure, AnAmericanIsTheFiniteDifferencePriceWithTheSamePeriods)
    {
        const Real r = 0.05, q = 0.01, K = 110.0;
        const Time T = 2.0;
        const HullWhiteCurveModel still(0.05, 1e-7, DiscountCurve(r));
        // Nearly all the variance after the first half-year: waiting for it
        // is worth more than the same variance spread evenly.
        const Quotes quotes{{0.5, 0.10}, {T, 0.28}};
        const SpotVolatility volatility = calibrated_spot_volatility(
            still, HullWhiteCurveModel(0.05, kDeterministicRateVolatility, DiscountCurve(q)), {0.0, 0.3, 0.0}, quotes);
        const auto simulated = [&](const SpotVolatility &v, ExposurePaths &cube)
        {
            const CrossCurrencyHullWhiteModel m = make_asset_model(still, 100.0, q, v, 0.3);
            CrossCurrencyExposureEngine engine(m);
            engine.add(VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Put, K),
                                     std::make_shared<AmericanExercise>(T), 1.0));
            engine.add(option(K, T, false, 1.0));
            cube = engine.simulate(settings(20000, true));
        };
        ExposurePaths cube, flat;
        simulated(volatility, cube);
        simulated(SpotVolatility(0.28), flat);
        const Real error = cube.trade_values_today_error[0];
        const Real exact = put_by_finite_differences(100.0, K, r, q, volatility, cube.times);
        const Real exact_flat = put_by_finite_differences(100.0, K, r, q, SpotVolatility(0.28), cube.times);
        EXPECT_NEAR(cube.trade_values_today[0], exact, 4.0 * error + 1e-3 * exact);
        EXPECT_NEAR(flat.trade_values_today[0], exact_flat, 4.0 * flat.trade_values_today_error[0] + 1e-3 * exact_flat);
        // The same European, not the same American.
        EXPECT_NEAR(cube.trade_values_today[1], flat.trade_values_today[1], 1e-5); // the rate moves by 1e-7
        EXPECT_GT(std::abs(exact - exact_flat), 5e-3 * exact);
        EXPECT_LT(martingale_gap(cube, 0), 4.5);
    }

    TEST(SpotVolatilityTermStructure, AForwardThatJumpsAtDefaultIsBlacksFormulaOnTheVarianceSoFar)
    {
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel m = fitted(fx);
        const Time T = 4.0;
        const Real K = 1.15, J = -0.2, N = 100.0, F = m.forward_fx(T);
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(K, T, N), -1.0); // the bank sold the euros
        ExposureSimulationSettings s = settings(20000, true);
        const CreditCurve counterparty(0.03);
        s.jump_at_default = JumpAtDefault{{J}, counterparty, true};
        const ExposurePaths cube = engine.simulate(s);
        XvaInputs in;
        in.counterparty = counterparty;
        in.own = CreditCurve(0.01);
        const XvaReport report = xva_report(cube, in);
        ASSERT_TRUE(report.exposure_at_default);
        for (std::size_t i = 0; i + 1 < cube.dates(); ++i)
        {
            const Time t = cube.times[i];
            const Real moved = F * std::pow(counterparty.survival(t), J) * (1.0 + J);
            const Real deviation = std::sqrt(m.forward_variance(0.0, T) - m.forward_variance(t, T));
            const Real exact = N * m.domestic().discount().discount(T) * black(moved, K, deviation, false);
            // The put's payoff is bounded by the strike: its deviation by the forward's.
            const Real error = N * moved * deviation * 1.2 / std::sqrt(20000.0);
            EXPECT_NEAR(report.exposure_at_default->discounted_ee[i], exact, 4.0 * error + 1e-9) << t;
        }
    }

    // ── The sensitivities ────────────────────────────────────────────────────

    TEST(SpotVolatilityTermStructure, TheAdjointRunHasThePricingEnginesValues)
    {
        const FxMarket fx;
        const SharesMarket shares;
        const CrossCurrencyHullWhiteModel one = fitted(fx);
        const MultiAssetHullWhiteModel several = fitted(shares);
        const auto check = [&](const auto &m, const Book &book, bool csa)
        {
            const XvaRiskInputs in = inputs(csa);
            const XvaValues direct = values(m, book, 1500, csa);
            CrossCurrencyExposureEngine engine(m);
            book(engine);
            ExposureSimulationSettings s = settings(1500, true);
            if (csa)
                s.grid.margin_period_of_risk = in.csa->margin_period_of_risk;
            const ExposurePaths cube = engine.simulate(s);
            CollateralSettings collateral;
            collateral.cashflows = in.cashflows;
            const ExposureProfile profile =
                csa ? exposure_profile(collateralise(cube, *in.csa, {}, collateral)) : exposure_profile(cube);
            const Real cva = cva_bilateral(profile, in.counterparty, in.own, in.lgd_counterparty);
            const Real benefit = dva(profile, in.counterparty, in.own, in.lgd_own);
            EXPECT_LT(cva, 0.0);
            EXPECT_NEAR(direct[XvaOutput::Cva].value, cva, 1e-9 * std::abs(cva));
            EXPECT_NEAR(direct[XvaOutput::Dva].value, benefit, 1e-9 * std::abs(benefit));
        };
        for (const bool csa : {false, true})
        {
            check(one, fx_book, csa);
            check(several, share_book, csa);
        }
    }

    TEST(SpotVolatilityTermStructure, EveryAdjointSensitivityToTheModelIsTheBump)
    {
        // The volatility of each period, and what the periods' integrals
        // hold beside it: both rates' σ and the correlations.
        const FxMarket fx;
        const SpotVolatility base = fitted(fx).spot_volatility();
        for (const bool csa : {false, true})
        {
            const XvaRisks r = risks(with(fx, base), fx_book, 256, csa);
            std::size_t period = 0;
            for (std::size_t j = 0; j < r.factors.size(); ++j)
            {
                const auto moved = [&](Real h)
                {
                    FxMarket m = fx;
                    std::vector<Real> v = base.values();
                    switch (r.factors[j])
                    {
                        case XvaRiskFactor::SpotVolatility:
                            v[period] += h;
                            break;
                        case XvaRiskFactor::Sigma:
                            m.sigma_d += h;
                            break;
                        case XvaRiskFactor::ForeignSigma:
                            m.sigma_f += h;
                            break;
                        case XvaRiskFactor::CorrelationDomesticSpot:
                            m.rho.domestic_fx += h;
                            break;
                        case XvaRiskFactor::CorrelationForeignSpot:
                            m.rho.foreign_fx += h;
                            break;
                        default:
                            m.spot += h;
                    }
                    return values(with(m, SpotVolatility(base.ends(), v)), fx_book, 256, csa, r.smoothing_widths);
                };
                const bool volatility = r.factors[j] == XvaRiskFactor::SpotVolatility;
                if (!volatility && r.factors[j] != XvaRiskFactor::Sigma && r.factors[j] != XvaRiskFactor::ForeignSigma &&
                    r.factors[j] != XvaRiskFactor::CorrelationDomesticSpot &&
                    r.factors[j] != XvaRiskFactor::CorrelationForeignSpot && r.factors[j] != XvaRiskFactor::Spot)
                    continue;
                if (volatility)
                {
                    EXPECT_EQ(r.levels[j], base.values()[period]);
                    EXPECT_EQ(r.tenors[j], base.ends()[period]);
                }
                const Real h = 2e-8 * std::max(std::abs(r.levels[j]), 0.01);
                expect_risk(r, j, moved(h), moved(-h), h, 2e-5);
                period += volatility;
            }
            EXPECT_EQ(period, base.values().size());
        }
    }

    TEST(SpotVolatilityTermStructure, OfSeveralSharesEveryVolatilityAndCorrelationIsTheBump)
    {
        const SharesMarket shares;
        const std::vector<SpotVolatility> base{share_volatility(shares, 0), share_volatility(shares, 1),
                                               share_volatility(shares, 2)};
        const XvaRisks r = risks(with(shares, base), share_book, 256, true);
        std::array<std::size_t, 3> period{};
        int pairs = 0;
        for (std::size_t j = 0; j < r.factors.size(); ++j)
        {
            const std::size_t k = r.assets[j][0], other = r.assets[j][1];
            const bool volatility = r.factors[j] == XvaRiskFactor::SpotVolatility;
            const bool pair = r.factors[j] == XvaRiskFactor::CorrelationOfAssets;
            const bool with_rate = r.factors[j] == XvaRiskFactor::CorrelationDomesticSpot;
            if (!volatility && !pair && !with_rate && r.factors[j] != XvaRiskFactor::Sigma)
                continue;
            const auto moved = [&](Real h)
            {
                SharesMarket m = shares;
                std::vector<SpotVolatility> v = base;
                if (volatility)
                {
                    std::vector<Real> x = base[k].values();
                    x[period[k]] += h;
                    v[k] = SpotVolatility(base[k].ends(), x);
                }
                else if (pair)
                    m.rho[k * 3 + other] = m.rho[other * 3 + k] = m.rho[k * 3 + other] + h;
                else if (with_rate)
                    m.rate_rho[k] += h;
                else
                    m.sigma += h;
                return values(with(m, v), share_book, 256, true, r.smoothing_widths);
            };
            const Real h = 2e-8 * std::max(std::abs(r.levels[j]), 0.01);
            expect_risk(r, j, moved(h), moved(-h), h, 2e-5);
            if (volatility)
                ++period[k];
            pairs += pair;
        }
        EXPECT_EQ(period, (std::array<std::size_t, 3>{4, 2, 1}));
        EXPECT_EQ(pairs, 3);
    }

    TEST(SpotVolatilityTermStructure, AQuoteRiskIsRecalibrateAndReprice)
    {
        const FxMarket fx;
        const CrossCurrencyHullWhiteModel m = fitted(fx);
        XvaRisks r = risks(m, fx_book, 256, false);
        // One quote for five periods, or quotes at other expiries: refused.
        EXPECT_THROW(fold_spot_volatility_calibration(r, m, 5.0, 0.094), InvalidInput);
        Quotes elsewhere = fx.quotes;
        elsewhere[1].expiry = 0.6;
        EXPECT_THROW(fold_spot_volatility_calibration(r, m, elsewhere), InvalidInput);
        // σ_S of the model is not a volatility of the text.
        EXPECT_THROW(sa_cva_fx_sensitivity(r, "EUR"), InvalidInput);
        fold_spot_volatility_calibration(r, m, fx.quotes);

        const auto at = [&](const std::function<void(FxMarket &, Real)> &bump, Real h)
        {
            FxMarket moved = fx;
            bump(moved, h);
            return values(fitted(moved), fx_book, 256, false, r.smoothing_widths);
        };
        const Real h = 1e-8;
        std::size_t quote = 0;
        for (std::size_t j = 0; j < r.factors.size(); ++j)
        {
            std::function<void(FxMarket &, Real)> bump;
            switch (r.factors[j])
            {
                case XvaRiskFactor::SpotVolatility:
                    EXPECT_EQ(r.tenors[j], fx.quotes[quote].expiry);
                    EXPECT_EQ(r.levels[j], fx.quotes[quote].volatility);
                    bump = [quote](FxMarket &x, Real by)
                    { x.quotes[quote].volatility += by; };
                    ++quote;
                    break;
                case XvaRiskFactor::Sigma:
                    bump = [](FxMarket &x, Real by)
                    { x.sigma_d += by; };
                    break;
                case XvaRiskFactor::ForeignSigma:
                    bump = [](FxMarket &x, Real by)
                    { x.sigma_f += by; };
                    break;
                case XvaRiskFactor::MeanReversion:
                    bump = [](FxMarket &x, Real by)
                    { x.a_d += by; };
                    break;
                case XvaRiskFactor::CorrelationForeignSpot:
                    bump = [](FxMarket &x, Real by)
                    { x.rho.foreign_fx += by; };
                    break;
                case XvaRiskFactor::CorrelationDomesticForeign:
                    bump = [](FxMarket &x, Real by)
                    { x.rho.domestic_foreign += by; };
                    break;
                default:
                    continue;
            }
            expect_risk(r, j, at(bump, h), at(bump, -h), h, 1e-4);
        }
        EXPECT_EQ(quote, fx.quotes.size());

        // MAR50.62: every volatility up by the same relative amount, once.
        const auto relative = [](FxMarket &x, Real by)
        {
            for (SpotVolatilityQuote &q : x.quotes)
                q.volatility *= 1.0 + by;
        };
        const Real step = 1e-7;
        const Real shift = (at(relative, step)[XvaOutput::CvaUnilateral].value -
                            at(relative, -step)[XvaOutput::CvaUnilateral].value) /
                           (2.0 * step);
        const sa_cva::FxSensitivity fx_class = sa_cva_fx_sensitivity(r, "EUR");
        EXPECT_LT(shift, 0.0);
        EXPECT_NEAR(fx_class.vega, shift, 1e-4 * std::abs(shift));
    }

    TEST(SpotVolatilityTermStructure, TheEquityVegaMovesEveryQuoteOfAShareTogether)
    {
        const SharesMarket shares;
        const MultiAssetHullWhiteModel m = fitted(shares);
        XvaRisks r = risks(m, share_book, 256, false);
        for (std::size_t k = 0; k < 3; ++k)
            fold_spot_volatility_calibration(r, m.asset(k), shares.quotes[k], k);
        const std::vector<sa_cva::EquitySensitivity> equity = sa_cva_equity_sensitivities(r, {5, 5, 8});
        for (std::size_t k = 0; k < 3; ++k)
        {
            const auto at = [&](Real by)
            {
                SharesMarket moved = shares;
                for (SpotVolatilityQuote &q : moved.quotes[k])
                    q.volatility *= 1.0 + by;
                return values(fitted(moved), share_book, 256, false, r.smoothing_widths)[XvaOutput::CvaUnilateral].value;
            };
            const Real step = 1e-7, shift = (at(step) - at(-step)) / (2.0 * step);
            EXPECT_GT(std::abs(shift), 0.0);
            EXPECT_NEAR(equity[k].vega, shift, 1e-4 * std::abs(shift)) << k;
        }
    }

} // namespace quantModeling
