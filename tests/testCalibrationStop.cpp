#include <gtest/gtest.h>

#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/market/hull_white_calibration.hpp"
#include "quantModeling/market/rough_bergomi_calibration.hpp"
#include "quantModeling/market/sabr_calibration.hpp"
#include "quantModeling/models/equity/sabr.hpp"

#include <atomic>
#include <cmath>
#include <functional>
#include <optional>
#include <vector>

// Every calibration that goes through the Levenberg-Marquardt reads its
// caller's stop test (#846): it stops when told to, and one that is not
// stopped gives the same bits as one that was given no stop test.
namespace quantModeling
{
    namespace
    {
        using calibration::CalibrationStopped;
        using calibration::StopTest;

        /// `fit(stop)` returns the numbers of a calibration.
        void expect_stoppable(const std::function<std::vector<Real>(const StopTest &)> &fit)
        {
            const std::vector<Real> unwatched = fit({});
            std::atomic<std::size_t> readings{0};
            const std::vector<Real> watched = fit([&readings]
                                                  { ++readings; return false; });
            EXPECT_EQ(watched, unwatched); // to the bit
            const std::size_t whole = readings.load();
            ASSERT_GT(whole, 3u);

            // Stopped before it starts, and part-way.
            for (const std::size_t at : {std::size_t{1}, whole / 2})
            {
                std::atomic<std::size_t> n{0};
                EXPECT_THROW(fit([&n, at]
                                 { return ++n >= at; }),
                             CalibrationStopped);
                EXPECT_LT(n.load(), whole);
            }
        }

        std::vector<HestonCalibrationQuote> smile()
        {
            std::vector<HestonCalibrationQuote> q;
            for (const Real T : {0.5, 1.0})
                for (const Real K : {80.0, 90.0, 100.0, 110.0, 120.0})
                    q.push_back({K, T, 0.22 - 0.1 * std::log(K / 100.0) / std::sqrt(T), 1.0});
            return q;
        }

        std::vector<Real> numbers(const HestonCalibration &c)
        {
            return {c.params.v0, c.params.kappa, c.params.theta, c.params.xi, c.params.rho, c.iv_rmse, c.iv_worst};
        }
    } // namespace

    TEST(CalibrationStop, Heston)
    {
        expect_stoppable([](const StopTest &stop)
                         {
            auto s = heston_lm_settings();
            s.stop = stop;
            return numbers(calibrate_heston(smile(), 100.0, 0.03, 0.01, s)); });
    }

    TEST(CalibrationStop, HestonUnderHullWhiteRates)
    {
        expect_stoppable([](const StopTest &stop)
                         {
            auto s = heston_lm_settings();
            s.stop = stop;
            return numbers(calibrate_heston_hull_white(smile(), 100.0, 0.03, 0.01, {0.05, 0.01, 0.2, 0.0}, s)); });
    }

    TEST(CalibrationStop, HestonUnderHullWhiteRatesBetweenTheExactSurfacesOfItsSlope)
    {
        // The slope of the gap to the exact prices is the longest part on a
        // hard surface: six exact surfaces, in batches of `jacobian_threads`.
        // On one thread it has more batches than on six, and reads the stop
        // test more often; the rest of the fit does not depend on it.
        const auto readings = [](std::size_t threads)
        {
            std::atomic<std::size_t> n{0};
            auto s = heston_lm_settings();
            s.jacobian_threads = threads;
            s.stop = [&n]
            { ++n; return false; };
            calibrate_heston_hull_white(smile(), 100.0, 0.03, 0.01, {0.05, 0.01, 0.2, 0.0}, s);
            return n.load();
        };
        EXPECT_GE(readings(1), readings(6) + 5);
    }

    TEST(CalibrationStop, SabrSlice)
    {
        expect_stoppable([](const StopTest &stop)
                         {
            std::vector<SABRSliceQuote> quotes;
            for (Real k = 70.0; k <= 130.0; k += 10.0)
            {
                SABRSliceQuote q;
                q.strike = k;
                q.market_iv = sabr_implied_vol(100.0, k, 0.5, {2.0, 0.5, -0.3, 0.7});
                q.weight = 1.0;
                quotes.push_back(q);
            }
            calibration::LevenbergMarquardtSettings s;
            s.stop = stop;
            const auto c = calibrate_sabr_slice(quotes, 100.0, 0.5, 0.5, s);
            return std::vector<Real>{c.params.alpha, c.params.rho, c.params.nu, c.report.rmse}; });
    }

    TEST(CalibrationStop, HullWhite)
    {
        const DiscountCurve curve({0.5, 1.0, 5.0, 20.0}, {std::exp(-0.015), std::exp(-0.03), std::exp(-0.15), std::exp(-0.6)});
        const std::vector<SwaptionVolQuote> quotes{{1.0, 5.0, 0.0100}, {2.0, 5.0, 0.0098}, {5.0, 5.0, 0.0090}, {5.0, 10.0, 0.0085}};
        expect_stoppable([&](const StopTest &stop)
                         {
            const auto c = calibrate_hull_white(curve, curve, quotes, 1, 4, std::nullopt, stop);
            return std::vector<Real>{c.mean_reversion, c.sigma, c.report.rmse}; });
    }

    TEST(CalibrationStop, RoughBergomi)
    {
        std::vector<RoughBergomiTarget> targets;
        for (const Real T : {0.1, 0.25})
            for (const Real k : {-0.1, -0.05, 0.0, 0.05})
                targets.push_back({T, k, 0.2 - 0.3 * k});
        RoughBergomiSurfaceSettings s;
        s.n_paths = 500;
        s.steps_per_year = 80;
        expect_stoppable([&](const StopTest &stop)
                         {
            const auto c = calibrate_rough_bergomi(targets, {0.1, 0.25}, {0.004, 0.0105}, s, kRoughBergomiStart, stop);
            return std::vector<Real>{c.params.H, c.params.eta, c.params.rho, c.iv_rmse}; });
    }

} // namespace quantModeling
