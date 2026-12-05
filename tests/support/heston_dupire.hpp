#ifndef TESTS_SUPPORT_HESTON_DUPIRE_HPP
#define TESTS_SUPPORT_HESTON_DUPIRE_HPP

#include "quantModeling/engines/analytic/heston_cos.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace quantModeling::test_support
{
    /**
     * Dupire's local vol of a Heston model (r = q = 0), K-major on K_grid x
     * T_grid, from its exact put prices (COS): sigma^2 = 2 dP/dT /
     * (P_xx - P_x), x = ln K / s0, central differences. By Gyongy, an SLV
     * on the same Heston calibrated to it has leverage 1 (#432 lot 5).
     *
     * Puts at every point: COS prices them directly (calls are its parity),
     * and with r = q = 0 a call has the same dT and P_xx - P_x; switching to
     * calls above the spot puts a kink (C - P = F - K) inside the stencils
     * that straddle it (measured: a local vol of 1.05 for 0.28 there, a
     * leverage of 3.75). A cell whose density is too small to divide by
     * takes its column's nearest valid cell along K.
     */
    inline std::vector<Real> heston_local_vol(const HestonParams &h, Real s0, const std::vector<Real> &K_grid,
                                              const std::vector<Real> &T_grid)
    {
        HestonCOSSettings cos;
        cos.n_terms = 1024;
        cos.truncation_L = 12.0;
        const Real hx = 0.01;
        const auto puts = [&](Real T, const std::vector<Real> &K)
        { return heston_cos_prices(s0, K, T, 1.0, h, false, cos); };
        const std::size_t nK = K_grid.size(), nT = T_grid.size();
        std::vector<Real> sig(nK * nT, 0.0);
        std::vector<Real> Km(nK), Kp(nK);
        for (std::size_t i = 0; i < nK; ++i)
        {
            Km[i] = K_grid[i] * std::exp(-hx);
            Kp[i] = K_grid[i] * std::exp(hx);
        }
        for (std::size_t j = 0; j < nT; ++j)
        {
            const Real T = T_grid[j], hT = std::min(0.005, 0.25 * T);
            const auto P = puts(T, K_grid), Pm = puts(T, Km), Pp = puts(T, Kp);
            const auto Ta = puts(T + hT, K_grid), Tb = puts(T - hT, K_grid);
            std::vector<bool> ok(nK);
            for (std::size_t i = 0; i < nK; ++i)
            {
                const Real dT = (Ta[i] - Tb[i]) / (2.0 * hT);
                const Real Px = (Pp[i] - Pm[i]) / (2.0 * hx), Pxx = (Pp[i] - 2.0 * P[i] + Pm[i]) / (hx * hx);
                const Real den = Pxx - Px, s2 = den > 1e-4 ? 2.0 * dT / den : -1.0;
                ok[i] = s2 > 1e-4 && s2 < 4.0;
                if (ok[i])
                    sig[i * nT + j] = std::sqrt(s2);
            }
            for (std::size_t i = 0; i < nK; ++i)
                if (!ok[i])
                {
                    std::size_t best = nK, dist = nK;
                    for (std::size_t k = 0; k < nK; ++k)
                        if (ok[k] && (k > i ? k - i : i - k) < dist)
                        {
                            best = k;
                            dist = k > i ? k - i : i - k;
                        }
                    sig[i * nT + j] = best < nK ? sig[best * nT + j] : std::sqrt(h.theta);
                }
        }
        return sig;
    }

} // namespace quantModeling::test_support

#endif
