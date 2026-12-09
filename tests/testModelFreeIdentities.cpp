// WP 34 lot 1: model-free identities on every engine that prices a European
// vanilla, a digital or a barrier under Black-Scholes. No printed number: each
// test compares outputs of our own code that a paper proves related, so it
// holds on engines with no closed form of their own. Sources (kbase doc_key,
// listed in tests/literature/sources.yaml):
//
// - merton-1973-theory-rational-option-pricing: Theorem 1 (C >= max(0, S - K P(T))),
//   Theorem 4 (C convex in the strike), Theorem 9 (C homogeneous of degree one in
//   (S, K) when returns do not depend on the price level, as in Black-Scholes), and
//   the European put-call parity, eq. (15).
// - reiss-wystup-2001-computing-option-price-sensitivities: Exhibit 3, eq. (100):
//   v = x Delta + k Delta^k and x^2 Gamma = k^2 Gamma^k.
// - breeden-litzenberger-1978-prices-state-contingent-claims: eq. (1)-(2): the price
//   of the claim paying 1 at S_T = K is d^2C/dK^2, so the cash-or-nothing digital is
//   -dC/dK and e^{rT} d^2C/dK^2 is a density of mass one and mean the forward.
// - merton-1973-theory-rational-option-pricing, eq. (44): the Black-Scholes
//   equation with a payout, sigma^2 S^2 W_11 / 2 + (r S - D) W_1 - W_2 - r W = 0;
//   with a dividend yield D = q S and theta = -W_2 it reads
//   theta + (r - q) S Delta + sigma^2 S^2 Gamma / 2 - r V = 0, which any claim priced
//   in this model satisfies away from its payoff dates and barriers.
// - Implied-vol round trip, as Jaeckel, "Let's be rational", Wilmott 2015(75)
//   (not in the kbase): sigma -> price -> sigma over a wide grid of moneyness and
//   sigma sqrt(T). Our inverters promise a price residual, not Jaeckel's 1e-15 in
//   sigma: black76_implied_vol stops at |price error| < 1e-10 DF F and
//   bachelier_implied_vol at a relative step of 1e-14, and either returns NaN
//   rather than a wrong number. The test holds them to that contract.
//
// Tolerances: the analytic engine and the CRR tree satisfy parity, strike
// convexity and homogeneity to rounding (the tree is linear in the payoff, its
// discounted spot an exact martingale, and it is scale-free in S and K). The
// trinomial tree matches the mean and variance of the log-price on a step (Boyle
// in Hull-White's log form), not E[S(t+dt)] = S e^{(r-q)dt}, so its spot is a
// martingale only to O(dt): it is held, as the PDE, to its own discretisation
// error, measured against the closed form in the same test. Monte Carlo prices
// every strike on the same paths, so convexity and homogeneity hold to rounding,
// and parity to the noise of the discounted forward. Strike and spot derivatives
// of closed forms are central differences with one Richardson step, O(h^4).

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        struct Market
        {
            Real S, K, T, r, q, vol;
        };

        // Moneyness, carry, vol and maturity both ways: a fixture where every
        // identity is easy (r = q = 0, at the money) proves little.
        const std::vector<Market> kMarkets{
            {100.0, 100.0, 1.0, 0.05, 0.02, 0.20},
            {100.0, 80.0, 0.5, 0.03, 0.00, 0.35},
            {100.0, 125.0, 2.0, 0.01, 0.04, 0.15},
            {42.0, 40.0, 0.25, 0.08, 0.03, 0.60},
            {100.0, 100.0, 3.0, -0.005, 0.01, 0.25},
        };

        struct EngineCase
        {
            const char *name;
            EngineKind engine;
        };

        const std::vector<EngineCase> kVanillaEngines{
            {"Analytic", EngineKind::Analytic},
            {"Binomial", EngineKind::BinomialTree},
            {"Trinomial", EngineKind::TrinomialTree},
            {"PDE", EngineKind::PDEFiniteDifference},
            {"MonteCarlo", EngineKind::MonteCarlo},
        };

        PricingResult vanilla(EngineKind engine, const Market &m, bool call, Real S, Real K)
        {
            VanillaBSInput in{S, K, m.T, m.r, m.q, m.vol, call};
            in.tree_steps = 400;
            in.pde_space_steps = 400;
            in.pde_time_steps = 400;
            in.n_paths = 100000;
            in.seed = 7;
            return default_registry().price(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        Real analytic(const Market &m, bool call, Real S, Real K)
        {
            return vanilla(EngineKind::Analytic, m, call, S, K).npv;
        }

        // An engine's discretisation error on the two legs, measured against the
        // closed form: what the PDE and the trinomial tree are allowed on an identity
        // between them. Zero for the engines exact to rounding.
        Real discretisation_error(EngineKind e, const Market &m)
        {
            if (e != EngineKind::PDEFiniteDifference && e != EngineKind::TrinomialTree)
                return 0.0;
            const Real ec = std::abs(vanilla(e, m, true, m.S, m.K).npv - analytic(m, true, m.S, m.K));
            const Real ep = std::abs(vanilla(e, m, false, m.S, m.K).npv - analytic(m, false, m.S, m.K));
            return ec + ep;
        }

        // Central differences with one Richardson step: error O(h^4).
        template <class F>
        Real first_derivative(F f, Real x, Real h)
        {
            const auto d = [&](Real step)
            { return (f(x + step) - f(x - step)) / (2.0 * step); };
            return (4.0 * d(0.5 * h) - d(h)) / 3.0;
        }

        template <class F>
        Real second_derivative(F f, Real x, Real h)
        {
            const Real fx = f(x);
            const auto d = [&](Real step)
            { return (f(x + step) - 2.0 * fx + f(x - step)) / (step * step); };
            return (4.0 * d(0.5 * h) - d(h)) / 3.0;
        }

        class VanillaIdentities : public ::testing::TestWithParam<EngineCase>
        {
        };

        // Merton 1973, Theorem 1 and its put analogue: the price sits between the
        // discounted forward intrinsic value and the discounted underlying (strike).
        TEST_P(VanillaIdentities, MertonBounds)
        {
            const EngineKind e = GetParam().engine;
            for (const Market &m : kMarkets)
            {
                const Real fwd_s = m.S * std::exp(-m.q * m.T);
                const Real pv_k = m.K * std::exp(-m.r * m.T);
                const PricingResult c = vanilla(e, m, true, m.S, m.K);
                const PricingResult p = vanilla(e, m, false, m.S, m.K);
                const Real slack = 1e-10 * m.S + 4.0 * (c.mc_std_error + p.mc_std_error);
                EXPECT_GE(c.npv, std::max(0.0, fwd_s - pv_k) - slack) << GetParam().name;
                EXPECT_LE(c.npv, fwd_s + slack) << GetParam().name;
                EXPECT_GE(p.npv, std::max(0.0, pv_k - fwd_s) - slack) << GetParam().name;
                EXPECT_LE(p.npv, pv_k + slack) << GetParam().name;
            }
        }

        // C - P = S e^{-qT} - K e^{-rT}.
        TEST_P(VanillaIdentities, PutCallParity)
        {
            const EngineKind e = GetParam().engine;
            for (const Market &m : kMarkets)
            {
                const PricingResult c = vanilla(e, m, true, m.S, m.K);
                const PricingResult p = vanilla(e, m, false, m.S, m.K);
                const Real want = m.S * std::exp(-m.q * m.T) - m.K * std::exp(-m.r * m.T);
                Real tol = 1e-10 * m.S;
                if (e == EngineKind::MonteCarlo)
                    tol += 4.0 * (c.mc_std_error + p.mc_std_error);
                tol += discretisation_error(e, m);
                EXPECT_NEAR(c.npv - p.npv, want, tol)
                    << GetParam().name << " S=" << m.S << " K=" << m.K << " T=" << m.T;
            }
        }

        // Merton 1973, Theorem 4 (convex in the strike) and the monotonicity that
        // precedes it: on a strike grid, calls fall, puts rise, both convex.
        TEST_P(VanillaIdentities, StrikeMonotoneAndConvex)
        {
            const EngineKind e = GetParam().engine;
            const Market &m = kMarkets.front();
            std::vector<Real> c, p;
            for (Real K = 70.0; K <= 130.0 + 1e-9; K += 5.0)
            {
                c.push_back(vanilla(e, m, true, m.S, K).npv);
                p.push_back(vanilla(e, m, false, m.S, K).npv);
            }
            // The PDE grid moves with the strike, so it is held to its own error.
            const Real tol = e == EngineKind::PDEFiniteDifference ? 2.0 * discretisation_error(e, m) : 1e-10 * m.S;
            for (std::size_t i = 1; i < c.size(); ++i)
            {
                EXPECT_LE(c[i], c[i - 1] + tol) << GetParam().name << " call not decreasing at " << i;
                EXPECT_GE(p[i], p[i - 1] - tol) << GetParam().name << " put not increasing at " << i;
            }
            for (std::size_t i = 1; i + 1 < c.size(); ++i)
            {
                EXPECT_GE(c[i - 1] - 2.0 * c[i] + c[i + 1], -tol) << GetParam().name << " call butterfly " << i;
                EXPECT_GE(p[i - 1] - 2.0 * p[i] + p[i + 1], -tol) << GetParam().name << " put butterfly " << i;
            }
        }

        // Merton 1973, Theorem 9: V(lambda S, lambda K) = lambda V(S, K).
        TEST_P(VanillaIdentities, HomogeneousOfDegreeOne)
        {
            const EngineKind e = GetParam().engine;
            for (const Market &m : kMarkets)
                for (const Real lambda : {0.01, 3.0, 250.0})
                    for (const bool call : {true, false})
                    {
                        const Real v = vanilla(e, m, call, m.S, m.K).npv;
                        const Real scaled = vanilla(e, m, call, lambda * m.S, lambda * m.K).npv;
                        Real tol = 1e-11 * lambda * m.S;
                        if (e == EngineKind::PDEFiniteDifference)
                            tol += lambda * discretisation_error(e, m);
                        EXPECT_NEAR(scaled, lambda * v, tol)
                            << GetParam().name << " lambda=" << lambda << " call=" << call;
                    }
        }

        std::string engine_name(const ::testing::TestParamInfo<EngineCase> &p)
        {
            return p.param.name;
        }

        INSTANTIATE_TEST_SUITE_P(Engines, VanillaIdentities, ::testing::ValuesIn(kVanillaEngines), engine_name);

        // Reiss-Wystup 2001, Exhibit 3, eq. (100), on the closed form's own Greeks:
        // v = S Delta + K dv/dK and S^2 Gamma = K^2 d2v/dK2 (strike derivatives by
        // central differences with a Richardson step, error O(h^4)).
        TEST(ReissWystupHomogeneity, AnalyticGreeksMatchStrikeDerivatives)
        {
            for (const Market &m : kMarkets)
                for (const bool call : {true, false})
                {
                    const PricingResult res = vanilla(EngineKind::Analytic, m, call, m.S, m.K);
                    ASSERT_TRUE(res.greeks.delta && res.greeks.gamma);
                    const auto v = [&](Real K)
                    { return analytic(m, call, m.S, K); };
                    const Real h = 2e-3 * m.K;
                    const Real dvdk = first_derivative(v, m.K, h);
                    const Real d2vdk2 = second_derivative(v, m.K, h);
                    EXPECT_NEAR(m.S * *res.greeks.delta + m.K * dvdk, res.npv, 1e-9 * m.S);
                    EXPECT_NEAR(m.S * m.S * *res.greeks.gamma, m.K * m.K * d2vdk2, 1e-6 * m.S);
                }
        }

        PricingResult digital(const Market &m, bool call, EngineKind engine = EngineKind::Analytic)
        {
            DigitalBSInput in{m.S, m.K, m.T, m.r, m.q, m.vol, call};
            in.payoff_type = DigitalPayoffType::CashOrNothing;
            in.cash_amount = 1.0;
            return default_registry().price(
                {InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        // Breeden-Litzenberger 1978, eq. (1): a call spread of width dK divided by
        // dK pays 1 above K in the limit, so the cash-or-nothing call is -dC/dK
        // and the put is dP/dK.
        TEST(BreedenLitzenberger, DigitalIsMinusStrikeDerivativeOfTheCall)
        {
            for (const Market &m : kMarkets)
            {
                const Real h = 2e-3 * m.K;
                const Real dcdk = first_derivative([&](Real K)
                                                   { return analytic(m, true, m.S, K); }, m.K, h);
                const Real dpdk = first_derivative([&](Real K)
                                                   { return analytic(m, false, m.S, K); }, m.K, h);
                EXPECT_NEAR(digital(m, true).npv, -dcdk, 1e-9);
                EXPECT_NEAR(digital(m, false).npv, dpdk, 1e-9);
                // The PDE digital, against the PDE call spread: the same identity on
                // the engine with no closed form behind it.
                const Real pde_dcdk = (vanilla(EngineKind::PDEFiniteDifference, m, true, m.S, m.K + h).npv -
                                       vanilla(EngineKind::PDEFiniteDifference, m, true, m.S, m.K - h).npv) /
                                      (2.0 * h);
                EXPECT_NEAR(digital(m, true, EngineKind::PDEFiniteDifference).npv, -pde_dcdk, 5e-3)
                    << "S=" << m.S << " K=" << m.K;
            }
        }

        // Breeden-Litzenberger 1978, eq. (2): e^{rT} d2C/dK2 is the risk-neutral
        // density of S_T: mass one and mean the forward S e^{(r-q)T}.
        TEST(BreedenLitzenberger, StrikeConvexityIsADensityWithTheForwardAsMean)
        {
            for (const Market &m : kMarkets)
            {
                const Real fwd = m.S * std::exp((m.r - m.q) * m.T);
                const Real sd = m.vol * std::sqrt(m.T);
                const Real lo = fwd * std::exp(-10.0 * sd), hi = fwd * std::exp(10.0 * sd);
                const int n = 20000;
                const Real dk = (hi - lo) / n;
                Real mass = 0.0, mean = 0.0;
                for (int i = 1; i < n; ++i)
                {
                    const Real K = lo + i * dk;
                    const Real density = std::exp(m.r * m.T) *
                                         (analytic(m, true, m.S, K - dk) - 2.0 * analytic(m, true, m.S, K) +
                                          analytic(m, true, m.S, K + dk)) /
                                         (dk * dk);
                    EXPECT_GE(density, -1e-8) << "K=" << K;
                    mass += density * dk;
                    mean += K * density * dk;
                }
                EXPECT_NEAR(mass, 1.0, 1e-6) << "S=" << m.S << " T=" << m.T;
                EXPECT_NEAR(mean / fwd, 1.0, 1e-6) << "S=" << m.S << " T=" << m.T;
            }
        }

        // The Black-Scholes equation (Merton 1973, eq. (44)): theta + (r - q) S Delta
        // + sigma^2 S^2 Gamma / 2 - r V = 0. On the vanilla with the engine's own
        // Greeks (theta = dV/dt, per year), it checks them together: a wrong carry
        // term in theta, common to the closed form and a bump, shows up here.
        TEST(BlackScholesEquation, VanillaGreeksSatisfyThePde)
        {
            for (const Market &m : kMarkets)
                for (const bool call : {true, false})
                {
                    const PricingResult res = vanilla(EngineKind::Analytic, m, call, m.S, m.K);
                    ASSERT_TRUE(res.greeks.delta && res.greeks.gamma && res.greeks.theta && res.greeks.vega);
                    const Real residual = *res.greeks.theta + (m.r - m.q) * m.S * *res.greeks.delta +
                                          0.5 * m.vol * m.vol * m.S * m.S * *res.greeks.gamma - m.r * res.npv;
                    EXPECT_NEAR(residual, 0.0, 1e-10 * m.S) << "call=" << call << " T=" << m.T;
                    // vega = sigma T S^2 Gamma for a European claim (Reiss-Wystup, Exhibit 3).
                    EXPECT_NEAR(*res.greeks.vega, m.vol * m.T * m.S * m.S * *res.greeks.gamma, 1e-10 * m.S);
                }
        }

        // The same equation on closed forms that return no Greeks (digital, barrier),
        // with Delta, Gamma and theta = -dV/dT by central differences (Richardson, O(h^4)).
        template <class Price>
        Real bs_residual(const Market &m, Price price)
        {
            const auto in_spot = [&](Real S)
            {
                Market x = m;
                x.S = S;
                return price(x);
            };
            const auto in_maturity = [&](Real T)
            {
                Market x = m;
                x.T = T;
                return price(x);
            };
            const Real v = price(m);
            const Real delta = first_derivative(in_spot, m.S, 2e-3 * m.S);
            const Real gamma = second_derivative(in_spot, m.S, 2e-3 * m.S);
            const Real theta = -first_derivative(in_maturity, m.T, 2e-3 * m.T);
            return theta + (m.r - m.q) * m.S * delta + 0.5 * m.vol * m.vol * m.S * m.S * gamma - m.r * v;
        }

        TEST(BlackScholesEquation, DigitalSatisfiesThePde)
        {
            for (const Market &m : kMarkets)
                for (const bool call : {true, false})
                    EXPECT_NEAR(bs_residual(m, [call](const Market &x)
                                            { return digital(x, call).npv; }),
                                0.0,
                                1e-7)
                        << "call=" << call << " S=" << m.S << " K=" << m.K;
        }

        TEST(BlackScholesEquation, BarrierSatisfiesThePdeAwayFromTheBarrier)
        {
            struct Barrier
            {
                BarrierType type;
                Real level;
                bool call;
            };
            const Market m = kMarkets.front();
            for (const Barrier b : {Barrier{BarrierType::DownAndOut, 80.0, true},
                                    Barrier{BarrierType::DownAndIn, 80.0, true},
                                    Barrier{BarrierType::UpAndOut, 130.0, false},
                                    Barrier{BarrierType::UpAndIn, 130.0, true}})
            {
                const auto price = [&b](const Market &x)
                {
                    BarrierBSInput in{x.S, x.K, x.T, x.r, x.q, x.vol, b.call};
                    in.barrier_type = b.type;
                    in.barrier_level = b.level;
                    in.compute_greeks = false;
                    return default_registry()
                        .price({InstrumentKind::EquityBarrierOption, ModelKind::BlackScholes, EngineKind::Analytic,
                                PricingInput{in}})
                        .npv;
                };
                EXPECT_NEAR(bs_residual(m, price), 0.0, 1e-7) << "barrier " << b.level;
            }
        }

        // sigma -> Black-76 price -> sigma. A price is invertible when it stands
        // clear of its no-arbitrage bounds; otherwise the inverter must say NaN.
        TEST(ImpliedVolRoundTrip, Black76RecoversThePriceOrSaysNaN)
        {
            const Real df = 0.97;
            int inverted = 0;
            for (Real moneyness : {0.25, 0.5, 0.8, 0.95, 1.0, 1.05, 1.25, 2.0, 4.0})
                for (Real T : {1.0 / 365.0, 0.1, 1.0, 10.0, 30.0})
                    for (Real sigma : {0.005, 0.02, 0.1, 0.3, 0.8, 2.0, 4.0})
                    {
                        const Real F = 100.0, K = F / moneyness;
                        const Real price = black76_call_price(F, K, T, sigma, df);
                        const Real iv = black76_implied_vol(price, F, K, T, df);
                        const Real intrinsic = df * std::max(F - K, 0.0);
                        const bool clear = price - intrinsic > 1e-9 * df * F && df * F - price > 1e-9 * df * F;
                        if (!clear)
                        {
                            EXPECT_TRUE(std::isnan(iv) || std::abs(black76_call_price(F, K, T, iv, df) - price) < 1e-10 * df * F)
                                << "F/K=" << moneyness << " T=" << T << " sigma=" << sigma;
                            continue;
                        }
                        ++inverted;
                        ASSERT_FALSE(std::isnan(iv)) << "F/K=" << moneyness << " T=" << T << " sigma=" << sigma;
                        EXPECT_LT(std::abs(black76_call_price(F, K, T, iv, df) - price), 1e-10 * df * F)
                            << "F/K=" << moneyness << " T=" << T << " sigma=" << sigma;
                        // The vol error the price residual allows, through vega.
                        const Real vega = black76_vega(F, K, T, sigma, df);
                        EXPECT_NEAR(iv, sigma, 2e-10 * df * F / vega + 1e-12)
                            << "F/K=" << moneyness << " T=" << T << " sigma=" << sigma;
                    }
            EXPECT_GT(inverted, 150);
        }

        // sigma_N -> Bachelier price -> sigma_N, payer and receiver, rates-like
        // forwards including negative ones.
        TEST(ImpliedVolRoundTrip, BachelierRecoversTheVol)
        {
            const Real annuity = 4.2;
            for (Real F : {-0.005, 0.0, 0.01, 0.035})
                for (Real offset : {-0.02, -0.005, 0.0, 0.001, 0.01, 0.03})
                    for (Real T : {1.0 / 12.0, 1.0, 10.0})
                        for (Real sigma : {0.0005, 0.005, 0.01, 0.02})
                            for (bool payer : {true, false})
                            {
                                const Real K = F + offset;
                                const Real price = bachelier_swaption(payer, F, K, T, sigma, annuity);
                                const Real iv = bachelier_implied_vol(payer, price, F, K, T, annuity);
                                const Real sd = sigma * std::sqrt(T);
                                // Below ~8 standard deviations of moneyness the time value
                                // is lost under rounding of the intrinsic: NaN is allowed.
                                if (std::abs(offset) > 8.0 * sd)
                                {
                                    EXPECT_TRUE(std::isnan(iv) || std::abs(iv - sigma) < 1e-6 * sigma);
                                    continue;
                                }
                                ASSERT_FALSE(std::isnan(iv)) << "F=" << F << " K=" << K << " T=" << T << " sigma=" << sigma;
                                // Rounding of the price, eps |price|, moves the vol by eps |price| / vega:
                                // on a deep wing the time value is a sliver of the price.
                                const Real rounding = 8.0 * std::numeric_limits<Real>::epsilon() * std::abs(price) /
                                                      bachelier_vega(F, K, T, sigma, annuity);
                                EXPECT_NEAR(iv, sigma, 1e-9 * sigma + rounding)
                                    << "F=" << F << " K=" << K << " T=" << T << " sigma=" << sigma << " payer=" << payer;
                            }
        }
    } // namespace
} // namespace quantModeling
