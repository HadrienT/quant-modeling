#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/models/equity/kou_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/merton_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/scripting/script_error.hpp"
#include "quantModeling/scripting/visitors/script_writer.hpp"
#include "quantModeling/utils/philox.hpp"

#include "ir_fixtures.hpp"
#include "support/cpu_gpu_tolerance.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

// vol() (issue #691, WP 16 §16): the instantaneous volatility of spot(0) at
// the event, on the path's state. What it is under each model, that every
// evaluator reads the same number, that a payoff on it differentiates like
// the tape, and that as a regressor of exercise() it carries no derivative.

namespace quantModeling
{
    namespace
    {
        using namespace ir_test;
        using test_support::price_tolerance;
        using test_support::risk_tolerance;
        namespace ir = scripting::ir;

        const char *const kPaysVol = "2026-12-01\n    pays vol()\n2027-06-01\n    pays vol()\n";
        const char *const kPutOnVol =
            "2026-09-01 2026-12-01 2027-03-01 2027-06-01\n    if spot() < 100 and exercise(spot() / 100, vol()) "
            "then\n        pays 100 - spot()\n    endIf\n";
        /// vol() in arithmetic, in a variable kept to a later date, and in a condition.
        const char *const kMixed = "2026-12-01\n    v0 = vol()\n    pays 10 * vol() * spot() / 100\n"
                                   "2027-06-01\n    if vol() > v0 then\n        pays 100 * (vol() - v0)\n"
                                   "    endIf\n    pays max(spot() - 100, 0) * vol()\n";

        /// One Philox path of the model, with what the product asks for.
        Scenario<Real> one_path(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                std::uint64_t path)
        {
            model.init(product.timeline(), product.defline());
            Scenario<Real> out;
            allocate_scenario(out, product.defline(), model.n_underlyings());
            std::vector<double> z(std::max<std::size_t>(model.sim_dim(), 1));
            PhiloxGaussianSource source(11);
            source.set_path(path);
            for (double &x : z)
                x = source.next();
            model.generate_path(z, out);
            return out;
        }

        double pay(const ScriptedProduct<Real> &product, const Scenario<Real> &path)
        {
            std::vector<Real> out;
            product.payoffs(path, out);
            return out.front();
        }

        constexpr Dyn kDyns[] = {Dyn::BlackScholes, Dyn::LocalVol, Dyn::Heston, Dyn::SLV};
    } // namespace

    // ── the language ────────────────────────────────────────────────────────

    TEST(ScriptVol, IsAFunctionWithoutArgument)
    {
        const auto events = scripting::parse_script(kPutOnVol);
        ASSERT_EQ(events.size(), 4u);
        EXPECT_TRUE(scripting::reads_vol(events.front()));
        EXPECT_NE(scripting::ScriptWriter::write(events).find("vol()"), std::string::npos);
        EXPECT_NO_THROW(scripting::parse_script("2026-12-01\n    pays Vol ( )\n"));
        EXPECT_THROW(scripting::parse_script("2026-12-01\n    pays vol(1)\n"), scripting::ScriptError);
    }

    // A script written before vol() may hold a variable of that name.
    TEST(ScriptVol, AVariableNamedVolStaysAVariable)
    {
        const std::string source = "2026-12-01\n    vol = 2\n    pays vol * (vol + 1)\n";
        const ScriptedProduct<Real> product(source, kCtx);
        EXPECT_EQ(product.variable_names().size(), 1u);
        EXPECT_FALSE(product.program().has_vol);
        auto model = make_model<Real>(Dyn::BlackScholes, 1);
        const Scenario<Real> path = one_path(product, *model, 0);
        EXPECT_DOUBLE_EQ(pay(product, path) * path[0].numeraire, 6.0);
    }

    TEST(ScriptVol, IsRefusedWhereThereIsNoModel)
    {
        // a past fixing is a price, not a volatility
        EXPECT_THROW((ScriptedProduct<Real>("2026-01-05\n    x = vol()\n2026-12-01\n    pays x\n", kCtx, {},
                                            {{Date::from_iso("2026-01-05"), {100.0}}})),
                     InvalidInput);
        // a model without one: the tree evaluator and the bytecode say so
        scripting::ScriptModelSpec spec;
        spec.model = "short_rate";
        spec.short_rate_type = "vasicek";
        spec.sr_a = 0.1, spec.sr_b = 0.03, spec.sr_sigma = 0.01, spec.sr_r0 = 0.03;
        for (const bool bytecode : {false, true})
        {
            ScriptSettings ss;
            ss.bytecode = bytecode;
            const ScriptedProduct<Real> product(kPaysVol, kCtx, ss);
            auto model = scripting::make_script_model<Real>(spec);
            PricingSettings s;
            s.mc_paths = 64;
            EXPECT_THROW(simulate<Real>(product, *model, s), InvalidInput) << bytecode;
        }
    }

    // ── its value under each model ──────────────────────────────────────────

    TEST(ScriptVol, IsTheModelsInstantaneousVolOfSpot0)
    {
        const ScriptedProduct<Real> product(kPaysVol, kCtx);
        ASSERT_TRUE(product.program().has_vol);
        const auto expect_constant = [&](ISimulationModel<Real> &&model, double sigma)
        {
            for (std::uint64_t p = 0; p < 4; ++p)
            {
                const Scenario<Real> path = one_path(product, model, p);
                EXPECT_EQ(path[0].inst_vol, sigma);
                EXPECT_EQ(path[1].inst_vol, sigma);
                EXPECT_NEAR(pay(product, path), sigma / path[0].numeraire + sigma / path[1].numeraire, 1e-15);
            }
        };
        expect_constant(BlackScholesSimModel<Real>(100, 0.03, 0.01, 0.25), 0.25);
        expect_constant(MertonJumpDiffusionSimModel<Real>(100, 0.03, 0.01, 0.22, 0.5, -0.1, 0.15), 0.22);
        expect_constant(KouJumpDiffusionSimModel<Real>(100, 0.03, 0.01, 0.21, 0.5, 0.4, 10.0, 5.0), 0.21);
        scripting::ScriptModelSpec hw;
        hw.model = "hull_white";
        hw.spot = 100.0, hw.vol = 0.19, hw.rate = 0.03;
        expect_constant(std::move(*scripting::make_script_model<Real>(hw)), 0.19);

        // several underlyings: spot(0)'s, as fwd() is spot(0)'s forward
        Eigen::MatrixXd corr(2, 2);
        corr << 1.0, 0.5, 0.5, 1.0;
        expect_constant(MultiAssetBSSimModel<Real>({100.0, 90.0}, 0.03, {0.01, 0.02}, {0.27, 0.4}, corr), 0.27);
        const std::vector<Real> other(skewed().size(), 0.5);
        MultiAssetLocalVolSimModel<Real> lv2({100.0, 90.0}, 0.03, {0.01, 0.02},
                                             {{kK, kT, skewed()}, {kK, kT, other}}, corr, 1.0 / 24.0);
        LocalVolSimModel<Real> lv(100.0, 0.03, 0.01, kK, kT, skewed(), 1.0 / 24.0);
        const std::vector<Real> grid = skewed();
        const mc::GridView<Real> view{kK.data(), static_cast<int>(kK.size()), kT.data(), static_cast<int>(kT.size()),
                                      grid.data()};
        for (ISimulationModel<Real> *m : {static_cast<ISimulationModel<Real> *>(&lv),
                                          static_cast<ISimulationModel<Real> *>(&lv2)})
        {
            const Scenario<Real> path = one_path(product, *m, 3);
            for (std::size_t e = 0; e < path.size(); ++e)
                EXPECT_DOUBLE_EQ(path[e].inst_vol,
                                 mc::local_vol_bilinear(view, path[e].spots[0], product.timeline()[e]));
        }
    }

    // E[vol()^2] is Heston's E[v_t] = theta + (v0 - theta) e^{-kappa t}
    // (Cox, Ingersoll & Ross's mean); SLV at a leverage of 2 doubles vol().
    TEST(ScriptVol, UnderHestonItsSquareHasTheVariancesMean)
    {
        const ScriptedProduct<Real> product("2027-06-01\n    pays vol() * vol()\n", kCtx);
        const double t = product.timeline()[0], df = std::exp(-0.03 * t);
        const double mean = 0.05 + (0.04 - 0.05) * std::exp(-1.5 * t);
        PricingSettings s;
        s.mc_paths = 65536;
        s.mc_seed = 3;
        s.mc_sampler = SamplerKind::PseudoRandom;
        auto heston = make_model<Real>(Dyn::Heston, 1);
        const auto h = simulate<Real>(product, *heston, s);
        EXPECT_NEAR(h.npv(), mean * df, 4.0 * h.std_error());
        SLVSimModel<Real> slv(100.0, 0.03, 0.01, 0.04, 1.5, 0.05, 0.6, -0.7, kK, kT,
                              std::vector<Real>(kK.size() * kT.size(), 2.0));
        const auto l = simulate<Real>(product, slv, s);
        EXPECT_NEAR(l.npv(), 4.0 * mean * df, 4.0 * l.std_error());
    }

    // ── one number for every evaluator ──────────────────────────────────────

    TEST(ScriptVol, TheBytecodeIsTheTreeEvaluatorBitForBit)
    {
        for (const Dyn dyn : kDyns)
            for (const bool fuzzy : {false, true})
                for (const char *source : {kMixed, kPutOnVol})
                {
                    ScriptSettings tree, code;
                    tree.fuzzy = code.fuzzy = fuzzy;
                    tree.bytecode = false;
                    ScriptedProduct<Real> a(source, kCtx, tree), b(source, kCtx, code);
                    auto ma = make_model<Real>(dyn, 1), mb = make_model<Real>(dyn, 1);
                    if (a.has_exercise())
                    {
                        fit_exercise_policy(a, *ma, 4096, 5);
                        fit_exercise_policy(b, *mb, 4096, 5);
                    }
                    EXPECT_GT(b.batch_width(), 0);
                    PricingSettings s;
                    s.mc_paths = 4096;
                    const auto ra = simulate<Real>(a, *ma, s), rb = simulate<Real>(b, *mb, s);
                    EXPECT_NE(ra.npv(), 0.0);
                    EXPECT_EQ(ra.npv(), rb.npv()) << name(dyn) << fuzzy << source;
                    EXPECT_EQ(ra.std_error(), rb.std_error()) << name(dyn) << fuzzy << source;
                }
    }

    // The IR's path, price and risk variants, against the CPU model's path
    // under the bytecode, on the same draws.
    TEST(ScriptVol, TheIrsPathIsTheModels)
    {
        for (const Dyn dyn : kDyns)
            for (const bool fuzzy : {false, true})
                for (const char *source : {kMixed, kPutOnVol})
                {
                    ScriptSettings ss;
                    ss.fuzzy = fuzzy;
                    Case c(source, dyn, ss);
                    if (c.product.has_exercise())
                        fit_exercise_policy(c.product, *c.model, 4096, 5);
                    ASSERT_FALSE(c.product.ir().empty()) << c.product.ir_refusal();
                    ASSERT_TRUE(c.product.ir().has_vol);
                    c.model->init(c.product.timeline(), c.product.defline());
                    for (const bool risk : {false, true})
                    {
                        const ir::PathProgram program =
                            ir::path_program(c.product.ir(), c.dm.kind, c.dm.n_assets, risk);
                        const ir::PathData data = ir::path_data(program.layout, c.dm, c.product.ir(), c.mats, c.base);
                        ir::PathScratch scratch(program);
                        mc::PathDraws draws;
                        draws.seed = 11; // one_path's
                        draws.stride = c.host->view.stride;
                        double total = 0.0;
                        for (std::uint64_t p = 0; p < 200; ++p)
                        {
                            draws.begin(p);
                            const double want = pay(c.product, one_path(c.product, *c.model, p));
                            EXPECT_NEAR(ir::run_path(program, data, c.dm, c.product.ir(), draws, 1.0, scratch), want,
                                        price_tolerance(100.0))
                                << name(dyn) << (fuzzy ? ", fuzzy" : "") << (risk ? ", risk, " : ", ") << p;
                            total += want;
                        }
                        EXPECT_NE(total, 0.0);
                    }
                }
    }

    // A script without vol() keeps its layout: the same data rows, hence the
    // same generated kernel.
    TEST(ScriptVol, AScriptWithoutItKeepsItsLayout)
    {
        const ScriptedProduct<Real> with(kPaysVol, kCtx), without("2026-12-01\n    pays spot()\n", kCtx);
        for (const DeviceModel::Kind kind : {DeviceModel::Kind::LocalVol, DeviceModel::Kind::SLV})
        {
            const ir::PathLayout a = ir::path_layout(kind, 1, without.ir(), false),
                                 b = ir::path_layout(kind, 1, with.ir(), false),
                                 r = ir::path_layout(kind, 1, with.ir(), true);
            EXPECT_EQ(a.vol_col, -1);
            EXPECT_EQ(b.event_cols, a.event_cols + 1);
            EXPECT_EQ(b.vol_col, a.event_cols);
            EXPECT_EQ(r.vol_col, 0); // the time, already there
        }
        EXPECT_EQ(ir::path_layout(DeviceModel::Kind::Heston, 1, with.ir(), false).vol_col, -1);
    }

    // ── derivatives ─────────────────────────────────────────────────────────

    // A cash flow on vol() differentiates (the parameters' way into the
    // variance, the local vol's and the leverage's nodes): the IR's adjoint
    // against the tape, on the same draws. Under exercise() too, the rule
    // held fixed.
    TEST(ScriptVol, TheIrsAdjointIsTheTapes)
    {
        constexpr std::size_t kPaths = 256; // a multiple of simulate_aad's batch of 64
        for (const Dyn dyn : kDyns)
            for (const char *source : {kMixed, kPutOnVol})
            {
                ScriptSettings ss;
                ss.fuzzy = true;
                Case c(source, dyn, ss);
                if (c.product.has_exercise())
                    fit_exercise_policy(c.product, *c.model, 4096, 5);
                const ir::PathProgram primal = ir::path_program(c.product.ir(), c.dm.kind, c.dm.n_assets, true);
                const ir::PathProgram adj = ir::adjoint(primal);
                const ir::PathData data = ir::path_data(primal.layout, c.dm, c.product.ir(), c.mats, c.base);
                std::vector<double> g(data.theta.size(), 0.0);
                ir::DerivativeScratch w;
                mc::PathDraws draws;
                draws.seed = 23;
                draws.stride = c.host->view.stride;
                double price = 0.0;
                for (std::size_t p = 0; p < kPaths; ++p)
                {
                    draws.begin(p);
                    price += ir::run_path_adjoint(primal, adj, data, c.dm, c.product.ir(), draws, 1.0, 1.0 / kPaths, w,
                                                  g.data()) /
                             kPaths;
                }
                ScriptedProduct<aad::Number> tape_product(source, kCtx, ss);
                if (c.product.has_exercise())
                    tape_product.set_exercise_policy(c.product.exercise_policy());
                auto tape_model = make_model<aad::Number>(dyn, 1);
                const AADSimulResults cpu =
                    simulate_aad(tape_product, *tape_model, kPaths, 23, first_aad_payoff, RngKind::Philox);
                EXPECT_NEAR(price, cpu.price, price_tolerance(cpu.price)) << name(dyn) << source;
                double largest = 0.0;
                for (const double x : cpu.risks)
                    largest = std::max(largest, std::abs(x));
                ASSERT_GT(largest, 0.0);
                const auto n = static_cast<std::size_t>(primal.layout.n_risks);
                for (std::size_t i = 0; i < cpu.risks.size(); ++i)
                {
                    // the tape's labels: the scalars, then the grid (Heston
                    // is Bates's tape: its jump risks, all 0, are not the IR's)
                    if (i >= n && primal.layout.th_grid < 0)
                    {
                        EXPECT_EQ(cpu.risks[i], 0.0) << name(dyn) << cpu.risk_labels[i];
                        continue;
                    }
                    const std::size_t j = i < n ? i : i - n + static_cast<std::size_t>(primal.layout.th_grid);
                    ASSERT_LT(j, g.size());
                    EXPECT_NEAR(g[j], cpu.risks[i], risk_tolerance(largest)) << name(dyn) << cpu.risk_labels[i];
                }
            }
    }

    // As a regressor vol() only enters a comparison: paying 1 on exercise at
    // a zero rate has no sensitivity to anything, though the decision moves
    // with every parameter.
    TEST(ScriptVol, TheExerciseDecisionCarriesNoDerivative)
    {
        const std::string source = "2026-12-01\n    if exercise(spot() / 100, vol()) then\n        pays 1\n    endIf\n"
                                   "2027-06-01\n    if exercise(spot() / 100, vol()) then\n        pays 0.5\n"
                                   "    endIf\n    pays 2 * max(vol() - vol(), 0)\n";
        ScriptedProduct<Real> product(source, kCtx);
        const auto heston = [](auto zero)
        {
            using T = decltype(zero);
            return BatesSimModel<T>(T(100.0), T(0.0), T(0.0), T(0.04), T(1.5), T(0.05), T(0.6), T(-0.7), T(0.0),
                                    T(0.0), T(0.0));
        };
        auto model = heston(Real{});
        fit_exercise_policy(product, model, 4096, 5);
        ScriptedProduct<aad::Number> tape_product(source, kCtx);
        tape_product.set_exercise_policy(product.exercise_policy());
        auto tape_model = heston(aad::Number{});
        const AADSimulResults cpu = simulate_aad(tape_product, tape_model, 256, 23, first_aad_payoff, RngKind::Philox);
        EXPECT_GT(cpu.price, 0.5);
        for (std::size_t i = 0; i < cpu.risks.size(); ++i)
            if (cpu.risk_labels[i] != "rate") // the discounting of the 1 paid
            {
                EXPECT_EQ(cpu.risks[i], 0.0) << cpu.risk_labels[i];
            }
    }

    // ── the regression ──────────────────────────────────────────────────────

    // Under Black-Scholes vol() is a constant: a column of zeros once
    // standardised, which the pivoted QR drops (rank threshold 1e-10). The
    // rule is the spot's alone, and so is the price.
    TEST(ScriptVol, AConstantVolLeavesTheRegressionAsItWas)
    {
        const std::string with = kPutOnVol;
        std::string without = with;
        without.replace(without.find(", vol()"), 7, "");
        ScriptedProduct<Real> a(with, kCtx), b(without, kCtx);
        auto ma = make_model<Real>(Dyn::BlackScholes, 1), mb = make_model<Real>(Dyn::BlackScholes, 1);
        LsmSettings ls;
        ls.degree = 3;
        fit_exercise_policy(a, *ma, 20000, 5, ls);
        fit_exercise_policy(b, *mb, 20000, 5, ls);
        for (const auto &[event, reg] : a.exercise_policy().by_event)
            for (std::size_t k = 0; k < reg.beta.size(); ++k)
            {
                EXPECT_TRUE(std::isfinite(reg.beta[k]));
                if (reg.terms[k][1] > 0)
                {
                    EXPECT_EQ(reg.beta[k], 0.0) << "event " << event << ", monomial " << k;
                }
            }
        PricingSettings s;
        s.mc_paths = 20000;
        const auto ra = simulate<Real>(a, *ma, s), rb = simulate<Real>(b, *mb, s);
        EXPECT_NEAR(ra.npv(), rb.npv(), price_tolerance(rb.npv()));
    }

    // The richer basis and the larger pilot go to a rule on two states, the
    // spot and a stochastic volatility; every other rule keeps its own.
    TEST(ScriptVol, OnlyAStochasticVolTakesTheRicherRule)
    {
        const std::string with = kPutOnVol;
        std::string without = with;
        without.replace(without.find(", vol()"), 7, "");
        const auto fit = [](const std::string &source, Dyn dyn)
        {
            ScriptedProduct<Real> product(source, kCtx);
            return fit_exercise_policy(product, *make_model<Real>(dyn, 1), 20000, 5);
        };
        for (const Dyn dyn : kDyns)
        {
            const bool stochastic = dyn == Dyn::Heston || dyn == Dyn::SLV;
            const LsmReport a = fit(with, dyn), b = fit(without, dyn);
            EXPECT_EQ(a.degree, stochastic ? LsmSettings::kVolDegree : 3) << name(dyn);
            EXPECT_EQ(a.pilot_paths, stochastic ? LsmSettings::kVolPilotPaths : 20000) << name(dyn);
            EXPECT_EQ(b.degree, 3) << name(dyn);
            EXPECT_EQ(b.pilot_paths, 20000) << name(dyn);
        }
    }

    // Issue #691: the weekly at-the-money put on SPY under the page's Heston.
    // A rule on the spot alone loses about half of the early-exercise
    // premium, a rule on vol() too recovers most of it, and neither passes
    // the 2D PDE, the same Bermudan with no estimated rule. qm_lsm_vol_bench
    // on 1 048 576 paths (2026-12-19): premium 1.56 and 2.75 +- 0.04 at this
    // pilot and degree, 3.04 for the PDE, so 0.80 of the gap is closed; the
    // 0.6 asked leaves this test's smaller run its noise.
    TEST(ScriptVol, AsARegressorItRecoversTheHestonPutsPremium)
    {
        constexpr double S0 = 688.57, r = 0.05013, q = 0.013399;
        const ValuationContext ctx{Date::from_iso("2026-12-15")};
        const auto put = [](const std::string &regressors)
        {
            return "schedule(2026-12-16, 2027-12-11, 1W, US, F)\n    if spot() < 688.57 and exercise(" + regressors +
                   ") then\n        pays 688.57 - spot()\n        done = 1\n    endIf\n2027-12-15\n"
                   "    if done = 0 then\n        pays max(688.57 - spot(), 0)\n    endIf\n";
        };
        scripting::ScriptModelSpec spec;
        spec.model = "heston";
        spec.spot = S0, spec.rate = r, spec.dividend = q;
        spec.max_dt = 1.0 / 252.0;
        spec.variance_scheme = mc::VarianceScheme::QE;
        spec.heston = HestonParams{0.05592444, 3.27534265, 0.05943444, 1.19057180, -0.75353287};
        PricingSettings s;
        s.mc_paths = 65536;
        s.mc_sampler = SamplerKind::Sobol;
        s.mc_threads = 4;
        LsmSettings ls;
        ls.pilot_paths = 20000;
        ls.degree = 3;
        PdeStochVolInput in;
        in.v0 = spec.heston.v0, in.kappa = spec.heston.kappa, in.theta = spec.heston.theta;
        in.xi = spec.heston.xi, in.rho = spec.heston.rho;
        in.x_steps = 200, in.v_steps = 100, in.t_steps = 200;
        in.product.spot = in.product.strike = S0;
        in.product.rate = r, in.product.dividend = q;
        in.product.is_call = false;
        in.product.compute_greeks = false;
        in.product.exercise = "bermudan";
        const auto price = [&](const std::string &regressors)
        {
            ScriptedProduct<Real> product(put(regressors), ctx);
            auto model = scripting::make_script_model<Real>(spec);
            fit_exercise_policy(product, *model, s.mc_paths, 1, ls);
            in.product.maturity = product.timeline().back();
            in.product.exercise_dates.assign(product.timeline().begin(), product.timeline().end() - 1);
            return simulate<Real>(product, *model, s);
        };
        const auto spot_only = price("spot() / 688.57"), with_vol = price("spot() / 688.57, vol()");
        const double pde = price_pde_stoch_vol(in).npv;
        std::cout << "[vol()] weekly Heston put: spot alone " << spot_only.npv() << ", with vol() " << with_vol.npv()
                  << " +- " << with_vol.std_error() << ", PDE " << pde << "\n";
        EXPECT_LT(with_vol.npv(), pde + 3.0 * with_vol.std_error()); // a lower bound
        EXPECT_GT((with_vol.npv() - spot_only.npv()) / (pde - spot_only.npv()), 0.6);
    }

    // Issue #782: the fit under a stochastic volatility -- the hedge, the
    // second fit near the boundary, and
    // a date's degree lowered where few paths are in the money -- on one
    // thread and on a pool: the same bits, group rules included. Every date
    // keeps the full basis's monomials, those a lower degree left out at 0,
    // since the compiled scripts read one set.
    TEST(ScriptVol, TheStochasticVolRuleIsTheSameBitsOnAnyThreads)
    {
        const std::string source = "schedule(2026-07-01, 2027-05-01, 1M, US, F)\n    if spot() < 80 and exercise(spot() / 100, vol()) "
                                   "then\n        pays 80 - spot()\n    endIf\n";
        ThreadPool pool;
        pool.start(4);
        for (const Dyn dyn : {Dyn::Heston, Dyn::SLV})
        {
            LsmSettings ls;
            ls.pilot_paths = 30011;
            const auto fit = [&](ThreadPool *workers, bool control, std::vector<scripting::ExercisePolicy> *groups)
            {
                ls.martingale_control = control;
                ScriptedProduct<Real> product(source, kCtx);
                fit_exercise_policy(product, *make_model<Real>(dyn, 1), 0, 5, ls, workers, groups);
                return product.exercise_policy();
            };
            std::vector<scripting::ExercisePolicy> g1, g5;
            const auto one = fit(nullptr, true, &g1), many = fit(&pool, true, &g5), plain = fit(nullptr, false, nullptr);
            ASSERT_FALSE(one.empty());
            ASSERT_EQ(g1.size(), g5.size());
            const auto terms = scripting::monomials(2, LsmSettings::kVolDegree);
            bool lowered = false;
            for (const auto &[event, reg] : one.by_event)
            {
                EXPECT_EQ(reg.beta, many.by_event.at(event).beta) << name(dyn);
                EXPECT_EQ(reg.lo, many.by_event.at(event).lo);
                EXPECT_EQ(reg.hi, many.by_event.at(event).hi);
                EXPECT_NE(reg.beta, plain.by_event.at(event).beta) << "no control";
                EXPECT_EQ(reg.terms, terms);
                EXPECT_EQ(reg.beta.size(), terms.size());
                lowered = lowered || reg.beta.back() == 0.0;
                for (std::size_t g = 0; g < g1.size(); ++g)
                    if (g1[g].by_event.count(event) > 0)
                    {
                        EXPECT_EQ(g1[g].by_event.at(event).beta, g5[g].by_event.at(event).beta);
                        EXPECT_EQ(g1[g].by_event.at(event).hi, g5[g].by_event.at(event).hi);
                    }
            }
            EXPECT_TRUE(lowered) << "no date with few paths in the money: the test does not reach that rule";
        }
    }

    // Issue #782: the second martingale of the hedge. Where a model claims
    // its variance reverts exactly, the variance read back from a sample must
    // move by a zero mean given the state before, whatever the state.
    TEST(ScriptVol, TheVarianceRevertsAsTheModelsClaim)
    {
        const std::vector<Time> dates{0.1, 0.35, 1.0};
        for (const Dyn dyn : {Dyn::Heston, Dyn::SLV})
        {
            const auto model = make_model<Real>(dyn, 1);
            double kappa = 0.0, theta = 0.0;
            ASSERT_TRUE(model->set_variance_scheme(mc::VarianceScheme::Euler));
            EXPECT_FALSE(model->variance_reversion(kappa, theta)) << name(dyn);
            ASSERT_TRUE(model->set_variance_scheme(mc::VarianceScheme::QE));
            ASSERT_TRUE(model->variance_reversion(kappa, theta)) << name(dyn);
            std::vector<SampleDef> defline(dates.size());
            for (SampleDef &def : defline)
                def.inst_vol = true;
            model->init(dates, defline);
            Scenario<Real> path;
            allocate_scenario(path, defline, 1);
            PhiloxGaussianSource source(17);
            std::vector<double> z(model->sim_dim());
            constexpr int kPaths = 40000;
            double sum[2][3] = {}, squares[2][3] = {};
            for (int p = 0; p < kPaths; ++p)
            {
                source.set_path(static_cast<std::uint64_t>(p));
                for (double &x : z)
                    x = source.next();
                model->generate_path(z, path);
                const auto v = [&](std::size_t e)
                { return model->variance_state_at(dates[e], path[e].spots[0], path[e].inst_vol); };
                for (std::size_t e = 0; e < 2; ++e)
                {
                    const double move = (v(e + 1) - theta) - (v(e) - theta) * std::exp(-kappa * (dates[e + 1] - dates[e]));
                    const double by[3] = {1.0, v(e) / theta, path[e].spots[0] / path[0].spots[0]};
                    for (int i = 0; i < 3; ++i)
                        sum[e][i] += move * by[i], squares[e][i] += move * by[i] * move * by[i];
                }
            }
            for (int e = 0; e < 2; ++e)
                for (int i = 0; i < 3; ++i)
                    EXPECT_LT(std::abs(sum[e][i]), 4.5 * std::sqrt(squares[e][i])) << name(dyn) << " " << e << " " << i;
        }
    }

    // Issue #782: what the hedge is for. The exercise boundary of the weekly
    // put, fitted on several seeds: its spread is the regressions' noise.
    TEST(ScriptVol, TheHedgeSteadiesTheExerciseBoundary)
    {
        const std::string source = "schedule(2026-07-01, 2027-05-01, 1W, US, F)\n    if spot() < 100 and exercise(spot() / 100, vol()) "
                                   "then\n        pays 100 - spot()\n        done = 1\n    endIf\n"
                                   "2027-05-08\n    if done = 0 then\n        pays max(100 - spot(), 0)\n    endIf\n";
        ThreadPool pool;
        pool.start(3);
        for (const Dyn dyn : {Dyn::Heston, Dyn::SLV})
        {
            const auto spread = [&](bool control)
            {
                constexpr int kSeeds = 5;
                std::vector<scripting::ExercisePolicy> rules;
                for (int seed = 1; seed <= kSeeds; ++seed)
                {
                    LsmSettings ls;
                    ls.pilot_paths = 16384;
                    ls.martingale_control = control;
                    ScriptedProduct<Real> product(source, kCtx);
                    const auto model = make_model<Real>(dyn, 1);
                    model->set_variance_scheme(mc::VarianceScheme::QE);
                    fit_exercise_policy(product, *model, 0, static_cast<std::uint64_t>(seed), ls, &pool);
                    rules.push_back(product.exercise_policy());
                }
                double variance = 0.0;
                int dates = 0;
                for (std::size_t e = 10; e < 35; ++e, ++dates)
                {
                    double sum = 0.0, squares = 0.0;
                    for (const auto &rule : rules)
                    {
                        // The highest spot exercised at a volatility of 20 %.
                        double x = 0.999;
                        while (x > 0.6 && !rule.decide(e, {x, 0.20}))
                            x -= 0.001;
                        sum += x, squares += x * x;
                    }
                    variance += squares / kSeeds - sum / kSeeds * (sum / kSeeds);
                }
                return std::sqrt(variance / dates);
            };
            const double without = spread(false), with = spread(true);
            std::cout << "[hedge] " << name(dyn) << ": the boundary's spread " << without << ", hedged " << with << "\n";
            EXPECT_LT(with, 0.6 * without) << name(dyn);
        }
    }

    // Issue #782. A put far out of the money, daily: on the first dates few
    // paths are in the money. No rule may exercise out of the money, which
    // pays nothing and uses the right up. And at every date with enough
    // paths the second fit leaves a box that stops short of the strike.
    TEST(ScriptVol, TheRuleStaysInTheMoneyAndNearItsBoundary)
    {
        const std::string source = "schedule(2026-07-01, 2027-05-01, 1D, US, F)\n    if spot() < 70 and exercise(spot() / 100, vol()) "
                                   "then\n        pays 70 - spot()\n        done = 1\n    endIf\n"
                                   "2027-05-08\n    if done = 0 then\n        pays max(70 - spot(), 0)\n    endIf\n";
        ThreadPool pool;
        pool.start(3);
        for (const Dyn dyn : {Dyn::Heston, Dyn::SLV})
        {
            ScriptedProduct<Real> product(source, kCtx);
            const auto model = make_model<Real>(dyn, 1);
            model->set_variance_scheme(mc::VarianceScheme::QE);
            std::vector<scripting::ExercisePolicy> rules;
            LsmSettings ls;
            ls.pilot_paths = 20000;
            fit_exercise_policy(product, *model, 0, 3, ls, &pool, &rules);
            const std::size_t dates = product.timeline().size() - 1;
            int short_of_strike = 0, late = 0;
            for (std::size_t e = dates / 2; e < dates; ++e, ++late)
                short_of_strike += product.exercise_policy().by_event.at(e).hi.at(0) < 0.69 ? 1 : 0;
            EXPECT_GT(short_of_strike, late / 2) << name(dyn);
            rules.push_back(product.exercise_policy());
            for (std::size_t g = 0; g < rules.size(); ++g)
                for (std::size_t e = 0; e < dates; ++e)
                    for (double x = 0.71; x < 1.5; x += 0.04)
                        for (const double v : {0.02, 0.1, 0.2, 0.4})
                            ASSERT_FALSE(rules[g].decide(e, {x, v})) << name(dyn) << ", rule " << g << ", date " << e;
        }
    }

    TEST(ScriptVol, TheInterpretedGpuKernelsRefuseIt)
    {
        const ScriptedProduct<Real> product(kPaysVol, kCtx);
        setenv("QM_SCRIPT_JIT", "0", 1);
        const std::string why = gpu::script_gpu_unsupported(product.program(), DeviceModel{}, {});
        unsetenv("QM_SCRIPT_JIT");
        EXPECT_NE(why.find("vol()"), std::string::npos) << why;
        EXPECT_EQ(gpu::script_gpu_unsupported(product.program(), DeviceModel{}, {}), "");
    }

} // namespace quantModeling
