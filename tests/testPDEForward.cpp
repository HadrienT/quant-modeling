// The forward 1D PDE as the exact adjoint of the backward scheme
// (blueprint/wp/33-pde.md lot P2, issue #460): one solve for the whole
// C(K, T), mass and forward conserved, the backward price recovered to
// rounding.
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace quantModeling
{
    namespace
    {
        Real N(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        Real black_call(Real F, Real K, Real sd)
        {
            const Real d1 = std::log(F / K) / sd + 0.5 * sd;
            return F * N(d1) - K * N(d1 - sd);
        }

        /// A skewed, term-structured local vol.
        GridLocalVol skewed()
        {
            std::vector<Real> Ks = {40, 60, 80, 90, 100, 110, 120, 140, 180, 250};
            std::vector<Real> Ts = {0.05, 0.25, 0.5, 1.0, 2.0, 5.0};
            std::vector<Real> v;
            for (Real k : Ks)
                for (Real t : Ts)
                    v.push_back(0.18 + 0.3 * (100.0 - k) / 100.0 + 0.03 * t);
            return GridLocalVol(Ks, Ts, v);
        }

        ForwardCurve curve_with_dividend()
        {
            const Real eps = 1.0 / (365.0 * 86400.0);
            std::vector<Time> t = {0.3, 0.3 + eps, 1.0, 2.0};
            std::vector<Real> f, df;
            for (Time u : t)
            {
                f.push_back(100.0 * std::exp(0.03 * u) * (u > 0.3 ? 0.97 : 1.0));
                df.push_back(std::exp(-0.04 * u));
            }
            return ForwardCurve::from_pillars(100.0, t, f, df);
        }
    } // namespace

    TEST(PDEForward, SumOfPTimesPayoffIsTheBackwardPrice)
    {
        const GridLocalVol vol = skewed();
        const pde::LocalVolPdeModel1D model(curve_with_dividend(), vol);
        const std::vector<Time> mats = {0.25, 0.5, 1.0, 2.0};
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, mats);
        for (std::size_t k = 0; k < mats.size(); ++k)
        {
            const Real F = model.forward_curve().forward(mats[k]);
            for (Real K : {70.0, 95.0, 100.0, 130.0})
            {
                for (bool call : {true, false})
                {
                    const auto g = [&](Real x)
                    { return std::max(call ? F * std::exp(x) - K : K - F * std::exp(x), 0.0); };
                    const std::vector<Real> uT = pde::cell_average_payoff(sol.grid, g, {std::log(K / F)});
                    Real forward_price = 0.0;
                    for (std::size_t i = 0; i < uT.size(); ++i)
                        forward_price += sol.p[k][i] * uT[i];
                    const std::vector<Real> u0 = pde::solve_backward_on_plan(model, sol.grid, sol.plan, mats[k], uT);
                    EXPECT_NEAR(forward_price, u0[sol.grid.anchor], 1e-12 * std::max(K, 1.0))
                        << "T=" << mats[k] << " K=" << K;
                }
            }
        }
    }

    TEST(PDEForward, MassAndForwardAreConserved)
    {
        const GridLocalVol vol = skewed();
        const pde::LocalVolPdeModel1D model(curve_with_dividend(), vol);
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, {0.1, 0.5, 1.0, 2.0});
        for (std::size_t k = 0; k < sol.p.size(); ++k)
        {
            EXPECT_NEAR(sol.mass(k), 1.0, 1e-12);
            EXPECT_NEAR(sol.forward_ratio(k), 1.0, 1e-12);
            for (Real v : sol.p[k])
                EXPECT_GT(v, -1e-14); // monotone: no negative probability
        }
    }

    TEST(PDEForward, FlatVolCallsAreBlackOnTheForward)
    {
        const FlatVol vol(0.25);
        const ForwardCurve curve = curve_with_dividend();
        const pde::LocalVolPdeModel1D model(curve, vol);
        const std::vector<Time> mats = {0.25, 1.0, 2.0};
        pde::PdeForwardSettings s;
        s.space_intervals = 800;
        s.time_steps = 400;
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, mats, s);
        const std::vector<Real> strikes = {60, 80, 90, 100, 110, 125, 160};
        for (std::size_t k = 0; k < mats.size(); ++k)
        {
            const Real F = curve.forward(mats[k]);
            const std::vector<Real> c = pde::forward_calls(sol, model, k, strikes);
            for (std::size_t j = 0; j < strikes.size(); ++j)
                EXPECT_NEAR(c[j], black_call(F, strikes[j], 0.25 * std::sqrt(mats[k])), 2e-4 * F)
                    << "T=" << mats[k] << " K=" << strikes[j];
        }
    }

    TEST(PDEForward, CallsAreConvexAndDecreasingInStrike)
    {
        const GridLocalVol vol = skewed();
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(100.0, 0.02, 0.01), vol);
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, {1.0});
        std::vector<Real> strikes;
        for (int i = 0; i < 60; ++i)
            strikes.push_back(50.0 + 2.5 * i);
        const std::vector<Real> c = pde::forward_calls(sol, model, 0, strikes);
        for (std::size_t i = 1; i + 1 < c.size(); ++i)
        {
            EXPECT_LE(c[i], c[i - 1]);
            EXPECT_GE(c[i - 1] - 2.0 * c[i] + c[i + 1], -1e-12) << "K=" << strikes[i];
        }
    }

    // Issue #693 (the forward side of #686): a local vol that jumps in time
    // (dupire_from_svi puts two columns 1e-9 apart at every expiry) is second
    // order in time once the plan lands on the jump and each step reads its
    // own side's vol. A step across it, or one that starts on it (a maturity
    // on an expiry) and read the vol before it, was first order. Flat in the
    // strike, the call is Black on the integrated variance.
    TEST(PDEForward, ALocalVolJumpInTimeKeepsSecondOrder)
    {
        const Real S = 100.0, T = 1.0, t_jump = 0.3713, lo = 0.15, hi = 0.35, K = 102.0;
        const GridLocalVol vol({50.0, 200.0}, {0.2, t_jump, t_jump * (1.0 + 1e-9), 0.8},
                               {lo, lo, hi, hi, lo, lo, hi, hi});
        const ForwardCurve curve = ForwardCurve::flat(S, 0.03, 0.01);
        const pde::LocalVolPdeModel1D model(curve, vol);
        // A maturity on the jump: the step after it starts there.
        const std::vector<Time> mats = {t_jump, T};
        const auto solve = [&](std::size_t steps)
        {
            pde::PdeForwardSettings s;
            s.space_intervals = 800;
            s.time_steps = steps;
            return pde::solve_forward_1d(model, mats, s);
        };
        const auto call = [&](std::size_t steps)
        { return pde::forward_calls(solve(steps), model, 1, {K})[0]; };
        // Steps that never land on t = 0.3713 by themselves.
        const Real fine = call(6400);
        std::vector<Real> err;
        for (std::size_t steps : {50, 100, 200, 400})
            err.push_back(std::abs(call(steps) - fine));
        const Real order = std::log2(err[1] / err[3]) / 2.0;
        std::printf("errors %.3e %.3e %.3e %.3e, order %.2f\n", err[0], err[1], err[2], err[3], order);
        // Measured (2026-12-16) 2.00 (errors 1.07e-3, 2.6e-4, 6.5e-5,
        // 1.6e-5); before #693 1.04 (7.0e-2, 3.4e-2, 1.7e-2, 8.1e-3), and
        // with the maturity at T alone an erratic 8.4e-3 / 2.6e-2 / 8.1e-3 /
        // 5.3e-4, the error set by where the jump fell inside its step.
        EXPECT_GT(order, 1.8) << "errors " << err[0] << " " << err[1] << " " << err[2] << " " << err[3];
        EXPECT_LT(order, 2.3);
        const Real F = curve.forward(T), sd = std::sqrt(lo * lo * t_jump + hi * hi * (T - t_jump));
        // 6400 steps: 3e-5 under Black on the integrated variance (11.85856),
        // the 800 cells' error.
        EXPECT_NEAR(fine, black_call(F, K, sd), 1e-4);

        // The backward solve on the same plan reads the same sides: the
        // forward stays its exact adjoint across the jump.
        const pde::PdeForwardSolution sol = solve(100);
        const auto g = [&](Real x)
        { return std::max(F * std::exp(x) - K, 0.0); };
        const std::vector<Real> uT = pde::cell_average_payoff(sol.grid, g, {std::log(K / F)});
        Real forward_price = 0.0;
        for (std::size_t i = 0; i < uT.size(); ++i)
            forward_price += sol.p[1][i] * uT[i];
        const std::vector<Real> u0 = pde::solve_backward_on_plan(model, sol.grid, sol.plan, T, uT);
        EXPECT_NEAR(forward_price, u0[sol.grid.anchor], 1e-12 * K);
    }

    // Issue #708: a proportional dividend makes S = F(t) e^x jump at a fixed
    // x, so a local vol that depends on the strike jumps there in time.
    // LocalVolPdeModel1D::time_jumps lists the forward's jumps beside the
    // grid's expiries and the plan lands on them (#693): second order, as
    // in 't Hout & Wyns' smooth-coefficient case (arxiv-1508.04296) on
    // either side. A dividend of 3 % at 0.3713, where no step count below
    // lands by itself.
    TEST(PDEForward, AProportionalDividendKeepsSecondOrder)
    {
        const Real T = 1.0, t_div = 0.3713, K = 102.0;
        const Real eps = 1.0 / (365.0 * 86400.0);
        std::vector<Time> pt = {t_div, t_div + eps, 1.0, 2.0};
        std::vector<Real> pf, pd;
        for (Time u : pt)
        {
            pf.push_back(100.0 * std::exp(0.03 * u) * (u > t_div ? 0.97 : 1.0));
            pd.push_back(std::exp(-0.04 * u));
        }
        const ForwardCurve curve = ForwardCurve::from_pillars(100.0, pt, pf, pd);
        const GridLocalVol vol = skewed();
        const pde::LocalVolPdeModel1D model(curve, vol);
        ASSERT_EQ(model.time_jumps().size(), 1u);
        const auto call = [&](std::size_t steps)
        {
            pde::PdeForwardSettings s;
            s.space_intervals = 800;
            s.time_steps = steps;
            return pde::forward_calls(pde::solve_forward_1d(model, {T}, s), model, 0, {K})[0];
        };
        const Real fine = call(6400);
        std::vector<Real> err;
        for (std::size_t steps : {50, 100, 200, 400})
            err.push_back(std::abs(call(steps) - fine));
        const Real order = std::log2(err[1] / err[3]) / 2.0;
        std::printf("errors %.3e %.3e %.3e %.3e, order %.2f\n", err[0], err[1], err[2], err[3], order);
        // Measured (2026-12-17): 7.2e-4, 1.9e-4, 4.9e-5, 1.2e-5, order 2.00
        // (already so since #693: this pins it).
        EXPECT_GT(order, 1.8) << "errors " << err[0] << " " << err[1] << " " << err[2] << " " << err[3];
        EXPECT_LT(order, 2.3);
    }

    // land_on_jumps keeps the step count and moves the nearer node onto each
    // jump; two jumps in one step insert a node.
    TEST(PDEForward, LandOnJumpsMovesTheNearerNode)
    {
        std::vector<Time> nodes = {0.0, 0.1, 0.2, 0.3, 0.4};
        pde::land_on_jumps(nodes, {0.13, 0.26, 0.28, 0.4 - 1e-7, 0.5});
        // 0.13 moves 0.1; 0.26 moves 0.3; 0.28 falls between two moved
        // nodes and is inserted; 0.4 - 1e-7 is the end's (within
        // kJumpSegment); 0.5 is outside.
        const std::vector<Time> expected = {0.0, 0.13, 0.2, 0.26, 0.28, 0.4};
        ASSERT_EQ(nodes.size(), expected.size());
        for (std::size_t k = 0; k < nodes.size(); ++k)
            EXPECT_DOUBLE_EQ(nodes[k], expected[k]) << k;
    }

} // namespace quantModeling
