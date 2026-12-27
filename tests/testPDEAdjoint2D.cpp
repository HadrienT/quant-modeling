// The 2D PDE greeks by the discrete adjoint of the ADI scheme (#614): the
// Heston parameters, the curve's rho and dividend rho and, for SLV, dV/dL at
// every leverage node from one backward sweep, each checked against central
// bumps repriced on the same frozen grids -- the derivative of the same
// discrete price, so they agree to the bump's own truncation and rounding
// (~1e-8 relative, or the bump's rounding bound when that is larger; see
// rounding_bound), not to the discretisation.
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/inputs.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using pde::AdiScheme;
        using pde::PdeGrid2D;
        using pde::PdeModel2D;
        using pde::PdeProblem1D;
        using pde::PdeSensitivities2D;
        using pde::PdeSettings2D;

        // Feller violated (2 kappa theta / xi^2 = 0.48), a skew.
        const HestonParams kHeston{0.04, 1.5, 0.04, 0.5, -0.6};

        PdeProblem1D vanilla(bool call, Real K, Time T)
        {
            PdeProblem1D p;
            p.maturity = T;
            p.payoff = [=](Real S)
            { return std::max(call ? S - K : K - S, Real(0.0)); };
            p.kinks = {K};
            return p;
        }

        PdeSettings2D small_grid(AdiScheme scheme = AdiScheme::ModifiedCraigSneyd)
        {
            PdeSettings2D s;
            s.x_intervals = 80;
            s.v_intervals = 40;
            s.time_steps = 40;
            s.scheme = scheme;
            return s;
        }

        PdeModel2D heston(const ForwardCurve &curve)
        {
            PdeModel2D m;
            m.curve = curve;
            m.heston = kHeston;
            return m;
        }

        /// A skewed leverage on 5 strikes x 3 dates, above 1 on the downside.
        struct Staircase
        {
            std::vector<Real> K{60.0, 80.0, 100.0, 120.0, 150.0}, T{0.0, 0.5, 1.0}, L;
            Staircase()
            {
                for (Real k : K)
                    for (Real t : T)
                        L.push_back(1.0 + 0.3 * std::tanh((100.0 - k) / 30.0) + 0.05 * t);
            }
            PdeModel2D model(const PdeModel2D &base, const std::vector<Real> &nodes) const
            {
                PdeModel2D m = base;
                pde::set_staircase_leverage(m, K, T, nodes);
                return m;
            }
        };

        struct Case
        {
            std::string name;
            PdeProblem1D problem;
            PdeModel2D model;
            PdeSettings2D settings = small_grid();
            /// The oracle's steps as a fraction of the defaults. Early
            /// exercise takes 1 %: its discrete price is only piecewise
            /// smooth, each node entering or leaving the exercise region at
            /// some parameter value. Measured on the Bermudan put: at a theta
            /// step of 1e-4 the central difference is 1.3e-4 relative off the
            /// adjoint, at 1e-6 it agrees to 1.6e-10.
            Real step = 1.0;
        };

        Real price_on(const Case &c, const PdeModel2D &m, const PdeGrid2D &g)
        {
            return pde::solve_pde_2d(c.problem, m, c.settings, nullptr, &g).value;
        }

        /// Central differences on the frozen grids, Richardson-extrapolated
        /// in the step.
        Real bumped(const Case &c, const PdeGrid2D &g, const std::function<void(PdeModel2D &, Real)> &shift, Real h)
        {
            const auto central = [&](Real s)
            {
                PdeModel2D up = c.model, dn = c.model;
                shift(up, s);
                shift(dn, -s);
                return (price_on(c, up, g) - price_on(c, dn, g)) / (2.0 * s);
            };
            return (4.0 * central(0.5 * h) - central(h)) / 3.0;
        }

        /// Relative to the greek, floored at 1e-3 of the price per unit (a
        /// greek that is nearly 0 is checked in absolute terms).
        Real gap(Real adjoint, Real bump, Real value)
        {
            return std::abs(adjoint - bump) / std::max(std::abs(bump), 1e-3 * std::abs(value));
        }

        /// What the price's rounding alone can put in bumped(): Sauer 2013
        /// §5.1.2 bounds a central difference's rounding by eps |V| / s for
        /// a price good to eps |V| (Glasserman 2003 §7.1 has the same
        /// trade-off with h^2 truncation), and the Richardson combination
        /// (4 c(h/2) - c(h)) / 3 carries 4/3 x 2 + 1/3 = 3 of that at step
        /// h, its truncation being O(h^4) and negligible. The ADI price is
        /// not one rounding: measured on the American and Bermudan puts
        /// (rho rows, steps 1e-7 to 1e-5, 2026-12-15) the gap grows as 1/h
        /// -- rounding, no floor an adjoint error would leave -- with the
        /// price's rounding at 0.1 to 0.5 eps |V| on the server and 0.54 on
        /// the CI runner (the American rho's 2.0e-10 at h = 1e-5 there). 4
        /// eps |V| keeps a factor of 7 over that.
        Real rounding_bound(Real value, Real h)
        {
            return 3.0 * 4.0 * std::numeric_limits<Real>::epsilon() * std::abs(value) / h;
        }

        /// The adjoint against the bumps: within `tol` relative (gap()), or
        /// within the bumps' own rounding (rounding_bound()) for a greek
        /// small against the price over the step. Returns the worst
        /// relative gap.
        Real check(const Case &c, Real tol)
        {
            PdeSensitivities2D sens;
            const auto sol = pde::solve_pde_2d(c.problem, c.model, c.settings, &sens);
            const PdeGrid2D g{sol.xgrid, sol.vgrid};
            EXPECT_EQ(price_on(c, c.model, g), sol.value) << c.name << ": the frozen grid is the grid";
            const Real f = c.step;
            struct Row
            {
                const char *name;
                Real adjoint;
                std::function<void(PdeModel2D &, Real)> shift;
                Real h;
            };
            const Row rows[] = {
                {"v0", sens.v0, [](PdeModel2D &m, Real h)
                 { m.heston.v0 += h; }, 1e-4},
                {"kappa", sens.kappa, [](PdeModel2D &m, Real h)
                 { m.heston.kappa += h; }, 1e-3},
                {"theta", sens.theta, [](PdeModel2D &m, Real h)
                 { m.heston.theta += h; }, 1e-4},
                {"xi", sens.xi, [](PdeModel2D &m, Real h)
                 { m.heston.xi += h; }, 1e-3},
                {"rho", sens.rho, [](PdeModel2D &m, Real h)
                 { m.heston.rho += h; }, 1e-3},
                {"rate", sens.rate_rho(), [](PdeModel2D &m, Real h)
                 { m.curve = m.curve.shifted(h, 0.0); }, 2e-5},
                {"div", sens.dividend_rho(), [](PdeModel2D &m, Real h)
                 { m.curve = m.curve.shifted(0.0, h); }, 2e-5},
            };
            Real worst = 0.0;
            std::printf("[pde 2d adjoint] %-34s V %.8f\n", c.name.c_str(), sol.value);
            for (const Row &r : rows)
            {
                const Real b = bumped(c, g, r.shift, r.h * f);
                const Real e = gap(r.adjoint, b, sol.value);
                const Real rounding = rounding_bound(sol.value, r.h * f);
                worst = std::max(worst, e);
                std::printf("    %-6s adjoint %+.10e bumps %+.10e gap %.1e (absolute %.1e, rounding bound %.1e)\n",
                            r.name, r.adjoint, b, e, std::abs(r.adjoint - b), rounding);
                EXPECT_TRUE(e < tol || std::abs(r.adjoint - b) < rounding)
                    << c.name << " " << r.name << ": adjoint " << r.adjoint << " bumps " << b << ", relative gap " << e
                    << " over " << tol << " and absolute gap " << std::abs(r.adjoint - b) << " over the rounding bound "
                    << rounding;
            }
            return worst;
        }
    } // namespace

    TEST(PdeAdjoint2D, HestonVanillasMatchFrozenGridBumps)
    {
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
        check({"call K=105", vanilla(true, 105.0, 1.0), heston(curve)}, 1e-8);
        check({"put K=90, T=0.5", vanilla(false, 90.0, 0.5), heston(curve)}, 1e-8);
    }

    TEST(PdeAdjoint2D, EverySplittingSchemeReverses)
    {
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
        for (const auto &[scheme, name] : {std::pair{AdiScheme::Douglas, "Douglas"},
                                           std::pair{AdiScheme::CraigSneyd, "Craig-Sneyd"},
                                           std::pair{AdiScheme::HundsdorferVerwer, "Hundsdorfer-Verwer"}})
            check({std::string("put, ") + name, vanilla(false, 95.0, 1.0), heston(curve), small_grid(scheme)}, 1e-8);
    }

    TEST(PdeAdjoint2D, CallPutParityHoldsInTheGreeks)
    {
        // C - P = DF (F - K) on the discrete grid too (the operator
        // annihilates 1 and e^x): the model's greeks of both agree, and the
        // curve's differ by those of DF (F - K), T DF K and -T DF F.
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
        const Real K = 105.0, T = 1.0;
        PdeSensitivities2D c, p;
        pde::solve_pde_2d(vanilla(true, K, T), heston(curve), small_grid(), &c);
        pde::solve_pde_2d(vanilla(false, K, T), heston(curve), small_grid(), &p);
        for (const auto &[a, b] : {std::pair{c.v0, p.v0}, std::pair{c.kappa, p.kappa}, std::pair{c.theta, p.theta},
                                   std::pair{c.xi, p.xi}, std::pair{c.rho, p.rho}})
            EXPECT_NEAR(a, b, 1e-10 * std::max(std::abs(a), 1.0));
        const Real DF = curve.discount(T), F = curve.forward(T);
        EXPECT_NEAR(c.rate_rho() - p.rate_rho(), T * DF * K, 1e-9 * T * DF * K);
        EXPECT_NEAR(c.dividend_rho() - p.dividend_rho(), -T * DF * F, 1e-9 * T * DF * F);
    }

    TEST(PdeAdjoint2D, EarlyExerciseThroughTheFrozenActiveSet)
    {
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.05, 0.0);
        Case american{"American put", vanilla(false, 100.0, 1.0), heston(curve)};
        pde::PdeExercise ex;
        ex.value = american.problem.payoff;
        ex.continuous = true;
        american.problem.exercise = ex;
        american.step = 0.01;
        check(american, 1e-8);

        Case bermudan{"Bermudan put, 3 dates", vanilla(false, 100.0, 1.0), heston(curve)};
        ex.continuous = false;
        ex.dates = {0.25, 0.5, 0.75};
        bermudan.problem.exercise = ex;
        bermudan.step = 0.01;
        check(bermudan, 1e-8);
    }

    TEST(PdeAdjoint2D, BarriersInTheSpotFrame)
    {
        // A monthly up-and-out on a curve of pillars (the drift per
        // segment), the same with a 3 % proportional dividend (a jump of the
        // forward, shift_values), and a continuous double knock-out with a
        // rebate (the ends Dirichlet).
        const ForwardCurve pillars =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.0, 2.0}, {100.5, 101.2, 102.0, 104.0}, {0.99, 0.98, 0.96, 0.92});
        Case uo{"up-and-out, monthly, pillars", vanilla(true, 100.0, 1.0), heston(pillars)};
        pde::PdeKnockOut ko;
        ko.upper = 130.0;
        ko.continuous = false;
        for (int m = 1; m <= 12; ++m)
            ko.dates.push_back(m / 12.0);
        uo.problem.knock_out = ko;
        check(uo, 1e-8);

        // A 3 % proportional dividend at t = 0.4: two pillars a second
        // apart (WP 33 §4.6).
        const Real eps = 1.0 / (365.0 * 86400.0);
        std::vector<Time> times = {0.4, 0.4 + eps, 2.0, 5.0};
        std::vector<Real> fwd, dfs;
        for (Time t : times)
        {
            fwd.push_back(100.0 * std::exp(0.02 * t) * (t > 0.4 ? 0.97 : 1.0));
            dfs.push_back(std::exp(-0.03 * t));
        }
        const ForwardCurve dividend = ForwardCurve::from_pillars(100.0, times, fwd, dfs);
        Case jump{"up-and-out, dividend jump", vanilla(true, 100.0, 1.0), heston(dividend)};
        jump.problem.knock_out = ko;
        check(jump, 1e-8);

        Case dko{"double no-touch, continuous", {}, heston(ForwardCurve::flat(100.0, 0.03, 0.01))};
        dko.problem.maturity = 1.0;
        dko.problem.payoff = [](Real)
        { return Real(1.0); };
        pde::PdeKnockOut both;
        both.lower = 70.0;
        both.upper = 140.0;
        both.rebate = 0.1;
        dko.problem.knock_out = both;
        check(dko, 1e-8);
    }

    TEST(PdeAdjoint2D, SlvLeverageNodesMatchNodeBumps)
    {
        // The staircase leverage (linear in K, constant between dates): the
        // Heston parameters and the curve as above, and dV/dL at every node
        // against a bump of that node. The nodes of the last date column
        // never act (the staircase reads the column before t).
        const Staircase st;
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.03, 0.01);
        Case c{"SLV call K=100", vanilla(true, 100.0, 1.0), st.model(heston(curve), st.L)};
        check(c, 1e-8);

        PdeSensitivities2D sens;
        const auto sol = pde::solve_pde_2d(c.problem, c.model, c.settings, &sens);
        ASSERT_EQ(sens.leverage.size(), st.L.size());
        const PdeGrid2D g{sol.xgrid, sol.vgrid};
        Real worst = 0.0, total = 0.0;
        for (std::size_t k = 0; k < st.L.size(); ++k)
        {
            const auto central = [&](Real h)
            {
                std::vector<Real> up = st.L, dn = st.L;
                up[k] += h;
                dn[k] -= h;
                return (price_on(c, st.model(heston(curve), up), g) - price_on(c, st.model(heston(curve), dn), g)) /
                       (2.0 * h);
            };
            const Real b = (4.0 * central(5e-4) - central(1e-3)) / 3.0;
            const Real e = gap(sens.leverage[k], b, sol.value);
            worst = std::max(worst, e);
            total += sens.leverage[k];
            EXPECT_LT(e, 1e-8) << "node " << k << ": adjoint " << sens.leverage[k] << " bumps " << b;
            if (k % st.T.size() == st.T.size() - 1)
            {
                EXPECT_EQ(sens.leverage[k], 0.0) << "node " << k;
            }
        }
        std::printf("[pde 2d adjoint] SLV: %zu leverage nodes, worst gap %.1e, sum dV/dL %.8f\n", st.L.size(), worst,
                    total);
    }

    TEST(PdeAdjoint2D, TheGreeksCostLittleOverThePrice)
    {
        // Measured, not asserted (a shared machine): the default adapter grid
        // (200 x 100 x 100), the best of five on the thread's CPU clock.
        // Measured on 2026-12-14 on the server under load: Heston 2.7x the
        // price solve, SLV 3.1x (up to 4.4x when other builds share the
        // memory bus).
        PdeSettings2D s;
        s.x_intervals = 200;
        s.v_intervals = 100;
        s.time_steps = 100;
        const Staircase st;
        const PdeModel2D h = heston(ForwardCurve::flat(100.0, 0.03, 0.01));
        const auto cpu_ms = []
        {
            timespec t{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
            return 1e3 * static_cast<double>(t.tv_sec) + 1e-6 * static_cast<double>(t.tv_nsec);
        };
        for (const auto &[model, name] : {std::pair{h, "Heston"}, std::pair{st.model(h, st.L), "SLV"}})
        {
            double price_ms = 1e30, greeks_ms = 1e30;
            for (int r = 0; r < 5; ++r)
            {
                double t0 = cpu_ms();
                pde::solve_pde_2d(vanilla(true, 100.0, 1.0), model, s);
                price_ms = std::min(price_ms, cpu_ms() - t0);
                PdeSensitivities2D sens;
                t0 = cpu_ms();
                pde::solve_pde_2d(vanilla(true, 100.0, 1.0), model, s, &sens);
                greeks_ms = std::min(greeks_ms, cpu_ms() - t0);
            }
            std::printf("[pde 2d adjoint] %s 200 x 100 x 100: price %.1f ms, with all greeks %.1f ms (%.2fx)\n", name,
                        price_ms, greeks_ms, greeks_ms / price_ms);
            RecordProperty(std::string(name) + "_cost_ratio", std::to_string(greeks_ms / price_ms));
        }
    }

    TEST(PdeAdjoint2D, AdapterReportsTheRisksOnRequest)
    {
        // price_pde_stoch_vol: no risks unless asked, the same price either
        // way; with risk_report, the Heston parameters, rate and div, then
        // one lev[i,j] per leverage node, all times the notional.
        const Staircase st;
        PdeStochVolInput in;
        in.product.spot = 100.0;
        in.product.strike = 100.0;
        in.product.maturity = 1.0;
        in.product.rate = 0.03;
        in.product.dividend = 0.01;
        in.product.is_call = true;
        in.product.notional = 2.0;
        in.v0 = kHeston.v0;
        in.kappa = kHeston.kappa;
        in.theta = kHeston.theta;
        in.xi = kHeston.xi;
        in.rho = kHeston.rho;
        in.lev_K_grid = st.K;
        in.lev_T_grid = st.T;
        in.leverage_flat = st.L;
        in.x_steps = 80;
        in.v_steps = 40;
        in.t_steps = 40;
        const PricingResult plain = price_pde_stoch_vol(in);
        EXPECT_FALSE(plain.risks);
        in.product.risk_report = true;
        const PricingResult r = price_pde_stoch_vol(in);
        ASSERT_TRUE(r.risks);
        EXPECT_EQ(r.npv, plain.npv);
        ASSERT_EQ(r.risks->labels.size(), 7 + st.L.size());
        const std::vector<std::string> head{"v0", "kappa", "theta", "xi", "rho", "rate", "div"};
        for (std::size_t k = 0; k < head.size(); ++k)
            EXPECT_EQ(r.risks->labels[k], head[k]);
        EXPECT_EQ(r.risks->labels[7 + 4], "lev[1,1]"); // K-major, 3 dates

        // The same numbers as the solver's, times the notional.
        PdeModel2D m = st.model(heston(ForwardCurve::flat(100.0, 0.03, 0.01)), st.L);
        PdeSettings2D s = small_grid();
        PdeSensitivities2D sens;
        pde::solve_pde_2d(vanilla(true, 100.0, 1.0), m, s, &sens);
        EXPECT_NEAR(r.risks->values[0], 2.0 * sens.v0, 1e-12 * std::abs(sens.v0));
        EXPECT_NEAR(r.risks->values[5], 2.0 * sens.rate_rho(), 1e-12 * std::abs(sens.rate_rho()));
        EXPECT_NEAR(r.risks->values[7 + 4], 2.0 * sens.leverage[4], 1e-12 * std::abs(sens.leverage[4]));
    }

} // namespace quantModeling
