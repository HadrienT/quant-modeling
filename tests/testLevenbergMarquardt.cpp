#include <gtest/gtest.h>

#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/utils/stats.hpp"

#include <atomic>
#include <cmath>
#include <random>
#include <vector>

namespace quantModeling::calibration
{
    namespace
    {

        Real bs_call_price(Real S, Real K, Real T, Real r, Real q, Real sigma)
        {
            const Real vol_sqrt_t = sigma * std::sqrt(T);
            const Real d1 = (std::log(S / K) + (r - q + 0.5 * sigma * sigma) * T) / vol_sqrt_t;
            const Real d2 = d1 - vol_sqrt_t;
            return S * std::exp(-q * T) * norm_cdf(d1) - K * std::exp(-r * T) * norm_cdf(d2);
        }

        // ── Toy problem 1: linear least squares y = a*x + b ────────────────
        // Has a known closed-form-adjacent solution; exercises the multi-
        // parameter path with no bounds.
        struct LinearFit final : public ObjectiveFunction
        {
            std::vector<Real> x, y;

            std::size_t num_params() const override { return 2; }
            std::size_t num_residuals() const override { return x.size(); }

            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                std::vector<Real> r(x.size());
                for (std::size_t i = 0; i < x.size(); ++i)
                    r[i] = (p[0] * x[i] + p[1]) - y[i];
                return r;
            }
        };

        // ── Toy problem 2: single-parameter Black-Scholes vol calibration ──
        // This is exactly the shape of a real smile calibration (one strike
        // slice, price residuals), just with one parameter instead of SVI's
        // five.
        struct BSVolFit final : public ObjectiveFunction
        {
            Real S = 0, T = 0, r = 0, q = 0;
            std::vector<Real> strikes;
            std::vector<Real> market_prices;

            std::size_t num_params() const override { return 1; }
            std::size_t num_residuals() const override { return strikes.size(); }

            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                std::vector<Real> res(strikes.size());
                for (std::size_t i = 0; i < strikes.size(); ++i)
                    res[i] = bs_call_price(S, strikes[i], T, r, q, p[0]) - market_prices[i];
                return res;
            }

            std::vector<Real> lower_bounds() const override { return {1e-4}; }
            std::vector<Real> upper_bounds() const override { return {5.0}; }
        };

    } // namespace

    TEST(LevenbergMarquardt, RecoversLinearFitParameters)
    {
        LinearFit fit;
        std::mt19937 rng(42);
        std::normal_distribution<double> noise(0.0, 0.01);
        constexpr Real true_a = 2.5, true_b = -1.0;
        for (int i = 0; i < 50; ++i)
        {
            const Real xi = static_cast<Real>(i) * 0.1;
            fit.x.push_back(xi);
            fit.y.push_back(true_a * xi + true_b + noise(rng));
        }

        const auto report = levenberg_marquardt(fit, {0.0, 0.0});

        EXPECT_TRUE(report.converged);
        ASSERT_EQ(report.params.size(), 2u);
        EXPECT_NEAR(report.params[0], true_a, 0.05);
        EXPECT_NEAR(report.params[1], true_b, 0.05);
    }

    TEST(LevenbergMarquardt, RecoversBlackScholesVolatilityFromSyntheticPrices)
    {
        BSVolFit fit;
        fit.S = 100.0;
        fit.T = 1.0;
        fit.r = 0.03;
        fit.q = 0.01;
        constexpr Real true_sigma = 0.22;
        fit.strikes = {70, 80, 90, 100, 110, 120, 130};
        for (const Real K : fit.strikes)
            fit.market_prices.push_back(bs_call_price(fit.S, K, fit.T, fit.r, fit.q, true_sigma));

        const auto report = levenberg_marquardt(fit, {0.10});

        EXPECT_TRUE(report.converged);
        ASSERT_EQ(report.params.size(), 1u);
        EXPECT_NEAR(report.params[0], true_sigma, 1e-6);
        EXPECT_LT(report.rmse, 1e-8);
    }

    // Forward differences (#97): half the objective calls, the same answer
    // on a smooth problem.
    TEST(LevenbergMarquardt, ForwardDifferencesFindTheSameFit)
    {
        BSVolFit fit;
        fit.S = 100.0;
        fit.T = 1.0;
        fit.r = 0.03;
        fit.q = 0.01;
        constexpr Real true_sigma = 0.22;
        fit.strikes = {70, 80, 90, 100, 110, 120, 130};
        for (const Real K : fit.strikes)
            fit.market_prices.push_back(bs_call_price(fit.S, K, fit.T, fit.r, fit.q, true_sigma));

        LevenbergMarquardtSettings s;
        s.central_differences = false;
        const auto report = levenberg_marquardt(fit, {0.10}, s);
        EXPECT_TRUE(report.converged);
        EXPECT_NEAR(report.params[0], true_sigma, 1e-6);
        EXPECT_LT(report.rmse, 1e-8);
    }

    TEST(LevenbergMarquardt, ClampsToBoundsWhenUnconstrainedOptimumIsOutside)
    {
        BSVolFit fit;
        fit.S = 100.0;
        fit.T = 1.0;
        fit.r = 0.0;
        fit.q = 0.0;
        fit.strikes = {90, 100, 110};
        // Prices consistent with an unreachable sigma=8; the bound caps at 5.
        for (const Real K : fit.strikes)
            fit.market_prices.push_back(bs_call_price(fit.S, K, fit.T, fit.r, fit.q, 8.0));

        const auto report = levenberg_marquardt(fit, {1.0});

        ASSERT_EQ(report.params.size(), 1u);
        EXPECT_LE(report.params[0], 5.0 + 1e-9);
        EXPECT_GE(report.params[0], 1e-4 - 1e-9);
    }

    TEST(LevenbergMarquardt, ReducesCostFromABadInitialGuess)
    {
        BSVolFit fit;
        fit.S = 100.0;
        fit.T = 0.5;
        fit.r = 0.02;
        fit.q = 0.0;
        fit.strikes = {80, 100, 120};
        constexpr Real true_sigma = 0.35;
        for (const Real K : fit.strikes)
            fit.market_prices.push_back(bs_call_price(fit.S, K, fit.T, fit.r, fit.q, true_sigma));

        const std::vector<Real> initial_params = {0.05};
        Real initial_cost = 0.0;
        for (const Real ri : fit.residuals(initial_params))
            initial_cost += ri * ri;

        const auto report = levenberg_marquardt(fit, initial_params);

        Real final_cost = 0.0;
        for (const Real ri : fit.residuals(report.params))
            final_cost += ri * ri;

        EXPECT_LT(final_cost, initial_cost);
        EXPECT_TRUE(report.converged);
    }

    TEST(LevenbergMarquardt, IsDeterministicGivenTheSameInputs)
    {
        BSVolFit fit;
        fit.S = 100.0;
        fit.T = 1.0;
        fit.r = 0.01;
        fit.q = 0.0;
        fit.strikes = {85, 95, 105, 115};
        for (const Real K : fit.strikes)
            fit.market_prices.push_back(bs_call_price(fit.S, K, fit.T, fit.r, fit.q, 0.28));

        const auto r1 = levenberg_marquardt(fit, {0.15});
        const auto r2 = levenberg_marquardt(fit, {0.15});

        ASSERT_EQ(r1.params.size(), r2.params.size());
        EXPECT_DOUBLE_EQ(r1.params[0], r2.params[0]);
        EXPECT_EQ(r1.iterations, r2.iterations);
    }

    // The finite-difference Jacobian's columns on several threads (#714's
    // polish): each column is its own objective calls, so the fit is the
    // same to the bit, central or forward, whatever the thread count.
    TEST(LevenbergMarquardt, JacobianThreadsLeaveTheFitUnchanged)
    {
        LinearFit line;
        for (int i = 0; i < 40; ++i)
        {
            const Real x = 0.1 * static_cast<Real>(i);
            line.x.push_back(x);
            line.y.push_back(1.7 * x - 0.4 + 0.05 * std::sin(5.0 * x));
        }
        BSVolFit smile;
        smile.S = 100.0;
        smile.T = 0.5;
        smile.r = 0.02;
        smile.q = 0.01;
        smile.strikes = {80, 90, 100, 110, 120};
        for (const Real K : smile.strikes)
            smile.market_prices.push_back(bs_call_price(smile.S, K, smile.T, smile.r, smile.q, 0.31));

        for (const bool central : {true, false})
            for (const std::size_t threads : {2u, 3u, 8u})
            {
                LevenbergMarquardtSettings one;
                one.central_differences = central;
                LevenbergMarquardtSettings many = one;
                many.jacobian_threads = threads;
                const auto a1 = levenberg_marquardt(line, {0.0, 0.0}, one);
                const auto an = levenberg_marquardt(line, {0.0, 0.0}, many);
                EXPECT_EQ(a1.iterations, an.iterations);
                EXPECT_EQ(a1.params, an.params);
                EXPECT_EQ(a1.rmse, an.rmse);
                const auto b1 = levenberg_marquardt(smile, {0.12}, one);
                const auto bn = levenberg_marquardt(smile, {0.12}, many);
                EXPECT_EQ(b1.iterations, bn.iterations);
                EXPECT_EQ(b1.params, bn.params);
            }
    }

    // ── #715: the reported iterations are the Jacobians the optimiser took ──
    namespace
    {
        /// y = a exp(-b x), with an analytic Jacobian that counts its calls:
        /// Levenberg-Marquardt evaluates exactly one Jacobian per iteration.
        struct CountingExpFit final : public ObjectiveFunction
        {
            std::vector<Real> x, y;
            mutable std::atomic<std::size_t> jacobians{0};

            CountingExpFit()
            {
                for (int i = 0; i < 40; ++i)
                {
                    const Real xi = 0.1 * static_cast<Real>(i);
                    x.push_back(xi);
                    y.push_back(3.0 * std::exp(-0.7 * xi) + 0.01 * std::sin(7.0 * xi));
                }
            }
            std::size_t num_params() const override { return 2; }
            std::size_t num_residuals() const override { return x.size(); }
            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                std::vector<Real> r(x.size());
                for (std::size_t i = 0; i < x.size(); ++i)
                    r[i] = p[0] * std::exp(-p[1] * x[i]) - y[i];
                return r;
            }
            std::vector<Real> jacobian(const std::vector<Real> &p) const override
            {
                ++jacobians;
                std::vector<Real> J(2 * x.size());
                for (std::size_t i = 0; i < x.size(); ++i)
                {
                    const Real e = std::exp(-p[1] * x[i]);
                    J[2 * i] = e;
                    J[2 * i + 1] = -p[0] * x[i] * e;
                }
                return J;
            }
            std::vector<Real> lower_bounds() const override { return {1e-3, 1e-3}; }
            std::vector<Real> upper_bounds() const override { return {100.0, 20.0}; }
        };

        LevenbergMarquardtSettings tight()
        {
            LevenbergMarquardtSettings s;
            s.max_iterations = 200;
            s.gradient_tol = 1e-10;
            s.cost_tol = 1e-12;
            s.step_tol = 1e-14;
            s.initial_lambda = 1e2; // slow first steps: scouting does not finish the fit
            return s;
        }
    } // namespace

    TEST(LevenbergMarquardt, ReportedIterationsAreTheJacobiansEvaluated)
    {
        CountingExpFit fit;
        const CalibrationReport r = levenberg_marquardt(fit, {20.0, 5.0}, tight());
        EXPECT_GT(r.iterations, 3u);
        EXPECT_EQ(r.iterations, fit.jacobians.load());
    }

    TEST(LevenbergMarquardt, MultiStartReportsBothLegsOfTheWinningStart)
    {
        // One start: every Jacobian is the winner's. Scouting stops after two
        // iterations, so the count is scouting plus continuation (#715: the
        // continuation's alone came back as 1).
        CountingExpFit fit;
        MultiStartSettings multi;
        multi.scout_iterations = 2;
        multi.finalists = 1;
        const CalibrationReport r = multi_start_levenberg_marquardt(fit, {{20.0, 5.0}}, tight(), multi);
        EXPECT_TRUE(r.converged);
        EXPECT_GT(r.iterations, multi.scout_iterations);
        EXPECT_EQ(r.iterations, fit.jacobians.load());

        // The whole run in the scouting leg: still every Jacobian taken (a
        // leg that stops on a step it cannot take at the optimum, unconverged,
        // gets one more try from a fresh lambda, counted too).
        CountingExpFit fit2;
        multi.scout_iterations = 200;
        const CalibrationReport r2 = multi_start_levenberg_marquardt(fit2, {{20.0, 5.0}}, tight(), multi);
        EXPECT_EQ(r2.iterations, fit2.jacobians.load());
        EXPECT_NEAR(r2.params[0], r.params[0], 1e-6);
        EXPECT_NEAR(r2.params[1], r.params[1], 1e-6);
    }

    TEST(LevenbergMarquardt, MultiStartIterationBudgetCoversBothLegs)
    {
        CountingExpFit fit;
        LevenbergMarquardtSettings s = tight();
        s.max_iterations = 5;
        MultiStartSettings multi;
        multi.scout_iterations = 2;
        multi.finalists = 1;
        const CalibrationReport r = multi_start_levenberg_marquardt(fit, {{20.0, 5.0}}, s, multi);
        EXPECT_EQ(r.iterations, fit.jacobians.load());
        EXPECT_LE(r.iterations, s.max_iterations);
    }

    TEST(LevenbergMarquardt, MultiStartWinnerIsItsStartRunAlone)
    {
        // The starts are independent: the winning report, iterations included,
        // is the one its start gives when it is the only start, and that one's
        // iterations are the Jacobians counted.
        const std::vector<std::vector<Real>> starts = {{20.0, 5.0}, {0.5, 0.1}, {8.0, 15.0}, {3.0, 0.7}};
        MultiStartSettings multi;
        multi.scout_iterations = 3;
        multi.finalists = 2;
        multi.threads = 3;
        CountingExpFit all;
        const CalibrationReport winner = multi_start_levenberg_marquardt(all, starts, tight(), multi);

        multi.finalists = 1;
        bool matched = false;
        for (const auto &start : starts)
        {
            CountingExpFit alone;
            const CalibrationReport r = multi_start_levenberg_marquardt(alone, {start}, tight(), multi);
            EXPECT_EQ(r.iterations, alone.jacobians.load());
            if (r.params == winner.params)
            {
                matched = true;
                EXPECT_EQ(r.iterations, winner.iterations);
                EXPECT_EQ(r.converged, winner.converged);
            }
        }
        EXPECT_TRUE(matched);
    }

} // namespace quantModeling::calibration
