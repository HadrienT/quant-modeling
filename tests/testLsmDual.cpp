// Issue #488: the dual (upper) bound of the Longstaff-Schwartz rule
// (Andersen & Broadie 2004, engines/mc/lsm_dual.hpp) and the exercise
// frequency's extrapolation, on Longstaff & Schwartz 2001's puts (K = 40,
// r = 6 %, 50 exercise dates a year).
//
// The dual bounds the Bermudan the script writes: its oracle is the exact
// Bermudan (tests/support/bermudan_put.hpp), the American's is ALO's
// collocation (tests/support/american_put_alo.hpp). The full grid's figures
// come from benchmarks/lsm_dual.cpp (qm_lsm_dual_bench).

#include <gtest/gtest.h>

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/lsm_dual.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "support/american_put_alo.hpp"
#include "support/bermudan_put.hpp"
#include "support/library_product.hpp"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr double K = 40.0, r = 0.06;

        scripting::ScriptModelSpec bs(double S, double vol)
        {
            return library_test::black_scholes(S, r, 0.0, vol);
        }

        double american(double S, double vol, double T)
        {
            test_support::AmericanPutAlo o{K, r, 0.0, vol};
            o.n = 32;
            o.h = 1.0 / o.n;
            return o.price(S, T);
        }

        double european_put(double S, double vol, double T)
        {
            const double d1 = (std::log(S / K) + (r + 0.5 * vol * vol) * T) / (vol * std::sqrt(T));
            const double d2 = d1 - vol * std::sqrt(T);
            const auto N = [](double x)
            { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
            return K * std::exp(-r * T) * N(-d2) - S * N(-d1);
        }

        /// A Bermudan put (or the issuer's side of one) with its rule fitted
        /// and its price on fresh paths.
        struct Fitted
        {
            ValuationContext ctx{test_support::bermudan_valuation(), &test_support::BermudanDays::instance()};
            ScriptedProduct<Real> product;
            std::unique_ptr<ISimulationModel<Real>> model;
            SimulationMCResult priced;

            Fitted(const scripting::ScriptModelSpec &spec, double T, int dates, ThreadPool *pool,
                   const LsmSettings &lsm = {}, bool holder = true, int paths = 100000)
                : product(test_support::bermudan_put_script(K, T, dates, holder), ctx, {}),
                  model(scripting::make_script_model<Real>(spec))
            {
                fit_exercise_policy(product, *model, paths, 1, lsm, pool);
                PricingSettings s;
                s.mc_paths = paths;
                s.mc_seed = 1;
                s.mc_device = ComputeDevice::Cpu;
                priced = simulate_script(product, *model, s, pool);
            }

            LsmDualBound dual(int outer, int inner, ThreadPool *pool, bool skip = true)
            {
                LsmDualSettings ds;
                ds.outer_paths = outer;
                ds.inner_paths = inner;
                ds.skip_unchanged = skip;
                return lsm_dual_bound(product, *model, ds, 1, pool);
            }
        };

        struct Pool
        {
            ThreadPool pool;
            explicit Pool(std::size_t workers) { pool.start(workers); }
        };
    } // namespace

    // ── The Bermudan oracle ──────────────────────────────────────────────────

    // One date is the European; more dates converge to the American from
    // below at order one in the spacing, and the exercise-frequency
    // Richardson extrapolation removes that gap -- on the exact Bermudans.
    // On the LSM prices it does not (benchmarks/lsm_dual.cpp, 20 rows): the
    // regressed rule's own shortfall does not fall with more dates (at 100
    // dates a year the LSM is further below the American than at 50 on 12
    // of the 20 rows), so 2 V(100) - V(50) is within 2 s.e. of the American
    // on 12 rows only (worst 4.1 s.e.).
    TEST(BermudanPutOracle, OneDateIsTheEuropeanAndMoreDatesConvergeToTheAmerican)
    {
        for (const double vol : {0.2, 0.4})
            for (const double T : {1.0, 2.0})
            {
                EXPECT_NEAR(test_support::bermudan_put_value(36.0, K, r, vol, T, 1), european_put(36.0, vol, T), 1e-12);
                // Converged in its grid: twice the points, the same value
                // (measured differences below 1e-6).
                const int n50 = static_cast<int>(50 * T);
                EXPECT_NEAR(test_support::bermudan_put_value(36.0, K, r, vol, T, n50),
                            test_support::bermudan_put_value(36.0, K, r, vol, T, n50, 48), 1e-5);
                const double A = american(36.0, vol, T);
                double previous = 0.0, previous_gap = 0.0;
                for (const int per_year : {25, 50, 100, 200})
                {
                    const double v = test_support::bermudan_put_value(36.0, K, r, vol, T,
                                                                      static_cast<int>(per_year * T));
                    EXPECT_GT(v, previous);
                    EXPECT_LT(v, A);
                    if (previous_gap > 0.0)
                    {
                        // Order one: the gap halves with the spacing (measured
                        // ratios 1.985 to 2.001), so that the Richardson
                        // extrapolation 2 V(2n) - V(n) leaves at most 1.5 % of
                        // it (1.3e-4 at 25 -> 50 dates a year, 5e-6 at
                        // 100 -> 200).
                        const double ratio = previous_gap / (A - v);
                        EXPECT_GT(ratio, 1.95) << "vol " << vol << " T " << T << " " << per_year;
                        EXPECT_LT(ratio, 2.05) << "vol " << vol << " T " << T << " " << per_year;
                        EXPECT_LT(std::abs(2.0 * v - previous - A), 0.025 * (A - v))
                            << "vol " << vol << " T " << T << " " << per_year;
                    }
                    if (previous > 0.0)
                        std::cout << "[oracle] vol " << vol << " T " << T << " " << per_year
                                  << "/yr: American - Bermudan " << A - v << ", ratio " << previous_gap / (A - v)
                                  << ", Richardson 2V(2n) - V(n) - American " << 2.0 * v - previous - A << "\n";
                    previous = v;
                    previous_gap = A - v;
                }
            }
    }

    // ── The dual bound ───────────────────────────────────────────────────────

    // On three rows of LS Table 1 (in, at and out of the money), the LSM
    // price and the upper bound bracket the exact Bermudan, and the gap is
    // non-negative path by path (the rule's own stopping date contributes 0).
    TEST(LsmDual, BracketsTheBermudan)
    {
        Pool workers(3);
        for (const double S : {36.0, 40.0, 44.0})
        {
            Fitted f(bs(S, 0.2), 1.0, 50, &workers.pool);
            const LsmDualBound d = f.dual(500, 500, &workers.pool);
            const double berm = test_support::bermudan_put_value(S, K, r, 0.2, 1.0, 50);
            const double lower = f.priced.npv(), upper = lower + d.gap;
            const double se = f.priced.std_error(), upper_se = std::hypot(se, d.gap_std_error);
            std::cout << "[dual] S " << S << ": lower " << lower << " +- " << se << ", Bermudan " << berm
                      << ", upper " << upper << " +- " << upper_se << ", gap " << d.gap << " +- " << d.gap_std_error
                      << ", American " << american(S, 0.2, 1.0) << ", " << d.sub_paths << " sub-paths, " << d.seconds
                      << " s\n";
            EXPECT_GE(d.gap, 0.0);
            EXPECT_LT(lower - 3.0 * se, berm);
            EXPECT_GT(upper + 3.0 * upper_se, berm);
            // The issue's acceptance: the bracket holds the American too (on
            // all 20 rows of the benchmark, 1000 x 500 paths), the gap being
            // wider than the Bermudan's shortfall (0.003 to 0.009).
            EXPECT_GT(upper + 3.0 * upper_se, american(S, 0.2, 1.0));
            // The dual of the outer paths alone (wider: the rule's payoff
            // noise) is a bound of the same Bermudan.
            EXPECT_GT(d.dual + 3.0 * d.dual_std_error, berm);
            EXPECT_NEAR(d.primal, lower, 3.0 * std::hypot(d.primal_std_error, se));
        }
    }

    // The gap is the noise of the sub-simulations (their maximum is biased
    // up) and the rule's shortfall: more sub-paths shrink it.
    TEST(LsmDual, GapShrinksWithTheSubSimulations)
    {
        Pool workers(3);
        Fitted f(bs(36.0, 0.2), 1.0, 50, &workers.pool);
        const LsmDualBound coarse = f.dual(300, 100, &workers.pool);
        const LsmDualBound fine = f.dual(300, 800, &workers.pool);
        std::cout << "[dual] gap: 100 sub-paths " << coarse.gap << " +- " << coarse.gap_std_error << ", 800 "
                  << fine.gap << " +- " << fine.gap_std_error << "\n";
        EXPECT_LT(fine.gap + 3.0 * std::hypot(coarse.gap_std_error, fine.gap_std_error), coarse.gap);
    }

    // A poorer rule (a straight line in the moneyness fitted on 1000 pilot
    // paths, against the default cubic on 100 000) has a wider gap.
    TEST(LsmDual, GapShrinksAsTheRuleImproves)
    {
        Pool workers(3);
        LsmSettings poor;
        poor.degree = 1;
        poor.pilot_paths = 1000;
        Fitted rough(bs(36.0, 0.2), 1.0, 50, &workers.pool, poor);
        Fitted good(bs(36.0, 0.2), 1.0, 50, &workers.pool);
        const LsmDualBound a = rough.dual(400, 400, &workers.pool);
        const LsmDualBound b = good.dual(400, 400, &workers.pool);
        std::cout << "[dual] degree 1 / 1000 pilot paths: price " << rough.priced.npv() << ", gap " << a.gap
                  << " +- " << a.gap_std_error << "; degree 3 / 100000: price " << good.priced.npv() << ", gap "
                  << b.gap << " +- " << b.gap_std_error << "\n";
        EXPECT_LT(rough.priced.npv(), good.priced.npv());
        EXPECT_LT(b.gap + 3.0 * std::hypot(a.gap_std_error, b.gap_std_error), a.gap);
    }

    // The dates where exercising changes nothing (out of the money) leave
    // the maximum: a lower bound, still above the Bermudan, at less cost.
    TEST(LsmDual, LeavingOutTheDatesWhereExercisingChangesNothingTightensTheBound)
    {
        Pool workers(3);
        Fitted f(bs(40.0, 0.2), 1.0, 50, &workers.pool);
        const LsmDualBound all = f.dual(300, 200, &workers.pool, false);
        const LsmDualBound kept = f.dual(300, 200, &workers.pool, true);
        EXPECT_LE(kept.gap, all.gap);
        EXPECT_LT(kept.sub_paths, all.sub_paths);
        const double berm = test_support::bermudan_put_value(40.0, K, r, 0.2, 1.0, 50);
        EXPECT_GT(f.priced.npv() + kept.gap + 3.0 * std::hypot(f.priced.std_error(), kept.gap_std_error), berm);
    }

    // The issuer's side: call() on the negated put. The rule's value is an
    // upper bound of minus the Bermudan, the dual a lower one, the gap the
    // holder's mirrored.
    TEST(LsmDual, IssuerCallIsBracketedFromTheOtherSide)
    {
        Pool workers(3);
        Fitted f(bs(36.0, 0.2), 1.0, 50, &workers.pool, {}, false);
        const LsmDualBound d = f.dual(400, 400, &workers.pool);
        const double target = -test_support::bermudan_put_value(36.0, K, r, 0.2, 1.0, 50);
        const double se = f.priced.std_error();
        std::cout << "[dual] issuer: rule " << f.priced.npv() << " +- " << se << ", minus the Bermudan " << target
                  << ", gap " << d.gap << " +- " << d.gap_std_error << "\n";
        EXPECT_TRUE(d.issuer);
        EXPECT_LE(d.gap, 0.0);
        EXPECT_GT(f.priced.npv() + 3.0 * se, target);
        EXPECT_LT(f.priced.npv() + d.gap - 3.0 * std::hypot(se, d.gap_std_error), target);
    }

    // Each outer path is its own: the same bits on any number of threads.
    TEST(LsmDual, SameBitsOnAnyNumberOfThreads)
    {
        Pool workers(3);
        Fitted f(bs(38.0, 0.4), 1.0, 50, nullptr, {}, true, 20000);
        const LsmDualBound one = f.dual(64, 40, nullptr);
        const LsmDualBound four = f.dual(64, 40, &workers.pool);
        EXPECT_EQ(one.dual, four.dual);
        EXPECT_EQ(one.gap, four.gap);
        EXPECT_EQ(one.primal, four.primal);
        EXPECT_EQ(one.sub_paths, four.sub_paths);
    }

    // A model stepping on a grid of its own (Heston, several draws a step):
    // the sub-simulations keep the path's past through its draw layout.
    TEST(LsmDual, RunsOnAModelWithItsOwnSteps)
    {
        scripting::ScriptModelSpec spec = bs(36.0, 0.2);
        spec.model = "heston";
        spec.heston.v0 = 0.04;
        spec.heston.kappa = 2.0;
        spec.heston.theta = 0.04;
        spec.heston.xi = 0.3;
        spec.heston.rho = -0.7;
        spec.max_dt = 1.0 / 100.0;
        Pool workers(3);
        Fitted f(spec, 1.0, 25, &workers.pool, {}, true, 20000);
        const LsmDualBound d = f.dual(100, 100, &workers.pool);
        EXPECT_GE(d.gap, 0.0);
        EXPECT_NEAR(d.primal, f.priced.npv(), 3.0 * std::hypot(d.primal_std_error, f.priced.std_error()));
    }

    // A model that does not lay its draws out in time cannot branch a path.
    TEST(LsmDual, RefusesAModelWithoutADrawLayout)
    {
        scripting::ScriptModelSpec spec = bs(36.0, 0.2);
        spec.model = "rough_bergomi";
        spec.xi_times = {0.5, 1.0, 2.0};
        spec.xi_values = {0.04, 0.04, 0.04};
        spec.rb_eta = 1.5;
        spec.rb_rho = -0.7;
        spec.rb_H = 0.1;
        Fitted f(spec, 1.0, 10, nullptr, {}, true, 2000);
        EXPECT_THROW(f.dual(10, 10, nullptr), InvalidInput);
    }

    // The script route: off by default (no bound, the same price to the bit);
    // on request, the bound next to the price, on the site's american-put.
    TEST(LsmDual, ScriptRouteIsOptIn)
    {
        const auto sheet = library_test::rendered("american_put_k40_s36_1y");
        const auto route = library_test::route(sheet, bs(36.0, 0.2));
        PricingSettings settings = library_test::paths(50000, 1);
        settings.mc_device = ComputeDevice::Cpu;
        settings.mc_threads = 4;
        const PricingResult plain = price_by_script(route, settings, false);
        EXPECT_FALSE(plain.dual_bound.has_value());
        settings.lsm_dual_paths = 300;
        settings.lsm_dual_inner_paths = 200;
        const PricingResult bounded = price_by_script(route, settings, false);
        EXPECT_EQ(bounded.npv, plain.npv);
        EXPECT_EQ(bounded.mc_std_error, plain.mc_std_error);
        ASSERT_TRUE(bounded.dual_bound.has_value());
        ASSERT_TRUE(bounded.dual_bound_std_error.has_value());
        EXPECT_GE(*bounded.dual_bound, bounded.npv);
        EXPECT_GT(*bounded.dual_bound_std_error, bounded.mc_std_error);
        EXPECT_NE(bounded.diagnostics.find("dual bound"), std::string::npos) << bounded.diagnostics;
        // The weekly Bermudan's value lies in the bracket.
        std::vector<double> times = library_test::event_times(sheet.script, sheet.valuation);
        times.erase(times.begin());   // today: the strike's fixing, not an exercise date
        ASSERT_EQ(times.size(), 52u); // 51 weeks, and the maturity
        const double berm = test_support::bermudan_put_value(36.0, K, r, 0.2, times);
        std::cout << "[dual] american-put on the route: " << bounded.npv << " +- " << bounded.mc_std_error
                  << ", upper " << *bounded.dual_bound << " +- " << *bounded.dual_bound_std_error << ", Bermudan "
                  << berm << "\n";
        EXPECT_LT(bounded.npv - 3.0 * bounded.mc_std_error, berm);
        EXPECT_GT(*bounded.dual_bound + 3.0 * *bounded.dual_bound_std_error, berm);
    }

} // namespace quantModeling
