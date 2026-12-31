#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/parser.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/bermudan_put.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using scripting::make_script_model;
        using scripting::ScriptModelSpec;

        const Date kToday = Date::from_iso("2024-06-03");

        ValuationContext ctx()
        {
            return ValuationContext{kToday};
        }

        ScriptModelSpec black_scholes(double spot, double rate, double vol, double dividend = 0.0)
        {
            ScriptModelSpec s;
            s.spot = spot;
            s.rate = rate;
            s.vol = vol;
            s.dividend = dividend;
            return s;
        }

        struct Priced
        {
            SimulationMCResult mc;
            LsmReport lsm;
        };

        Priced price(const std::string &script, const ScriptModelSpec &spec, int paths = 100000)
        {
            ScriptedProduct<Real> product(script, ctx());
            auto model = make_script_model<Real>(spec);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 7;
            Priced out;
            out.lsm = fit_exercise_policy(product, *model, paths, 7);
            out.mc = simulate<Real>(product, *model, s);
            return out;
        }

        /// Every `step` days from the day after today to `last` (inclusive).
        std::vector<Date> dates_every(int step, int count)
        {
            std::vector<Date> out;
            for (int i = 1; i <= count; ++i)
                out.push_back(kToday + step * i);
            return out;
        }

        std::string date_line(const std::vector<Date> &dates)
        {
            std::string line;
            for (const Date &d : dates)
                line += d.to_iso() + " ";
            return line;
        }

        /// Bermudan put on a CRR tree, exercisable only at `times` — the
        /// reference the regression must approach from below.
        double bermudan_put_tree(double S, double K, double r, double vol, const std::vector<double> &times,
                                 int steps)
        {
            const double T = times.back(), dt = T / steps;
            const double u = std::exp(vol * std::sqrt(dt)), d = 1.0 / u;
            const double p = (std::exp(r * dt) - d) / (u - d), disc = std::exp(-r * dt);
            std::vector<bool> exercisable(static_cast<std::size_t>(steps + 1), false);
            for (const double t : times)
                exercisable[static_cast<std::size_t>(std::lround(t / dt))] = true;
            std::vector<double> v(static_cast<std::size_t>(steps + 1));
            for (int j = 0; j <= steps; ++j)
                v[static_cast<std::size_t>(j)] = std::max(K - S * std::pow(u, j) * std::pow(d, steps - j), 0.0);
            for (int n = steps - 1; n >= 0; --n)
                for (int j = 0; j <= n; ++j)
                {
                    const auto J = static_cast<std::size_t>(j);
                    double cont = disc * (p * v[J + 1] + (1 - p) * v[J]);
                    if (exercisable[static_cast<std::size_t>(n)])
                        cont = std::max(cont, K - S * std::pow(u, j) * std::pow(d, n - j));
                    v[J] = cont;
                }
            return v[0];
        }

        double bs(bool call, double S, double K, double T, double r, double q, double vol)
        {
            const double sd = vol * std::sqrt(T);
            const double d1 = (std::log(S / K) + (r - q) * T + 0.5 * sd * sd) / sd, d2 = d1 - sd;
            return call ? S * std::exp(-q * T) * norm_cdf(d1) - K * std::exp(-r * T) * norm_cdf(d2)
                        : K * std::exp(-r * T) * norm_cdf(-d2) - S * std::exp(-q * T) * norm_cdf(-d1);
        }
    } // namespace

    TEST(Lsm, ParsesExerciseAndCallAsConditions)
    {
        EXPECT_NO_THROW(scripting::parse_script("2025-01-02\n    if exercise(spot(), spot()*spot()) then\n"
                                                "        pays 1\n    endIf\n"));
        EXPECT_NO_THROW(scripting::parse_script("2025-01-02\n    if not call() then\n        pays 1\n    endIf\n"));
        // A script with both rights is refused: one side decides.
        EXPECT_THROW(ScriptedProduct<Real>("2025-01-02\n    if exercise() then\n        pays 1\n    endIf\n"
                                           "2025-02-03\n    if call() then\n        pays 1\n    endIf\n",
                                           ctx()),
                     InvalidInput);
    }

    TEST(Lsm, PricingWithoutAFittedRuleIsAnError)
    {
        ScriptedProduct<Real> product("2025-06-03\n    if exercise() then\n        pays 1\n    endIf\n", ctx());
        auto model = make_script_model<Real>(black_scholes(100, 0.02, 0.2));
        PricingSettings s;
        s.mc_paths = 100;
        EXPECT_THROW(simulate<Real>(product, *model, s), InvalidInput);
    }

    TEST(Lsm, BermudanPutApproachesTheTreeFromBelow)
    {
        // Longstaff & Schwartz (2001), table 1: S = 36, K = 40, r = 6 %,
        // sigma = 20 %, one year; here every two weeks. As they advise, the
        // exercise value is a regressor: with spot() alone the rule is 5
        // cents short, with the payoff too, under one.
        const std::vector<Date> dates = dates_every(14, 26);
        const std::string script = date_line(dates) + "\n    if exercise(max(40 - spot(), 0), spot()) then\n"
                                                      "        pays max(40 - spot(), 0)\n    endIf\n";
        const Priced r = price(script, black_scholes(36.0, 0.06, 0.2), 200000);
        std::vector<double> times;
        for (const Date &d : dates)
            times.push_back((d - kToday) / 365.0);
        const double tree = bermudan_put_tree(36.0, 40.0, 0.06, 0.2, times, 26 * 60);
        const double se = r.mc.std_error();
        EXPECT_LT(r.mc.npv(), tree + 3.0 * se);                                           // a lower bound, up to noise
        EXPECT_GT(r.mc.npv(), tree - 0.005);                                              // measured -0.0001 since the rank-truncated fit (WP 26 §16; -0.0005 after issue #228, -0.0048 before)
        EXPECT_GT(r.mc.npv(), bs(false, 36.0, 40.0, times.back(), 0.06, 0.0, 0.2) + 0.2); // early-exercise premium
        EXPECT_EQ(r.lsm.dates.size(), 26u);
        EXPECT_EQ(r.lsm.regressors, 2u);
    }

    TEST(Lsm, AnAmericanCallWithoutDividendIsTheEuropean)
    {
        // Never optimal to exercise early: the rule must not destroy value.
        const std::vector<Date> dates = dates_every(30, 12);
        const std::string script = date_line(dates) + "\n    if exercise(spot()) then\n"
                                                      "        pays max(spot() - 100, 0)\n    endIf\n";
        const Priced r = price(script, black_scholes(100.0, 0.05, 0.25));
        const double european = bs(true, 100.0, 100.0, (dates.back() - kToday) / 365.0, 0.05, 0.0, 0.25);
        // The fitted rule is a lower bound. It lost about 1 % here (12.104
        // against 12.236) while the regression ran on every path: fitted on
        // the paths where exercising changes the value, and exercising only
        // where it was fitted, it loses 0.11 % (12.223 +- 0.003, issue #228).
        EXPECT_NEAR(r.mc.npv(), european, 4.0 * r.mc.std_error() + 0.002 * european);
    }

    TEST(Lsm, SimpleChooserMatchesRubinstein)
    {
        // At t1 the holder picks a call or a put on K at T (Rubinstein 1991):
        // V = C(K, T) + e^{-q(T - t1)} P(S, K e^{-(r - q)(T - t1)}, t1).
        const Date t1 = kToday + 182, T = kToday + 365;
        const std::string script = t1.to_iso() + "\n    if exercise(spot()) then\n        is_call = 1\n    endIf\n" +
                                   T.to_iso() +
                                   "\n    if is_call = 1 then\n        pays max(spot() - 100, 0)\n    else\n"
                                   "        pays max(100 - spot(), 0)\n    endIf\n";
        const double r = 0.04, q = 0.01, vol = 0.3, S = 100.0;
        const double tt1 = 182 / 365.0, TT = 1.0;
        const Priced p = price(script, black_scholes(S, r, vol, q), 200000);
        const double exact =
            bs(true, S, 100.0, TT, r, q, vol) +
            std::exp(-q * (TT - tt1)) * bs(false, S, 100.0 * std::exp(-(r - q) * (TT - tt1)), tt1, r, q, vol);
        EXPECT_NEAR(p.mc.npv(), exact, 4.0 * p.mc.std_error() + 0.02);
    }

    TEST(Lsm, AnIssuerCallIsWorthLessToTheHolderThanNoCallAndAHolderPutMore)
    {
        // A 4-year 5 % note on an equity, capital at risk at maturity. The
        // issuer may redeem at par on each coupon date (call); the mirror
        // gives the holder that right (exercise).
        const auto note = [](const std::string &right)
        {
            std::string s = "2025-06-03 2026-06-03 2027-06-03\n    if done = 0 then\n        pays 5\n";
            if (!right.empty())
                s += "        if " + right + "(spot()) then\n            pays 100\n            done = 1\n"
                                             "        endIf\n";
            return s + "    endIf\n2028-06-05\n    if done = 0 then\n"
                       "        pays 105 * min(1, spot() / 100)\n    endIf\n";
        };
        const ScriptModelSpec m = black_scholes(100.0, 0.03, 0.25);
        const Priced plain = price(note(""), m);
        const Priced callable = price(note("call"), m);
        const Priced putable = price(note("exercise"), m);
        const double tol = 3.0 * plain.mc.std_error();
        EXPECT_LT(callable.mc.npv(), plain.mc.npv() - tol);
        EXPECT_GT(putable.mc.npv(), plain.mc.npv() + tol);
        EXPECT_TRUE(plain.lsm.dates.empty());
        EXPECT_EQ(callable.lsm.dates.size(), 3u);
    }

    // WP 26 §15: exercise() / call() in the bytecode. The pilot and the
    // regression stay on the tree evaluator; under the fitted rule the
    // bytecode decides as the tree does -- the same bits, prices and tape
    // risks, hard and fuzzy.
    namespace
    {
        std::vector<std::string> early_exercise_scripts()
        {
            const std::string fortnights = date_line(dates_every(14, 26));
            const std::string months = date_line(dates_every(30, 12));
            return {
                // Bermudan put, the exercise value and the spot as regressors
                fortnights + "\n    if exercise(max(40 - spot(), 0), spot()) then\n"
                             "        pays max(40 - spot(), 0)\n    endIf\n",
                // no argument: the event's spots
                months + "\n    if exercise() then\n        pays max(40 - spot(), 0)\n    endIf\n",
                // the decision sets a variable read later (chooser)
                (kToday + 182).to_iso() + "\n    if exercise(spot()) then\n        is_call = 1\n    endIf\n" +
                    (kToday + 365).to_iso() +
                    "\n    if is_call = 1 then\n        pays max(spot() - 40, 0)\n    else\n"
                    "        pays max(40 - spot(), 0)\n    endIf\n",
                // the issuer's call, nested in an if, with a smoothed condition after it
                "2025-06-03 2026-06-03 2027-06-03\n    if done = 0 then\n        pays 2\n"
                "        if call(spot()) then\n            pays 40\n            done = 1\n        endIf\n"
                "    endIf\n2028-06-05\n    if done = 0 then\n        if spot() > 36 then\n"
                "            pays 42\n        else\n            pays 42 * spot() / 36\n        endIf\n    endIf\n",
                // the decision negated and combined
                months + "\n    if not exercise(spot()) and spot() > 30 then\n        alive = 1\n    else\n"
                         "        pays max(40 - spot(), 0)\n    endIf\n"};
        }

        ScriptSettings exercise_settings(bool fuzzy, bool bytecode)
        {
            ScriptSettings s;
            s.fuzzy = fuzzy;
            s.bytecode = bytecode;
            return s;
        }
    } // namespace

    TEST(Lsm, TheBytecodeDecidesAsTheTreeEvaluatorBitForBit)
    {
        const ScriptModelSpec spec = black_scholes(36.0, 0.06, 0.2);
        for (const std::string &script : early_exercise_scripts())
            for (const bool fuzzy : {false, true})
            {
                SimulationMCResult r[2];
                for (int b = 0; b < 2; ++b)
                {
                    ScriptedProduct<Real> product(script, ctx(), exercise_settings(fuzzy, b == 1));
                    EXPECT_EQ(product.program().has_exercise, b == 1) << script;
                    auto model = make_script_model<Real>(spec);
                    PricingSettings s;
                    s.mc_paths = 20000;
                    s.mc_seed = 7;
                    fit_exercise_policy(product, *model, s.mc_paths, 7);
                    r[b] = simulate<Real>(product, *model, s);
                }
                EXPECT_EQ(r[1].npv(), r[0].npv()) << (fuzzy ? "fuzzy\n" : "hard\n") << script;
                EXPECT_EQ(r[1].std_error(), r[0].std_error()) << (fuzzy ? "fuzzy\n" : "hard\n") << script;
                EXPECT_NE(r[0].npv(), 0.0) << script;
            }
    }

    // The batched interpreter (P1a): each lane decides as its path does on
    // the scalar interpreter -- the same bits path by path and batched, on
    // one thread and on a pool, with a number of paths that leaves a partly
    // filled batch.
    TEST(Lsm, TheBatchedInterpreterDecidesLaneByLane)
    {
        const ScriptModelSpec spec = black_scholes(36.0, 0.06, 0.2);
        ThreadPool pool;
        pool.start(3);
        for (const std::string &script : early_exercise_scripts())
            for (const bool fuzzy : {false, true})
            {
                ScriptedProduct<Real> product(script, ctx(), exercise_settings(fuzzy, true));
                EXPECT_EQ(product.batch_width(), 0) << "no rule yet";
                auto model = make_script_model<Real>(spec);
                PricingSettings s;
                s.mc_paths = 20003;
                s.mc_seed = 7;
                fit_exercise_policy(product, *model, s.mc_paths, 7);
                ASSERT_EQ(product.batch_width(), scripting::kBatch) << script;
                PricingSettings off = s;
                off.mc_batch = false;
                const SimulationMCResult scalar = simulate<Real>(product, *model, off);
                const SimulationMCResult batched = simulate<Real>(product, *model, s);
                const SimulationMCResult threaded = simulate<Real>(product, *model, s, &pool);
                EXPECT_EQ(batched.npv(), scalar.npv()) << (fuzzy ? "fuzzy\n" : "hard\n") << script;
                EXPECT_EQ(batched.std_error(), scalar.std_error()) << script;
                EXPECT_EQ(threaded.npv(), scalar.npv()) << (fuzzy ? "fuzzy\n" : "hard\n") << script;
            }
    }

    // WP 26 §17: the pilot on a pool gives the same rule, to the bit, as on
    // one thread -- the compiled pilot and the tree evaluator's, hard and
    // fuzzy -- hence the same price.
    TEST(Lsm, ThePilotOnAPoolFitsTheSameRule)
    {
        const ScriptModelSpec spec = black_scholes(36.0, 0.06, 0.2);
        ThreadPool pool;
        pool.start(5);
        for (const std::string &script : early_exercise_scripts())
            for (const bool fuzzy : {false, true})
                for (const bool bytecode : {true, false})
                {
                    ScriptedProduct<Real> one(script, ctx(), exercise_settings(fuzzy, bytecode));
                    ScriptedProduct<Real> many(script, ctx(), exercise_settings(fuzzy, bytecode));
                    auto m1 = make_script_model<Real>(spec);
                    auto m2 = make_script_model<Real>(spec);
                    LsmSettings ls;
                    ls.pilot_paths = 10007; // chunks of unequal size
                    fit_exercise_policy(one, *m1, 20000, 7, ls);
                    fit_exercise_policy(many, *m2, 20000, 7, ls, &pool);
                    const auto &a = one.exercise_policy().by_event, &b = many.exercise_policy().by_event;
                    ASSERT_EQ(a.size(), b.size()) << script;
                    ASSERT_FALSE(a.empty()) << script;
                    for (const auto &[event, reg] : a)
                    {
                        const auto &other = b.at(event);
                        EXPECT_EQ(reg.beta, other.beta) << "event " << event << (fuzzy ? ", fuzzy" : "")
                                                        << (bytecode ? ", bytecode\n" : ", tree\n") << script;
                        EXPECT_EQ(reg.mean, other.mean);
                        EXPECT_EQ(reg.lo, other.lo);
                        EXPECT_EQ(reg.hi, other.hi);
                    }
                    PricingSettings s;
                    s.mc_paths = 4000;
                    s.mc_seed = 3;
                    EXPECT_EQ(simulate<Real>(one, *m1, s).npv(), simulate<Real>(many, *m2, s).npv()) << script;
                }
    }

    // Issue #685: the compiled pilot stops a branch exercised at e at the
    // first later event whose state an earlier run already took to the end
    // (the never-exercised run's, or an exercised branch's that paid nothing
    // more); since #692 the tree evaluator's pilot does too, and
    // exercise_pilot_every_branch runs every branch to the end. All three
    // give every value to the bit -- on the library's daily American put and
    // call (exercise() reached out of the money too, ignored there by the
    // script), a chooser whose decision is read at maturity, an issuer's call
    // that stops coupons, and the other scripts above, hard and fuzzy.
    TEST(Lsm, ThePilotsShortcutsGiveEveryBranchsValueToTheBit)
    {
        std::vector<std::string> scripts = early_exercise_scripts();
        std::vector<Date> daily = dates_every(1, 121);
        const Date first = daily.front();
        daily.erase(daily.begin());
        const std::string days = date_line(daily);
        const std::string start = first.to_iso() + "\n    strike = 1.0\n    s0 = spot()\n    done = 0\n\n";
        const std::string end = (kToday + 125).to_iso() + "\n    if done = 0 then\n";
        // the library's american-put.qms and american-call.qms on 120 days
        scripts.push_back(start + days +
                          "\n    if spot() < strike * s0 and exercise(spot() / s0) then\n"
                          "        pays strike * s0 - spot()\n        done = 1\n    endIf\n\n" +
                          end + "        pays max(strike * s0 - spot(), 0)\n    endIf\n");
        scripts.push_back(start + days +
                          "\n    if spot() > strike * s0 and spot() - strike * s0 > (fwd(" + (kToday + 125).to_iso() +
                          ") - strike * s0) * df(" + (kToday + 125).to_iso() +
                          ") and exercise(spot() / s0) then\n"
                          "        pays spot() - strike * s0\n        done = 1\n    endIf\n\n" +
                          end + "        pays max(spot() - strike * s0, 0)\n    endIf\n");
        const ScriptModelSpec spec = black_scholes(36.0, 0.06, 0.3, 0.04);
        for (const std::string &script : scripts)
            for (const bool fuzzy : {false, true})
            {
                ScriptedProduct<Real> compiled(script, ctx(), exercise_settings(fuzzy, true));
                ScriptedProduct<Real> tree(script, ctx(), exercise_settings(fuzzy, false));
                ASSERT_TRUE(compiled.program().has_exercise) << script;
                auto model = make_script_model<Real>(spec);
                model->init(compiled.timeline(), compiled.defline());
                const std::size_t dim = model->sim_dim();
                Scenario<Real> path;
                allocate_scenario(path, compiled.defline(), model->n_underlyings());
                std::vector<double> gauss(std::max<std::size_t>(dim, 1));
                PhiloxGaussianSource source(11);
                const auto a = compiled.make_pilot_state(), b = tree.make_pilot_state(),
                           c = tree.make_pilot_state();
                std::size_t opportunities = 0, changed = 0;
                for (std::uint64_t p = 0; p < 400; ++p)
                {
                    source.set_path(p);
                    for (std::size_t d = 0; d < dim; ++d)
                        gauss[d] = source.next();
                    model->generate_path(std::span<const double>(gauss.data(), dim), path);
                    const ExercisePilotPath x = compiled.exercise_pilot(path, *a),
                                            y = tree.exercise_pilot_every_branch(path, *c),
                                            z = tree.exercise_pilot(path, *b);
                    for (const ExercisePilotPath *w : {&x, &z})
                    {
                        const char *pilot = w == &x ? "compiled" : "tree";
                        EXPECT_EQ(w->never, y.never) << pilot << "\n"
                                                     << script;
                        ASSERT_EQ(w->opportunities.size(), y.opportunities.size()) << pilot << "\n"
                                                                                   << script;
                        EXPECT_EQ(w->n_regressors, y.n_regressors) << pilot;
                        EXPECT_EQ(w->regressors, y.regressors) << pilot;
                        for (std::size_t k = 0; k < w->opportunities.size(); ++k)
                        {
                            EXPECT_EQ(w->opportunities[k].event, y.opportunities[k].event);
                            EXPECT_EQ(w->opportunities[k].exercised, y.opportunities[k].exercised)
                                << pilot << ", path " << p << ", decision " << k << (fuzzy ? ", fuzzy\n" : ", hard\n")
                                << script;
                        }
                    }
                    for (std::size_t k = 0; k < x.opportunities.size(); ++k)
                        changed += x.opportunities[k].exercised != x.never ? 1 : 0;
                    opportunities += x.opportunities.size();
                }
                EXPECT_GT(changed, 0u) << script;
                // The Americans reach exercise() out of the money too: both
                // shortcuts are taken.
                if (&script >= &scripts[scripts.size() - 2])
                {
                    EXPECT_LT(changed, opportunities) << script;
                }
            }
    }

    TEST(Lsm, TheBytecodesTapeRisksAreTheTreeEvaluators)
    {
        const ScriptModelSpec spec = black_scholes(36.0, 0.06, 0.2);
        for (const std::string &script : early_exercise_scripts())
            for (const bool fuzzy : {false, true})
            {
                // The rule, fitted once in double.
                ScriptedProduct<Real> fitted(script, ctx(), exercise_settings(fuzzy, true));
                auto pilot_model = make_script_model<Real>(spec);
                fit_exercise_policy(fitted, *pilot_model, 4096, 7);
                AADSimulResults r[2];
                for (int b = 0; b < 2; ++b)
                {
                    ScriptedProduct<aad::Number> product(script, ctx(), exercise_settings(fuzzy, b == 1));
                    product.set_exercise_policy(fitted.exercise_policy());
                    auto model = make_script_model<aad::Number>(spec);
                    r[b] = simulate_aad(product, *model, 2048, 23);
                }
                EXPECT_EQ(r[1].price, r[0].price) << script;
                ASSERT_EQ(r[1].risks.size(), r[0].risks.size());
                ASSERT_FALSE(r[0].risks.empty());
                for (std::size_t i = 0; i < r[0].risks.size(); ++i)
                    EXPECT_EQ(r[1].risks[i], r[0].risks[i]) << r[0].risk_labels[i] << (fuzzy ? ", fuzzy\n" : "\n") << script;
            }
    }

    // What the tree evaluator checks, the bytecode checks: no price before a
    // rule is fitted, and one decision per date.
    TEST(Lsm, TheBytecodeKeepsTheTreeEvaluatorsErrors)
    {
        const std::string twice = "2025-06-03\n    if exercise(spot()) then\n        pays 1\n    endIf\n"
                                  "    if exercise(spot()) then\n        pays 1\n    endIf\n";
        ScriptedProduct<Real> product(twice, ctx());
        ASSERT_TRUE(product.program().has_exercise);
        auto model = make_script_model<Real>(black_scholes(100, 0.02, 0.2));
        PricingSettings s;
        s.mc_paths = 100;
        EXPECT_THROW(simulate<Real>(product, *model, s), InvalidInput); // no rule
        product.set_exercise_policy({});
        try
        {
            simulate<Real>(product, *model, s);
            FAIL() << "two decisions in one event priced";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("twice in one event"), std::string::npos) << e.what();
        }
    }

    // More regressors than the machine holds: the tree evaluator, as before.
    TEST(Lsm, TooManyRegressorsStayOnTheTreeEvaluator)
    {
        std::string regressors = "spot()";
        for (int i = 2; i <= 9; ++i)
            regressors += ", spot() ^ " + std::to_string(i);
        ScriptedProduct<Real> product("2025-06-03\n    if exercise(" + regressors + ") then\n        pays 1\n    endIf\n",
                                      ctx());
        EXPECT_TRUE(product.has_exercise());
        EXPECT_TRUE(product.program().code.empty());
    }

    // Issue #639: the issuer's side of Longstaff & Schwartz's Bermudan put
    // (call(), every flow negated) is worth exactly minus the put
    // (tests/support/bermudan_put.hpp). Fitted on every path, the issuer's
    // rule landed 0.082 (32 s.e.) above it at S = 36, sigma = 0.2, while the
    // holder's, fitted where exercising changes the value (issue #228), was
    // 0.002 below the put. The issuer's regression now runs on the paths
    // where calling changes the value too, and both sides are within noise
    // of the exact value on rows of LS Table 1, in, at and out of the money.
    namespace
    {
        SimulationMCResult bermudan_side(double S, double vol, double T, bool holder, ThreadPool &pool)
        {
            const ValuationContext c{test_support::bermudan_valuation(), &test_support::BermudanDays::instance()};
            ScriptedProduct<Real> product(
                test_support::bermudan_put_script(40.0, T, static_cast<int>(std::lround(50 * T)), holder), c);
            auto model = make_script_model<Real>(black_scholes(S, 0.06, vol));
            fit_exercise_policy(product, *model, 100000, 1, {}, &pool);
            PricingSettings s;
            s.mc_paths = 100000;
            s.mc_seed = 1;
            s.mc_device = ComputeDevice::Cpu;
            return simulate<Real>(product, *model, s, &pool);
        }
    } // namespace

    TEST(Lsm, TheIssuersCallIsAsCloseToTheBermudanAsTheHoldersExercise)
    {
        ThreadPool pool;
        pool.start(7);
        struct Row
        {
            double S, vol, T;
        };
        for (const Row row : {Row{36.0, 0.2, 1.0}, Row{40.0, 0.2, 1.0}, Row{44.0, 0.2, 1.0}, Row{36.0, 0.4, 1.0},
                              Row{40.0, 0.4, 2.0}})
        {
            const double exact = test_support::bermudan_put_value(row.S, 40.0, 0.06, row.vol, row.T,
                                                                  static_cast<int>(std::lround(50 * row.T)));
            const SimulationMCResult holder = bermudan_side(row.S, row.vol, row.T, true, pool);
            const SimulationMCResult issuer = bermudan_side(row.S, row.vol, row.T, false, pool);
            const double se = holder.std_error();
            // The holder's rule is a lower bound, the issuer's an upper one
            // (calling suboptimally leaves the holder more); measured within
            // 1.8 s.e. of the exact value on every row (before #639 the
            // issuer was 32 to 101 s.e. above: 0.082, 0.104, 0.078, 0.126,
            // 0.326).
            EXPECT_NEAR(holder.npv(), exact, 3.0 * se) << "S " << row.S << " vol " << row.vol << " T " << row.T;
            EXPECT_NEAR(issuer.npv(), -exact, 3.0 * issuer.std_error())
                << "S " << row.S << " vol " << row.vol << " T " << row.T;
            // Negating every flow negates every gain: the issuer's rule is
            // the holder's, the price its negative (to the bit, measured).
            EXPECT_NEAR(issuer.npv(), -holder.npv(), 1e-12 * exact)
                << "S " << row.S << " vol " << row.vol << " T " << row.T;
        }
    }

    // ── the exercise rule's own noise in the greeks' errors (issue #790) ──

    TEST(LsmRuleError, TheGroupRulesLeaveTheRuleAloneAndDoNotDependOnTheThreads)
    {
        const std::string script = "schedule(2024-07-03, 2025-05-28, 1W, US, F)\n    if spot() < 100 and exercise(spot() / 100) then\n"
                                   "        pays 100 - spot()\n        done = 1\n    endIf\n"
                                   "2025-06-03\n    if done = 0 then\n        pays max(100 - spot(), 0)\n    endIf\n";
        ThreadPool pool;
        pool.start(3);
        const auto fit = [&](ThreadPool *p, std::vector<scripting::ExercisePolicy> *groups)
        {
            ScriptedProduct<Real> product(script, ctx());
            auto model = make_script_model<Real>(black_scholes(100.0, 0.05, 0.25));
            fit_exercise_policy(product, *model, 8192, 7, {}, p, groups);
            return product.exercise_policy();
        };
        std::vector<scripting::ExercisePolicy> serial, threaded;
        const auto alone = fit(nullptr, nullptr), with = fit(nullptr, &serial);
        fit(&pool, &threaded);
        ASSERT_FALSE(alone.empty());
        for (const auto &[event, reg] : alone.by_event)
            EXPECT_EQ(reg.beta, with.by_event.at(event).beta);
        ASSERT_EQ(serial.size(), LsmSettings::kErrorGroups);
        ASSERT_EQ(threaded.size(), serial.size());
        for (std::size_t g = 0; g < serial.size(); ++g)
        {
            ASSERT_EQ(serial[g].by_event.size(), alone.by_event.size());
            for (const auto &[event, reg] : serial[g].by_event)
            {
                EXPECT_EQ(reg.beta, threaded[g].by_event.at(event).beta);
                EXPECT_NE(reg.beta, alone.by_event.at(event).beta); // its own paths
            }
        }
    }

    TEST(LsmRuleError, AddsTheVarianceOfTheMeanOfTheGroups)
    {
        std::vector<Real> errors{3.0, 0.5};
        add_exercise_rule_error(errors, {{1.0, 2.0}, {9.0, 2.0}}); // variance 32 over 2 groups
        EXPECT_DOUBLE_EQ(errors[0], 5.0);
        EXPECT_DOUBLE_EQ(errors[1], 0.5);
        EXPECT_THROW(add_exercise_rule_error(errors, {{1.0, 2.0}}), InvalidInput);
    }

    /// The delta's error must be the spread a user sees when changing the seed,
    /// which draws both the pricing paths and the pilot. 40 seeds know a
    /// spread to 11 % (1 / sqrt(2 * 39)): the band is three of those.
    /// Over 400 seeds the ratio is 1.09, 1.08 and 0.97 at 8,000, 20,000 and
    /// 50,000 paths; 1.66, 1.72 and 1.58 with the rule held fixed.
    TEST(LsmRuleError, TheDeltasErrorIsItsSpreadOverSeeds)
    {
        const std::string script = "schedule(2024-07-03, 2025-05-28, 1W, US, F)\n    if spot() < 100 and exercise(spot() / 100) then\n"
                                   "        pays 100 - spot()\n        done = 1\n    endIf\n"
                                   "2025-06-03\n    if done = 0 then\n        pays max(100 - spot(), 0)\n    endIf\n";
        const ScriptModelSpec spec = black_scholes(100.0, 0.05, 0.25);
        constexpr std::size_t paths = 8000;
        std::vector<double> deltas;
        double held = 0.0, full = 0.0;
        constexpr int seeds = 40;
        ThreadPool pool;
        pool.start(3);
        for (int seed = 1; seed <= seeds; ++seed)
        {
            ScriptedProduct<Real> probe(script, ctx());
            auto pilot = make_script_model<Real>(spec);
            std::vector<scripting::ExercisePolicy> groups;
            LsmSettings ls;
            ls.pilot_paths = static_cast<int>(paths);
            fit_exercise_policy(probe, *pilot, static_cast<int>(paths), static_cast<std::uint64_t>(seed), ls, &pool, &groups);
            ScriptedProduct<aad::Number> product(script, ctx());
            auto model = make_script_model<aad::Number>(spec);
            const auto run = [&](const scripting::ExercisePolicy &rule, std::size_t n)
            {
                product.set_exercise_policy(rule);
                return simulate_aad(product, *model, n, static_cast<std::uint64_t>(seed), first_aad_payoff,
                                    RngKind::Philox, SamplerKind::PseudoRandom, nullptr, &pool);
            };
            AADSimulResults r = run(probe.exercise_policy(), paths);
            const auto spot = static_cast<std::size_t>(
                std::find(r.risk_labels.begin(), r.risk_labels.end(), "spot") - r.risk_labels.begin());
            ASSERT_LT(spot, r.risks.size());
            deltas.push_back(r.risks[spot]);
            held += r.risk_std_errors[spot] * r.risk_std_errors[spot] / seeds;
            std::vector<std::vector<Real>> under;
            for (const auto &rule : groups)
                under.push_back(run(rule, paths / groups.size()).risks);
            add_exercise_rule_error(r.risk_std_errors, under);
            full += r.risk_std_errors[spot] * r.risk_std_errors[spot] / seeds;
        }
        double mean = 0.0, sum2 = 0.0;
        for (const double d : deltas)
            mean += d / seeds;
        for (const double d : deltas)
            sum2 += (d - mean) * (d - mean);
        const double spread = std::sqrt(sum2 / (seeds - 1));
        RecordProperty("spread_over_held", std::to_string(spread / std::sqrt(held)));
        RecordProperty("spread_over_full", std::to_string(spread / std::sqrt(full)));
        EXPECT_NEAR(spread / std::sqrt(full), 1.0, 0.34) << "held rule: " << spread / std::sqrt(held);
        EXPECT_GT(spread / std::sqrt(held), 1.34) << "the rule's noise is no longer visible: the test proves nothing";
    }

    TEST(Lsm, ThePilotFitsItsMemory)
    {
        // An automatic count is lowered to what the budget holds, whatever the
        // pricing asks; the rule still prices the put above its European.
        const auto daily = [](const std::string &end)
        {
            return "schedule(2024-06-04, " + end + ", 1D, NONE, U)\n    if exercise(spot()) then\n        pays max(100 - spot(), 0)\n    endIf\n";
        };
        const auto fitted = [&](const std::string &end)
        {
            ScriptedProduct<Real> product(daily(end), ctx());
            auto model = make_script_model<Real>(black_scholes(100.0, 0.05, 0.2));
            const LsmReport report = fit_exercise_policy(product, *model, 5'000'000, 7);
            const std::size_t dates = product.timeline().size();
            EXPECT_LE(static_cast<std::size_t>(report.pilot_paths) * dates * LsmSettings::pilot_bytes(1, false),
                      LsmSettings::kPilotBytes);
            return report.pilot_paths;
        };
        EXPECT_GE(fitted("2027-06-03"), 25'000);
        EXPECT_THROW(fitted("2054-06-03"), InvalidInput);
    }

} // namespace quantModeling
