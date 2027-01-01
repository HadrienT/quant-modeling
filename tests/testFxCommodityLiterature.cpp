// WP 34 lot 12: FX and commodity options against the literature.
//
// Published values (each recomputed by tests/support/fx_commodity_oracle.hpp
// and, apart, by a 30-digit mpmath script):
// - Clark 2011 (`clark-2011-foreign-exchange-option-pricing`), the EURUSD 1Y
//   market of 15 December 2008 (Table 3.3, section 3.5.4): the ATM
//   delta-neutral strike 1.3620, the 25-delta market strangle strikes 1.5449
//   and 1.2050 (section 3.6.1), the SABR smile of section 3.10.1 (Table 3.7)
//   and the Garman-Kohlhagen prices of Table 3.8, six decimals; USDJPY 1Y's
//   premium-adjusted ATM strike 88.4798 (section 3.5.5). Checked: both
//   (kbase text and recomputation; the prices need the unrounded strikes,
//   which the book does not print: the oracle gives them).
// - Reiswich and Wystup 2012 (`reiswich-wystup-2012-fx-volatility-smile-
//   construction`), Tables 3, 4 and 6: the one-month EURUSD and USDJPY
//   markets of 20 January 2009, market strangle strikes and prices (checked:
//   both, the PDF's text layer).
// - Reiswich and Wystup 2010 (`reiswich-wystup-2010-guide-fx-options-
//   quoting`): the delta-neutral strike 1.2130 and the premium conversions
//   of its EUR-USD example (checked: both, text layer).
// - Hull 11e (`hull-options-futures-other-derivatives-11e`), Examples 17.2,
//   20.1 and 18.7, in tests/literature/hull_11e_fx_commodity.yaml.
//
// Paper findings, each settled by the oracle and the mpmath script:
// - Reiswich-Wystup 2012 print tau = 0.0849; their prices need tau =
//   31/365 = 0.084932 (with 0.0849 both strangle prices miss by 1.9e-4
//   relative, with 31/365 both match to the last digit).
// - Reiswich-Wystup 2012 Table 4 gives USDJPY's ATM strike as 90.86, the
//   pips delta-neutral strike f e^{+sigma^2 tau / 2}, although the text says
//   USDJPY quotes premium-adjusted deltas, whose delta-neutral strike is
//   f e^{-sigma^2 tau / 2} = 90.52 (their own 2010 Exhibit 6, Clark 3.5.3).
// - Clark 2011 Table 3.6 and Table 3.8 price the same market strangle
//   options (same strikes, same volatilities 18.25 % and 19.20 %) and differ
//   by one or two units in the sixth decimal; Table 3.8 is the exact one.
//
// Commodity: Schwartz-Smith 2000 (`schwartz-smith-2000-short-term-
// variations-long`) prints parameters (Table 2, both data sets, re-read on
// the page image: mu_xi is -1.25 % and -3.86 %) and formulas, not prices.
// Its futures formula (9) is checked against Gibson-Schwartz's (Schwartz
// 1997 equations (18)-(20)) through its Table 1, and the library's
// SchwartzSmithSimModel against both by Monte Carlo.
//
// Identities: Garman-Kohlhagen = Black-Scholes with q = r_f (Garman-
// Kohlhagen 1983); currency reversal (Hull section 17.5); covered interest
// parity; the Garman-Kohlhagen and Black-76 PDEs on the engines' Greeks;
// Black-76 = Black-Scholes with q = r on the forward (Hull section 18.7);
// Schwartz-Smith -> Black-76 as sigma_chi -> 0.
//
// The library's FX quoting conventions (#524, market/fx_conventions.hpp) are
// tested against the oracle and these tables in testFxConventions.cpp.
//
// Schwartz-Smith's closed forms, lambda_chi, futures and futures-option
// pricers (#525) are tested in testSchwartzSmith.cpp.
//
// Library gaps pinned rather than hidden: #523 (commodity Black-76 Greeks:
// delta and gamma in the forward, theta and rho wrong).

#include <gtest/gtest.h>

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/commodity/schwartz_smith_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/adapters/commodity.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/fx_commodity_oracle.hpp"

#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::fxc;

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error << " z=" << (observed - expected) / std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        double round_to(double x, double unit)
        {
            return std::round(x / unit) * unit;
        }

        /// The library's Garman-Kohlhagen pricer on one market.
        struct LibFx
        {
            orc::Fx m;
            PricingResult price(double K, double sigma, int phi) const
            {
                FXOptionInput in{};
                in.spot = m.S;
                in.rate_domestic = m.rd;
                in.rate_foreign = m.rf;
                in.vol = sigma;
                in.strike = K;
                in.maturity = m.tau;
                in.is_call = phi > 0;
                return price_fx_option_analytic(in);
            }
            double npv(double K, double sigma, int phi) const { return price(K, sigma, phi).npv; }
            /// The engine's delta is the pips spot delta, dV/dS.
            double spot_delta(double K, double sigma, int phi) const { return *price(K, sigma, phi).greeks.delta; }
            /// Premium-adjusted spot delta from the engine alone: the pips
            /// delta less the premium in foreign units (Reiswich-Wystup 2012,
            /// Delta_S,pa = Delta_S - v / S).
            double spot_delta_pa(double K, double sigma, int phi) const
            {
                const PricingResult r = price(K, sigma, phi);
                return *r.greeks.delta - r.npv / m.S;
            }
        };

        /// Bisection for f(K) = target on [lo, hi], f monotone there.
        double solve(const std::function<double(double)> &f, double target, double lo, double hi)
        {
            const bool up = f(hi) > f(lo);
            for (int i = 0; i < 200; ++i)
            {
                const double mid = 0.5 * (lo + hi);
                if ((f(mid) < target) == up)
                    lo = mid;
                else
                    hi = mid;
            }
            return 0.5 * (lo + hi);
        }

        // Clark 2011, section 3.5.4: EURUSD 1Y, spot 1.3465, discount factors
        // 0.966001 (EUR) and 0.971049 (USD).
        const orc::Fx kClarkEurUsd{1.3465, -std::log(0.971049), -std::log(0.966001), 1.0};
        // Section 3.5.5: USDJPY 1Y, spot 90.72, discount factors 0.971049 (USD)
        // and 0.983050 (JPY).
        const orc::Fx kClarkUsdJpy{90.72, -std::log(0.983050), -std::log(0.971049), 1.0};
        // Reiswich-Wystup 2012 Table 3, one month (31/365, see the header).
        const orc::Fx kRwEurUsd{1.3088, 0.003525, 0.020113, 31.0 / 365.0};
        const orc::Fx kRwUsdJpy{90.68, 0.0042875, 0.003525, 31.0 / 365.0};
    } // namespace

    // ── The oracle on its own ────────────────────────────────────────────────

    TEST(FxConventionsOracle, StrikeFromDeltaRoundTripsEveryDeltaType)
    {
        using DT = orc::DeltaType;
        for (const orc::Fx &m : {kClarkEurUsd, kClarkUsdJpy, kRwUsdJpy})
            for (DT t : {DT::SpotPips, DT::ForwardPips, DT::SpotPremiumAdjusted, DT::ForwardPremiumAdjusted})
                for (double d : {0.10, 0.25, 0.40})
                    for (int phi : {+1, -1})
                    {
                        const double K = m.strike_from_delta(t, phi * d, 0.2, phi);
                        EXPECT_NEAR(m.delta(t, K, 0.2, phi), phi * d, 1e-13)
                            << "type " << int(t) << " phi " << phi << " delta " << d;
                    }
    }

    TEST(FxConventionsOracle, DeltaNeutralStraddleStrikesAreTheClosedForms)
    {
        // Clark 3.5.2: the straddle's pips delta vanishes at f e^{+s^2 t/2},
        // its premium-adjusted delta at f e^{-s^2 t/2}. Checked by root
        // finding on the deltas themselves, an independent route.
        using DT = orc::DeltaType;
        for (const orc::Fx &m : {kClarkEurUsd, kClarkUsdJpy})
        {
            const double s = 0.18;
            const auto straddle = [&](DT t)
            { return [&, t](double K)
              { return m.delta(t, K, s, 1) + m.delta(t, K, s, -1); }; };
            const double f = m.fwd();
            EXPECT_NEAR(solve(straddle(DT::SpotPips), 0.0, 0.8 * f, 1.2 * f), m.atm_dns_pips(s), 1e-12 * f);
            EXPECT_NEAR(solve(straddle(DT::SpotPremiumAdjusted), 0.0, 0.8 * f, 1.2 * f),
                        m.atm_dns_premium_adjusted(s), 1e-12 * f);
        }
    }

    // ── FX: published values through the library ─────────────────────────────

    TEST(FxLiterature, ClarkEurUsdForwardAndAtmStrike)
    {
        // Covered interest parity through the library's FX forward: its NPV at
        // strike 0 is the forward discounted, F = npv / DF_d.
        FXForwardInput fwd{};
        fwd.spot = kClarkEurUsd.S;
        fwd.rate_domestic = kClarkEurUsd.rd;
        fwd.rate_foreign = kClarkEurUsd.rf;
        fwd.vol = 0.1;
        fwd.strike = 1.0;
        fwd.maturity = 1.0;
        const double F = price_fx_forward_analytic(fwd).npv / kClarkEurUsd.df_d() + 1.0;
        EXPECT_NEAR(F, kClarkEurUsd.fwd(), 1e-14);
        EXPECT_DOUBLE_EQ(round_to(F, 1e-4), 1.3395); // section 3.5.4
        EXPECT_DOUBLE_EQ(round_to(kClarkEurUsd.atm_dns_pips(0.1825), 1e-4), 1.3620);

        // The straddle at 1.3620 is delta-neutral in the library's delta too.
        const LibFx lib{kClarkEurUsd};
        const double k_dns = solve([&](double K)
                                   { return lib.spot_delta(K, 0.1825, 1) + lib.spot_delta(K, 0.1825, -1); },
                                   0.0, 1.2, 1.5);
        EXPECT_NEAR(k_dns, kClarkEurUsd.atm_dns_pips(0.1825), 1e-12);
    }

    TEST(FxLiterature, ClarkEurUsdMarketStrangle)
    {
        // Section 3.6.1: at sigma_ATM + sigma_25-d-MS = 19.20 % the strikes of
        // spot pips delta +-0.25 are 1.5449 and 1.2050; Table 3.8 prices them,
        // and the ATM straddle, at 18.25 % and 19.20 %.
        const LibFx lib{kClarkEurUsd};
        const double s_ms = 0.1920;
        const double kc = solve([&](double K)
                                { return lib.spot_delta(K, s_ms, 1); }, 0.25, 1.3, 1.8);
        const double kp = solve([&](double K)
                                { return lib.spot_delta(K, s_ms, -1); }, -0.25, 1.0, 1.35);
        EXPECT_DOUBLE_EQ(round_to(kc, 1e-4), 1.5449);
        EXPECT_DOUBLE_EQ(round_to(kp, 1e-4), 1.2050);
        EXPECT_NEAR(kc, kClarkEurUsd.strike_from_delta(orc::DeltaType::SpotPips, 0.25, s_ms, 1), 1e-12);
        EXPECT_NEAR(kp, kClarkEurUsd.strike_from_delta(orc::DeltaType::SpotPips, -0.25, s_ms, -1), 1e-12);

        const double k_atm = kClarkEurUsd.atm_dns_pips(0.1825);
        struct Row
        {
            const char *name;
            double K;
            int phi; // 0 = straddle
            double v1825, v1920;
        };
        const Row rows[] = {{"25-d-P-MS", kp, -1, 0.039156, 0.043124},
                            {"ATM", k_atm, 0, 0.191520, 0.201379},
                            {"25-d-C-MS", kc, 1, 0.031567, 0.035509}};
        const double tol = 5e-7 + 1e-12; // six printed decimals
        for (const Row &row : rows)
            for (auto [s, want] : {std::pair{0.1825, row.v1825}, std::pair{0.1920, row.v1920}})
            {
                const double v = row.phi == 0 ? lib.npv(row.K, s, 1) + lib.npv(row.K, s, -1) : lib.npv(row.K, s, row.phi);
                record_margin(std::string("clark_t38_") + row.name + "_" + std::to_string(int(s * 1e4)), v, want, tol);
                EXPECT_NEAR(v, want, tol) << row.name << " at " << s;
            }
        // The market strangle price, 0.078633 (the sum of the rounded legs).
        EXPECT_NEAR(lib.npv(kp, s_ms, -1) + lib.npv(kc, s_ms, 1), 0.078633, 1e-6 + 1e-12);
    }

    TEST(FxLiterature, ClarkEurUsdSabrSmile)
    {
        // Section 3.10.1: beta = 1, alpha = 0.17431060, nu = 0.81694072,
        // rho = -0.11268306 fit the 1Y smile. The library's Hagan formula
        // must give Table 3.7 (vols to 0.01 %) and, with the library's delta,
        // the smile strikes 1.2034 and 1.5410 (25-delta put and call under
        // the smile) and the prices of Table 3.8.
        const SABRParams p{0.17431060, 1.0, -0.11268306, 0.81694072};
        const double F = kClarkEurUsd.fwd(), T = 1.0;
        const auto vol = [&](double K)
        { return sabr_implied_vol(F, K, T, p); };

        // The library's formula = Clark's equation (3.23), written apart.
        for (double K : {1.0, 1.2, 1.3395, 1.36, 1.5, 1.8})
            EXPECT_NEAR(vol(K), orc::hagan_lognormal_vol(F, K, T, p.alpha, p.rho, p.nu), 1e-14) << K;

        const LibFx lib{kClarkEurUsd};
        const double k_atm = kClarkEurUsd.atm_dns_pips(0.1825);
        const double k25c = solve([&](double K)
                                  { return lib.spot_delta(K, vol(K), 1); }, 0.25, 1.4, 1.8);
        const double k25p = solve([&](double K)
                                  { return lib.spot_delta(K, vol(K), -1); }, -0.25, 1.0, 1.3);
        const double kcms = kClarkEurUsd.strike_from_delta(orc::DeltaType::SpotPips, 0.25, 0.1920, 1);
        const double kpms = kClarkEurUsd.strike_from_delta(orc::DeltaType::SpotPips, -0.25, 0.1920, -1);

        // Table 3.7.
        EXPECT_DOUBLE_EQ(round_to(k25p, 1e-4), 1.2034);
        EXPECT_DOUBLE_EQ(round_to(k25c, 1e-4), 1.5410);
        EXPECT_NEAR(vol(k25p), 0.1949, 5e-5);
        EXPECT_NEAR(vol(kpms), 0.1947, 5e-5);
        EXPECT_NEAR(vol(k_atm), 0.1825, 5e-5);
        EXPECT_NEAR(vol(k25c), 0.1889, 5e-5);
        EXPECT_NEAR(vol(kcms), 0.1893, 5e-5);
        // The 25-delta risk reversal, -0.60 % (Table 3.3).
        EXPECT_NEAR(vol(k25c) - vol(k25p), -0.0060, 5e-5);

        // Table 3.8's smile rows at 18.25 % and 19.20 %. The smile strikes
        // come out of a root search on eight-digit parameters, which moves
        // them by ~1e-6 and the prices by ~3e-7: one unit of the last digit
        // (0.042619 is 0.0426195 here).
        const double tol = 1e-6;
        EXPECT_NEAR(lib.npv(k25p, 0.1825, -1), 0.038670, tol);
        EXPECT_NEAR(lib.npv(k25p, 0.1920, -1), 0.042619, tol);
        EXPECT_NEAR(lib.npv(k25c, 0.1825, 1), 0.032308, tol);
        EXPECT_NEAR(lib.npv(k25c, 0.1920, 1), 0.036286, tol);
        // Under the smile, the market strangle prices as at the single 19.20 %
        // volatility to six decimals, as the book says: the smile reproduces
        // the market.
        const double ms_smile = lib.npv(kpms, vol(kpms), -1) + lib.npv(kcms, vol(kcms), 1);
        const double ms_flat = lib.npv(kpms, 0.1920, -1) + lib.npv(kcms, 0.1920, 1);
        record_margin("clark_sabr_ms", ms_smile, ms_flat, 1e-6);
        EXPECT_NEAR(ms_smile, ms_flat, 1e-6);
        EXPECT_NEAR(lib.npv(kpms, vol(kpms), -1), 0.044275, tol);
        EXPECT_NEAR(lib.npv(kcms, vol(kcms), 1), 0.034358, tol);
    }

    TEST(FxLiterature, ClarkUsdJpyPremiumAdjustedAtm)
    {
        // Section 3.5.5: USDJPY quotes premium-adjusted deltas, so its ATM is
        // the straddle neutral in that delta: F = 89.6125, K = 88.4798. Here
        // the premium-adjusted delta comes from the engine's delta and price
        // as Delta - V / S (market/fx_conventions.hpp's fx_delta is tested
        // in testFxConventions.cpp).
        const LibFx lib{kClarkUsdJpy};
        const double s = 0.1595;
        EXPECT_DOUBLE_EQ(round_to(kClarkUsdJpy.fwd(), 1e-4), 89.6125);
        const double k = solve([&](double K)
                               { return lib.spot_delta_pa(K, s, 1) + lib.spot_delta_pa(K, s, -1); },
                               0.0, 80.0, 100.0);
        EXPECT_NEAR(k, kClarkUsdJpy.atm_dns_premium_adjusted(s), 1e-10);
        EXPECT_DOUBLE_EQ(round_to(k, 1e-4), 88.4798);
    }

    TEST(FxLiterature, ReiswichWystup2012MarketStrangles)
    {
        // EURUSD, spot pips delta: sigma_25-S-M = 21.6215 % + 0.7375 %.
        {
            const LibFx lib{kRwEurUsd};
            const double s = 0.216215 + 0.007375;
            EXPECT_DOUBLE_EQ(round_to(kRwEurUsd.atm_dns_pips(0.216215), 1e-4), 1.3096); // Table 4
            const double kc = solve([&](double K)
                                    { return lib.spot_delta(K, s, 1); }, 0.25, 1.30, 1.50);
            const double kp = solve([&](double K)
                                    { return lib.spot_delta(K, s, -1); }, -0.25, 1.10, 1.30);
            EXPECT_DOUBLE_EQ(round_to(kc, 1e-4), 1.3685); // Table 6
            EXPECT_DOUBLE_EQ(round_to(kp, 1e-4), 1.2535);
            const double v = lib.npv(kc, s, 1) + lib.npv(kp, s, -1);
            record_margin("rw2012_eurusd_v25SM", v, 0.0254782, 5e-8);
            EXPECT_NEAR(v, 0.0254782, 5e-8 + 1e-13);
        }
        // USDJPY, premium-adjusted spot delta: 21.00 % + 0.184 %.
        {
            const LibFx lib{kRwUsdJpy};
            const double s = 0.21184;
            const double kc = solve([&](double K)
                                    { return lib.spot_delta_pa(K, s, 1); }, 0.25, 92.0, 100.0);
            const double kp = solve([&](double K)
                                    { return lib.spot_delta_pa(K, s, -1); }, -0.25, 80.0, 90.0);
            EXPECT_DOUBLE_EQ(round_to(kc, 1e-2), 94.55); // equations (6)-(7), Table 6
            EXPECT_DOUBLE_EQ(round_to(kp, 1e-2), 87.00);
            EXPECT_NEAR(kc, kRwUsdJpy.strike_from_delta(orc::DeltaType::SpotPremiumAdjusted, 0.25, s, 1), 1e-9);
            EXPECT_NEAR(kp, kRwUsdJpy.strike_from_delta(orc::DeltaType::SpotPremiumAdjusted, -0.25, s, -1), 1e-9);
            const double v = lib.npv(kc, s, 1) + lib.npv(kp, s, -1);
            record_margin("rw2012_usdjpy_v25SM", v, 1.67072, 5e-6);
            EXPECT_NEAR(v, 1.67072, 5e-6 + 1e-12); // equation (10)
            // Equation (11): the calibrated smile's volatilities at the same
            // strikes give the same price.
            EXPECT_NEAR(lib.npv(kc, 0.185435, 1) + lib.npv(kp, 0.237778, -1), 1.67072, 5e-6 + 1e-12);
        }
    }

    TEST(FxLiterature, ReiswichWystup2012PrintedConventionsDisagreeWithTheirValues)
    {
        // With the printed tau = 0.0849 both strangle prices miss by ~1.9e-4
        // relative, far beyond their seven digits; 31/365 matches both.
        orc::Fx eur = kRwEurUsd;
        eur.tau = 0.0849;
        const double s = 0.223590;
        const double kc = eur.strike_from_delta(orc::DeltaType::SpotPips, 0.25, s, 1);
        const double kp = eur.strike_from_delta(orc::DeltaType::SpotPips, -0.25, s, -1);
        EXPECT_GT(std::abs(eur.price(kc, s, 1) + eur.price(kp, s, -1) - 0.0254782), 4e-6);

        // Table 4's USDJPY ATM strike 90.86 is the pips delta-neutral strike;
        // the premium-adjusted one the text calls for is 90.52.
        EXPECT_DOUBLE_EQ(round_to(kRwUsdJpy.atm_dns_pips(0.21), 1e-2), 90.86);
        EXPECT_DOUBLE_EQ(round_to(kRwUsdJpy.atm_dns_premium_adjusted(0.21), 1e-2), 90.52);
    }

    TEST(FxLiterature, ReiswichWystup2010Example)
    {
        // "Given a volatility of 10%, a time to maturity of 0.5, and a forward
        // of 1.21": the spot delta-neutral strike is 1.2130.
        EXPECT_DOUBLE_EQ(round_to(1.21 * std::exp(0.5 * 0.01 * 0.5), 1e-4), 1.2130);
        // The EUR call USD put at spot 1.3900, strike 1.3500, worth 0.1024 USD:
        // 73,669 EUR per million EUR (v / S), 0.075852 USD (v / K, the
        // domestic percentage price) and 54,570 EUR per million USD (v / (S K),
        // the reversed option's price; the paper truncates 54,570.9).
        EXPECT_NEAR(1e6 * 0.1024 / 1.39, 73669.0, 0.5);
        EXPECT_NEAR(0.1024 / 1.35, 0.075852, 5e-7);
        EXPECT_NEAR(1e6 * 0.1024 / (1.39 * 1.35), 54570.0, 1.0);
    }

    // ── FX identities on the library ─────────────────────────────────────────

    TEST(FxIdentities, GarmanKohlhagenIsBlackScholesWithForeignYield)
    {
        // Garman-Kohlhagen 1983, equation <8>: Black-Scholes with q = r_f.
        for (double S : {0.8, 1.3465, 110.0})
            for (double rf : {-0.005, 0.0346, 0.11})
                for (double T : {0.1, 1.0, 5.0})
                    for (bool call : {true, false})
                    {
                        const double rd = 0.0294, sigma = 0.15, K = 1.05 * S;
                        FXOptionInput fx{};
                        fx.spot = S;
                        fx.rate_domestic = rd;
                        fx.rate_foreign = rf;
                        fx.vol = sigma;
                        fx.strike = K;
                        fx.maturity = T;
                        fx.is_call = call;
                        const PricingResult g = price_fx_option_analytic(fx);
                        VanillaBSInput bs{};
                        bs.spot = S;
                        bs.strike = K;
                        bs.maturity = T;
                        bs.rate = rd;
                        bs.dividend = rf;
                        bs.vol = sigma;
                        bs.is_call = call;
                        const PricingResult b = default_registry().price(PricingRequest{
                            InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                            PricingInput{bs}});
                        const double scale = std::max(1.0, S);
                        EXPECT_NEAR(g.npv, b.npv, 1e-13 * scale);
                        EXPECT_NEAR(*g.greeks.delta, *b.greeks.delta, 1e-13);
                        EXPECT_NEAR(*g.greeks.gamma, *b.greeks.gamma, 1e-12 / scale);
                        EXPECT_NEAR(*g.greeks.vega, *b.greeks.vega, 1e-12 * scale);
                        EXPECT_NEAR(*g.greeks.rho, *b.greeks.rho, 1e-12 * scale);
                        EXPECT_NEAR(*g.greeks.theta, *b.greeks.theta, 1e-12 * scale);
                    }
    }

    TEST(FxIdentities, CurrencyReversal)
    {
        // Hull section 17.5 and Reiswich-Wystup 2010's v / (S K): a call on
        // the foreign currency at K, valued in domestic units, is S K puts on
        // the domestic currency at 1 / K, valued in foreign units, with the
        // two rates swapped.
        for (double S : {1.3465, 90.72})
            for (double m : {0.8, 1.0, 1.25})
                for (double T : {0.25, 2.0})
                {
                    const double K = m * S, rd = 0.0294, rf = 0.0346, sigma = 0.1825;
                    const LibFx dom{orc::Fx{S, rd, rf, T}};
                    const LibFx rev{orc::Fx{1.0 / S, rf, rd, T}};
                    for (int phi : {+1, -1})
                    {
                        const double v = dom.npv(K, sigma, phi);
                        const double w = S * K * rev.npv(1.0 / K, sigma, -phi);
                        EXPECT_NEAR(v, w, 1e-13 * std::max(1.0, S)) << S << " " << m << " " << T;
                    }
                }
    }

    TEST(FxIdentities, GarmanKohlhagenPdeOnTheEngineGreeks)
    {
        // Garman-Kohlhagen equation <6> in calendar time:
        // theta + (r_d - r_f) S delta + sigma^2 S^2 gamma / 2 - r_d V = 0.
        for (double K : {1.2, 1.3465, 1.55})
            for (int phi : {+1, -1})
            {
                const LibFx lib{kClarkEurUsd};
                const PricingResult r = lib.price(K, 0.1825, phi);
                const double S = kClarkEurUsd.S, s = 0.1825;
                const double residual = *r.greeks.theta + (kClarkEurUsd.rd - kClarkEurUsd.rf) * S * *r.greeks.delta +
                                        0.5 * s * s * S * S * *r.greeks.gamma - kClarkEurUsd.rd * r.npv;
                EXPECT_NEAR(residual, 0.0, 1e-14) << K << " " << phi;
            }
    }

    // ── Commodity: Black-76 ──────────────────────────────────────────────────

    namespace
    {
        PricingResult commodity_option(double S, double r, double u, double y, double sigma, double K, double T,
                                       bool call)
        {
            CommodityOptionInput in{};
            in.spot = S;
            in.rate = r;
            in.storage_cost = u;
            in.convenience_yield = y;
            in.vol = sigma;
            in.strike = K;
            in.maturity = T;
            in.is_call = call;
            return price_commodity_option_analytic(in);
        }
    } // namespace

    TEST(CommodityIdentities, Black76IsBlackScholesOnTheForwardWithYieldR)
    {
        // Hull section 18.7: Black's futures option is equation (17.4) with
        // S_0 -> F_0 and q = r.
        for (double carry : {-0.08, 0.0, 0.03})
            for (double T : {0.25, 1.0, 4.0})
                for (bool call : {true, false})
                {
                    const double S = 80.0, r = 0.05, sigma = 0.3, K = 85.0;
                    // carry = r + u - y: with u = 0, y = r - carry.
                    const double y = r - carry;
                    const PricingResult b76 = commodity_option(S, r, 0.0, y, sigma, K, T, call);
                    const double F = S * std::exp(carry * T);
                    VanillaBSInput bs{};
                    bs.spot = F;
                    bs.strike = K;
                    bs.maturity = T;
                    bs.rate = r;
                    bs.dividend = r;
                    bs.vol = sigma;
                    bs.is_call = call;
                    const PricingResult b = default_registry().price(PricingRequest{
                        InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                        PricingInput{bs}});
                    EXPECT_NEAR(b76.npv, b.npv, 1e-12) << carry << " " << T << " " << call;
                }
    }

    TEST(CommodityGreeks, AgainstFiniteDifferencesOfTheEnginesOwnInputs)
    {
        // The engine's inputs are spot, rate, storage, convenience yield,
        // vol and maturity, so its Greeks are the derivatives of its price in
        // those inputs, the spot held fixed (the Pricing page labels delta
        // "per unit of spot"). Until #523 they were Black-76 forward Greeks,
        // with theta's r V term of the wrong sign and rho holding F fixed
        // (-16.3 for +55.3 on the call).
        const double S = 80.0, r = 0.05, u = 0.02, y = 0.03, sigma = 0.25, K = 82.0, T = 1.5; // carry 4 %
        for (bool call : {true, false})
        {
            const auto V = [&](double s, double rr, double vv, double tt)
            { return commodity_option(s, rr, u, y, vv, K, tt, call).npv; };
            const PricingResult res = commodity_option(S, r, u, y, sigma, K, T, call);
            const double hS = 1e-3 * S, hr = 1e-5, hv = 1e-5, hT = 1e-5;
            const double hd = 1e-4 * S; // delta: O(h^2) truncation ~4e-9 here
            const double dS = (V(S + hd, r, sigma, T) - V(S - hd, r, sigma, T)) / (2 * hd);
            const double gS = (V(S + hS, r, sigma, T) - 2 * V(S, r, sigma, T) + V(S - hS, r, sigma, T)) / (hS * hS);
            const double vega = (V(S, r, sigma + hv, T) - V(S, r, sigma - hv, T)) / (2 * hv);
            const double theta = -(V(S, r, sigma, T + hT) - V(S, r, sigma, T - hT)) / (2 * hT);
            const double rho = (V(S, r + hr, sigma, T) - V(S, r - hr, sigma, T)) / (2 * hr);

            EXPECT_NEAR(*res.greeks.delta, dS, 1e-8);
            EXPECT_NEAR(*res.greeks.gamma, gS, 1e-6);
            EXPECT_NEAR(*res.greeks.vega, vega, 1e-6 * std::abs(vega));
            EXPECT_NEAR(*res.greeks.theta, theta, 1e-6 * std::max(1.0, std::abs(theta)));
            EXPECT_NEAR(*res.greeks.rho, rho, 1e-6 * std::max(1.0, std::abs(rho)));
            // The cost-of-carry Black-Scholes PDE in the spot:
            // theta + b S delta + sigma^2 S^2 gamma / 2 - r V = 0 (theta = dV/dt).
            const double b = r + u - y;
            const double residual =
                *res.greeks.theta + b * S * *res.greeks.delta + 0.5 * sigma * sigma * S * S * *res.greeks.gamma - r * res.npv;
            EXPECT_NEAR(residual, 0.0, 1e-12 * std::max(1.0, res.npv));
        }
    }

    TEST(CommodityIdentities, ForwardAtANegativeRate)
    {
        // The value of a forward contract is e^{-rT} (F - K) with
        // F = S e^{(r + u - y) T}, and e^{-rT} > 1 at a negative rate: the
        // discount factor is not capped at 1 (issue 1072).
        const double S = 100.0, K = 95.0, u = 0.01, y = 0.03, notional = 3.0;
        for (const double r : {-0.03, -0.005, 0.0, 0.04})
            for (const double T : {0.25, 2.0, 10.0})
            {
                CommodityForwardInput in{};
                in.spot = S;
                in.rate = r;
                in.storage_cost = u;
                in.convenience_yield = y;
                in.vol = 0.2;
                in.strike = K;
                in.maturity = T;
                in.notional = notional;
                const PricingResult res = default_registry().price(PricingRequest{
                    InstrumentKind::CommodityForward, ModelKind::CommodityBlack, EngineKind::Analytic, PricingInput{in}});
                EXPECT_NEAR(res.npv, notional * (S * std::exp((u - y) * T) - K * std::exp(-r * T)), 1e-11)
                    << "r=" << r << " T=" << T;
            }
    }

    // ── Commodity: Schwartz-Smith ────────────────────────────────────────────

    namespace
    {
        // Schwartz-Smith 2000 Table 2, futures data and Enron data.
        // {kappa, sigma_chi, lambda_chi, mu*_xi, sigma_xi, rho}
        const orc::SchwartzSmith kSsFutures{1.49, 0.286, 0.157, 0.0115, 0.145, 0.300};
        const orc::SchwartzSmith kSsEnron{1.19, 0.158, 0.014, 0.0161, 0.115, 0.189};

        /// E*[S_T] and the European call and put on S_T, deflated by the
        /// model's numeraire.
        template <class T>
        struct SpotOptionsT final : ISimulatableProduct<T>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            double K_;
            std::vector<std::string> labels_{"forward", "call", "put"};
            SpotOptionsT(double maturity, double K)
                : tl_{maturity}, dl_(1), K_(K) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                const T s = p[0].spots[0];
                const T n = p[0].numeraire;
                out.assign(3, T(0.0));
                out[0] = s / n;
                out[1] = (s > K_ ? s - K_ : T(0.0)) / n;
                out[2] = (s < K_ ? K_ - s : T(0.0)) / n;
            }
        };

        SimulationMCResult simulate_ss(const orc::SchwartzSmith &p, double s0, double r, double chi0, double T,
                                       double K, int paths, int seed)
        {
            // lambda_chi explicit (#525); testSchwartzSmith.cpp checks it
            // equals the shift chi0 + lambda_chi / kappa path by path.
            SchwartzSmithSimModel<Real> model(s0, r, chi0, p.kappa, p.sigma_chi, p.mu_star, p.sigma_xi, p.rho,
                                              p.lambda_chi);
            SpotOptionsT<Real> product(T, K);
            PricingSettings ps;
            ps.mc_paths = paths;
            ps.mc_seed = seed;
            ps.mc_antithetic = true;
            ps.mc_sampler = SamplerKind::PseudoRandom;
            return simulate<Real>(product, model, ps);
        }
    } // namespace

    TEST(SchwartzSmithOracle, FuturesFormulaMatchesGibsonSchwartzThroughTable1)
    {
        // Schwartz 1997 eqs. (18)-(20) for Gibson-Schwartz, and Schwartz-Smith
        // eq. (9) on Table 1's parameters: independent routes, same number.
        // Illustrative parameters, of the size of Schwartz 1997's oil
        // estimates: {kappa, alpha, lambda, sigma1, sigma2, rho, r}.
        const orc::GibsonSchwartz gs{1.876, 0.106, 0.198, 0.393, 0.527, 0.766, 0.06};
        const orc::SchwartzSmith ss = gs.as_schwartz_smith();
        for (double delta0 : {-0.1, 0.05, 0.3})
            for (double T : {0.1, 1.0, 3.0, 9.0})
            {
                const double S = 20.0;
                const double chi0 = (delta0 - gs.alpha) / gs.kappa, xi0 = std::log(S) - chi0;
                const double f_gs = gs.futures(S, delta0, T);
                const double f_ss = std::exp(ss.log_futures(chi0, xi0, T));
                EXPECT_NEAR(f_ss, f_gs, 1e-12 * f_gs) << delta0 << " " << T;
            }
    }

    TEST(SchwartzSmithOracle, FuturesAreMartingalesAndTheirVolatilityTendsToSigmaXi)
    {
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
        {
            const double chi0 = 0.1, xi0 = std::log(20.0) - chi0;
            // Section 3.2: E*[F_{T,t}] = exp(mu + sigma^2 / 2) = F_{T,0}, with
            // mu = e^{-kappa T} chi0 + xi0 + mu* t + A(T - t).
            for (double t : {0.25, 1.0})
                for (double T : {1.0, 5.0})
                {
                    if (t > T)
                        continue;
                    // mu as section 3.2 prints it takes E*[chi_t] = e^{-kappa t}
                    // chi0, which drops the -lambda_chi (1 - e^{-kappa t}) /
                    // kappa of the paper's own equation (8a): the martingale
                    // identity then fails whenever lambda_chi != 0 (paper
                    // finding; the option formula uses F_{T,0} and is right).
                    const double mu = std::exp(-p.kappa * T) * chi0 + xi0 + p.mu_star * t + p.A(T - t);
                    const double mu_l = mu - p.lambda_chi * (1 - std::exp(-p.kappa * t)) / p.kappa *
                                                 std::exp(-p.kappa * (T - t));
                    EXPECT_NEAR(mu_l + 0.5 * p.var_log_futures(t, T), p.log_futures(chi0, xi0, T), 1e-14);
                    EXPECT_NEAR(p.log_futures(chi0, xi0, T) - (mu + 0.5 * p.var_log_futures(t, T)),
                                mu_l - mu, 1e-14);
                    EXPECT_GT(mu - mu_l, 0.0);
                }
            // Section 3.1: the instantaneous futures vol -> sigma_xi as T grows.
            const double T = 40.0, e = std::exp(-p.kappa * T);
            const double inst = e * e * p.sigma_chi * p.sigma_chi + p.sigma_xi * p.sigma_xi +
                                2 * e * p.rho * p.sigma_chi * p.sigma_xi;
            EXPECT_NEAR(std::sqrt(inst), p.sigma_xi, 1e-12);
        }
    }

    TEST(SchwartzSmithModel, MonteCarloMatchesFuturesAndOptionsOnTable2)
    {
        // The library's exact simulation against eq. (9) (futures = E*[S_T])
        // and section 3.2 at t = T (an option on the spot at T is an option on
        // the futures maturing then). Table 2's parameters, chi0 = 0.1,
        // S0 = 20, r = 5 % (Schwartz-Smith discount at 5 %, section 6).
        int seed = 11;
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
            for (double T : {0.5, 3.0})
            {
                const double s0 = 20.0, r = 0.05, chi0 = 0.1, xi0 = std::log(s0) - chi0;
                const double F = std::exp(p.log_futures(chi0, xi0, T));
                const double K = F; // at the money of the futures
                const SimulationMCResult res = simulate_ss(p, s0, r, chi0, T, K, 400000, seed++);
                const double df = std::exp(-r * T);
                const double fwd = res.values[0] / df, fwd_se = res.std_errors[0] / df;
                const double call = p.futures_option(chi0, xi0, r, T, T, K, 1);
                const double put = p.futures_option(chi0, xi0, r, T, T, K, -1);
                const std::string id = "ss_T" + std::to_string(T) + "_k" + std::to_string(p.kappa);
                record_margin(id + "_fwd", fwd, F, 4 * fwd_se, fwd_se);
                record_margin(id + "_call", res.values[1], call, 4 * res.std_errors[1], res.std_errors[1]);
                EXPECT_NEAR(fwd, F, 4 * fwd_se);
                EXPECT_NEAR(res.values[1], call, 4 * res.std_errors[1]);
                EXPECT_NEAR(res.values[2], put, 4 * res.std_errors[2]);
            }
    }

    TEST(SchwartzSmithModel, TendsToBlack76AsTheShortTermFactorVanishes)
    {
        // sigma_chi -> 0 with chi0 = 0: ln S_T = xi_T, Gaussian with variance
        // sigma_xi^2 T, so the spot option is Black-76 with sigma = sigma_xi
        // on F = S0 e^{(mu* + sigma_xi^2 / 2) T}: the library's commodity
        // engine with carry r + u - y = mu* + sigma_xi^2 / 2.
        const orc::SchwartzSmith p{1.49, 1e-8, 0.0, 0.0115, 0.145, 0.3};
        const double s0 = 20.0, r = 0.05, T = 2.0, K = 21.0;
        const double carry = p.mu_star + 0.5 * p.sigma_xi * p.sigma_xi;
        const PricingResult b76 = commodity_option(s0, r, 0.0, r - carry, p.sigma_xi, K, T, true);
        EXPECT_NEAR(p.futures_option(0.0, std::log(s0), r, T, T, K, 1), b76.npv, 1e-7);
        const SimulationMCResult res = simulate_ss(p, s0, r, 0.0, T, K, 400000, 5);
        record_margin("ss_black76_limit", res.values[1], b76.npv, 4 * res.std_errors[1], res.std_errors[1]);
        EXPECT_NEAR(res.values[1], b76.npv, 4 * res.std_errors[1]);
    }
} // namespace quantModeling
