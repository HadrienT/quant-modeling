#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/market/jump_calibration.hpp"
#include "quantModeling/models/equity/sabr.hpp"

#include <cmath>
#include <complex>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 100.0, kRate = 0.03, kDiv = 0.01;
        const std::vector<Real> kBates{0.02, 2.5, 0.035, 0.5, -0.6, 0.8, -0.12, 0.08};
        const std::vector<Real> kMerton{0.15, 0.6, -0.15, 0.1};
        const std::vector<Real> kKou{0.14, 1.2, 0.3, 20.0, 8.0};

        std::vector<HestonCalibrationQuote> surface(JumpModel model, const std::vector<Real> &p)
        {
            std::vector<HestonCalibrationQuote> quotes;
            for (const Real T : {0.03, 0.08, 0.25, 0.5, 1.0, 2.0})
            {
                const Real F = kSpot * std::exp((kRate - kDiv) * T), df = std::exp(-kRate * T);
                std::vector<Real> strikes;
                for (const Real z : {-2.5, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0, 1.5})
                    strikes.push_back(F * std::exp(z * 0.2 * std::sqrt(T)));
                const std::vector<Real> calls = jump_cos_prices(model, p, F, strikes, T, df, true);
                for (std::size_t j = 0; j < strikes.size(); ++j)
                    quotes.push_back({strikes[j], T, black76_implied_vol(calls[j], F, strikes[j], T, df), 1.0});
            }
            return quotes;
        }
    } // namespace

    // phi(0) = 1, and the forward is a martingale: E[F_T / F_0] = phi(-i) = 1,
    // read here off the law itself, a call struck near zero being the forward.
    TEST(JumpCharacteristicFunction, IsALawWhoseMeanIsTheForward)
    {
        for (const auto &[model, p] : {std::pair{JumpModel::Bates, kBates}, {JumpModel::Merton, kMerton}, {JumpModel::Kou, kKou}})
        {
            EXPECT_NEAR(std::abs(jump_log_return_characteristic_function(model, p, 0.0, 0.7) - 1.0), 0.0, 1e-14);
            for (const Real u : {0.5, 3.0, 20.0})
                EXPECT_LE(std::abs(jump_log_return_characteristic_function(model, p, u, 0.7)), 1.0);
            // A digital-free check of the mean: call(K) + K DF -> F DF as K -> 0,
            // on the put the series prices.
            const Real put = jump_cos_prices(model, p, 100.0, {400.0}, 0.7, 1.0, false).front();
            EXPECT_NEAR(put, 300.0, 2e-2); // 400 - E[F_T], less the call struck at 400
        }
    }

    // Merton (1976), eq. (19): the price is the Poisson mixture of
    // Black-Scholes prices of variance sigma^2 T + n delta^2 and forward
    // F exp(-lambda k T) e^{n (mean + delta^2 / 2)}.
    TEST(JumpCosPrices, MertonIsItsSeriesOfBlackScholesPrices)
    {
        const Real F = 101.0, T = 0.4, df = 0.98;
        const Real sigma = kMerton[0], lambda = kMerton[1], mean = kMerton[2], vol = kMerton[3];
        const Real k = std::expm1(mean + 0.5 * vol * vol);
        for (const Real K : {70.0, 95.0, 101.0, 120.0})
        {
            Real series = 0.0, weight = std::exp(-lambda * T);
            for (int n = 0; n < 40; ++n)
            {
                const Real forward = F * std::exp(-lambda * k * T + n * (mean + 0.5 * vol * vol));
                series += weight * black76_call_price(forward, K, T, std::sqrt(sigma * sigma + n * vol * vol / T), df);
                weight *= lambda * T / (n + 1);
            }
            EXPECT_NEAR(jump_cos_prices(JumpModel::Merton, kMerton, F, {K}, T, df, true).front(), series, 1e-8);
        }
    }

    // Kou (2002), section 5.2: 9.14732 for eta1 = 10, eta2 = 5, lambda = 1,
    // p = 0.4, sigma = 0.16, r = 5 %, S = 100, K = 98, T = 0.5.
    TEST(JumpCosPrices, KouReproducesThePapersNumber)
    {
        const Real T = 0.5, df = std::exp(-0.05 * T);
        EXPECT_NEAR(
            jump_cos_prices(JumpModel::Kou, {0.16, 1.0, 0.4, 10.0, 5.0}, 100.0 / df, {98.0}, T, df, true).front(),
            9.14732, 5e-6);
    }

    // No jumps, no change: Bates at a zero intensity is Heston.
    TEST(JumpCosPrices, BatesWithoutJumpsIsHeston)
    {
        std::vector<Real> p = kBates;
        p[5] = 0.0;
        const std::vector<Real> strikes{80.0, 100.0, 115.0};
        const auto bates = jump_cos_prices(JumpModel::Bates, p, 100.0, strikes, 0.5, 0.99, true);
        const auto heston = heston_cos_prices(100.0, strikes, 0.5, 0.99, {p[0], p[1], p[2], p[3], p[4]}, true);
        for (std::size_t j = 0; j < strikes.size(); ++j)
            EXPECT_DOUBLE_EQ(bates[j], heston[j]);
    }

    TEST(JumpCalibration, RepricesASurfaceTheModelMade)
    {
        for (const auto &[model, truth] : {std::pair{JumpModel::Merton, kMerton}, {JumpModel::Kou, kKou}})
        {
            const JumpCalibration fit = calibrate_jumps(model, surface(model, truth), kSpot, kRate, kDiv, {},
                                                        std::nullopt, heston_lm_settings(), 0.0);
            EXPECT_EQ(fit.n_unpriced, 0u);
            EXPECT_EQ(fit.n_maturities, 6u);
            EXPECT_LT(fit.iv_rmse, 2e-5) << static_cast<int>(model);
            EXPECT_NEAR(fit.params[0], truth[0], 2e-3); // the diffusion's vol
            EXPECT_NEAR(fit.params[1], truth[1], 0.1);  // the intensity
        }
    }

    // Bates on its own surface, with its prior: the fit within 10 bp, where
    // Heston misses the short smile by several times more, and the jumps'
    // contribution to the variance, lambda E[J^2], found.
    TEST(JumpCalibration, BatesFitsTheShortSmileHestonCannot)
    {
        const auto quotes = surface(JumpModel::Bates, kBates);
        const HestonCalibration heston = calibrate_heston(quotes, kSpot, kRate, kDiv);
        const JumpCalibration fit = calibrate_jumps(JumpModel::Bates, quotes, kSpot, kRate, kDiv, {}, heston.params);
        EXPECT_LT(fit.iv_rmse, 1e-3);
        EXPECT_GT(heston.iv_rmse, 3.0 * fit.iv_rmse);
        const auto variance = [](const std::vector<Real> &p)
        { return p[5] * (p[6] * p[6] + p[7] * p[7]); };
        EXPECT_NEAR(variance(fit.params), variance(kBates), 0.25 * variance(kBates));
    }

    // The profile holds the intensity where asked, in order, and (without a
    // prior) no held fit beats the free one.
    TEST(JumpCalibration, NoHeldIntensityBeatsTheFreeFit)
    {
        const auto quotes = surface(JumpModel::Merton, kMerton);
        const JumpCalibration fit = calibrate_jumps(JumpModel::Merton, quotes, kSpot, kRate, kDiv, {2.0, 0.2, 0.6},
                                                    std::nullopt, heston_lm_settings(), 0.0);
        ASSERT_EQ(fit.profile.size(), 3u);
        EXPECT_DOUBLE_EQ(fit.profile[0].intensity, 0.2);
        EXPECT_DOUBLE_EQ(fit.profile[2].params[1], 2.0);
        for (const JumpProfilePoint &p : fit.profile)
            EXPECT_GE(p.iv_rmse, fit.iv_rmse - 1e-7);
        EXPECT_LT(fit.profile[1].iv_rmse, fit.profile[0].iv_rmse); // 0.6, the truth, fits better than 0.2
    }

    TEST(JumpCalibration, RejectsAnEmptyOrMalformedSurface)
    {
        EXPECT_THROW(calibrate_jumps(JumpModel::Merton, {}, kSpot, kRate, kDiv), InvalidInput);
        EXPECT_THROW(calibrate_jumps(JumpModel::Merton, {{100.0, 0.5, -0.2, 1.0}}, kSpot, kRate, kDiv), InvalidInput);
        EXPECT_THROW(jump_cos_prices(JumpModel::Kou, {0.2}, 100.0, {100.0}, 1.0, 1.0, true), InvalidInput);
    }
} // namespace quantModeling
