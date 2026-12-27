#include <gtest/gtest.h>

#include "quantModeling/instruments/base.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <cmath>
#include <optional>

namespace quantModeling
{
    namespace
    {

        constexpr Real S0 = 100.0;
        constexpr Real K = 100.0;
        constexpr Real T = 1.0;
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real sigma = 0.20;

        // ── Helpers ─────────────────────────────────────────────────────────
        PricingResult priceDigital(bool is_call,
                                   DigitalPayoffType payoff_type,
                                   Real cash_amount = 1.0,
                                   Real strike = K,
                                   Real maturity = T)
        {
            DigitalBSInput in{};
            in.spot = S0;
            in.strike = strike;
            in.maturity = maturity;
            in.rate = r;
            in.dividend = q;
            in.vol = sigma;
            in.is_call = is_call;
            in.payoff_type = payoff_type;
            in.cash_amount = cash_amount;

            PricingRequest request{
                InstrumentKind::EquityDigitalOption,
                ModelKind::BlackScholes,
                EngineKind::Analytic,
                PricingInput{in}};
            return default_registry().price(request);
        }

        // ── Closed-form reference values (BS digital) ───────────────────────
        // d2 = [ln(S/K) + (r - q - 0.5*sigma^2)*T] / (sigma*sqrt(T))
        Real bs_d2()
        {
            return (std::log(S0 / K) + (r - q - 0.5 * sigma * sigma) * T) /
                   (sigma * std::sqrt(T));
        }
        Real bs_d1()
        {
            return bs_d2() + sigma * std::sqrt(T);
        }

    } // namespace

    // ─────────────────────────────────────────────────────────────────────────
    //  Cash-or-nothing
    // ─────────────────────────────────────────────────────────────────────────

    TEST(DigitalAnalytic, CashOrNothingCallPrice)
    {
        const auto res = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0);
        // Reference: e^{-rT} * N(d2)
        const Real expected = std::exp(-r * T) * 0.5 * std::erfc(-bs_d2() / std::sqrt(2.0));
        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(DigitalAnalytic, CashOrNothingPutPrice)
    {
        const auto res = priceDigital(false, DigitalPayoffType::CashOrNothing, 1.0);
        // Reference: e^{-rT} * N(-d2)
        const Real expected = std::exp(-r * T) * 0.5 * std::erfc(bs_d2() / std::sqrt(2.0));
        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(DigitalAnalytic, CashOrNothingCallPutParity)
    {
        // N(d2) + N(-d2) = 1  →  call + put = e^{-rT} * cash
        const Real C = priceDigital(true, DigitalPayoffType::CashOrNothing, 5.0).npv;
        const Real P = priceDigital(false, DigitalPayoffType::CashOrNothing, 5.0).npv;
        const Real expected = 5.0 * std::exp(-r * T);
        EXPECT_NEAR(C + P, expected, 1e-10);
    }

    TEST(DigitalAnalytic, CashOrNothingScalesWithCash)
    {
        const Real p1 = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0).npv;
        const Real p10 = priceDigital(true, DigitalPayoffType::CashOrNothing, 10.0).npv;
        EXPECT_NEAR(p10, 10.0 * p1, 1e-10);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Asset-or-nothing
    // ─────────────────────────────────────────────────────────────────────────

    TEST(DigitalAnalytic, AssetOrNothingCallPrice)
    {
        const auto res = priceDigital(true, DigitalPayoffType::AssetOrNothing);
        // Reference: S0 * e^{-qT} * N(d1)
        const Real expected = S0 * std::exp(-q * T) * 0.5 * std::erfc(-bs_d1() / std::sqrt(2.0));
        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(DigitalAnalytic, AssetOrNothingPutPrice)
    {
        const auto res = priceDigital(false, DigitalPayoffType::AssetOrNothing);
        // Reference: S0 * e^{-qT} * N(-d1)
        const Real expected = S0 * std::exp(-q * T) * 0.5 * std::erfc(bs_d1() / std::sqrt(2.0));
        EXPECT_NEAR(res.npv, expected, 1e-10);
    }

    TEST(DigitalAnalytic, AssetOrNothingCallPutParity)
    {
        // N(d1) + N(-d1) = 1  →  call + put = S0 * e^{-qT}
        const Real C = priceDigital(true, DigitalPayoffType::AssetOrNothing).npv;
        const Real P = priceDigital(false, DigitalPayoffType::AssetOrNothing).npv;
        const Real expected = S0 * std::exp(-q * T);
        EXPECT_NEAR(C + P, expected, 1e-10);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Vanilla = Asset-or-nothing call - Cash-or-nothing call (with cash = K)
    // ─────────────────────────────────────────────────────────────────────────

    TEST(DigitalAnalytic, VanillaDecomposition)
    {
        // Vanilla call = AoN call - K * CoN call
        const Real aon = priceDigital(true, DigitalPayoffType::AssetOrNothing).npv;
        const Real con = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0).npv;
        const Real digital_vanilla = aon - K * con;

        // Compare with BS analytic vanilla
        VanillaBSInput van{S0, K, T, r, q, sigma, true};
        PricingRequest req{InstrumentKind::EquityVanillaOption,
                           ModelKind::BlackScholes, EngineKind::Analytic,
                           PricingInput{van}};
        const Real vanilla_price = default_registry().price(req).npv;

        EXPECT_NEAR(digital_vanilla, vanilla_price, 1e-10);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  Monotonicity / boundary tests
    // ─────────────────────────────────────────────────────────────────────────

    TEST(DigitalAnalytic, CashCallMonotoneInSpot)
    {
        // Deep ITM digital call (low K) → N(d2) → 1
        const Real deep_itm = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0, 50.0).npv;
        const Real atm = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0, 100.0).npv;
        const Real deep_otm = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0, 150.0).npv;

        EXPECT_GT(deep_itm, atm);
        EXPECT_GT(atm, deep_otm);
    }

    TEST(DigitalAnalytic, DeepITMCashCallApproachesDiscount)
    {
        // Very deep ITM: K = 1, S0 = 100 → N(d2) ≈ 1
        const Real npv = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0, 1.0).npv;
        const Real df = std::exp(-r * T);
        EXPECT_NEAR(npv, df, 1e-3);
    }

    TEST(DigitalAnalytic, DeepOTMCashCallNearZero)
    {
        // Very deep OTM: K = 1000, S0 = 100 → N(d2) ≈ 0
        const Real npv = priceDigital(true, DigitalPayoffType::CashOrNothing, 1.0, 1000.0).npv;
        EXPECT_NEAR(npv, 0.0, 1e-6);
    }

    TEST(DigitalAnalytic, PositivePrice)
    {
        EXPECT_GT(priceDigital(true, DigitalPayoffType::CashOrNothing).npv, 0.0);
        EXPECT_GT(priceDigital(false, DigitalPayoffType::CashOrNothing).npv, 0.0);
        EXPECT_GT(priceDigital(true, DigitalPayoffType::AssetOrNothing).npv, 0.0);
        EXPECT_GT(priceDigital(false, DigitalPayoffType::AssetOrNothing).npv, 0.0);
    }

    TEST(DigitalAnalytic, DiagnosticsContainType)
    {
        auto res = priceDigital(true, DigitalPayoffType::CashOrNothing);
        EXPECT_NE(res.diagnostics.find("cash-or-nothing"), std::string::npos);

        res = priceDigital(true, DigitalPayoffType::AssetOrNothing);
        EXPECT_NE(res.diagnostics.find("asset-or-nothing"), std::string::npos);
    }

    // ─────────────────────────────────────────────────────────────────────────
    //  sigma sqrt(T) = 0: the limit of the formula, never NaN (#561)
    // ─────────────────────────────────────────────────────────────────────────

    namespace
    {
        PricingResult priceDigitalAt(Real vol, Real maturity, Real strike, bool is_call, DigitalPayoffType type,
                                     Real cash_amount = 1.0)
        {
            DigitalBSInput in{};
            in.spot = S0;
            in.strike = strike;
            in.maturity = maturity;
            in.rate = r;
            in.dividend = q;
            in.vol = vol;
            in.is_call = is_call;
            in.payoff_type = type;
            in.cash_amount = cash_amount;
            return default_registry().price(
                {InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes, EngineKind::Analytic, PricingInput{in}});
        }

        bool finite_or_unset(const std::optional<Real> &g)
        {
            return !g || std::isfinite(*g);
        }

        Real forward(Real maturity)
        {
            return S0 * std::exp((r - q) * maturity);
        }

        constexpr DigitalPayoffType kTypes[] = {DigitalPayoffType::CashOrNothing,
                                                DigitalPayoffType::AssetOrNothing};
    } // namespace

    TEST(DigitalAnalyticZeroVol, NeverNaN)
    {
        for (const Real vol : {0.0, 0.2})
            for (const Real maturity : {0.0, 1.0})
            {
                if (vol * maturity != 0.0)
                    continue;
                for (const Real strike : {90.0, 100.0, forward(maturity), 110.0})
                    for (const bool call : {true, false})
                        for (const auto type : kTypes)
                        {
                            const auto res = priceDigitalAt(vol, maturity, strike, call, type);
                            SCOPED_TRACE(::testing::Message() << "vol=" << vol << " T=" << maturity
                                                              << " K=" << strike << " call=" << call);
                            EXPECT_TRUE(std::isfinite(res.npv));
                            EXPECT_TRUE(finite_or_unset(res.greeks.delta));
                            EXPECT_TRUE(finite_or_unset(res.greeks.gamma));
                            EXPECT_TRUE(finite_or_unset(res.greeks.vega));
                            EXPECT_TRUE(finite_or_unset(res.greeks.rho));
                            EXPECT_TRUE(finite_or_unset(res.greeks.theta));
                        }
            }
    }

    TEST(DigitalAnalyticZeroVol, PinsTheLimits)
    {
        const Real df_r = std::exp(-r * T), df_q = std::exp(-q * T);
        // sigma = 0, T = 1: the forward is 103.05, so K = 90 and 100 pay, 110 does not.
        auto res = priceDigitalAt(0.0, T, 90.0, true, DigitalPayoffType::CashOrNothing);
        EXPECT_DOUBLE_EQ(res.npv, df_r);
        EXPECT_EQ(*res.greeks.delta, 0.0);
        EXPECT_EQ(*res.greeks.gamma, 0.0);
        EXPECT_EQ(*res.greeks.vega, 0.0);
        EXPECT_DOUBLE_EQ(*res.greeks.rho, -T * df_r);
        EXPECT_DOUBLE_EQ(*res.greeks.theta, r * df_r);
        EXPECT_DOUBLE_EQ(priceDigitalAt(0.0, T, 100.0, true, DigitalPayoffType::CashOrNothing).npv, df_r);
        EXPECT_EQ(priceDigitalAt(0.0, T, 110.0, true, DigitalPayoffType::CashOrNothing).npv, 0.0);
        EXPECT_DOUBLE_EQ(priceDigitalAt(0.0, T, 110.0, false, DigitalPayoffType::CashOrNothing).npv, df_r);

        res = priceDigitalAt(0.0, T, 90.0, true, DigitalPayoffType::AssetOrNothing);
        EXPECT_DOUBLE_EQ(res.npv, S0 * df_q);
        EXPECT_DOUBLE_EQ(*res.greeks.delta, df_q);
        EXPECT_EQ(*res.greeks.rho, 0.0);
        EXPECT_DOUBLE_EQ(*res.greeks.theta, q * S0 * df_q);

        // T = 0: the payoff at the spot, 1/2 at the money.
        EXPECT_EQ(priceDigitalAt(sigma, 0.0, 90.0, true, DigitalPayoffType::CashOrNothing).npv, 1.0);
        EXPECT_EQ(priceDigitalAt(sigma, 0.0, 110.0, true, DigitalPayoffType::CashOrNothing).npv, 0.0);
        res = priceDigitalAt(sigma, 0.0, 100.0, true, DigitalPayoffType::CashOrNothing);
        EXPECT_EQ(res.npv, 0.5);
        EXPECT_FALSE(res.greeks.delta); // a Dirac: no finite limit
        EXPECT_FALSE(res.greeks.gamma);
        EXPECT_EQ(*res.greeks.vega, 0.0);
    }

    // Away from the forward, small positive vols converge to the sigma = 0 values,
    // the price and every greek.
    TEST(DigitalAnalyticZeroVol, SmallVolsConvergeAwayFromTheForward)
    {
        for (const Real strike : {90.0, 110.0})
            for (const bool call : {true, false})
                for (const auto type : kTypes)
                {
                    const auto lim = priceDigitalAt(0.0, T, strike, call, type);
                    for (const Real vol : {1e-3, 1e-6, 1e-9})
                    {
                        SCOPED_TRACE(::testing::Message() << "K=" << strike << " call=" << call << " vol=" << vol);
                        const auto res = priceDigitalAt(vol, T, strike, call, type);
                        EXPECT_NEAR(res.npv, lim.npv, 1e-12);
                        EXPECT_NEAR(*res.greeks.delta, *lim.greeks.delta, 1e-12);
                        EXPECT_NEAR(*res.greeks.gamma, *lim.greeks.gamma, 1e-12);
                        EXPECT_NEAR(*res.greeks.vega, *lim.greeks.vega, 1e-12);
                        EXPECT_NEAR(*res.greeks.rho, *lim.greeks.rho, 1e-12);
                        EXPECT_NEAR(*res.greeks.theta, *lim.greeks.theta, 1e-12);
                    }
                }
    }

    // At the forward the price tends to half the paying leg, and vega to a finite
    // limit, +-(leg) phi(0) sqrt(T) / 2; delta, gamma, rho and theta grow like
    // 1 / sigma and are left out.
    TEST(DigitalAnalyticZeroVol, AtTheForwardPriceAndVegaHaveALimit)
    {
        const Real F = forward(T);
        for (const bool call : {true, false})
            for (const auto type : kTypes)
            {
                SCOPED_TRACE(::testing::Message() << "call=" << call);
                const auto lim = priceDigitalAt(0.0, T, F, call, type);
                const auto res = priceDigitalAt(1e-4, T, F, call, type);
                const bool cash = type == DigitalPayoffType::CashOrNothing;
                const Real leg = cash ? std::exp(-r * T) : S0 * std::exp(-q * T);
                EXPECT_NEAR(lim.npv, 0.5 * leg, 1e-12 * leg);
                EXPECT_NEAR(res.npv, lim.npv, 1e-4 * leg);
                EXPECT_NEAR(*res.greeks.vega, *lim.greeks.vega, 1e-6 * std::abs(*lim.greeks.vega));
                EXPECT_FALSE(lim.greeks.delta);
                EXPECT_FALSE(lim.greeks.gamma);
                EXPECT_FALSE(lim.greeks.rho);
                EXPECT_FALSE(lim.greeks.theta);
            }
    }

} // namespace quantModeling
