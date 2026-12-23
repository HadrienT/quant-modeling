#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "support/short_rate_oracle.hpp"

#include <cmath>
#include <complex>
#include <iostream>
#include <numbers>
#include <vector>

// Heston-Hull-White's exact characteristic function under the T-forward
// measure (issue 769): engines/analytic/heston_hull_white_exact.hpp, WP 34
// "§ #769".
namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::rates;

        struct Market
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, P, F;
        };

        Market benchop3(double rho_sr, double rho_vr)
        {
            const double P = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
            return {{0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, rho_sr, rho_vr}, 10.0, P, 100.0 / P};
        }

        Market spy(double T, double rho_vr)
        {
            const double P = std::exp(-0.04 * T);
            return {{0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, rho_vr}, T, P, 100.0 * std::exp(-0.012 * T) / P};
        }

        /// Implied vols in bp of the exact route.
        std::vector<double> vols(const Market &m, const std::vector<double> &K, const HestonHullWhitePdeSettings &pde = {})
        {
            const auto p = hhw_exact_cos_prices(m.F, K, m.T, m.P, m.h, m.r, true, {}, pde);
            std::vector<double> iv;
            for (std::size_t k = 0; k < K.size(); ++k)
                iv.push_back(1e4 * black76_implied_vol(p[k], m.F, K[k], m.T, m.P));
            return iv;
        }

        std::vector<double> smile(const Market &m)
        {
            const double w = std::sqrt(0.04 * m.T);
            return {m.F * std::exp(-w), m.F, m.F * std::exp(w)};
        }
    } // namespace

    TEST(HestonHullWhiteExact, CorrectionIsOneWithoutRatesCorrelations)
    {
        // The PDE for h then has no potential, and 1 solves it: the solver
        // keeps it to rounding (2.7e-9 at worst at u = 400, measured
        // 2026-12-19), and the price is BENCHOP-SLV problem 3's published
        // one (von Sydow et al. 2019, Table A7).
        std::vector<double> u;
        for (double x = 0.5; x <= 400.0; x *= 1.2)
            u.push_back(x);
        for (const Market &m : {benchop3(0.0, 0.0), spy(0.25, 0.0)})
        {
            auto r = m.r;
            r.rho_spot = r.rho_variance = 0.0;
            for (const auto &h : hhw_exact_correction(u, m.h, r, m.T))
                EXPECT_LT(std::abs(h - 1.0), 1e-8);
        }
        const Market m = benchop3(0.0, 0.0);
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const double p = hhw_exact_cos_prices(spots[i] / m.P, {100.0}, m.T, m.P, m.h, m.r, true)[0];
            EXPECT_NEAR(p, published[i], 2e-8 * published[i]) << "S0=" << spots[i];
        }
    }

    TEST(HestonHullWhiteExact, PdeConvergesAtSecondOrderToHestonWithFellerViolated)
    {
        // sigma_r = 0 and no closed-form factor: the solver carries phi
        // itself, and its limit is Heston's closed form. Feller ratio 0.04:
        // the equation kept at v = 0 is the right boundary condition there
        // too ('t Hout & Toivanen 2015, §2.2). Cells and steps doubled
        // together: the error of phi divides by 4 at each level. 400 cells at
        // most: the first one is v_max / M^4 wide, and at 800 the rounding its
        // difference weights amplify reaches
        // the error measured.
        const HestonParams p{0.04, 0.5, 0.04, 1.0, -0.9};
        const HullWhiteRatesForEquity no_rates{0.08, 0.0, 0.0, 0.0};
        const std::vector<double> u{0.5, 1.0, 2.0};
        std::vector<double> error;
        for (const std::size_t M : {50u, 100u, 200u, 400u})
        {
            const auto phi = hhw_exact_characteristic_function(u, p, no_rates, 10.0, {M, 2 * M / 5, false, false, 0.0});
            double e = 0.0;
            for (std::size_t i = 0; i < u.size(); ++i)
                e = std::max(e, std::abs(phi[i] - heston_log_return_characteristic_function(u[i], 10.0, p)));
            error.push_back(e);
        }
        for (std::size_t i = 0; i + 1 < error.size(); ++i)
        {
            const double order = std::log2(error[i] / error[i + 1]);
            std::cout << "[hhw-exact] error " << error[i] << " -> " << error[i + 1] << ", order " << order << "\n";
            EXPECT_GT(order, 1.9);
            EXPECT_LT(order, 2.1);
        }
        EXPECT_LT(error.back(), 1e-4);
    }

    TEST(HestonHullWhiteExact, TheSolveForTheLogarithmConvergesAtSecondOrder)
    {
        // As above with ln h for unknown (issue 852): without the closed-form
        // factor ln h carries the whole of ln phi, and its squared slope is as
        // large as it gets. Heston's closed form is the reference. A small
        // and a large vol of vol, Feller violated by the second.
        for (const HestonParams &p : {HestonParams{0.09, 1.0, 0.02, 0.08, 0.6}, HestonParams{0.04, 0.5, 0.04, 1.0, -0.9}})
        {
            const HullWhiteRatesForEquity no_rates{0.08, 0.0, 0.0, 0.0};
            const std::vector<double> u{1.0, 2.0, 4.0};
            std::vector<double> error;
            for (const std::size_t M : {50u, 100u, 200u, 400u})
            {
                const auto phi = hhw_exact_characteristic_function(u, p, no_rates, 5.0, {M, 2 * M / 5, false, false, 0.0, true});
                double e = 0.0;
                for (std::size_t i = 0; i < u.size(); ++i)
                    e = std::max(e, std::abs(phi[i] - heston_log_return_characteristic_function(u[i], 5.0, p)));
                error.push_back(e);
            }
            for (std::size_t i = 0; i + 1 < error.size(); ++i)
            {
                const double order = std::log2(error[i] / error[i + 1]);
                std::cout << "[hhw-exact] ln h, xi " << p.xi << ": error " << error[i] << " -> " << error[i + 1] << ", order "
                          << order << "\n";
                EXPECT_GT(order, 1.9);
                EXPECT_LT(order, 2.1);
            }
        }
    }

    TEST(HestonHullWhiteExact, TheLogarithmMeetsTheDeterministicVarianceLimit)
    {
        // At xi = 0 v follows its mean path and ln F_T is Gaussian:
        //   ln phi = 1/2 iu (iu - 1) int_0^T (v + 2 rho_{S,r} s sqrt(v) + s^2) dt,
        // here by Simpson's rule. Changing the signs of rho_{S,v} and
        // rho_{v,r} together is changing that of xi (dW_v -> -dW_v), so the
        // mean of the two ln phi is even in xi: its gap to the limit is
        // O(xi^2), a factor 4 from one xi to the next (4.09 and 4.12 measured
        // 2026-12-23). At a larger u the next power of xi u shows: 2.3 and
        // 3.4 at u = 4.
        const double T = 4.0, a = 0.03, sigma = 0.04, rho_sr = -0.9, v0 = 0.1, kappa = 0.6, theta = 0.01;
        const auto integrand = [&](double t)
        {
            const double v = theta + (v0 - theta) * std::exp(-kappa * t), s = -sigma * std::expm1(-a * (T - t)) / a;
            return v + 2.0 * rho_sr * s * std::sqrt(v) + s * s;
        };
        const int n = 2000;
        double total = integrand(0.0) + integrand(T);
        for (int i = 1; i < n; ++i)
            total += (i % 2 ? 4.0 : 2.0) * integrand(T * i / n);
        total *= T / n / 3.0;
        const std::vector<double> u{0.5, 1.0};
        double previous = 0.0;
        for (const double xi : {0.2, 0.1, 0.05})
        {
            HestonHullWhitePdeSettings pde;
            pde.cells = 100;
            pde.steps = 20;
            pde.logarithm = true;
            const auto plus = hhw_exact_characteristic_function(u, {v0, kappa, theta, xi, 0.4}, {a, sigma, rho_sr, -0.1}, T, pde);
            const auto minus = hhw_exact_characteristic_function(u, {v0, kappa, theta, xi, -0.4}, {a, sigma, rho_sr, 0.1}, T, pde);
            double gap = 0.0;
            for (std::size_t i = 0; i < u.size(); ++i)
            {
                const std::complex<double> iu(0.0, u[i]), limit = std::exp(0.5 * iu * (iu - 1.0) * total);
                gap = std::max(gap, std::abs(0.5 * (std::log(plus[i] / limit) + std::log(minus[i] / limit))));
            }
            std::cout << "[hhw-exact] xi " << xi << ": " << gap << " from the limit, ratio " << previous / gap << "\n";
            if (previous > 0.0)
            {
                EXPECT_NEAR(previous / gap, 4.0, 0.2);
            }
            previous = gap;
        }
    }

    TEST(HestonHullWhiteExact, ShippedGridIsConvergedAndTheCutoffCostsNothing)
    {
        // Two solves, 50 cells x 10 steps and 100 x 20, extrapolated, against
        // 200 x 40 and 400 x 80 extrapolated: 0.13 bp at worst, on
        // BENCHOP-SLV 3 (measured 2026-12-19), hence 0.15; on SPY's fits 0.005.
        // The default cutoff against none: 0.002 bp at worst.
        struct Case
        {
            Market m;
            double bound_bp;
        };
        for (const Case &c : {Case{benchop3(-0.5, 0.5), 0.15}, Case{benchop3(0.5, -0.5), 0.15}, Case{spy(10.0, 0.5), 0.02},
                              Case{spy(2.0, 0.5), 0.02}, Case{spy(0.25, 0.5), 0.02}, Case{spy(0.05, 0.5), 0.02}})
        {
            const auto K = smile(c.m);
            const auto shipped = vols(c.m, K), ref = vols(c.m, K, {200, 40, true, true, 1e-9}),
                       uncut = vols(c.m, K, {50, 10, true, true, 0.0});
            for (std::size_t k = 0; k < K.size(); ++k)
            {
                EXPECT_NEAR(shipped[k], ref[k], c.bound_bp) << "T=" << c.m.T << " K/F=" << K[k] / c.m.F;
                EXPECT_NEAR(shipped[k], uncut[k], 5e-3) << "T=" << c.m.T << " K/F=" << K[k] / c.m.F;
            }
        }
    }

    TEST(HestonHullWhiteExact, IsACharacteristicFunctionAndPutCallParityHolds)
    {
        // Rounding: the first cell of the fine grid is v_max / 100^4 ~ 1e-7
        // wide, so the difference weights reach 1e7 and 1 is kept to ~1e7
        // machine epsilons at most (5.4e-12 measured 2026-12-19).
        constexpr double kRounding = 1e-9;
        std::vector<double> u{0.0};
        for (double x = 0.25; x <= 400.0; x += 0.25)
            u.push_back(x);
        for (const Market &m : {benchop3(-0.5, 0.5), benchop3(0.5, -0.5), spy(10.0, 0.5), spy(0.25, -0.5)})
        {
            const auto phi = hhw_exact_characteristic_function(u, m.h, m.r, m.T);
            EXPECT_LT(std::abs(phi[0] - 1.0), kRounding);
            for (std::size_t i = 0; i < u.size(); ++i)
                ASSERT_LE(std::abs(phi[i]), 1.0 + kRounding) << "u=" << u[i];
            const auto K = smile(m);
            const auto calls = hhw_exact_cos_prices(m.F, K, m.T, m.P, m.h, m.r, true);
            const auto puts = hhw_exact_cos_prices(m.F, K, m.T, m.P, m.h, m.r, false);
            for (std::size_t k = 0; k < K.size(); ++k)
                EXPECT_NEAR(calls[k] - puts[k], m.P * (m.F - K[k]), 1e-10 * m.F) << "K/F=" << K[k] / m.F;
        }
        EXPECT_THROW(hhw_exact_correction({1.0}, {0.04, 1.0, 0.04, 0.5, 0.0}, {0.03, 0.01, 0.1, 0.0}, 0.0), InvalidInput);
    }

    TEST(HestonHullWhiteExact, MeetsTheLinearStandInAsTheVolOfVolVanishes)
    {
        // As xi -> 0, v stays next to its mean path, where sqrt(v) is linear:
        // the stand-in becomes exact and the two independent solves (a PDE in
        // v, a Riccati equation) must meet. Largest gap over the smile:
        // 2.12, 0.66, 0.14 and 0.03 bp at xi = 0.4, 0.2, 0.1, 0.05 (measured
        // 2026-12-23, since issue 852). Below 0.05 the
        // price is the stand-in's and reaches Rabinovitch's closed form
        // (lognormal forward, rho_{v,r} = 0), to the stand-in's own mesh
        // error: 1.4e-6 relative at worst here.
        Market m;
        m.T = 10.0;
        m.P = std::exp(-0.45);
        m.F = 100.0 / m.P;
        m.r = {0.05, 0.02, -0.6, 0.0};
        const auto K = smile(m);
        double previous = 1e9;
        for (const double xi : {0.4, 0.2, 0.1, 0.05})
        {
            m.h = {0.04, 1.5, 0.04, xi, -0.3};
            const auto exact = vols(m, K);
            const auto linear = h1linear_hw_cos_prices(m.F, K, m.T, m.P, m.h, m.r, true);
            double gap = 0.0;
            for (std::size_t k = 0; k < K.size(); ++k)
                gap = std::max(gap, std::abs(exact[k] - 1e4 * black76_implied_vol(linear[k], m.F, K[k], m.T, m.P)));
            std::cout << "[hhw-exact] xi " << xi << ": exact minus linear " << gap << " bp\n";
            EXPECT_LT(gap, previous) << "xi=" << xi;
            previous = gap;
        }
        EXPECT_LT(previous, 0.1);
        m.h = {0.04, 1.5, 0.04, 1e-4, 0.0};
        const auto p = hhw_exact_cos_prices(m.F, K, m.T, m.P, m.h, m.r, true);
        const double V = orc::hybrid_forward_variance(0.2, 0.05, 0.02, -0.6, m.T);
        for (std::size_t k = 0; k < K.size(); ++k)
        {
            const double closed = orc::black_forward_call(100.0, K[k], 0.0, m.P, m.T, V);
            EXPECT_NEAR(p[k], closed, 2e-6 * closed) << "K/F=" << K[k] / m.F;
        }
        EXPECT_THROW(hhw_exact_correction({1.0}, m.h, m.r, m.T), InvalidInput);
    }

    TEST(HestonHullWhiteExact, PricesTheMonteCarloModelOnEveryCell)
    {
        // #714's acceptance, one Monte-Carlo standard error + 5 bp of implied
        // vol, on every cell of issue 769: BENCHOP-SLV 3 in both signs of the
        // rates correlations (Feller ratio 0.04, sigma_r 9 %), #616's case at
        // xi 0.5 and 1, Grzelak & Oosterlee 2011's Table 4.1. The Monte-Carlo
        // prices are the C++ model's (QE, dt = 1/48, 2^21 or 2^22 paths),
        // benchmarks/results/2026-12-17-664-h2-hw.txt; BENCHOP's are the same
        // scheme Rao-Blackwellised (issue 770, WP 34 "§ #770", 2^20 paths).
        // The linear stand-in misses it by up to 30 bp.
        struct Cell
        {
            double K, mc, se;
        };
        struct Case
        {
            const char *name;
            Market m;
            std::vector<Cell> cells;
            bool linear_fails;
        };
        const double P6 = std::exp(-0.4), F6 = 100.0 * std::exp(-0.1) / P6;
        const double P41 = orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0);
        const auto coupling = [&](double xi, double rho_vr)
        { return Market{{0.04, 1.5, 0.04, xi, -0.5}, {0.05, 0.03, 0.3, rho_vr}, 10.0, P6, F6}; };
        const std::vector<Case> cases{
            {"BENCHOP-SLV 3 (-0.5, 0.5)",
             benchop3(-0.5, 0.5),
             {{75.297, 60.00598, 0.00298}, {125.496, 46.56526, 0.00386}, {200.793, 34.08399, 0.00430}},
             true},
            {"BENCHOP-SLV 3 (0.5, -0.5)",
             benchop3(0.5, -0.5),
             {{75.297, 63.80149, 0.00586}, {125.496, 51.15449, 0.00703}, {200.793, 38.93709, 0.00751}},
             true},
            {"#616 xi 1, rho_vr -0.5",
             coupling(1.0, -0.5),
             {{80.992, 45.38686, 0.00473}, {134.986, 27.07100, 0.00816}, {215.977, 12.43023, 0.00771}},
             true},
            {"#616 xi 1, rho_vr 0.5",
             coupling(1.0, 0.5),
             {{80.992, 44.26576, 0.00360}, {134.986, 26.59048, 0.01300}, {215.977, 13.19631, 0.01284}},
             false},
            {"#616 xi 0.5, rho_vr -0.5",
             coupling(0.5, -0.5),
             {{80.992, 46.27351, 0.00281}, {134.986, 29.18321, 0.00543}, {215.977, 14.99654, 0.00501}},
             false},
            {"#616 xi 0.5, rho_vr 0.5",
             coupling(0.5, 0.5),
             {{80.992, 45.24746, 0.00190}, {134.986, 28.62902, 0.00627}, {215.977, 15.47023, 0.00575}},
             false},
            {"Table 4.1, rho_xr 0.8",
             Market{{0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0, P41, 100.0 / P41},
             {{40.0, 74.49659, 0.00070}, {100.0, 46.20512, 0.00278}, {160.0, 28.91298, 0.01441}, {260.0, 14.18058, 0.01116}},
             false},
        };
        for (const Case &c : cases)
        {
            double worst_linear_excess = -1e9;
            for (const Cell &cell : c.cells)
            {
                const double exact = vols(c.m, {cell.K})[0];
                const double linear =
                    1e4 * black76_implied_vol(
                              h1linear_hw_cos_prices(c.m.F, {cell.K}, c.m.T, c.m.P, c.m.h, c.m.r, true)[0], c.m.F, cell.K,
                              c.m.T, c.m.P);
                const double mc = 1e4 * black76_implied_vol(cell.mc, c.m.F, cell.K, c.m.T, c.m.P);
                const double se = 1e4 * cell.se / black76_vega(c.m.F, cell.K, c.m.T, 1e-4 * mc, c.m.P);
                std::cout << "[hhw-exact] " << c.name << " K=" << cell.K << ": exact " << exact - mc << " bp, linear "
                          << linear - mc << " bp (MC se " << se << ")\n";
                EXPECT_LT(std::abs(exact - mc), se + 5.0) << c.name << " K=" << cell.K;
                worst_linear_excess = std::max(worst_linear_excess, std::abs(linear - mc) - se - 5.0);
            }
            if (c.linear_fails)
            {
                EXPECT_GT(worst_linear_excess, 0.0) << c.name;
            }
        }
    }

    TEST(HestonHullWhiteExact, PricesTheMonteCarloModelAtASmallVolOfVol)
    {
        // Issue 852. The first four sets are the corner where h spans many
        // powers of e over the grid: solved for h on the first grid they are
        // refused, 80 to 1e5 bp off, or 0.4 bp from converged (the third, on
        // which refining h's grid made it worse). In the last two the drift
        // at v = 0 dominates: carried as h and not h - 1, the solution came
        // out 0.3 and 0.6 bp off, with nothing to show it.
        // The reference is a Monte Carlo conditional on the variance's path,
        // which knows no characteristic function of Heston-Hull-White: QE
        // variance, 1600 steps, 5.1 million paths, Heston's closed form as a
        // control. F = 1, strikes at -2, 0 and 2 deviations (1 at most); price
        // and standard error of the puts.
        // Bound: three standard errors and 0.1 bp of vol at the money, the
        // step above which the series is solved again.
        struct Cell
        {
            double mc, se;
        };
        struct Case
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, deviation;
            std::vector<Cell> puts;
            bool one_grid_refused;
        };
        const std::vector<Case> cases{
            {{0.456, 0.322, 0.0209, 0.132, 0.936}, {0.0047, 0.0632, -0.948, -0.835}, 8.28, 1.0, {{-0.00000120, 3.0e-6}, {0.26464727, 1.6e-4}, {6.41056849, 2.5e-3}}, true},
            {{0.127, 0.336, 0.00149, 0.05, 0.439}, {0.0313, 0.0412, -0.915, -0.0748}, 8.13, 0.601111, {{-0.00000031, 3.8e-7}, {0.10868928, 1.1e-5}, {2.32780616, 4.7e-5}}, true},
            {{0.0749, 0.0984, 1.49e-4, 0.0778, 0.846}, {0.00773, 0.0824, -0.936, -0.656}, 1.85, 0.355961, {{0.00000204, 8.3e-7}, {0.10833786, 2.0e-5}, {1.04096137, 6.7e-5}}, false},
            {{0.24067884380714125, 0.10038961948909746, 0.007463061550899699, 0.07927130130776122, 0.2303851168909643}, {0.043747001338428924, 0.041869774709482874, -0.8921304831718401, 0.14778612295935423}, 5.298213800800114, 0.998915, {{0.00034675, 2.6e-7}, {0.31043545, 1.5e-5}, {6.38368687, 1.4e-4}}, true},
            {{0.0118, 9.4, 0.488, 0.06, 0.292}, {0.101, 0.00203, 0.552, 0.622}, 0.0467, 0.069209, {{0.00053553, 1.4e-10}, {0.02760784, 1.8e-9}, {0.14910200, 3.7e-9}}, false},
            {{0.036, 5.83, 1.31, 0.0506, 0.342}, {0.0031, 0.0173, -0.0925, -0.0891}, 0.0556, 0.111067, {{0.00082747, 2.6e-10}, {0.04428619, 2.9e-9}, {0.24981141, 6.4e-9}}, false},
        };
        for (const Case &c : cases)
        {
            const std::vector<double> K{std::exp(-2.0 * c.deviation), 1.0, std::exp(2.0 * c.deviation)};
            const double bp = 1e-4 * std::sqrt(c.T / (2.0 * std::numbers::pi)); // of vol at the money, per unit of strike
            const auto puts = hhw_exact_cos_prices(1.0, K, c.T, 1.0, c.h, c.r, false);
            for (std::size_t j = 0; j < K.size(); ++j)
            {
                std::cout << "[hhw-exact] xi " << c.h.xi << " T " << c.T << " K " << K[j] << ": " << (puts[j] - c.puts[j].mc) / (bp * K[j])
                          << " bp from the Monte Carlo (se " << c.puts[j].se / (bp * K[j]) << ")\n";
                EXPECT_NEAR(puts[j], c.puts[j].mc, 3.0 * c.puts[j].se + 0.1 * bp * K[j]);
            }
            HestonHullWhitePdeSettings once;
            once.refine = false;
            if (c.one_grid_refused)
            {
                EXPECT_THROW(hhw_exact_cos_prices(1.0, K, c.T, 1.0, c.h, c.r, false, {}, once), InvalidInput) << c.T;
            }
        }
    }

} // namespace quantModeling
