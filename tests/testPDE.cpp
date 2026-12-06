// The 1D PDE engine (blueprint/wp/33-pde.md, lot P0, issue #458).
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        struct Case
        {
            Real S, K, T, r, q, sigma;
            bool call;
        };

        PricingResult price(const Case &c, EngineKind engine, int cells = 400, int steps = 200,
                            PdeScheme scheme = PdeScheme::CrankNicolsonRannacher)
        {
            VanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call};
            in.pde_space_steps = cells;
            in.pde_time_steps = steps;
            PricingRequest request{InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, engine,
                                   PricingInput{in}};
            if (engine != EngineKind::PDEFiniteDifference)
                return default_registry().price(request);
            // The scheme is not a registry input: go through the solver.
            const FlatVol vol(c.sigma);
            const pde::LocalVolPdeModel1D model(ForwardCurve::flat(c.S, c.r, c.q), vol);
            pde::PdeProblem1D problem;
            problem.maturity = c.T;
            problem.payoff = [c](Real s)
            { return c.call ? std::max(s - c.K, 0.0) : std::max(c.K - s, 0.0); };
            problem.kinks = {c.K};
            pde::PdeSettings1D settings;
            settings.space_intervals = static_cast<std::size_t>(cells);
            settings.time_steps = static_cast<std::size_t>(steps);
            settings.march.scheme = scheme;
            const auto sol = pde::solve_pde_1d(problem, model, settings);
            PricingResult out;
            out.npv = sol.value;
            out.greeks.delta = sol.delta;
            out.greeks.gamma = sol.gamma;
            out.greeks.theta = sol.theta;
            return out;
        }

        Real closed_form(const Case &c)
        {
            return price(c, EngineKind::Analytic).npv;
        }

        const std::vector<PdeScheme> kSchemes = {PdeScheme::CrankNicolsonRannacher, PdeScheme::TrBdf2};

        // Issue #411's table: Longstaff & Schwartz (2001), European column,
        // r = 6 %, q = 0, where the old grid (ln(S/K) in [-1, 1]) was off by
        // up to 20 %.
        const std::vector<Case> kIssue411 = {
            {100, 100, 1, 0.06, 0.0, 0.2, false},
            {36, 40, 1, 0.06, 0.0, 0.4, false},
            {36, 40, 2, 0.06, 0.0, 0.4, false},
            {100, 100, 2, 0.06, 0.0, 0.4, false},
            {100, 100, 1, 0.06, 0.0, 0.6, true},
        };

        // A spread of moneyness, maturity, vol and carry.
        const std::vector<Case> kSpread = {
            {100, 100, 1.0, 0.05, 0.02, 0.20, true},
            {100, 80, 1.0, 0.05, 0.02, 0.20, false},
            {100, 130, 0.5, 0.03, 0.00, 0.30, true},
            {100, 100, 5.0, 0.04, 0.03, 0.25, false},
            {100, 100, 0.05, 0.05, 0.00, 0.20, true},
            {50, 60, 2.0, -0.01, 0.01, 0.50, false},
        };
    } // namespace

    TEST(PDE1D, Issue411TableWithin1e4Relative)
    {
        for (PdeScheme scheme : kSchemes)
            for (const Case &c : kIssue411)
            {
                const Real ref = closed_form(c);
                const Real pde = price(c, EngineKind::PDEFiniteDifference, 400, 200, scheme).npv;
                EXPECT_NEAR(pde, ref, 1e-4 * ref)
                    << "S=" << c.S << " K=" << c.K << " T=" << c.T << " sigma=" << c.sigma
                    << " scheme=" << static_cast<int>(scheme);
            }
    }

    TEST(PDE1D, RegistryRoutePricesTheSpread)
    {
        for (const Case &c : kSpread)
        {
            const Real ref = closed_form(c);
            VanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call};
            in.pde_space_steps = 400;
            in.pde_time_steps = 200;
            const PricingResult r = default_registry().price(PricingRequest{
                InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference,
                PricingInput{in}});
            EXPECT_NEAR(r.npv, ref, 2e-4 * std::max(ref, 1.0)) << "K=" << c.K << " T=" << c.T;
            EXPECT_NE(r.diagnostics.find("PDE"), std::string::npos);
        }
    }

    // Space and time refined together: the error falls by about 4 per
    // doubling (log-log slope 2).
    TEST(PDE1D, SecondOrderInSpaceAndTime)
    {
        for (PdeScheme scheme : kSchemes)
            for (const Case &c : kSpread)
            {
                const Real ref = closed_form(c);
                std::vector<Real> err;
                for (int k = 0; k < 4; ++k)
                    err.push_back(std::abs(
                        price(c, EngineKind::PDEFiniteDifference, 100 << k, 50 << k, scheme).npv - ref));
                const Real order = std::log2(err[1] / err[3]) / 2.0;
                EXPECT_GT(order, 1.7) << "K=" << c.K << " T=" << c.T << " scheme=" << static_cast<int>(scheme)
                                      << " errors " << err[0] << " " << err[1] << " " << err[2] << " "
                                      << err[3];
                EXPECT_LT(order, 2.5) << "K=" << c.K << " T=" << c.T << " scheme=" << static_cast<int>(scheme);
            }
    }

    // The operator annihilates 1 and e^x exactly, so C - P is the discounted
    // forward minus the discounted strike to rounding.
    TEST(PDE1D, PutCallParityToRounding)
    {
        for (const Case &c : kSpread)
        {
            Case put = c, call = c;
            put.call = false;
            call.call = true;
            const Real C = price(call, EngineKind::PDEFiniteDifference).npv;
            const Real P = price(put, EngineKind::PDEFiniteDifference).npv;
            const Real rhs = c.S * std::exp(-c.q * c.T) - c.K * std::exp(-c.r * c.T);
            EXPECT_NEAR(C - P, rhs, 1e-10 * c.S) << "K=" << c.K << " T=" << c.T;
        }
    }

    TEST(PDE1D, ForwardContractIsExact)
    {
        const FlatVol vol(0.3);
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.05, 0.02);
        const pde::LocalVolPdeModel1D model(curve, vol);
        pde::PdeProblem1D problem;
        problem.maturity = 2.0;
        problem.payoff = [](Real s)
        { return s; };
        const auto sol = pde::solve_pde_1d(problem, model, pde::PdeSettings1D{});
        EXPECT_NEAR(sol.value, curve.discount(2.0) * curve.forward(2.0), 1e-12 * 100.0);
        EXPECT_NEAR(sol.delta, std::exp(-0.02 * 2.0), 1e-12);
        EXPECT_NEAR(sol.gamma, 0.0, 1e-12);
    }

    TEST(PDE1D, GreeksMatchTheClosedForm)
    {
        for (const Case &c : kSpread)
        {
            if (c.T < 0.1)
                continue; // gamma near expiry needs a finer grid than the default
            const PricingResult ana = price(c, EngineKind::Analytic);
            const PricingResult pde = price(c, EngineKind::PDEFiniteDifference, 800, 400);
            EXPECT_NEAR(*pde.greeks.delta, *ana.greeks.delta, 1e-5) << "K=" << c.K << " T=" << c.T;
            EXPECT_NEAR(*pde.greeks.gamma, *ana.greeks.gamma, 1e-5 * std::max(1.0, *ana.greeks.gamma * 1e2))
                << "K=" << c.K << " T=" << c.T;
            EXPECT_NEAR(*pde.greeks.theta, *ana.greeks.theta, 1e-3) << "K=" << c.K << " T=" << c.T;
        }
    }

    // The engine's discretisation bias, (coarse - fine)/3, against the true
    // error: same sign and within a factor of 2 where the error is resolved.
    TEST(PDE1D, ErrorEstimateTracksTheTrueError)
    {
        for (const Case &c : kSpread)
            for (int cells : {100, 200, 400})
            {
                const Real ref = closed_form(c);
                const PricingResult r = price(c, EngineKind::PDEFiniteDifference, cells, cells / 2);
                // Through the registry: it is the engine that estimates.
                VanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call};
                in.pde_space_steps = cells;
                in.pde_time_steps = cells / 2;
                const PricingResult e = default_registry().price(PricingRequest{
                    InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes,
                    EngineKind::PDEFiniteDifference, PricingInput{in}});
                ASSERT_TRUE(e.discretisation_bias.has_value());
                const Real truth = r.npv - ref;
                const Real est = *e.discretisation_bias;
                if (std::abs(truth) < 1e-7)
                    continue;
                EXPECT_LT(std::abs(est - truth), 0.5 * std::abs(truth) + 1e-7)
                    << "K=" << c.K << " T=" << c.T << " cells=" << cells << " truth=" << truth
                    << " est=" << est;
            }
    }

    TEST(PDE1D, StableWhenSpaceIsMuchFinerThanTime)
    {
        const Case c{100, 100, 1.0, 0.05, 0.02, 0.2, true};
        const Real ref = closed_form(c);
        for (PdeScheme scheme : kSchemes)
        {
            const PricingResult r = price(c, EngineKind::PDEFiniteDifference, 2000, 20, scheme);
            EXPECT_NEAR(r.npv, ref, 5e-3 * ref) << "scheme=" << static_cast<int>(scheme);
            EXPECT_GT(*r.greeks.gamma, 0.0);
        }
    }

    TEST(PDE1D, RefusesTooFewCellsOrSteps)
    {
        const Case c{100, 100, 1.0, 0.05, 0.02, 0.2, true};
        EXPECT_THROW(price(c, EngineKind::PDEFiniteDifference, 2, 50), std::exception);
        VanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call};
        in.pde_space_steps = 4;
        in.pde_time_steps = 50;
        EXPECT_THROW(default_registry().price(PricingRequest{InstrumentKind::EquityVanillaOption,
                                                             ModelKind::BlackScholes,
                                                             EngineKind::PDEFiniteDifference,
                                                             PricingInput{in}}),
                     std::exception);
    }

} // namespace quantModeling
