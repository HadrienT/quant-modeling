#include <algorithm>
#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/mlmc.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/engines/mc/numerical_smoothing.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

// Numerical smoothing as the level estimator of multilevel Monte Carlo
// (issue #748; Bayer, Ben Hammouda & Tempone, arxiv-2003.05708).

namespace quantModeling
{
    namespace
    {
        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2026-01-01")};
        }

        enum class Scheme
        {
            Euler,
            MilsteinBeforeDates,
            Milstein,
        };

        // The skewed 5 x 3 surface of qm_mlmc_conditional_bench.
        LocalVolSimModel<Real> skewed(Scheme scheme = Scheme::Euler, double spot = 100.0, Time max_dt = 1.0 / 24.0)
        {
            LocalVolSimModel<Real> m(spot, 0.05, 0.02, {50.0, 80.0, 100.0, 120.0, 200.0}, {0.0, 0.5, 2.0},
                                     {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24, 0.22, 0.16, 0.15, 0.14, 0.10,
                                      0.10, 0.10},
                                     max_dt);
            m.set_milstein_before_dates(scheme == Scheme::MilsteinBeforeDates);
            m.set_milstein(scheme == Scheme::Milstein);
            return m;
        }
        LocalVolSimModel<Real> flat(double vol, double spot = 100.0)
        {
            return LocalVolSimModel<Real>(spot, 0.05, 0.02, {50.0, 100.0, 200.0}, {0.0, 2.0},
                                          std::vector<double>(6, vol), 1.0 / 12.0);
        }

        ScriptedProduct<Real> smoothed(const std::string &script)
        {
            ScriptSettings s;
            s.numerical_smoothing = true;
            return ScriptedProduct<Real>(script, ctx(), s);
        }

        const std::string kDigital = "2027-01-01\n    pays 100 * lastStepDigital(100)\n";
        // A date a month: enough for every mechanism, the daily products are
        // qm_mlmc_numerical_smoothing_bench's.
        std::string monthly(const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-30, 2026-12-15, 1M, US, F)\n" + knock_outs + "2027-01-01\n" + knock_outs +
                   "    pays " + payment + "\n";
        }
        const std::string kUpAndOut = monthly("    knockOutAbove(130)\n", "max(spot() - 100, 0)");
        const std::string kDoubleBarrier =
            monthly("    knockOutBelow(80)\n    knockOutAbove(130)\n", "max(spot() - 100, 0)");
        const std::string kNoTouch = monthly("    knockOutBelow(80)\n    knockOutAbove(130)\n", "100");

        struct Named
        {
            const char *name;
            const std::string &script;
        };
        const std::vector<Named> kProducts = {{"digital", kDigital},
                                              {"up-and-out", kUpAndOut},
                                              {"double barrier", kDoubleBarrier},
                                              {"double no-touch", kNoTouch}};

        struct Moments
        {
            double n = 0, s = 0, s2 = 0;
            void add(double x) { n += 1, s += x, s2 += x * x; }
            double mean() const { return s / n; }
            double variance() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
            double std_error() const { return std::sqrt(variance() / n); }
        };

        /// smoothed - conditioned on the same draws at one level.
        struct Paired
        {
            Moments smooth, conditioned, difference;
        };
        Paired paired_level(const std::string &script, const ISimulationModel<Real> &model, int level, int paths,
                            std::uint64_t stream)
        {
            const ScriptedProduct<Real> cond(script, ctx()), smooth = smoothed(script);
            mlmc_detail::LevelSampler a(cond, model, level, 1), b(smooth, model, level, 1);
            Pcg32 rng(748, stream);
            NormalBoxMuller bm;
            Paired out;
            for (int p = 0; p < paths; ++p)
            {
                for (double &z : a.draws())
                    z = bm(rng);
                b.draws() = a.draws();
                const double x = a.evaluate(), y = b.evaluate();
                out.conditioned.add(x), out.smooth.add(y), out.difference.add(y - x);
            }
            return out;
        }

        /// A smoother alone: the product, its model at one refinement, its
        /// scratch.
        struct Rig
        {
            ScriptedProduct<Real> product;
            std::unique_ptr<ISimulationModel<Real>> model;
            SmoothingPlan plan;
            std::unique_ptr<PathSmoother> smoother;
            Scenario<Real> path;
            std::vector<Real> out;

            Rig(const std::string &script, const ISimulationModel<Real> &base, int nodes = 8)
                : product(smoothed(script)),
                  model(mlmc_detail::at_refinement(base, 1, product, hard_defline(product.defline()))),
                  plan(*product.smoothing_plan())
            {
                plan.nodes = nodes;
                smoother = std::make_unique<PathSmoother>(product.defline(), *model, plan);
                allocate_scenario(path, product.defline(), 1);
            }
            double price(const Scenario<Real> &p)
            {
                product.payoffs(p, out);
                return out.at(0);
            }
            double sample(const std::vector<double> &z)
            {
                return (*smoother)(z, path, [&](const Scenario<Real> &p)
                                   { return price(p); });
            }
            double hard(const std::vector<double> &z)
            {
                model->generate_path(z, path);
                for (std::size_t e = 0; e < path.size(); ++e)
                    fill_hard_monitors(product.defline()[e], path[e]);
                return price(path);
            }
            /// z with its terminal direction replaced by y.
            std::vector<double> along(const std::vector<double> &z, double y) const
            {
                const BrownianLayout l = model->brownian_layout();
                std::vector<double> d(z.size()), r(z.size());
                double own = 0.0;
                for (std::size_t k = 0; k < z.size(); ++k)
                {
                    d[k] = std::sqrt((l.times[k] - (k ? l.times[k - 1] : 0.0)) / l.times.back());
                    own += d[k] * z[k];
                }
                for (std::size_t k = 0; k < z.size(); ++k)
                    r[k] = z[k] + (y - own) * d[k];
                return r;
            }
        };

        std::vector<double> draws(std::size_t n, std::uint64_t stream)
        {
            Pcg32 rng(7480, stream);
            NormalBoxMuller bm;
            std::vector<double> z(n);
            for (double &x : z)
                x = bm(rng);
            return z;
        }
    } // namespace

    // ── the plan ────────────────────────────────────────────────────────────

    TEST(NumericalSmoothing, ThePlanHoldsTheScriptsLevels)
    {
        const SmoothingPlan d = *smoothed(kDigital).smoothing_plan();
        EXPECT_EQ(d.thresholds, (std::vector<SpotThreshold>{{0, 100.0}}));
        EXPECT_TRUE(d.constant_between_roots);
        EXPECT_TRUE(d.knock_outs.empty());

        const ScriptedProduct<Real> ko = smoothed(kDoubleBarrier);
        const SmoothingPlan &k = *ko.smoothing_plan();
        const std::size_t last = ko.defline().size() - 1;
        EXPECT_EQ(k.thresholds, (std::vector<SpotThreshold>{{last, 100.0}}));
        ASSERT_EQ(k.knock_outs.size(), 1u); // one payment: one set, whatever the dates
        EXPECT_EQ(k.knock_outs[0].above.size(), last + 1);
        EXPECT_EQ(k.knock_outs[0].below.size(), last + 1);
        EXPECT_TRUE(k.zero_once_knocked_out);
        EXPECT_FALSE(k.constant_between_roots);
        EXPECT_TRUE(smoothed(kNoTouch).smoothing_plan()->constant_between_roots);

        // Terms, an if, a put, a kink away from the spot itself.
        const SmoothingPlan t = *smoothed("2026-06-30\n    k = 100\n    b = 1.2 * k\n2027-01-01\n"
                                          "    if spot() >= b then pays 5 else pays max(k - spot() / 2, 0) endIf\n")
                                     .smoothing_plan();
        EXPECT_EQ(t.thresholds, (std::vector<SpotThreshold>{{1, 120.0}, {1, 200.0}}));

        // A coupon before the last barriers is lost to the earlier ones only.
        const SmoothingPlan c = *smoothed("2026-06-30\n    knockOutAbove(130)\n    pays 1\n"
                                          "2027-01-01\n    knockOutAbove(120)\n    pays 100\n")
                                     .smoothing_plan();
        ASSERT_EQ(c.knock_outs.size(), 2u);
        EXPECT_EQ(c.knock_outs[0].above, (std::vector<SpotThreshold>{{0, 130.0}}));
        EXPECT_EQ(c.knock_outs[1].above, (std::vector<SpotThreshold>{{0, 130.0}, {1, 120.0}}));
    }

    TEST(NumericalSmoothing, ScriptsWithoutAFewLevelsKnownTodayAreRefused)
    {
        for (const char *script :
             {// a running maximum, an average
              "2026-06-30\n    hi = spot()\n2027-01-01\n    hi = max(hi, spot())\n    pays hi\n",
              "2026-06-30\n    a = spot()\n2027-01-01\n    pays max((a + spot()) / 2 - 100, 0)\n",
              // a rebate, a level on a fixing to come, a continuous barrier
              "2026-06-30\n    knockOutAbove(130, 10)\n2027-01-01\n    pays 100\n",
              "2026-06-30\n    s0 = spot()\n2027-01-01\n    knockOutAbove(1.3 * s0)\n    pays 100\n",
              "2027-01-01\n    pays survivalBelow(130)\n",
              // a barrier written as a flag: a root a date
              "2026-01-30\n    alive = 1\nschedule(2026-02-27, 2026-12-15, 1M, US, F)\n"
              "    if spot() >= 130 then alive = 0 endIf\n2027-01-01\n    if alive = 1 then pays 100 endIf\n"})
            EXPECT_THROW(smoothed(script), InvalidInput) << script;
        ScriptSettings s;
        s.numerical_smoothing = s.fuzzy = true;
        EXPECT_THROW(ScriptedProduct<Real>(kDigital, ctx(), s), InvalidInput);
    }

    TEST(NumericalSmoothing, OnlyMultilevelRunsOfAScriptThatOptsInReadIt)
    {
        const ScriptedProduct<Real> plain(kUpAndOut, ctx());
        EXPECT_EQ(plain.smoothing_plan(), nullptr);
        const ScriptedProduct<Real> opted = smoothed(kUpAndOut);
        PricingSettings s;
        s.mc_paths = 4000;
        s.mc_seed = 3;
        s.mc_device = ComputeDevice::Cpu;
        auto m = skewed(), n = skewed();
        const SimulationMCResult a = simulate_script(plain, m, s, nullptr), b = simulate_script(opted, n, s, nullptr);
        EXPECT_EQ(a.values, b.values);
        EXPECT_EQ(a.std_errors, b.std_errors);
    }

    TEST(NumericalSmoothing, AModelWithoutASpotTangentIsRefused)
    {
        scripting::ScriptModelSpec h;
        h.model = "heston";
        h.spot = 100.0;
        h.rate = 0.05;
        h.heston.v0 = h.heston.theta = 0.04;
        h.heston.kappa = 1.5;
        h.heston.xi = 0.3;
        h.heston.rho = -0.7;
        const auto m = scripting::make_script_model<Real>(h);
        EXPECT_THROW(simulate_mlmc_fixed(smoothed(kDigital), *m, {10, 10}, 1), InvalidInput);
    }

    // ── the path's tangent ──────────────────────────────────────────────────

    TEST(NumericalSmoothing, TheTangentIsThePathsDerivative)
    {
        for (const Scheme scheme : {Scheme::Euler, Scheme::MilsteinBeforeDates, Scheme::Milstein})
        {
            Rig rig(kUpAndOut, skewed(scheme));
            const std::size_t nd = rig.product.defline().size(), dim = rig.model->sim_dim();
            const std::vector<double> z = draws(dim, 1), zero(dim, 0.0);
            std::vector<double> dir(dim), unit = rig.along(zero, 1.0);
            std::vector<double> l(nd), d(nd), up(nd), dn(nd), unused(nd);
            for (const double y : {-2.0, 0.0, 1.5})
            {
                ASSERT_TRUE(rig.model->log_spot_tangent(rig.along(z, y), unit, l, d));
                // generate_path's spots, to rounding over the path's steps.
                rig.model->generate_path(rig.along(z, y), rig.path);
                for (std::size_t e = 0; e < nd; ++e)
                    EXPECT_NEAR(std::exp(l[e]) / rig.path[e].spots[0], 1.0, 1e-13) << e;
                // A central difference: O(h^2) and rounding / h, both ~1e-10
                // at h = 1e-5 on quantities of order 1 (measured: below
                // 1e-9). A node crossed in between adds O(h).
                const double h = 1e-5;
                rig.model->log_spot_tangent(rig.along(z, y + h), unit, up, unused);
                rig.model->log_spot_tangent(rig.along(z, y - h), unit, dn, unused);
                for (std::size_t e = 0; e < nd; ++e)
                    EXPECT_NEAR(d[e], (up[e] - dn[e]) / (2.0 * h), 1e-8) << e << " y " << y;
            }
        }
    }

    // ── one bridge ──────────────────────────────────────────────────────────

    TEST(NumericalSmoothing, GivenTheBridgeTheSampleAveragesToTheHardPayoffWhateverTheNodes)
    {
        // The estimator's claim without Monte Carlo: on one bridge, the
        // sample averaged over y is the hard payoff averaged over y. Both
        // averages by the same 64 Gauss-Legendre nodes between the sample's
        // own roots, which integrate the control (a polynomial of degree 7
        // at most) exactly, so they agree to rounding: 1e-10 on payoffs of
        // 100 over a few hundred path evaluations.
        //
        // Two nodes a piece leave the rule far off; a plan whose levels are
        // missing integrates straight over the jumps. The correction must
        // absorb both.
        std::vector<double> x(64), w(64);
        gauss_legendre_rule(64, x.data(), w.data());
        double worst_rule = 0.0, worst_wrong_plan = 0.0;
        for (const Named &p : kProducts)
            for (const int variant : {2, 8, 0}) // the nodes; 0: 8 nodes, no level
            {
                Rig rig(p.script, skewed(Scheme::Euler, 100.0, 1.0 / 12.0), variant == 0 ? 8 : variant);
                if (variant == 0)
                {
                    rig.plan.thresholds.clear();
                    rig.plan.knock_outs.clear();
                }
                for (std::uint64_t stream = 1; stream <= 10; ++stream)
                {
                    const std::vector<double> z = draws(rig.model->sim_dim(), stream);
                    rig.sample(z);
                    const std::vector<double> cuts = rig.smoother->cuts();
                    double hard = 0.0, sample = 0.0;
                    for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                    {
                        const double a = norm_cdf(cuts[i]), b = norm_cdf(cuts[i + 1]);
                        if (!(b - a > 1e-12))
                            continue;
                        for (std::size_t j = 0; j < x.size(); ++j)
                        {
                            const double k = 0.5 * (b - a) * w[j];
                            const auto zy = rig.along(z, inverse_normal_cdf(0.5 * (a + b) + 0.5 * (b - a) * x[j]));
                            hard += k * rig.hard(zy);
                            sample += k * rig.sample(zy);
                        }
                    }
                    EXPECT_NEAR(sample, hard, 1e-10) << p.name << ", variant " << variant << ", bridge " << stream;
                    double &worst = variant == 0 ? worst_wrong_plan : worst_rule;
                    worst = std::max(worst, std::fabs(rig.smoother->rule() - hard));
                }
            }
        // The test would see a missing correction.
        EXPECT_GT(worst_rule, 1e-3);
        EXPECT_GT(worst_wrong_plan, 0.1);
    }

    TEST(NumericalSmoothing, EightNodesLeaveTheRulesErrorTheStudyMeasured)
    {
        // WP 26 "§ #374 lead 1": 8 nodes are +3.0e-6 off on average and 6e-5
        // root-mean-square on the up-and-out, daily; the digital's pieces
        // are constant, so one node is exact.
        Rig eight(kUpAndOut, skewed()), many(kUpAndOut, skewed(), 64), digital(kDigital, skewed());
        Moments error;
        for (std::uint64_t s = 0; s < 500; ++s)
        {
            const std::vector<double> z = draws(eight.model->sim_dim(), s);
            eight.sample(z), many.sample(z);
            error.add(eight.smoother->rule() - many.smoother->rule());
            const double sample = digital.sample(z);
            EXPECT_NEAR(sample, digital.smoother->rule(), 1e-12);
        }
        EXPECT_LT(std::sqrt(error.s2 / error.n), 2e-4);
    }

    TEST(NumericalSmoothing, RootsAreWhereThePayoffJumps)
    {
        Rig rig(kNoTouch, skewed());
        int inside = 0;
        for (std::uint64_t stream = 0; stream < 60; ++stream)
        {
            const std::vector<double> z = draws(rig.model->sim_dim(), stream);
            rig.sample(z);
            const std::vector<double> cuts = rig.smoother->cuts();
            ASSERT_EQ(cuts.size(), 4u); // the ends and the two barriers
            EXPECT_TRUE(std::is_sorted(cuts.begin(), cuts.end()));
            const double alive = 100.0 * std::exp(-0.05 * rig.product.timeline().back());
            if (rig.smoother->rule() == 0.0)
                continue; // the corridor is empty: the roots have crossed
            ++inside;
            // The Newton leaves ~1e-12, checked at 1e-9.
            EXPECT_EQ(rig.hard(rig.along(z, cuts[1] - 1e-9)), 0.0) << stream;
            EXPECT_NEAR(rig.hard(rig.along(z, cuts[1] + 1e-9)), alive, 1e-10) << stream;
            EXPECT_NEAR(rig.hard(rig.along(z, cuts[2] - 1e-9)), alive, 1e-10) << stream;
            EXPECT_EQ(rig.hard(rig.along(z, cuts[2] + 1e-9)), 0.0) << stream;
        }
        EXPECT_GT(inside, 20);
    }

    TEST(NumericalSmoothing, PathEvaluationsDoNotGrowWithTheDates)
    {
        // WP 26 "§ #374 lead 1" counted 9 evaluations for the digital and 17
        // for the up-and-out; here one more each for the correction, and two
        // for the piece below the strike.
        const auto evaluations = [](const std::string &script)
        {
            Rig rig(script, skewed());
            for (std::uint64_t s = 0; s < 400; ++s)
                rig.sample(draws(rig.model->sim_dim(), s));
            return rig.smoother->work().evaluations();
        };
        const double once = evaluations("2027-01-01\n    knockOutAbove(130)\n    pays max(spot() - 100, 0)\n");
        const double monthly_dates = evaluations(kUpAndOut);
        EXPECT_LT(evaluations(kDigital), 10.0);
        EXPECT_LT(monthly_dates, 20.0);
        EXPECT_LT(monthly_dates, once + 2.0);
    }

    // ── levels ──────────────────────────────────────────────────────────────

    TEST(NumericalSmoothing, EveryLevelAndTheSumAreTheConditionedWritings)
    {
        // Two standard errors of the paired difference (issue #748's
        // criterion), on one seed fixed beforehand. 40 comparisons: under
        // the null 4.6 % of them pass 2, so the count is bounded by the
        // binomial's 99.9 % quantile (7) and none may pass 4 (6e-5 each).
        // Each product, scheme and level draws its own stream.
        // qm_mlmc_numerical_smoothing_bench compares more finely.
        int beyond = 0, n = 0;
        std::uint64_t stream = 100;
        const auto check = [&](double z, const std::string &what)
        {
            ++n;
            beyond += std::fabs(z) > 2.0;
            EXPECT_LT(std::fabs(z), 4.0) << what;
        };
        for (const Scheme scheme : {Scheme::Euler, Scheme::MilsteinBeforeDates})
            for (const Named &p : kProducts)
            {
                const auto model = skewed(scheme, 100.0, 1.0 / 12.0);
                double sum = 0.0, var = 0.0;
                for (int l = 0; l <= 3; ++l)
                {
                    const Paired r = paired_level(p.script, model, l, l == 0 ? 20000 : 6000, ++stream);
                    const double se = r.difference.std_error();
                    sum += r.difference.mean(), var += se * se;
                    check(r.difference.mean() / se, std::string(p.name) + " level " + std::to_string(l));
                }
                check(sum / std::sqrt(var), std::string(p.name) + " sum");
            }
        EXPECT_EQ(n, 40);
        EXPECT_LE(beyond, 7);
    }

    TEST(NumericalSmoothing, CorrectionsDecayAtTheRateOfASmoothPayoff)
    {
        // Theorem 3.7: V_l = O(dt_l) with Euler; Milstein's strong order one
        // gives dt_l^2 (Remark 3.10). #748's thresholds. The digital's only
        // date is the last, so "before dates" is Milstein but for one step.
        for (const std::string *script : {&kDigital, &kUpAndOut})
            for (const Scheme scheme : {Scheme::Euler, Scheme::MilsteinBeforeDates})
            {
                const auto model = skewed(scheme, 100.0, 1.0 / 12.0);
                const MlmcResult r = simulate_mlmc_fixed(smoothed(*script), model, {1000, 4000, 4000, 4000, 4000}, 11);
                EXPECT_GE(r.beta, scheme == Scheme::Euler ? 0.9 : 1.8) << *script << r.diagnostics;
            }
    }

    TEST(NumericalSmoothing, TheAdaptiveRunsAgreeWithTheConditionedOnes)
    {
        const auto model = skewed();
        const ScriptedProduct<Real> cond(kDigital, ctx()), smooth = smoothed(kDigital);
        MlqmcSettings q;
        q.eps = 0.06;
        ThreadPool pool;
        pool.start(3);
        const MlmcResult a = simulate_mlqmc(cond, model, q), b = simulate_mlqmc(smooth, model, q);
        const MlmcResult parallel = simulate_mlqmc(smooth, model, q, &pool);
        // eps is each run's root-mean-square error: 3 of their combination.
        EXPECT_NEAR(a.value, b.value, 3.0 * std::hypot(q.eps, q.eps)) << b.diagnostics;
        EXPECT_EQ(b.value, parallel.value); // the same bits on any pool
        EXPECT_EQ(b.total_cost(), parallel.total_cost());
        // Level 0's variance per point falls from 10 to 0.13: far fewer of
        // them (512 against 16,384 at eps 0.03). Not the whole run's cost:
        // the finest level's is set by the bias test, which wants its mean
        // resolved whatever the target leaves to the variance.
        EXPECT_LT(b.levels[0].n, a.levels[0].n / 8);

        MlmcSettings s;
        s.eps = 0.1;
        const MlmcResult c = simulate_mlmc(smooth, model, s);
        EXPECT_NEAR(c.value, a.value, 3.0 * std::hypot(s.eps, q.eps)) << c.diagnostics;
        // The cost is the steps measured, several paths a sample.
        EXPECT_GT(c.levels[0].cost, 5.0 * 24.0);
    }

    TEST(NumericalSmoothing, TheScriptRouteRunsItOnTheCpu)
    {
        // Through simulate_script: an explicit GPU is refused (the device
        // has no smoothed level yet, #748), Auto prices on the CPU.
        const ScriptedProduct<Real> smooth = smoothed(kDigital);
        PricingSettings s;
        s.mc_mlmc_eps = 0.2;
        s.mc_seed = 2;
        s.mc_device = ComputeDevice::Gpu;
        auto model = skewed(Scheme::Euler, 100.0, 1.0 / 12.0);
        EXPECT_ANY_THROW(simulate_script(smooth, model, s, nullptr));
        s.mc_device = ComputeDevice::Auto;
        const SimulationMCResult r = simulate_script(smooth, model, s, nullptr);
        EXPECT_EQ(r.device, "cpu");
        const ScriptedProduct<Real> cond(kDigital, ctx());
        s.mc_device = ComputeDevice::Cpu;
        const SimulationMCResult c = simulate_script(cond, model, s, nullptr);
        // Each within its root-mean-square target: 3 of their combination.
        EXPECT_NEAR(r.npv(), c.npv(), 3.0 * std::hypot(0.2, 0.2));
    }

    // ── edges ───────────────────────────────────────────────────────────────

    namespace
    {
        /// smoothed - conditioned at levels 0 and 1, in standard errors and
        /// (degenerate cases: no variance at all) up to rounding.
        void expect_unbiased(const std::string &script, const ISimulationModel<Real> &model, const char *what,
                             double rounding = 1e-11)
        {
            for (int l = 0; l <= 1; ++l)
            {
                const Paired r = paired_level(script, model, l, 10000, 500 + static_cast<std::uint64_t>(l));
                EXPECT_TRUE(std::isfinite(r.smooth.mean())) << what;
                // Four standard errors: a chance in 16,000 a comparison.
                EXPECT_NEAR(r.difference.mean(), 0.0, 4.0 * r.difference.std_error() + rounding) << what << " level " << l;
            }
        }
    } // namespace

    TEST(NumericalSmoothing, NoRootInTheRange)
    {
        // Barriers and strike no path reaches: the plain forward, one piece
        // from end to end.
        expect_unbiased(monthly("    knockOutBelow(0.0001)\n    knockOutAbove(1000000)\n", "max(spot() - 0.001, 0)"),
                        skewed(), "far levels");
        expect_unbiased("2027-01-01\n    pays 100 * lastStepDigital(100000)\n", skewed(), "far digital");
    }

    TEST(NumericalSmoothing, ABarrierBreachedWhateverTheDirection)
    {
        // Spot 100, knocked out above 40 or below 400: dead on every path
        // the direction can draw, the sample exactly 0.
        for (const std::string &ko : {std::string("    knockOutAbove(20)\n"), std::string("    knockOutBelow(600)\n")})
        {
            Rig rig("2026-01-05\n" + ko + monthly(ko, "100"), skewed());
            for (std::uint64_t s = 0; s < 50; ++s)
                EXPECT_EQ(rig.sample(draws(rig.model->sim_dim(), s)), 0.0) << ko;
            // One root search at most: the end of the range settles it.
            EXPECT_LT(rig.smoother->work().evaluations(), 8.0);
        }
    }

    TEST(NumericalSmoothing, AStrikeBeyondTheBarrierPaysNothing)
    {
        Rig rig(monthly("    knockOutAbove(130)\n", "max(spot() - 140, 0)"), skewed());
        for (std::uint64_t s = 0; s < 200; ++s)
            EXPECT_EQ(rig.sample(draws(rig.model->sim_dim(), s)), 0.0);
    }

    TEST(NumericalSmoothing, CorridorsThatCross)
    {
        // Barriers one path in many survives: the roots cross on most.
        expect_unbiased(monthly("    knockOutBelow(97)\n    knockOutAbove(108)\n", "max(spot() - 100, 0)"), skewed(),
                        "narrow corridor");
    }

    TEST(NumericalSmoothing, VerySmallVolatility)
    {
        // The forward at one year is 103.05: a vol of 1e-4 puts the strike at
        // the money forward 0.5 sd away, the floor (1e-6) puts every other
        // level thousands of sd away.
        const std::string atm = "2027-01-01\n    pays 100 * lastStepDigital(103.05)\n";
        // ln S carries ~1e-15 of rounding, 1e-11 of the year's sd: 100 phi(0)
        // times that on the digital.
        expect_unbiased(atm, flat(1e-4), "vol 1e-4, at the money", 4e-10);
        for (const double vol : {1e-4, 1e-6})
        {
            expect_unbiased(kUpAndOut, flat(vol), "up-and-out");
            expect_unbiased(kNoTouch, flat(vol), "no-touch");
            Rig rig(kNoTouch, flat(vol));
            EXPECT_NEAR(rig.sample(draws(rig.model->sim_dim(), 1)), 100.0 * std::exp(-0.05 * rig.product.timeline().back()),
                        1e-10);
        }
    }

    TEST(NumericalSmoothing, TheSpotOnTheBarrier)
    {
        expect_unbiased(kUpAndOut, skewed(Scheme::Euler, 130.0), "spot on the upper barrier");
        expect_unbiased(kNoTouch, skewed(Scheme::MilsteinBeforeDates, 80.0), "spot on the lower barrier");
    }

    TEST(NumericalSmoothing, SeveralPaymentDates)
    {
        // Two barrier sets, a payment before any barrier.
        expect_unbiased("2026-03-31\n    pays 2\n2026-06-30\n    knockOutAbove(120)\n    pays 10\n"
                        "2027-01-01\n    knockOutBelow(80)\n    pays 100\n",
                        skewed(), "coupons");
    }
} // namespace quantModeling
