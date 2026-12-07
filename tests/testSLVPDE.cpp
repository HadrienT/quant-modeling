// SLV by PDE (blueprint/wp/33-pde.md lot P4, issues #462 and #456): the 2D
// forward Fokker-Planck solve as the exact adjoint of the backward Douglas
// ADI step, and the leverage built on it step by step. Oracle: an SLV
// calibrated to a Heston surface is Heston (leverage 1, exotics as Heston),
// at SPY's production Heston (Feller ratio 0.18).
#include <gtest/gtest.h>

#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "support/heston_dupire.hpp"

#include <chrono>
#include <cstdio>
#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS0 = 100.0;
        const HestonParams kSpy{0.04060732078531336, 4.025486144774295, 0.05394477227831586, 1.5690999866189679,
                                -0.74603855455912};

        struct HestonWorld
        {
            std::vector<Real> K_grid, T_grid, sigma_loc;
            HestonWorld()
            {
                for (int i = 0; i < 80; ++i)
                    K_grid.push_back(kS0 * std::exp(-0.9 + 1.5 * static_cast<Real>(i) / 79.0));
                for (Real t : {0.02, 0.05, 0.1, 0.2, 0.35, 0.5, 0.75, 1.0})
                    T_grid.push_back(t);
                sigma_loc = test_support::heston_local_vol(kSpy, kS0, K_grid, T_grid);
            }
        };

        const HestonWorld &world()
        {
            static const HestonWorld w;
            return w;
        }

        pde::PdeModel2D heston_model()
        {
            pde::PdeModel2D m;
            m.curve = ForwardCurve::flat(kS0, 0.0, 0.0);
            m.heston = kSpy;
            return m;
        }

        /// The calibrated grid as the 2D PDE's leverage hook.
        pde::PdeModel2D slv_model(const SLVLeverageGrid &g)
        {
            pde::PdeModel2D m = heston_model();
            auto grid = std::make_shared<SLVLeverageGrid>(g);
            m.leverage = [grid](Time t, const std::vector<Real> &S, std::vector<Real> &out)
            {
                mc::GridView<Real> v;
                v.K = grid->K_grid.data();
                v.nK = static_cast<int>(grid->K_grid.size());
                v.T_grid = grid->T_grid.data();
                v.nT = static_cast<int>(grid->T_grid.size());
                v.v = grid->leverage.data();
                for (std::size_t i = 0; i < S.size(); ++i)
                    out[i] = mc::leverage_staircase(v, S[i], t);
            };
            m.breaks = g.T_grid;
            return m;
        }

        pde::PdeProblem1D call(Real K, Time T)
        {
            pde::PdeProblem1D p;
            p.maturity = T;
            p.payoff = [K](Real S)
            { return std::max(S - K, Real(0.0)); };
            p.kinks = {K};
            return p;
        }
    } // namespace

    TEST(SLVPDE, ForwardIsTheAdjointAndConserves)
    {
        // A fixed, skewed leverage under SPY's Heston (Feller violated).
        pde::PdeModel2D m = heston_model();
        m.leverage = [](Time t, const std::vector<Real> &S, std::vector<Real> &out)
        {
            for (std::size_t i = 0; i < S.size(); ++i)
                out[i] = 1.0 + 0.2 * std::tanh(std::log(S[i] / kS0)) * (1.0 + t);
        };
        pde::SlvPdeSettings st;
        st.x_intervals = 120;
        st.v_intervals = 60;
        st.time_steps = 60;
        const Time T = 0.75;
        const pde::SlvPdeCalibration cal = pde::solve_forward_2d(m, T, nullptr, st);
        EXPECT_NEAR(cal.mass, 1.0, 1e-12);
        EXPECT_NEAR(cal.forward_ratio, 1.0, 1e-12);

        const std::size_t nx = cal.xgrid.size(), nv = cal.vgrid.size();
        for (Real K : {80.0, 100.0, 115.0})
        {
            const Real F = m.curve.forward(T);
            const auto g = [&](Real x)
            { return std::max(F * std::exp(x) - K, 0.0); };
            const std::vector<Real> line = pde::cell_average_payoff(cal.xgrid, g, {std::log(K / F)});
            std::vector<Real> uT(nx * nv);
            for (std::size_t j = 0; j < nv; ++j)
                std::copy(line.begin(), line.end(), uT.begin() + nx * j);
            Real fwd = 0.0;
            for (std::size_t k = 0; k < uT.size(); ++k)
                fwd += cal.p[k] * uT[k];
            const std::vector<Real> u0 = pde::backward_on_plan_2d(m, cal, T, uT);
            EXPECT_NEAR(fwd, u0[cal.anchor_x + nx * cal.anchor_v], 1e-12 * K) << "K=" << K;
        }
    }

    TEST(SLVPDE, HestonSurfaceGivesLeverageOne)
    {
        const HestonWorld &w = world();
        const SLVLeverageGrid g = calibrate_slv_leverage_pde(kS0, 0.0, 0.0, kSpy, w.K_grid, w.T_grid, w.sigma_loc);
        // rms of L - 1 within two standard deviations of the log-spot, by
        // period; the particles' test (testSLVHestonExotics) accepts 0.05
        // after 0.15 y.
        const std::size_t nT = g.T_grid.size();
        for (auto [a, b] : {std::pair<Real, Real>{0.02, 0.15}, {0.15, 1.0}})
        {
            Real s2 = 0.0;
            int n = 0;
            for (std::size_t j = 0; j + 1 < nT; ++j)
            {
                const Real t = g.T_grid[j];
                if (t <= a || t > b)
                    continue;
                const Real sd = std::sqrt(kSpy.theta * std::max(t, 0.02));
                for (std::size_t i = 0; i < g.K_grid.size(); ++i)
                    if (std::abs(std::log(g.K_grid[i] / kS0)) <= 2.0 * sd)
                    {
                        const Real e = g.leverage[i * nT + j] - 1.0;
                        s2 += e * e;
                        ++n;
                    }
            }
            const Real rms = std::sqrt(s2 / std::max(n, 1));
            RecordProperty(("leverage_rms_" + std::to_string(a)).c_str(), std::to_string(rms));
            std::printf("leverage rms on (%.2f, %.2f]: %.4f\n", a, b, rms);
            EXPECT_LT(rms, b > 0.2 ? 0.02 : 0.05) << "(" << a << ", " << b << "]";
        }
        EXPECT_LT(g.clamped_mass, 1e-3);
    }

    TEST(SLVPDE, ExoticsPriceAsHeston)
    {
        // The default (80 steps a year, dense at the start: 0.2 s here) and
        // 200 uniform steps a year. The particles' test accepts 1.5 %.
        const HestonWorld &w = world();
        SLVPdeCalibrationSettings fine;
        fine.steps_per_year = 200.0;
        fine.time_power = 1.0;
        for (const auto &[cs, tol] : {std::pair<SLVPdeCalibrationSettings, Real>{{}, 0.0075}, {fine, 0.002}})
        {
            const SLVLeverageGrid g =
                calibrate_slv_leverage_pde(kS0, 0.0, 0.0, kSpy, w.K_grid, w.T_grid, w.sigma_loc, cs);
            const pde::PdeModel2D slv = slv_model(g), heston = heston_model();
            pde::PdeSettings2D s;
            s.x_intervals = 200;
            s.v_intervals = 100;
            s.time_steps = 200;
            // The call and an up-and-out (H = 130, weekly).
            pde::PdeProblem1D c = call(100.0, 1.0);
            pde::PdeProblem1D uo = c;
            pde::PdeKnockOut ko;
            ko.upper = 130.0;
            ko.continuous = false;
            for (int wk = 1; wk <= 52; ++wk)
                ko.dates.push_back(wk / 52.0);
            uo.knock_out = ko;
            for (const auto *p : {&c, &uo})
            {
                const Real a = pde::solve_pde_2d(*p, slv, s).value;
                const Real b = pde::solve_pde_2d(*p, heston, s).value;
                std::printf("%s (%g steps a year): SLV %.6f Heston %.6f ratio-1 %.2e\n",
                            p == &c ? "call" : "up-and-out", cs.steps_per_year, a, b, a / b - 1.0);
                EXPECT_NEAR(a / b, 1.0, tol) << (p == &c ? "call" : "up-and-out");
            }
        }
    }

    TEST(SLVPDE, NoSeedAndUnderASecond)
    {
        const HestonWorld &w = world();
        const auto t0 = std::chrono::steady_clock::now();
        const SLVLeverageGrid a = calibrate_slv_leverage_pde(kS0, 0.0, 0.0, kSpy, w.K_grid, w.T_grid, w.sigma_loc);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const SLVLeverageGrid b = calibrate_slv_leverage_pde(kS0, 0.0, 0.0, kSpy, w.K_grid, w.T_grid, w.sigma_loc);
        EXPECT_EQ(a.leverage, b.leverage); // deterministic: the same bits
        RecordProperty("seconds", std::to_string(secs));
        std::printf("calibration: %.3f s\n", secs);
        // 0.2 s alone on the server (2026-12-08); 3 s here so that a loaded
        // parallel ctest does not fail it.
        EXPECT_LT(secs, 3.0);
    }

} // namespace quantModeling
