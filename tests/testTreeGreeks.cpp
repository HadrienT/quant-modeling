// Issue #822: the values of the trees' Greeks, which no test compared with a
// number, and the trinomial tree at a high drift per step.
//
// The references are the Black-Scholes closed form for a European option and
// the ALO engine (testAmericanAlo.cpp holds its price to published values and
// its theta comes from the pricing equation) for an American one. Theta is per
// year, theta = -dV/dT, as in every engine.
//
// The engines differentiate by bumps: spot 1 %, vol 1 point, rate 10 bp,
// maturity one day (a tenth of it when shorter); the trinomial's vega is
// one-sided and its theta drops one step. Except for theta, which is held to
// the true derivative as well, the reference takes the same bumps, so that the
// tolerances are the lattice's own error, measured below, and not the bumps'.
//
// Not held here: gamma of the CRR and trinomial trees at a maturity where 1 %
// of the spot spans few nodes. It is wrong there (issue #832).

#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        struct Case
        {
            Real S, K, T, r, q, vol;
            bool call;

            std::string tag() const
            {
                return std::string(call ? "call" : "put") + " K=" + std::to_string(K) + " T=" + std::to_string(T) +
                       " r=" + std::to_string(r) + " q=" + std::to_string(q) + " vol=" + std::to_string(vol);
            }
        };

        PricingResult run(EngineKind engine, const Case &c, bool american, int steps = 100,
                          TreeMethod method = TreeMethod::CRR)
        {
            if (american)
            {
                AmericanVanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.vol, c.call};
                in.tree_steps = steps;
                in.tree_method = method;
                return default_registry().price(
                    {InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, engine, PricingInput{in}});
            }
            VanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.vol, c.call};
            in.tree_steps = steps;
            in.tree_method = method;
            return default_registry().price(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        /// The reference price, one input moved by h.
        Real reference(const Case &c, bool american, Real Case::*field, Real h)
        {
            Case x = c;
            x.*field += h;
            return run(EngineKind::Analytic, x, american).npv;
        }

        Real central(const Case &c, bool american, Real Case::*field, Real h)
        {
            return (reference(c, american, field, h) - reference(c, american, field, -h)) / (2.0 * h);
        }

        Real theta_bump(const Case &c)
        {
            return std::min(1.0 / 365.0, 0.1 * c.T);
        }

        // At, in and out of the money; a week; five years; a yield above the
        // rate; no rate at all; a negative rate.
        const Case kEuropean[] = {
            {100, 100, 1.0, 0.05, 0.02, 0.2, true}, {100, 100, 1.0, 0.05, 0.02, 0.2, false}, {100, 90, 1.0, 0.05, 0.02, 0.2, true}, {100, 110, 1.0, 0.05, 0.02, 0.2, false}, {100, 100, 0.02, 0.05, 0.02, 0.2, true}, {100, 102, 0.02, 0.05, 0.02, 0.2, false}, {100, 105, 5.0, 0.03, 0.0, 0.3, true}, {100, 95, 0.5, 0.01, 0.06, 0.25, true}, {100, 95, 0.5, 0.01, 0.06, 0.25, false}, {100, 100, 1.0, 0.0, 0.0, 0.2, true}, {100, 100, 2.0, -0.01, 0.01, 0.15, false}};

        // Early exercise worth something, within reach of the ALO engine.
        const Case kAmerican[] = {
            {100, 100, 1.0, 0.05, 0.02, 0.2, false}, {100, 90, 1.0, 0.05, 0.02, 0.2, false}, {100, 110, 1.0, 0.05, 0.02, 0.2, false}, {100, 100, 0.02, 0.05, 0.02, 0.2, false}, {100, 102, 0.02, 0.05, 0.02, 0.2, false}, {100, 105, 5.0, 0.03, 0.0, 0.3, false}, {100, 95, 0.5, 0.01, 0.06, 0.25, true}, {100, 100, 1.0, 0.05, 0.05, 0.2, true}};
    } // namespace

    // Leisen-Reimer at 401 steps, European: second order, so what is left of
    // theta's error is the one-day bump's, h^2 / 6 d3V/dT3.
    TEST(TreeGreeks, LeisenReimerEuropeanAgainstTheClosedForm)
    {
        for (const Case &c : kEuropean)
        {
            const Greeks g = run(EngineKind::BinomialTree, c, false, 401, TreeMethod::LeisenReimer).greeks;
            const Greeks exact = run(EngineKind::Analytic, c, false).greeks;
            const Real hT = theta_bump(c), v = reference(c, false, &Case::S, 0.0);
            // d3V/dT3 of the closed form, for the bias of the bump.
            const Real bias = -(central(c, false, &Case::T, hT) - central(c, false, &Case::T, 0.5 * hT)) * 4.0 / 3.0;
            EXPECT_NEAR(*g.theta, *exact.theta + bias, 1e-5 + 0.02 * std::abs(bias)) << c.tag();
            EXPECT_NEAR(*g.delta, central(c, false, &Case::S, 1.0), 4e-7) << c.tag();
            EXPECT_NEAR(*g.gamma, reference(c, false, &Case::S, 1.0) - 2.0 * v + reference(c, false, &Case::S, -1.0),
                        3e-7)
                << c.tag();
            EXPECT_NEAR(*g.vega, central(c, false, &Case::vol, 0.01), 4e-5) << c.tag();
            EXPECT_NEAR(*g.rho, central(c, false, &Case::r, 1e-3), 1e-4) << c.tag();
        }
    }

    // BBSR, the default American tree, at 800 steps.
    TEST(TreeGreeks, BbsrAmericanAgainstAlo)
    {
        for (const Case &c : kAmerican)
        {
            const Greeks g = run(EngineKind::BinomialTree, c, true, 800, TreeMethod::BBSR).greeks;
            const Greeks exact = run(EngineKind::Analytic, c, true).greeks;
            const Real hT = theta_bump(c), v = reference(c, true, &Case::S, 0.0);
            const Real bias = -(central(c, true, &Case::T, hT) - central(c, true, &Case::T, 0.5 * hT)) * 4.0 / 3.0;
            EXPECT_NEAR(*g.theta, *exact.theta + bias, 1e-3) << c.tag();
            EXPECT_NEAR(*g.delta, central(c, true, &Case::S, 1.0), 1.5e-4) << c.tag();
            EXPECT_NEAR(*g.gamma, reference(c, true, &Case::S, 1.0) - 2.0 * v + reference(c, true, &Case::S, -1.0),
                        3e-4)
                << c.tag();
            EXPECT_NEAR(*g.vega, central(c, true, &Case::vol, 0.01), 8e-3) << c.tag();
            EXPECT_NEAR(*g.rho, central(c, true, &Case::r, 1e-3), 6e-2) << c.tag();
        }
    }

    // The trinomial's theta is first order in the step: at the money, where
    // the strike stays on a node, its error halves when the steps double.
    TEST(TreeGreeks, TrinomialThetaConvergesAtFirstOrder)
    {
        for (const bool american : {false, true})
            for (const Case &c : kEuropean)
            {
                if (c.K != c.S || (american && (c.call || c.r <= 0.0)))
                    continue;
                const Real exact = *run(EngineKind::Analytic, c, american).greeks.theta;
                const auto error = [&](int n)
                { return *run(EngineKind::TrinomialTree, c, american, n).greeks.theta - exact; };
                const Real e200 = error(200), e400 = error(400), e800 = error(800);
                EXPECT_NEAR(std::log2(e200 / e400), 1.0, 0.1) << c.tag();
                EXPECT_NEAR(std::log2(e400 / e800), 1.0, 0.1) << c.tag();
                EXPECT_LT(std::abs(e800), 1.5e-3 * std::abs(exact)) << c.tag();
            }
    }

    // Every case, strikes between nodes included, at 800 steps.
    TEST(TreeGreeks, TrinomialAgainstTheReferences)
    {
        const auto check = [](const Case &c, bool american)
        {
            const Greeks g = run(EngineKind::TrinomialTree, c, american, 800).greeks;
            const Real exact = *run(EngineKind::Analytic, c, american).greeks.theta;
            EXPECT_NEAR(*g.theta, exact, 1.5e-3 * std::abs(exact)) << c.tag();
            EXPECT_NEAR(*g.delta, central(c, american, &Case::S, 1.0), 5e-3) << c.tag();
            const Real v = reference(c, american, &Case::S, 0.0);
            const Real vega = (reference(c, american, &Case::vol, 0.01) - v) / 0.01;
            EXPECT_NEAR(*g.vega, vega, 6e-3 * vega) << c.tag();
            if (c.T < 0.05) // 1 % of the spot is 6 nodes or more
            {
                const Real gamma =
                    reference(c, american, &Case::S, 1.0) - 2.0 * v + reference(c, american, &Case::S, -1.0);
                EXPECT_NEAR(*g.gamma, gamma, 6e-3 * gamma) << c.tag();
            }
        };
        for (const Case &c : kEuropean)
            check(c, false);
        for (const Case &c : kAmerican)
            check(c, true);
    }

    // CRR at the money, European: the strike on a node, first order as well.
    TEST(TreeGreeks, CrrEuropeanAtTheMoney)
    {
        for (const Case &c : kEuropean)
        {
            if (c.K != c.S)
                continue;
            const Real hT = theta_bump(c);
            const Real theta = -central(c, false, &Case::T, hT), vega = central(c, false, &Case::vol, 0.01),
                       rho = central(c, false, &Case::r, 1e-3);
            const Greeks g400 = run(EngineKind::BinomialTree, c, false, 400).greeks;
            const Greeks g800 = run(EngineKind::BinomialTree, c, false, 800).greeks;
            EXPECT_NEAR(std::log2((*g400.theta - theta) / (*g800.theta - theta)), 1.0, 0.02) << c.tag();
            EXPECT_NEAR(std::log2((*g400.vega - vega) / (*g800.vega - vega)), 1.0, 0.02) << c.tag();
            EXPECT_NEAR(*g800.theta, theta, 6e-4 * std::abs(theta)) << c.tag();
            EXPECT_NEAR(*g800.vega, vega, 4e-4 * vega) << c.tag();
            EXPECT_NEAR(*g800.rho, rho, 1e-4 * std::abs(rho)) << c.tag();
        }
    }

    // A high drift per step: |r - q| up to 40 % against a vol of 10 %, where
    // the nu^2 dt^2 of the second moment weighs on the probabilities. Parity
    // holds to rounding (the lattice matches the forward exactly, #484) and
    // the price reaches the closed form at first order.
    TEST(TrinomialTree, HighDriftPerStep)
    {
        for (const auto &[r, q] : {std::pair<Real, Real>{0.40, 0.0}, {0.0, 0.40}, {0.25, 0.05}})
        {
            const Real T = 1.0, vol = 0.10, F = 100.0 * std::exp((r - q) * T);
            Case c{100.0, F, T, r, q, vol, true}; // at the forward, where the drift is all there is
            Case put = c;
            put.call = false;
            const Real exact = run(EngineKind::Analytic, c, false).npv;
            // Off its nodes the strike makes the error's constant move with n
            // (n times the error: -0.15 to 0.38 here), so it is bounded
            // rather than fitted.
            for (const int n : {50, 200, 800, 3200})
            {
                const Real call_price = run(EngineKind::TrinomialTree, c, false, n).npv;
                EXPECT_NEAR(call_price, exact, 0.42 / n) << c.tag() << " n=" << n;
                EXPECT_NEAR(run(EngineKind::TrinomialTree, put, false, n).npv, call_price, 1e-12)
                    << c.tag() << " n=" << n;
            }
        }
    }
} // namespace quantModeling
