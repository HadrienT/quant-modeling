// FX quoting conventions in the library (issue #524), against the
// independent oracle of WP 34 lot 12 (tests/support/fx_commodity_oracle.hpp)
// and the published tables testFxCommodityLiterature.cpp already reads:
// - Clark 2011 (`clark-2011-foreign-exchange-option-pricing`): EURUSD 1Y of
//   section 3.5.4 / Table 3.3 (ATM 1.3620, market strangle strikes 1.5449
//   and 1.2050, price 0.078633), the SABR fit of section 3.10.1 (alpha
//   0.17431060, rho -0.11268306, nu 0.81694072) and its Table 3.7; USDJPY
//   1Y's premium-adjusted ATM 88.4798 (section 3.5.5).
// - Reiswich-Wystup 2012 (`reiswich-wystup-2012-fx-volatility-smile-
//   construction`): Table 3 markets, Table 4 ATM, Table 5 smile strikes and
//   vols, Table 6 market strangles, Table 8 calibrated smile strangles of
//   their simplified parabolic smile.
// - Reiswich-Wystup 2010: the delta-neutral strike 1.2130.

#include <gtest/gtest.h>

#include "quantModeling/market/fx_conventions.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "support/fx_commodity_oracle.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::fxc;

        void record_margin(const std::string &id, double observed, double expected, double tolerance)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
        }

        double round_to(double x, double unit)
        {
            return std::round(x / unit) * unit;
        }

        orc::DeltaType to_oracle(FxDeltaType t)
        {
            switch (t)
            {
                case FxDeltaType::SpotPips:
                    return orc::DeltaType::SpotPips;
                case FxDeltaType::ForwardPips:
                    return orc::DeltaType::ForwardPips;
                case FxDeltaType::SpotPremiumAdjusted:
                    return orc::DeltaType::SpotPremiumAdjusted;
                case FxDeltaType::ForwardPremiumAdjusted:
                    return orc::DeltaType::ForwardPremiumAdjusted;
            }
            return orc::DeltaType::SpotPips;
        }

        constexpr FxDeltaType kAllTypes[] = {FxDeltaType::SpotPips, FxDeltaType::ForwardPips,
                                             FxDeltaType::SpotPremiumAdjusted, FxDeltaType::ForwardPremiumAdjusted};

        struct Market
        {
            FxMarket lib;
            orc::Fx oracle;
        };

        Market make(double S, double rd, double rf, double tau)
        {
            return {FxMarket{S, rd, rf, tau}, orc::Fx{S, rd, rf, tau}};
        }

        // Clark 2011 sections 3.5.4 and 3.5.5 (discount factors of the book).
        const Market kClarkEurUsd = make(1.3465, -std::log(0.971049), -std::log(0.966001), 1.0);
        const Market kClarkUsdJpy = make(90.72, -std::log(0.983050), -std::log(0.971049), 1.0);
        // Reiswich-Wystup 2012 Table 3 (tau = 31/365, see testFxCommodityLiterature.cpp).
        const Market kRwEurUsd = make(1.3088, 0.003525, 0.020113, 31.0 / 365.0);
        const Market kRwUsdJpy = make(90.68, 0.0042875, 0.003525, 31.0 / 365.0);
        // A high-carry long-dated market, where spot and forward deltas and
        // the premium adjustment differ most.
        const Market kCarry = make(15.0, 0.11, 0.01, 5.0);
    } // namespace

    // ── Deltas, strikes, ATM against the oracle ──────────────────────────────

    TEST(FxConventions, DeltasMatchTheOracle)
    {
        for (const Market &mk : {kClarkEurUsd, kClarkUsdJpy, kRwUsdJpy, kCarry})
            for (FxDeltaType t : kAllTypes)
                for (double m : {0.7, 0.95, 1.0, 1.1, 1.5})
                    for (double vol : {0.05, 0.2, 0.6})
                        for (int phi : {+1, -1})
                        {
                            const double K = m * mk.lib.forward();
                            const double want = mk.oracle.delta(to_oracle(t), K, vol, phi);
                            EXPECT_NEAR(fx_delta(mk.lib, t, K, vol, phi > 0), want, 4.5e-16 * std::max(1.0, std::abs(want)))
                                << int(t) << " " << m << " " << vol << " " << phi;
                        }
        // The price is Garman-Kohlhagen, as the library's engine prices it.
        for (int phi : {+1, -1})
        {
            const double K = 1.30, vol = 0.1825;
            FXOptionInput in{};
            in.spot = kClarkEurUsd.lib.spot;
            in.rate_domestic = kClarkEurUsd.lib.rate_domestic;
            in.rate_foreign = kClarkEurUsd.lib.rate_foreign;
            in.vol = vol;
            in.strike = K;
            in.maturity = 1.0;
            in.is_call = phi > 0;
            const PricingResult r = price_fx_option_analytic(in);
            EXPECT_NEAR(fx_vanilla_price(kClarkEurUsd.lib, K, vol, phi > 0), r.npv, 1e-15);
            EXPECT_NEAR(fx_vanilla_price(kClarkEurUsd.lib, K, vol, phi > 0), kClarkEurUsd.oracle.price(K, vol, phi), 1e-15);
            // Spot pips = the engine's dV/dS; spot premium-adjusted = dV/dS - V/S.
            EXPECT_NEAR(fx_delta(kClarkEurUsd.lib, FxDeltaType::SpotPips, K, vol, phi > 0), *r.greeks.delta, 1e-14);
            EXPECT_NEAR(fx_delta(kClarkEurUsd.lib, FxDeltaType::SpotPremiumAdjusted, K, vol, phi > 0),
                        *r.greeks.delta - r.npv / in.spot, 1e-14);
        }
    }

    TEST(FxConventions, StrikeFromDeltaMatchesTheOracleAndRoundTrips)
    {
        double worst = 0.0;
        for (const Market &mk : {kClarkEurUsd, kClarkUsdJpy, kRwEurUsd, kRwUsdJpy, kCarry})
            for (FxDeltaType t : kAllTypes)
                for (double d : {0.05, 0.10, 0.25, 0.40})
                    for (double vol : {0.08, 0.2, 0.4})
                        for (int phi : {+1, -1})
                        {
                            // Spot deltas are capped at e^{-r_f tau}: scale the target.
                            const double target = phi * d * (is_spot_delta(t) ? mk.lib.df_foreign() : 1.0);
                            // A premium-adjusted call delta above its maximum has no strike.
                            if (phi > 0 && is_premium_adjusted(t) &&
                                target > fx_delta(mk.lib, t, fx_premium_adjusted_call_max_strike(mk.lib, vol), vol, true))
                            {
                                EXPECT_THROW(fx_strike_from_delta(mk.lib, t, target, vol, true), InvalidInput);
                                continue;
                            }
                            const double K = fx_strike_from_delta(mk.lib, t, target, vol, phi > 0);
                            const double Ko = mk.oracle.strike_from_delta(to_oracle(t), target, vol, phi);
                            worst = std::max(worst, std::abs(K / Ko - 1.0));
                            EXPECT_NEAR(K, Ko, 1e-12 * Ko) << int(t) << " " << d << " " << vol << " " << phi;
                            EXPECT_NEAR(fx_delta(mk.lib, t, K, vol, phi > 0), target, 1e-14);
                        }
        record_margin("fx_strike_from_delta_vs_oracle_rel", worst, 0.0, 1e-12);
    }

    TEST(FxConventions, PremiumAdjustedCallStrikeIsRightOfTheDeltaMaximum)
    {
        // Reiswich-Wystup 2010 Exhibit 7: the premium-adjusted call delta
        // rises to a maximum then falls; a delta below the maximum has two
        // strikes, the market's is the right one; above it, none.
        const FxMarket &m = kCarry.lib;
        const double vol = 0.6;
        const double k_max = fx_premium_adjusted_call_max_strike(m, vol);
        const auto pa = [&](double K)
        { return fx_delta(m, FxDeltaType::ForwardPremiumAdjusted, K, vol, true); };
        const double d_max = pa(k_max);
        EXPECT_GT(d_max, pa(k_max * (1 - 1e-4)));
        EXPECT_GT(d_max, pa(k_max * (1 + 1e-4)));
        for (double frac : {0.2, 0.6, 0.99})
        {
            const double K = fx_strike_from_delta(m, FxDeltaType::ForwardPremiumAdjusted, frac * d_max, vol, true);
            EXPECT_GT(K, k_max);
            EXPECT_NEAR(pa(K), frac * d_max, 1e-14);
        }
        // The spot type has its maximum at the same strike.
        const double ks = fx_strike_from_delta(m, FxDeltaType::SpotPremiumAdjusted, 0.5 * d_max * m.df_foreign(), vol, true);
        EXPECT_GT(ks, k_max);
        EXPECT_THROW(fx_strike_from_delta(m, FxDeltaType::ForwardPremiumAdjusted, 1.01 * d_max, vol, true), InvalidInput);
        EXPECT_THROW(fx_strike_from_delta(m, FxDeltaType::SpotPips, 0.99, vol, true), InvalidInput); // above e^{-r_f tau}
        EXPECT_THROW(fx_strike_from_delta(m, FxDeltaType::ForwardPips, -0.25, vol, true), InvalidInput);
    }

    TEST(FxConventions, AtmStrikesMatchThePublishedOnes)
    {
        // Clark 3.5.4: EURUSD, spot pips, delta-neutral at 18.25 %: 1.3620;
        // ATMF 1.3395.
        EXPECT_DOUBLE_EQ(round_to(fx_atm_strike(kClarkEurUsd.lib, FxAtmConvention::DeltaNeutral, FxDeltaType::SpotPips, 0.1825), 1e-4),
                         1.3620);
        EXPECT_DOUBLE_EQ(round_to(fx_atm_strike(kClarkEurUsd.lib, FxAtmConvention::Forward, FxDeltaType::SpotPips, 0.1825), 1e-4),
                         1.3395);
        // Clark 3.5.5: USDJPY, premium-adjusted, at 15.95 %: 88.4798.
        const double k_jpy =
            fx_atm_strike(kClarkUsdJpy.lib, FxAtmConvention::DeltaNeutral, FxDeltaType::SpotPremiumAdjusted, 0.1595);
        EXPECT_DOUBLE_EQ(round_to(k_jpy, 1e-4), 88.4798);
        EXPECT_NEAR(k_jpy, kClarkUsdJpy.oracle.atm_dns_premium_adjusted(0.1595), 1e-12);
        // Reiswich-Wystup 2012 Table 4: EURUSD 1.3096.
        EXPECT_DOUBLE_EQ(round_to(fx_atm_strike(kRwEurUsd.lib, FxAtmConvention::DeltaNeutral, FxDeltaType::SpotPips, 0.216215), 1e-4),
                         1.3096);
        // Reiswich-Wystup 2010: forward 1.21, 10 %, 0.5 years: 1.2130.
        const FxMarket rw10{1.21, 0.0, 0.0, 0.5};
        EXPECT_DOUBLE_EQ(round_to(fx_atm_strike(rw10, FxAtmConvention::DeltaNeutral, FxDeltaType::ForwardPips, 0.10), 1e-4), 1.2130);
        // The straddle at those strikes has zero delta of the matching type.
        for (const Market &mk : {kClarkEurUsd, kClarkUsdJpy, kCarry})
            for (FxDeltaType t : kAllTypes)
            {
                const double k = fx_atm_strike(mk.lib, FxAtmConvention::DeltaNeutral, t, 0.3);
                EXPECT_NEAR(fx_delta(mk.lib, t, k, 0.3, true) + fx_delta(mk.lib, t, k, 0.3, false), 0.0, 1e-15);
                const double ko = is_premium_adjusted(t) ? mk.oracle.atm_dns_premium_adjusted(0.3) : mk.oracle.atm_dns_pips(0.3);
                EXPECT_NEAR(k, ko, 1e-14 * ko);
            }
    }

    TEST(FxConventions, MarketStranglesMatchThePublishedOnes)
    {
        // Clark 3.6.1: 18.25 % + 0.95 %, spot pips: 1.5449 / 1.2050, 0.078633.
        {
            const FxSmileQuote q{0.1825, -0.0060, 0.0095, 0.25, FxDeltaType::SpotPips, FxAtmConvention::DeltaNeutral};
            const FxMarketStrangle ms = fx_market_strangle(kClarkEurUsd.lib, q);
            EXPECT_DOUBLE_EQ(round_to(ms.call_strike, 1e-4), 1.5449);
            EXPECT_DOUBLE_EQ(round_to(ms.put_strike, 1e-4), 1.2050);
            record_margin("clark_ms_price", ms.price, 0.078633, 1e-6);
            EXPECT_NEAR(ms.price, 0.078633, 1e-6);
        }
        // Reiswich-Wystup 2012 Table 6.
        {
            const FxSmileQuote q{0.216215, -0.005, 0.007375, 0.25, FxDeltaType::SpotPips, FxAtmConvention::DeltaNeutral};
            const FxMarketStrangle ms = fx_market_strangle(kRwEurUsd.lib, q);
            EXPECT_DOUBLE_EQ(round_to(ms.call_strike, 1e-4), 1.3685);
            EXPECT_DOUBLE_EQ(round_to(ms.put_strike, 1e-4), 1.2535);
            record_margin("rw2012_eurusd_ms_price", ms.price, 0.0254782, 5e-8);
            EXPECT_NEAR(ms.price, 0.0254782, 5e-8);
        }
        {
            const FxSmileQuote q{0.21, -0.053, 0.00184, 0.25, FxDeltaType::SpotPremiumAdjusted, FxAtmConvention::DeltaNeutral};
            const FxMarketStrangle ms = fx_market_strangle(kRwUsdJpy.lib, q);
            EXPECT_DOUBLE_EQ(round_to(ms.call_strike, 1e-2), 94.55);
            EXPECT_DOUBLE_EQ(round_to(ms.put_strike, 1e-2), 87.00);
            record_margin("rw2012_usdjpy_ms_price", ms.price, 1.67072, 5e-6);
            EXPECT_NEAR(ms.price, 1.67072, 5e-6);
        }
    }

    // ── Smile construction ──────────────────────────────────────────────────

    namespace
    {
        struct RwCase
        {
            const char *name;
            Market mk;
            FxSmileQuote q;
            double sigma_s;          // Table 8
            double unit_s;           // its last printed digit
            double k25c, k25p, unit; // Table 5
            double v25c, v25p;       // Table 5
            double vms_c, vms_p;     // Table 6
        };
    } // namespace

    TEST(FxConventions, ParabolicSmileReproducesReiswichWystup2012)
    {
        // Table 3 quotes; EURUSD spot pips, USDJPY spot premium-adjusted,
        // both delta-neutral ATM. USDJPY's tables (5, 6, 8) are reproduced
        // with the pips delta-neutral ATM strike 90.86 of their Table 4, not
        // the premium-adjusted one (90.52) their text calls for: see
        // ParabolicSmileUsdJpyNeedsThePipsAtm below.
        const RwCase cases[] = {
            {"eurusd", kRwEurUsd,
             FxSmileQuote{0.216215, -0.005, 0.007375, 0.25, FxDeltaType::SpotPips, FxAtmConvention::DeltaNeutral},
             0.007377, 1e-6, 1.3677, 1.2530, 1e-4, 0.221092, 0.226092, 0.221216, 0.225953},
            {"usdjpy", kRwUsdJpy,
             FxSmileQuote{0.21, -0.053, 0.00184, 0.25, FxDeltaType::SpotPremiumAdjusted, FxAtmConvention::DeltaNeutralPips},
             0.00419, 1e-5, 94.10, 86.51, 1e-2, 0.187693, 0.240693, 0.185435, 0.237778},
        };
        for (const RwCase &c : cases)
        {
            const FxParabolicCalibration cal = calibrate_fx_parabolic_smile(c.mk.lib, c.q);
            const FxParabolicSmile &sm = cal.smile;
            const FxSmileReport &r = cal.report;
            const std::string id = std::string("rw2012_parabolic_") + c.name;
            record_margin(id + "_sigma_s", sm.smile_strangle(), c.sigma_s, 0.5 * c.unit_s);
            EXPECT_NEAR(sm.smile_strangle(), c.sigma_s, 0.5 * c.unit_s + 1e-12) << c.name;
            // Table 5: the smile's 25-delta strikes and vols.
            EXPECT_DOUBLE_EQ(round_to(r.call_strike, c.unit), c.k25c) << c.name;
            EXPECT_DOUBLE_EQ(round_to(r.put_strike, c.unit), c.k25p) << c.name;
            EXPECT_NEAR(r.call_vol, c.v25c, 1e-5) << c.name; // Table 5 is Table 8's sigma_s, rounded, plus ATM +- RR / 2
            EXPECT_NEAR(r.put_vol, c.v25p, 1e-5) << c.name;
            // Table 6: the smile's vols at the market strangle strikes.
            record_margin(id + "_vol_call_ms", sm.vol(r.market_strangle.call_strike), c.vms_c, 5e-7);
            record_margin(id + "_vol_put_ms", sm.vol(r.market_strangle.put_strike), c.vms_p, 5e-7);
            EXPECT_NEAR(sm.vol(r.market_strangle.call_strike), c.vms_c, 5e-7) << c.name;
            EXPECT_NEAR(sm.vol(r.market_strangle.put_strike), c.vms_p, 5e-7) << c.name;
            // The three conditions hold to the solver's precision.
            EXPECT_LT(r.max_residual, 1e-12) << c.name;
            EXPECT_NEAR(r.call_vol - r.put_vol, c.q.risk_reversal, 1e-13);
            EXPECT_NEAR(r.smile_strangle, sm.smile_strangle(), 1e-13);
            // c1, c2 as the paper writes them, equations (24)-(25).
            const double a = sm.a(), D = c.q.delta, Da = sm.atm_delta(), sS = sm.smile_strangle(), sR = c.q.risk_reversal;
            const double den = 2 * (2 * D - a) * (D - Da) * (D - a + Da);
            const double c1 = (a * a * (2 * sS + sR) - 2 * a * (2 * sS + sR) * (D + Da) +
                               2 * (D * D * sR + 4 * sS * D * Da + sR * Da * Da)) /
                              den;
            const double c2 = (4 * D * sS - a * (2 * sS + sR) + 2 * sR * Da) / den;
            EXPECT_NEAR(sm.c1(), c1, 1e-13 * std::max(1.0, std::abs(c1))) << c.name;
            EXPECT_NEAR(sm.c2(), c2, 1e-13 * std::max(1.0, std::abs(c2))) << c.name;
        }
    }

    TEST(FxConventions, ParabolicSmileUsdJpyNeedsThePipsAtm)
    {
        // Paper finding (Reiswich-Wystup 2012): with the premium-adjusted
        // delta-neutral ATM their text prescribes for USDJPY, the smile
        // strangle is 0.402 %, not Table 8's 0.419 %, and the Table 6 vols
        // miss by ~5e-4; the pips delta-neutral ATM of Table 4 gives every
        // printed digit. Pinned, so that a change of convention shows.
        FxSmileQuote q{0.21, -0.053, 0.00184, 0.25, FxDeltaType::SpotPremiumAdjusted, FxAtmConvention::DeltaNeutral};
        const FxParabolicCalibration pa = calibrate_fx_parabolic_smile(kRwUsdJpy.lib, q);
        EXPECT_GT(std::abs(pa.smile.smile_strangle() - 0.00419), 1e-4);
        EXPECT_DOUBLE_EQ(round_to(pa.report.atm_strike, 1e-2), 90.52);
        q.atm = FxAtmConvention::DeltaNeutralPips;
        const FxParabolicCalibration pips = calibrate_fx_parabolic_smile(kRwUsdJpy.lib, q);
        EXPECT_NEAR(pips.smile.smile_strangle(), 0.00419, 5e-6);
        EXPECT_DOUBLE_EQ(round_to(pips.report.atm_strike, 1e-2), 90.86);
    }

    TEST(FxConventions, SabrSmileReproducesClark2011)
    {
        // Clark 3.10.1: beta = 1 fits Table 3.3's EURUSD 1Y quotes with
        // alpha 0.17431060, rho -0.11268306, nu 0.81694072; Table 3.7's smile
        // strikes 1.2034 / 1.5410 and vols.
        const FxSmileQuote q{0.1825, -0.0060, 0.0095, 0.25, FxDeltaType::SpotPips, FxAtmConvention::DeltaNeutral};
        const FxSabrCalibration cal = calibrate_fx_sabr_smile(kClarkEurUsd.lib, q);
        // Clark's eight digits are those of a solver stopped short: they meet
        // the ATM and risk reversal conditions to 2e-9 and 5e-9 in vol
        // (checked below), ours meets all three to 1e-12, and nu moves by
        // 7.7e-7 over that gap.
        record_margin("clark_sabr_alpha", cal.params.alpha, 0.17431060, 5e-8);
        record_margin("clark_sabr_rho", cal.params.rho, -0.11268306, 1e-7);
        record_margin("clark_sabr_nu", cal.params.nu, 0.81694072, 1e-6);
        EXPECT_NEAR(cal.params.alpha, 0.17431060, 5e-8);
        EXPECT_NEAR(cal.params.rho, -0.11268306, 1e-7);
        EXPECT_NEAR(cal.params.nu, 0.81694072, 1e-6);
        {
            const SABRParams clark{0.17431060, 1.0, -0.11268306, 0.81694072};
            const double f = kClarkEurUsd.lib.forward();
            const auto cv = [&](double k)
            { return sabr_implied_vol(f, k, 1.0, clark); };
            const double kc = fx_smile_strike_from_delta(kClarkEurUsd.lib, q.delta_type, 0.25, cv, true);
            const double kp = fx_smile_strike_from_delta(kClarkEurUsd.lib, q.delta_type, -0.25, cv, false);
            const double atm_err = cv(cal.report.atm_strike) - q.atm_vol;
            const double rr_err = cv(kc) - cv(kp) - q.risk_reversal;
            std::cout << "[clark params] atm residual " << atm_err << ", rr residual " << rr_err << "\n";
            EXPECT_LT(std::abs(atm_err), 1e-8);
            EXPECT_LT(std::abs(rr_err), 1e-8);
        }
        const FxSmileReport &r = cal.report;
        EXPECT_LT(r.max_residual, 1e-12);
        EXPECT_DOUBLE_EQ(round_to(r.put_strike, 1e-4), 1.2034);
        EXPECT_DOUBLE_EQ(round_to(r.call_strike, 1e-4), 1.5410);
        EXPECT_NEAR(r.put_vol, 0.1949, 5e-5);
        EXPECT_NEAR(r.call_vol, 0.1889, 5e-5);
        // Table 3.7's smile vols at the market strangle strikes, and its
        // Table 3.8 prices of the strangle legs under the smile.
        const auto vol = [&](double k)
        { return sabr_implied_vol(kClarkEurUsd.lib.forward(), k, 1.0, cal.params); };
        const FxMarketStrangle &ms = r.market_strangle;
        EXPECT_NEAR(vol(ms.put_strike), 0.1947, 5e-5);
        EXPECT_NEAR(vol(ms.call_strike), 0.1893, 5e-5);
        EXPECT_NEAR(fx_vanilla_price(kClarkEurUsd.lib, ms.put_strike, vol(ms.put_strike), false), 0.044275, 1e-6);
        EXPECT_NEAR(fx_vanilla_price(kClarkEurUsd.lib, ms.call_strike, vol(ms.call_strike), true), 0.034358, 1e-6);
        // The smile strike from delta agrees with the oracle-side search the
        // literature test runs (spot pips delta at the smile vol).
        EXPECT_NEAR(fx_delta(kClarkEurUsd.lib, FxDeltaType::SpotPips, r.call_strike, vol(r.call_strike), true), 0.25, 1e-14);
        EXPECT_NEAR(fx_delta(kClarkEurUsd.lib, FxDeltaType::SpotPips, r.put_strike, vol(r.put_strike), false), -0.25, 1e-14);
    }

    TEST(FxConventions, SabrAndParabolicAgreeAtTheQuotedPoints)
    {
        // Two smile families calibrated to the same quotes meet the same
        // three conditions: same ATM vol, same risk reversal and the same
        // market strangle price; only their smile strangles differ.
        for (FxDeltaType t : {FxDeltaType::SpotPips, FxDeltaType::ForwardPremiumAdjusted})
        {
            const FxSmileQuote q{0.1825, -0.0060, 0.0095, 0.25, t, FxAtmConvention::DeltaNeutral};
            const FxSabrCalibration sabr = calibrate_fx_sabr_smile(kClarkEurUsd.lib, q);
            const FxParabolicCalibration par = calibrate_fx_parabolic_smile(kClarkEurUsd.lib, q);
            EXPECT_LT(sabr.report.max_residual, 1e-12);
            EXPECT_LT(par.report.max_residual, 1e-12);
            EXPECT_NEAR(sabr.report.market_strangle_smile_price, par.report.market_strangle_smile_price, 1e-12);
            EXPECT_NEAR(sabr.report.smile_strangle, par.report.smile_strangle, 2e-3); // both near the broker 0.95 %
        }
    }
} // namespace quantModeling
