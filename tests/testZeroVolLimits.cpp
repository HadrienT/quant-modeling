// Issue #545: every analytic engine of the Black-Scholes family at sigma = 0.
//
// The closed forms share d1 = (ln(F/K) + v^2/2) / v, which is 0/0 at the money
// forward when v = 0, and their gammas divide by S v. At sigma = 0 the price
// must be the limit of the formula: finite, and equal to the price at a vol
// so small that its time value is under the tolerance (1e-12: at the money
// forward the time value is DF F sigma sqrt(T / 2 pi) ~ 4e-11 here), and
// every greek an engine returns must be finite.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/pricers/adapters/commodity.hpp"
#include "quantModeling/pricers/adapters/equity_asian.hpp"
#include "quantModeling/pricers/adapters/equity_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_digital.hpp"
#include "quantModeling/pricers/adapters/equity_quanto.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla.hpp"
#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/inputs.hpp"

#include <cmath>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS = 100.0, kT = 1.0, kR = 0.05, kQ = 0.02;
        constexpr Real kTiny = 1e-12;

        /// Strikes below, at and above the forward S e^{(r - q) T}, and the spot.
        std::vector<Real> strikes(Real forward)
        {
            return {0.9 * forward, forward, 1.1 * forward, kS};
        }

        /// At the forward the greeks are compared at sigma = 1e-7 to 1e-5: at
        /// 1e-12 the rounding of ln(F/K), ~1e-16, moves d1 by 1e-4.
        void expect_limit(const std::string &id, const std::function<PricingResult(Real)> &price,
                          bool at_forward = false)
        {
            const PricingResult at0 = price(0.0);
            const PricingResult near0 = price(kTiny);
            const PricingResult greeks_near0 = at_forward ? price(1e-7) : near0;
            const Real greek_tol = at_forward ? 1e-5 : 1e-8;
            ASSERT_TRUE(std::isfinite(at0.npv)) << id << ": price " << at0.npv;
            EXPECT_NEAR(at0.npv, near0.npv, 1e-10 * std::max(1.0, std::abs(near0.npv))) << id;
            // Every greek returned is finite and the limit of the greek at a
            // vanishing vol (an engine leaves out the one with no limit, gamma
            // at the forward).
            const auto &g = at0.greeks;
            const auto &h = greeks_near0.greeks;
            const std::tuple<const char *, const std::optional<Real> *, const std::optional<Real> *> greeks[] = {
                {"delta", &g.delta, &h.delta},
                {"gamma", &g.gamma, &h.gamma},
                {"vega", &g.vega, &h.vega},
                {"theta", &g.theta, &h.theta},
                {"rho", &g.rho, &h.rho}};
            for (const auto &[name, v, w] : greeks)
            {
                if (!v->has_value())
                    continue;
                EXPECT_TRUE(std::isfinite(**v)) << id << ": " << name << " " << **v;
                if (w->has_value())
                {
                    EXPECT_NEAR(**v, **w, greek_tol * std::max(1.0, std::abs(**w))) << id << ": " << name;
                }
            }
        }

        std::string tag(const char *product, bool call, Real K)
        {
            return std::string(product) + (call ? "_call_K" : "_put_K") + std::to_string(K);
        }
    } // namespace

    TEST(ZeroVolLimits, Vanilla)
    {
        const Real F = kS * std::exp((kR - kQ) * kT);
        for (const bool call : {true, false})
            for (const Real K : strikes(F))
                expect_limit(tag("vanilla", call, K), [&](Real vol)
                             {
                                 VanillaBSInput in{kS, K, kT, kR, kQ, vol, call};
                                 return price_equity_vanilla_bs(in, EngineKind::Analytic); }, K == F);
    }

    TEST(ZeroVolLimits, Quanto)
    {
        // The quanto forward drifts at r_f - q - rho sigma sigma_X: rho = 0
        // keeps it at the strike grid's forward whatever the vol.
        const Real rf = 0.03;
        const Real F = kS * std::exp((rf - kQ) * kT);
        for (const bool call : {true, false})
            for (const Real K : strikes(F))
                expect_limit(tag("quanto", call, K), [&](Real vol)
                             {
                                 QuantoBSInput in{kS, K, kT, kR, rf, kQ, vol, 0.1, 0.0};
                                 in.is_call = call;
                                 return price_quanto_vanilla_bs(in, EngineKind::Analytic); }, K == F);
    }

    TEST(ZeroVolLimits, Asian)
    {
        for (const auto avg : {AsianAverageType::Arithmetic, AsianAverageType::Geometric})
        {
            const bool arith = avg == AsianAverageType::Arithmetic;
            // The average's forward at sigma = 0: S exprel((r - q) T), or the
            // geometric S e^{(r - q) T / 2}.
            const Real b = (kR - kQ) * kT;
            const Real F = arith ? kS * std::expm1(b) / b : kS * std::exp(0.5 * b);
            for (const bool call : {true, false})
                for (const Real K : strikes(F))
                    expect_limit(tag(arith ? "asian_arith" : "asian_geo", call, K), [&](Real vol)
                                 {
                                     AsianBSInput in{kS, K, kT, kR, kQ, vol, call, avg};
                                     return price_equity_asian_bs(in, EngineKind::Analytic); }, K == F);
        }
    }

    TEST(ZeroVolLimits, Barrier)
    {
        // No vanishing-vol reference here: Reiner-Rubinstein's (H/S)^{2 mu},
        // mu = (r - q - sigma^2/2) / sigma^2, overflows long before. At
        // sigma = 0 the path S e^{(r - q) t} is deterministic and monotone, so
        // it touches the barrier when the forward is past it, and the price is
        // the vanilla's (its sigma = 0 limit, checked above) or the rebate,
        // paid at maturity in both cases (the engine's convention).
        const Real F = kS * std::exp((kR - kQ) * kT);
        const Real rebate = 2.0, df = std::exp(-kR * kT);
        struct Case
        {
            BarrierType type;
            Real level;
        };
        // Barriers the deterministic path crosses and does not.
        const Case cases[] = {{BarrierType::DownAndOut, 90.0}, {BarrierType::DownAndIn, 90.0}, {BarrierType::UpAndOut, 120.0}, {BarrierType::UpAndIn, 120.0}, {BarrierType::UpAndOut, 102.0}, {BarrierType::UpAndIn, 102.0}};
        // Continuous monitoring (Reiner-Rubinstein), then 52 dates (the
        // quadrature of #490): the last date is the maturity, so they agree.
        for (const bool continuous : {true, false})
            for (const auto &c : cases)
                for (const bool call : {true, false})
                    for (const Real K : strikes(F))
                    {
                        const std::string id = tag(continuous ? "barrier" : "discrete_barrier", call, K) + "_type" +
                                               std::to_string(static_cast<int>(c.type)) + "_B" +
                                               std::to_string(c.level);
                        BarrierBSInput in{kS, K, kT, kR, kQ, 0.0, call, c.type, c.level};
                        in.rebate = rebate;
                        in.brownian_bridge = continuous;
                        const PricingResult got = price_equity_barrier_bs(in, EngineKind::Analytic);

                        const bool up = c.type == BarrierType::UpAndIn || c.type == BarrierType::UpAndOut;
                        const bool knock_in = c.type == BarrierType::UpAndIn || c.type == BarrierType::DownAndIn;
                        const bool touched = up ? F >= c.level : F <= c.level;
                        PricingResult want;
                        if (touched == knock_in)
                            want = price_equity_vanilla_bs(VanillaBSInput{kS, K, kT, kR, kQ, 0.0, call},
                                                           EngineKind::Analytic);
                        else
                        {
                            want.npv = rebate * df;
                            want.greeks.delta = 0.0;
                            want.greeks.gamma = 0.0;
                            want.greeks.vega = 0.0;
                            want.greeks.rho = -kT * rebate * df;
                            want.greeks.theta = kR * rebate * df; // -dV/dT
                        }
                        ASSERT_TRUE(std::isfinite(got.npv)) << id;
                        EXPECT_NEAR(got.npv, want.npv, 1e-12 * std::max(1.0, std::abs(want.npv))) << id;
                        const auto &g = got.greeks;
                        const auto &w = want.greeks;
                        const std::tuple<const char *, const std::optional<Real> *, const std::optional<Real> *>
                            greeks[] = {{"delta", &g.delta, &w.delta},
                                        {"gamma", &g.gamma, &w.gamma},
                                        {"vega", &g.vega, &w.vega},
                                        {"theta", &g.theta, &w.theta},
                                        {"rho", &g.rho, &w.rho}};
                        for (const auto &[name, v, ref] : greeks)
                        {
                            // The quadrature's route may skip greeks; a greek
                            // returned is the limit's, and one the limit has
                            // not (gamma at the forward) is not returned.
                            if (!v->has_value())
                                continue;
                            ASSERT_TRUE(ref->has_value()) << id << ": " << name << " has no limit";
                            EXPECT_NEAR(**v, **ref, 1e-12 * std::max(1.0, std::abs(**ref))) << id << ": " << name;
                        }
                    }
    }

    TEST(ZeroVolLimits, Digital)
    {
        const Real F = kS * std::exp((kR - kQ) * kT);
        for (const auto type : {DigitalPayoffType::CashOrNothing, DigitalPayoffType::AssetOrNothing})
            for (const bool call : {true, false})
                for (const Real K : strikes(F))
                {
                    // At the forward itself the digital jumps: its sigma -> 0
                    // limit is half the payoff, not the payoff at sigma = 0.
                    if (K == F)
                        continue;
                    expect_limit(tag(type == DigitalPayoffType::CashOrNothing ? "cash_digital" : "asset_digital",
                                     call, K),
                                 [&](Real vol)
                                 {
                                     DigitalBSInput in{kS, K, kT, kR, kQ, vol, call, type};
                                     return price_equity_digital_bs_analytic(in);
                                 });
                }
    }

    TEST(ZeroVolLimits, GarmanKohlhagen)
    {
        const Real S = 1.1, rd = 0.04, rf = 0.02;
        const Real F = S * std::exp((rd - rf) * kT);
        for (const bool call : {true, false})
            for (const Real K : {0.9 * F, F, 1.1 * F, S})
                expect_limit(tag("fx", call, K), [&](Real vol)
                             {
                                 FXOptionInput in{S, rd, rf, vol, K, kT, call};
                                 return price_fx_option_analytic(in); }, K == F);
    }

    TEST(ZeroVolLimits, Black76Commodity)
    {
        const Real storage = 0.01, convenience = 0.03;
        const Real F = kS * std::exp((kR + storage - convenience) * kT);
        for (const bool call : {true, false})
            for (const Real K : strikes(F))
                expect_limit(tag("commodity", call, K), [&](Real vol)
                             {
                                 CommodityOptionInput in{kS, kR, storage, convenience, vol, K, kT, call};
                                 return price_commodity_option_analytic(in); }, K == F);
    }

    TEST(ZeroVolLimits, VarianceSwap)
    {
        expect_limit("variance_swap",
                     [&](Real vol)
                     {
                         VarianceSwapBSInput in{kS, kR, kQ, vol, kT, 0.04, 100.0, {}};
                         return price_variance_swap_bs_analytic(in);
                     });
    }

    TEST(ZeroVolLimits, BlackAndBachelierSwaptions)
    {
        const Real F = 0.03, annuity = 4.5;
        for (const bool payer : {true, false})
            for (const Real K : {0.02, F, 0.04})
            {
                const std::string id = std::string(payer ? "payer_K" : "receiver_K") + std::to_string(K);
                const Real black0 = black_swaption(payer, F, K, kT, 0.0, annuity);
                ASSERT_TRUE(std::isfinite(black0)) << "black " << id;
                EXPECT_NEAR(black0, black_swaption(payer, F, K, kT, kTiny, annuity), 1e-12) << "black " << id;
                const Real shifted0 = black_swaption(payer, F, K, kT, 0.0, annuity, 0.01);
                ASSERT_TRUE(std::isfinite(shifted0)) << "shifted black " << id;
                EXPECT_NEAR(shifted0, black_swaption(payer, F, K, kT, kTiny, annuity, 0.01), 1e-12)
                    << "shifted black " << id;
                // A normal vol is in rate units: 1e-12 still carries 1.8e-12 of
                // time value at the money, 1e-15 does not.
                const Real bach0 = bachelier_swaption(payer, F, K, kT, 0.0, annuity);
                ASSERT_TRUE(std::isfinite(bach0)) << "bachelier " << id;
                EXPECT_NEAR(bach0, bachelier_swaption(payer, F, K, kT, 1e-15, annuity), 1e-12) << "bachelier " << id;
                EXPECT_TRUE(std::isfinite(bachelier_vega(F, K, kT, 0.0, annuity))) << "bachelier vega " << id;
            }
    }

} // namespace quantModeling
