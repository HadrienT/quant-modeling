// The SLV step's leverage (mc::slv_step_leverage, #672, #452): L(S_t)
// corrected to first order in dt for the covariance of the log-spot and the
// variance within the step. Properties: it is the leverage itself where the
// leverage is flat in the spot or ρ = 0, the correction is first order in
// dt with the sign of -ρ dL/dS, and on a leverage steep in the spot at a low
// Feller ratio it removes most of the frozen step's bias against the
// backward 2D PDE priced with the same leverage (no time step of the Monte
// Carlo kind there).
#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "support/heston_dupire.hpp"

#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS0 = 100.0;
        // SPY's production Heston of testSLVPDE (Feller ratio 0.18): the
        // surface. The SLV's own Heston is the same with xi raised so that
        // its Feller ratio is 0.10, the lowest production has fitted (#672):
        // its leverage then reaches about 2 near the spot at short dates and
        // falls steeply above it.
        const HestonParams kSurface{0.04060732078531336, 4.025486144774295, 0.05394477227831586, 1.5690999866189679,
                                    -0.74603855455912};

        HestonParams low_feller(Real nu)
        {
            HestonParams h = kSurface;
            h.xi = std::sqrt(2.0 * h.kappa * h.theta / nu);
            return h;
        }

        mc::HestonParamsT<double> step_params(const HestonParams &h)
        {
            return {h.v0, h.kappa, h.theta, h.xi, h.rho};
        }

        mc::GridView<Real> view(const std::vector<Real> &K, const std::vector<Real> &T, const std::vector<Real> &L)
        {
            mc::GridView<Real> g;
            g.K = K.data();
            g.nK = static_cast<int>(K.size());
            g.T_grid = T.data();
            g.nT = static_cast<int>(T.size());
            g.v = L.data();
            return g;
        }

        /// A two-column leverage, linear in the spot: L = a + b (S - 100).
        struct LinearLeverage
        {
            std::vector<Real> K{50.0, 100.0, 150.0}, T{0.0, 1.0}, L;
            LinearLeverage(Real a, Real b)
            {
                for (Real k : K)
                    for (int j = 0; j < 2; ++j)
                        L.push_back(a + b * (k - 100.0));
            }
            mc::GridView<Real> grid() const { return view(K, T, L); }
        };
    } // namespace

    TEST(SLVStepLeverage, IsTheLeverageWhereItIsFlatOrRhoIsZero)
    {
        const mc::HestonParamsT<double> h = step_params(low_feller(0.10));
        const LinearLeverage flat(1.3, 0.0), sloped(1.0, 0.01);
        for (double v : {0.0, 0.01, 0.04, 0.3})
            for (double dt : {1.0 / 252, 1.0 / 52})
            {
                EXPECT_EQ(mc::slv_step_leverage(flat.grid(), h, 104.0, v, 0.5, dt),
                          mc::leverage_staircase(flat.grid(), 104.0, 0.5));
                mc::HestonParamsT<double> h0 = h;
                h0.rho = 0.0;
                EXPECT_EQ(mc::slv_step_leverage(sloped.grid(), h0, 104.0, v, 0.5, dt),
                          mc::leverage_staircase(sloped.grid(), 104.0, 0.5));
            }
        // Outside the strikes the leverage is flat: no correction.
        EXPECT_EQ(mc::slv_step_leverage(sloped.grid(), h, 170.0, 0.04, 0.5, 1.0 / 252),
                  mc::leverage_staircase(sloped.grid(), 170.0, 0.5));
    }

    TEST(SLVStepLeverage, CorrectionIsFirstOrderWithTheSignOfMinusRhoSlope)
    {
        // L_eff^2 = L^2 (1 + e), e = 2 (dL/dS) S rho xi w: with rho < 0 a
        // leverage rising in the spot is lowered, a falling one raised, and
        // e halves with the step (w = dt/3 at v = 0, dt/2 for v >> kappa
        // theta dt).
        const mc::HestonParamsT<double> h = step_params(low_feller(0.10));
        const LinearLeverage up(1.0, 0.01), down(1.0, -0.01);
        for (double v : {0.0, 0.002, 0.04, 0.3})
        {
            const double L = mc::leverage_staircase(up.grid(), 104.0, 0.5);
            const double d1 = mc::slv_step_leverage(up.grid(), h, 104.0, v, 0.5, 1.0 / 252) - L;
            const double d2 = mc::slv_step_leverage(up.grid(), h, 104.0, v, 0.5, 1.0 / 504) - L;
            EXPECT_LT(d1, 0.0) << v;
            EXPECT_GT(mc::slv_step_leverage(down.grid(), h, 104.0, v, 0.5, 1.0 / 252) -
                          mc::leverage_staircase(down.grid(), 104.0, 0.5),
                      0.0)
                << v;
            // Halving the step halves the correction, to within the
            // O(dt^2) of w's mean reversion and of the square root: the
            // ratio measured 1.95 at v = 0.002, where kappa (theta - v) dt
            // is largest against v, and 1.99 to 2.00 elsewhere.
            EXPECT_NEAR(d1 / d2, 2.0, 0.08) << v;
        }
        // At v = 0, w -> dt / 3: e = 2 (dL/dS) S rho xi dt / 3 to first order.
        const double dt = 1e-5;
        const double e_expected = 2.0 * 0.01 * 104.0 * h.rho * h.xi * dt / 3.0;
        const double L = mc::leverage_staircase(up.grid(), 104.0, 0.5);
        const double Le = mc::slv_step_leverage(up.grid(), h, 104.0, 0.0, 0.5, dt);
        EXPECT_NEAR((Le * Le) / (L * L) - 1.0, e_expected, 1e-4 * std::fabs(e_expected));
    }

    TEST(SLVStepLeverage, RemovesMostOfTheFrozenStepsBiasAtALowFellerRatio)
    {
        // The #672 stress on a Heston surface: the leverage of an SLV whose
        // Heston has Feller ratio 0.10, calibrated by the forward PDE at
        // production's 200 steps a year, priced three ways: the backward 2D
        // PDE (the reference), and Monte Carlo at 1/252 by QE with the
        // leverage held at L(S_t) (the step before #672) and with
        // slv_step_leverage, on the same draws. The Monte Carlo has a Heston
        // control variate (the SLV's Heston, L = 1, on the same draws, priced
        // by COS).
        const HestonParams hs = low_feller(0.10);
        std::vector<Real> K_grid, T_grid;
        for (int i = 0; i < 80; ++i)
            K_grid.push_back(kS0 * std::exp(-0.9 + 1.5 * static_cast<Real>(i) / 79.0));
        for (Real t : {0.02, 0.05, 0.1, 0.2, 0.35, 0.5})
            T_grid.push_back(t);
        const std::vector<Real> sigma_loc = test_support::heston_local_vol(kSurface, kS0, K_grid, T_grid);
        SLVPdeCalibrationSettings cs;
        cs.steps_per_year = 200.0;
        cs.time_power = 1.0;
        const auto lev = std::make_shared<SLVLeverageGrid>(
            calibrate_slv_leverage_pde(kS0, 0.0, 0.0, hs, K_grid, T_grid, sigma_loc, cs));
        const mc::GridView<Real> g = view(lev->K_grid, lev->T_grid, lev->leverage);

        const Real K = 100.0, T = 0.25;
        pde::PdeModel2D m;
        m.curve = ForwardCurve::flat(kS0, 0.0, 0.0);
        m.heston = hs;
        m.leverage = [lev](Time t, const std::vector<Real> &S, std::vector<Real> &out)
        {
            const mc::GridView<Real> v = view(lev->K_grid, lev->T_grid, lev->leverage);
            for (std::size_t i = 0; i < S.size(); ++i)
                out[i] = mc::leverage_staircase(v, S[i], t);
        };
        m.breaks = lev->T_grid;
        pde::PdeProblem1D call;
        call.maturity = T;
        call.payoff = [K](Real S)
        { return std::max(S - K, Real(0.0)); };
        call.kinks = {K};
        pde::PdeSettings2D s; // within 0.04 % of 400 x 200 x 400 (3.2716), 10 times faster
        s.x_intervals = 200;
        s.v_intervals = 100;
        s.time_steps = 200;
        const Real pde_price = pde::solve_pde_2d(call, m, s).value;

        HestonCOSSettings cos;
        cos.n_terms = 1024;
        cos.truncation_L = 12.0;
        const Real heston_price = heston_cos_prices(kS0, {K}, T, 1.0, hs, true, cos)[0];

        const mc::HestonParamsT<double> h = step_params(hs);
        const int n = 63; // 1/252
        const double dt = T / n;
        const long N = 200000;
        std::mt19937_64 rng(20261216);
        std::normal_distribution<double> z;
        double frozen = 0.0, corrected = 0.0, diff = 0.0, diff2 = 0.0, f2 = 0.0;
        for (long p = 0; p < N; ++p)
        {
            double Sf = kS0, vf = hs.v0, Sc = kS0, vc = hs.v0, Sh = kS0, vh = hs.v0;
            for (int i = 0; i < n; ++i)
            {
                const double zv = z(rng), zs = z(rng), t = (i + 1) * dt; // the step's end, as SLVSimModel reads it
                mc::qe_step(h, mc::leverage_staircase(g, Sf, t), 0.0, 0.0, Sf, vf, dt, zv, zs);
                mc::slv_qe_step(g, h, 0.0, 0.0, Sc, vc, t, dt, zv, zs);
                mc::qe_step(h, 1.0, 0.0, 0.0, Sh, vh, dt, zv, zs);
            }
            const double ph = std::max(Sh - K, 0.0);
            const double xf = std::max(Sf - K, 0.0) - ph, xc = std::max(Sc - K, 0.0) - ph;
            frozen += xf;
            f2 += xf * xf;
            corrected += xc;
            diff += xc - xf;
            diff2 += (xc - xf) * (xc - xf);
        }
        frozen = heston_price + frozen / N;
        corrected = heston_price + corrected / N;
        const double se = std::sqrt((f2 / N - std::pow(frozen - heston_price, 2)) / N);
        const double bias_frozen = frozen - pde_price, bias_corrected = corrected - pde_price;
        std::printf("PDE %.5f; frozen %.5f (%+.3f %%), corrected %.5f (%+.3f %%), se %.3f %%\n", pde_price, frozen,
                    100.0 * bias_frozen / pde_price, corrected, 100.0 * bias_corrected / pde_price,
                    100.0 * se / pde_price);
        // Measured (2026-12-16): PDE 3.2703, frozen +1.16 %, corrected
        // +0.50 %, se 0.08 %: the corrected step keeps 0.43 of the frozen
        // one's bias. The bound 0.6 is about 5 standard errors of that ratio
        // away (the two runs share their draws: their difference is known to
        // 0.01 %, so the ratio's error is the frozen bias's, 0.08 / 1.16).
        ASSERT_GT(bias_frozen, 6.0 * se);
        EXPECT_LT(std::fabs(bias_corrected), 0.6 * bias_frozen);
    }
} // namespace quantModeling
