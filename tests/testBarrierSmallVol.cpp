// Issue #589: the barrier engines at a small vol.
//
// Reiner-Rubinstein's reflected terms are (H/S)^{2 mu + 2 delta} N(z), with
// mu = (r - q - sigma^2/2) / sigma^2: below sigma ~ 0.3 % the power
// overflowed while the CDF underflowed, and the price came out NaN. The
// engine now takes their product in log space. The dated-barrier quadrature
// laid one grid over the whole drift with a step of sigma sqrt(T/m), so its
// cost grew like 1/sigma (117 s at sigma = 1e-6); it now works on each date's
// window of an implicit grid.

#include <gtest/gtest.h>

#include "quantModeling/pricers/adapters/equity_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/utils/stats.hpp"

#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <tuple>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS = 100.0, kT = 1.0, kR = 0.05, kQ = 0.02;

        BarrierBSInput input(BarrierType type, bool call, Real K, Real H, Real vol, bool continuous, Real rebate)
        {
            BarrierBSInput in{kS, K, kT, kR, kQ, vol, call, type, H};
            in.rebate = rebate;
            in.brownian_bridge = continuous;
            return in;
        }

        /// Reiner-Rubinstein as Haug (2007, section 4.17.1) writes it, the
        /// powers and the CDFs taken apart: the engine's formula before #589,
        /// exact wherever (H/S)^{2 mu} stays finite.
        Real reiner_rubinstein_power_form(BarrierType type, bool call, Real S, Real K, Real H, Real R, Real T, Real r,
                                          Real q, Real v)
        {
            const bool up = type == BarrierType::UpAndIn || type == BarrierType::UpAndOut;
            const Real b = r - q, sd = v * std::sqrt(T), disc = std::exp(-r * T), carry = std::exp((b - r) * T);
            const Real mu = (b - 0.5 * v * v) / (v * v);
            const Real phi = call ? 1.0 : -1.0, eta = up ? -1.0 : 1.0;
            const Real x1 = std::log(S / K) / sd + (1.0 + mu) * sd, x2 = std::log(S / H) / sd + (1.0 + mu) * sd;
            const Real y1 = std::log(H * H / (S * K)) / sd + (1.0 + mu) * sd,
                       y2 = std::log(H / S) / sd + (1.0 + mu) * sd;
            const Real p1 = std::pow(H / S, 2.0 * (mu + 1.0)), p0 = std::pow(H / S, 2.0 * mu);
            const auto N = [](Real x)
            { return norm_cdf(x); };
            const Real A = phi * S * carry * N(phi * x1) - phi * K * disc * N(phi * x1 - phi * sd);
            const Real B = phi * S * carry * N(phi * x2) - phi * K * disc * N(phi * x2 - phi * sd);
            const Real C = phi * S * carry * p1 * N(eta * y1) - phi * K * disc * p0 * N(eta * y1 - eta * sd);
            const Real D = phi * S * carry * p1 * N(eta * y2) - phi * K * disc * p0 * N(eta * y2 - eta * sd);
            const Real E = R * disc * (N(eta * x2 - eta * sd) - p0 * N(eta * y2 - eta * sd));
            const Real F = R * disc - E;
            const bool above = K > H;
            if (call)
                switch (type)
                {
                    case BarrierType::DownAndIn:
                        return above ? C + E : A - B + D + E;
                    case BarrierType::UpAndIn:
                        return above ? A + E : B - C + D + E;
                    case BarrierType::DownAndOut:
                        return above ? A - C + F : B - D + F;
                    case BarrierType::UpAndOut:
                        return above ? F : A - B + C - D + F;
                }
            switch (type)
            {
                case BarrierType::DownAndIn:
                    return above ? B - C + D + E : A + E;
                case BarrierType::UpAndIn:
                    return above ? A - B + D + E : C + E;
                case BarrierType::DownAndOut:
                    return above ? A - B + C - D + F : F;
                case BarrierType::UpAndOut:
                    return above ? B - D + F : A - C + F;
            }
            return NAN;
        }

        std::string tag(BarrierType type, bool call, Real K, Real H, Real vol)
        {
            return "type" + std::to_string(static_cast<int>(type)) + (call ? "_call" : "_put") + "_K" +
                   std::to_string(K) + "_H" + std::to_string(H) + "_vol" + std::to_string(vol);
        }

        struct Barrier
        {
            BarrierType type;
            Real level;
        };
    } // namespace

    // Barriers near the forward S e^{(r - q) T} = 103.05, where the reflected
    // terms carry the price, at the vols where the power form still holds.
    TEST(BarrierSmallVol, ReinerRubinsteinMatchesThePowerFormWhereThatIsFinite)
    {
        const Barrier barriers[] = {{BarrierType::DownAndOut, 99.5}, {BarrierType::DownAndIn, 99.5}, {BarrierType::DownAndOut, 97.0}, {BarrierType::DownAndIn, 97.0}, {BarrierType::UpAndOut, 104.0}, {BarrierType::UpAndIn, 104.0}, {BarrierType::UpAndOut, 108.0}, {BarrierType::UpAndIn, 108.0}};
        for (const auto &c : barriers)
            for (const bool call : {true, false})
                for (const Real K : {95.0, 100.0, 105.0})
                    for (const Real vol : {0.3, 0.1, 0.03, 0.01})
                    {
                        const Real got =
                            price_equity_barrier_bs(input(c.type, call, K, c.level, vol, true, 1.5), EngineKind::Analytic)
                                .npv;
                        const Real want =
                            reiner_rubinstein_power_form(c.type, call, kS, K, c.level, 1.5, kT, kR, kQ, vol);
                        ASSERT_TRUE(std::isfinite(want)) << tag(c.type, call, K, c.level, vol);
                        EXPECT_NEAR(got, want, 1e-12 * std::max(1.0, std::abs(want)))
                            << tag(c.type, call, K, c.level, vol);
                    }
    }

    // Where the strike and the barrier are many deviations from the
    // deterministic path, the price at a small vol is its sigma = 0 limit
    // (the vanilla's or the rebate, #545) to the last digits, on both routes:
    // continuous (Reiner-Rubinstein) and on 52 dates (the quadrature). The
    // power form gave NaN from sigma = 0.3 % here.
    TEST(BarrierSmallVol, BothRoutesReachTheZeroVolLimit)
    {
        // Path S e^{0.03 t}: never near 90 or 120, crosses 102 at t = 0.66 and
        // ends 0.0103 past it, ten deviations at sigma = 1e-3 (the power form
        // was NaN from 3e-3 already).
        const Barrier barriers[] = {{BarrierType::DownAndOut, 90.0}, {BarrierType::DownAndIn, 90.0}, {BarrierType::UpAndOut, 120.0}, {BarrierType::UpAndIn, 120.0}, {BarrierType::UpAndOut, 102.0}, {BarrierType::UpAndIn, 102.0}};
        for (const bool continuous : {true, false})
            for (const auto &c : barriers)
                for (const bool call : {true, false})
                    for (const Real K : {90.0, 110.0})
                    {
                        const Real limit =
                            price_equity_barrier_bs(input(c.type, call, K, c.level, 0.0, continuous, 1.5),
                                                    EngineKind::Analytic)
                                .npv;
                        for (const Real vol : {1e-3, 1e-4, 1e-6, 1e-8})
                        {
                            const std::string id = std::string(continuous ? "continuous_" : "dated_") +
                                                   tag(c.type, call, K, c.level, vol);
                            const PricingResult r = price_equity_barrier_bs(
                                input(c.type, call, K, c.level, vol, continuous, 1.5), EngineKind::Analytic);
                            ASSERT_TRUE(std::isfinite(r.npv)) << id;
                            EXPECT_NEAR(r.npv, limit, 1e-12 * std::max(1.0, std::abs(limit))) << id;
                            const std::pair<const char *, std::optional<Real>> greeks[] = {
                                {"delta", r.greeks.delta},
                                {"gamma", r.greeks.gamma},
                                {"vega", r.greeks.vega},
                                {"rho", r.greeks.rho},
                                {"theta", r.greeks.theta}};
                            for (const auto &[name, g] : greeks)
                            {
                                ASSERT_TRUE(g.has_value()) << id << ": " << name;
                                EXPECT_TRUE(std::isfinite(*g)) << id << ": " << name << " " << *g;
                            }
                        }
                    }
    }

    // The quadrature's cost no longer grows as the vol falls: it was 1.1 s
    // at sigma = 1e-4 and 117 s at 1e-6, it is ~0.03 s at any vol (price and
    // greeks). The bound is loose for a loaded test machine; the regression
    // it guards is three orders of magnitude.
    TEST(BarrierSmallVol, DatedQuadratureCostDoesNotGrowAsTheVolFalls)
    {
        for (const Real vol : {0.2, 1e-4, 1e-6, 1e-8})
        {
            const auto start = std::chrono::steady_clock::now();
            const PricingResult r =
                price_equity_barrier_bs(input(BarrierType::UpAndOut, true, 100.0, 120.0, vol, false, 0.0),
                                        EngineKind::Analytic);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            EXPECT_TRUE(std::isfinite(r.npv)) << vol;
            EXPECT_LT(seconds, 1.0) << "vol " << vol;
        }
    }

    // Between the vols where the power form holds and those where the price
    // is its sigma = 0 limit, the reference is the PDE: the barrier near the
    // forward, so the reflected terms carry the price. The PDE's error is the
    // larger, so the test is its convergence to the engine. Continuous: the
    // PDE is second order, so the Richardson extrapolation of 1600 and 3200
    // space steps lands on Reiner-Rubinstein. Dated: the PDE on 52 dates is
    // within 1.2e-4 at 3200 steps; its error stalls at ~7e-5 near the spot
    // (H = 99.5) however fine the space grid, a floor of the PDE's, not of
    // the quadrature, which matches the oracles of #490 to 1e-7. Below 1e-4 the
    // PDE itself breaks down (its grid follows sigma), and the zero-vol limit
    // test above is the reference.
    TEST(BarrierSmallVol, ThePdeConvergesToBothRoutesAcrossTheTransition)
    {
        const Barrier barriers[] = {{BarrierType::UpAndOut, 104.0}, {BarrierType::DownAndOut, 99.5}};
        for (const bool continuous : {true, false})
            for (const auto &c : barriers)
                for (const Real vol : {0.03, 0.01, 3e-3, 1e-3, 1e-4, 1e-5, 1e-6, 1e-8})
                {
                    const std::string id =
                        std::string(continuous ? "continuous_" : "dated_") + tag(c.type, true, 100.0, c.level, vol);
                    BarrierBSInput in = input(c.type, true, 100.0, c.level, vol, continuous, 0.0);
                    in.compute_greeks = false;
                    const Real engine = price_equity_barrier_bs(in, EngineKind::Analytic).npv;
                    auto pde = [&](int steps)
                    {
                        BarrierBSInput q = in;
                        q.pde_space_steps = steps;
                        q.pde_time_steps = steps / 2;
                        return price_equity_barrier_bs(q, EngineKind::PDEFiniteDifference).npv;
                    };
                    ASSERT_TRUE(std::isfinite(engine)) << id;
                    const Real fine = pde(3200);
                    // Below vol 1e-4 the drift-dominated cells are upwinded
                    // (#593), at first order: the continuous down-and-out then
                    // sits 3.5e-6 off after extrapolation, 8e-6 before it.
                    // Dated: the steps after each date refine with the cells
                    // since #603 (a fixed floor of 32 a date held the error
                    // at 7e-5 whatever the grid); extrapolated, 1e-12 to
                    // 8e-7 from vol 1e-4 up, 8.3e-6 on the upwinded
                    // down-and-out below (2026-12-13).
                    const Real extrapolated = (4.0 * fine - pde(1600)) / 3.0;
                    if (continuous)
                        EXPECT_NEAR(extrapolated, engine, vol >= 1e-4 ? 1e-6 : 4e-6) << id;
                    else
                        EXPECT_NEAR(extrapolated, engine, vol >= 1e-4 ? 1e-6 : 1e-5) << id;
                }
    }

    // #593: below vol ~1e-5 the central drift broke the PDE down, by up to the
    // whole price (a down-and-in put at 68 instead of 0). At the default grid
    // (100 cells) the PDE now reaches the sigma = 0 limit within 1e-4.
    TEST(BarrierSmallVol, ThePdeReachesTheZeroVolLimitAtTheDefaultGrid)
    {
        struct Case
        {
            BarrierType type;
            bool call;
            Real level;
            bool continuous;
        };
        const Case cases[] = {{BarrierType::DownAndIn, false, 99.5, true},
                              {BarrierType::DownAndOut, true, 99.5, true},
                              {BarrierType::UpAndOut, true, 104.0, true},
                              {BarrierType::DownAndIn, false, 99.5, false},
                              {BarrierType::DownAndOut, true, 99.5, false}};
        for (const Case &c : cases)
            for (const Real vol : {1e-5, 1e-6, 1e-8})
            {
                const std::string id = std::string(c.continuous ? "continuous_" : "dated_") +
                                       tag(c.type, c.call, 100.0, c.level, vol);
                BarrierBSInput in = input(c.type, c.call, 100.0, c.level, vol, c.continuous, 0.0);
                const PricingResult engine = price_equity_barrier_bs(in, EngineKind::Analytic);
                const PricingResult pde = price_equity_barrier_bs(in, EngineKind::PDEFiniteDifference);
                ASSERT_TRUE(std::isfinite(pde.npv)) << id;
                EXPECT_NEAR(pde.npv, engine.npv, 1.2e-4) << id;
                ASSERT_TRUE(pde.greeks.delta && engine.greeks.delta) << id;
                EXPECT_NEAR(*pde.greeks.delta, *engine.greeks.delta, 1e-3) << id;
            }
    }

    // The dated quadrature with the dividend yield above the rate at a vol of
    // 3e-4 (#822): the forward falls by |r - q| T / m between two dates, many
    // deviations of the path, so a down-and-out whose barrier lies near the
    // last date's forward can only die on that date. Its price is then a
    // European one, with N(d(H)) in place of N(d(K)):
    //   w (F N(d1) - K N(d2)) e^{-rT} over S_T > max(H, K) for a call (over
    //   H < S_T < K for a put), plus R e^{-rT} N(-d2(H)).
    // The dates before are missed with probability below N(-8) = 6e-16.
    TEST(BarrierSmallVol, DatedQuadratureWithTheYieldAboveTheRate)
    {
        const Real S = 100.0, T = 1.0, vol = 3e-4, R = 1.5;
        struct Rates
        {
            Real r, q;
        };
        for (const Rates &x : {Rates{0.02, 0.05}, Rates{0.0, 0.03}, Rates{0.05, 0.12}})
        {
            const Real F = S * std::exp((x.r - x.q) * T), df = std::exp(-x.r * T), sd = vol * std::sqrt(T);
            for (const int m : {2, 4, 10})
            {
                ASSERT_GT((x.q - x.r) * T / m, 2.0 * sd + 8.0 * vol * std::sqrt(T / m));
                // A barrier near the first date's forward: dead on that date or,
                // for sure, on the next one; the rebate is paid at T either way.
                for (const Real z : {-1.0, 0.0, 10.0})
                {
                    const Real H = S * std::exp((x.r - x.q) * T / m + z * vol * std::sqrt(T / m));
                    BarrierBSInput in{S, 0.9 * F, T, x.r, x.q, vol, true, BarrierType::DownAndOut, H};
                    in.rebate = R;
                    in.brownian_bridge = false;
                    in.n_steps = m;
                    EXPECT_NEAR(price_equity_barrier_bs(in, EngineKind::Analytic).npv, R * df, 1e-12)
                        << tag(in.barrier_type, true, in.strike, H, vol) << "_q" << x.q << "_m" << m;
                }
                for (const Real z : {-2.0, -0.5, 0.0, 1.0})
                    for (const Real strike_gap : {-3.0, -0.4, 0.3, 2.0})
                    {
                        const Real H = F * std::exp(z * sd), K = F * std::exp(strike_gap * sd);
                        const auto d2 = [&](Real level)
                        { return (std::log(F / level) - 0.5 * sd * sd) / sd; };
                        // e^{-rT} E[(S_T - K) 1{S_T > level}]
                        const auto above = [&](Real level)
                        { return df * (F * norm_cdf(d2(level) + sd) - K * norm_cdf(d2(level))); };
                        const Real rebate = R * df * norm_cdf(-d2(H));
                        for (const bool call : {true, false})
                        {
                            const Real out_value =
                                (call ? above(std::max(H, K)) : above(std::max(H, K)) - above(H)) + rebate;
                            const Real vanilla = call ? above(K) : above(K) - df * (F - K);
                            BarrierBSInput in{S, K, T, x.r, x.q, vol, call, BarrierType::DownAndOut, H};
                            in.rebate = R;
                            in.brownian_bridge = false;
                            in.n_steps = m;
                            const std::string id = tag(in.barrier_type, call, K, H, vol) + "_q" +
                                                   std::to_string(x.q) + "_m" + std::to_string(m);
                            const Real knock_out = price_equity_barrier_bs(in, EngineKind::Analytic).npv;
                            in.barrier_type = BarrierType::DownAndIn;
                            const Real knock_in = price_equity_barrier_bs(in, EngineKind::Analytic).npv;
                            EXPECT_NEAR(knock_out, out_value, 1e-12) << id;
                            EXPECT_NEAR(knock_in, vanilla + R * df - out_value, 1e-12) << id;
                        }
                    }
            }
        }
    }

} // namespace quantModeling
