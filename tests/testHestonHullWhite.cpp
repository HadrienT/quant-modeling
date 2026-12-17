#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/aad/number.hpp"
#include "support/heston_lewis_oracle.hpp"
#include "support/short_rate_oracle.hpp"

#include <cmath>
#include <algorithm>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Heston-Hull-White as a script model (issue #519):
// models/hybrid/heston_hull_white_sim_model.hpp.
namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::rates;
        using scripting::make_script_model;
        using scripting::ScriptModelSpec;

        const Date kToday = Date::from_iso("2024-06-03");

        double years(const Date &d)
        {
            return (d - kToday) / 365.0;
        }

        /// An upward-sloping curve (continuously compounded zero rates 3 % to 4.5 %).
        std::vector<double> curve_times()
        {
            return {0.5, 1, 2, 3, 5, 7, 10, 15, 20};
        }
        std::vector<double> curve_dfs()
        {
            std::vector<double> out;
            for (double t : curve_times())
                out.push_back(std::exp(-(0.03 + 0.0015 * std::min(t, 10.0)) * t));
            return out;
        }

        /// BENCHOP-SLV problem 3 (von Sydow et al. 2019, Table A7): Vasicek
        /// rates (a = 0.08, b = 0.10, sigma = 0.09, r0 = 0.10), here as
        /// Hull-White fitted to the Vasicek curve on quarterly pillars --
        /// the same short-rate law, so the same prices.
        ScriptModelSpec benchop(double spot, double max_dt)
        {
            ScriptModelSpec s;
            s.model = "heston_hull_white";
            s.spot = spot;
            s.heston = HestonParams{0.04, 0.5, 0.04, 1.0, -0.9};
            s.hw_mean_reversion = 0.08;
            s.hw_sigma = 0.09;
            for (int i = 1; i <= 80; ++i)
            {
                s.curve_times.push_back(0.25 * i);
                s.curve_dfs.push_back(orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 0.25 * i));
            }
            s.max_dt = max_dt;
            return s;
        }

        ScriptModelSpec hybrid(double rho_sr, double rho_vr, double xi = 0.5, double hw_sigma = 0.012)
        {
            ScriptModelSpec s;
            s.model = "heston_hull_white";
            s.spot = 100.0;
            s.dividend = 0.01;
            s.heston = HestonParams{0.04, 1.5, 0.04, xi, -0.5};
            s.hw_mean_reversion = 0.05;
            s.hw_sigma = hw_sigma;
            s.hw_rho = rho_sr;
            s.hw_rho_variance = rho_vr;
            s.curve_times = curve_times();
            s.curve_dfs = curve_dfs();
            s.max_dt = 1.0 / 12.0;
            return s;
        }

        SimulationMCResult run(const std::string &script, const ScriptModelSpec &spec, int paths,
                               bool control_variate = true, int seed = 3)
        {
            ScriptedProduct<Real> product(script, ValuationContext{kToday});
            auto model = make_script_model<Real>(spec);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = seed;
            s.mc_control_variate = control_variate;
            ThreadPool pool;
            pool.start(7); // eight threads with the caller
            return simulate<Real>(product, *model, s, &pool);
        }

        std::string call(const Date &T, double K)
        {
            return T.to_iso() + "\n    pays max(spot() - " + std::to_string(K) + ", 0)\n";
        }

        std::string put(const Date &T, double K)
        {
            return T.to_iso() + "\n    pays max(" + std::to_string(K) + " - spot(), 0)\n";
        }
    } // namespace

    TEST(HestonHullWhite, ReproducesBenchopSlvProblem3)
    {
        // BENCHOP-SLV problem 3 (Table A7, Fourier-Gauss-Laguerre, error
        // ~1e-16): T = 10, Feller violated (2 kappa eta / sigma1^2 = 0.04),
        // rho12 = -0.9, rho13 = rho23 = 0. Only QE's own error is left
        // (heston_hull_white_sim_model.hpp). At 16 steps a year its bias on
        // the Heston part (sigma_r -> 0, S0 = K = 100), measured over 16
        // seeds of 2^17 paths, is 0.001 +- 0.011 (-0.002 for the "heston"
        // script model by QE): below the noise of 2^21 Sobol paths (~0.02 %).
        const Date T = kToday + 3650;
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const auto r = run(call(T, 100.0), benchop(spots[i], 1.0 / 16), 1 << 21);
            std::cout << "[hhw] BENCHOP-SLV 3, S0 = " << spots[i] << ": " << r.npv() << " +- " << r.std_error()
                      << " (published " << published[i] << ", gap " << r.npv() - published[i] << ")\n";
            EXPECT_NEAR(r.npv(), published[i], 4.0 * r.std_error()) << "S0=" << spots[i];
            EXPECT_LT(r.std_error(), 4e-4 * published[i]);
        }
    }

    TEST(HestonHullWhite, TimeStepErrorIsFirstOrder)
    {
        // The equity-variance step's error against the exact price (the Lewis
        // oracle, rho_{S,r} = rho_{v,r} = 0), Feller satisfied: halving the
        // step halves it. Measured 2026-12-13 (2^22 paths): -0.039, -0.032,
        // -0.015, -0.0083 at 1, 1/2, 1/4, 1/8 years; the yearly step is
        // before the asymptotic regime, so the slope is fitted from 1/2 on.
        const Date T = kToday + 3650;
        const orc::HestonHullWhiteOracle oracle{100.0 * std::exp(-0.01 * 10.0), 10.0, std::exp(-0.045 * 10.0),
                                                0.04, 1.5, 0.04, 0.3, -0.5, 0.05, 0.03};
        const double exact = oracle.call(100.0);
        std::vector<double> log_dt, log_err;
        for (const double dt : {0.5, 0.25, 0.125})
        {
            auto spec = hybrid(0.0, 0.0, 0.3, 0.03);
            spec.max_dt = dt;
            const auto r = run(call(T, 100.0), spec, 1 << 22);
            const double err = r.npv() - exact;
            std::cout << "[hhw] dt = " << dt << ": error " << err << " +- " << r.std_error() << "\n";
            EXPECT_GT(-err, 2.0 * r.std_error()) << "dt=" << dt; // a bias, below the exact price
            log_dt.push_back(std::log(dt));
            log_err.push_back(std::log(std::abs(err)));
        }
        double mx = 0.0, my = 0.0;
        for (std::size_t i = 0; i < log_dt.size(); ++i)
            mx += log_dt[i] / 3.0, my += log_err[i] / 3.0;
        double sxy = 0.0, sxx = 0.0;
        for (std::size_t i = 0; i < log_dt.size(); ++i)
            sxy += (log_dt[i] - mx) * (log_err[i] - my), sxx += (log_dt[i] - mx) * (log_dt[i] - mx);
        const double slope = sxy / sxx;
        std::cout << "[hhw] log-log slope " << slope << "\n";
        EXPECT_GT(slope, 0.75);
        EXPECT_LT(slope, 1.25);
    }

    TEST(HestonHullWhite, CorrelatedTimeStepErrorIsFirstOrderWithFellerViolated)
    {
        // BENCHOP-SLV problem 3's parameters (2 kappa theta / xi^2 = 0.04)
        // with rho_{S,r} = -0.5 and rho_{v,r} = 0.5 (issue 616): no closed
        // form, so the error is read against a run at dt = 1/32. With the
        // cross terms as they were (the trapezoid of int sqrt(v), z_v's
        // Gaussian copula unscaled) the at-the-money call moved by 0.072,
        // 0.070, 0.048, 0.030 from dt = 0.625 to 0.039 (2^22 paths), a
        // slope near 0.3: both cross terms erred by O(1) near v = 0. With
        // their corrections (detail::HhwCouplingTable) the put's errors are
        // 0.209, 0.125, 0.060, 0.027 at dt = 2.5 to 0.3125 (2026-12-14),
        // a slope of 0.99. The put rather than the call: same bias (the
        // discounted spot is a martingale of the scheme), less variance.
        const Date T = kToday + 3650;
        auto spec = benchop(100.0, 1.0 / 32);
        spec.hw_rho = -0.5;
        spec.hw_rho_variance = 0.5;
        const auto ref = run(put(T, 100.0), spec, 1 << 22);
        std::cout << "[hhw] problem 3, rho_sr = -0.5, rho_vr = 0.5, dt = 1/32: " << ref.npv() << " +- "
                  << ref.std_error() << "\n";
        const std::vector<double> dts{2.5, 1.25, 0.625, 0.3125};
        std::vector<double> log_dt, log_err;
        for (const double dt : dts)
        {
            spec.max_dt = dt;
            const auto r = run(put(T, 100.0), spec, 1 << 22);
            const double err = r.npv() - ref.npv();
            const double noise = std::hypot(r.std_error(), ref.std_error());
            std::cout << "[hhw] dt = " << dt << ": " << r.npv() << " +- " << r.std_error() << ", error " << err
                      << " +- " << noise << "\n";
            EXPECT_GT(err, 0.0) << "dt=" << dt; // the bias is from above
            if (dt >= 1.0)
            {
                EXPECT_GT(err, 10.0 * noise) << "dt=" << dt;
            }
            log_dt.push_back(std::log(dt));
            log_err.push_back(std::log(std::abs(err)));
        }
        const double n = static_cast<double>(dts.size());
        double mx = 0.0, my = 0.0;
        for (std::size_t i = 0; i < dts.size(); ++i)
            mx += log_dt[i] / n, my += log_err[i] / n;
        double sxy = 0.0, sxx = 0.0;
        for (std::size_t i = 0; i < dts.size(); ++i)
            sxy += (log_dt[i] - mx) * (log_err[i] - my), sxx += (log_dt[i] - mx) * (log_dt[i] - mx);
        const double slope = sxy / sxx;
        std::cout << "[hhw] log-log slope " << slope << "\n";
        EXPECT_GT(slope, 0.75);
        EXPECT_LT(slope, 1.25);
    }

    TEST(HestonHullWhite, H1HwApproximatesTheVarianceRatesCoupling)
    {
        // rho_{v,r} has no closed form; Grzelak-Oosterlee's H1-HW
        // (heston_hull_white_h1.hpp) replaces sqrt(v) by its mean in the
        // cross terms. Its price and the move from rho_{v,r} = -0.5 to +0.5
        // against this model's: same sign, the size within H1-HW's own
        // approximation. Measured 2026-12-14 on a flat 4 % curve (dt = 1/96,
        // 2^20 paths): the move -0.992 here, -0.939 +- 0.026 by an
        // independent full-truncation Euler at dt = 1/100 (8e6 paths),
        // -0.864 by H1-HW, which also prices 0.1 % and 0.4 % above. Here
        // (dt = 1/48): -0.992 against -0.890 (90 %), prices 40.988 / 41.014
        // and 39.996 / 40.124 (MC / H1-HW). H1-HW thus underestimates the
        // coupling by about 10 %: a calibration aid, not a pricer.
        const Date T = kToday + 3650;
        const DiscountCurve curve(curve_times(), curve_dfs(), CurveExtrapolation::FlatForward);
        const double P = curve.discount(years(T)), F = 100.0 * std::exp(-0.01 * years(T)) / P;
        double mc[2], mc_se[2], h1[2], hl[2];
        for (int i = 0; i < 2; ++i)
        {
            const double rho_vr = i == 0 ? -0.5 : 0.5;
            auto spec = hybrid(0.3, rho_vr, 0.5, 0.03);
            spec.max_dt = 1.0 / 48;
            const auto r = run(call(T, 100.0), spec, 1 << 20);
            mc[i] = r.npv();
            mc_se[i] = r.std_error();
            h1[i] = h1hw_cos_prices(F, {100.0}, years(T), P, spec.heston, {0.05, 0.03, 0.3, rho_vr}, true)[0];
            hl[i] = h1linear_hw_cos_prices(F, {100.0}, years(T), P, spec.heston, {0.05, 0.03, 0.3, rho_vr}, true)[0];
            std::cout << "[hhw] rho_vr = " << rho_vr << ": MC " << r.npv() << " +- " << r.std_error() << ", H1-HW "
                      << h1[i] << ", linear stand-in " << hl[i] << "\n";
            EXPECT_NEAR(h1[i], mc[i], 6e-3 * mc[i]) << "rho_vr=" << rho_vr;
        }
        const double move_mc = mc[1] - mc[0], move_h1 = h1[1] - h1[0];
        EXPECT_LT(move_mc, -10.0 * std::hypot(mc_se[0], mc_se[1]));
        EXPECT_LT(move_h1, 0.0);
        EXPECT_GT(move_h1 / move_mc, 0.75);
        EXPECT_LT(move_h1 / move_mc, 1.0);
        // The linear stand-in (issue 714), the calibration's default:
        // measured 2026-12-17, -0.944 (95 % of the move, the independent
        // Euler's -0.939 +- 0.026), prices within 0.07 % (40.966 / 40.022).
        const double move_hl = hl[1] - hl[0];
        std::cout << "[hhw] coupling move: MC " << move_mc << ", H1-HW " << move_h1 << ", linear stand-in " << move_hl
                  << "\n";
        for (int i = 0; i < 2; ++i)
            EXPECT_NEAR(hl[i], mc[i], 1.5e-3 * mc[i]);
        EXPECT_GT(move_hl / move_mc, move_h1 / move_mc);
        EXPECT_GT(move_hl / move_mc, 0.9);
        EXPECT_LT(move_hl / move_mc, 1.0);
    }

    TEST(HestonHullWhite, H2HwRemovesH1HwsHighStrikeBiasAtHighEquityRatesCorrelation)
    {
        // Grzelak & Oosterlee 2011, section 4.3 and Table 4.1 (kappa 1.2,
        // theta 0.06 = v0, xi 0.5, rho_{x,v} -0.3, Hull-White lambda 1.2,
        // eta 0.05, theta_r = r0 = 0.04, T = 10): at rho_{x,r} = 0.8 "the
        // deterministic approach generates somewhat more bias for high
        // strikes, whereas the stochastic approach is essentially bias-free".
        // Measured 2026-12-17 against this model (2^22 paths, dt = 1/48):
        // H1-HW +0.16 % and +2.08 % at K = 100 and 260, H2-HW -0.009 % and
        // -0.24 % (standard errors 0.006 % and 0.079 %); the paper's printed
        // errors are smaller for both (their Monte Carlo's own deviations,
        // 0.008 to 0.032, are as large as the errors), so only the ordering
        // is checked here (benchmarks/heston_hull_white_h2.cpp table41).
        const Date T = kToday + 3650;
        ScriptModelSpec spec;
        spec.model = "heston_hull_white";
        spec.spot = 100.0;
        spec.heston = HestonParams{0.06, 1.2, 0.06, 0.5, -0.3};
        spec.hw_mean_reversion = 1.2;
        spec.hw_sigma = 0.05;
        spec.hw_rho = 0.8;
        for (int i = 1; i <= 40; ++i)
        {
            spec.curve_times.push_back(0.25 * i);
            spec.curve_dfs.push_back(orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 0.25 * i));
        }
        spec.max_dt = 1.0 / 48;
        const double P = spec.curve_dfs.back(), F = 100.0 / P;
        const HullWhiteRatesForEquity h1r{1.2, 0.05, 0.8, 0.0};
        HullWhiteRatesForEquity h2r = h1r;
        h2r.approximation = HestonHullWhiteApproximation::H2;
        for (const double K : {100.0, 260.0})
        {
            const bool is_call = K >= F; // the out-of-the-money option: less variance, the same bias
            const auto r = run(is_call ? call(T, K) : put(T, K), spec, 1 << 20);
            const double h1 = h1hw_cos_prices(F, {K}, 10.0, P, spec.heston, h1r, is_call)[0];
            const double h2 = h2hw_cos_prices(F, {K}, 10.0, P, spec.heston, h2r, is_call)[0];
            std::cout << "[hhw] Table 4.1, rho_xr 0.8, K = " << K << (is_call ? " call" : " put") << ": MC "
                      << r.npv() << " +- " << r.std_error()
                      << ", H1-HW " << h1 << ", H2-HW " << h2 << "\n";
            EXPECT_LT(std::abs(h2 - r.npv()), 4.0 * r.std_error()) << "K=" << K;
            EXPECT_GT(h1 - r.npv(), 8.0 * r.std_error()) << "K=" << K;
            EXPECT_LT(std::abs(h2 - r.npv()), 0.25 * std::abs(h1 - r.npv())) << "K=" << K;
        }
    }

    TEST(HestonHullWhite, VanishingVolOfVolIsBlackScholesUnderHullWhite)
    {
        // xi -> 0 with v0 = theta: Black-Scholes at sqrt(theta) under
        // Hull-White rates, for any rho_{S,r} (Rabinovitch's closed form);
        // the gap left is O(xi), xi = 1e-5. With rho_{S,v} = 0 the step is
        // then exact: one step a year prices it. With rho_{S,v} != 0,
        // Andersen's trapezoid for the integral of v (its part through
        // (V' - V) / xi) leaves an O((kappa dt)^2) error a step -- measured
        // 0.02 to 0.06 at dt = 1, kappa = 1.5 --, below the noise at a month.
        const Date T = kToday + 3650;
        const double P = std::exp(-0.045 * 10.0);
        for (const double rho_sr : {-0.4, 0.0, 0.6})
            for (const auto &[rho_sv, max_dt] : std::vector<std::pair<double, double>>{{0.0, 1.0}, {-0.5, 1.0 / 12}})
            {
                auto spec = hybrid(rho_sr, 0.3, 1e-5, 0.02);
                spec.heston.rho = rho_sv;
                spec.max_dt = max_dt;
                const double V = orc::hybrid_forward_variance(0.2, 0.05, 0.02, rho_sr, 10.0);
                for (const double K : {70.0, 120.0})
                {
                    const auto r = run(call(T, K), spec, 1 << 18);
                    const double exact = orc::black_forward_call(100.0, K, 0.01, P, 10.0, V);
                    EXPECT_NEAR(r.npv(), exact, 4.0 * r.std_error() + 1e-4)
                        << "rho_sr=" << rho_sr << " rho_sv=" << rho_sv << " dt=" << max_dt << " K=" << K;
                    EXPECT_LT(r.std_error(), 0.02);
                }
            }
    }

    TEST(HestonHullWhite, VanishingRateVolIsHeston)
    {
        // sigma_r -> 0: Heston on today's curve (the Lewis oracle on a flat
        // 3 % rate), whatever the rates correlations.
        const Date T = kToday + 1095;
        ScriptModelSpec spec;
        spec.model = "heston_hull_white";
        spec.spot = 100.0;
        spec.rate = 0.03; // no pillars: a flat curve
        spec.heston = HestonParams{0.04, 1.5, 0.05, 0.6, -0.5};
        spec.hw_mean_reversion = 0.1;
        spec.hw_sigma = 1e-9;
        spec.hw_rho = 0.3;
        spec.hw_rho_variance = -0.2;
        spec.max_dt = 1.0 / 32;
        const test_support::HestonLewisOracle heston{100.0, 0.03, 0.0, 3.0, 0.04, 1.5, 0.05, 0.6, -0.5};
        for (const double K : {80.0, 110.0, 140.0})
        {
            const auto r = run(call(T, K), spec, 1 << 19);
            EXPECT_NEAR(r.npv(), heston.call(K), 4.0 * r.std_error()) << "K=" << K;
            EXPECT_LT(r.std_error(), 2e-3 * heston.call(K));
        }
    }

    TEST(HestonHullWhite, BondsAndTheDeflatedSpotAreMartingalesUnderCorrelation)
    {
        // With rho_{S,r} and rho_{v,r} != 0: pays 1 at T is worth P(0, T),
        // so is df(T) read at an earlier date and paid there; the deflated
        // spot has mean S0 e^{-qT}, so a forward at F = S0 e^{-qT} / P(0, T)
        // is worth zero. Control variates off: the estimate is the plain one.
        const Date t1 = kToday + 730, T = kToday + 2555;
        const DiscountCurve curve(curve_times(), curve_dfs(), CurveExtrapolation::FlatForward);
        const double P = curve.discount(years(T));
        const double F = 100.0 * std::exp(-0.01 * years(T)) / P;
        for (const auto &[rho_sr, rho_vr] : std::vector<std::pair<double, double>>{{-0.5, 0.4}, {0.6, -0.3}})
        {
            const ScriptModelSpec spec = hybrid(rho_sr, rho_vr, 0.8, 0.015);
            const auto zcb = run(T.to_iso() + "\n    pays 1\n", spec, 1 << 18, false);
            EXPECT_NEAR(zcb.npv(), P, 4.0 * zcb.std_error() + 1e-12) << rho_sr;
            const auto via_df = run(t1.to_iso() + "\n    pays df(" + T.to_iso() + ")\n", spec, 1 << 18, false);
            EXPECT_NEAR(via_df.npv(), P, 4.0 * via_df.std_error() + 1e-12) << rho_sr;
            const auto fwd = run(T.to_iso() + "\n    pays spot() - " + std::to_string(F) + "\n", spec, 1 << 18, false);
            EXPECT_NEAR(fwd.npv(), 0.0, 4.0 * fwd.std_error()) << rho_sr;
            EXPECT_LT(fwd.std_error(), 0.05);
        }
    }

    TEST(HestonHullWhite, ThePricesFollowTheEquityRatesCorrelation)
    {
        // With rho_{S,r} > 0 the stock is high when the bank account is: the
        // forward measure's terminal law widens and a long call gains
        // (Brigo & Mercurio 2006, §18.3), as under Hull-White alone.
        const std::string c = call(kToday + 3650, 150.0);
        const auto low = run(c, hybrid(-0.3, 0.0), 1 << 18);
        const auto high = run(c, hybrid(0.3, 0.0), 1 << 18);
        EXPECT_GT(high.npv() - low.npv(), 4.0 * std::hypot(high.std_error(), low.std_error()));
    }

    TEST(HestonHullWhite, CouplingTablesAreSharedAndRepricingIsUnchanged)
    {
        // Issue 667: a table is a pure function of (kappa, theta, xi, dt),
        // shared by every model, clone and call; the second pricing reads the
        // first one's tables and gives the same bits.
        mc::HestonParamsT<double> h{};
        h.v0 = 0.04;
        h.kappa = 1.5;
        h.theta = 0.04;
        h.xi = 0.5;
        h.rho = -0.5;
        const auto a = detail::shared_coupling_table(h, 1.0 / 12.0);
        EXPECT_EQ(a.get(), detail::shared_coupling_table(h, 1.0 / 12.0).get());
        h.xi = 0.6;
        EXPECT_NE(a.get(), detail::shared_coupling_table(h, 1.0 / 12.0).get());
        const std::string c = call(kToday + 730, 100.0);
        const auto first = run(c, hybrid(0.3, 0.2), 1 << 12);
        const auto second = run(c, hybrid(0.3, 0.2), 1 << 12);
        EXPECT_EQ(first.npv(), second.npv());
    }

    TEST(HestonHullWhite, CouplingTableMatchesTheOneStepMomentsOfQe)
    {
        // The first-order step with Feller violated (issue 616) rests on two
        // one-step moments given V, which detail::HhwCouplingTable builds from
        // closed forms (2ab, Stein's lemma, E sqrt(V')) and interpolates on a
        // grid in s = sqrt(V) / (xi sqrt(dt)). Here they are recomputed from
        // the step itself: QE's map z_v -> V' (mc::qe_variance_step)
        // integrated against the normal density by quadrature, and
        // M = E[int_0^dt sqrt(v) du | V] / dt by a quadrature in u of its own:
        //   copula    = xi M sqrt(dt) / ((1 + kappa dt / 2) E[V' z_v])
        //   trapezoid = M / E[(sqrt(V) + sqrt(V')) / 2]
        // On 150 values of s from 1e-5 to 100 (log-spaced, off the nodes),
        // s = 0, either side of QE's switch of branch (where both factors
        // jump), and past the table (the mean-path closed form). Measured
        // 2026-12-17, worst relative gap on the table (copula, trapezoid):
        // BENCHOP-SLV problem 3's variance (2 kappa theta / xi^2 = 0.04)
        // 2.3e-4, 1.4e-4; kappa = 1.5, xi = 0.5 (the hybrid tests') 6.2e-5,
        // 2.7e-5; xi = 2 (2 kappa theta / xi^2 = 0.01) 2.9e-4, 2.7e-3, at
        // dt = 0.625 or 1/64. The grid on log(1 + s) with the switch
        // interpolated, before, erred by 1.7e-2, 5.3e-2; 4.4e-2, 1.2e-2;
        // 3.2e-2, 0.38. The bounds are about twice the worst measured.
        struct Case
        {
            double kappa, theta, xi, copula_tol, trapezoid_tol;
        };
        // Composite 10-point Gauss-Legendre on [lo, hi] in n panels.
        const auto integrate = [](auto f, double lo, double hi, int n)
        {
            static constexpr double gx[5] = {0.1488743389816312, 0.4333953941292472, 0.6794095682990244,
                                             0.8650633666889845, 0.9739065285171717};
            static constexpr double gw[5] = {0.2955242247147529, 0.2692667193099963, 0.2190863625159820,
                                             0.1494513491505806, 0.0666713443086881};
            const double w = (hi - lo) / n;
            double acc = 0.0;
            for (int p = 0; p < n; ++p)
            {
                const double m = lo + (p + 0.5) * w, r = 0.5 * w;
                for (int i = 0; i < 5; ++i)
                    acc += r * gw[i] * (f(m - r * gx[i]) + f(m + r * gx[i]));
            }
            return acc;
        };
        constexpr double inv_sqrt2pi = 0.39894228040143267794;
        for (const Case &c : {Case{0.5, 0.04, 1.0, 5e-4, 3e-4}, Case{1.5, 0.04, 0.5, 1.3e-4, 6e-5},
                              Case{0.5, 0.04, 2.0, 6e-4, 5.5e-3}})
        {
            mc::HestonParamsT<double> h{};
            h.kappa = c.kappa;
            h.theta = c.theta;
            h.xi = c.xi;
            h.rho = -0.9;
            for (const double dt : {0.625, 1.0 / 64.0})
            {
                const auto table = detail::HhwCouplingTable::build(h, dt);
                // QE switches branch inside the table on all three (xi^2 / (2 kappa theta) > 1.5).
                ASSERT_GT(table.jump_s, 0.0);
                std::vector<double> points{0.0};
                for (int k = 0; k < 150; ++k)
                    points.push_back(1e-5 * std::pow(1e7, k / 149.0));
                for (const double f : {0.999, 0.9999, 1.0001, 1.001})
                    points.push_back(table.jump_s * f);
                points.push_back(150.0);
                points.push_back(400.0);
                double worst_copula = 0.0, worst_trap = 0.0, worst_far = 0.0;
                for (const double s : points)
                {
                    const double sv = s * h.xi * std::sqrt(dt), V = sv * sv;
                    // E[int_0^dt sqrt(v_u) du] / dt, u = dt w^2 (the sqrt(u) start is smooth in w).
                    const double M = integrate(
                        [&](double w)
                        { return 2.0 * w * heston_expected_sqrt_variance(V, h.kappa, h.theta, h.xi, dt * w * w); },
                        0.0, 1.0, 32);
                    const auto moment = [&](bool sqrt_v)
                    {
                        const auto f = [&](double z)
                        {
                            double v = V, mean = 0.0, sd = 0.0;
                            mc::qe_variance_step(h, 1.0, 0.0, 0.0, v, dt, z, mean, sd);
                            return (sqrt_v ? std::sqrt(std::max(v, 0.0)) : v * z) * inv_sqrt2pi *
                                   std::exp(-0.5 * z * z);
                        };
                        return integrate(f, -12.0, 0.0, 2000) + integrate(f, 0.0, 12.0, 2000);
                    };
                    const double copula = h.xi * M * std::sqrt(dt) / ((1.0 + 0.5 * h.kappa * dt) * moment(false));
                    const double trap = M / (0.5 * (sv + moment(true)));
                    double c_tab = 0.0, t_tab = 0.0;
                    table.lookup(V, c_tab, t_tab);
                    const double ec = std::abs(c_tab / copula - 1.0), et = std::abs(t_tab / trap - 1.0);
                    if (s <= detail::HhwCouplingTable::kSMax)
                        worst_copula = std::max(worst_copula, ec), worst_trap = std::max(worst_trap, et);
                    else
                        worst_far = std::max({worst_far, ec, et});
                }
                std::cout << "[hhw] kappa = " << c.kappa << ", xi = " << c.xi << ", dt = " << dt
                          << ": switch at s = " << table.jump_s << ", worst relative gap " << worst_copula
                          << " (copula), " << worst_trap << " (trapezoid), past the table " << worst_far << "\n";
                EXPECT_LT(worst_copula, c.copula_tol) << "xi=" << c.xi << " dt=" << dt;
                EXPECT_LT(worst_trap, c.trapezoid_tol) << "xi=" << c.xi << " dt=" << dt;
                EXPECT_LT(worst_far, 5e-6) << "xi=" << c.xi << " dt=" << dt; // measured 2.4e-6
            }
        }
    }

    TEST(HestonHullWhite, RefusesWhatItCannotDo)
    {
        // A correlation matrix that is not positive semi-definite.
        auto bad = hybrid(0.9, 0.9);
        bad.heston.rho = -0.9;
        EXPECT_THROW(make_script_model<Real>(bad), InvalidInput);
        // Prices only: QE has no adjoint form.
        EXPECT_THROW(make_script_model<aad::Number>(hybrid(0.2, 0.1)), std::invalid_argument);
        // CPU only: no device description, so the GPU route refuses it by name.
        auto model = make_script_model<Real>(hybrid(0.2, 0.1));
        ScriptedProduct<Real> product(call(kToday + 365, 100.0), ValuationContext{kToday});
        model->init(product.timeline(), product.defline());
        DeviceModel dm;
        EXPECT_FALSE(model->describe_device(dm));
        PricingSettings gpu;
        gpu.mc_paths = 1024;
        gpu.mc_device = ComputeDevice::Gpu;
        try
        {
            simulate_script(product, *model, gpu);
            ADD_FAILURE() << "a GPU run was accepted";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("runs on the CPU only"), std::string::npos) << e.what();
        }
        // A forward curve is the equity models' carry, not this one's.
        auto curved = hybrid(0.2, 0.1);
        curved.forward_curve = ForwardCurve::flat(100.0, 0.03, 0.0);
        EXPECT_THROW(make_script_model<Real>(curved), InvalidInput);
    }
} // namespace quantModeling
