// The PDE greeks by the discrete adjoint (issue #568): vega, rho, dividend
// rho and the local-vol vega per surface node from one backward sweep, each
// checked against central bumps repriced on the same frozen grid -- the
// derivative of the same discrete price, so they agree to the bump's own
// truncation and rounding (~1e-8 relative), not to the discretisation.
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/asian_vecer.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using pde::PdeProblem1D;
        using pde::PdeSensitivities1D;
        using pde::PdeSettings1D;

        struct Case
        {
            std::string name;
            PdeProblem1D problem;
            ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
            std::shared_ptr<const IVolatility> vol;
            PdeSettings1D settings;
            /// The oracle's steps as a fraction of 2e-4 (vol) and 2e-5
            /// (rates). Early exercise takes 1 %: its discrete price is only
            /// piecewise smooth, each node entering or leaving the exercise
            /// region at some parameter value, and a 1e-4 vol step crosses
            /// enough of those kinks to move a central difference by 4e-5
            /// relative (measured on the American put: the bump converges to
            /// the adjoint, 37.36325426, as the step falls to 1e-5).
            Real step = 1.0;
            Real rate_step = 1.0;
        };

        PdeProblem1D vanilla(bool call, Real K, Time T)
        {
            PdeProblem1D p;
            p.maturity = T;
            p.payoff = [=](Real S)
            { return std::max(call ? S - K : K - S, Real(0.0)); };
            p.kinks = {K};
            return p;
        }

        /// A smile on a K x T grid: skew, convexity and a term structure.
        std::shared_ptr<GridLocalVol> smile()
        {
            std::vector<Real> K, T = {0.1, 0.25, 0.5, 1.0, 2.0};
            for (int i = 0; i <= 12; ++i)
                K.push_back(50.0 * std::pow(4.0, i / 12.0)); // 50 to 200
            std::vector<Real> sigma;
            for (Real k : K)
                for (Real t : T)
                {
                    const Real m = std::log(k / 100.0);
                    sigma.push_back(0.2 - 0.06 * m + 0.12 * m * m + 0.02 * t);
                }
            return std::make_shared<GridLocalVol>(K, T, sigma);
        }

        Real price_on(const Case &s, const ForwardCurve &curve, const IVolatility &vol, const pde::Grid1D &grid)
        {
            return pde::solve_pde_1d(s.problem, pde::LocalVolPdeModel1D(curve, vol), s.settings, nullptr, &grid)
                .value;
        }

        struct Checked
        {
            Real vega, rho, div;
        };

        /// The adjoint against central bumps on the frozen grid; returns the
        /// worst relative gap.
        Real check(const Case &s, Real tol)
        {
            PdeSensitivities1D sens;
            const pde::LocalVolPdeModel1D model(s.curve, *s.vol);
            const auto sol = pde::solve_pde_1d(s.problem, model, s.settings, &sens);
            // Central differences, Richardson-extrapolated in the step (the
            // truncation of a 1e-4 vol step alone reaches 5e-8 relative on
            // a wing's vega).
            const auto richardson = [](auto f, Real h)
            { return (4.0 * f(0.5 * h) - f(h)) / 3.0; };
            const Real vega = richardson(
                [&](Real h)
                {
                    const auto vu = pde::shifted_vol(*s.vol, h), vd = pde::shifted_vol(*s.vol, -h);
                    return (price_on(s, s.curve, *vu, sol.grid) - price_on(s, s.curve, *vd, sol.grid)) / (2 * h);
                },
                2e-4 * s.step);
            const Real rho = richardson(
                [&](Real h)
                {
                    return (price_on(s, s.curve.shifted_fixed_cash(h, 0.0), *s.vol, sol.grid) -
                            price_on(s, s.curve.shifted_fixed_cash(-h, 0.0), *s.vol, sol.grid)) /
                           (2 * h);
                },
                2e-5 * s.rate_step);
            const Real div = richardson(
                [&](Real h)
                {
                    return (price_on(s, s.curve.shifted_fixed_cash(0.0, h), *s.vol, sol.grid) -
                            price_on(s, s.curve.shifted_fixed_cash(0.0, -h), *s.vol, sol.grid)) /
                           (2 * h);
                },
                2e-5 * s.rate_step);
            // Relative to the greek, floored at 1e-3 of the price per unit
            // (a greek that is nearly 0 is checked in absolute terms).
            const auto gap = [&](Real a, Real b)
            { return std::abs(a - b) / std::max(std::abs(b), 1e-3 * sol.value); };
            const Real gv = gap(sens.vol_parallel, vega), gr = gap(sens.rho(), rho), gd = gap(sens.dividend_rho(), div);
            std::printf("[pde adjoint] %-34s V %.6f vega %.8f (%.1e) rho %.8f (%.1e) div %.8f (%.1e)\n", s.name.c_str(),
                        sol.value, sens.vol_parallel, gv, sens.rho(), gr, sens.dividend_rho(), gd);
            EXPECT_LT(gv, tol) << s.name << " vega " << sens.vol_parallel << " bump " << vega;
            EXPECT_LT(gr, tol) << s.name << " rho " << sens.rho() << " bump " << rho;
            EXPECT_LT(gd, tol) << s.name << " dividend rho " << sens.dividend_rho() << " bump " << div;
            return std::max({gv, gr, gd});
        }

        /// A curve with one proportional dividend of 3 % at t = 0.4: two
        /// pillars a second apart (WP 33 §4.6).
        ForwardCurve dividend_curve()
        {
            const Real eps = 1.0 / (365.0 * 86400.0), S = 100.0, r = 0.03, q = 0.01;
            std::vector<Time> times = {0.4, 0.4 + eps, 2.0, 5.0};
            std::vector<Real> fwd, dfs;
            for (Time t : times)
            {
                fwd.push_back(S * std::exp((r - q) * t) * (t > 0.4 ? 0.97 : 1.0));
                dfs.push_back(std::exp(-r * t));
            }
            return ForwardCurve::from_pillars(S, times, fwd, dfs);
        }
    } // namespace

    TEST(PdeAdjoint, EuropeanFlatVolMatchesFrozenGridBumps)
    {
        for (bool call : {true, false})
            for (Real K : {80.0, 100.0, 125.0})
            {
                Case s;
                s.name = std::string(call ? "call" : "put") + " K=" + std::to_string(static_cast<int>(K));
                s.problem = vanilla(call, K, 1.0);
                s.vol = std::make_shared<FlatVol>(0.25);
                s.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
                check(s, 1e-8);
            }
    }

    TEST(PdeAdjoint, EuropeanTrBdf2AndDigital)
    {
        Case s;
        s.name = "call TR-BDF2";
        s.problem = vanilla(true, 105.0, 0.5);
        s.vol = std::make_shared<FlatVol>(0.3);
        s.settings.march.scheme = PdeScheme::TrBdf2;
        check(s, 1e-8);

        Case d;
        d.name = "digital call";
        d.problem.maturity = 0.75;
        d.problem.payoff = [](Real S)
        { return S > 100.0 ? 1.0 : 0.0; };
        d.problem.kinks = {100.0};
        d.vol = std::make_shared<FlatVol>(0.2);
        d.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
        check(d, 1e-8);
    }

    TEST(PdeAdjoint, EarlyExerciseThroughTheActiveSet)
    {
        // American puts: Brennan-Schwartz and policy iteration, TR-BDF2 and
        // Crank-Nicolson; a Bermudan's projections on its dates. The active
        // set is frozen in the adjoint; a bump may cross a node's change of
        // set, where the discrete price has a kink of its own.
        struct Variant
        {
            const char *name;
            pde::LcpMethod lcp;
            PdeScheme scheme;
        };
        for (const Variant v : {Variant{"American put BS TR-BDF2", pde::LcpMethod::BrennanSchwartz, PdeScheme::TrBdf2},
                                Variant{"American put PI TR-BDF2", pde::LcpMethod::PolicyIteration, PdeScheme::TrBdf2},
                                Variant{"American put BS CN", pde::LcpMethod::BrennanSchwartz,
                                        PdeScheme::CrankNicolsonRannacher}})
        {
            Case s;
            s.name = v.name;
            s.problem = vanilla(false, 100.0, 1.0);
            s.problem.exercise = pde::PdeExercise{s.problem.payoff, true, {}};
            s.vol = std::make_shared<FlatVol>(0.25);
            s.curve = ForwardCurve::flat(100.0, 0.06, 0.0);
            s.settings.lcp = v.lcp;
            s.settings.march.scheme = v.scheme;
            s.step = s.rate_step = 0.01;
            check(s, 1e-8);
        }
        Case b;
        b.name = "Bermudan put (4 dates)";
        b.problem = vanilla(false, 105.0, 1.0);
        b.problem.exercise = pde::PdeExercise{b.problem.payoff, false, {0.25, 0.5, 0.75}};
        b.vol = std::make_shared<FlatVol>(0.25);
        b.curve = ForwardCurve::flat(100.0, 0.05, 0.0);
        check(b, 1e-8);
    }

    TEST(PdeAdjoint, BarriersInTheSpotFrame)
    {
        // The spot's frame: the carry is a drift (its own adjoint), a
        // continuous barrier a Dirichlet row, a discrete one a projection,
        // and a proportional dividend a jump of the values.
        Case c;
        c.name = "up-and-out call, continuous";
        c.problem = vanilla(true, 100.0, 1.0);
        c.problem.knock_out = pde::PdeKnockOut{};
        c.problem.knock_out->upper = 140.0;
        c.problem.knock_out->rebate = 2.0;
        c.vol = std::make_shared<FlatVol>(0.2);
        c.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
        check(c, 1e-8);

        Case d;
        d.name = "down-and-out put, 12 dates";
        d.problem = vanilla(false, 100.0, 1.0);
        d.problem.knock_out = pde::PdeKnockOut{};
        d.problem.knock_out->lower = 85.0;
        d.problem.knock_out->continuous = false;
        for (int i = 1; i <= 12; ++i)
            d.problem.knock_out->dates.push_back(i / 12.0);
        d.vol = std::make_shared<FlatVol>(0.25);
        d.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
        check(d, 1e-8);

        Case j;
        j.name = "down-and-out call, dividend jump";
        j.problem = vanilla(true, 100.0, 1.0);
        j.problem.knock_out = pde::PdeKnockOut{};
        j.problem.knock_out->lower = 80.0;
        j.curve = dividend_curve();
        j.vol = std::make_shared<FlatVol>(0.25);
        j.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
        check(j, 1e-8);
    }

    TEST(PdeAdjoint, CashDividendJumpAndTheFloorBeforeIt)
    {
        // A cash dividend of 3 at t = 0.5 (#566): the values interpolated at
        // the spot less the amount, transposed in the adjoint, and for the
        // American call the floor taken just before the drop. Rho and
        // dividend rho hold the cash amount fixed (#618): the bumps rebuild
        // the curve at the shifted rate (ForwardCurve::shifted_fixed_cash),
        // the adjoint books each forward's use with d ln F(t)/d mu =
        // ForwardCurve::carry_sensitivity(t).
        for (bool american : {false, true})
        {
            Case s;
            s.name = american ? "American call, cash dividend" : "European call, cash dividend";
            s.problem = vanilla(true, 95.0, 1.0);
            s.problem.cash_dividend_times = {0.5};
            if (american)
                s.problem.exercise = pde::PdeExercise{s.problem.payoff, true, {}};
            s.curve = cash_dividend_forward_curve(100.0, 0.05, 0.0, {0.5}, {3.0}, 1.0);
            s.vol = std::make_shared<FlatVol>(0.25);
            s.settings.march.scheme = PdeScheme::CrankNicolsonRannacher;
            s.step = s.rate_step = american ? 0.01 : 1.0;
            check(s, 1e-8);
        }
    }

    TEST(PdeAdjoint, LocalVolParallelVega)
    {
        for (bool american : {false, true})
        {
            Case s;
            s.name = american ? "local vol American put" : "local vol European call";
            s.problem = vanilla(!american, 95.0, 1.5);
            if (american)
                s.problem.exercise = pde::PdeExercise{s.problem.payoff, true, {}};
            s.vol = smile();
            s.curve = dividend_curve();
            s.step = american ? 0.001 : 1.0;
            s.rate_step = american ? 0.003 : 1.0;
            check(s, 1e-8);
        }
    }

    TEST(PdeAdjoint, LocalVolBucketedVegaMatchesNodeBumps)
    {
        // dV/d sigma_loc[i, j] at every surface node from the same sweep;
        // a sample of nodes checked by bumping that node alone, and the
        // buckets summed against the parallel vega (the interpolation's
        // weights add up to one).
        const auto vol = smile();
        Case s;
        s.problem = vanilla(true, 110.0, 1.2);
        s.vol = vol;
        PdeSensitivities1D sens;
        const auto sol = pde::solve_pde_1d(s.problem, pde::LocalVolPdeModel1D(s.curve, *vol), s.settings, &sens);
        ASSERT_EQ(sens.vol_nodes.size(), vol->sigma_loc().size());
        Real sum = 0.0, largest = 0.0;
        for (Real v : sens.vol_nodes)
        {
            sum += v;
            largest = std::max(largest, std::abs(v));
        }
        EXPECT_NEAR(sum, sens.vol_parallel, 1e-12 * std::abs(sens.vol_parallel));

        const std::size_t nT = vol->T_grid().size();
        const Real h = 2e-4;
        int checked = 0;
        Real worst = 0.0;
        for (std::size_t i = 0; i < vol->K_grid().size(); i += 2)
            for (std::size_t j = 0; j < nT; ++j)
            {
                const std::size_t node = i * nT + j;
                const auto bumped = [&](Real d)
                {
                    std::vector<Real> sigma = vol->sigma_loc();
                    sigma[node] += d;
                    const GridLocalVol b(vol->K_grid(), vol->T_grid(), sigma);
                    return price_on(s, s.curve, b, sol.grid);
                };
                const auto central = [&](Real step)
                { return (bumped(step) - bumped(-step)) / (2 * step); };
                const Real fd = (4.0 * central(0.5 * h) - central(h)) / 3.0;
                // Relative, floored at 1 % of the largest bucket: the
                // smallest nodes' bumps are rounding.
                const Real gap = std::abs(sens.vol_nodes[node] - fd) / std::max(std::abs(fd), 1e-2 * largest);
                worst = std::max(worst, gap);
                EXPECT_LT(gap, 1e-8) << "node (" << i << ", " << j << ") adjoint " << sens.vol_nodes[node] << " bump "
                                     << fd;
                ++checked;
            }
        std::printf("[pde adjoint] bucketed vega: %d of %zu nodes bumped, worst relative gap %.1e, sum %.8f = "
                    "parallel %.8f\n",
                    checked, sens.vol_nodes.size(), worst, sum, sens.vol_parallel);
    }

    TEST(PdeAdjoint, PricingKeepsItsResultsAndCostsLittle)
    {
        // price_local_vol_pde's vega and rho by adjoint against its own
        // oracle (by_bumping, small bumps, frozen grids), on a knock-in
        // (two legs), and the cost of the greeks measured against the price.
        const auto vol = smile();
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
        pde::PdeProblem1D vanilla_call = vanilla(true, 100.0, 1.0);
        pde::PdeKnockOut ko;
        ko.lower = 85.0;
        const auto legs = pde::knock_in_legs(vanilla_call, ko);
        pde::PdeSettings1D settings;
        pde::PdeBumps adjoint{true, true};
        const auto a = pde::price_local_vol_pde(legs, curve, *vol, settings, 1.0, "test", adjoint);
        // The oracle, Richardson-extrapolated in its steps. The rate step
        // balances rounding against truncation: rho = 1.44 is the
        // difference of the two legs' (+-50), so a 2e-5 step left 1.6e-8
        // (2.7e-8 on CI's machine) of rounding; 1e-4 leaves 1.4e-10, 2e-4
        // 3e-9 and 1e-3 5e-6 of truncation (measured).
        const auto oracle = [&](Real f)
        { return pde::price_local_vol_pde(legs, curve, *vol, settings, 1.0, "test", {true, true, true, 2e-4 * f, 1e-4 * f}); };
        const auto b1 = oracle(1.0), b2 = oracle(0.5);
        const Real vega = (4.0 * *b2.greeks.vega - *b1.greeks.vega) / 3.0;
        const Real rho = (4.0 * *b2.greeks.rho - *b1.greeks.rho) / 3.0;
        EXPECT_EQ(a.npv, b1.npv);
        EXPECT_NEAR(*a.greeks.vega, vega, 1e-8 * std::abs(vega));
        EXPECT_NEAR(*a.greeks.rho, rho, 1e-8 * std::abs(rho));
        std::printf("[pde adjoint] knock-in, two legs: vega %.10f (bumps %.10f) rho %.10f (bumps %.10f)\n",
                    *a.greeks.vega, vega, *a.greeks.rho, rho);

        // Cost: the fine solve alone, then with its adjoint sweep.
        const pde::LocalVolPdeModel1D model(curve, *vol);
        const auto time = [&](bool with)
        {
            const int reps = 5;
            const auto t0 = std::chrono::steady_clock::now();
            for (int k = 0; k < reps; ++k)
            {
                PdeSensitivities1D sens;
                pde::solve_pde_1d(vanilla_call, model, settings, with ? &sens : nullptr);
            }
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / reps;
        };
        const double price_ms = time(false), greeks_ms = time(true);
        std::printf("[pde adjoint] local vol call 400 x 200: price %.2f ms, price + all greeks %.2f ms (%.2fx), "
                    "%zu surface nodes\n",
                    price_ms, greeks_ms, greeks_ms / price_ms, vol->sigma_loc().size());
    }

} // namespace quantModeling

namespace quantModeling
{
    namespace
    {
        VecerAsianTerms asian(bool call, Real K, std::vector<Time> fixings, Real T = 1.0)
        {
            VecerAsianTerms t;
            t.spot = 100.0;
            t.strike = K;
            t.rate = 0.05;
            t.dividend = 0.02;
            t.vol = 0.3;
            t.maturity = T;
            t.is_call = call;
            t.fixings = std::move(fixings);
            return t;
        }

        double elapsed_ms(const std::function<void()> &f, int reps = 3)
        {
            const auto t0 = std::chrono::steady_clock::now();
            for (int k = 0; k < reps; ++k)
                f();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / reps;
        }
    } // namespace

    TEST(VecerAdjoint, MatchesTheBumpsOnTheFrozenLayout)
    {
        // Vega, rho and the dividend rho by adjoint against the central
        // bumps the engine used to report (the same layout, the nodes moving
        // with Z0), and theta from the PDE against the bumped maturity.
        // Daily (252) and monthly fixings, one fixing today, the continuous
        // average, and Z0 = 0 (the kink and the spot on one node: the price
        // is read by a cubic through the moving nodes).
        struct Asian
        {
            const char *name;
            VecerAsianTerms terms;
        };
        std::vector<Time> monthly = even_fixings(1.0, 12);
        std::vector<Time> today = monthly;
        today.insert(today.begin(), 0.0);
        // K = e^{rT} S0 Q0 puts Z0 at 0.
        Real Q0 = 0.0;
        for (Time ti : monthly)
            Q0 += std::exp(-0.05 * (1.0 - ti) - 0.02 * ti) / 12.0;
        const Real K_kink = std::exp(0.05) * 100.0 * Q0;
        const std::vector<Asian> cases = {
            {"call K=90, 252 fixings", asian(true, 90.0, even_fixings(1.0, 252))},
            {"put K=100, 252 fixings", asian(false, 100.0, even_fixings(1.0, 252))},
            {"call K=115, 12 fixings", asian(true, 115.0, monthly)},
            {"put K=95, 12 + today", asian(false, 95.0, today)},
            {"call K=100, continuous", asian(true, 100.0, {})},
            {"put K=110, continuous, T=2", asian(false, 110.0, {}, 2.0)},
            {"call at the kink, 12 fixings", asian(true, K_kink, monthly)},
        };
        for (const Asian &c : cases)
        {
            VecerAsianSettings adj, bump;
            adj.risk_report = bump.risk_report = true;
            bump.greeks_by_bumping = true;
            const PricingResult a = price_arithmetic_asian_vecer(c.terms, adj);
            const PricingResult b = price_arithmetic_asian_vecer(c.terms, bump);
            ASSERT_TRUE(a.risks && b.risks) << c.name;
            EXPECT_EQ(a.npv, b.npv) << c.name;
            const auto rel = [&](Real x, Real y)
            { return std::abs(x - y) / std::max(std::abs(y), 1e-3 * a.npv); };
            const Real gv = rel(*a.greeks.vega, *b.greeks.vega), gr = rel(*a.greeks.rho, *b.greeks.rho);
            const Real gq = rel(a.risks->values[2], b.risks->values[2]);
            const Real gt = rel(*a.greeks.theta, *b.greeks.theta);
            std::printf("[vecer adjoint] %-30s V %.8f vega %.8f (%.1e) rho %.8f (%.1e) div %.8f (%.1e) theta %.8f "
                        "(%.1e)\n",
                        c.name, a.npv, *a.greeks.vega, gv, *a.greeks.rho, gr, a.risks->values[2], gq, *a.greeks.theta,
                        gt);
            EXPECT_LT(gv, 1e-8) << c.name << " vega " << *a.greeks.vega << " bump " << *b.greeks.vega;
            EXPECT_LT(gr, 1e-8) << c.name << " rho " << *a.greeks.rho << " bump " << *b.greeks.rho;
            EXPECT_LT(gq, 1e-8) << c.name << " dividend rho " << a.risks->values[2] << " bump " << b.risks->values[2];
            // Theta is the PDE's at t = 0, the bump the discrete price's
            // slope in T: they differ by the discretisation (Richardson
            // takes it below 1e-8 on the price).
            EXPECT_LT(gt, 1e-6) << c.name << " theta " << *a.greeks.theta << " bump " << *b.greeks.theta;
            EXPECT_EQ(*a.greeks.delta, *b.greeks.delta);
            EXPECT_EQ(*a.greeks.gamma, *b.greeks.gamma);
        }
    }

    TEST(VecerAdjoint, GreeksCostLittleOverThePrice)
    {
        // Measured, not asserted (a shared machine): the price, the price
        // with its greeks by adjoint, and with the bumps it took before.
        for (int n : {252, 12})
        {
            const VecerAsianTerms t = asian(true, 100.0, even_fixings(1.0, n));
            VecerAsianSettings bump;
            bump.greeks_by_bumping = true;
            const double price = elapsed_ms([&]
                                            { price_arithmetic_asian_vecer(t, {}, false); });
            const double adjoint = elapsed_ms([&]
                                              { price_arithmetic_asian_vecer(t, {}, true); });
            const double bumped = elapsed_ms([&]
                                             { price_arithmetic_asian_vecer(t, bump, true); });
            std::printf("[vecer adjoint] %d fixings: price %.1f ms, with greeks by adjoint %.1f ms (%.2fx), by bumps "
                        "%.1f ms (%.2fx)\n",
                        n, price, adjoint, adjoint / price, bumped, bumped / price);
        }
    }
} // namespace quantModeling

#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"

namespace quantModeling
{
    TEST(PdeAdjoint, AdapterReportsTheSurfaceBuckets)
    {
        // price_pde_local_vol: vega and rho as before (no risks unless
        // asked); with risk_report, rate, div and one lvol[i,j] per node,
        // summing to the vega.
        const auto vol = smile();
        PdeLocalVolInput in;
        in.surface.K_grid = vol->K_grid();
        in.surface.T_grid = vol->T_grid();
        in.surface.sigma_loc_flat = vol->sigma_loc();
        in.rate = 0.03;
        in.dividend = 0.01;
        in.strike = 105.0;
        in.exercise = "american";
        in.is_call = false;
        in.notional = 3.0;
        const PricingResult plain = price_pde_local_vol(in);
        EXPECT_FALSE(plain.risks);
        in.risk_report = true;
        const PricingResult r = price_pde_local_vol(in);
        ASSERT_TRUE(r.risks);
        EXPECT_EQ(r.npv, plain.npv);
        EXPECT_EQ(*r.greeks.vega, *plain.greeks.vega);
        ASSERT_EQ(r.risks->labels.size(), 2 + vol->sigma_loc().size());
        EXPECT_EQ(r.risks->labels[0], "rate");
        EXPECT_EQ(r.risks->labels[1], "div");
        EXPECT_EQ(r.risks->labels[2 + 7], "lvol[1,2]"); // K-major, 5 expiries
        EXPECT_NEAR(r.risks->values[0], *r.greeks.rho, 1e-12 * std::abs(*r.greeks.rho));
        Real sum = 0.0;
        for (std::size_t k = 2; k < r.risks->values.size(); ++k)
            sum += r.risks->values[k];
        EXPECT_NEAR(sum, *r.greeks.vega, 1e-11 * std::abs(*r.greeks.vega));

        in.surface = {};
        in.vol = 0.25;
        const PricingResult flat = price_pde_local_vol(in);
        ASSERT_TRUE(flat.risks);
        ASSERT_EQ(flat.risks->labels.size(), 3u);
        EXPECT_EQ(flat.risks->labels[2], "vol");
        EXPECT_EQ(flat.risks->values[2], *flat.greeks.vega);
    }
} // namespace quantModeling
