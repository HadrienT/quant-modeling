// The 1D PDE engine (blueprint/wp/33-pde.md, lots P0 and P1, issues #458
// and #459).
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/volatility.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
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
        in.pde_space_steps = 8; // the engine's error estimate needs 16
        in.pde_time_steps = 50;
        EXPECT_THROW(default_registry().price(PricingRequest{InstrumentKind::EquityVanillaOption,
                                                             ModelKind::BlackScholes,
                                                             EngineKind::PDEFiniteDifference,
                                                             PricingInput{in}}),
                     std::exception);
    }

    // ---- Lot P1: early exercise and digitals -------------------------------

    namespace
    {
        Real vanilla_payoff(const Case &c, Real s)
        {
            return c.call ? std::max(s - c.K, 0.0) : std::max(c.K - s, 0.0);
        }

        /// A vanilla with the given exercise, straight through the solver.
        pde::PdeSolution1D solve_vanilla(const Case &c, std::optional<pde::PdeExercise> ex, int cells = 400,
                                         int steps = 200, PdeScheme scheme = PdeScheme::Auto,
                                         pde::LcpMethod lcp = pde::LcpMethod::Auto)
        {
            const FlatVol vol(c.sigma);
            const pde::LocalVolPdeModel1D model(ForwardCurve::flat(c.S, c.r, c.q), vol);
            pde::PdeProblem1D problem;
            problem.maturity = c.T;
            problem.payoff = [c](Real s)
            { return vanilla_payoff(c, s); };
            problem.kinks = {c.K};
            problem.exercise = std::move(ex);
            pde::PdeSettings1D settings;
            settings.space_intervals = static_cast<std::size_t>(cells);
            settings.time_steps = static_cast<std::size_t>(steps);
            settings.march.scheme = scheme;
            settings.lcp = lcp;
            return pde::solve_pde_1d(problem, model, settings);
        }

        pde::PdeExercise american(const Case &c)
        {
            return {[c](Real s)
                    { return vanilla_payoff(c, s); },
                    true,
                    {}};
        }

        pde::PdeExercise bermudan(const Case &c, std::vector<Time> dates)
        {
            return {[c](Real s)
                    { return vanilla_payoff(c, s); }, false, std::move(dates)};
        }

        PricingResult price_american(const Case &c, EngineKind engine, int cells = 400, int steps = 200)
        {
            AmericanVanillaBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call};
            in.pde_space_steps = cells;
            in.pde_time_steps = steps;
            in.tree_steps = 2000;
            return default_registry().price(PricingRequest{InstrumentKind::EquityAmericanVanillaOption,
                                                           ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        const std::vector<Case> kAmericans = {
            {36, 40, 1, 0.06, 0.0, 0.2, false},
            {40, 40, 2, 0.06, 0.0, 0.4, false},
            {44, 40, 1, 0.06, 0.0, 0.2, false},
            {100, 100, 1, 0.03, 0.05, 0.3, true},
            {100, 90, 0.25, 0.05, 0.0, 0.25, false},
            {100, 110, 3, 0.02, 0.04, 0.2, true},
        };
    } // namespace

    // Longstaff & Schwartz (2001), Table 1, the finite-difference column
    // (r = 6 %, K = 40), quoted to three decimals. Their "American" put is
    // exercisable 50 times a year, a Bermudan, worth 0.003 to 0.009 less
    // than the American (on which a 2000-step binomial and this engine
    // agree, AmericanConverges). Measured on 2026-12-05: the one-year rows
    // match the 50-a-year Bermudan within 1e-3; the two-year rows lie
    // between that Bermudan and the American (S = 44, sigma = 0.4 is the
    // American's 5.6467), the table's own grid error. So the table checks
    // the Bermudan at one year, and bounds the American within the golden
    // cases' 1e-2 everywhere.
    TEST(PDE1D, BermudanPutMatchesLongstaffSchwartzTable)
    {
        struct Row
        {
            Real S, sigma, T, value;
        };
        const std::vector<Row> table = {
            {36, 0.2, 1, 4.478},
            {36, 0.2, 2, 4.840},
            {36, 0.4, 1, 7.101},
            {36, 0.4, 2, 8.508},
            {38, 0.2, 1, 3.250},
            {38, 0.2, 2, 3.745},
            {38, 0.4, 1, 6.148},
            {38, 0.4, 2, 7.670},
            {40, 0.2, 1, 2.314},
            {40, 0.2, 2, 2.885},
            {40, 0.4, 1, 5.312},
            {40, 0.4, 2, 6.920},
            {42, 0.2, 1, 1.617},
            {42, 0.2, 2, 2.212},
            {42, 0.4, 1, 4.582},
            {42, 0.4, 2, 6.248},
            {44, 0.2, 1, 1.110},
            {44, 0.2, 2, 1.690},
            {44, 0.4, 1, 3.948},
            {44, 0.4, 2, 5.647},
        };
        for (const Row &row : table)
        {
            const Case c{row.S, 40, row.T, 0.06, 0.0, row.sigma, false};
            const int n = static_cast<int>(std::lround(50 * row.T));
            std::vector<Time> dates;
            for (int i = 1; i < n; ++i)
                dates.push_back(row.T * i / n);
            const Real berm = solve_vanilla(c, bermudan(c, dates), 800, 400).value;
            const PricingResult amer = price_american(c, EngineKind::PDEFiniteDifference, 800, 400);
            if (row.T == 1)
            {
                EXPECT_NEAR(berm, row.value, 1e-3) << "S=" << row.S << " sigma=" << row.sigma;
            }
            EXPECT_GE(amer.npv, row.value - 1e-3) << "S=" << row.S << " sigma=" << row.sigma << " T=" << row.T;
            EXPECT_NEAR(amer.npv, row.value, 1e-2) << "S=" << row.S << " sigma=" << row.sigma << " T=" << row.T;
            EXPECT_LT(berm, amer.npv) << "S=" << row.S << " sigma=" << row.sigma << " T=" << row.T;
            EXPECT_NE(amer.diagnostics.find("American"), std::string::npos);
        }
    }

    // A fine PDE (3200 x 1600) is the reference; second order is not
    // expected (the exercise boundary), but the error must fall by more than
    // 2.5 per doubling, and match a 2000-step binomial to its own error.
    TEST(PDE1D, AmericanConverges)
    {
        for (const Case &c : kAmericans)
        {
            const Real ref = solve_vanilla(c, american(c), 3200, 1600).value;
            std::vector<Real> err;
            for (int k = 0; k < 3; ++k)
                err.push_back(std::abs(solve_vanilla(c, american(c), 100 << k, 50 << k).value - ref));
            EXPECT_GT(err[0] / err[2], 2.5 * 2.5) << "K=" << c.K << " T=" << c.T;
            EXPECT_LT(err[2], 1e-4 * ref) << "K=" << c.K << " T=" << c.T;
            const Real tree = price_american(c, EngineKind::BinomialTree).npv;
            EXPECT_NEAR(ref, tree, 2e-4 * ref) << "K=" << c.K << " T=" << c.T;
        }
    }

    TEST(PDE1D, BrennanSchwartzEqualsPolicyIteration)
    {
        for (const Case &c : kAmericans)
            for (PdeScheme scheme : kSchemes)
            {
                const auto bs = solve_vanilla(c, american(c), 400, 200, scheme, pde::LcpMethod::BrennanSchwartz);
                const auto pi = solve_vanilla(c, american(c), 400, 200, scheme, pde::LcpMethod::PolicyIteration);
                EXPECT_NEAR(bs.value, pi.value, 1e-12 * c.S) << "K=" << c.K << " T=" << c.T;
                EXPECT_NEAR(bs.gamma, pi.gamma, 1e-10) << "K=" << c.K << " T=" << c.T;
            }
    }

    // Policy iteration prices an exercise region that is not one interval at
    // an end of the grid: an American straddle is worth at least the
    // American call and the American put, and at most their sum.
    TEST(PDE1D, PolicyIterationPricesAStraddle)
    {
        Case c{100, 100, 1.0, 0.05, 0.04, 0.3, true};
        Case put = c;
        put.call = false;
        const auto straddle = [c](Real s)
        { return std::abs(s - c.K); };
        const FlatVol vol(c.sigma);
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(c.S, c.r, c.q), vol);
        pde::PdeProblem1D problem;
        problem.maturity = c.T;
        problem.payoff = straddle;
        problem.kinks = {c.K};
        problem.exercise = pde::PdeExercise{straddle, true, {}};
        const Real v = pde::solve_pde_1d(problem, model, pde::PdeSettings1D{}).value;
        const Real call = solve_vanilla(c, american(c)).value;
        const Real p = solve_vanilla(put, american(put)).value;
        EXPECT_GT(v, std::max(call, p) + 1e-3);
        EXPECT_LT(v, call + p);
    }

    TEST(PDE1D, AmericanBoundsAndDividendMonotonicity)
    {
        for (const Case &c : kAmericans)
        {
            const auto amer = solve_vanilla(c, american(c));
            const Real euro = solve_vanilla(c, std::nullopt).value;
            EXPECT_GE(amer.value, euro - 1e-12) << "K=" << c.K;
            EXPECT_GE(amer.value, vanilla_payoff(c, c.S) - 1e-12) << "K=" << c.K;
            // A higher dividend yield: the call is worth less, the put more.
            Case more = c;
            more.q += 0.02;
            const Real bumped = solve_vanilla(more, american(more)).value;
            if (c.call)
                EXPECT_LT(bumped, amer.value) << "K=" << c.K;
            else
                EXPECT_GT(bumped, amer.value) << "K=" << c.K;
        }
    }

    // Merton (1973): with no dividend and a positive rate, a call is never
    // exercised early.
    TEST(PDE1D, AmericanCallWithoutDividendIsEuropean)
    {
        const Case c{100, 100, 2.0, 0.05, 0.0, 0.3, true};
        const Real amer = solve_vanilla(c, american(c), 400, 200, PdeScheme::CrankNicolsonRannacher).value;
        const Real euro = solve_vanilla(c, std::nullopt, 400, 200, PdeScheme::CrankNicolsonRannacher).value;
        EXPECT_NEAR(amer, euro, 1e-10 * c.S);
    }

    // European <= Bermudan <= American; more dates are worth more, and a
    // date every trading day comes close to the American.
    TEST(PDE1D, BermudanBetweenEuropeanAndAmerican)
    {
        for (const Case &c : kAmericans)
        {
            const Real euro = solve_vanilla(c, std::nullopt, 800, 400, PdeScheme::CrankNicolsonRannacher).value;
            const Real amer = solve_vanilla(c, american(c), 800, 400, PdeScheme::CrankNicolsonRannacher).value;
            Real prev = euro;
            for (int per_year : {1, 4, 12, 52, 252})
            {
                const int n = std::max(1, static_cast<int>(std::lround(per_year * c.T)));
                std::vector<Time> dates;
                for (int i = 1; i < n; ++i)
                    dates.push_back(c.T * i / n);
                const Real berm =
                    solve_vanilla(c, bermudan(c, dates), 800, 400, PdeScheme::CrankNicolsonRannacher).value;
                EXPECT_GE(berm, prev - 1e-10) << "K=" << c.K << " dates/year=" << per_year;
                EXPECT_LE(berm, amer + 1e-10) << "K=" << c.K << " dates/year=" << per_year;
                prev = berm;
            }
            EXPECT_NEAR(prev, amer, 2e-3 * amer) << "K=" << c.K;
        }
    }

    // A Bermudan whose only date is the maturity is the European, through
    // the instrument and the engine.
    TEST(PDE1D, BermudanWithOneDateIsEuropean)
    {
        const Case c{100, 100, 1.0, 0.05, 0.02, 0.2, false};
        auto payoff = std::make_shared<PlainVanillaPayoff>(OptionType::Put, c.K);
        const auto model = std::make_shared<BlackScholesModel>(c.S, c.r, c.q, c.sigma);
        PricingSettings settings;
        settings.pde_space_steps = 400;
        settings.pde_time_steps = 200;
        PDEEngine1D engine(PricingContext{MarketView{}, settings, model});
        const Real berm =
            price(VanillaOption(payoff, std::make_shared<BermudanExercise>(std::vector<Time>{1.0}), 1.0), engine).npv;
        const Real euro = price(VanillaOption(payoff, std::make_shared<EuropeanExercise>(1.0), 1.0), engine).npv;
        EXPECT_NEAR(berm, euro, 1e-12);
        const Real quarterly = price(VanillaOption(payoff,
                                                   std::make_shared<BermudanExercise>(
                                                       std::vector<Time>{0.25, 0.5, 0.75, 1.0}),
                                                   1.0),
                                     engine)
                                   .npv;
        EXPECT_GT(quarterly, euro + 1e-3);
    }

    // With early exercise the order is below 2 (1.75 to 2 measured): the
    // estimate measures it from three grids. Measured on 2026-12-05 it is
    // within 0.8 to 1.2 of the true error, except where the spot sits next
    // to the exercise boundary (S = 36): the boundary crossing nodes makes
    // the convergence irregular (true errors 3.0e-4 then 5.1e-5 at 200 and
    // 400 cells), and the estimate is then right to 0.5 bp of the price,
    // not to half the error.
    TEST(PDE1D, AmericanErrorEstimateTracksTheTrueError)
    {
        for (const Case &c : kAmericans)
        {
            const Real ref = solve_vanilla(c, american(c), 3200, 1600).value;
            for (int cells : {100, 200, 400, 800})
            {
                const PricingResult r = price_american(c, EngineKind::PDEFiniteDifference, cells, cells / 2);
                ASSERT_TRUE(r.discretisation_bias.has_value());
                const Real truth = r.npv - ref;
                EXPECT_LT(std::abs(*r.discretisation_bias - truth), 0.5 * std::abs(truth) + 5e-5 * ref)
                    << "K=" << c.K << " T=" << c.T << " cells=" << cells << " truth=" << truth
                    << " est=" << *r.discretisation_bias;
            }
        }
    }

    TEST(PDE1D, DigitalsMatchTheClosedForm)
    {
        struct DCase
        {
            Case c;
            DigitalPayoffType type;
        };
        const std::vector<DCase> cases = {
            {{100, 100, 1, 0.05, 0.02, 0.2, true}, DigitalPayoffType::CashOrNothing},
            {{100, 120, 0.5, 0.03, 0.0, 0.3, false}, DigitalPayoffType::CashOrNothing},
            {{100, 90, 2, 0.04, 0.01, 0.25, true}, DigitalPayoffType::AssetOrNothing},
            {{100, 100, 0.05, 0.05, 0.0, 0.2, false}, DigitalPayoffType::AssetOrNothing},
        };
        for (const DCase &d : cases)
        {
            const Case &c = d.c;
            DigitalBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, c.call, d.type, 1.0};
            const auto run = [&](EngineKind e)
            {
                return default_registry().price(PricingRequest{InstrumentKind::EquityDigitalOption,
                                                               ModelKind::BlackScholes, e, PricingInput{in}});
            };
            const PricingResult ana = run(EngineKind::Analytic);
            const PricingResult pde = run(EngineKind::PDEFiniteDifference);
            EXPECT_NEAR(pde.npv, ana.npv, 2e-5 * ana.npv) << "K=" << c.K << " T=" << c.T;
            EXPECT_NE(pde.diagnostics.find("digital"), std::string::npos);
            ASSERT_TRUE(pde.discretisation_bias.has_value());
            EXPECT_LT(std::abs(*pde.discretisation_bias), 1e-4 * ana.npv);
        }
    }

    // Cash-or-nothing call + put = the discounted cash; asset-or-nothing
    // call + put = the discounted forward: both to rounding, since the
    // payoffs sum to 1 and S, which the operator carries exactly.
    TEST(PDE1D, DigitalParity)
    {
        for (const Case &c : kSpread)
            for (DigitalPayoffType type : {DigitalPayoffType::CashOrNothing, DigitalPayoffType::AssetOrNothing})
            {
                Real sum = 0.0;
                for (bool call : {true, false})
                {
                    DigitalBSInput in{c.S, c.K, c.T, c.r, c.q, c.sigma, call, type, 1.0};
                    sum += default_registry()
                               .price(PricingRequest{InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes,
                                                     EngineKind::PDEFiniteDifference, PricingInput{in}})
                               .npv;
                }
                const Real expected = type == DigitalPayoffType::CashOrNothing ? std::exp(-c.r * c.T)
                                                                               : c.S * std::exp(-c.q * c.T);
                EXPECT_NEAR(sum, expected, 1e-10 * std::max(1.0, c.S)) << "K=" << c.K << " T=" << c.T;
            }
    }

    // Issue #686: a local vol that jumps in time (dupire_from_svi puts two
    // columns 1e-9 apart at every expiry) is second order in time once the
    // grid lands on the jump and reads each side's own vol; a step across it
    // was first order whatever the steps (on SPY's daily American, the error
    // halved, not quartered, as the steps doubled). Flat in the strike, the
    // price is Black-Scholes on the integrated variance.
    TEST(PDE1D, ALocalVolJumpInTimeKeepsSecondOrder)
    {
        const Real S = 100.0, r = 0.03, q = 0.01, T = 1.0, t_jump = 0.37, lo = 0.15, hi = 0.35;
        const GridLocalVol vol({50.0, 200.0}, {0.2, t_jump, t_jump * (1.0 + 1e-9), 0.8},
                               {lo, lo, hi, hi, lo, lo, hi, hi});
        const ForwardCurve curve = ForwardCurve::flat(S, r, q);
        const pde::LocalVolPdeModel1D model(curve, vol);
        ASSERT_EQ(model.time_jumps().size(), 1u);
        pde::PdeProblem1D problem;
        problem.maturity = T;
        problem.payoff = [=](Real s)
        { return std::max(S - s, Real(0.0)); };
        problem.kinks = {S};
        const auto solve = [&](std::size_t steps)
        {
            pde::PdeSettings1D s;
            s.space_intervals = 800;
            s.time_steps = steps;
            return pde::solve_pde_1d(problem, model, s).value;
        };
        // Steps that never land on t = 0.37 by themselves.
        const Real fine = solve(6400);
        std::vector<Real> err;
        for (std::size_t steps : {50, 100, 200, 400})
            err.push_back(std::abs(solve(steps) - fine));
        const Real order = std::log2(err[1] / err[3]) / 2.0;
        // Measured 2.00 (errors 8.9e-4, 2.3e-4, 5.7e-5, 1.4e-5); 1.04 without
        // the jump (6.5e-2, 3.3e-2, 1.6e-2, 7.7e-3).
        EXPECT_GT(order, 1.8) << "errors " << err[0] << " " << err[1] << " " << err[2] << " " << err[3];
        EXPECT_LT(order, 2.3);
        // And the price is the integrated variance's.
        const Real sd = std::sqrt(lo * lo * t_jump + hi * hi * (T - t_jump));
        const Real F = S * std::exp((r - q) * T), d1 = std::log(F / S) / sd + 0.5 * sd, d2 = d1 - sd;
        const Real exact = std::exp(-r * T) * (S * norm_cdf(-d2) - F * norm_cdf(-d1));
        EXPECT_NEAR(fine, exact, 1e-4 * exact);
    }

    // Issue #708: a proportional dividend makes S = F(t) e^x jump at a fixed
    // x, so a local vol that depends on the strike jumps there in time.
    // LocalVolPdeModel1D::time_jumps lists the forward's jumps and the grid
    // lands on each (#686): second order on either side (Crank-Nicolson
    // after Rannacher, Giles & Carter 2006). A dividend of 3 % at 0.3713,
    // where no step count below lands by itself, under a skew of -0.3 per
    // unit of K / 100.
    TEST(PDE1D, AProportionalDividendKeepsSecondOrder)
    {
        const Real S = 100.0, T = 1.0, t_div = 0.3713, K = 102.0;
        const Real eps = 1.0 / (365.0 * 86400.0);
        std::vector<Time> pt = {t_div, t_div + eps, 1.0, 2.0};
        std::vector<Real> pf, pd;
        for (Time u : pt)
        {
            pf.push_back(S * std::exp(0.03 * u) * (u > t_div ? 0.97 : 1.0));
            pd.push_back(std::exp(-0.04 * u));
        }
        const ForwardCurve curve = ForwardCurve::from_pillars(S, pt, pf, pd);
        const std::vector<Real> Ks = {40, 60, 80, 90, 100, 110, 120, 140, 180, 250}, Ts = {0.05, 2.0};
        std::vector<Real> v;
        for (Real k : Ks)
            for (std::size_t j = 0; j < Ts.size(); ++j)
                v.push_back(0.18 + 0.3 * (100.0 - k) / 100.0);
        const GridLocalVol vol(Ks, Ts, v);
        const pde::LocalVolPdeModel1D model(curve, vol);
        ASSERT_EQ(model.time_jumps().size(), 1u);
        pde::PdeProblem1D problem;
        problem.maturity = T;
        problem.payoff = [=](Real s)
        { return std::max(s - K, Real(0.0)); };
        problem.kinks = {K};
        const auto solve = [&](std::size_t steps)
        {
            pde::PdeSettings1D s;
            s.space_intervals = 800;
            s.time_steps = steps;
            return pde::solve_pde_1d(problem, model, s).value;
        };
        const Real fine = solve(6400);
        std::vector<Real> err;
        for (std::size_t steps : {50, 100, 200, 400})
            err.push_back(std::abs(solve(steps) - fine));
        const Real order = std::log2(err[1] / err[3]) / 2.0;
        std::printf("errors %.3e %.3e %.3e %.3e, order %.2f\n", err[0], err[1], err[2], err[3], order);
        // Measured (2026-12-17): 2.1e-4, 5.0e-5, 1.3e-5, 3.2e-6, order 2.00
        // (already so since #686: this pins it).
        EXPECT_GT(order, 1.8) << "errors " << err[0] << " " << err[1] << " " << err[2] << " " << err[3];
        EXPECT_LT(order, 2.3);
    }

    // Issue #686: after an exercise date that is nothing else the floor of
    // steps is the exercise's own (32 at 800 cells), not the barrier's (64):
    // the projection leaves a kink, and the time error after it is second
    // order in the interval's steps. On a daily Bermudan put (249 dates) the
    // default leaves a time error under a quarter of the space error the
    // price reports as its bias (benchmarks/pde_exercise_floor.cpp).
    TEST(PDE1D, ADailyBermudansTimeErrorIsSecondOrderInTheExerciseFloor)
    {
        const Real S = 100.0, K = 100.0;
        const FlatVol vol(0.2);
        const ForwardCurve curve = ForwardCurve::flat(S, 0.04, 0.015);
        pde::PdeProblem1D p;
        p.maturity = 1.0;
        p.payoff = [=](Real s)
        { return std::max(K - s, Real(0.0)); };
        p.kinks = {K};
        pde::PdeExercise ex;
        ex.value = p.payoff;
        for (int k = 1; k < 250; ++k)
            ex.dates.push_back(k / 250.0);
        p.exercise = ex;
        const auto price = [&](std::size_t floor, bool defaults)
        {
            pde::PdeSettings1D s;
            s.space_intervals = 800;
            s.time_steps = 4; // the floor alone sets the steps
            if (!defaults)
            {
                s.min_steps_per_exercise_interval = floor;
                s.exercise_steps_per_cell = 0.0;
            }
            return pde::price_local_vol_pde({{1.0, p}}, curve, vol, s, 1.0, "bermudan put");
        };
        const Real ref = price(256, false).npv;
        const Real e8 = price(8, false).npv - ref, e16 = price(16, false).npv - ref, e32 = price(32, false).npv - ref;
        // Measured 4.01 and 4.05.
        EXPECT_NEAR(e8 / e16, 4.0, 0.3) << e8 << " " << e16 << " " << e32;
        EXPECT_NEAR(e16 / e32, 4.0, 0.3) << e8 << " " << e16 << " " << e32;
        const PricingResult def = price(0, true);
        // Measured: 6.0e-6 against a bias of 3.6e-5.
        EXPECT_LT(std::abs(def.npv - ref), 0.25 * std::abs(def.discretisation_bias.value_or(0.0)));
        EXPECT_NEAR(def.npv, price(32, false).npv, 1e-14 * S);
    }

} // namespace quantModeling
