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
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

// blueprint/wp/23-xva.md, "A second currency and shares in one netting set"
// (issue #173): the exchange rate is asset 0 of the multi-asset model, with a
// foreign rate that moves. The trades in euros keep the paths of the
// two-currency engine to the bit; the shares keep their law and are
// correlated with the euro rate and with the exchange rate.

namespace quantModeling
{
    namespace
    {
        /// MultiAssetHullWhiteModel::Asset with a volatility that is a number,
        /// so that it can be bumped.
        struct Share
        {
            Real spot, dividend_yield, volatility, rate_correlation;
            operator MultiAssetHullWhiteModel::Asset() const
            {
                return {spot, dividend_yield, volatility, rate_correlation};
            }
        };

        /// Everything a run depends on, so that any of it can be bumped.
        struct Market
        {
            std::vector<Time> pillars{1.0, 2.0, 5.0, 10.0};
            std::vector<Real> zero_d{0.038, 0.040, 0.042, 0.043}, zero_f{0.021, 0.023, 0.026, 0.028};
            Real a_d = 0.03, sigma_d = 0.010, a_f = 0.05, sigma_f = 0.009;
            Real fx = 1.12, fx_vol = 0.09, rho_df = 0.60, rho_ds = -0.20, rho_fs = 0.25;
            std::vector<Share> shares{{100.0, 0.02, 0.22, 0.30}, {50.0, 0.00, 0.35, -0.20}};
            /// Of each share with the euro rate.
            std::vector<Real> rho_foreign{0.35, -0.15};
            /// Pairs (fx, 0), (fx, 1), (0, 1), as XvaRisks::assets numbers them.
            std::vector<Real> rho{0.40, 0.15, 0.45};
            Real hazard_c = 0.03, hazard_i = 0.015;
            Real lgd_c = 0.6, lgd_i = 0.55, spread_b = 0.004, spread_l = 0.002;
        };

        DiscountCurve curve(const std::vector<Time> &t, const std::vector<Real> &zero)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < t.size(); ++k)
                dfs.push_back(std::exp(-zero[k] * t[k]));
            return DiscountCurve(t, dfs, CurveExtrapolation::FlatForward);
        }

        CrossCurrencyHullWhiteModel currencies(const Market &m)
        {
            return CrossCurrencyHullWhiteModel(HullWhiteCurveModel(m.a_d, m.sigma_d, curve(m.pillars, m.zero_d)),
                                               HullWhiteCurveModel(m.a_f, m.sigma_f, curve(m.pillars, m.zero_f)),
                                               m.fx, m.fx_vol, {m.rho_df, m.rho_ds, m.rho_fs});
        }

        /// The second currency and the first `count` shares.
        MultiAssetHullWhiteModel model(const Market &m, std::size_t count = 2)
        {
            const std::size_t n = count + 1;
            std::vector<Real> matrix(n * n, 1.0);
            for (std::size_t k = 1; k < n; ++k)
                for (std::size_t j = 0; j < k; ++j)
                    matrix[j * n + k] = matrix[k * n + j] = m.rho[k * (k - 1) / 2 + j];
            const auto end = static_cast<std::ptrdiff_t>(count);
            return MultiAssetHullWhiteModel(currencies(m), std::vector<MultiAssetHullWhiteModel::Asset>(m.shares.begin(), m.shares.begin() + end),
                                            {m.rho_foreign.begin(), m.rho_foreign.begin() + end}, matrix);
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

        /// Every trade the two-currency engine takes, one of each kind.
        void currency_book(CrossCurrencyExposureEngine &engine)
        {
            engine.add_domestic(make_swap(0.0, 5.0, 0.040, 1, 1, 400.0, true));
            engine.add_domestic(Swaption{make_swap(1.0, 4.0, 0.042, 1, 1, 300.0, false), 1.0});
            engine.add(FXForward(1.10, 3.0, 300.0));
            engine.add(CrossCurrencySwap(5.0, 200.0, 224.0, 0.026, 0.041, 1, false));
            engine.add_foreign(make_swap(0.0, 4.0, 0.025, 1, 1, 500.0, false));
            engine.add_foreign(Swaption{make_swap(2.0, 3.0, 0.027, 1, 1, 400.0, true), 2.0});
            engine.add(option(1.15, 2.0, true, 250.0)); // on the exchange rate
        }

        /// The same with options on both shares, bought and sold, on dates the
        /// grid already has.
        void mixed_book(CrossCurrencyExposureEngine &engine)
        {
            currency_book(engine);
            engine.add_on_asset(1, option(105.0, 2.0, true, 3.0));
            engine.add_on_asset(2, option(52.0, 3.0, true, 6.0), -1.0);
            engine.add_on_asset(1, option(95.0, 4.0, false, 4.0), -1.0);
            engine.add_on_asset(2, option(45.0, 5.0, false, 5.0));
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

        /// The cube of one trade alone, for its stand-alone figures.
        ExposurePaths only(const ExposurePaths &cube, std::size_t k)
        {
            ExposurePaths one = cube;
            one.trade_values = {cube.trade_values[k]};
            one.trade_values_today = {cube.trade_values_today[k]};
            one.trade_values_today_error = {0.0};
            one.trade_cashflows.clear();
            return one;
        }

        /// ∫_0^T e^{-a (T - u)} du.
        Real decay(Real a, Time T)
        {
            return -std::expm1(-a * T) / a;
        }

        /// Undiscounted Margrabe (1978): the option to receive `f`, giving `g`.
        Real exchange_option(Real f, Real g, Real variance)
        {
            const Real sd = std::sqrt(variance);
            const Real d1 = std::log(f / g) / sd + 0.5 * sd;
            return f * norm_cdf(d1) - g * norm_cdf(d1 - sd);
        }
    } // namespace

    // ── What does not change ─────────────────────────────────────────────────

    TEST(CurrencyAndShares, WithoutAShareTheRunIsThatOfTwoCurrenciesBitForBit)
    {
        const Market m;
        const MultiAssetHullWhiteModel joint = model(m, 0);
        const CrossCurrencyHullWhiteModel two = currencies(m);
        CrossCurrencyExposureEngine with(joint), without(two);
        currency_book(with);
        currency_book(without);
        const ExposurePaths x = with.simulate(settings(500, true)), y = without.simulate(settings(500, true));
        EXPECT_EQ(x.times, y.times);
        EXPECT_EQ(x.trade_values, y.trade_values);
        EXPECT_EQ(x.trade_cashflows, y.trade_cashflows);
        EXPECT_EQ(x.discount_weight, y.discount_weight);
        EXPECT_EQ(x.trade_values_today, y.trade_values_today);
        const XvaRisks r = with.xva_risks(settings(256), inputs(m, true));
        const XvaRisks s = without.xva_risks(settings(256), inputs(m, true));
        EXPECT_EQ(r.factors, s.factors);
        EXPECT_EQ(r.labels, s.labels);
        EXPECT_EQ(r.batch_risks, s.batch_risks);
    }

    TEST(CurrencyAndShares, TheSharesChangeNoTradeOfTheTwoCurrenciesOnAnyPath)
    {
        const Market m;
        const MultiAssetHullWhiteModel joint = model(m);
        const CrossCurrencyHullWhiteModel two = currencies(m);
        CrossCurrencyExposureEngine with(joint), without(two);
        mixed_book(with);
        currency_book(without);
        const ExposurePaths x = with.simulate(settings(400)), y = without.simulate(settings(400));
        ASSERT_EQ(x.times, y.times);
        EXPECT_EQ(x.discount_weight, y.discount_weight);
        const CreditCurve c(m.hazard_c);
        for (std::size_t k = 0; k < y.trade_values.size(); ++k)
        {
            EXPECT_EQ(x.trade_values[k], y.trade_values[k]) << "trade " << k;
            EXPECT_EQ(x.trade_values_today[k], y.trade_values_today[k]);
            EXPECT_EQ(cva_unilateral(exposure_profile(only(x, k)), c, m.lgd_c),
                      cva_unilateral(exposure_profile(only(y, k)), c, m.lgd_c));
        }
    }

    TEST(CurrencyAndShares, AShareKeepsItsPriceAndItsStandaloneExposure)
    {
        // Next to the euro a share takes other draws: today's values are the
        // same closed forms, a bought option's discounted exposure is its price
        // at every date before its expiry, and a second share changes nothing.
        const Market m;
        const MultiAssetHullWhiteModel joint = model(m), one = model(m, 1);
        const MultiAssetHullWhiteModel shares(currencies(m).domestic(), std::vector<MultiAssetHullWhiteModel::Asset>(m.shares.begin(), m.shares.end()), {1.0, m.rho[2], m.rho[2], 1.0});
        CrossCurrencyExposureEngine with(joint), alone(shares), first(one);
        for (CrossCurrencyExposureEngine *e : {&with, &first})
        {
            e->add(FXForward(1.10, 5.0, 300.0));
            e->add_on_asset(1, option(105.0, 4.0, true, 3.0));
        }
        with.add_on_asset(2, option(45.0, 5.0, false, 5.0));
        alone.add_on_asset(0, option(105.0, 4.0, true, 3.0));
        alone.add_on_asset(1, option(45.0, 5.0, false, 5.0));
        const ExposurePaths x = with.simulate(settings(20000)), y = alone.simulate(settings(10));
        EXPECT_EQ(x.trade_values_today[1], y.trade_values_today[0]);
        EXPECT_EQ(x.trade_values_today[2], y.trade_values_today[1]);
        const ExposurePaths z = first.simulate(settings(20000));
        EXPECT_EQ(x.trade_values[0], z.trade_values[0]);
        EXPECT_EQ(x.trade_values[1], z.trade_values[1]);
        for (const std::size_t k : {1u, 2u})
        {
            const ExposureStatistics p = exposure_statistics(only(x, k));
            for (std::size_t i = 0; i < x.times.size() && x.times[i] < 3.9; ++i)
                EXPECT_NEAR(p.discounted_ee[i], x.trade_values_today[k], 4.5 * p.discounted_ee_error[i])
                    << "trade " << k << ", date " << x.times[i];
        }
    }

    // ── The joint law ────────────────────────────────────────────────────────

    TEST(CurrencyAndSharesModel, TheCovariancesAreTheirClosedForms)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m);
        const Time T = 7.0;
        const Real ed = decay(m.a_d, T), ef = decay(m.a_f, T), both = decay(m.a_d + m.a_f, T);
        const Real g_d = (T - ed) / m.a_d, g_f = (T - ef) / m.a_f, g_df = (T - ed - ef + both) / (m.a_d * m.a_f);
        const Real g_dd = (T - 2.0 * ed + decay(2.0 * m.a_d, T)) / (m.a_d * m.a_d);
        for (std::size_t k = 1; k < 3; ++k)
        {
            const auto &s = m.shares[k - 1];
            const Real rho_f = m.rho_foreign[k - 1], rho_fx = m.rho[k * (k - 1) / 2];
            // (σ_S dW_S − σ_f G_f dW_f + σ_d G_d dW_d) (σ_k dW_k + σ_d G_d dW_d)
            const Real closed = rho_fx * m.fx_vol * s.volatility * T +
                                m.sigma_d * g_d * (m.rho_ds * m.fx_vol + s.rate_correlation * s.volatility) +
                                m.sigma_d * m.sigma_d * g_dd -
                                m.sigma_f * (rho_f * s.volatility * g_f + m.rho_df * m.sigma_d * g_df);
            EXPECT_NEAR(mm.forward_covariance(0, k, 0.0, T, T), closed, 1e-13);
            EXPECT_EQ(mm.forward_covariance(k, 0, 0.0, T, T), mm.forward_covariance(0, k, 0.0, T, T));
            EXPECT_NEAR(mm.forward_covariance(0, k, 0.0, 2.5, T) + mm.forward_covariance(0, k, 2.5, T, T), closed,
                        1e-13);
            const Real with_rate =
                m.sigma_f * (rho_f * s.volatility * ef + m.rho_df * m.sigma_d * (ef - both) / m.a_d);
            EXPECT_NEAR(mm.foreign_rate_covariance(k, 0.0, T, T), with_rate, 1e-14);
        }
        EXPECT_NEAR(mm.forward_covariance(0, 0, 0.0, T, T), currencies(m).forward_variance(0.0, T), 1e-15);
    }

    TEST(CurrencyAndSharesModel, TheStepsGiveEveryCovarianceBack)
    {
        const MultiAssetHullWhiteModel mm = model(Market{});
        const Time s = 1.0, t = 1.7, T = 6.0;
        const MultiAssetHullWhiteModel::Transition step = mm.transition(s, t, T);
        ASSERT_EQ(step.foreign_loading.size(), 3u);
        EXPECT_EQ(step.foreign_loading[0], 0.0);
        const auto &rates = step.assets[0].cholesky;
        // What the normal of the foreign rate does to each price.
        const std::array<Real, 3> foreign{rates[2][1], step.foreign_loading[1], step.foreign_loading[2]};
        for (std::size_t j = 0; j < 3; ++j)
        {
            for (std::size_t k = 0; k <= j; ++k)
            {
                Real c = step.assets[j].cholesky[2][0] * step.assets[k].cholesky[2][0] + foreign[j] * foreign[k];
                for (std::size_t i = 0; i <= k; ++i)
                    c += step.residual[j * 3 + i] * step.residual[k * 3 + i];
                EXPECT_NEAR(c, mm.forward_covariance(j, k, s, t, T), 1e-14) << j << ", " << k;
            }
            if (j > 0)
            {
                EXPECT_NEAR(rates[1][0] * step.assets[j].cholesky[2][0] + rates[1][1] * foreign[j],
                            mm.foreign_rate_covariance(j, s, t, T), 1e-15);
            }
        }
    }

    TEST(CurrencyAndShares, TheFactorsHaveTheirJointLawAtTheHorizon)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m);
        CrossCurrencyExposureEngine engine(mm);
        mixed_book(engine);
        CrossCurrencyScenarios scenarios;
        const std::size_t N = 40000;
        const ExposurePaths cube = engine.simulate(settings(N), nullptr, &scenarios);
        const std::size_t n = cube.dates();
        const Time T = cube.times.back();
        ASSERT_EQ(scenarios.other_spots.size(), 2u);
        // The foreign rate, then ln S / F of the exchange rate and the shares.
        const auto factor = [&](std::size_t k, std::size_t p)
        {
            const std::size_t at = p * n + n - 1;
            if (k == 0)
                return scenarios.foreign[at];
            const Real spot = k == 1 ? scenarios.spot[at] : scenarios.other_spots[k - 2][at];
            return std::log(spot / mm.asset(k - 1).forward_fx(T));
        };
        std::array<Real, 4> mean{}, variance{};
        for (std::size_t k = 0; k < 4; ++k)
        {
            for (std::size_t p = 0; p < N; ++p)
                mean[k] += factor(k, p) / static_cast<Real>(N);
            variance[k] = k == 0 ? m.sigma_f * m.sigma_f * decay(2.0 * m.a_f, T)
                                 : mm.forward_covariance(k - 1, k - 1, 0.0, T, T);
        }
        const auto error = [N](Real v)
        { return 4.0 * std::sqrt(v / static_cast<Real>(N)); };
        for (std::size_t k = 1; k < 4; ++k)
            EXPECT_NEAR(mean[k], -0.5 * variance[k], error(variance[k]));
        for (std::size_t j = 0; j < 4; ++j)
            for (std::size_t k = std::max<std::size_t>(j, 2); k < 4; ++k)
            {
                const Real c = j == 0 ? mm.foreign_rate_covariance(k - 1, 0.0, T, T)
                                      : mm.forward_covariance(j - 1, k - 1, 0.0, T, T);
                Real sum = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                    sum += (factor(j, p) - mean[j]) * (factor(k, p) - mean[k]);
                EXPECT_NEAR(sum / static_cast<Real>(N), c, error(variance[j] * variance[k] + c * c))
                    << j << ", " << k;
            }
    }

    TEST(CurrencyAndShares, EveryTradeIsAMartingaleOnceItsFlowsArePutBack)
    {
        const MultiAssetHullWhiteModel mm = model(Market{});
        CrossCurrencyExposureEngine engine(mm);
        mixed_book(engine);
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
                    const Real x = paid + w * cube.trade_values[k][p * n + i] - cube.trade_values_today[k];
                    sum[i] += x;
                    squares[i] += x * x;
                }
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real mean = sum[i] / N, error = std::sqrt((squares[i] / N - mean * mean) / (N - 1.0));
                EXPECT_LT(std::abs(mean), 4.5 * error + 1e-10) << "trade " << k << ", date " << i;
            }
        }
    }

    // ── Exposures with a formula ─────────────────────────────────────────────

    TEST(CurrencyAndShares, AForwardBesideAShareHasTheExposureOfBlacksFormula)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m, 1);
        CrossCurrencyExposureEngine engine(mm);
        const Time T = 4.0;
        const Real K = 1.18, N = 300.0;
        engine.add(FXForward(K, T, N));
        engine.add_on_asset(1, option(105.0, 3.0, true, 3.0));
        const ExposurePaths cube = engine.simulate(settings(40000));
        const ExposureStatistics p = exposure_statistics(only(cube, 0));
        const CrossCurrencyHullWhiteModel &two = mm.asset(0);
        const Real df = two.domestic().discount().discount(T);
        std::size_t compared = 0;
        for (std::size_t i = 0; i + 1 < cube.times.size(); ++i)
        {
            const Real v = two.forward_variance(0.0, T) - two.forward_variance(cube.times[i], T);
            EXPECT_NEAR(p.discounted_ee[i], N * df * exchange_option(two.forward_fx(T), K, v),
                        4.0 * p.discounted_ee_error[i])
                << cube.times[i];
            ++compared;
        }
        EXPECT_GT(compared, 20u);
    }

    TEST(CurrencyAndShares, EurosBoughtAgainstAShareSoldHaveTheExposureOfAnExchangeOption)
    {
        // A forward on the euro, and the share sold forward by put-call parity
        // for the same amount of dollars: at every date the netting set is worth
        // P_d(t, T) (N F(t) − M F_S(t)), so its exposure is Margrabe's (1978)
        // option, whose variance has the covariance of the two forwards. Every
        // correlation of the model is in it, that of the share with the euro rate
        // included. The CVA falls as the share follows the euro.
        const Time T = 5.0;
        const Real N = 500.0, K = 1.15;
        for (const bool on_the_rate : {false, true})
        {
            Real previous = -1e300;
            for (const Real rho : {-0.5, 0.0, 0.5})
            {
                Market m;
                m.sigma_f = 0.02; // enough for the euro rate to count
                m.sigma_d = 0.015;
                m.shares[0].rate_correlation = 0.0; // room for -0.5 in a correlation matrix
                m.rho[0] = 0.0;
                (on_the_rate ? m.rho_foreign[0] : m.rho[0]) = rho;
                const MultiAssetHullWhiteModel mm = model(m, 1);
                CrossCurrencyExposureEngine engine(mm);
                const Real strike = 105.0, M = N * K / strike;
                engine.add(FXForward(K, T, N));
                engine.add_on_asset(1, option(strike, T, true, M), -1.0);
                engine.add_on_asset(1, option(strike, T, false, M));
                const ExposurePaths cube = engine.simulate(settings(40000));
                const ExposureStatistics p = exposure_statistics(cube);
                const Real df = mm.domestic().discount().discount(T);
                const Real euro = N * mm.asset(0).forward_fx(T), share = M * mm.asset(1).forward_fx(T);
                for (std::size_t i = 0; i + 1 < cube.times.size(); ++i)
                {
                    const Time t = cube.times[i];
                    const Real v = mm.forward_covariance(0, 0, 0.0, t, T) + mm.forward_covariance(1, 1, 0.0, t, T) -
                                   2.0 * mm.forward_covariance(0, 1, 0.0, t, T);
                    EXPECT_NEAR(p.discounted_ee[i], df * exchange_option(euro, share, v),
                                4.0 * p.discounted_ee_error[i])
                        << "rho " << rho << ", date " << t;
                }
                const Real cva = cva_unilateral(p.profile(), CreditCurve(m.hazard_c), m.lgd_c);
                EXPECT_LT(cva, 0.0);
                if (!on_the_rate)
                {
                    EXPECT_GT(cva, previous); // a cost: closer to zero
                }
                else
                {
                    // Euros lose when the euro rate rises, a share that rises
                    // with it widens the gap: a larger cost.
                    EXPECT_TRUE(previous == -1e300 || cva < previous);
                }
                previous = cva;
            }
        }
    }

    // ── With the other features ──────────────────────────────────────────────

    TEST(CurrencyAndShares, AJumpAtDefaultOfOneLeavesTheOthersAlone)
    {
        const Market m;
        const MultiAssetHullWhiteModel mm = model(m, 1);
        CrossCurrencyExposureEngine engine(mm);
        engine.add(FXForward(1.10, 3.0, 300.0));
        engine.add_on_asset(1, option(105.0, 3.0, true, 3.0));
        ExposureSimulationSettings s = settings(200);
        s.jump_at_default = JumpAtDefault{{-0.2, 0.0}, CreditCurve(m.hazard_c), true};
        const ExposurePaths x = engine.simulate(s);
        ASSERT_NE(x.jump, nullptr);
        EXPECT_NE(x.jump->at_default.trade_values[0], x.trade_values[0]);
        EXPECT_EQ(x.jump->at_default.trade_values[1], x.trade_values[1]);
        s.jump_at_default = JumpAtDefault{{0.0, -0.2}, CreditCurve(m.hazard_c), true};
        const ExposurePaths y = engine.simulate(s);
        EXPECT_EQ(y.jump->at_default.trade_values[0], x.trade_values[0]);
        EXPECT_NE(y.jump->at_default.trade_values[1], x.trade_values[1]);
        s.jump_at_default = JumpAtDefault{{-0.2}, CreditCurve(m.hazard_c), true};
        EXPECT_THROW(engine.simulate(s), InvalidInput);
    }

    TEST(CurrencyAndShares, AnAmericanOnAShareKeepsItsPriceNextToTheEuro)
    {
        const Market m;
        const VanillaOption american(std::make_shared<PlainVanillaPayoff>(OptionType::Put, 105.0),
                                     std::make_shared<AmericanExercise>(2.0), 1.0);
        const MultiAssetHullWhiteModel joint = model(m, 1);
        const MultiAssetHullWhiteModel share(currencies(m).domestic(), {m.shares[0]}, {1.0});
        CrossCurrencyExposureEngine with(joint), alone(share), without(joint);
        for (CrossCurrencyExposureEngine *e : {&with, &without})
            e->add(FXForward(1.10, 2.0, 300.0));
        with.add_on_asset(1, american);
        alone.add_on_asset(0, american);
        const ExposurePaths x = with.simulate(settings(5000, true)), y = alone.simulate(settings(5000, true));
        EXPECT_EQ(x.trade_values[0], without.simulate(settings(5000)).trade_values[0]);
        EXPECT_NEAR(x.trade_values_today[1], y.trade_values_today[0],
                    4.0 * std::hypot(x.trade_values_today_error[1], y.trade_values_today_error[0]));
        // Its regression is differentiated there too (against bumps:
        // testSpotVolatilityTermStructure.cpp).
        const XvaRisks risks = with.xva_risks(settings(64), inputs(m));
        EXPECT_GT(risks.smoothing_widths.size(), 0u);
        EXPECT_LT(risks[XvaOutput::Cva].value, 0.0);
    }

    TEST(CurrencyAndSharesModel, RefusesWhatIsNotAModel)
    {
        const CrossCurrencyHullWhiteModel two = currencies(Market{});
        const MultiAssetHullWhiteModel::Asset a{100.0, 0.02, 0.2, 0.0};
        using Joint = MultiAssetHullWhiteModel;
        EXPECT_THROW(Joint(two, {a}, {}, {1.0, 0.3, 0.3, 1.0}), InvalidInput);
        EXPECT_THROW(Joint(two, {a}, {0.2}, {1.0}), InvalidInput);
        EXPECT_THROW(Joint(two, {a}, {1.0}, {1.0, 0.3, 0.3, 1.0}), InvalidInput);
        EXPECT_THROW(Joint(two, {a}, {0.2}, {1.0, 0.3, 0.2, 1.0}), InvalidInput);
        // Tied to the euro rate, against the dollar rate that moves with it.
        const MultiAssetHullWhiteModel::Asset against{100.0, 0.02, 0.2, -0.8};
        EXPECT_NO_THROW(Joint(two, {against}, {-0.4}, {1.0, 0.0, 0.0, 1.0}));
        EXPECT_THROW(Joint(two, {against}, {0.8}, {1.0, 0.0, 0.0, 1.0}), InvalidInput);
        const Joint good(two, {a}, {0.2}, {1.0, 0.3, 0.3, 1.0});
        EXPECT_TRUE(good.has_currency());
        EXPECT_THROW(good.foreign_rate_covariance(0, 0.0, 1.0, 2.0), InvalidInput);
        const Joint shares(two.domestic(), {a}, {1.0});
        EXPECT_FALSE(shares.has_currency());
        EXPECT_THROW(shares.foreign_rate_covariance(0, 0.0, 1.0, 2.0), InvalidInput);
    }

    // ── The sensitivities ────────────────────────────────────────────────────

    TEST(CurrencyAndSharesXvaRisks, TheValuesAreThePricingEnginesOnOneThreadOrMany)
    {
        const Market m;
        for (const bool csa : {false, true})
        {
            XvaRiskInputs in = inputs(m, csa);
            in.exercise_smoothing = 0.0; // the pricing engine exercises on the sign
            const MultiAssetHullWhiteModel mm = model(m);
            CrossCurrencyExposureEngine engine(mm);
            mixed_book(engine);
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
            ThreadPool pool;
            pool.start(3);
            EXPECT_EQ(engine.xva_risks(settings(200), in).batch_risks,
                      engine.xva_risks(settings(200), in, &pool).batch_risks);
        }
    }

    namespace
    {
        /// The input behind factor j of a run, or nullptr for the hazard rates'
        /// own (tested with the one-currency engine).
        Real *input_of(Market &m, const XvaRisks &r, std::size_t j)
        {
            const auto [first, second] = r.assets[j];
            const auto pillar = [&]
            { return static_cast<std::size_t>(std::find(m.pillars.begin(), m.pillars.end(), r.tenors[j]) -
                                              m.pillars.begin()); };
            auto *share = first > 0 ? &m.shares[first - 1] : nullptr;
            switch (r.factors[j])
            {
                case XvaRiskFactor::ZeroRate:
                    return &m.zero_d[pillar()];
                case XvaRiskFactor::ForeignZeroRate:
                    return share != nullptr ? &share->dividend_yield : &m.zero_f[pillar()];
                case XvaRiskFactor::MeanReversion:
                    return &m.a_d;
                case XvaRiskFactor::Sigma:
                    return &m.sigma_d;
                case XvaRiskFactor::ForeignMeanReversion:
                    return &m.a_f;
                case XvaRiskFactor::ForeignSigma:
                    return &m.sigma_f;
                case XvaRiskFactor::Spot:
                    return share != nullptr ? &share->spot : &m.fx;
                case XvaRiskFactor::SpotVolatility:
                    return share != nullptr ? &share->volatility : &m.fx_vol;
                case XvaRiskFactor::CorrelationDomesticForeign:
                    return &m.rho_df;
                case XvaRiskFactor::CorrelationDomesticSpot:
                    return share != nullptr ? &share->rate_correlation : &m.rho_ds;
                case XvaRiskFactor::CorrelationForeignSpot:
                    return share != nullptr ? &m.rho_foreign[first - 1] : &m.rho_fs;
                case XvaRiskFactor::CorrelationOfAssets:
                    return &m.rho[second * (second - 1) / 2 + first];
                default:
                    return nullptr;
            }
        }
    } // namespace

    TEST(CurrencyAndSharesXvaRisks, EveryAdjointSensitivityIsTheBump)
    {
        const Market base;
        for (const bool csa : {false, true})
        {
            const auto values = [&](const Market &m, const std::vector<Real> &widths)
            {
                const MultiAssetHullWhiteModel mm = model(m);
                CrossCurrencyExposureEngine engine(mm);
                mixed_book(engine);
                XvaRiskInputs in = inputs(m, csa);
                in.smoothing_widths = widths;
                return engine.xva_values(settings(256), in);
            };
            const MultiAssetHullWhiteModel mm = model(base);
            CrossCurrencyExposureEngine engine(mm);
            mixed_book(engine);
            const XvaRisks adjoint = engine.xva_risks(settings(256), inputs(base, csa));
            EXPECT_TRUE(adjoint.currency_and_shares);
            std::size_t factors = 0;
            for (std::size_t j = 0; j < adjoint.factors.size(); ++j)
            {
                Market up = base, down = base;
                Real *high = input_of(up, adjoint, j), *low = input_of(down, adjoint, j);
                if (high == nullptr)
                    continue;
                EXPECT_NEAR(*high, adjoint.levels[j], 1e-15) << adjoint.labels[j];
                // Small: the estimator has a kink wherever a path's exposure
                // changes sign.
                const Real h = 2e-8 * std::max(std::abs(*high), 0.01);
                *high += h;
                *low -= h;
                const XvaValues x = values(up, adjoint.smoothing_widths), y = values(down, adjoint.smoothing_widths);
                bool moves = false;
                for (std::size_t o = 0; o < kXvaOutputs; ++o)
                {
                    const Real bump = (x.values[o].value - y.values[o].value) / (2.0 * h);
                    EXPECT_NEAR(adjoint.risks[adjoint.index(static_cast<XvaOutput>(o), j)], bump,
                                2e-5 * std::abs(bump) + 1e-5 * std::abs(adjoint.values[o].value))
                        << adjoint.labels[j] << " of asset " << adjoint.assets[j][0] << ", output " << o;
                    moves = moves || bump != 0.0;
                }
                // The book ends at five years: the ten-year rates are not in it.
                const bool rate =
                    adjoint.factors[j] == XvaRiskFactor::ZeroRate ||
                    (adjoint.factors[j] == XvaRiskFactor::ForeignZeroRate && adjoint.assets[j][0] == 0);
                EXPECT_EQ(moves, !(rate && adjoint.tenors[j] > 5.0)) << adjoint.labels[j];
                ++factors;
            }
            // Two curves of four pillars, two rate models, the exchange rate with
            // its five; five for each share; three pairs.
            EXPECT_EQ(factors, 8u + 4u + 5u + 2u * 5u + 3u);
        }
    }
} // namespace quantModeling
