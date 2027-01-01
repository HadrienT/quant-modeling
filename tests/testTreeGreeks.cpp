// Issue #822: the values of the trees' Greeks, which no test compared with a
// number, and the trinomial tree at a high drift per step.
//
// The references are the Black-Scholes closed form for a European option and
// the ALO engine (testAmericanAlo.cpp holds its price to published values and
// its theta comes from the pricing equation) for an American one. Theta is per
// year, theta = -dV/dT, as in every engine.
//
// Leisen-Reimer and BBSR differentiate by bumps: spot 1 %, vol 1 point, rate
// 10 bp, maturity one day (a tenth of it when shorter). Except for theta, which
// is held to the true derivative as well, the reference takes the same bumps, so
// that the tolerances are the lattice's own error, measured below, and not the
// bumps'.
//
// CRR and the trinomial read delta and gamma from the nodes of the first steps
// (Hull 11e, section 21.1; issue #832): they are held to the true derivatives.
// Their error is first order, C / n on n steps, and C is what the tests bound,
// except near the exercise boundary of an American, where delta's is of order
// one half and gamma jumps.
// The trinomial's vega and rho are central bumps, its theta drops one step.

#include <gtest/gtest.h>

#include "quantModeling/engines/tree/binomial.hpp"
#include "quantModeling/engines/tree/trinomial.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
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

        /// Gamma's unit: the errors of all cases compare once multiplied by it
        /// (the at-the-money gamma is about 0.4 of its inverse).
        Real gamma_unit(const Case &c)
        {
            return c.S * c.vol * std::sqrt(c.T);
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
            const Greeks exact = run(EngineKind::Analytic, c, american).greeks;
            EXPECT_NEAR(*g.theta, *exact.theta, 1.5e-3 * std::abs(*exact.theta)) << c.tag();
            // The vol bump moves the nodes against the strike: 4.3e-3 at most,
            // 3.4e-4 where the strike stays on a node (at the money).
            EXPECT_NEAR(*g.vega, *exact.vega, (c.K == c.S ? 5e-4 : 6e-3) * *exact.vega) << c.tag();
            // The rate does not move the nodes: 6.6e-5 at most. An American's
            // exercise boundary does move with it: 9.3e-4.
            EXPECT_NEAR(*g.rho, *exact.rho, (american ? 1.2e-3 : 1e-4) * std::abs(*exact.rho)) << c.tag();
        };
        for (const Case &c : kEuropean)
            check(c, false);
        for (const Case &c : kAmerican)
            check(c, true);
    }

    // Delta and gamma of both trees, odd and even step counts, strikes on and
    // off the nodes. The largest n * error measured from 50 to 1600 steps is
    // 0.112 (CRR) and 0.114 (trinomial) on delta, 0.319 and 0.252 on gamma in
    // the unit above. Trees rebuilt at bumped spots were off by 0.70 and 0.54
    // of that unit at the money, one year, on 200 steps.
    TEST(TreeGreeks, NodeDeltaAndGammaAgainstTheReferences)
    {
        for (const EngineKind tree : {EngineKind::BinomialTree, EngineKind::TrinomialTree})
        {
            const bool crr = tree == EngineKind::BinomialTree;
            const auto check = [&](const Case &c, bool american)
            {
                const Greeks exact = run(EngineKind::Analytic, c, american).greeks;
                for (const int n : {50, 51, 200, 201, 800})
                {
                    const Greeks g = run(tree, c, american, n).greeks;
                    const auto where = c.tag() + (crr ? " CRR" : " trinomial") + (american ? " American" : "") +
                                       " n=" + std::to_string(n);
                    EXPECT_NEAR(*g.delta, *exact.delta, 0.12 / n) << where;
                    EXPECT_NEAR(*g.gamma * gamma_unit(c), *exact.gamma * gamma_unit(c), (crr ? 0.33 : 0.26) / n)
                        << where;
                }
            };
            for (const Case &c : kEuropean)
                check(c, false);
            for (const Case &c : kAmerican)
                check(c, true);
            // Close to expiry: an hour, then a minute.
            for (const Real T : {1.0 / (365 * 24), 1.0 / (365 * 24 * 60)})
                check({100, 100, T, 0.05, 0.02, 0.2, true}, false);
        }
    }

    // At the money the strike stays on a node (even step counts), so the
    // error's constant does not move and the order can be measured.
    TEST(TreeGreeks, NodeGammaConvergesAtFirstOrder)
    {
        for (const EngineKind tree : {EngineKind::BinomialTree, EngineKind::TrinomialTree})
            for (const bool american : {false, true})
                for (const Case &c : kEuropean)
                {
                    if (c.K != c.S || (american && (c.call || c.r <= 0.0)))
                        continue;
                    const Real exact = *run(EngineKind::Analytic, c, american).greeks.gamma;
                    const auto error = [&](int n)
                    { return *run(tree, c, american, n).greeks.gamma - exact; };
                    const Real e100 = error(100), e400 = error(400), e1600 = error(1600);
                    EXPECT_NEAR(std::log2(e100 / e400), 2.0, 0.03) << c.tag();
                    EXPECT_NEAR(std::log2(e400 / e1600), 2.0, 0.03) << c.tag();
                }
    }

    // Hull 11e, section 21.1, Example 21.2: an American put, S = K = 50,
    // r = 10 %, vol 40 %, five months. By hand on 5 steps: delta -0.41, gamma
    // 0.03; DerivaGem on 50 steps: delta -0.415, gamma 0.034, vega 0.123 and
    // rho -0.072 per point.
    TEST(TreeGreeks, HullExample212)
    {
        const Case c{50, 50, 5.0 / 12.0, 0.10, 0.0, 0.40, false};
        const Greeks five = run(EngineKind::BinomialTree, c, true, 5).greeks;
        EXPECT_NEAR(*five.delta, -0.41, 0.005);
        EXPECT_NEAR(*five.gamma, 0.03, 0.005);
        const Greeks fifty = run(EngineKind::BinomialTree, c, true, 50).greeks;
        EXPECT_NEAR(*fifty.delta, -0.415, 5e-4);
        EXPECT_NEAR(*fifty.gamma, 0.034, 5e-4);
        EXPECT_NEAR(*fifty.vega / 100.0, 0.123, 5e-4);
        EXPECT_NEAR(*fifty.rho / 100.0, -0.072, 5e-4);
    }

    // The nodes gamma is read from must come before expiry: at expiry they hold
    // the payoff's kink, off by up to 0.96 (CRR) and 0.61 (trinomial) of the
    // at-the-money gamma for strikes from 80 to 120.
    TEST(TreeGreeks, GammaIsUnsetWhenTheTreeIsTooShort)
    {
        const Case &c = kEuropean[0];
        for (const bool american : {false, true})
        {
            for (const int n : {1, 2})
                EXPECT_FALSE(run(EngineKind::BinomialTree, c, american, n).greeks.gamma) << n;
            EXPECT_FALSE(run(EngineKind::TrinomialTree, c, american, 1).greeks.gamma);
            // The first count that has a gamma, and delta at every count.
            EXPECT_GT(*run(EngineKind::BinomialTree, c, american, 3).greeks.gamma, 0.0);
            EXPECT_GT(*run(EngineKind::TrinomialTree, c, american, 2).greeks.gamma, 0.0);
            for (const EngineKind tree : {EngineKind::BinomialTree, EngineKind::TrinomialTree})
                for (const int n : {1, 2, 3})
                {
                    const Real delta = *run(tree, c, american, n).greeks.delta;
                    EXPECT_GT(delta, 0.4) << n;
                    EXPECT_LT(delta, 0.8) << n;
                }
        }
    }

    // Exercised at once, far from the boundary: the option is its intrinsic
    // value at every node read, so delta is -1 or 1 and gamma 0. Across the
    // boundary gamma jumps, from 0 to 0.0284 here; the nodes on both sides
    // give a value in between, or just above: the largest measured on spots
    // 0.05 apart is 0.02840 for CRR and 0.02873 for the trinomial.
    TEST(TreeGreeks, ExercisedAtOnce)
    {
        const Case put{60, 100, 1.0, 0.05, 0.02, 0.2, false}, call{100, 60, 0.5, 0.01, 0.06, 0.2, true};
        for (const EngineKind tree : {EngineKind::BinomialTree, EngineKind::TrinomialTree})
            for (const int n : {3, 200, 801})
            {
                const PricingResult p = run(tree, put, true, n), k = run(tree, call, true, n);
                EXPECT_EQ(p.npv, 40.0);
                EXPECT_NEAR(*p.greeks.delta, -1.0, 1e-11);
                EXPECT_NEAR(*p.greeks.gamma, 0.0, 1e-10);
                EXPECT_EQ(k.npv, 40.0);
                EXPECT_NEAR(*k.greeks.delta, 1.0, 1e-11);
                EXPECT_NEAR(*k.greeks.gamma, 0.0, 1e-10);
                for (Real S = 74.0; S <= 82.0; S += 0.5)
                {
                    const Greeks g = run(tree, {S, 100, 1.0, 0.05, 0.02, 0.2, false}, true, n).greeks;
                    EXPECT_GE(*g.delta, -1.0 - 1e-11) << S << " n=" << n;
                    EXPECT_GE(*g.gamma, -1e-10) << S << " n=" << n;
                    EXPECT_LE(*g.gamma, 0.0288) << S << " n=" << n;
                }
            }
    }

    // The same put across its exercise boundary (77.85), where the nodes mix
    // both regions: the largest delta error falls like the node spacing. Times
    // sqrt(n), it is 0.103 to 0.107 (CRR) and 0.175 to 0.186 (trinomial) on
    // spots 0.05 apart, a little less on the ones below.
    TEST(TreeGreeks, NodeDeltaAcrossTheExerciseBoundary)
    {
        for (const EngineKind tree : {EngineKind::BinomialTree, EngineKind::TrinomialTree})
            for (const int n : {50, 200, 800})
            {
                Real worst = 0.0;
                for (Real S = 76.0; S <= 82.0; S += 0.25)
                {
                    const Case c{S, 100, 1.0, 0.05, 0.02, 0.2, false};
                    worst = std::max(worst, std::abs(*run(tree, c, true, n).greeks.delta -
                                                     *run(EngineKind::Analytic, c, true).greeks.delta));
                }
                EXPECT_LT(worst * std::sqrt(Real(n)), tree == EngineKind::BinomialTree ? 0.11 : 0.19) << n;
            }
    }

    // Under 2 % vol the bump is half the vol, not one point, which would go
    // through zero. It is wide for the vol (exact 5.35 at K = 102.02 and 1 %,
    // 6.30 with the bump), so the reference takes it too; what is left is the
    // lattice's error, 0.011 at most on these three strikes. The money is left
    // out: the strike sits on a node there at every vol, and the error is
    // 0.0245, twice the bound (0.06 % of the vega, and falling like 1 / n).
    TEST(TreeGreeks, TrinomialVegaAtLowVol)
    {
        for (const Real vol : {0.02, 0.01, 0.005, 0.002})
            for (const Real m : {-1.5, 1.0, 2.0})
            {
                const Case c{100, 100.0 * std::exp(m * vol), 1.0, 0.02, 0.02, vol, true};
                EXPECT_NEAR(*run(EngineKind::TrinomialTree, c, false, 400).greeks.vega,
                            central(c, false, &Case::vol, 0.5 * vol), 0.012)
                    << c.tag();
            }
    }

    // A vol so low for the drift per step that a bumped lattice has no
    // probabilities: the price is still given. Vega is the difference on the
    // side that exists, here checked against the tree's own prices; rho's bump
    // is halved until both sides exist.
    TEST(TreeGreeks, TrinomialBumpsAtTheEdgeOfTheProbabilities)
    {
        const auto tree = [](Case c, Real d_rate, Real d_vol, int n)
        {
            c.r += d_rate;
            c.vol += d_vol;
            return run(EngineKind::TrinomialTree, c, false, n);
        };
        // |r - q - vol^2 / 2| sqrt(dt) / vol must stay below sqrt(2): it is
        // 0.79 here, 1.58 with the vol one point lower.
        const Case low{100, 105, 1.0, 0.05, 0.0, 0.02, true};
        const PricingResult at_low = tree(low, 0.0, 0.0, 10);
        EXPECT_THROW(tree(low, 0.0, -0.01, 10), InvalidInput);
        EXPECT_NEAR(*at_low.greeks.vega, (tree(low, 0.0, 0.01, 10).npv - at_low.npv) / 0.01, 1e-9);
        EXPECT_NEAR(*at_low.greeks.rho, (tree(low, 1e-3, 0.0, 10).npv - tree(low, -1e-3, 0.0, 10).npv) / 2e-3, 1e-8);
        // 1.40 here, 1.43 with the rate 10 bp higher.
        const Case edge{100, 104.5, 1.0, 0.0444, 0.0, 0.01, true};
        const PricingResult at_edge = tree(edge, 0.0, 0.0, 10);
        EXPECT_THROW(tree(edge, 1e-3, 0.0, 10), InvalidInput);
        Real h = 1e-3;
        for (bool out = true; out;)
        {
            h *= 0.5;
            try
            {
                tree(edge, h, 0.0, 10);
                out = false;
            }
            catch (const InvalidInput &)
            {
            }
        }
        EXPECT_NEAR(*at_edge.greeks.rho, (tree(edge, h, 0.0, 10).npv - tree(edge, -h, 0.0, 10).npv) / (2.0 * h), 1e-8);
    }

    // Issue #874: at the forward, with the higher rate out, the lower side
    // alone gave a rho of 3.9 for 49. The 0.14 % drift
    // is 1 % from the edge of the pricing tree itself, which is coarse there
    // (51.1); one step and no drift has both sides out.
    TEST(TreeGreeks, TrinomialRhoWhenABumpedTreeHasNoProbabilities)
    {
        for (const auto &[drift, steps] : {std::pair<Real, int>{2e-4, 100}, {6e-4, 100}, {8e-4, 100}, {1e-3, 100}, {1.4e-3, 100}, {0.0, 1}})
        {
            const Case c{100, 100.0 * std::exp(drift), 1.0, 0.02 + drift, 0.02, 1e-4, true};
            const Real exact = *run(EngineKind::Analytic, c, false).greeks.rho;
            const PricingResult at = run(EngineKind::TrinomialTree, c, false, steps);
            ASSERT_TRUE(at.greeks.rho) << drift;
            EXPECT_NEAR(*at.greeks.rho, exact, (drift == 1.4e-3 ? 0.05 : 0.02) * exact) << drift << " " << steps;
        }
    }

    // Issue #837: a bumped tree without probabilities no longer refuses the
    // price, whose own tree has some. The greek it was for is unset, every
    // other one is given; no one-sided difference is taken.
    TEST(TreeGreeks, BinomialPriceWhenABumpedTreeHasNoProbabilities)
    {
        const Case low{100, 100, 1.0, 0.02, 0.02, 1e-4, true};
        for (const TreeMethod method : {TreeMethod::CRR, TreeMethod::LeisenReimer, TreeMethod::BBSR})
            for (const bool american : {false, true})
            {
                const auto where = "method " + std::to_string(static_cast<int>(method)) + (american ? " American" : "");
                const auto tree = [&](Case c)
                { return run(EngineKind::BinomialTree, c, american, 100, method); };
                const PricingResult at = tree(low);
                // 0.4 % of the price: CRR's own error at 100 steps, at the money.
                const Real exact = run(EngineKind::Analytic, low, false).npv;
                EXPECT_NEAR(at.npv, exact, 4e-3 * exact) << where;
                // CRR's and BBSR's probabilities depend on the rate against the
                // vol, Leisen-Reimer's on the moneyness: 1 % of spot is 100
                // times the vol, and its delta and gamma are bumped.
                const bool lr = method == TreeMethod::LeisenReimer;
                Case out = low;
                (lr ? out.S : out.r) += lr ? 1.0 : 1e-3;
                EXPECT_THROW(tree(out), InvalidInput) << where;
                EXPECT_EQ(at.greeks.rho.has_value(), lr) << where;
                EXPECT_EQ(at.greeks.delta.has_value(), !lr) << where;
                EXPECT_EQ(at.greeks.gamma.has_value(), !lr) << where;
                ASSERT_TRUE(at.greeks.vega) << where;
                EXPECT_NEAR(*at.greeks.vega, central(low, false, &Case::vol, 0.5e-4), 0.004 * *at.greeks.vega) << where;
                EXPECT_TRUE(at.greeks.theta) << where;
            }
        // Only the higher rate is out here. The difference with the side that
        // is left would give less than 4 for a rho of 49: unset too.
        Case one_side = low;
        one_side.r = 0.0205;
        one_side.K = 100.0 * std::exp(0.0005);
        for (const TreeMethod method : {TreeMethod::CRR, TreeMethod::BBSR})
        {
            Case down = one_side, up = one_side;
            down.r -= 1e-3;
            up.r += 1e-3;
            const PricingResult at = run(EngineKind::BinomialTree, one_side, false, 100, method);
            const Real left = run(EngineKind::BinomialTree, down, false, 100, method).npv;
            EXPECT_THROW(run(EngineKind::BinomialTree, up, false, 100, method), InvalidInput);
            EXPECT_LT((at.npv - left) / 1e-3, 4.0);
            EXPECT_NEAR(*run(EngineKind::Analytic, one_side, false).greeks.rho, 49.0, 0.1);
            EXPECT_FALSE(at.greeks.rho);
        }
        // The pricing tree itself has none: still refused.
        Case none = low;
        none.r = 0.03;
        for (const TreeMethod method : {TreeMethod::CRR, TreeMethod::LeisenReimer, TreeMethod::BBSR})
            EXPECT_THROW(run(EngineKind::BinomialTree, none, false, 100, method), InvalidInput);
    }

    TEST(TreeGreeks, ScaleWithTheNotional)
    {
        const auto greeks = [](bool crr, Real notional)
        {
            const auto model = std::make_shared<BlackScholesModel>(100.0, 0.05, 0.02, 0.2);
            VanillaOption opt(std::make_shared<PlainVanillaPayoff>(OptionType::Put, 105.0),
                              std::make_shared<AmericanExercise>(1.0), notional);
            PricingSettings settings;
            settings.tree_steps = 60;
            const PricingContext ctx{MarketView{}, settings, model};
            if (crr)
            {
                BinomialVanillaEngine engine(ctx);
                return price(opt, engine).greeks;
            }
            TrinomialVanillaEngine engine(ctx);
            return price(opt, engine).greeks;
        };
        for (const bool crr : {true, false})
        {
            const Greeks one = greeks(crr, 1.0), many = greeks(crr, 250.0);
            for (const auto field : {&Greeks::delta, &Greeks::gamma, &Greeks::vega, &Greeks::rho, &Greeks::theta})
                EXPECT_NEAR(*(many.*field), 250.0 * *(one.*field), 1e-12 * std::abs(*(many.*field)));
        }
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

    TEST(TreeGreeks, BbsrWithOneStepIsBlackScholes)
    {
        // BBSR puts the Black-Scholes price of the last step at the last but
        // one date: with one step, that is the root. A call without dividends
        // is never exercised early, so the American price is the closed form,
        // to rounding (issue 1072). At many steps the Richardson extrapolation
        // hides an error of this formula.
        for (const Real vol : {0.1, 0.3, 0.8})
            for (const Real S : {80.0, 100.0, 130.0})
            {
                Case c;
                c.S = S;
                c.K = 100.0;
                c.T = 2.0;
                c.r = 0.05;
                c.q = 0.0;
                c.vol = vol;
                c.call = true;
                EXPECT_NEAR(run(EngineKind::BinomialTree, c, true, 1, TreeMethod::BBSR).npv,
                            run(EngineKind::Analytic, c, false).npv, 1e-11)
                    << c.tag();
            }
    }
} // namespace quantModeling
