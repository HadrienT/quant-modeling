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

#include <cmath>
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

} // namespace quantModeling
