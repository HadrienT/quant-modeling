// The 2D PDE under Heston by ADI (blueprint/wp/33-pde.md lot P3, issue
// #461): vanillas against COS, the measured order, Americans against the
// literature's references, barriers, the four splitting schemes, Feller
// violated, and the leverage hook SLV (P4) uses.
#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/forward_curve.hpp"

#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        pde::PdeProblem1D vanilla(bool call, Real K, Time T)
        {
            pde::PdeProblem1D p;
            p.maturity = T;
            p.payoff = [=](Real S)
            { return std::max(call ? S - K : K - S, Real(0.0)); };
            p.kinks = {K};
            return p;
        }

        pde::PdeModel2D model(Real S, Real r, Real q, HestonParams h)
        {
            pde::PdeModel2D m;
            m.curve = ForwardCurve::flat(S, r, q);
            m.heston = h;
            return m;
        }

        pde::PdeSettings2D grid(std::size_t nx, std::size_t nv, std::size_t nt)
        {
            pde::PdeSettings2D s;
            s.x_intervals = nx;
            s.v_intervals = nv;
            s.time_steps = nt;
            return s;
        }

        Real cos_price(Real S, Real r, Real q, const HestonParams &h, bool call, Real K, Time T)
        {
            // L = 20: the default 10 truncates the fat tail of xi = 0.9 by up
            // to 1.4 % out of the money.
            HestonCOSSettings cs;
            cs.n_terms = 1024;
            cs.truncation_L = 20.0;
            return heston_cos_price(S * std::exp((r - q) * T), K, T, std::exp(-r * T), h, call, cs);
        }

        // Feller satisfied (2 kappa theta = 0.12 > xi^2 = 0.09) and violated
        // (SPY-like: 2 kappa theta / xi^2 ~ 0.2).
        const HestonParams kFeller{0.04, 1.5, 0.04, 0.3, -0.6};
        const HestonParams kNoFeller{0.03, 1.0, 0.04, 0.9, -0.7};
    } // namespace

    TEST(PDEHeston, VanillasMatchCos)
    {
        for (const HestonParams &h : {kFeller, kNoFeller})
            for (bool call : {true, false})
                for (Real K : {80.0, 100.0, 120.0})
                {
                    const Real T = 1.0;
                    const auto sol = pde::solve_pde_2d(vanilla(call, K, T), model(100, 0.03, 0.01, h), grid(400, 200, 200));
                    const Real ref = cos_price(100, 0.03, 0.01, h, call, K, T);
                    EXPECT_NEAR(sol.value, ref, 1e-3 * ref + 2e-4)
                        << "xi=" << h.xi << " call=" << call << " K=" << K;
                }
    }

    TEST(PDEHeston, AtTheFinestGridWithin1e5Relative)
    {
        // The acceptance grid of #461: 800 x 400 x 400, an at-the-money call.
        const auto sol = pde::solve_pde_2d(vanilla(true, 100, 1.0), model(100, 0.03, 0.01, kFeller),
                                           grid(800, 400, 400));
        const Real ref = cos_price(100, 0.03, 0.01, kFeller, true, 100, 1.0);
        EXPECT_NEAR(sol.value, ref, 1e-5 * ref);
    }

    TEST(PDEHeston, SecondOrderInTheGrid)
    {
        const auto m = model(100, 0.03, 0.01, kFeller);
        const Real ref = cos_price(100, 0.03, 0.01, kFeller, false, 90, 1.0);
        std::vector<Real> err;
        for (std::size_t n : {50, 100, 200})
            err.push_back(std::abs(pde::solve_pde_2d(vanilla(false, 90, 1.0), m, grid(2 * n, n, n)).value - ref));
        const Real p1 = std::log2(err[0] / err[1]), p2 = std::log2(err[1] / err[2]);
        EXPECT_GT(p1, 1.6) << err[0] << " " << err[1] << " " << err[2];
        EXPECT_GT(p2, 1.6) << err[0] << " " << err[1] << " " << err[2];
    }

    TEST(PDEHeston, ConvergesWithFellerViolated)
    {
        const auto m = model(100, 0.03, 0.01, kNoFeller);
        const Real ref = cos_price(100, 0.03, 0.01, kNoFeller, false, 90, 1.0);
        Real previous = 1e300;
        for (std::size_t n : {50, 100, 200})
        {
            const Real e = std::abs(pde::solve_pde_2d(vanilla(false, 90, 1.0), m, grid(2 * n, n, n)).value - ref);
            EXPECT_LT(e, previous) << "n=" << n;
            previous = e;
        }
        EXPECT_LT(previous, 1e-3);
    }

    TEST(PDEHeston, FourSchemesAgree)
    {
        const auto m = model(100, 0.03, 0.01, kFeller);
        const Real ref = cos_price(100, 0.03, 0.01, kFeller, true, 105, 0.5);
        for (auto sch : {pde::AdiScheme::Douglas, pde::AdiScheme::CraigSneyd, pde::AdiScheme::ModifiedCraigSneyd,
                         pde::AdiScheme::HundsdorferVerwer})
        {
            auto s = grid(400, 200, 200);
            s.scheme = sch;
            EXPECT_NEAR(pde::solve_pde_2d(vanilla(true, 105, 0.5), m, s).value, ref, 2e-3)
                << static_cast<int>(sch);
        }
    }

    TEST(PDEHeston, AmericanPutMatchesIkonenToivanen)
    {
        // Ikonen & Toivanen (2008)'s reference values (also Clarke & Parrott
        // 1999, Haentjens & in 't Hout 2015): kappa 5, theta 0.16, xi 0.9,
        // rho 0.1, r 0.1, q 0, K 10, T 0.25.
        const std::vector<Real> spots = {8, 9, 10, 11, 12};
        const std::vector<std::pair<Real, std::vector<Real>>> refs = {
            {0.0625, {2.000000, 1.107629, 0.520038, 0.213681, 0.082046}},
            {0.25, {2.078372, 1.333640, 0.795983, 0.448277, 0.242813}},
        };
        for (const auto &[v0, prices] : refs)
            for (std::size_t k = 0; k < spots.size(); ++k)
            {
                const HestonParams h{v0, 5.0, 0.16, 0.9, 0.1};
                pde::PdeProblem1D p = vanilla(false, 10.0, 0.25);
                p.exercise = pde::PdeExercise{p.payoff, true, {}};
                const auto sol = pde::solve_pde_2d(p, model(spots[k], 0.1, 0.0, h), grid(400, 200, 200));
                EXPECT_NEAR(sol.value, prices[k], 2e-3) << "v0=" << v0 << " S=" << spots[k];
                const auto euro = pde::solve_pde_2d(vanilla(false, 10.0, 0.25), model(spots[k], 0.1, 0.0, h),
                                                    grid(400, 200, 200));
                EXPECT_GE(sol.value, euro.value - 1e-10);
            }
    }

    TEST(PDEHeston, BarrierAtVanishingVolOfVolIsBlackScholes)
    {
        // xi -> 0 and v0 = theta: Black-Scholes at sqrt(theta).
        const HestonParams h{0.04, 1.0, 0.04, 1e-4, 0.0};
        for (bool in : {false, true})
        {
            pde::PdeProblem1D p = vanilla(true, 100, 1.0);
            pde::PdeKnockOut ko;
            ko.lower = 85.0;
            ko.rebate = 0.0;
            p.knock_out = ko;
            const Real out = pde::solve_pde_2d(p, model(100, 0.05, 0.02, h), grid(400, 50, 200)).value;
            BarrierClosedFormTerms t;
            t.type = BarrierType::DownAndOut;
            t.strike = 100;
            t.barrier = 85;
            t.rate = 0.05;
            t.dividend = 0.02;
            t.vol = 0.2;
            if (!in)
                EXPECT_NEAR(out, reiner_rubinstein_barrier(t), 2e-3);
            else
            {
                const Real vanilla_v = pde::solve_pde_2d(vanilla(true, 100, 1.0), model(100, 0.05, 0.02, h),
                                                         grid(400, 50, 200))
                                           .value;
                t.type = BarrierType::DownAndIn;
                EXPECT_NEAR(vanilla_v - out, reiner_rubinstein_barrier(t), 3e-3);
            }
        }
    }

    TEST(PDEHeston, DiscreteBarrierBetweenContinuousAndVanilla)
    {
        const auto m = model(100, 0.03, 0.0, kFeller);
        pde::PdeProblem1D p = vanilla(true, 100, 1.0);
        pde::PdeKnockOut ko;
        ko.upper = 130.0;
        p.knock_out = ko;
        const Real cont = pde::solve_pde_2d(p, m, grid(300, 100, 200)).value;
        ko.continuous = false;
        for (int i = 1; i <= 12; ++i)
            ko.dates.push_back(i / 12.0);
        p.knock_out = ko;
        const Real monthly = pde::solve_pde_2d(p, m, grid(300, 100, 240)).value;
        const Real plain = pde::solve_pde_2d(vanilla(true, 100, 1.0), m, grid(300, 100, 200)).value;
        EXPECT_GT(monthly, cont);
        EXPECT_LT(monthly, plain);
    }

    TEST(PDEHeston, ConstantLeverageIsARescaledHeston)
    {
        // L = c: v' = c^2 v is Heston with v0 c^2, theta c^2, xi c.
        const Real c = 1.2;
        pde::PdeModel2D lev = model(100, 0.02, 0.0, kFeller);
        lev.leverage = [c](Time, const std::vector<Real> &S, std::vector<Real> &out)
        { std::fill(out.begin(), out.end(), c); (void)S; };
        HestonParams h = kFeller;
        h.v0 *= c * c;
        h.theta *= c * c;
        h.xi *= c;
        const Real a = pde::solve_pde_2d(vanilla(false, 95, 1.0), lev, grid(300, 150, 150)).value;
        const Real ref = cos_price(100, 0.02, 0.0, h, false, 95, 1.0);
        EXPECT_NEAR(a, ref, 2e-3);
    }

} // namespace quantModeling
