// Issue #486: the Andersen-Lake-Offengenden engine for American options
// under Black-Scholes (src/engines/analytic/american_alo.cpp), held to the
// independent test oracle of the same paper (tests/support/american_put_alo.hpp,
// itself held to the paper's Tables 2 and 3 in testAmericanOracle.cpp), as the
// CPU tape is held for AAD: the engine does not include the oracle.
//
// Tolerances are the measured errors with a margin of 2 to 4, named as such
// at each test.
#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/american_put_alo.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::AmericanPutAlo;

        double oracle_put(double S, double K, double T, double r, double q, double v)
        {
            return AmericanPutAlo{K, r, q, v}.price(S, T);
        }

        PricingResult through_registry(EngineKind e, double S, double K, double T, double r, double q, double v,
                                       bool call)
        {
            AmericanVanillaBSInput in{};
            in.spot = S;
            in.strike = K;
            in.maturity = T;
            in.rate = r;
            in.dividend = q;
            in.vol = v;
            in.is_call = call;
            in.tree_steps = 4000;
            in.pde_space_steps = 4000;
            in.pde_time_steps = 4000;
            return default_registry().price(
                PricingRequest{InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, e, PricingInput{in}});
        }

        double european(double S, double K, double T, double r, double q, double v, bool call)
        {
            VanillaBSInput in{};
            in.spot = S;
            in.strike = K;
            in.maturity = T;
            in.rate = r;
            in.dividend = q;
            in.vol = v;
            in.is_call = call;
            return default_registry()
                .price(PricingRequest{InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                                      PricingInput{in}})
                .npv;
        }

        // ── The paper's own values ────────────────────────────────────────────

        // ALO Table 2: the 1-year premium for K = S = 100, r = q = 5 %,
        // sigma = 0.25, converged to 0.106952702747.
        TEST(AloEngine, ReproducesThePublishedPremium)
        {
            const double am = alo_american_price(false, 100, 100, 1, 0.05, 0.05, 0.25);
            const double eu = european(100, 100, 1, 0.05, 0.05, 0.25, false);
            std::printf("[ALO] Table 2 premium: %.15f (published 0.106952702747)\n", am - eu);
            EXPECT_NEAR(am - eu, 0.106952702747, 2e-12);
        }

        // ALO Table 3: 3-year puts, K = 100, r = q = 4 %, sigma = 0.2.
        TEST(AloEngine, ReproducesThePublishedPrices)
        {
            EXPECT_NEAR(alo_american_price(false, 80, 100, 3, 0.04, 0.04, 0.2), 23.22834, 5e-6);
            EXPECT_NEAR(alo_american_price(false, 100, 100, 3, 0.04, 0.04, 0.2), 12.60521, 5e-6);
            EXPECT_NEAR(alo_american_price(false, 120, 100, 3, 0.04, 0.04, 0.2), 6.482425, 5e-7);
        }

        // ── Against the oracle ────────────────────────────────────────────────

        // The 20 puts of Longstaff-Schwartz 2001, Table 1: K = 40, r = 6 %, q = 0.
        TEST(AloEngine, LongstaffSchwartzPutsMatchTheOracle)
        {
            double worst = 0.0;
            for (double S : {36.0, 38.0, 40.0, 42.0, 44.0})
                for (double v : {0.2, 0.4})
                    for (double T : {1.0, 2.0})
                    {
                        const double err =
                            alo_american_price(false, S, 40, T, 0.06, 0.0, v) - oracle_put(S, 40, T, 0.06, 0.0, v);
                        worst = std::max(worst, std::abs(err));
                        EXPECT_NEAR(err, 0.0, 1e-11) << "S " << S << " sigma " << v << " T " << T; // measured 2.7e-12
                    }
            std::printf("[ALO] Longstaff-Schwartz grid: max |engine - oracle| = %.2e\n", worst);
        }

        // ALO Table 5 (r = q), every third value of each range, the paper's
        // 0.5 price floor applied.
        TEST(AloEngine, Table5RangesMatchTheOracle)
        {
            double worst = 0.0;
            int count = 0;
            for (double rq : {0.02, 0.06, 0.10})
                for (double T : {1.0 / 12, 0.75, 3.0})
                    for (double v : {0.1, 0.3, 0.6})
                        for (double S : {25.0, 90.0, 120.0, 200.0})
                        {
                            const double ref = oracle_put(S, 100, T, rq, rq, v);
                            if (ref < 0.5)
                                continue;
                            ++count;
                            const double err = alo_american_price(false, S, 100, T, rq, rq, v) - ref;
                            worst = std::max(worst, std::abs(err));
                            EXPECT_NEAR(err, 0.0, 2e-10) << "r = q " << rq << " T " << T << " sigma " << v << " S " << S;
                        }
            std::printf("[ALO] Table 5 subset (%d puts): max |engine - oracle| = %.2e\n", count, worst);
        }

        // ALO Table 8 (r != q, q = 0 and q > r included).
        TEST(AloEngine, Table8RangesMatchTheOracle)
        {
            double worst = 0.0;
            int count = 0;
            for (double r : {0.02, 0.10})
                for (double q : {0.0, 0.04, 0.12})
                    for (double T : {0.25, 1.0})
                        for (double v : {0.1, 0.3, 0.6})
                            for (double S : {80.0, 100.0, 120.0})
                            {
                                const double ref = oracle_put(S, 100, T, r, q, v);
                                if (ref < 0.5)
                                    continue;
                                ++count;
                                const double err = alo_american_price(false, S, 100, T, r, q, v) - ref;
                                worst = std::max(worst, std::abs(err));
                                EXPECT_NEAR(err, 0.0, 1e-10) << "r " << r << " q " << q << " T " << T << " sigma " << v
                                                             << " S " << S;
                            }
            std::printf("[ALO] Table 8 subset (%d puts): max |engine - oracle| = %.2e\n", count, worst);
        }

        // Calls, through McDonald-Schroder inside the engine; the oracle prices
        // the symmetric put P(K, S; q, r) on its own.
        TEST(AloEngine, CallsMatchTheOracle)
        {
            double worst = 0.0;
            for (auto [r, q] : {std::pair{0.03, 0.06}, std::pair{0.08, 0.04}, std::pair{0.05, 0.05}})
                for (double S : {80.0, 100.0, 120.0})
                    for (double v : {0.15, 0.4})
                    {
                        const double ref = oracle_put(100, S, 1.0, q, r, v);
                        const double err = alo_american_price(true, S, 100, 1.0, r, q, v) - ref;
                        worst = std::max(worst, std::abs(err));
                        EXPECT_NEAR(err, 0.0, 2e-11) << "r " << r << " q " << q << " S " << S << " sigma " << v;
                    }
            std::printf("[ALO] calls: max |engine - oracle| = %.2e\n", worst);
        }

        // ── Properties ────────────────────────────────────────────────────────

        // McDonald-Schroder with the greeks: C(S, K; r, q) = P(K, S; q, r), and
        // the call's delta and gamma (from the put's by homogeneity) are the
        // spot derivatives of the call price.
        TEST(AloEngine, CallGreeksFromTheSymmetry)
        {
            const double S = 105, K = 100, T = 0.8, r = 0.03, q = 0.07, v = 0.25;
            const AloResult c = alo_american(true, S, K, T, r, q, v);
            EXPECT_EQ(c.price, alo_american_price(false, K, S, T, q, r, v));
            const auto p = [&](double x)
            { return alo_american_price(true, x, K, T, r, q, v); };
            const double h = 1e-2;
            const double d4 = (-p(S + 2 * h) + 8 * p(S + h) - 8 * p(S - h) + p(S - 2 * h)) / (12 * h);
            EXPECT_NEAR(c.delta, d4, 1e-11);
            EXPECT_NEAR(c.gamma, (p(S + h) - 2 * c.price + p(S - h)) / (h * h), 2e-9);
            EXPECT_GT(c.price, std::max(S - K, european(S, K, T, r, q, v, true)));
        }

        // Puts: delta and gamma from eq. (55) against spot bumps (the boundary
        // does not depend on S, so the bumped prices share it), theta from the
        // PDE against a maturity bump (boundary re-solved).
        TEST(AloEngine, PutGreeksMatchBumps)
        {
            for (auto [S, T, r, q, v] : {std::tuple{90.0, 1.0, 0.05, 0.02, 0.3}, std::tuple{110.0, 0.5, 0.04, 0.0, 0.2},
                                         std::tuple{100.0, 2.0, 0.03, 0.06, 0.4}})
            {
                const AloResult a = alo_american(false, S, 100, T, r, q, v);
                ASSERT_FALSE(a.exercised);
                // Delta against the fourth-order stencil (h = 1e-2: truncation
                // 1e-14), gamma against the second-order one (h = 1e-2).
                const auto p = [&](double x)
                { return alo_american_price(false, x, 100, T, r, q, v); };
                const double h = 1e-2;
                const double d4 = (-p(S + 2 * h) + 8 * p(S + h) - 8 * p(S - h) + p(S - 2 * h)) / (12 * h);
                EXPECT_NEAR(a.delta, d4, 1e-11) << S;                                           // measured 4e-13
                EXPECT_NEAR(a.gamma, (p(S + h) - 2 * a.price + p(S - h)) / (h * h), 2e-9) << S; // measured 3e-10
                const double hT = 1e-4;
                const double theta =
                    -(alo_american_price(false, S, 100, T + hT, r, q, v) - alo_american_price(false, S, 100, T - hT, r, q, v)) /
                    (2 * hT);
                EXPECT_NEAR(a.theta, theta, 3e-8) << S; // measured 6.6e-9 (bump noise, ~1e-12 / 1e-4)
            }
        }

        // In the exercise region: intrinsic value, delta -1, no gamma or theta.
        TEST(AloEngine, DeepInTheMoneyPutIsExercised)
        {
            const AloResult a = alo_american(false, 60, 100, 1.0, 0.06, 0.0, 0.2);
            EXPECT_TRUE(a.exercised);
            EXPECT_GT(a.boundary, 60.0);
            EXPECT_DOUBLE_EQ(a.price, 40.0);
            EXPECT_DOUBLE_EQ(a.delta, -1.0);
            EXPECT_DOUBLE_EQ(a.gamma, 0.0);
            EXPECT_DOUBLE_EQ(a.theta, 0.0);
        }

        // No-arbitrage shape: American >= max(European, intrinsic); the put
        // falls and is convex in S, rises with T and sigma.
        TEST(AloEngine, NoArbitrageShape)
        {
            const double K = 100, r = 0.05, q = 0.02;
            for (double v : {0.15, 0.35})
            {
                double previous_T = 0.0;
                for (double T : {0.25, 0.5, 1.0, 2.0})
                {
                    const double p100 = alo_american_price(false, 100, K, T, r, q, v);
                    EXPECT_GT(p100, previous_T) << "T " << T;
                    previous_T = p100;
                    EXPECT_GT(alo_american_price(false, 100, K, T, r, q, v + 0.05), p100);
                    std::vector<double> prices;
                    for (double S = 70; S <= 140; S += 5)
                    {
                        const double p = alo_american_price(false, S, K, T, r, q, v);
                        EXPECT_GE(p, std::max(K - S, european(S, K, T, r, q, v, false)) - 1e-12) << S;
                        prices.push_back(p);
                    }
                    for (std::size_t i = 1; i < prices.size(); ++i)
                        EXPECT_LE(prices[i], prices[i - 1]);
                    for (std::size_t i = 1; i + 1 < prices.size(); ++i)
                        EXPECT_GE(prices[i - 1] - 2 * prices[i] + prices[i + 1], -1e-10);
                }
            }
        }

        // Without early exercise the European price: a call with q <= 0 (and
        // r >= q), a put with r <= 0 (and q >= r).
        TEST(AloEngine, NoEarlyExerciseGivesTheEuropeanPrice)
        {
            const AloResult call = alo_american(true, 100, 95, 1.0, 0.05, 0.0, 0.3);
            EXPECT_FALSE(call.early_exercise);
            EXPECT_NEAR(call.price, european(100, 95, 1.0, 0.05, 0.0, 0.3, true), 1e-12);
            const AloResult put = alo_american(false, 100, 105, 1.0, -0.01, 0.01, 0.3);
            EXPECT_FALSE(put.early_exercise);
            EXPECT_NEAR(put.price, european(100, 105, 1.0, -0.01, 0.01, 0.3, false), 1e-12);
        }

        // The double-boundary regime of negative rates is refused, not priced wrong.
        TEST(AloEngine, DoubleBoundaryRegimeIsRefused)
        {
            EXPECT_THROW(alo_american(false, 100, 100, 1.0, -0.01, -0.02, 0.2), InvalidInput);
            EXPECT_THROW(alo_american(true, 100, 100, 1.0, -0.02, -0.01, 0.2), InvalidInput);
            EXPECT_THROW(alo_american(false, 100, 100, 0.0, 0.05, 0.0, 0.2), InvalidInput);
        }

        // Drift-dominated (r - q = 40 sigma^2): system A cycles and the engine
        // falls back on system B (Section 6.2). Checked against the oracle, which
        // solves this case since #610 (0.4544287739; it returned 0.5641 before),
        // and against the PDE engine at 4000 x 4000, whose error there is about
        // 1e-6 (0.4544461 at 1000, 0.4544298 at 4000).
        TEST(AloEngine, DriftDominatedFallsBackOnSystemB)
        {
            const AloResult a = alo_american(false, 100, 100, 1.0, 0.10, 0.0, 0.05);
            EXPECT_EQ(a.system, AloSystem::B);
            const double alo = oracle_put(100, 100, 1.0, 0.10, 0.0, 0.05);
            const double pde = through_registry(EngineKind::PDEFiniteDifference, 100, 100, 1.0, 0.10, 0.0, 0.05, false).npv;
            std::printf("[ALO] drift-dominated put: %.10f, oracle %.10f, PDE 4000 x 4000 %.10f\n", a.price, alo, pde);
            EXPECT_NEAR(a.price, alo, 2e-9); // measured 6e-10
            EXPECT_NEAR(a.price, pde, 3e-6); // measured 1.0e-6
        }

        // Issue 612: at sigma <= 3e-4 system A's fixed point reached 0 / 0 and
        // the NaN boundary passed for converged (std::max drops a NaN), so the
        // engine returned npv = nan with no exception. Away from the boundary
        // the limit sigma -> 0 is max(intrinsic, European), exact to 1e-10
        // here (the premium is exponentially small in the distance to it, in
        // standard deviations); at the money it is a premium of order sigma^2
        // (measured 4.9e-10, 4.8e-8, 4.8e-6 at sigma = 1e-6, 1e-5, 1e-4).
        TEST(AloEngine, VeryLowVolatilityGivesTheZeroVolLimitOrRefuses)
        {
            struct Case
            {
                bool call;
                double S, K, r, q;
            };
            const Case cases[] = {
                {false, 50, 52, 0.04, 0.02}, // exercised: intrinsic
                {true, 50, 48, 0.02, 0.04},  // the call by the symmetry
                {false, 50, 52, 0.02, 0.04}, // q > r: waiting is worth more, European
                {true, 50, 48, 0.04, 0.02},
                {false, 55, 52, 0.04, 0.02}, // out of the money
                {true, 45, 48, 0.02, 0.04},
            };
            const double T = 0.4;
            for (const double sigma : {1e-6, 1e-5, 1e-4, 3e-4, 1e-3})
                for (const Case &c : cases)
                {
                    const double limit = std::max(c.call ? c.S - c.K : c.K - c.S,
                                                  european(c.S, c.K, T, c.r, c.q, sigma, c.call));
                    const AloResult a = alo_american(c.call, c.S, c.K, T, c.r, c.q, sigma);
                    EXPECT_NEAR(a.price, limit, 1e-10) << "sigma " << sigma << " S " << c.S << " call " << c.call;
                    // A forced system: the same price, or InvalidInput, never a NaN.
                    for (const AloSystem system : {AloSystem::A, AloSystem::B})
                    {
                        AloSettings st;
                        st.system = system;
                        try
                        {
                            EXPECT_NEAR(alo_american(c.call, c.S, c.K, T, c.r, c.q, sigma, st).price, limit, 1e-10)
                                << "forced system " << static_cast<int>(system) << " sigma " << sigma;
                        }
                        catch (const InvalidInput &)
                        {
                        }
                    }
                }
            // At the money the premium over the limit (0) falls as sigma^2.
            for (const double sigma : {1e-6, 1e-5, 1e-4})
            {
                const double premium = alo_american(false, 52, 52, T, 0.04, 0.02, sigma).price;
                ASSERT_TRUE(std::isfinite(premium));
                EXPECT_NEAR(premium / (sigma * sigma), 480.0, 40.0) << "sigma " << sigma; // measured 486, 475, 478
            }
        }

        // ── Wiring and speed ──────────────────────────────────────────────────

        TEST(AloEngine, RegistryRoutesAnalyticAmericanToAlo)
        {
            const PricingResult res = through_registry(EngineKind::Analytic, 95, 100, 1.0, 0.05, 0.01, 0.25, false);
            const AloResult a = alo_american(false, 95, 100, 1.0, 0.05, 0.01, 0.25);
            EXPECT_DOUBLE_EQ(res.npv, a.price);
            ASSERT_TRUE(res.greeks.delta && res.greeks.gamma && res.greeks.theta && res.greeks.vega &&
                        res.greeks.rho);
            EXPECT_DOUBLE_EQ(*res.greeks.delta, a.delta);
            EXPECT_DOUBLE_EQ(*res.greeks.gamma, a.gamma);
            EXPECT_DOUBLE_EQ(*res.greeks.theta, a.theta);
            EXPECT_NE(res.diagnostics.find("Andersen-Lake-Offengenden"), std::string::npos) << res.diagnostics;

            // Vega and rho are central bumps of the price (1e-4); held here to
            // the Richardson extrapolation of bumps of 1e-3 and 5e-4, and to
            // the CRR tree's (4000 steps, greeks by bumps) to 1e-2.
            const auto bump = [](auto &&price, double h)
            { return (price(h) - price(-h)) / (2 * h); };
            const auto vol = [](double h)
            { return alo_american_price(false, 95, 100, 1.0, 0.05, 0.01, 0.25 + h); };
            const auto rate = [](double h)
            { return alo_american_price(false, 95, 100, 1.0, 0.05 + h, 0.01, 0.25); };
            const double vega = (4 * bump(vol, 5e-4) - bump(vol, 1e-3)) / 3;
            const double rho = (4 * bump(rate, 5e-4) - bump(rate, 1e-3)) / 3;
            EXPECT_NEAR(*res.greeks.vega, vega, 1e-6); // measured 2.6e-7
            EXPECT_NEAR(*res.greeks.rho, rho, 2e-5);   // measured 5.3e-6 (the engine's own bump truncation)
            const PricingResult tree = through_registry(EngineKind::BinomialTree, 95, 100, 1.0, 0.05, 0.01, 0.25, false);
            EXPECT_NEAR(*res.greeks.vega, *tree.greeks.vega, 1e-2);
            EXPECT_NEAR(*res.greeks.rho, *tree.greeks.rho, 1e-2);
            EXPECT_NEAR(res.npv, tree.npv, 1e-4);

            // A European vanilla under Analytic is still Black-Scholes.
            EXPECT_THROW(
                {
                    PricingContext ctx;
                    ctx.model = std::make_shared<BlackScholesModel>(100.0, 0.05, 0.0, 0.2);
                    BSAmericanAloEngine engine(ctx);
                    VanillaOption opt(std::make_shared<PlainVanillaPayoff>(OptionType::Put, 100.0),
                                      std::make_shared<EuropeanExercise>(1.0), 1.0);
                    opt.accept(engine);
                },
                UnsupportedInstrument);
        }

        // The fast setting: about 1e-6, under 1 ms per price (the fastest of
        // five batches of the 20 Longstaff-Schwartz puts, so that a loaded
        // machine does not fail it).
        TEST(AloEngine, FastSettingIsUnderOneMillisecond)
        {
            const AloSettings fast = AloSettings::fast();
            double worst = 0.0;
            for (double S : {36.0, 40.0, 44.0})
                for (double v : {0.2, 0.4})
                {
                    const double err =
                        alo_american_price(false, S, 40, 2.0, 0.06, 0.0, v, fast) - oracle_put(S, 40, 2.0, 0.06, 0.0, v);
                    worst = std::max(worst, std::abs(err));
                }
            EXPECT_LT(worst, 3e-8); // measured 9.3e-9 here, 6.1e-7 at worst on 1,800 puts of Table 8
            double best = 1e9, best_high = 1e9;
            for (int batch = 0; batch < 5; ++batch)
            {
                for (int setting = 0; setting < 2; ++setting)
                {
                    const AloSettings st = setting == 0 ? fast : AloSettings::high_precision();
                    const auto t0 = std::chrono::steady_clock::now();
                    double sink = 0.0;
                    int count = 0;
                    for (double S : {36.0, 38.0, 40.0, 42.0, 44.0})
                        for (double v : {0.2, 0.4})
                            for (double T : {1.0, 2.0})
                            {
                                sink += alo_american_price(false, S, 40, T, 0.06, 0.0, v, st);
                                ++count;
                            }
                    const double per =
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / count;
                    EXPECT_GT(sink, 0.0);
                    (setting == 0 ? best : best_high) = std::min(setting == 0 ? best : best_high, per);
                }
            }
            std::printf("[ALO] per price: fast %.3f ms (max error %.1e), high precision %.3f ms\n", 1e3 * best, worst,
                        1e3 * best_high);
#ifndef __SANITIZE_ADDRESS__ // the asan preset slows every access: the bound is a release build's
            EXPECT_LT(best, 1e-3);
#endif
        }

        // Issue 1072: three places where a planted mistake passed every test.

        TEST(AloEngine, GaussLegendreGivesTheTanhSinhPrice)
        {
            // The other quadrature of AloSettings: nothing else runs it. The
            // fixed point is the same, only the rule on [-1, 1] changes.
            AloSettings gl = AloSettings::high_precision();
            gl.quadrature = AloQuadrature::GaussLegendre;
            double worst = 0.0;
            for (const bool call : {false, true})
                for (auto [r, q] : {std::pair{0.05, 0.02}, std::pair{0.03, 0.06}, std::pair{0.05, 0.05}})
                    for (const double S : {90.0, 100.0, 115.0})
                    {
                        const double err =
                            alo_american_price(call, S, 100, 1.0, r, q, 0.2, gl) - alo_american_price(call, S, 100, 1.0, r, q, 0.2);
                        worst = std::max(worst, std::abs(err));
                        EXPECT_NEAR(err, 0.0, 2e-6) << "call " << call << " r " << r << " q " << q << " S " << S;
                    }
            std::printf("[ALO] Gauss-Legendre against tanh-sinh: max difference %.2e\n", worst);
        }

        TEST(AloEngine, NegativeYieldPutsAndNegativeRateCallsMatchTheTree)
        {
            // q < 0 < r for the put, r < 0 < q for the call: one boundary, and
            // the premium's yield term adds to the price instead of reducing
            // it. The references are the BBSR tree and the symmetry.
            double worst = 0.0;
            for (const double S : {90.0, 100.0, 115.0})
                for (const double carry : {-0.005, -0.02, -0.04})
                {
                    const double put = alo_american_price(false, S, 100, 1.0, 0.05, carry, 0.2);
                    const double tree = through_registry(EngineKind::BinomialTree, S, 100, 1.0, 0.05, carry, 0.2, false).npv;
                    worst = std::max(worst, std::abs(put - tree));
                    EXPECT_NEAR(put, tree, 1e-4) << "put S " << S << " q " << carry;
                    const double call = alo_american_price(true, S, 100, 1.0, carry, 0.05, 0.2);
                    const double call_tree =
                        through_registry(EngineKind::BinomialTree, S, 100, 1.0, carry, 0.05, 0.2, true).npv;
                    worst = std::max(worst, std::abs(call - call_tree));
                    EXPECT_NEAR(call, call_tree, 1e-4) << "call S " << S << " r " << carry;
                }
            std::printf("[ALO] negative carry: max |engine - tree| = %.2e\n", worst);
        }

        TEST(AloEngine, RhoAtZeroAndNegativeRates)
        {
            // The engine's rho against a wider difference of its own prices,
            // themselves held to the tree above: at r <= 0 it is not zero.
            for (const double r : {-0.02, -0.005, 0.0, 5e-5, 0.02})
            {
                const double h = 1e-3;
                const double fd = (alo_american_price(true, 100, 100, 1.0, r + h, 0.03, 0.2) -
                                   alo_american_price(true, 100, 100, 1.0, r - h, 0.03, 0.2)) /
                                  (2.0 * h);
                const PricingResult res = through_registry(EngineKind::Analytic, 100, 100, 1.0, r, 0.03, 0.2, true);
                EXPECT_GT(fd, 10.0) << "r " << r;
                EXPECT_NEAR(*res.greeks.rho, fd, 1e-3 * fd) << "r " << r;
            }
        }
    } // namespace
} // namespace quantModeling
