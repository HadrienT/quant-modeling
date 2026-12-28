#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/script_future_value.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/rate_scripts.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// Issue #947, blueprint/wp/23-xva.md §14.32: the bias of the regressions on
// the CVA, by a nested simulation. Against a closed form where the script has
// one, and against a nested simulation written apart from the library where it
// has none.

namespace quantModeling
{
    namespace
    {
        using testing_support::rate_scripts;
        using testing_support::script_context;

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.04));
        }

        /// CVA at a hazard rate of 2 % and a loss of 60 %.
        void cva_weights(const std::vector<Time> &times, std::vector<Real> &out)
        {
            Time before = 0.0;
            for (std::size_t i = 0; i < times.size(); ++i)
            {
                out[i] = -0.6 * (std::exp(-0.02 * before) - std::exp(-0.02 * times[i]));
                before = times[i];
            }
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.pilot_paths = 20000;
            s.seed = 947;
            return s;
        }

        /// Per path, Σ_i a_i D V⁺ over the trades added together.
        std::vector<Real> cva_by_path(const ExposurePaths &x)
        {
            std::vector<Real> a(x.times.size()), out;
            cva_weights(x.times, a);
            const std::size_t n = x.times.size();
            for (std::size_t p = 0; p < x.discount_weight.size() / n; ++p)
            {
                Real sum = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    Real v = 0.0;
                    for (const std::vector<Real> &trade : x.trade_values)
                        v += trade[p * n + i];
                    sum += a[i] * x.discount_weight[p * n + i] * std::max(v, 0.0);
                }
                out.push_back(sum);
            }
            return out;
        }

        struct MeanAndError
        {
            Real mean = 0.0, error = 0.0;
        };
        MeanAndError estimate(const std::vector<Real> &v)
        {
            MeanAndError e;
            const Real n = static_cast<Real>(v.size());
            for (const Real x : v)
                e.mean += x / n;
            for (const Real x : v)
                e.error += (x - e.mean) * (x - e.mean) / n;
            e.error = std::sqrt(e.error / n);
            return e;
        }

        std::string script(const HullWhiteCurveModel &m, const std::string &name)
        {
            for (const auto &[key, text] : rate_scripts(m))
                if (key == name)
                    return text;
            throw InvalidInput("no script " + name);
        }
    } // namespace

    TEST(RegressionCertificate, OnASwapItIsTheGapToTheClosedForm)
    {
        // A swap written as a script next to a native one the other way, of
        // another maturity: a value of both signs, one part exact, the other
        // fitted by a straight line on purpose.
        const HullWhiteCurveModel m = model();
        const Real rate = 0.042;
        ScriptExposureSettings coarse;
        coarse.regression.degree = 1;
        coarse.regression.buckets = 1;
        InterestRateSwap native = make_swap(0.0, 10.0, rate, 1, 1, 100.0);
        const InterestRateSwap other = make_swap(0.0, 4.0, 0.035, 1, 1, 150.0);
        ExposureSimulationSettings s = settings(40000);

        HullWhiteExposureEngine fitted(m), exact(m);
        fitted.add(make_script_future_value(testing_support::payer_swap_script(m, 10, rate), script_context(), m, coarse));
        fitted.add(other, -1.0);
        exact.add(native);
        exact.add(other, -1.0);
        const std::vector<Real> with = cva_by_path(fitted.simulate(s)), without = cva_by_path(exact.simulate(s));
        std::vector<Real> gap(with.size());
        for (std::size_t p = 0; p < gap.size(); ++p)
            gap[p] = with[p] - without[p];
        const MeanAndError truth = estimate(gap);

        const RegressionCertificate c = fitted.certify_regression(cva_weights, s);
        EXPECT_NEAR(c.exposure, estimate(with).mean, 4.0 * std::hypot(c.exposure_std_error, estimate(with).error));
        EXPECT_NEAR(c.bias, truth.mean, 4.0 * std::hypot(c.bias_std_error, truth.error) + c.truncation);
        // Not a test of nothing against nothing.
        EXPECT_GT(std::abs(truth.mean), 8.0 * c.bias_std_error);
        EXPECT_TRUE(c.reached);
        EXPECT_LE(c.half_width, 1.1 * 0.005 * std::abs(c.exposure));
    }

    TEST(RegressionCertificate, OnARatchetItLeadsToTheBruteForceNestedCva)
    {
        // `script_regression_bias check`: the ratchet's payoff written again in
        // C++, its own paths under another measure, plain nested averages:
        // K = 64 and K = 256 pooled. The regression is a straight line on
        // purpose, 4 % off.
        constexpr Real kNested = -0.04633, kNestedError = 0.00004;
        const HullWhiteCurveModel m = model();
        ScriptExposureSettings line;
        line.regression.degree = 1;
        line.regression.buckets = 1;
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(script(m, "ratchet"), script_context(), m, line));
        ExposureSimulationSettings s = settings(100000);
        s.pilot_paths = 40000;
        const MeanAndError cva = estimate(cva_by_path(engine.simulate(s)));
        RegressionCertificateSettings c;
        c.target = 0.008;
        const RegressionCertificate r = engine.certify_regression(cva_weights, s, c);
        const Real error = std::hypot(cva.error, r.bias_std_error, kNestedError);
        EXPECT_NEAR(cva.mean - r.bias, kNested, 3.0 * error + r.truncation);
        // Without the certificate, or with its sign wrong, it is not there.
        EXPECT_GT(std::abs(cva.mean - kNested), 5.0 * error);
    }

    TEST(RegressionCertificate, AnExposureHardlyEverPositiveIsNotCertified)
    {
        // A payer swap at 12 % on a 4 % curve: the samples miss the few
        // scenarios where it is worth something, which is not an error of 0.
        const HullWhiteCurveModel m = model();
        for (const Real rate : {0.12, 0.20})
        {
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(testing_support::payer_swap_script(m, 10, rate), script_context(), m));
            RegressionCertificateSettings c;
            c.max_paths = 100000;
            const RegressionCertificate r = engine.certify_regression(cva_weights, settings(1000), c);
            EXPECT_FALSE(r.reached);
            EXPECT_TRUE(std::isinf(r.half_width));
        }
        // Always positive: no sign ever changes, and that is known.
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(testing_support::payer_swap_script(m, 10, 0.0), script_context(), m));
        RegressionCertificateSettings c;
        c.target = 0.02;
        EXPECT_TRUE(engine.certify_regression(cva_weights, settings(1000), c).reached);
    }

    TEST(RegressionCertificate, AnExposureSeldomPositiveIsNotGivenABiasItDoesNotHave)
    {
        // At 9 % the swap is worth something on enough samples for a variance,
        // but hardly any inner average changes sign: what is not seen must be
        // in the half-width. A review found a bias of half the CVA there,
        // stated within 1 %, for four seeds in ten.
        const HullWhiteCurveModel m = model();
        const Real rate = 0.09;
        int certified = 0;
        for (const std::uint64_t seed : {1u, 5u, 7u, 9u})
        {
            SCOPED_TRACE(seed);
            ExposureSimulationSettings s = settings(40000);
            s.seed = seed;
            HullWhiteExposureEngine fitted(m), exact(m);
            fitted.add(make_script_future_value(testing_support::payer_swap_script(m, 10, rate), script_context(), m));
            exact.add(make_swap(0.0, 10.0, rate, 1, 1, 100.0));
            std::vector<Real> gap = cva_by_path(fitted.simulate(s));
            const std::vector<Real> without = cva_by_path(exact.simulate(s));
            for (std::size_t p = 0; p < gap.size(); ++p)
                gap[p] -= without[p];
            const MeanAndError truth = estimate(gap);
            RegressionCertificateSettings c;
            c.max_paths = 1'000'000;
            const RegressionCertificate r = fitted.certify_regression(cva_weights, s, c);
            EXPECT_LE(std::abs(r.bias - truth.mean), r.half_width + 3.0 * truth.error);
            certified += std::isfinite(r.half_width) ? 1 : 0;
        }
        EXPECT_GE(certified, 3); // not by refusing every time
    }

    TEST(RegressionCertificate, TheFlowsOfAPathAreThoseOfItsEvaluation)
    {
        const HullWhiteCurveModel m = model();
        for (const auto &[name, text] : rate_scripts(m))
        {
            SCOPED_TRACE(name);
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(text, script_context(), m));
            const PilotPaths pilot = engine.simulate_pilot(settings(200));
            const std::unique_ptr<FutureValue> trade = make_script_future_value(text, script_context(), m);
            trade->bind(pilot.times);
            trade->fit(pilot);
            const std::size_t n = pilot.dates();
            const auto workspace = trade->make_workspace();
            std::vector<Real> values(n), flows(n), alone(n), scratch(n);
            for (std::size_t p = 0; p < 100; ++p)
            {
                trade->evaluate_path(pilot.state_row(p), n, values.data(), flows.data(), workspace.get());
                trade->path_cashflows(pilot.state_row(p), n, alone.data(), scratch.data(), workspace.get());
                ASSERT_EQ(flows, alone) << "path " << p;
            }
        }
    }

    TEST(RegressionCertificate, SameBitsWhateverTheNumberOfThreads)
    {
        const HullWhiteCurveModel m = model();
        const auto run = [&](std::size_t workers)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(script(m, "average call"), script_context(), m));
            ThreadPool pool;
            pool.start(workers);
            RegressionCertificateSettings c;
            c.target = 0.05;
            c.planning_samples = 500;
            return engine.certify_regression(cva_weights, settings(1000), c, workers == 0 ? nullptr : &pool);
        };
        const RegressionCertificate one = run(0), three = run(2);
        EXPECT_EQ(one.bias, three.bias);
        EXPECT_EQ(one.bias_std_error, three.bias_std_error);
        EXPECT_EQ(one.exposure, three.exposure);
        EXPECT_EQ(one.paths, three.paths);
    }

    TEST(RegressionCertificate, ATargetOutOfReachIsSaid)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(script(m, "ratchet"), script_context(), m));
        RegressionCertificateSettings c;
        c.target = 1e-4;
        c.max_paths = 100000;
        const RegressionCertificate r = engine.certify_regression(cva_weights, settings(1000), c);
        EXPECT_FALSE(r.reached);
        EXPECT_GT(r.half_width, 1e-4 * std::abs(r.exposure));
        // The planning's 2000 samples on 8 levels, and the budget.
        EXPECT_LE(r.paths, 2000u * 255u + 100000u);
    }

    TEST(RegressionCertificate, WhatIsAskedMustMakeSense)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine native(m);
        native.add(make_swap(0.0, 5.0, 0.04, 1, 1, 100.0));
        EXPECT_THROW(native.certify_regression(cva_weights, settings(1000)), InvalidInput);

        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(script(m, "swap"), script_context(), m));
        EXPECT_THROW(engine.certify_regression([](const std::vector<Time> &, std::vector<Real> &) {}, settings(1000)),
                     InvalidInput);
        EXPECT_THROW(engine.certify_regression([](const std::vector<Time> &, std::vector<Real> &a)
                                               { a.clear(); },
                                               settings(1000)),
                     InvalidInput);
        ExposureSimulationSettings historical = settings(1000);
        historical.historical = HistoricalRateDynamics{0.05, 0.03, 0.01};
        EXPECT_THROW(engine.certify_regression(cva_weights, historical), InvalidInput);
        RegressionCertificateSettings c;
        c.target = 0.0;
        EXPECT_THROW(engine.certify_regression(cva_weights, settings(1000), c), InvalidInput);
    }
} // namespace quantModeling
