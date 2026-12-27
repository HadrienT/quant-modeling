// The 1D PDE engine's barriers and discrete dividends (blueprint/wp/33-pde.md
// lot P1, issue #459), and their closed-form oracles: Reiner-Rubinstein for
// continuous monitoring, Broadie-Glasserman-Kou for discrete monitoring,
// Kunitomo-Ikeda for double barriers.
#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/library_product.hpp"

#include <cmath>
#include <memory>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS = 100.0, kR = 0.05, kQ = 0.02, kVol = 0.25, kT = 1.0;

        const std::vector<BarrierType> kTypes = {BarrierType::DownAndOut, BarrierType::DownAndIn,
                                                 BarrierType::UpAndOut, BarrierType::UpAndIn};

        bool is_up(BarrierType t)
        {
            return t == BarrierType::UpAndIn || t == BarrierType::UpAndOut;
        }
        bool is_in(BarrierType t)
        {
            return t == BarrierType::UpAndIn || t == BarrierType::DownAndIn;
        }

        Real N(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        Real black(bool call, Real F, Real K, Real DF, Real sd)
        {
            const Real d1 = std::log(F / K) / sd + 0.5 * sd;
            return call ? DF * (F * N(d1) - K * N(d1 - sd)) : DF * (K * N(sd - d1) - F * N(-d1));
        }

        BarrierClosedFormTerms terms(BarrierType type, bool call, Real K, Real H, Real rebate = 0.0)
        {
            BarrierClosedFormTerms t;
            t.type = type;
            t.is_call = call;
            t.spot = kS;
            t.strike = K;
            t.barrier = H;
            t.rebate = rebate;
            t.maturity = kT;
            t.rate = kR;
            t.dividend = kQ;
            t.vol = kVol;
            return t;
        }

        PdeLocalVolInput pde_input(const BarrierClosedFormTerms &t, int cells = 800, int steps = 400)
        {
            PdeLocalVolInput in;
            in.spot = t.spot;
            in.rate = t.rate;
            in.dividend = t.dividend;
            in.vol = t.vol;
            in.is_call = t.is_call;
            in.strike = t.strike;
            in.maturity = t.maturity;
            if (is_up(t.type))
                in.upper_barrier = t.barrier;
            else
                in.lower_barrier = t.barrier;
            in.rebate = t.rebate;
            in.knock_in = is_in(t.type);
            in.space_steps = cells;
            in.time_steps = steps;
            in.compute_greeks = false;
            return in;
        }

        /// Kunitomo & Ikeda (1992) for a double knock-out call with flat
        /// barriers, no rebate (Haug, 2nd ed., §4.17.3).
        Real kunitomo_ikeda_call(Real S, Real K, Real L, Real U, Time T, Real r, Real q, Real v)
        {
            const Real b = r - q, sd = v * std::sqrt(T);
            const Real mu1 = 2.0 * b / (v * v) + 1.0, mu3 = mu1;
            const Real F = U;
            Real a = 0.0, c = 0.0;
            for (int n = -10; n <= 10; ++n)
            {
                const Real u2n = std::pow(U, 2.0 * n), l2n = std::pow(L, 2.0 * n);
                const Real drift = (b + 0.5 * v * v) * T;
                const Real d1 = (std::log(S * u2n / (K * l2n)) + drift) / sd;
                const Real d2 = (std::log(S * u2n / (F * l2n)) + drift) / sd;
                const Real d3 = (std::log(std::pow(L, 2.0 * n + 2.0) / (K * S * u2n)) + drift) / sd;
                const Real d4 = (std::log(std::pow(L, 2.0 * n + 2.0) / (F * S * u2n)) + drift) / sd;
                const Real r1 = std::pow(U / L, static_cast<Real>(n));
                const Real r3 = std::pow(L, n + 1.0) / (std::pow(U, static_cast<Real>(n)) * S);
                a += std::pow(r1, mu1) * (N(d1) - N(d2)) - std::pow(r3, mu3) * (N(d3) - N(d4));
                c += std::pow(r1, mu1 - 2.0) * (N(d1 - sd) - N(d2 - sd)) -
                     std::pow(r3, mu3 - 2.0) * (N(d3 - sd) - N(d4 - sd));
            }
            return S * std::exp(-q * T) * a - K * std::exp(-r * T) * c;
        }

        /// A curve with one proportional dividend `delta` paid at t_d: two
        /// pillars a second apart, as WP 33 §4.6 builds them.
        ForwardCurve dividend_curve(Real t_d, Real delta, Real r = kR)
        {
            const Real eps = 1.0 / (365.0 * 86400.0);
            std::vector<Time> times = {t_d, t_d + eps, 2.0, 5.0};
            std::vector<Real> fwd, dfs;
            for (Time t : times)
            {
                fwd.push_back(kS * std::exp(r * t) * (t > t_d ? 1.0 - delta : 1.0));
                dfs.push_back(std::exp(-r * t));
            }
            return ForwardCurve::from_pillars(kS, times, fwd, dfs);
        }
    } // namespace

    // ── The closed forms ────────────────────────────────────────────────

    TEST(BarrierClosedForm, InPlusOutIsVanillaPlusRebate)
    {
        for (bool call : {true, false})
            for (Real K : {90.0, 100.0, 115.0})
                for (Real H : {80.0, 95.0, 110.0, 125.0})
                    for (bool up : {false, true})
                    {
                        if (up ? H <= kS : H >= kS)
                            continue;
                        const Real R = 3.0;
                        const auto in = up ? BarrierType::UpAndIn : BarrierType::DownAndIn;
                        const auto out = up ? BarrierType::UpAndOut : BarrierType::DownAndOut;
                        const Real sum = reiner_rubinstein_barrier(terms(in, call, K, H, R)) +
                                         reiner_rubinstein_barrier(terms(out, call, K, H, R));
                        const Real F = kS * std::exp((kR - kQ) * kT), DF = std::exp(-kR * kT);
                        EXPECT_NEAR(sum, black(call, F, K, DF, kVol * std::sqrt(kT)) + R * DF, 1e-12)
                            << call << " K=" << K << " H=" << H;
                    }
    }

    TEST(BarrierClosedForm, MatchesHullsDownAndOutCall)
    {
        // Hull, §26.9: C_di = S e^{-qT} (H/S)^{2 lambda} N(y)
        //                     - K e^{-rT} (H/S)^{2 lambda - 2} N(y - sigma sqrt(T)), H <= K.
        const Real K = 100.0, H = 90.0, sd = kVol * std::sqrt(kT);
        const Real lambda = (kR - kQ + 0.5 * kVol * kVol) / (kVol * kVol);
        const Real y = std::log(H * H / (kS * K)) / sd + lambda * sd;
        const Real di = kS * std::exp(-kQ * kT) * std::pow(H / kS, 2.0 * lambda) * N(y) -
                        K * std::exp(-kR * kT) * std::pow(H / kS, 2.0 * lambda - 2.0) * N(y - sd);
        EXPECT_NEAR(reiner_rubinstein_barrier(terms(BarrierType::DownAndIn, true, K, H)), di, 1e-12);
    }

    TEST(BarrierClosedForm, BreachedBarrierIsVanillaOrRebate)
    {
        const Real DF = std::exp(-kR * kT);
        EXPECT_NEAR(reiner_rubinstein_barrier(terms(BarrierType::DownAndOut, true, 100, 105, 2.0)), 2.0 * DF, 1e-14);
        EXPECT_NEAR(reiner_rubinstein_barrier(terms(BarrierType::UpAndIn, false, 100, 95)),
                    black(false, kS * std::exp((kR - kQ) * kT), 100, DF, kVol), 1e-12);
    }

    // ── Continuous monitoring ───────────────────────────────────────────

    TEST(PDEBarrier, ContinuousMatchesReinerRubinstein)
    {
        for (BarrierType type : kTypes)
            for (bool call : {true, false})
                for (Real K : {90.0, 105.0})
                {
                    const Real H = is_up(type) ? 120.0 : 85.0;
                    const auto t = terms(type, call, K, H, 1.5);
                    const Real exact = reiner_rubinstein_barrier(t);
                    const PricingResult r = price_pde_local_vol(pde_input(t));
                    // Absolute: some of these are worth cents.
                    EXPECT_NEAR(r.npv, exact, 2e-4 * kS * 0.01 + 1e-4 * exact)
                        << r.diagnostics << " K=" << K << " exact " << exact;
                    // The bias estimate brackets the true error within 3x
                    // (or both are below a millionth of the spot).
                    const Real err = std::abs(r.npv - exact);
                    if (err > 1e-6 * kS)
                    {
                        EXPECT_LT(err, 3.0 * std::abs(*r.discretisation_bias) + 1e-6 * kS) << r.diagnostics;
                    }
                }
    }

    TEST(PDEBarrier, ContinuousConvergesAtSecondOrder)
    {
        const auto t = terms(BarrierType::DownAndOut, true, 100.0, 90.0);
        const Real exact = reiner_rubinstein_barrier(t);
        const Real e1 = std::abs(price_pde_local_vol(pde_input(t, 100, 50)).npv - exact);
        const Real e2 = std::abs(price_pde_local_vol(pde_input(t, 200, 100)).npv - exact);
        const Real e3 = std::abs(price_pde_local_vol(pde_input(t, 400, 200)).npv - exact);
        const Real p1 = std::log2(e1 / e2), p2 = std::log2(e2 / e3);
        EXPECT_GT(p1, 1.7) << e1 << " " << e2 << " " << e3;
        EXPECT_GT(p2, 1.7) << e1 << " " << e2 << " " << e3;
    }

    TEST(PDEBarrier, GreeksMatchTheClosedFormByBumps)
    {
        const auto t = terms(BarrierType::UpAndOut, true, 100.0, 130.0);
        PdeLocalVolInput in = pde_input(t);
        in.compute_greeks = true;
        const PricingResult r = price_pde_local_vol(in);
        const Real h = 0.01;
        auto bumped = [&](Real ds, Real dv, Real dr)
        {
            auto u = t;
            u.spot += ds;
            u.vol += dv;
            u.rate += dr;
            return reiner_rubinstein_barrier(u);
        };
        const Real delta = (bumped(h, 0, 0) - bumped(-h, 0, 0)) / (2 * h);
        const Real gamma = (bumped(h, 0, 0) - 2 * bumped(0, 0, 0) + bumped(-h, 0, 0)) / (h * h);
        const Real vega = (bumped(0, 1e-4, 0) - bumped(0, -1e-4, 0)) / 2e-4;
        // A bumped rate moves the forward with it (the dividend held).
        const Real rho = (bumped(0, 0, 1e-5) - bumped(0, 0, -1e-5)) / 2e-5;
        EXPECT_NEAR(*r.greeks.delta, delta, 2e-4);
        EXPECT_NEAR(*r.greeks.gamma, gamma, 2e-4);
        // Vega and rho by adjoint (#568): exact on the grid, so the gap is
        // the grid's own, 9.0e-5 and 4.0e-5 measured (vega -16.58, rho 2.60;
        // 2e-2 while the vega was a +-1 point bump).
        EXPECT_NEAR(*r.greeks.vega, vega, 2e-4);
        EXPECT_NEAR(*r.greeks.rho, rho, 1e-4);
    }

    TEST(PDEBarrier, EngineThroughTheVisitorMatches)
    {
        auto payoff = std::make_shared<PlainVanillaPayoff>(OptionType::Put, 100.0);
        auto exercise = std::make_shared<EuropeanExercise>(kT);
        BarrierOption opt(payoff, exercise, BarrierType::DownAndIn, 80.0, 1.0, 2.0);
        PricingSettings settings;
        settings.pde_space_steps = 800;
        settings.pde_time_steps = 400;
        auto model = std::make_shared<BlackScholesModel>(kS, kR, kQ, kVol);
        PricingContext ctx{MarketView{}, settings, model};
        PDEEngine1D engine(ctx);
        const PricingResult r = price(opt, engine);
        const Real exact = reiner_rubinstein_barrier(terms(BarrierType::DownAndIn, false, 100.0, 80.0, 1.0));
        EXPECT_NEAR(r.npv, 2.0 * exact, 2e-3) << r.diagnostics;
    }

    TEST(PDEBarrier, RegistryAnalyticAndPdeAgree)
    {
        for (bool bridge : {true, false})
        {
            BarrierBSInput in{kS, 100.0, kT, kR, kQ, kVol, true};
            in.barrier_type = BarrierType::DownAndOut;
            in.barrier_level = 85.0;
            in.brownian_bridge = bridge;
            in.n_steps = 52;
            const auto at = [&](EngineKind e)
            {
                return default_registry()
                    .price(PricingRequest{InstrumentKind::EquityBarrierOption, ModelKind::BlackScholes, e,
                                          PricingInput{in}})
                    .npv;
            };
            EXPECT_NEAR(at(EngineKind::PDEFiniteDifference), at(EngineKind::Analytic), bridge ? 1e-3 : 0.03)
                << "bridge " << bridge;
        }
    }

    // ── Double barriers ─────────────────────────────────────────────────

    TEST(PDEBarrier, DoubleKnockOutMatchesKunitomoIkeda)
    {
        for (Real K : {90.0, 100.0, 110.0})
        {
            PdeLocalVolInput in;
            in.spot = kS;
            in.rate = kR;
            in.dividend = kQ;
            in.vol = kVol;
            in.strike = K;
            in.maturity = kT;
            in.lower_barrier = 80.0;
            in.upper_barrier = 130.0;
            in.space_steps = 800;
            in.time_steps = 400;
            in.compute_greeks = false;
            const Real exact = kunitomo_ikeda_call(kS, K, 80.0, 130.0, kT, kR, kQ, kVol);
            EXPECT_NEAR(price_pde_local_vol(in).npv, exact, 2e-4) << "K=" << K << " exact " << exact;
        }
    }

    // ── Discrete monitoring ─────────────────────────────────────────────

    TEST(PDEBarrier, DiscreteMatchesBroadieGlassermanKou)
    {
        // A down-and-out call, where BGK's correction is accurate to a few
        // 1e-3 relative at m = 12 to 52 (Broadie, Glasserman & Kou 1997).
        const auto t = terms(BarrierType::DownAndOut, true, 100.0, 85.0);
        for (int m : {12, 52})
        {
            PdeLocalVolInput in = pde_input(t, 800, 4 * m);
            for (int i = 1; i <= m; ++i)
                in.monitoring_dates.push_back(kT * i / m);
            const Real pde = price_pde_local_vol(in).npv;
            const Real bgk = broadie_glasserman_kou_barrier(t, m);
            EXPECT_NEAR(pde, bgk, 0.005 * bgk) << "m=" << m;
            EXPECT_GT(pde, reiner_rubinstein_barrier(t)) << "discrete knock-out above the continuous one";
        }
    }

    TEST(PDEBarrier, DiscreteUpAndOutCallMatchesExactSimulation)
    {
        // An up-and-out call is worth 30 at the barrier, where BGK's shift is
        // known to be poor: it is 4.6 % above at m = 12 and 1.1 % at m = 52.
        // The reference is Monte Carlo with Black-Scholes simulated exactly
        // on the dates (2,000,000 paths, numpy, seed 1, 2026-12-07):
        // 3.0562 +- 0.0045 at m = 12, 2.5940 +- 0.0041 at m = 52.
        const auto t = terms(BarrierType::UpAndOut, true, 100.0, 130.0);
        const std::vector<std::pair<int, Real>> reference = {{12, 3.0562}, {52, 2.5940}};
        for (const auto &[m, ref] : reference)
        {
            PdeLocalVolInput in = pde_input(t, 800, 4 * m);
            for (int i = 1; i <= m; ++i)
                in.monitoring_dates.push_back(kT * i / m);
            EXPECT_NEAR(price_pde_local_vol(in).npv, ref, 3.0 * 0.0045) << "m=" << m;
        }
    }

    TEST(PDEBarrier, DiscreteMonitoringTendsToContinuous)
    {
        const auto t = terms(BarrierType::DownAndOut, false, 100.0, 85.0);
        const Real cont = reiner_rubinstein_barrier(t);
        Real previous = 1e300;
        for (int m : {4, 16, 64, 252})
        {
            PdeLocalVolInput in = pde_input(t, 800, std::max(400, 2 * m));
            for (int i = 1; i <= m; ++i)
                in.monitoring_dates.push_back(kT * i / m);
            const Real v = price_pde_local_vol(in).npv;
            EXPECT_LT(v, previous) << "m=" << m;
            EXPECT_GT(v, cont) << "m=" << m;
            previous = v;
        }
    }

    TEST(PDEBarrier, DiscreteInPlusOutIsVanilla)
    {
        const auto t = terms(BarrierType::UpAndOut, true, 100.0, 120.0, 2.0);
        PdeLocalVolInput out = pde_input(t);
        for (int i = 1; i <= 52; ++i)
            out.monitoring_dates.push_back(kT * i / 52);
        PdeLocalVolInput in = out;
        in.knock_in = true;
        PdeLocalVolInput vanilla = pde_input(t);
        vanilla.upper_barrier = 0.0;
        const Real DF = std::exp(-kR * kT);
        EXPECT_NEAR(price_pde_local_vol(in).npv + price_pde_local_vol(out).npv,
                    price_pde_local_vol(vanilla).npv + 2.0 * DF, 1e-10);
    }

    // ── Local vol: against Monte Carlo ──────────────────────────────────

    TEST(PDEBarrier, LocalVolMatchesMonteCarlo)
    {
        // A skewed, term-structured surface.
        std::vector<Real> Ks = {50, 70, 85, 100, 115, 130, 160, 220};
        std::vector<Real> Ts = {0.1, 0.5, 1.0, 2.0};
        std::vector<Real> sig;
        for (Real k : Ks)
            for (Real tt : Ts)
                sig.push_back(0.2 + 0.25 * (100.0 - k) / 100.0 * (1.0 + 0.3 * tt) + 0.02 * tt);

        // The library's up-and-out call (strike 100 %, barrier 130 %, every
        // close), one year from 2026-06-01, as the site prices it.
        const auto &c = library_test::rendered("up_and_out_call_k100_b130_1y");
        std::vector<Time> closes = library_test::event_times(c.script, c.valuation);
        closes.erase(closes.begin());
        ASSERT_DOUBLE_EQ(closes.back(), kT);
        scripting::ScriptModelSpec spec = library_test::black_scholes(kS, kR, kQ, 0.0);
        spec.model = "local_vol";
        spec.K_grid = Ks;
        spec.T_grid = Ts;
        spec.sigma_loc_flat = sig;
        // One Euler step a day, priced at two by the route with its bias
        // estimate (WP 26 §10.4): at one a day log-Euler on this skew is
        // 0.014 (0.3 %) low, first order, measured 2026-12-12 (5.0246 at one
        // step a day, 5.0364 at four, the PDE 5.0391).
        spec.max_dt = 1.0 / 252.0;
        PricingSettings settings = library_test::paths(200000, 3);
        settings.mc_device = ComputeDevice::Cpu;
        const PricingResult m = price_by_script(library_test::route(c, spec), settings, false);
        const double mc_npv = m.npv, mc_se = m.mc_std_error;
        ASSERT_TRUE(m.discretisation_bias.has_value()) << m.diagnostics;
        const double bias = std::abs(*m.discretisation_bias);

        PdeLocalVolInput in;
        in.spot = kS;
        in.rate = kR;
        in.dividend = kQ;
        in.surface = {Ks, Ts, sig};
        in.strike = 100.0;
        in.maturity = kT;
        in.upper_barrier = 130.0;
        in.monitoring_dates = closes;
        in.space_steps = 800;
        in.time_steps = 400;
        in.compute_greeks = false;
        const PricingResult p = price_pde_local_vol(in);
        // The PDE moves by 3e-4 with both grids doubled, 1e-4 more at
        // four times: within the 2e-3 allowance.
        EXPECT_NEAR(p.npv, mc_npv, 4.0 * mc_se + bias + 2e-3) << p.diagnostics << " | bias " << bias;
    }

    // ── Discrete dividends: proportional, as forward-curve pillars ──────

    TEST(PDEDividends, EuropeanOnADividendCurveIsBlackOnItsForward)
    {
        const ForwardCurve curve = dividend_curve(0.4, 0.03);
        for (bool call : {true, false})
            for (Real K : {85.0, 100.0, 115.0})
            {
                PdeLocalVolInput in;
                in.spot = kS;
                const auto &pt = curve.pillar_times();
                in.forward_times = pt;
                for (Time t : pt)
                {
                    in.forwards.push_back(curve.forward(t));
                    in.forward_dfs.push_back(curve.discount(t));
                }
                in.vol = kVol;
                in.is_call = call;
                in.strike = K;
                in.maturity = kT;
                in.compute_greeks = false;
                const Real exact = black(call, curve.forward(kT), K, curve.discount(kT), kVol * std::sqrt(kT));
                EXPECT_NEAR(price_pde_local_vol(in).npv, exact, 2e-4 * exact + 1e-5);
                // A barrier far out of reach: the spot frame, its drift per
                // segment and the dividend's jump by interpolation give the
                // same price.
                in.lower_barrier = 1.0;
                in.space_steps = 800;
                in.time_steps = 400;
                EXPECT_NEAR(price_pde_local_vol(in).npv, exact, 5e-4 * exact + 1e-4) << "spot frame";
            }
    }

    TEST(PDEDividends, BarrierAcrossTheExDateLiesBetweenItsBounds)
    {
        // A down-and-out put struck where the dividend's drop pushes the
        // spot towards the barrier, priced continuous, against the closed
        // form on the two sides: with the dividend at t_d the value lies
        // between the no-dividend and the "dividend paid today" prices.
        const ForwardCurve curve = dividend_curve(0.5, 0.04, kR);
        PdeLocalVolInput in;
        in.spot = kS;
        in.forward_times = curve.pillar_times();
        for (Time t : curve.pillar_times())
        {
            in.forwards.push_back(curve.forward(t));
            in.forward_dfs.push_back(curve.discount(t));
        }
        in.vol = kVol;
        in.is_call = true;
        in.strike = 100.0;
        in.maturity = kT;
        in.lower_barrier = 85.0;
        in.space_steps = 800;
        in.time_steps = 400;
        in.compute_greeks = false;
        const Real with_div = price_pde_local_vol(in).npv;

        auto none = terms(BarrierType::DownAndOut, true, 100.0, 85.0);
        none.dividend = 0.0;
        const Real no_div = reiner_rubinstein_barrier(none);
        auto today = none;
        today.spot = kS * 0.96; // paid at once
        const Real paid_today = reiner_rubinstein_barrier(today);
        EXPECT_LT(with_div, no_div);
        EXPECT_GT(with_div, paid_today);
    }

    TEST(PDEDividends, AmericanCallIsExercisedBeforeTheExDate)
    {
        // r = 0 and a 5 % dividend at 0.5: the American call is worth at
        // least the European call expiring just before the ex-date, and more
        // than the European to maturity.
        const ForwardCurve curve = dividend_curve(0.5, 0.05, 0.0);
        PdeLocalVolInput in;
        in.spot = kS;
        in.forward_times = curve.pillar_times();
        for (Time t : curve.pillar_times())
        {
            in.forwards.push_back(curve.forward(t));
            in.forward_dfs.push_back(curve.discount(t));
        }
        in.vol = 0.2;
        in.strike = 90.0;
        in.maturity = kT;
        in.space_steps = 800;
        in.time_steps = 400;
        in.compute_greeks = false;
        const Real european = price_pde_local_vol(in).npv;
        in.exercise = "american";
        const Real american = price_pde_local_vol(in).npv;
        const Real before_ex = black(true, kS, 90.0, 1.0, 0.2 * std::sqrt(0.5));
        EXPECT_GT(american, european + 0.1);
        EXPECT_GT(american, before_ex - 1e-3);
    }

} // namespace quantModeling
