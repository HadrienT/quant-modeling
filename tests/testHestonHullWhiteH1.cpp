#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "support/short_rate_oracle.hpp"

#include <cmath>
#include <iostream>
#include <vector>

// Grzelak-Oosterlee's H1-HW approximation of Heston-Hull-White, and the
// Heston fit under Hull-White rates it serves (issue 616):
// engines/analytic/heston_hull_white_h1.hpp, market/heston_calibration.hpp.
namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::rates;
    } // namespace

    TEST(HestonHullWhiteH1, ExpectedSqrtVarianceMatchesTheSeries)
    {
        // E[sqrt(v_t)] against the series of Grzelak & Oosterlee's (3.9)
        // summed term by term at 40 digits (mpmath, 2026-12-14): Feller
        // violated 25-fold (BENCHOP-SLV problem 3's variance), satisfied,
        // from v = 0, and short times where the cumulant expansion takes
        // over (lambda/2 = 2962 and 88888).
        struct Case
        {
            double v, kappa, theta, xi, t, expected;
        };
        const Case cases[] = {
            {0.04, 0.5, 0.04, 1.0, 0.01, 0.19342696626705087},
            {0.04, 0.5, 0.04, 1.0, 0.1, 0.13696557518268917},
            {0.04, 0.5, 0.04, 1.0, 1.0, 0.074212281417469873},
            {0.04, 0.5, 0.04, 1.0, 10.0, 0.067241138992258451},
            {0.0, 0.5, 0.04, 1.0, 0.1, 0.014849492656163144},
            {0.04, 1.5, 0.04, 0.3, 1.0, 0.18301231404119702},
            {0.04, 1.5, 0.04, 0.3, 0.001, 0.19994381064545107},
            {0.04, 1.5, 0.04, 0.3, 0.0003, 0.1999831304580324},
            {0.04, 1.5, 0.04, 0.3, 1e-5, 0.19999943750606446},
            {0.09, 2.0, 0.05, 0.4, 0.05, 0.29038598261920267},
        };
        for (const Case &c : cases)
            EXPECT_NEAR(heston_expected_sqrt_variance(c.v, c.kappa, c.theta, c.xi, c.t), c.expected,
                        1e-13 * c.expected)
                << "v=" << c.v << " t=" << c.t;
        EXPECT_DOUBLE_EQ(heston_expected_sqrt_variance(0.04, 1.0, 0.04, 0.5, 0.0), 0.2);
    }

    TEST(HestonHullWhiteH1, IsExactWithoutRatesCorrelations)
    {
        // rho_{S,r} = rho_{v,r} = 0: Heston on the forward times an
        // independent log-normal bond, the exact price (the Lewis oracle).
        // BENCHOP-SLV problem 3 (von Sydow et al. 2019, Table A7) to its
        // published digits, and a Feller-satisfied case on three strikes.
        const double P3 = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const HestonParams p3{0.04, 0.5, 0.04, 1.0, -0.9};
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const double h1 = h1hw_cos_prices(spots[i] / P3, {100.0}, 10.0, P3, p3, {0.08, 0.09, 0.0, 0.0}, true)[0];
            EXPECT_NEAR(h1, published[i], 2e-8 * published[i]) << "S0=" << spots[i];
        }
        const double T = 5.0, P = std::exp(-0.04 * T), S = 100.0, F = S * std::exp(-0.01 * T) / P;
        const orc::HestonHullWhiteOracle oracle{S * std::exp(-0.01 * T), T, P, 0.05, 2.0, 0.04, 0.4, -0.6, 0.1, 0.015};
        const std::vector<double> strikes{60.0, 100.0, 160.0};
        const auto h1 = h1hw_cos_prices(F, strikes, T, P, {0.05, 2.0, 0.04, 0.4, -0.6}, {0.1, 0.015, 0.0, 0.0}, true);
        for (std::size_t k = 0; k < strikes.size(); ++k)
            EXPECT_NEAR(h1[k], oracle.call(strikes[k]), 1e-9 * oracle.call(strikes[k])) << "K=" << strikes[k];
    }

    TEST(HestonHullWhiteH1, VanishingVolOfVolIsBlackScholesUnderHullWhite)
    {
        // xi -> 0 with v0 = theta and rho_{S,v} = 0: sqrt(v) is the constant
        // sqrt(theta), so H1-HW's replacement of sqrt(v) by its mean is exact
        // and the price is Rabinovitch's for any rho_{S,r}, rho_{v,r} = 0.
        // The gap left is O(xi^2): 2.4e-4, 2.4e-6, 2.3e-8 at xi = 1e-2, 1e-3,
        // 1e-4 (measured 2026-12-14); below 1e-4 Heston's characteristic
        // function loses digits to the kappa theta / xi^2 factor.
        const double T = 10.0, P = std::exp(-0.045 * T), F = 100.0 * std::exp(-0.01 * T) / P;
        for (const double rho_sr : {-0.6, 0.0, 0.5})
            for (const double K : {70.0, 100.0, 140.0})
            {
                const double V = orc::hybrid_forward_variance(0.2, 0.05, 0.02, rho_sr, T);
                const double exact = orc::black_forward_call(100.0, K, 0.01, P, T, V);
                const double h1 =
                    h1hw_cos_prices(F, {K}, T, P, {0.04, 1.5, 0.04, 1e-4, 0.0}, {0.05, 0.02, rho_sr, 0.0}, true)[0];
                EXPECT_NEAR(h1, exact, 2e-9 * exact) << "rho_sr=" << rho_sr << " K=" << K;
            }
    }

    TEST(HestonHullWhiteH1, PutCallParityAndTheCorrelationInterval)
    {
        const double T = 3.0, P = std::exp(-0.03 * T), F = 105.0;
        const HestonParams h{0.05, 1.2, 0.06, 0.7, -0.6};
        const HullWhiteRatesForEquity r{0.04, 0.012, 0.25, -0.35};
        const std::vector<double> strikes{70.0, 105.0, 150.0};
        const auto calls = h1hw_cos_prices(F, strikes, T, P, h, r, true);
        const auto puts = h1hw_cos_prices(F, strikes, T, P, h, r, false);
        for (std::size_t k = 0; k < strikes.size(); ++k)
            EXPECT_NEAR(calls[k] - puts[k], P * (F - strikes[k]), 1e-10 * F) << "K=" << strikes[k];
        // The rho_{S,v} interval keeps the 3 x 3 correlation matrix PSD:
        // its determinant vanishes at both ends.
        const CorrelationInterval band = spot_variance_correlation_interval(0.25, -0.35);
        for (const double rsv : {band.lo, band.hi})
        {
            const double det = 1.0 - rsv * rsv - 0.25 * 0.25 - 0.35 * 0.35 + 2.0 * rsv * 0.25 * -0.35;
            EXPECT_NEAR(det, 0.0, 1e-14);
        }
        EXPECT_LT(band.lo, -0.9);
        EXPECT_GT(band.hi, 0.7);
    }

    TEST(HestonHullWhiteH1, CalibrationUnderRatesRecoversTheParameters)
    {
        // A surface made by H1-HW itself (Heston + Hull-White a = 0.05,
        // sigma_r = 1.5 %, rho_{S,r} = 0.3, rho_{v,r} = -0.2) is fitted back
        // by calibrate_heston_hull_white to rounding, and the parameters come
        // back; the deterministic-rate fit (calibrate_heston) of the same
        // surface puts the bond's variance into Heston's and misses the
        // long end.
        // Every route the calibration ends on, each on a surface it made
        // itself (the exact one is the default since issue 769).
        for (const auto approximation : {HestonHullWhiteApproximation::H1, HestonHullWhiteApproximation::H1Linear,
                                         HestonHullWhiteApproximation::Exact})
        {
            const double spot = 100.0, rate = 0.035, dividend = 0.01;
            const HestonParams truth{0.045, 1.8, 0.05, 0.6, -0.65};
            const HullWhiteRatesForEquity rates{0.05, 0.015, 0.3, -0.2, approximation};
            std::vector<HestonCalibrationQuote> quotes;
            for (const double T : {0.25, 0.5, 1.0, 2.0, 5.0, 10.0})
            {
                const double P = std::exp(-rate * T), F = spot * std::exp((rate - dividend) * T);
                std::vector<double> strikes;
                for (const double m : {-0.3, -0.15, 0.0, 0.15, 0.3})
                    strikes.push_back(F * std::exp(m * std::sqrt(T)));
                const auto calls = approximation == HestonHullWhiteApproximation::H1
                                       ? h1hw_cos_prices(F, strikes, T, P, truth, rates, true)
                                   : approximation == HestonHullWhiteApproximation::H1Linear
                                       ? h1linear_hw_cos_prices(F, strikes, T, P, truth, rates, true)
                                       : hhw_exact_cos_prices(F, strikes, T, P, truth, rates, true);
                for (std::size_t k = 0; k < strikes.size(); ++k)
                    quotes.push_back({strikes[k], T, black76_implied_vol(calls[k], F, strikes[k], T, P), 1.0});
            }
            const HestonCalibration fit = calibrate_heston_hull_white(quotes, spot, rate, dividend, rates);
            std::cout << "[h1hw] fit iv_rmse " << fit.iv_rmse << " worst " << fit.iv_worst << ": v0 " << fit.params.v0
                      << " kappa " << fit.params.kappa << " theta " << fit.params.theta << " xi " << fit.params.xi
                      << " rho " << fit.params.rho << "\n";
            EXPECT_LT(fit.iv_rmse, 1e-6);
            EXPECT_EQ(fit.n_unpriced, 0u);
            EXPECT_NEAR(fit.params.v0, truth.v0, 1e-4);
            EXPECT_NEAR(fit.params.kappa, truth.kappa, 2e-2);
            EXPECT_NEAR(fit.params.theta, truth.theta, 1e-4);
            EXPECT_NEAR(fit.params.xi, truth.xi, 5e-3);
            EXPECT_NEAR(fit.params.rho, truth.rho, 2e-3);

            const HestonCalibration flat = calibrate_heston(quotes, spot, rate, dividend);
            std::cout << "[h1hw] deterministic-rate fit iv_rmse " << flat.iv_rmse << ": theta " << flat.params.theta
                      << "\n";
            EXPECT_GT(flat.iv_rmse, 20.0 * fit.iv_rmse);
            EXPECT_GT(flat.params.theta, truth.theta); // the bond's variance lands in Heston's
        }
    }

    TEST(HestonHullWhiteH1, TheExactFitOnTheGapIsTheFullExactFit)
    {
        // Issue 769: the exact stage refits the linear stand-in plus its gap
        // to the exact route, measured with its slope in the parameters (#789).
        // Held constant, the gap leaves the fit off the exact route's optimum
        // where the model misses the surface: here a smile the five
        // parameters miss by tens of bp, as they do a real one. Against
        // Levenberg-Marquardt run on the exact route itself to convergence,
        // no vol of the fit moves by more than the issue's 0.1 bp, and 0.02
        // away from rho_{v,r} = +0.5, whose valley is flatter. Measured here:
        // under 0.002 and 0.045 bp; 0.07, 0.05 and 0.21 with the gap held
        // constant. On stored surfaces: WP 34 "§ #789".
        const double spot = 100.0, rate = 0.045, dividend = 0.01;
        struct Case
        {
            double rho_variance, tolerance_bp;
        };
        for (const auto [rho_variance, tolerance_bp] : {Case{0.0, 0.02}, Case{-0.29, 0.02}, Case{0.5, 0.1}})
        {
            const HullWhiteRatesForEquity rates{0.03, 0.01, 0.28, rho_variance};
            const HestonParams shape{0.048, 3.1, 0.058, 1.1, -0.74};
            std::vector<HestonCalibrationQuote> quotes;
            for (const double T : {0.1, 0.25, 0.5, 1.0, 2.0})
            {
                const double P = std::exp(-rate * T), F = spot * std::exp((rate - dividend) * T);
                for (const double m : {-0.3, -0.15, 0.0, 0.1, 0.2})
                {
                    const double K = F * std::exp(m * std::sqrt(T));
                    const double iv = black76_implied_vol(heston_cos_price(F, K, T, P, shape, true), F, K, T, P);
                    quotes.push_back({K, T, iv + 0.006 * std::sin(20.0 * m + 3.0 * T), 1.0});
                }
            }
            const HestonCalibration fit = calibrate_heston_hull_white(quotes, spot, rate, dividend, rates);
            const HestonSurfaceObjective exact(quotes, spot, rate, dividend, {}, rates);
            ASSERT_TRUE(exact.exact_route());
            auto settings = heston_lm_settings();
            settings.cost_tol = 1e-13;
            settings.gradient_tol = 1e-12;
            settings.central_differences = true;
            settings.fd_step = 1e-5;
            const auto full = calibration::levenberg_marquardt(exact, HestonSurfaceObjective::pack(fit.params), settings);
            const auto best = exact.implied_vol_errors(HestonSurfaceObjective::unpack(full.params));
            // The vols reported are the exact route's at the parameters returned.
            const auto reported = exact.implied_vol_errors(fit.params);
            double moved = 0.0;
            for (std::size_t i = 0; i < quotes.size(); ++i)
            {
                EXPECT_DOUBLE_EQ(fit.iv_errors[i], reported[i]);
                moved = std::max(moved, 1e4 * std::abs(reported[i] - best[i]));
            }
            std::cout << "[hhw] rho_vr " << rho_variance << ": rmse " << 1e4 * fit.iv_rmse << " bp, " << fit.report.iterations
                      << " iterations; largest move to the full exact fit " << moved << " bp\n";
            EXPECT_GT(1e4 * fit.iv_rmse, 10.0);
            EXPECT_LT(moved, tolerance_bp);
        }
    }

    TEST(HestonHullWhiteH1, CalibrationKeepsTheCorrelationMatrixPositive)
    {
        // rho_{S,r} = 0.8 and rho_{v,r} = 0.6 leave rho_{S,v} in
        // [0.48 - 0.48, 0.48 + 0.48] = [0, 0.96]: a skewed surface whose
        // Heston rho would be negative is fitted at the interval's edge.
        const double spot = 100.0, rate = 0.03, dividend = 0.0;
        const HestonParams skewed{0.04, 1.5, 0.04, 0.5, -0.7};
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.5, 1.0, 2.0})
        {
            const double P = std::exp(-rate * T), F = spot * std::exp(rate * T);
            for (const double m : {-0.2, 0.0, 0.2})
            {
                const double K = F * std::exp(m * std::sqrt(T));
                const double c = heston_cos_price(F, K, T, P, skewed, true);
                quotes.push_back({K, T, black76_implied_vol(c, F, K, T, P), 1.0});
            }
        }
        const HullWhiteRatesForEquity rates{0.05, 0.01, 0.8, 0.6};
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, spot, rate, dividend, rates);
        const CorrelationInterval band = spot_variance_correlation_interval(0.8, 0.6);
        EXPECT_GE(fit.params.rho, band.lo);
        EXPECT_LE(fit.params.rho, band.hi);
        // On the edge (the bound is 1e-3 inside the band), and at an optimum
        // there: the fit ends by its tolerance, not by the cap (#789).
        EXPECT_NEAR(fit.params.rho, band.lo, 1.1e-3);
        EXPECT_TRUE(fit.report.converged);
        EXPECT_THROW(calibrate_heston_hull_white(quotes, spot, rate, dividend, {0.05, 0.01, 1.0, 0.0}), InvalidInput);
    }

    // ---- H2-HW (issue 664): Grzelak & Oosterlee's stochastic approximation ----

    TEST(HestonHullWhiteH2, IsHestonWithoutRateVolAndH1WithoutRatesCorrelations)
    {
        // sigma_r = 0: the forward is Heston's whatever the correlations.
        // rho_{S,r} = rho_{v,r} = 0: Heston times an independent bond, where
        // H1-HW is exact; BENCHOP-SLV problem 3 to its published digits.
        const double T = 3.0, P = std::exp(-0.03 * T), F = 104.0;
        const HestonParams h{0.05, 1.2, 0.06, 0.7, -0.6};
        const std::vector<double> strikes{60.0, 104.0, 170.0};
        const auto heston = heston_cos_prices(F, strikes, T, P, h, true);
        const auto h2 = h2hw_cos_prices(F, strikes, T, P, h, {0.04, 0.0, 0.4, -0.3}, true);
        for (std::size_t k = 0; k < strikes.size(); ++k)
            EXPECT_NEAR(h2[k], heston[k], 1e-13 * heston[k]) << "K=" << strikes[k];

        const double P3 = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const HestonParams p3{0.04, 0.5, 0.04, 1.0, -0.9};
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const double h1 = h1hw_cos_prices(spots[i] / P3, {100.0}, 10.0, P3, p3, {0.08, 0.09, 0.0, 0.0}, true)[0];
            const double h2v = h2hw_cos_prices(spots[i] / P3, {100.0}, 10.0, P3, p3, {0.08, 0.09, 0.0, 0.0}, true)[0];
            EXPECT_NEAR(h2v, h1, 1e-14 * h1) << "S0=" << spots[i];
            EXPECT_NEAR(h2v, published[i], 2e-8 * published[i]) << "S0=" << spots[i];
        }
    }

    TEST(HestonHullWhiteH2, PsiMatchesTheVarianceOfSqrtV)
    {
        // psi^2 = d/dt Var[sqrt(v_t)]: psi(0)^2 = xi^2 / 4 (Ito on sqrt(v)),
        // and its integral is E[v_t] - E[sqrt(v_t)]^2. 40-point Gauss-Legendre
        // on [0, t] against the closed form: 1.2e-7 relative at t = 0.5
        // (measured 2026-12-17), the central difference inside psi (step
        // 1e-3 t, truncation ~1e-7), hence 5e-7.
        const HestonParams h{0.04, 1.5, 0.05, 0.4, -0.5};
        EXPECT_DOUBLE_EQ(H2HWCharacteristicFunction::sqrt_variance_variance_rate(h, 0.0), 0.04);
        EXPECT_NEAR(H2HWCharacteristicFunction::sqrt_variance_variance_rate(h, 1e-6), 0.04, 1e-6);
        // 20-point Gauss-Legendre, the positive half (the H1-HW quadrature's).
        const double x[10] = {0.0765265211334973, 0.2277858511416451, 0.3737060887154195, 0.5108670019508271,
                              0.6360536807265150, 0.7463319064601508, 0.8391169718222188, 0.9122344282513259,
                              0.9639719272779138, 0.9931285991850949};
        const double w[10] = {0.1527533871307258, 0.1491729864726037, 0.1420961093183820, 0.1316886384491766,
                              0.1181945319615184, 0.1019301198172404, 0.0832767415767048, 0.0626720483341091,
                              0.0406014298003869, 0.0176140071391521};
        for (const double t : {0.5, 2.0})
        {
            double integral = 0.0;
            for (int half = 0; half < 2; ++half) // [0, t/2] and [t/2, t]
            {
                const double m = 0.25 * t + 0.5 * t * half, r = 0.25 * t;
                for (int i = 0; i < 10; ++i)
                    for (const double s : {-1.0, 1.0})
                        integral += r * w[i] * H2HWCharacteristicFunction::sqrt_variance_variance_rate(h, m + s * r * x[i]);
            }
            const double ev = h.theta + (h.v0 - h.theta) * std::exp(-h.kappa * t);
            const double phi = heston_expected_sqrt_variance(h.v0, h.kappa, h.theta, h.xi, t);
            std::cout << "[h2hw] t = " << t << ": int psi^2 relative error " << integral / (ev - phi * phi) - 1.0
                      << "\n";
            EXPECT_NEAR(integral, ev - phi * phi, 5e-7 * (ev - phi * phi)) << "t=" << t;
        }
    }

    TEST(HestonHullWhiteH2, MeshConvergesAndPutCallParityHolds)
    {
        // The exponential trapezoid with Richardson extrapolation: the
        // default 128 intervals against 2048 (against 4096 in the bench,
        // measured 2026-12-16: 1.3e-7
        // (BENCHOP-SLV 3 with rho_{S,r} = -0.5, rho_{v,r} = 0.5) and 3.5e-8
        // (Grzelak-Oosterlee's Table 4.1 at rho_{x,r} = 0.8) relative,
        // fourth order from 64 intervals on (benchmarks/heston_hull_white_h2.cpp mesh).
        struct Case
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, P;
        };
        const Case cases[] = {
            {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, -0.5, 0.5}, 10.0, orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0)},
            {{0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0, orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0)},
        };
        for (const Case &c : cases)
        {
            const double F = 100.0 / c.P;
            const std::vector<double> strikes{0.5 * F, F, 2.0 * F};
            const H2HWCharacteristicFunction fine(c.h, c.r, c.T, 2048);
            const auto ref = cos_prices([&fine](Real u)
                                        { return fine(u); }, F, strikes, c.P, true);
            const auto calls = h2hw_cos_prices(F, strikes, c.T, c.P, c.h, c.r, true);
            const auto puts = h2hw_cos_prices(F, strikes, c.T, c.P, c.h, c.r, false);
            for (std::size_t k = 0; k < strikes.size(); ++k)
            {
                EXPECT_NEAR(calls[k], ref[k], 3e-7 * ref[k]) << "K/F=" << strikes[k] / F;
                EXPECT_NEAR(calls[k] - puts[k], c.P * (F - strikes[k]), 1e-10 * F) << "K/F=" << strikes[k] / F;
            }
        }
        EXPECT_THROW(H2HWCharacteristicFunction(cases[0].h, cases[0].r, 10.0, 127), InvalidInput);
    }

    TEST(HestonHullWhiteH2, IsNoCharacteristicFunctionOnceVarianceOfSqrtVStopsGrowing)
    {
        // H2-HW's stand-in for sqrt(v) is Gaussian with psi^2 = d/dt
        // Var[sqrt(v_t)], floored at 0. Where Var[sqrt(v)] has saturated
        // (kappa t large) or decreases (v0 > theta), psi = 0: E grows like
        // u^2 undamped there, then 1/2 psi^2 E^2 near t = 0 outgrows Heston's
        // decay, and |phi(u)| exceeds 1 -- no distribution has that. On SPY's
        // fit (kappa 3.31) at T = 10 it does from u = 40 (|phi| ~ 2e3,
        // measured 2026-12-16); on Grzelak-Oosterlee's Table 4.1 (kappa 1.2,
        // v0 = theta, rho_{x,r} = 0.8) only from u = 272, past what COS reads
        // at T = 10. This is why the calibration keeps H1-HW (issue 664).
        const HestonParams spy{0.0485, 3.31, 0.0374, 1.0, -0.65};
        const HullWhiteRatesForEquity r{0.03, 0.01, 0.278, 0.0};
        EXPECT_LT(H2HWCharacteristicFunction::sqrt_variance_variance_rate(spy, 1.0), 0.0);
        const H2HWCharacteristicFunction h2(spy, r, 10.0);
        const H1HWCharacteristicFunction h1(spy, r, 10.0);
        EXPECT_GT(std::abs(h2(40.0)), 1.0);
        EXPECT_LT(std::abs(h1(40.0)), 1e-30);
        const H2HWCharacteristicFunction table41({0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0);
        for (double u = 0.5; u <= 250.0; u += 0.5)
            ASSERT_LE(std::abs(table41(u)), 1.0 + 1e-12) << "u=" << u;
        EXPECT_GT(std::abs(table41(280.0)), 1.0);
    }

    // ---- The linear stand-in (issue 714): sqrt(v) regressed on v ----

    TEST(HestonHullWhiteH1Linear, ThreeHalvesMomentMatchesTheSeries)
    {
        // E[v_t^{3/2}] = c^{3/2} 2^{3/2} Gamma(d/2 + 3/2) / Gamma(d/2)
        // 1F1(-3/2; d/2; -lambda/2) at 40 digits (mpmath hyp1f1, 2026-12-17),
        // on ExpectedSqrtVarianceMatchesTheSeries' cases: the series and,
        // at lambda/2 = 88888, the expansion around the mean.
        struct Case
        {
            double v, kappa, theta, xi, t, sqrt_mean, three_halves;
        };
        const Case cases[] = {
            {0.04, 0.5, 0.04, 1.0, 0.01, 0.19342696626705087, 0.0087341609978762542},
            {0.04, 0.5, 0.04, 1.0, 0.1, 0.13696557518268917, 0.013853514516931132},
            {0.04, 0.5, 0.04, 1.0, 1.0, 0.074212281417469872, 0.029989077002374051},
            {0.04, 0.5, 0.04, 1.0, 10.0, 0.06724113899225845, 0.036309419890414261},
            {0.0, 0.5, 0.04, 1.0, 0.1, 0.014849492656163143, 0.00039107788346528862},
            {0.04, 1.5, 0.04, 0.3, 1.0, 0.18301231404119701, 0.0099507542159977196},
            {0.04, 1.5, 0.04, 0.3, 0.001, 0.19994381064545106, 0.008006738936582453},
            {0.04, 1.5, 0.04, 0.3, 0.0003, 0.19998313045803239, 0.0080020240036120593},
            {0.04, 1.5, 0.04, 0.3, 1e-5, 0.19999943750606445, 0.0080000674988925889},
            {0.09, 2.0, 0.05, 0.4, 0.05, 0.29038598261920267, 0.026115581365493867},
        };
        for (const Case &c : cases)
        {
            const HestonSqrtVarianceMoments m = heston_sqrt_variance_moments(c.v, c.kappa, c.theta, c.xi, c.t);
            EXPECT_NEAR(m.sqrt_mean, c.sqrt_mean, 1e-13 * c.sqrt_mean) << "v=" << c.v << " t=" << c.t;
            EXPECT_NEAR(m.three_halves, c.three_halves, 1e-13 * c.three_halves) << "v=" << c.v << " t=" << c.t;
            // Cauchy-Schwarz: E[v]^2 <= E[sqrt(v)] E[v^{3/2}].
            const double mean_v = c.theta + (c.v - c.theta) * std::exp(-c.kappa * c.t);
            EXPECT_LE(mean_v * mean_v, m.sqrt_mean * m.three_halves * (1.0 + 1e-14));
        }
        // The regression's tangent limit at t -> 0: b -> 1 / (2 sqrt(v0)).
        const HestonParams h{0.04, 1.5, 0.04, 0.3, -0.5};
        const auto [a0, b0] = H1LinearHWCharacteristicFunction::sqrt_variance_regression(h, 0.0);
        EXPECT_DOUBLE_EQ(b0, 2.5);
        EXPECT_DOUBLE_EQ(a0, 0.1);
        const auto [a1, b1] = H1LinearHWCharacteristicFunction::sqrt_variance_regression(h, 1e-4);
        EXPECT_NEAR(b1, 2.5, 1e-2);
        EXPECT_NEAR(a1, 0.1, 1e-3);
    }

    TEST(HestonHullWhiteH1Linear, IsExactWithoutRatesCorrelations)
    {
        // With rho_{S,r} = rho_{v,r} = 0 the regression drops out: the
        // intervals step Heston's own Riccati equation exactly, and the
        // price is BENCHOP-SLV problem 3's published one (Table A7).
        const double P3 = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const HestonParams p3{0.04, 0.5, 0.04, 1.0, -0.9};
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const double p =
                h1linear_hw_cos_prices(spots[i] / P3, {100.0}, 10.0, P3, p3, {0.08, 0.09, 0.0, 0.0}, true)[0];
            EXPECT_NEAR(p, published[i], 2e-8 * published[i]) << "S0=" << spots[i];
        }
    }

    TEST(HestonHullWhiteH1Linear, MeshConvergesAtSecondOrderAndPutCallParityHolds)
    {
        // Midpoint-frozen coefficients, each interval solved exactly: second
        // order in plain intervals (32 and 64 against 1024), and the default
        // Richardson extrapolation from 12 and 24 against 1024 plain: within
        // 0.025 bp of implied vol on every case of WP 34 "§ #714", 1.2e-5
        // relative here at worst (SPY's fit at T = 2, K = 1.6 F, a price of
        // 0.097; measured 2026-12-17).
        struct Case
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, P;
        };
        const Case cases[] = {
            {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, -0.5, 0.5}, 10.0, orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0)},
            {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, 0.5, -0.5}, 10.0, orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0)},
            {{0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0, orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0)},
            {{0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, 0.5}, 2.0, std::exp(-0.08)},
        };
        for (const Case &c : cases)
        {
            const double F = 100.0 / c.P;
            const std::vector<double> strikes{0.6 * F, F, 1.6 * F};
            auto price = [&](std::size_t n)
            {
                const H1LinearHWCharacteristicFunction phi(c.h, c.r, c.T, n, false);
                return cos_prices([&phi](Real u)
                                  { return phi(u); }, F, strikes, c.P, true);
            };
            const auto ref = price(1024), p32 = price(32), p64 = price(64);
            const auto calls = h1linear_hw_cos_prices(F, strikes, c.T, c.P, c.h, c.r, true);
            const auto puts = h1linear_hw_cos_prices(F, strikes, c.T, c.P, c.h, c.r, false);
            for (std::size_t k = 0; k < strikes.size(); ++k)
            {
                EXPECT_NEAR(calls[k], ref[k], 2e-5 * ref[k]) << "K/F=" << strikes[k] / F;
                EXPECT_NEAR(p64[k], ref[k], 5e-5 * ref[k]) << "K/F=" << strikes[k] / F;
                // Second order: halving the step divides the error by about 4
                // or more (13 to 16 on BENCHOP-SLV 3 at (0.5, -0.5), measured
                // 2026-12-17); 3.5 leaves room for the pre-asymptotic cells.
                const double e32 = std::abs(p32[k] - ref[k]), e64 = std::abs(p64[k] - ref[k]);
                if (e32 > 1e-9 * ref[k])
                {
                    EXPECT_GT(e32 / e64, 3.5) << "K/F=" << strikes[k] / F;
                }
                EXPECT_NEAR(calls[k] - puts[k], c.P * (F - strikes[k]), 1e-10 * F) << "K/F=" << strikes[k] / F;
            }
        }
    }

    TEST(HestonHullWhiteH1Linear, MeshResolvesTheRegressionNearTimeZero)
    {
        // b(t) is steepest next to t = 0 on BENCHOP-SLV 3 with rho_{S,r} > 0
        // (from 2.5, uncapped). Issue 770 suspected the default 12 and 24
        // intervals there of the 0.56 to 0.79 bp between this function and an
        // independent Python one; the Python's COS range was at fault
        // (benchmarks/research/746-hhw-feller/linear_reference_check.py).
        // Against 16384 plain intervals the default is within 0.025 bp of
        // implied vol on both pairs of correlations (measured 2026-12-19),
        // hence 0.03.
        const double P = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0), F = 100.0 / P;
        const HestonParams p3{0.04, 0.5, 0.04, 1.0, -0.9};
        const std::vector<double> strikes{0.6 * F, F, 1.6 * F};
        for (const double rho : {-0.5, 0.5})
        {
            const HullWhiteRatesForEquity r{0.08, 0.09, rho, -rho};
            const H1LinearHWCharacteristicFunction phi(p3, r, 10.0, 16384, false);
            const auto ref = cos_prices([&phi](Real u)
                                        { return phi(u); }, F, strikes, P, true);
            const auto p = h1linear_hw_cos_prices(F, strikes, 10.0, P, p3, r, true);
            for (std::size_t k = 0; k < strikes.size(); ++k)
                EXPECT_NEAR(1e4 * black76_implied_vol(p[k], F, strikes[k], 10.0, P),
                            1e4 * black76_implied_vol(ref[k], F, strikes[k], 10.0, P), 0.03)
                    << "rho_sr=" << rho << " K/F=" << strikes[k] / F;
        }
    }

    TEST(HestonHullWhiteH1Linear, StaysACharacteristicFunctionWhereH2HwIsNot)
    {
        // |phi(u)| <= 1 on the cases where H2-HW's exceeds 1 (SPY's fit at
        // xi 1 and T = 10, #616's case at rho_{v,r} = 0.5) and on BENCHOP-SLV 3.
        struct Case
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T;
        };
        const Case cases[] = {
            {{0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, 0.0}, 10.0},
            {{0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, 0.5}, 10.0},
            {{0.04, 1.5, 0.04, 0.5, -0.5}, {0.05, 0.03, 0.3, 0.5}, 10.0},
            {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, -0.5, 0.5}, 10.0},
            {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, 0.5, -0.5}, 10.0},
        };
        for (const Case &c : cases)
        {
            const H1LinearHWCharacteristicFunction phi(c.h, c.r, c.T);
            EXPECT_NEAR(std::abs(phi(0.0)), 1.0, 1e-14);
            for (double u = 0.25; u <= 400.0; u += 0.25)
                ASSERT_LE(std::abs(phi(u)), 1.0 + 1e-12) << "u=" << u;
        }
    }

    TEST(HestonHullWhiteH1Linear, TracksTheMonteCarloWhereH1HwDoesNot)
    {
        // The Monte-Carlo model's prices recorded in
        // benchmarks/results/2026-12-17-664-h2-hw.txt (QE, dt = 1/48, 2^21 or
        // 2^22 paths; BENCHOP-SLV 3's Rao-Blackwellised, WP 34 "§ #770"),
        // against both approximations, in implied vol. The
        // linear stand-in is within 2 MC standard errors + 1 bp on the
        // SPY-like and Table 4.1 cells where H1-HW misses by 6 to 25 bp
        // (measured 2026-12-17, WP 34 "§ #714"); on BENCHOP-SLV 3 (Feller
        // ratio 0.04, sigma_r 9 %) it cuts H1-HW's miss by a factor 5 or
        // more but stays 17 to 30 bp off: -30 and -21 bp at (rho_{S,r},
        // rho_{v,r}) = (-0.5, 0.5), +17 and +23 bp at (0.5, -0.5).
        struct Cell
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, P, q, K, mc, se, bound_bp;
        };
        const double P3 = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const double P41 = orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0);
        const HestonParams spy1{0.0485, 3.31, 0.0374, 1.0, -0.65}, p3{0.04, 0.5, 0.04, 1.0, -0.9};
        const HestonParams t41{0.06, 1.2, 0.06, 0.5, -0.3};
        const Cell cells[] = {
            {spy1, {0.03, 0.01, 0.278, 0.0}, 10.0, std::exp(-0.4), 0.012, 51.238, 56.10455, 0.00141, 0.0},
            {spy1, {0.03, 0.01, 0.278, 0.0}, 10.0, std::exp(-0.4), 0.012, 132.313, 21.47525, 0.01401, 0.0},
            {spy1, {0.03, 0.01, 0.278, 0.0}, 10.0, std::exp(-0.4), 0.012, 341.673, 1.09383, 0.00529, 0.0},
            {spy1, {0.03, 0.01, 0.278, 0.5}, 10.0, std::exp(-0.4), 0.012, 341.673, 1.30458, 0.00661, 0.0},
            {t41, {1.2, 0.05, 0.8, 0.0}, 10.0, P41, 0.0, 40.0, 74.49659, 0.00070, 1.5}, // 2.2 bp, deep in the money
            {t41, {1.2, 0.05, 0.8, 0.0}, 10.0, P41, 0.0, 260.0, 14.18058, 0.01116, 0.0},
            {p3, {0.08, 0.09, 0.5, -0.5}, 10.0, P3, 0.0, 125.496, 51.15449, 0.00703, 20.0},
            {p3, {0.08, 0.09, 0.5, -0.5}, 10.0, P3, 0.0, 200.793, 38.93709, 0.00751, 25.0},
            {p3, {0.08, 0.09, -0.5, 0.5}, 10.0, P3, 0.0, 75.297, 60.00598, 0.00298, 32.0},
            {p3, {0.08, 0.09, -0.5, 0.5}, 10.0, P3, 0.0, 200.793, 34.08399, 0.00430, 25.0},
        };
        for (const Cell &c : cells)
        {
            const double F = 100.0 * std::exp(-c.q * c.T) / c.P;
            const double iv_mc = black76_implied_vol(c.mc, F, c.K, c.T, c.P);
            const double se_iv = c.se / black76_vega(F, c.K, c.T, iv_mc, c.P);
            const double h1 = black76_implied_vol(h1hw_cos_prices(F, {c.K}, c.T, c.P, c.h, c.r, true)[0], F, c.K, c.T, c.P);
            const double hl =
                black76_implied_vol(h1linear_hw_cos_prices(F, {c.K}, c.T, c.P, c.h, c.r, true)[0], F, c.K, c.T, c.P);
            std::cout << "[h1-linear] K=" << c.K << " T=" << c.T << ": H1 " << 1e4 * (h1 - iv_mc) << " bp, linear "
                      << 1e4 * (hl - iv_mc) << " bp (MC se " << 1e4 * se_iv << " bp)\n";
            EXPECT_LT(std::abs(hl - iv_mc), 2.0 * se_iv + 1e-4 + 1e-4 * c.bound_bp) << "K=" << c.K;
            EXPECT_LT(std::abs(hl - iv_mc), 0.25 * std::abs(h1 - iv_mc)) << "K=" << c.K;
        }
    }

    TEST(HestonHullWhiteH1, LinearRatesVarianceAroundASmallMeanReversion)
    {
        // Without vol of vol, without correlation and with v0 = theta, ln F_T
        // is normal with variance theta T + sigma_r^2 int_0^T B(s)^2 ds,
        // B(s) = (1 - e^{-a s}) / a: Black's formula, the integral done here
        // by Simpson's rule. The mean reversions go through a T = 0.1, where
        // the limit T^3 / 3 is still 7 % too high (issue 1072).
        const double T = 3.0, sigma_r = 0.03, theta = 0.01, P = 0.95;
        const HestonParams h{theta, 1.0, theta, 1e-4, 0.0};
        for (const double a : {0.01, 0.03, 0.033, 0.034, 0.1, 0.5})
        {
            const int n = 200;
            double integral = 0.0;
            for (int i = 0; i <= n; ++i)
            {
                const double s = T * i / n, b = -std::expm1(-a * s) / a;
                integral += (i == 0 || i == n ? 1.0 : (i % 2 ? 4.0 : 2.0)) * b * b * T / (3.0 * n);
            }
            const double vol = std::sqrt((theta * T + sigma_r * sigma_r * integral) / T);
            const double price = h1linear_hw_cos_prices(100.0, {100.0}, T, P, h, {a, sigma_r, 0.0, 0.0}, true)[0];
            EXPECT_NEAR(black76_implied_vol(price, 100.0, 100.0, T, P), vol, 1e-7) << "a=" << a;
        }
    }
} // namespace quantModeling
