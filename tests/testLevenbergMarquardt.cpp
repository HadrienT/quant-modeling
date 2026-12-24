#include <gtest/gtest.h>

#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/utils/stats.hpp"

#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <stdexcept>
#include <type_traits>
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

        // ── Toy problem 3: the linear fit with no value past a slope, or
        //    past a sum slope + intercept, or off one intercept ────────────
        struct HalfPlaneFit final : public ObjectiveFunction
        {
            LinearFit fit;
            Real largest_slope = std::numeric_limits<Real>::infinity();
            Real largest_sum = std::numeric_limits<Real>::infinity();
            std::optional<Real> only_intercept;
            bool analytic_jacobian = false;

            std::size_t num_params() const override { return 2; }
            std::size_t num_residuals() const override { return fit.num_residuals(); }

            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                if (p[0] > largest_slope || p[0] + p[1] > largest_sum || p[1] != only_intercept.value_or(p[1]))
                    return std::vector<Real>(num_residuals(), std::numeric_limits<Real>::infinity());
                return fit.residuals(p);
            }

            std::vector<Real> jacobian(const std::vector<Real> &) const override
            {
                std::vector<Real> J;
                if (analytic_jacobian)
                    for (const Real x : fit.x)
                        J.insert(J.end(), {x, 1.0});
                return J;
            }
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

    // Issue 829: an objective says "no value here" with infinite residuals.
    TEST(LevenbergMarquardt, PointsWithoutAValueNeitherStopNorAttractTheFit)
    {
        HalfPlaneFit half;
        for (int i = 0; i < 20; ++i)
        {
            half.fit.x.push_back(0.1 * i);
            half.fit.y.push_back(2.5 * half.fit.x.back() - 1.0);
        }
        for (const bool central : {true, false})
        {
            LevenbergMarquardtSettings s;
            s.central_differences = central;
            // On the edge, where the slope can only be read from inside: the
            // fit leaves it for the optimum.
            half.largest_slope = 3.0;
            const auto away = levenberg_marquardt(half, {3.0, 0.0}, s);
            EXPECT_TRUE(away.converged);
            EXPECT_FALSE(away.met_no_value);
            EXPECT_NEAR(away.params[0], 2.5, 1e-6);
            EXPECT_NEAR(away.params[1], -1.0, 1e-6);
            // The optimum past the edge: the fit improves and stays inside.
            half.largest_slope = 2.0;
            const auto inside = levenberg_marquardt(half, {0.0, 0.0}, s);
            EXPECT_LE(inside.params[0], 2.0);
            EXPECT_FALSE(inside.converged);
            EXPECT_TRUE(inside.met_no_value);
            EXPECT_TRUE(std::isfinite(inside.rmse));
            EXPECT_LT(inside.rmse, levenberg_marquardt(half, {0.0, 0.0}, {.max_iterations = 0}).rmse);
            // A start without a value comes back as it is, not converged.
            const auto lost = levenberg_marquardt(half, {4.0, 0.5}, s);
            EXPECT_FALSE(lost.converged);
            EXPECT_EQ(lost.params, (std::vector<Real>{4.0, 0.5}));
            EXPECT_TRUE(std::isinf(lost.rmse));
        }
    }

    TEST(LevenbergMarquardt, NoConvergenceAtTheEdgeOfARegionWithoutAValue)
    {
        // y = 2.5 x - 1 with no value where a + b > 1: every step towards the
        // optimum is refused until lambda makes it tiny, which step_tol took
        // for convergence, far from the best point of the edge.
        HalfPlaneFit fit;
        for (int i = 0; i < 20; ++i)
        {
            fit.fit.x.push_back(0.1 * i);
            fit.fit.y.push_back(2.5 * fit.fit.x.back() - 1.0);
        }
        fit.largest_sum = 1.0;
        // The best of the edge: b = 1 - a, a line through the residuals.
        Real xy = 0.0, xx = 0.0;
        for (std::size_t i = 0; i < fit.fit.x.size(); ++i)
        {
            const Real slope = fit.fit.x[i] - 1.0;
            xy += slope * (fit.fit.y[i] - 1.0);
            xx += slope * slope;
        }
        const Real a = xy / xx;
        Real sq = 0.0;
        for (std::size_t i = 0; i < fit.fit.x.size(); ++i)
        {
            const Real r = a * fit.fit.x[i] + (1.0 - a) - fit.fit.y[i];
            sq += r * r;
        }
        const Real best = std::sqrt(sq / 20.0);
        Real x_y = 0.0, x_x = 0.0; // the slope alone, intercept 0
        for (std::size_t i = 0; i < fit.fit.x.size(); ++i)
        {
            x_y += fit.fit.x[i] * fit.fit.y[i];
            x_x += fit.fit.x[i] * fit.fit.x[i];
        }
        const Real best_slope = x_y / x_x;
        for (const bool central : {true, false})
        {
            LevenbergMarquardtSettings s;
            s.central_differences = central;
            const auto edge = levenberg_marquardt(fit, {0.0, 0.0}, s);
            std::cout << "[lm] stopped at " << edge.rmse << ", the edge's best is " << best << "\n";
            EXPECT_GT(edge.rmse, 1.01 * best);
            EXPECT_FALSE(edge.converged);
            EXPECT_TRUE(edge.met_no_value);
            // Also when only the trial steps are refused: an analytic
            // Jacobian needs no bump.
            HalfPlaneFit exact_slopes = fit;
            exact_slopes.analytic_jacobian = true;
            const auto trials = levenberg_marquardt(exact_slopes, {0.0, 0.0}, s);
            EXPECT_GT(trials.rmse, 1.01 * best);
            EXPECT_FALSE(trials.converged);
            // The multi-start search says so too.
            EXPECT_FALSE(multi_start_levenberg_marquardt(fit, {{0.0, 0.0}, {0.5, 0.0}}, s).converged);
            // Both bumps of the intercept refused: the slope alone is fitted,
            // to its own minimum, and nothing is known of the intercept. Nor
            // from a start at that minimum, where the gradient is zero.
            HalfPlaneFit line = fit;
            line.largest_sum = std::numeric_limits<Real>::infinity();
            line.only_intercept = 0.0;
            const auto blind = levenberg_marquardt(line, {0.0, 0.0}, s);
            EXPECT_EQ(blind.params[1], 0.0);
            EXPECT_LT(blind.rmse, 1.01 * levenberg_marquardt(line, {best_slope, 0.0}, s).rmse);
            EXPECT_FALSE(blind.converged);
            s.gradient_tol = 1e-6;
            EXPECT_FALSE(levenberg_marquardt(line, {best_slope, 0.0}, s).converged);
        }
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
        EXPECT_EQ(report.params[0], 5.0);
        EXPECT_TRUE(report.converged);
    }

    // ── #789: bounds met by the optimum ────────────────────────────────────
    namespace
    {
        /// y = p0 + p1 x + p2 x^2 on [0, 1], strongly correlated columns, in a
        /// box: a convex problem, so the first-order conditions identify its
        /// one minimum.
        struct BoxedQuadraticFit final : public ObjectiveFunction
        {
            std::vector<Real> x, y, lo, hi;

            BoxedQuadraticFit(std::vector<Real> lower, std::vector<Real> upper)
                : lo(std::move(lower)), hi(std::move(upper))
            {
                for (int i = 0; i <= 20; ++i)
                {
                    const Real xi = 0.05 * static_cast<Real>(i);
                    x.push_back(xi);
                    y.push_back(1.0 - 2.0 * xi + 3.0 * xi * xi + 0.02 * std::sin(9.0 * xi));
                }
            }
            std::size_t num_params() const override { return 3; }
            std::size_t num_residuals() const override { return x.size(); }
            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                std::vector<Real> r(x.size());
                for (std::size_t i = 0; i < x.size(); ++i)
                    r[i] = p[0] + p[1] * x[i] + p[2] * x[i] * x[i] - y[i];
                return r;
            }
            std::vector<Real> jacobian(const std::vector<Real> &) const override
            {
                std::vector<Real> J;
                for (const Real xi : x)
                    J.insert(J.end(), {1.0, xi, xi * xi});
                return J;
            }
            std::vector<Real> lower_bounds() const override { return lo; }
            std::vector<Real> upper_bounds() const override { return hi; }

            /// J^T r, the gradient of half the cost.
            std::vector<Real> gradient(const std::vector<Real> &p) const
            {
                const std::vector<Real> r = residuals(p);
                std::vector<Real> g(3, 0.0);
                for (std::size_t i = 0; i < x.size(); ++i)
                {
                    g[0] += r[i];
                    g[1] += r[i] * x[i];
                    g[2] += r[i] * x[i] * x[i];
                }
                return g;
            }
        };
    } // namespace

    TEST(LevenbergMarquardt, MeetsTheFirstOrderConditionsOfABoxConstrainedMinimum)
    {
        constexpr Real inf = 1e9;
        struct Case
        {
            std::vector<Real> lower, upper, start;
            std::size_t on_a_bound;
        };
        // The free optimum is near (1, -2, 3).
        const std::vector<Case> cases = {
            {{-inf, -inf, -inf}, {inf, inf, 2.0}, {0.0, 0.0, 0.0}, 1},
            {{-inf, -inf, -inf}, {inf, inf, 2.0}, {0.0, 0.0, 2.0}, 1},  // starts on the bound
            {{-inf, -1.0, -inf}, {inf, inf, inf}, {5.0, 5.0, -5.0}, 1}, // a lower bound
            {{-inf, -1.0, -inf}, {0.5, inf, inf}, {0.0, 0.0, 0.0}, 1},  // only the second bound is met
            {{-inf, -inf, -inf}, {0.5, -1.0, inf}, {0.0, -3.0, 0.0}, 2},
            {{-inf, -2.5, -inf}, {inf, inf, 4.0}, {0.0, -2.5, 4.0}, 0}, // starts on two bounds, leaves both
        };
        for (std::size_t c = 0; c < cases.size(); ++c)
        {
            SCOPED_TRACE(c);
            const BoxedQuadraticFit fit(cases[c].lower, cases[c].upper);
            const CalibrationReport r = levenberg_marquardt(fit, cases[c].start);
            EXPECT_TRUE(r.converged);
            // Linear residuals: a handful of damped Newton steps, bounds or not.
            EXPECT_LE(r.iterations, 15u);
            const std::vector<Real> g = fit.gradient(r.params);
            std::size_t on_a_bound = 0;
            for (std::size_t j = 0; j < 3; ++j)
            {
                SCOPED_TRACE(j);
                if (r.params[j] == cases[c].lower[j])
                {
                    ++on_a_bound;
                    EXPECT_GT(g[j], 0.0);
                }
                else if (r.params[j] == cases[c].upper[j])
                {
                    ++on_a_bound;
                    EXPECT_LT(g[j], 0.0);
                }
                else
                    EXPECT_NEAR(g[j], 0.0, 1e-7);
            }
            EXPECT_EQ(on_a_bound, cases[c].on_a_bound);
        }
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

    // ── The stop test (#846) ────────────────────────────────────────────────

    TEST(LevenbergMarquardt, TheStopTestIsReadOncePerIteration)
    {
        // Asked to stop once k - 1 Jacobians are built, the fit builds no other.
        for (const std::size_t k : {1u, 2u, 4u})
        {
            CountingExpFit fit;
            LevenbergMarquardtSettings s = tight();
            s.stop = [&fit, k]
            { return fit.jacobians.load() == k - 1; };
            EXPECT_THROW(levenberg_marquardt(fit, {20.0, 5.0}, s), CalibrationStopped);
            EXPECT_EQ(fit.jacobians.load(), k - 1);
        }
    }

    TEST(LevenbergMarquardt, AStopTestThatNeverStopsChangesNoBit)
    {
        CountingExpFit fit;
        LevenbergMarquardtSettings watched = tight();
        std::size_t readings = 0;
        watched.stop = [&readings]
        { ++readings; return false; };
        const CalibrationReport a = levenberg_marquardt(fit, {20.0, 5.0}, tight());
        const CalibrationReport b = levenberg_marquardt(fit, {20.0, 5.0}, watched);
        EXPECT_GT(readings, a.iterations);
        EXPECT_EQ(a.params, b.params); // to the bit: the iterates are the same
        EXPECT_EQ(a.rmse, b.rmse);
        EXPECT_EQ(a.worst_residual, b.worst_residual);
        EXPECT_EQ(a.iterations, b.iterations);
        EXPECT_EQ(a.converged, b.converged);
    }

    TEST(LevenbergMarquardt, TheStopTestIsReadBetweenTheStepsOfAnIteration)
    {
        // Every step is refused: one iteration would try all its lambdas, 30
        // surfaces for a Heston fit.
        struct NoStep final : public ObjectiveFunction
        {
            mutable std::size_t calls = 0;
            std::size_t num_params() const override { return 1; }
            std::size_t num_residuals() const override { return 1; }
            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                ++calls;
                return {1.0 + std::abs(p[0])};
            }
            std::vector<Real> jacobian(const std::vector<Real> &) const override { return {1.0}; }
        };
        NoStep whole;
        const CalibrationReport r = levenberg_marquardt(whole, {0.0});
        EXPECT_EQ(r.iterations, 1u);
        ASSERT_EQ(whole.calls, 31u); // the start and 30 refused steps

        NoStep stopped;
        LevenbergMarquardtSettings s;
        s.stop = [&stopped]
        { return stopped.calls >= 4; };
        EXPECT_THROW(levenberg_marquardt(stopped, {0.0}, s), CalibrationStopped);
        EXPECT_EQ(stopped.calls, 4u);

        // Stopped beforehand, it does not even value its start.
        NoStep never;
        s.stop = []
        { return true; };
        EXPECT_THROW(levenberg_marquardt(never, {0.0}, s), CalibrationStopped);
        EXPECT_EQ(never.calls, 0u);
    }

    TEST(LevenbergMarquardt, AMultiStartSearchStopsOnAllItsThreads)
    {
        CountingExpFit fit;
        LevenbergMarquardtSettings s = tight();
        s.stop = [&fit]
        { return fit.jacobians.load() >= 3; };
        MultiStartSettings multi;
        multi.threads = 3;
        const std::vector<std::vector<Real>> starts = {{20.0, 5.0}, {0.5, 0.1}, {8.0, 15.0}, {3.0, 0.7}};
        EXPECT_THROW(multi_start_levenberg_marquardt(fit, starts, s, multi), CalibrationStopped);
        // Each thread was at most one iteration past the reading that stops.
        EXPECT_LE(fit.jacobians.load(), 5u);
    }

    TEST(LevenbergMarquardt, AStopIsNoRefusalOfTheInputs)
    {
        // A handler of the library's errors must not take a stop for one.
        EXPECT_FALSE((std::is_base_of_v<std::runtime_error, CalibrationStopped>));
        EXPECT_FALSE((std::is_base_of_v<std::logic_error, CalibrationStopped>));
    }

} // namespace quantModeling::calibration
