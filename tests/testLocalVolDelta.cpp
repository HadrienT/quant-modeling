// The local-vol delta's convention (#554): the surface sigma_loc(t, S) is
// held fixed in absolute S when the spot moves ("sticky local vol"). On a
// skew that steepens towards the short end, as the equity markets', that
// delta lies further below Black-Scholes than the textbook first-order
// rule Delta_BS + vega d(sigma)/dK, which holds only for a skew flat in
// time.

#include <gtest/gtest.h>

#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/inputs.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS0 = 100.0, kT = 1.0, kSigma0 = 0.2;

        /// sigma_loc(t, S) = sigma0 + b(t) ln(S / S0), b(t) = b1 t^-alpha
        /// (t floored at 1/52, the grid's first column), clamped to
        /// [0.05, 0.8]. On an absolute-strike grid, as the API builds it.
        LocalVolSurface power_skew_surface(Real b1, Real alpha)
        {
            LocalVolSurface s;
            for (Real k = -1.5; k <= 1.5 + 1e-12; k += 0.01)
                s.K_grid.push_back(kS0 * std::exp(k));
            s.T_grid = {0.0};
            for (Real t = 1.0 / 52.0; t <= kT + 1.0 / 104.0; t += 1.0 / 52.0)
                s.T_grid.push_back(t);
            for (const Real K : s.K_grid)
                for (const Real t : s.T_grid)
                {
                    const Real b = b1 * std::pow(std::max(t, 1.0 / 52.0), -alpha);
                    const Real v = kSigma0 + b * std::log(K / kS0);
                    s.sigma_loc_flat.push_back(std::clamp(v, Real(0.05), Real(0.8)));
                }
            return s;
        }

        PdeLocalVolInput call_input(const LocalVolSurface &s, Real spot, Real strike)
        {
            PdeLocalVolInput in;
            in.spot = spot;
            in.surface = s;
            in.strike = strike;
            in.maturity = kT;
            in.space_steps = 800;
            in.time_steps = 400;
            in.compute_greeks = false;
            return in;
        }

        Real norm_cdf(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }
    } // namespace

    TEST(LocalVolDelta, TheSurfaceIsHeldInAbsoluteSpot)
    {
        // The PDE's delta, read on its grid, is the bump-and-reprice in
        // which the spot moves and sigma_loc(t, S) stays where it is.
        const LocalVolSurface s = power_skew_surface(-0.1, 0.4);
        PdeLocalVolInput in = call_input(s, kS0, kS0);
        in.compute_greeks = true;
        const Real grid_delta = price_pde_local_vol(in).greeks.delta.value();
        const Real h = 0.01 * kS0;
        const Real up = price_pde_local_vol(call_input(s, kS0 + h, kS0)).npv;
        const Real down = price_pde_local_vol(call_input(s, kS0 - h, kS0)).npv;
        const Real bumped = (up - down) / (2.0 * h);
        EXPECT_NEAR(grid_delta, bumped, 2e-4);
        // A surface that moved with the spot would give the sticky-moneyness
        // delta (C - K dC/dK) / S instead: 0.064 above here.
        const Real dK = 0.01 * kS0;
        const Real cu = price_pde_local_vol(call_input(s, kS0, kS0 + dK)).npv;
        const Real cd = price_pde_local_vol(call_input(s, kS0, kS0 - dK)).npv;
        const Real c = price_pde_local_vol(call_input(s, kS0, kS0)).npv;
        const Real moneyness_delta = (c - kS0 * (cu - cd) / (2.0 * dK)) / kS0;
        EXPECT_GT(moneyness_delta - grid_delta, 0.05) << moneyness_delta << " " << grid_delta;
    }

    TEST(LocalVolDelta, TheSkewsTermStructureSetsTheGapToBlackScholes)
    {
        // First order in the skew, for b(t) = b1 t^-alpha: the implied skew
        // at T weighs b(t) by t/T, a spot move by 1 - t/T, so
        // d(sigma_imp)/d(ln S) at fixed K = implied skew / (1 - alpha), and
        // Delta_LV = Delta_BS + vega d(sigma)/dK / (1 - alpha). alpha = 0 is
        // the textbook rule (Hagan et al. 2002, Derman's (S + K) / 2).
        // Measured (b1 = -0.05): the gap Delta_LV - Delta_BS is -0.00992
        // at alpha = 0, the prediction to 1e-5; at alpha = 0.4, -0.01949
        // against -0.02067 predicted (6 %: second order and the floor of
        // b(t) at 1/52), where the textbook rule says -0.01240. On SPY at
        // 1 y (#554) the gap is 1.63 times the textbook's, alpha ~ 0.39.
        for (const Real alpha : {0.0, 0.4})
        {
            const LocalVolSurface s = power_skew_surface(-0.05, alpha);
            PdeLocalVolInput in = call_input(s, kS0, kS0);
            in.compute_greeks = true;
            const PricingResult r = price_pde_local_vol(in);
            const Real dK = 0.01 * kS0;
            const auto iv = [&](Real K)
            { return black76_implied_vol(price_pde_local_vol(call_input(s, kS0, K)).npv, kS0, K, kT, 1.0); };
            const Real sigma = iv(kS0);
            const Real dsigma_dK = (iv(kS0 + dK) - iv(kS0 - dK)) / (2.0 * dK);
            const Real d1 = 0.5 * sigma * std::sqrt(kT);
            const Real delta_bs = norm_cdf(d1);
            const Real vega = kS0 * std::sqrt(kT) * std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * M_PI);
            const Real predicted = vega * dsigma_dK / (1.0 - alpha);
            const Real measured = r.greeks.delta.value() - delta_bs;
            EXPECT_NEAR(measured, predicted, 0.1 * std::abs(predicted)) << "alpha " << alpha;
        }
    }
} // namespace quantModeling
