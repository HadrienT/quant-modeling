#ifndef QM_RISK_SIMM_MARKET_RATES_HPP
#define QM_RISK_SIMM_MARKET_RATES_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/risk/simm_math.hpp"

#include <cstddef>

/**
 * @file simm_market_rates.hpp
 * @brief From sensitivities to zero rates to sensitivities to market rates
 *        (blueprint/wp/23-xva.md § #154 S2).
 *
 * SIMM's PV01 is to the market rates the curve is built from, not to its zero
 * rates (§22 of the methodology): cash rates at 2w, 1m, 3m and 6m, par swap
 * rates from one year on (ISDA Risk Data Standards, §2.8). With J the
 * derivative of those rates to the zero rates z at the 12 vertices, the zero
 * rate between two vertices moving by linear interpolation (as
 * spread_on_vertices() shares a flow), the two are linked by
 *
 *   ∂V/∂z_k = Σ_m ∂V/∂R_m J_mk,
 *
 * J lower triangular: a rate reads the curve up to its own maturity. Swaps pay
 * yearly against the overnight rate, S = (1 - P(T)) / Σ_i P(i).
 */

namespace quantModeling::simm
{
    inline constexpr std::size_t cash_rates = 4;
    inline constexpr std::size_t swap_years = 30;
    /// The discount factors read: at the four cash vertices, then at 1, 2, ...,
    /// 30 years.
    inline constexpr std::size_t market_rate_points = cash_rates + swap_years;

    /// The tenor of point j.
    QM_HOST_DEVICE inline Time market_rate_tenor(const MarginTable &table, std::size_t j)
    {
        return j < cash_rates ? table.vertex_years[j] : static_cast<Time>(j - cash_rates + 1);
    }

    /// Replaces `delta`, PV01 by vertex to zero rates, by the PV01 to market
    /// rates, on the curve whose discount factors are `discount`
    /// (market_rate_points of them).
    QM_HOST_DEVICE inline void to_market_rates(const MarginTable &table, const Real *discount, Real *delta)
    {
        constexpr std::size_t swaps = vertices - cash_rates;
        // R = (1/P - 1) / τ: dR/dz = 1/P.
        for (std::size_t k = 0; k < cash_rates; ++k)
            delta[k] *= discount[k];

        // dS_m = (T P(T) dz_T + S Σ_{i <= T} i P(i) dz_i) / Σ_{i <= T} P(i).
        const Real *P = discount + cash_rates;
        Real jacobian[swaps][swaps] = {};
        Real annuity = 0.0, moved[swaps] = {};
        std::size_t m = 0;
        for (std::size_t i = 0; i < swap_years && m < swaps; ++i)
        {
            const Time year = static_cast<Time>(i + 1);
            annuity += P[i];
            // Year i + 1 lies between vertices m - 1 and m, or on m.
            const Time upper = table.vertex_years[cash_rates + m];
            const Real on_upper = m == 0 ? 1.0
                                         : (year - table.vertex_years[cash_rates + m - 1]) /
                                               (upper - table.vertex_years[cash_rates + m - 1]);
            moved[m] += on_upper * year * P[i];
            if (m > 0)
                moved[m - 1] += (1.0 - on_upper) * year * P[i];
            if (year < upper)
                continue;
            const Real rate = (1.0 - P[i]) / annuity;
            for (std::size_t k = 0; k <= m; ++k)
                jacobian[m][k] = rate * moved[k] / annuity;
            jacobian[m][m] += year * P[i] / annuity;
            ++m;
        }
        Real *swap = delta + cash_rates;
        for (std::size_t k = swaps; k-- > 0;)
        {
            for (std::size_t n = k + 1; n < swaps; ++n)
                swap[k] -= swap[n] * jacobian[n][k];
            swap[k] /= jacobian[k][k];
        }
    }
} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_MARKET_RATES_HPP
