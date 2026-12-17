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
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/volatility.hpp"
#include "support/heston_dupire.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <utility>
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

    namespace
    {
        /// #678's world: NVDA's Heston (xi 4, Feller ratio 0.19) under a flat
        /// 55 % surface, whose SLV is Black-Scholes; three months.
        struct FlatNvda
        {
            const HestonParams h{0.83, 4.71, 0.319, 4.0, -0.57};
            const ForwardCurve curve = ForwardCurve::flat(kS0, 0.04, 0.01);
            const Time T = 0.25;
            const Real vol = 0.55;
            std::vector<Real> K, Tg, sig;
            FlatNvda()
            {
                for (Real k = 10.0; k <= 600.0; k += 2.0)
                    K.push_back(k);
                for (int j = 1; j <= 5; ++j)
                    Tg.push_back(0.05 * j);
                sig.assign(K.size() * Tg.size(), vol);
            }

            /// The calibration's own forward density's ATM call, relative to
            /// Black-Scholes, and its clamped mass.
            std::pair<Real, Real> atm_error(pde::SlvPdeSettings st) const
            {
                const GridLocalVol lv(K, Tg, sig);
                pde::PdeModel2D m;
                m.curve = curve;
                m.heston = h;
                const pde::SlvPdeCalibration cal = pde::solve_forward_2d(m, T, &lv, st);
                const Real F = curve.forward(T), df = curve.discount(T);
                const auto g = [&](Real x)
                { return std::max(F * std::exp(x) - F, 0.0); };
                const std::vector<Real> line = pde::cell_average_payoff(cal.xgrid, g, {0.0});
                const std::size_t nx = cal.xgrid.size();
                Real price = 0.0;
                for (std::size_t k = 0; k < cal.p.size(); ++k)
                    price += cal.p[k] * line[k % nx];
                return {df * price / black76_call_price(F, F, T, vol, df) - 1.0, cal.clamped_mass};
            }
        };

        pde::SlvPdeSettings flat_nvda_settings(std::size_t nx, std::size_t steps, Real power)
        {
            pde::SlvPdeSettings st;
            st.x_intervals = nx;
            st.v_intervals = 50;
            st.x_concentration = 0.5;
            st.time_steps = steps;
            st.time_power = power;
            return st;
        }
    } // namespace

    TEST(SLVPDE, RefiningXAloneStaysStable)
    {
        // #678: at 50 steps (200 a year, power 2), 800 cells put the last
        // steps at a diffusion number of 438; without the bound the
        // leverage's explicit coupling blows up (measured: 7.2 % of the mass
        // on the leverage's cap, the ATM call +0.99 % over Black-Scholes
        // where 400 cells give -0.29 %). With it the late steps are split
        // and the error falls with the cells: -0.92 / -0.29 / -0.08 % at
        // 200 / 400 / 800, the steps growing as 1 / dx^2 with them (59 /
        // 145 / 489), the error with the steps (the lag, first order).
        const FlatNvda w;
        pde::SlvPdeSettings off = flat_nvda_settings(800, 50, 2.0);
        off.max_diffusion_number = 0.0;
        const auto [e_off, clamped_off] = w.atm_error(off);
        std::printf("800 cells, no bound: ATM %+.4f %%, clamped mass %.4f\n", 100 * e_off, clamped_off);
        EXPECT_GT(clamped_off, 1e-2);

        std::vector<Real> err;
        for (std::size_t nx : {200, 400, 800})
        {
            const auto [e, clamped] = w.atm_error(flat_nvda_settings(nx, 50, 2.0));
            std::printf("%zu cells: ATM %+.4f %%, clamped mass %.4f\n", nx, 100 * e, clamped);
            EXPECT_EQ(clamped, 0.0) << nx;
            err.push_back(std::abs(e));
        }
        EXPECT_GT(err[0] / err[1], 2.5);
        EXPECT_GT(err[1] / err[2], 2.5);
        EXPECT_LT(err[2], 1.5e-3);
    }

    TEST(SLVPDE, ConvergesAtFirstOrderInTime)
    {
        // The leverage of a step is read at its start (the lag): first order
        // in the step. Uniform steps at 200 cells: -0.45 / -0.23 / -0.12 %
        // at 100 / 200 / 400 steps.
        const FlatNvda w;
        std::vector<Real> err;
        for (std::size_t n : {100, 200, 400})
            err.push_back(std::abs(w.atm_error(flat_nvda_settings(200, n, 1.0)).first));
        for (std::size_t k = 0; k + 1 < err.size(); ++k)
        {
            const Real order = std::log2(err[k] / err[k + 1]);
            std::printf("steps x2: error %.3e -> %.3e, order %.2f\n", err[k], err[k + 1], order);
            EXPECT_NEAR(order, 1.0, 0.2);
        }
    }

    TEST(SLVPDE, CorrectorConvergesAtSecondOrderInTime)
    {
        // #694: one corrector pass re-reads each step's leverage from the
        // density averaged over the step, which removes the lag's first
        // order term. The error then has a space part that the steps do not
        // move, so the order is read on the successive differences
        // e(n) - e(2n), which cancel it. Uniform steps, no split (the split
        // of #678 makes the coarse plans uneven). Measured (2026-12-16):
        // -0.195 / -0.0212 / -0.0091 / -0.0081 % at 25 / 50 / 100 / 200
        // steps, orders 3.85 and 3.59; past 200 steps the differences reach
        // the 1e-5 floor of the other errors, so the order is not read
        // there. 1.7 leaves room under second order.
        const FlatNvda w;
        std::vector<Real> e;
        for (std::size_t n : {25, 50, 100, 200})
        {
            pde::SlvPdeSettings st = flat_nvda_settings(200, n, 1.0);
            st.corrector_iterations = 1;
            st.max_diffusion_number = 0.0;
            const auto [err, clamped] = w.atm_error(st);
            EXPECT_EQ(clamped, 0.0) << n;
            e.push_back(err);
            std::printf("%zu steps, one corrector pass: ATM %+.5f %%\n", n, 100 * err);
        }
        for (std::size_t k = 0; k + 2 < e.size(); ++k)
        {
            const Real order = std::log2(std::abs((e[k] - e[k + 1]) / (e[k + 1] - e[k + 2])));
            std::printf("steps x2: order %.2f\n", order);
            EXPECT_GT(order, 1.7);
        }
        // Against the lag's first order (ConvergesAtFirstOrderInTime: -0.45 %
        // at 100 steps), at 100 steps.
        EXPECT_LT(std::abs(e[1]), 0.05e-2);
    }

    TEST(SLVPDE, ALocalVolJumpInTimeKeepsSecondOrder)
    {
        // #693: dupire_from_svi's local vol jumps in time at every expiry
        // (two columns 1e-9 apart). The step's leverage reads the vol at the
        // step's midpoint, so a step across the jump took one side's vol for
        // the whole step: an error of the order of the step, set by where
        // the jump fell in it. The plan now ends a step on each jump. A vol
        // flat in the strike, 15 % then 35 % from t = 0.3713; the site's
        // plan (power 2, one corrector pass), no split (#678's split makes
        // the coarse plans uneven), on a coarse grid (100 x 25 cells) whose
        // space error the steps do not move.
        const Real T = 1.0, t_jump = 0.3713, lo = 0.15, hi = 0.35, K = 102.0;
        const GridLocalVol lv({50.0, 200.0}, {0.2, t_jump, t_jump * (1.0 + 1e-9), 0.8},
                              {lo, lo, hi, hi, lo, lo, hi, hi});
        pde::PdeModel2D m;
        m.curve = ForwardCurve::flat(kS0, 0.03, 0.01);
        m.heston = HestonParams{0.04, 2.0, 0.04, 0.4, -0.6};
        const Real F = m.curve.forward(T);
        const auto call = [&](std::size_t n)
        {
            pde::SlvPdeSettings st;
            st.x_intervals = 100;
            st.v_intervals = 25;
            st.x_concentration = 0.5;
            st.time_steps = n;
            st.time_power = 2.0;
            st.corrector_iterations = 1;
            st.max_diffusion_number = 0.0;
            const pde::SlvPdeCalibration cal = pde::solve_forward_2d(m, T, &lv, st);
            EXPECT_TRUE(std::any_of(cal.plan.begin(), cal.plan.end(), [&](const pde::PdeStep &s)
                                    { return s.t1 == t_jump; }))
                << n;
            const auto g = [&](Real x)
            { return std::max(F * std::exp(x) - K, 0.0); };
            const std::vector<Real> line = pde::cell_average_payoff(cal.xgrid, g, {std::log(K / F)});
            const std::size_t nx = cal.xgrid.size();
            Real price = 0.0;
            for (std::size_t k = 0; k < cal.p.size(); ++k)
                price += cal.p[k] * line[k % nx];
            return price;
        };
        const Real fine = call(1600);
        std::vector<Real> err;
        for (std::size_t n : {50, 100, 200, 400})
            err.push_back(std::abs(call(n) - fine));
        const Real order = std::log2(err[1] / err[3]) / 2.0;
        std::printf("errors %.3e %.3e %.3e %.3e, order %.2f\n", err[0], err[1], err[2], err[3], order);
        // Measured (2026-12-16): 4.5e-3, 1.2e-3, 3.2e-4, 8.0e-5, order 1.97;
        // before #693 8.2e-2, 4.0e-3, 4.9e-3, 5.2e-3, stuck at 0.04 % of the
        // price (order -0.18).
        EXPECT_GT(order, 1.7);
        EXPECT_LT(order, 2.3);
        // SLV reprices its local vol: Black on the integrated variance
        // (11.85856), here within the 100 cells' error (measured -5.5e-3).
        const Real sd = std::sqrt(lo * lo * t_jump + hi * hi * (T - t_jump));
        EXPECT_NEAR(fine, black76_call_price(F, K, T, sd / std::sqrt(T), 1.0), 1e-2);
    }

    TEST(SLVPDE, AProportionalDividendKeepsSecondOrderInTime)
    {
        // #708: solve_pde_2d marches x = ln(S / F(t)), and a leverage that
        // depends on the strike reads S = F(t) e^x: at a proportional
        // dividend (the forward's jump, two pillars a second apart, as
        // testPDEForward's curve_with_dividend) the leverage on a fixed x
        // jumps with F. The step reads it at its midpoint, so a step across
        // the ex-date took one side's leverage for the whole step: an error
        // of the order of the step. The time grid now ends a step on each
        // jump of the forward (as on the leverage's breaks), the second
        // order of modified Craig-Sneyd (in 't Hout & Foulon 2010,
        // arxiv-0811.3427; in 't Hout & Wyns' proof, arxiv-1508.04296,
        // assumes coefficients smooth in time) is back on either side of it.
        // A dividend of 3 % at 0.3713 (no step count below lands on it by
        // itself), a skewed leverage of slope -0.8 in ln S; coarse 100 x 25
        // cells, whose space error the steps do not move.
        const Real T = 1.0, t_div = 0.3713, K = 102.0;
        const Real eps = 1.0 / (365.0 * 86400.0);
        std::vector<Time> pt = {t_div, t_div + eps, 1.0, 2.0};
        std::vector<Real> pf, pd;
        for (Time u : pt)
        {
            pf.push_back(kS0 * std::exp(0.03 * u) * (u > t_div ? 0.97 : 1.0));
            pd.push_back(std::exp(-0.04 * u));
        }
        pde::PdeModel2D m;
        m.curve = ForwardCurve::from_pillars(kS0, pt, pf, pd);
        m.heston = HestonParams{0.04, 2.0, 0.04, 0.4, -0.6};
        m.leverage = [](Time, const std::vector<Real> &S, std::vector<Real> &out)
        {
            for (std::size_t i = 0; i < S.size(); ++i)
                out[i] = 1.0 - 0.8 * std::tanh(std::log(S[i] / kS0));
        };
        const auto price = [&](std::size_t n)
        {
            pde::PdeSettings2D s;
            s.x_intervals = 100;
            s.v_intervals = 25;
            s.time_steps = n;
            return pde::solve_pde_2d(call(K, T), m, s).value;
        };
        const Real fine = price(3200);
        std::vector<Real> err;
        for (std::size_t n : {25, 50, 100, 200, 400})
            err.push_back(std::abs(price(n) - fine));
        const Real order = std::log2(err[1] / err[4]) / 3.0;
        std::printf("errors %.3e %.3e %.3e %.3e %.3e, order %.2f\n", err[0], err[1], err[2], err[3], err[4],
                    order);
        // Measured (2026-12-17): 2.4e-4, 6.5e-5, 1.4e-5, 3.4e-6, 8.1e-7,
        // order 2.11; before #708 1.6e-3, 1.5e-3, 1.9e-4, 2.1e-4, 2.1e-4
        // (order 0.95, stuck from 100 steps on).
        EXPECT_GT(order, 1.8) << err[0] << " " << err[1] << " " << err[2] << " " << err[3] << " " << err[4];
        EXPECT_LT(order, 2.3);

        // The forward solve with this fixed leverage (no local vol) lands on
        // the jump too: second order, and still the backward's exact
        // adjoint on its plan.
        const auto forward_call = [&](std::size_t n)
        {
            pde::SlvPdeSettings st;
            st.x_intervals = 100;
            st.v_intervals = 25;
            st.time_steps = n;
            const pde::SlvPdeCalibration cal = pde::solve_forward_2d(m, T, nullptr, st);
            const Real F = m.curve.forward(T);
            const auto g = [&](Real x)
            { return std::max(F * std::exp(x) - K, 0.0); };
            const std::vector<Real> line = pde::cell_average_payoff(cal.xgrid, g, {std::log(K / F)});
            const std::size_t nx = cal.xgrid.size();
            Real fwd = 0.0;
            for (std::size_t k = 0; k < cal.p.size(); ++k)
                fwd += cal.p[k] * line[k % nx];
            std::vector<Real> uT(cal.p.size());
            for (std::size_t k = 0; k < uT.size(); ++k)
                uT[k] = line[k % nx];
            const std::vector<Real> u0 = pde::backward_on_plan_2d(m, cal, T, uT);
            EXPECT_NEAR(fwd, u0[cal.anchor_x + nx * cal.anchor_v], 1e-12 * K) << n;
            return fwd;
        };
        const Real fwd_fine = forward_call(3200);
        std::vector<Real> fe;
        for (std::size_t n : {25, 50, 100, 200, 400})
            fe.push_back(std::abs(forward_call(n) - fwd_fine));
        const Real fwd_order = std::log2(fe[1] / fe[4]) / 3.0;
        std::printf("forward: errors %.3e %.3e %.3e %.3e %.3e, order %.2f\n", fe[0], fe[1], fe[2], fe[3], fe[4],
                    fwd_order);
        // Measured (2026-12-17): 1.9e-3, 4.8e-4, 1.2e-4, 2.9e-5, 7.1e-6,
        // order 2.02; before #708 an erratic 2.9e-5, 2.0e-3, 1.0e-4,
        // 1.9e-4, 2.2e-4 (order 1.05).
        EXPECT_GT(fwd_order, 1.8) << fe[0] << " " << fe[1] << " " << fe[2] << " " << fe[3] << " " << fe[4];
        EXPECT_LT(fwd_order, 2.3);
    }

} // namespace quantModeling
