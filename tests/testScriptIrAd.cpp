#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/script_adjoint.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/scripting/ir_ad.hpp"
#include "quantModeling/utils/accumulators.hpp"
#include "quantModeling/utils/dual.hpp"

#include "ir_fixtures.hpp"
#include "support/spy_slv.hpp"

// Lots L3 and L4 of blueprint/wp/27-ir-ad.md: the derivatives built from the
// IR by transformation, on the host (the CI has no GPU), path by path:
//   - the adjoint against the tangent (two transformations that share only
//     the table of local derivatives);
//   - the adjoint against the CPU tape (simulate_aad), the oracle.
// (The tangent against the interpreter's dual numbers and the local-vol
// adjoint against the one written by hand were the checks while those
// existed; both were deleted on 2026-11-16, the tape stays the oracle.)
// Every library script, crisp and fuzzy.

namespace quantModeling
{
    namespace
    {
        using namespace ir_test;
        namespace ir = scripting::ir;

        constexpr int kPaths = 64;
        constexpr std::uint64_t kSeed = 19;

        bool skip(const std::string &source, const ScriptSettings &ss, Dyn dyn)
        {
            const ScriptedProduct<Real> probe(source, kCtx, ss);
            return probe.program().code.empty() || probe.program().has_monitor ||
                   (dyn != Dyn::BlackScholes && probe.n_underlyings() > 1);
        }

        /// |a - b| against the largest of the row (a zero risk next to large
        /// ones is compared on their scale).
        void expect_rows_near(const std::vector<double> &a, const std::vector<double> &b, double rel,
                              const std::string &what)
        {
            ASSERT_EQ(a.size(), b.size()) << what;
            double scale = 1e-12;
            for (double x : b)
                scale = std::max(scale, std::abs(x));
            for (std::size_t i = 0; i < a.size(); ++i)
                ASSERT_NEAR(a[i], b[i], rel * scale) << what << ", risk " << i;
        }

        void adjoint_against_tangent(Dyn dyn)
        {
            int cases = 0;
            for (const LibraryScript &script : library())
                for (bool fuzzy : {false, true})
                {
                    ScriptSettings ss;
                    ss.fuzzy = fuzzy;
                    if (skip(script.source, ss, dyn))
                        continue;
                    const Case c(script.source, dyn, ss);
                    const ir::PathProgram primal = ir::path_program(c.product.ir(), c.dm.kind, c.dm.n_assets, true);
                    const ir::PathProgram tan = ir::tangent(primal, all_risks(primal.layout));
                    const ir::PathProgram adj = ir::adjoint(primal);
                    const ir::PathData data = ir::path_data(primal.layout, c.dm, c.product.ir(), c.mats, c.base);
                    const auto K = static_cast<std::size_t>(primal.layout.n_risks);
                    ir::DerivativeScratch w;
                    mc::PathDraws draws;
                    draws.seed = kSeed;
                    draws.stride = c.host->view.stride;
                    const std::string what = script.name + " under " + name(dyn) + (fuzzy ? ", fuzzy" : "");
                    for (int p = 0; p < kPaths; ++p)
                    {
                        std::vector<double> forward(K), gradient(data.theta.size(), 0.0);
                        draws.begin(static_cast<uint64_t>(p));
                        const double a = ir::run_path_tangent(tan, static_cast<int>(K), data, c.dm, c.product.ir(),
                                                              draws, 1.0, w, forward.data());
                        draws.begin(static_cast<uint64_t>(p));
                        const double b = ir::run_path_adjoint(primal, adj, data, c.dm, c.product.ir(), draws, 1.0, 1.0,
                                                              w, gradient.data());
                        ASSERT_TRUE(same_bits(a, b)) << what << ", path " << p;
                        gradient.resize(K);
                        expect_rows_near(gradient, forward, 1e-11, what + ", path " + std::to_string(p));
                    }
                    ++cases;
                }
            EXPECT_GT(cases, 10);
        }

        void adjoint_against_tape(Dyn dyn)
        {
            constexpr std::size_t paths = 256; // a multiple of simulate_aad's batch of 64
            int cases = 0;
            for (const LibraryScript &script : library())
                for (bool fuzzy : {false, true})
                {
                    ScriptSettings ss;
                    ss.fuzzy = fuzzy;
                    if (skip(script.source, ss, dyn))
                        continue;
                    const Case c(script.source, dyn, ss);
                    const ir::PathProgram primal = ir::path_program(c.product.ir(), c.dm.kind, c.dm.n_assets, true);
                    const ir::PathProgram adj = ir::adjoint(primal);
                    const ir::PathData data = ir::path_data(primal.layout, c.dm, c.product.ir(), c.mats, c.base);
                    ir::DerivativeScratch w;
                    mc::PathDraws draws;
                    draws.seed = kSeed;
                    draws.stride = c.host->view.stride;
                    std::vector<double> gradient(data.theta.size(), 0.0);
                    double price = 0.0;
                    for (std::size_t p = 0; p < paths; ++p)
                    {
                        draws.begin(p);
                        price += ir::run_path_adjoint(primal, adj, data, c.dm, c.product.ir(), draws, 1.0,
                                                      1.0 / static_cast<double>(paths), w, gradient.data());
                    }
                    price /= static_cast<double>(paths);

                    const ScriptedProduct<aad::Number> tape_product(script.source, kCtx, ss);
                    auto tape_model = make_model<aad::Number>(dyn, c.product.n_underlyings());
                    const AADSimulResults cpu =
                        simulate_aad(tape_product, *tape_model, paths, kSeed, first_aad_payoff, RngKind::Philox);
                    const std::string what = script.name + " under " + name(dyn) + (fuzzy ? ", fuzzy" : "");
                    EXPECT_NEAR(price, cpu.price, 1e-10 * std::max(1.0, std::abs(cpu.price))) << what;
                    // The tape's labels: the layout's risks, then (local vol)
                    // the grid; Heston's three jump risks, zero, are last.
                    std::vector<double> got(cpu.risks.size(), 0.0);
                    const std::size_t n_risks = static_cast<std::size_t>(primal.layout.n_risks);
                    for (std::size_t i = 0; i < got.size(); ++i)
                        if (i < n_risks || primal.layout.th_grid >= 0)
                        {
                            const std::size_t at = i < n_risks ? i
                                                               : static_cast<std::size_t>(primal.layout.th_grid) +
                                                                     (i - n_risks);
                            got[i] = at < gradient.size() ? gradient[at] : 0.0;
                        }
                    expect_rows_near(got, cpu.risks, 1e-9, what);
                    ++cases;
                }
            EXPECT_GT(cases, 10);
        }
    } // namespace

    TEST(ScriptIrAdjoint, BlackScholesAgreesWithTheTangent)
    {
        adjoint_against_tangent(Dyn::BlackScholes);
    }
    TEST(ScriptIrAdjoint, HestonAgreesWithTheTangent)
    {
        adjoint_against_tangent(Dyn::Heston);
    }
    TEST(ScriptIrAdjoint, LocalVolAgreesWithTheTangent)
    {
        adjoint_against_tangent(Dyn::LocalVol);
    }

    TEST(ScriptIrAdjoint, BlackScholesIsTheTapesGradient)
    {
        adjoint_against_tape(Dyn::BlackScholes);
    }
    TEST(ScriptIrAdjoint, HestonIsTheTapesGradient)
    {
        adjoint_against_tape(Dyn::Heston);
    }
    TEST(ScriptIrAdjoint, LocalVolIsTheTapesGradient)
    {
        adjoint_against_tape(Dyn::LocalVol);
    }

    // What the transformations leave out: a tangent of a constant is not
    // computed, an adjoint block has no code for what it does not need.
    TEST(ScriptIrAdjoint, DerivativeBlocksStaySmall)
    {
        const Case c("2027-06-01\n    pays max(spot() - 100, 0)\n", Dyn::BlackScholes, ScriptSettings{});
        const ir::PathProgram primal = ir::path_program(c.product.ir(), c.dm.kind, 1, true);
        const ir::PathProgram tan = ir::tangent(primal, {0}); // delta alone
        const ir::PathProgram adj = ir::adjoint(primal);
        EXPECT_LT(tan.step.code.size(), 2 * primal.step.code.size() + 4) << ir::to_string(tan.step);
        EXPECT_LT(adj.step.code.size(), 4 * primal.step.code.size()) << ir::to_string(adj.step);
        // Delta's direction does not go through the rate: the step's tangent
        // multiplies the spot's tangent by the same exponential, no more.
        EXPECT_EQ(ir::to_string(tan.step).find("log"), std::string::npos);
    }

    // Lot L5: a model nobody wrote an adjoint for -- its step in the IR is
    // its price; the gradient, the leverage grid included, follows.
    TEST(ScriptIrAdjoint, SlvAgreesWithTheTangent)
    {
        adjoint_against_tangent(Dyn::SLV);
    }
    TEST(ScriptIrAdjoint, SlvIsTheTapesGradient)
    {
        adjoint_against_tape(Dyn::SLV);
    }

    // Issue #894: on SPY's market the GPU's delta was 3e-4 to 1e-3 away from
    // the tape's. The generated adjoint is not at fault: on one machine, so on
    // the same paths to the bit, it is the tape's gradient there too.
    TEST(ScriptIrAdjoint, SlvOnSpysMarketIsTheTapesGradient)
    {
        const spy_test::SpySlv spy(QM_SLV_MARKET);
        auto model = spy.model<Real>(spy.market.heston);
        std::string why;
        const auto got = simulate_script_aad_ir(spy.autocall<Real>(), *model, 256, kSeed, why);
        ASSERT_TRUE(got.has_value()) << why;
        auto tape_model = spy.model<aad::Number>(spy.market.heston);
        const AADSimulResults tape = simulate_aad(spy.autocall<aad::Number>(), *tape_model, 256, kSeed,
                                                  first_aad_payoff, RngKind::Philox);
        EXPECT_NEAR(got->price, tape.price, 1e-12 * tape.price);
        EXPECT_NEAR(got->risks[0], tape.risks[0], 1e-10 * std::abs(tape.risks[0]));
        expect_rows_near(got->risks, tape.risks, 1e-9, "SPY's SLV");
    }

    // What is: the full-truncation Euler step takes sqrt(max(v, 1e-10)), so a
    // rounding error on v is multiplied by up to xi sqrt(dt) / 2e-5 each time a
    // path comes back near 0. Below Feller that happens again and again, and
    // two machines whose exp or sqrt differ by an ulp simulate a few paths that
    // end apart. One ulp on theta shows it on one machine: it moves the delta,
    // by far less than its error; at Feller's limit it does not.
    TEST(ScriptIrAdjoint, OneUlpMovesSlvsDeltaBelowFellerOnly)
    {
        const spy_test::SpySlv spy(QM_SLV_MARKET);
        const ScriptedProduct<Real> product = spy.autocall<Real>();
        const auto moved = [&](const HestonParams &h)
        {
            std::string why;
            auto m = spy.model<Real>(h), up = spy.model<Real>(spy_test::SpySlv::one_ulp_up(h));
            const auto a = simulate_script_aad_ir(product, *m, 512, kSeed, why);
            const auto b = simulate_script_aad_ir(product, *up, 512, kSeed, why);
            const double gap = std::abs(a->risks[0] - b->risks[0]);
            std::printf("delta %.6g, moved by %.2g for an error of %.2g\n", a->risks[0], gap, a->risk_std_errors[0]);
            EXPECT_LT(gap, 0.1 * a->risk_std_errors[0]);
            return gap / std::abs(a->risks[0]);
        };
        EXPECT_GT(moved(spy.market.heston), 1e-9);
        EXPECT_LT(moved(spy.at_feller()), 1e-10);
    }

    // Lot L7: the engine's entry point for the CPU -- the tape's labels,
    // batches and estimates, from the IR's adjoint.
    TEST(ScriptIrAdjoint, EngineOnTheCpuGivesTheTapesResults)
    {
        for (const Dyn dyn : {Dyn::BlackScholes, Dyn::Heston, Dyn::LocalVol})
        {
            const std::string source = "2026-12-01 2027-06-01\n    if spot() > 105 then hit = 1 endIf\n"
                                       "2027-06-01\n    pays (1 - hit) * max(spot() - 100, 0)\n";
            const ScriptedProduct<Real> product(source, kCtx);
            auto model = make_model<Real>(dyn, 1);
            std::string why;
            const auto got = simulate_script_aad_ir(product, *model, 200, kSeed, why);
            ASSERT_TRUE(got.has_value()) << name(dyn) << ": " << why;
            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = make_model<aad::Number>(dyn, 1);
            const AADSimulResults tape =
                simulate_aad(tape_product, *tape_model, 200, kSeed, first_aad_payoff, RngKind::Philox);
            EXPECT_EQ(got->risk_labels, tape.risk_labels);
            EXPECT_NEAR(got->price, tape.price, 1e-12 * std::max(1.0, std::abs(tape.price)));
            EXPECT_NEAR(got->price_std_error, tape.price_std_error, 1e-12);
            expect_rows_near(got->risks, tape.risks, 1e-10, name(dyn));
            expect_rows_near(got->risk_std_errors, tape.risk_std_errors, 1e-9, std::string(name(dyn)) + " errors");
        }
        // What the IR does not cover says why: early exercise.
        const ScriptedProduct<Real> american(
            "2027-06-01\n    if exercise(spot()) then\n        pays max(100 - spot(), 0)\n    endIf\n", kCtx);
        auto model = make_model<Real>(Dyn::BlackScholes, 1);
        std::string why;
        EXPECT_FALSE(simulate_script_aad_ir(american, *model, 64, kSeed, why).has_value());
        EXPECT_NE(why.find("exercise"), std::string::npos) << why;
    }

    // ── lot L6: second order, the tangent of the adjoint ──────────────────

    namespace
    {
        // Payoffs that are smooth along a path: a pathwise second derivative
        // sees all of them.
        const char *const kSmooth[] = {
            "2027-06-01\n    pays spot() * spot() / 100\n",
            "2026-12-01\n    a = log(spot() / 100)\n2027-06-01\n    pays 100 * (a + log(spot() / 100)) ^ 2\n",
            "2026-09-01 2026-12-01 2027-03-01\n    acc = acc + spot()\n"
            "2027-06-01\n    pays sqrt(acc * spot()) * exp(-spot() / 200)\n"};

        /// `step`, relative to each parameter, and `fd_rel`, what central
        /// differences of the gradient are trusted to against the Hessian's
        /// largest entry. Heston needs a small step: sqrt(v) has large third
        /// derivatives, and the difference only converges to the exact row
        /// as the step goes to 0 (measured: 3e-4 off at 1e-5, 3e-8 at 1e-7).
        void second_order_against_differences(Dyn dyn, double step, double fd_rel)
        {
            for (const char *source : kSmooth)
            {
                const SecondOrderCase sc(source, dyn);
                const std::vector<double> theta = sc.theta();
                const auto K = static_cast<std::size_t>(sc.K);
                for (int path = 0; path < 6; ++path)
                {
                    const SecondOrder base = sc.at(theta, path);
                    double scale = 1e-9;
                    for (std::size_t i = 0; i < K * K; ++i)
                        scale = std::max(scale, std::abs(base.hessian[i]));
                    for (std::size_t d = 0; d < K; ++d)
                    {
                        // Row d by central differences of the gradient.
                        const double h = step * std::max(1.0, std::abs(theta[d]));
                        std::vector<double> up = theta, down = theta;
                        up[d] += h;
                        down[d] -= h;
                        const SecondOrder a = sc.at(up, path), b = sc.at(down, path);
                        for (std::size_t p = 0; p < K; ++p)
                        {
                            const double fd = (a.gradient[p] - b.gradient[p]) / (2.0 * h);
                            ASSERT_NEAR(base.hessian[p * K + d], fd, fd_rel * scale)
                                << name(dyn) << ", path " << path << ", d2 / d theta_" << p << " d theta_" << d
                                << "\n"
                                << source;
                            // Symmetry: two different rows of the same pass.
                            ASSERT_NEAR(base.hessian[p * K + d], base.hessian[d * K + p], 1e-10 * scale)
                                << name(dyn) << ", path " << path << ", " << p << " and " << d;
                        }
                    }
                }
            }
        }
    } // namespace

    TEST(ScriptIrSecondOrder, BlackScholesHessianIsTheGradientsDerivative)
    {
        second_order_against_differences(Dyn::BlackScholes, 1e-5, 2e-6);
    }
    TEST(ScriptIrSecondOrder, HestonHessianIsTheGradientsDerivative)
    {
        second_order_against_differences(Dyn::Heston, 1e-7, 2e-5);
    }

    // Local vol (WP 27 §14.16): the grid is C¹ in the strike, so the exact
    // route goes through it. On a smile that is curved in the strike (the
    // fixture's is linear, where the Hermite interpolation has no curvature),
    // each scalar direction's row -- the grid's nodes included, d² / d node
    // d theta -- is the central difference of the gradient; the Hessian is
    // symmetric on the scalars; and a node's entries are also the difference
    // of the scalars' gradient when the node itself is bumped.
    namespace
    {
        /// The checks of LocalVolHessianThroughTheGridIsTheGradientsDerivative
        /// on one case at `theta` (the grid's nodes included), path by path.
        void hessian_through_the_grid(const SecondOrderCase &sc, const std::vector<double> &theta,
                                      const std::string &source)
        {
            const auto K = static_cast<std::size_t>(sc.K);
            const auto grid0 = static_cast<std::size_t>(sc.primal.layout.th_grid);
            const std::size_t n = theta.size();
            ASSERT_EQ(n, grid0 + kK.size() * kT.size());
            long long node_entries = 0;
            for (int path = 0; path < 6; ++path)
            {
                const SecondOrder base = sc.at(theta, path);
                double scale = 1e-9;
                for (double h : base.hessian)
                    scale = std::max(scale, std::abs(h));
                for (std::size_t d = 0; d < K; ++d)
                {
                    const double h = 1e-6 * std::max(1.0, std::abs(theta[d]));
                    std::vector<double> up = theta, down = theta;
                    up[d] += h;
                    down[d] -= h;
                    const SecondOrder a = sc.at(up, path), b = sc.at(down, path);
                    for (std::size_t p = 0; p < n; ++p)
                    {
                        const double fd = (a.gradient[p] - b.gradient[p]) / (2.0 * h);
                        ASSERT_NEAR(base.hessian[p * K + d], fd, 2e-5 * scale)
                            << "path " << path << ", d2 / d theta_" << p << " d theta_" << d << "\n"
                            << source;
                        if (p < K)
                        {
                            ASSERT_NEAR(base.hessian[p * K + d], base.hessian[d * K + p], 1e-10 * scale)
                                << "path " << path << ", " << p << " and " << d;
                        }
                    }
                }
                // Gamma without any derivative code: the second difference
                // of the path's payoff in the spot (parameter 0).
                {
                    const auto spot = static_cast<std::size_t>(sc.primal.layout.th_spot);
                    const double h = 2e-4 * theta[spot];
                    std::vector<double> up = theta, down = theta;
                    up[spot] += h;
                    down[spot] -= h;
                    const double fd = (sc.at(up, path).payoff - 2.0 * base.payoff + sc.at(down, path).payoff) / (h * h);
                    ASSERT_NEAR(base.hessian[spot * K + spot], fd, 1e-4 * std::max(std::abs(fd), 1e-6))
                        << "path " << path << ", gamma\n"
                        << source;
                }
                // The nodes the path went through, bumped themselves.
                for (std::size_t p = grid0; p < n; ++p)
                {
                    if (base.gradient[p] == 0.0)
                        continue;
                    ++node_entries;
                    const double h = 1e-7;
                    std::vector<double> up = theta, down = theta;
                    up[p] += h;
                    down[p] -= h;
                    const SecondOrder a = sc.at(up, path), b = sc.at(down, path);
                    for (std::size_t d = 0; d < K; ++d)
                        ASSERT_NEAR(base.hessian[p * K + d], (a.gradient[d] - b.gradient[d]) / (2.0 * h), 2e-5 * scale)
                            << "path " << path << ", node " << p - grid0 << ", direction " << d << "\n"
                            << source;
                }
            }
            EXPECT_GT(node_entries, 20);
        }
    } // namespace

    TEST(ScriptIrSecondOrder, LocalVolHessianThroughTheGridIsTheGradientsDerivative)
    {
        for (const char *source : kSmooth)
        {
            const SecondOrderCase sc(source, Dyn::LocalVol);
            const auto grid0 = static_cast<std::size_t>(sc.primal.layout.th_grid);
            std::vector<double> theta =
                scripting::ir::path_data(sc.primal.layout, sc.c.dm, sc.c.product.ir(), sc.c.mats, sc.c.base).theta;
            ASSERT_EQ(theta.size(), grid0 + kK.size() * kT.size());
            for (std::size_t i = 0; i < kK.size(); ++i)
                for (std::size_t j = 0; j < kT.size(); ++j)
                {
                    const double m = (kK[i] - 100.0) / 100.0;
                    theta[grid0 + i * kT.size() + j] += 0.6 * m * m;
                }
            hessian_through_the_grid(sc, theta, source);
        }
    }

    // #725: the same through a Milstein step (every step that reaches no
    // date, #371). Its correction reads the vol's slope, so the adjoint takes
    // the slope's reverse rule (the curvature to the spot, GridSlopeAccum to
    // the nodes) and the tangent over it the Hermite's third derivative
    // (GridThird) and the nodes' weight curvatures (GridCurvAccumDir).
    // Removing any of the four (tried: GridCurv's tangent, GridCurvAccumDir,
    // the slope's reverse rule to the spot, to the nodes) fails a check.
    TEST(ScriptIrSecondOrder, MilsteinHessianThroughTheGridIsTheGradientsDerivative)
    {
        for (const char *source : kSmooth)
        {
            // The spot off the strike nodes: a Milstein step reads the slope's
            // derivative, the curvature, at the path's start, and the C¹
            // Hermite's curvature jumps at a node (100 is one), where the
            // pathwise second derivative does not exist -- measured, at
            // 100: the T = 0.25 nodes' spot row off by up to 0.6 against a
            // central difference that straddles the node.
            const SecondOrderCase sc(source, ScriptSettings{}, [](std::size_t)
                                     { return milstein_local_vol<Real>(101.0); });
            ASSERT_TRUE(sc.primal.layout.milstein);
            const std::string adjoint_step = scripting::ir::to_string(scripting::ir::adjoint(sc.primal).step);
            EXPECT_NE(adjoint_step.find("grid_slope_accumulate"), std::string::npos) << adjoint_step;
            const std::string second = scripting::ir::to_string(sc.backward.step);
            EXPECT_NE(second.find("grid_third"), std::string::npos);
            EXPECT_NE(second.find("grid_curvature_accumulate_direction"), std::string::npos);
            const std::vector<double> theta =
                scripting::ir::path_data(sc.primal.layout, sc.c.dm, sc.c.product.ir(), sc.c.mats, sc.c.base).theta;
            hessian_through_the_grid(sc, theta, source);
        }
    }

    // The derivatives the rules read, against differences of the one below:
    // the Hermite's third derivative is the curvature's slope, the curvature
    // the slope's, and the cell's curvature is the lookup's to the bit.
    TEST(ScriptIrSecondOrder, TheGridsThirdDerivativeIsTheCurvaturesSlope)
    {
        namespace grid = scripting::ir::detail;
        std::vector<Real> v;
        for (Real k : kK)
            for (Real t : kT)
            {
                const double m = (k - 100.0) / 100.0;
                v.push_back(0.22 - 0.3 * m + 0.6 * m * m + 0.4 * m * m * m + 0.005 * t);
            }
        const mc::GridView<Real> g{kK.data(), static_cast<int>(kK.size()), kT.data(), static_cast<int>(kT.size()),
                                   v.data()};
        int checked = 0;
        for (double S = 61.3; S < 150.0; S += 2.9)
            for (double t : {0.1, 0.7, 3.0})
            {
                bool near_node = false;
                for (Real k : kK)
                    near_node = near_node || std::abs(S - k) < 1e-2;
                if (near_node)
                    continue;
                const double h = 1e-4;
                const double third = grid::grid_third(g, S, t), curv = grid::grid_curvature(g, S, t);
                EXPECT_NEAR(third, (grid::grid_curvature(g, S + h, t) - grid::grid_curvature(g, S - h, t)) / (2 * h),
                            1e-7 * std::max(1.0, std::abs(third)))
                    << S << " " << t;
                EXPECT_NEAR(curv, (grid::grid_slope(g, S + h, t) - grid::grid_slope(g, S - h, t)) / (2 * h),
                            1e-7 * std::max(1.0, std::abs(curv)))
                    << S << " " << t;
                EXPECT_TRUE(same_bits(curv, grid::grid_curvature(g, grid::grid_cell(g, S, t), S)));
                EXPECT_NE(third, 0.0) << S;
                ++checked;
            }
        EXPECT_GT(checked, 60);
        // Flat outside the strikes: no slope, no curvature, no third derivative.
        EXPECT_EQ(grid::grid_third(g, 55.0, 1.0), 0.0);
        EXPECT_EQ(grid::grid_curvature(g, 160.0, 1.0), 0.0);
    }

    // ── #725: first order through a Milstein step ─────────────────────────

    // The adjoint through Milstein before the dates (the slope's reverse
    // rule) against the CPU tape -- the oracle, which differentiates
    // mc::local_vol_milstein_step through its own lookup -- and against the
    // tangent, on every one-asset library script, crisp and fuzzy, on a
    // smile curved in the strike.
    TEST(ScriptIrAdjoint, MilsteinBeforeTheDatesIsTheTapesGradient)
    {
        constexpr std::size_t paths = 256; // a multiple of simulate_aad's batch of 64
        int cases = 0, moved = 0;
        double worst = 0.0;
        for (const LibraryScript &script : library())
            for (bool fuzzy : {false, true})
            {
                ScriptSettings ss;
                ss.fuzzy = fuzzy;
                if (skip(script.source, ss, Dyn::LocalVol))
                    continue;
                const Case c(script.source, ss, [](std::size_t)
                             { return milstein_local_vol<Real>(); });
                ASSERT_TRUE(c.dm.milstein_before_dates);
                const ir::PathProgram primal =
                    ir::path_program(c.product.ir(), c.dm.kind, 1, true, false, false, false, true);
                const ir::PathProgram adj = ir::adjoint(primal);
                const ir::PathProgram tan = ir::tangent(primal, all_risks(primal.layout));
                const ir::PathData data = ir::path_data(primal.layout, c.dm, c.product.ir(), c.mats, c.base);
                const auto K = static_cast<std::size_t>(primal.layout.n_risks);
                ir::DerivativeScratch w;
                mc::PathDraws draws;
                draws.seed = kSeed;
                draws.stride = c.host->view.stride;
                const std::string what = script.name + (fuzzy ? ", fuzzy" : "");
                std::vector<double> gradient(data.theta.size(), 0.0);
                double price = 0.0;
                for (std::size_t p = 0; p < paths; ++p)
                {
                    std::vector<double> one(data.theta.size(), 0.0), forward(K);
                    draws.begin(p);
                    const double x = ir::run_path_adjoint(primal, adj, data, c.dm, c.product.ir(), draws, 1.0, 1.0, w,
                                                          one.data());
                    price += x / static_cast<double>(paths);
                    for (std::size_t i = 0; i < one.size(); ++i)
                        gradient[i] += one[i] / static_cast<double>(paths);
                    if (p < 16)
                    {
                        draws.begin(p);
                        const double y = ir::run_path_tangent(tan, static_cast<int>(K), data, c.dm, c.product.ir(),
                                                              draws, 1.0, w, forward.data());
                        ASSERT_TRUE(same_bits(x, y)) << what << ", path " << p;
                        one.resize(K);
                        expect_rows_near(one, forward, 1e-11, what + ", tangent, path " + std::to_string(p));
                    }
                }
                const ScriptedProduct<aad::Number> tape_product(script.source, kCtx, ss);
                auto tape_model = milstein_local_vol<aad::Number>();
                const AADSimulResults cpu =
                    simulate_aad(tape_product, *tape_model, paths, kSeed, first_aad_payoff, RngKind::Philox);
                EXPECT_NEAR(price, cpu.price, 1e-10 * std::max(1.0, std::abs(cpu.price))) << what;
                std::vector<double> got(cpu.risks.size(), 0.0);
                for (std::size_t i = 0; i < got.size(); ++i)
                    got[i] = gradient[i < K ? i : static_cast<std::size_t>(primal.layout.th_grid) + (i - K)];
                double scale = 1e-12;
                for (double r : cpu.risks)
                    scale = std::max(scale, std::abs(r));
                for (std::size_t i = 0; i < got.size(); ++i)
                    worst = std::max(worst, std::abs(got[i] - cpu.risks[i]) / scale);
                expect_rows_near(got, cpu.risks, 1e-9, what);
                // and the step matters: log-Euler's tape is another number
                auto euler = milstein_local_vol<aad::Number>();
                dynamic_cast<LocalVolSimModel<aad::Number> &>(*euler).set_milstein_before_dates(false);
                const AADSimulResults e =
                    simulate_aad(tape_product, *euler, paths, kSeed, first_aad_payoff, RngKind::Philox);
                moved += e.price != cpu.price || e.risks[0] != cpu.risks[0] ? 1 : 0;
                ++cases;
            }
        std::printf("Milstein before the dates, host adjoint against the tape: %d cases, worst |ir - tape| / largest "
                    "risk = %.3g; %d moved off log-Euler\n",
                    cases, worst, moved);
        EXPECT_GT(cases, 10);
        // A daily product has a date at every step's end: no step for
        // Milstein, the same numbers as log-Euler (measured: 60 of 68 move).
        EXPECT_GT(moved, cases * 3 / 4);
    }

    // The FD check of the first order (#725): path by path, the adjoint's
    // gradient through Milstein steps is the central difference of the
    // path's payoff -- the spot, the rate, the dividend and every grid node
    // the path went through. No derivative code on the right-hand side.
    TEST(ScriptIrAdjoint, MilsteinGradientIsThePayoffsDifference)
    {
        for (const char *source : kSmooth)
        {
            const Case c(source, ScriptSettings{}, [](std::size_t)
                         { return milstein_local_vol<Real>(); });
            const ir::PathProgram primal = ir::path_program(c.product.ir(), c.dm.kind, 1, true, false, false, false, true);
            const ir::PathProgram adj = ir::adjoint(primal);
            const ir::PathData base = ir::path_data(primal.layout, c.dm, c.product.ir(), c.mats, c.base);
            const auto K = static_cast<std::size_t>(primal.layout.n_risks);
            const auto grid0 = static_cast<std::size_t>(primal.layout.th_grid);
            ir::DerivativeScratch w;
            mc::PathDraws draws;
            draws.seed = kSeed;
            draws.stride = c.host->view.stride;
            const auto payoff = [&](const std::vector<double> &theta, int path, std::vector<double> *gradient)
            {
                ir::PathData d = base;
                d.theta = theta;
                std::vector<double> g(theta.size(), 0.0);
                draws.begin(static_cast<uint64_t>(path));
                const double x = ir::run_path_adjoint(primal, adj, d, c.dm, c.product.ir(), draws, 1.0, 1.0, w, g.data());
                if (gradient)
                    *gradient = g;
                return x;
            };
            int nodes = 0;
            for (int path = 0; path < 8; ++path)
            {
                std::vector<double> gradient;
                payoff(base.theta, path, &gradient);
                double scale = 1e-9;
                for (double x : gradient)
                    scale = std::max(scale, std::abs(x));
                for (std::size_t p = 0; p < base.theta.size(); ++p)
                {
                    if (p >= K && gradient[p] == 0.0)
                        continue; // a node the path did not reach
                    nodes += p >= grid0 ? 1 : 0;
                    const double h = (p < K ? 1e-6 : 1e-7) * std::max(1.0, std::abs(base.theta[p]));
                    std::vector<double> up = base.theta, down = base.theta;
                    up[p] += h;
                    down[p] -= h;
                    const double fd = (payoff(up, path, nullptr) - payoff(down, path, nullptr)) / (2.0 * h);
                    ASSERT_NEAR(gradient[p], fd, 1e-6 * scale) << "path " << path << ", theta_" << p << "\n"
                                                               << source;
                }
            }
            EXPECT_GT(nodes, 20) << source;
        }
    }

    // The SLV leverage is linear by pieces in the strike: no exact route.
    TEST(ScriptIrSecondOrder, TheSlvLeverageIsRefused)
    {
        EXPECT_THROW(SecondOrderCase(kSmooth[0], Dyn::SLV), InvalidInput);
    }

    // Against a closed form: under Black-Scholes the power contract
    // S_T^2 / 100 is worth S0^2 exp((r - 2 q + sigma^2) T) / 100, whose gamma,
    // vanna and volga are known. The Monte-Carlo second-order risks agree
    // within their error.
    TEST(ScriptIrSecondOrder, PowerContractGammaVannaVolgaAreTheClosedForms)
    {
        const SecondOrderCase sc(kSmooth[0], Dyn::BlackScholes);
        const std::vector<double> theta = sc.theta(); // spot, rate, div, vol
        const double S = theta[0], r = theta[1], q = theta[2], vol = theta[3];
        const double T = sc.c.dm.t.back();
        const double V = S * S * std::exp((r - 2.0 * q + vol * vol) * T) / 100.0;
        const double gamma = 2.0 * V / (S * S), vanna = 4.0 * vol * T * V / S,
                     volga = (2.0 * T + 4.0 * vol * vol * T * T) * V;
        const int paths = 4000;
        WelfordAccumulator g, va, vo;
        for (int p = 0; p < paths; ++p)
        {
            const SecondOrder x = sc.at(theta, p);
            g.add(x.hessian[0 * 4 + 0]);
            va.add(x.hessian[0 * 4 + 3]);
            vo.add(x.hessian[3 * 4 + 3]);
        }
        EXPECT_NEAR(g.mean, gamma, 4.0 * g.std_error());
        EXPECT_NEAR(va.mean, vanna, 4.0 * va.std_error());
        EXPECT_NEAR(vo.mean, volga, 4.0 * vo.std_error());
        EXPECT_LT(g.std_error(), 0.05 * gamma);
    }

    // What the pathwise second derivative does not see (§8): a call's kink.
    // Under the linear fuzzy ramp the smoothed call's pathwise gamma is not
    // the true gamma -- the number the C1 ramp of rung 2 is there to fix.
    // Recorded here so that the day it is fixed this test says so.
    TEST(ScriptIrSecondOrder, ACallsKinkIsInvisibleWithoutSmoothing)
    {
        const SecondOrderCase sc("2027-06-01\n    pays max(spot() - 100, 0)\n", Dyn::BlackScholes);
        const std::vector<double> theta = sc.theta();
        double gamma = 0.0;
        for (int p = 0; p < 500; ++p)
            gamma += sc.at(theta, p).hessian[0];
        EXPECT_EQ(gamma, 0.0); // exactly: max is piecewise linear in the spot
    }

    namespace
    {
        /// Fuzzy settings with a band of half-width `eps` (absolute, in the
        /// condition's units: here the spot's) and the linear or C1 ramp.
        ScriptSettings fuzzy_settings(double eps, bool smooth)
        {
            ScriptSettings ss;
            ss.fuzzy = true;
            ss.default_eps = eps;
            ss.smooth_ramp = smooth;
            return ss;
        }

        const char *const kFuzzyDigital = "2027-06-01\n    if spot() > 100 then pays 100 endIf\n";
        const char *const kFuzzyCall = "2027-06-01\n    if spot() > 100 then pays spot() - 100 endIf\n";
    } // namespace

    // Rung 2 of §8, path by path and without noise: with the C1 ramp a fuzzy
    // digital and a fuzzy call are twice differentiable along a path, so the
    // Hessian row equals the central difference of the gradient on paths
    // whose final spot falls inside the band (where the second derivative is
    // not 0). The band is wide (eps = 2) so that many paths fall in it.
    TEST(ScriptIrSecondOrder, TheSmoothRampsHessianIsTheGradientsDerivativeInsideTheBand)
    {
        for (const char *source : {kFuzzyDigital, kFuzzyCall})
        {
            const SecondOrderCase sc(source, Dyn::BlackScholes, fuzzy_settings(2.0, true));
            const std::vector<double> theta = sc.theta();
            const auto K = static_cast<std::size_t>(sc.K);
            int inside = 0;
            for (int path = 0; path < 400 && inside < 8; ++path)
            {
                const SecondOrder base = sc.at(theta, path);
                if (base.hessian[0] == 0.0)
                    continue; // outside the band: nothing to differentiate
                ++inside;
                double scale = 1e-9;
                for (std::size_t i = 0; i < K * K; ++i)
                    scale = std::max(scale, std::abs(base.hessian[i]));
                for (std::size_t d = 0; d < K; ++d)
                {
                    const double h = 1e-6 * std::max(1.0, std::abs(theta[d]));
                    std::vector<double> up = theta, down = theta;
                    up[d] += h;
                    down[d] -= h;
                    const SecondOrder a = sc.at(up, path), b = sc.at(down, path);
                    for (std::size_t p = 0; p < K; ++p)
                    {
                        const double fd = (a.gradient[p] - b.gradient[p]) / (2.0 * h);
                        EXPECT_NEAR(base.hessian[p * K + d], fd, 1e-5 * scale)
                            << "path " << path << ", d2 / d theta_" << p << " d theta_" << d << "\n"
                            << source;
                        EXPECT_NEAR(base.hessian[p * K + d], base.hessian[d * K + p], 1e-10 * scale);
                    }
                }
            }
            EXPECT_EQ(inside, 8) << source;
        }
    }

    // The acceptance of L6 (§10): the fuzzy call's factor 2. With the linear
    // ramp the smoothed call (S - K) u(S - K) has, along a path, a second
    // derivative 2 u' that integrates to 2 over the band: its average
    // pathwise gamma is twice Black-Scholes's (the corners' negative mass is
    // invisible). With the C1 ramp the second derivative 2 u' + (S - K) u''
    // integrates to 1, and the pathwise gamma is Black-Scholes's gamma,
    // smoothed by a kernel of width 2 eps (a bias of order eps^2 gamma'',
    // here about 0.1 %, far inside the Monte-Carlo error).
    TEST(ScriptIrSecondOrder, TheSmoothRampRemovesTheFuzzyCallsFactorTwo)
    {
        for (const bool smooth : {true, false})
        {
            const SecondOrderCase sc(kFuzzyCall, Dyn::BlackScholes, fuzzy_settings(2.0, smooth));
            const std::vector<double> theta = sc.theta(); // spot, rate, div, vol
            const double S = theta[0], r = theta[1], q = theta[2], vol = theta[3], K = 100.0;
            const double T = sc.c.dm.t.back();
            const double d1 = (std::log(S / K) + (r - q + 0.5 * vol * vol) * T) / (vol * std::sqrt(T));
            const double bs_gamma =
                std::exp(-q * T) * std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * M_PI) / (S * vol * std::sqrt(T));
            WelfordAccumulator gamma;
            for (int p = 0; p < 40000; ++p)
                gamma.add(sc.at(theta, p).hessian[0]);
            const double expected = smooth ? bs_gamma : 2.0 * bs_gamma;
            EXPECT_NEAR(gamma.mean, expected, 4.0 * gamma.std_error())
                << (smooth ? "C1" : "linear") << " ramp, Black-Scholes gamma " << bs_gamma;
            EXPECT_LT(gamma.std_error(), 0.1 * bs_gamma); // so that a factor 2 cannot hide in the error
        }
    }

    // #361 lot 2: a path-level block's market computations leave the
    // regions. A fuzzy if whose two branches each read exp(theta dat) (a
    // date's discount factor on a forward curve) computes it once, ahead of
    // the if; the value keeps its bits, the adjoint its value to rounding.
    namespace
    {
        ir::Block discount_in_both_branches()
        {
            using ir::Op;
            ir::Builder b;
            const std::int32_t s = b.input(Op::State, 0), th = b.input(Op::Theta, 0), dat = b.input(Op::Data, 0);
            const std::int32_t degree = b.value(Op::Up, s, b.constant(0.5));
            const std::int32_t fi = b.raw(Op::FuzzyIf, degree, -1);
            b.open_scope();
            const std::int32_t t = b.mul(s, b.value(Op::Exp, b.mul(th, dat)));
            b.close_scope();
            const std::int32_t fe = b.raw(Op::FuzzyElse, fi);
            b.at(fi).c = fe;
            b.open_scope();
            const std::int32_t e = b.add(s, b.value(Op::Exp, b.mul(th, dat)));
            b.close_scope();
            const std::int32_t end = b.raw(Op::FuzzyEnd, fi);
            b.at(fe).c = end;
            const std::int32_t phi = b.raw(Op::FuzzyPhi, t, e, fi);
            ir::Block out = b.take();
            out.outs.push_back({Op::State, 0, ir::kPrimal, phi, false});
            return out;
        }

        std::size_t first(const ir::Block &b, ir::Op op)
        {
            for (std::size_t k = 0; k < b.code.size(); ++k)
                if (b.code[k].op == op)
                    return k;
            return b.code.size();
        }
    } // namespace

    TEST(ScriptIrHoist, TheBranchesDiscountFactorIsComputedOnceAheadOfTheIf)
    {
        const ir::Block src = discount_in_both_branches();
        const ir::Block hoisted = ir::hoist_invariants(src);
        const auto exps = [](const ir::Block &b)
        { return std::count_if(b.code.begin(), b.code.end(), [](const ir::Inst &in)
                               { return in.op == ir::Op::Exp; }); };
        ASSERT_EQ(exps(src), 2);
        EXPECT_EQ(exps(hoisted), 1);
        EXPECT_LT(first(hoisted, ir::Op::Exp), first(hoisted, ir::Op::FuzzyIf));

        const ir::Block adj_src = ir::adjoint(src), adj_hoisted = ir::adjoint(hoisted);
        const double theta[1] = {-0.03}, data[1] = {0.75};
        // else alone, blended, then alone
        for (const double s0 : {-1.0, -0.2, 0.1, 0.4, 2.0})
        {
            double prices[2], ds[2], dth[2];
            for (int h = 0; h < 2; ++h)
            {
                const ir::Block &primal = h ? hoisted : src, &adj = h ? adj_hoisted : adj_src;
                std::vector<double> val(std::max(primal.code.size(), adj.code.size()));
                double state[1] = {s0}, state_adjoint[1] = {1.0}, theta_adjoint[1] = {0.0};
                ir::Frame f;
                f.state = state;
                f.theta = theta;
                f.data = data;
                ir::run_block(primal, f, val.data());
                prices[h] = state[0];
                state[0] = s0; // the adjoint recomputes from the checkpointed state
                f.state_adjoint = state_adjoint;
                f.theta_adjoint = theta_adjoint;
                ir::run_block(adj, f, val.data());
                ds[h] = state_adjoint[0];
                dth[h] = theta_adjoint[0];
            }
            EXPECT_EQ(prices[0], prices[1]) << "s = " << s0; // the same bits
            EXPECT_NEAR(ds[1], ds[0], 1e-14 * std::abs(ds[0])) << "s = " << s0;
            EXPECT_NEAR(dth[1], dth[0], 1e-14 * std::abs(dth[0])) << "s = " << s0;
            EXPECT_NE(dth[0], 0.0) << "s = " << s0;
        }
    }

    TEST(ScriptIrHoist, ABlockWithNothingInsideARegionIsUnchanged)
    {
        using ir::Op;
        ir::Builder b;
        const std::int32_t s = b.input(Op::State, 0);
        const std::int32_t df = b.value(Op::Exp, b.mul(b.input(Op::Theta, 0), b.input(Op::Data, 0)));
        const std::int32_t cond = b.value(Op::Gt, s, b.constant(1.0));
        const std::int32_t if_id = b.raw(Op::If, cond);
        b.open_scope();
        const std::int32_t t = b.mul(s, df);
        b.close_scope();
        const std::int32_t else_id = b.raw(Op::Else, if_id);
        const std::int32_t end = b.raw(Op::EndIf, if_id);
        b.at(if_id).b = else_id;
        b.at(if_id).c = end;
        b.at(else_id).c = end;
        const std::int32_t phi = b.raw(Op::Phi, t, s, if_id);
        ir::Block src = b.take();
        src.outs.push_back({Op::State, 0, ir::kPrimal, phi, false});
        EXPECT_EQ(ir::hoist_invariants(src), src);
    }

} // namespace quantModeling
