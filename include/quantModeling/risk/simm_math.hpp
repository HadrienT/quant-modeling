#ifndef QM_RISK_SIMM_MATH_HPP
#define QM_RISK_SIMM_MATH_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/risk/simm.hpp"

#include <cmath>
#include <cstddef>

/**
 * @file simm_math.hpp
 * @brief The formulas of risk/simm.hpp, written once for the host and the
 *        device (blueprint/wp/23-xva.md §20, lots S7 and G5): a kernel
 *        computes the SIMM of every path at every date with the functions
 *        simm.cpp calls. The parameters come in a MarginTable, a plain
 *        struct a kernel takes by value: the parameter sets of
 *        simm_parameters.hpp are the host's.
 */

namespace quantModeling::simm
{
    /// SF(t) of scaling_function().
    QM_HOST_DEVICE inline Real curvature_scale(Time expiry_years)
    {
        if (!(expiry_years > 0.0))
            return 0.5;
        const Real ratio = 14.0 / (365.0 * expiry_years);
        return 0.5 * (ratio < 1.0 ? ratio : 1.0);
    }

    /// Adds `amount` at `years` to the two vertices around it, by linear
    /// interpolation; all on the first or the last vertex beyond them.
    QM_HOST_DEVICE inline void spread_on_vertices(const MarginTable &table, Real *on, Time years, Real amount)
    {
        constexpr int last = static_cast<int>(vertices) - 1;
        if (!(years > table.vertex_years[0]))
        {
            on[0] += 1.0 * amount;
            return;
        }
        if (!(years < table.vertex_years[last]))
        {
            on[last] += 1.0 * amount;
            return;
        }
        int upper = 1;
        while (!(years < table.vertex_years[upper]))
            ++upper;
        const Time a = table.vertex_years[upper - 1], b = table.vertex_years[upper];
        const Real lower_weight = (b - years) / (b - a);
        on[upper - 1] += lower_weight * amount;
        on[upper] += (1.0 - lower_weight) * amount;
    }

    /// Sensitivities::add_delta().
    QM_HOST_DEVICE inline void add_delta(const MarginTable &table, Sensitivities &s, Time years, Real pv01)
    {
        spread_on_vertices(table, &s.delta[0], years, pv01);
    }

    /// Sensitivities::add_vega(): the vega first goes to the standard expiries
    /// (ISDA Risk Data Standards, section 2.8), then each part takes SF at
    /// **its** expiry (SIMM, 11(a)), as a receiver does who reads those rows.
    /// SF at the option's own expiry would give less between two vertices, SF
    /// being convex (#825).
    QM_HOST_DEVICE inline void add_vega(const MarginTable &table, Sensitivities &s, Time expiry_years,
                                        Real vega_times_vol)
    {
        Real split[vertices] = {};
        spread_on_vertices(table, split, expiry_years, vega_times_vol);
        for (std::size_t k = 0; k < vertices; ++k)
        {
            s.vega[k] += split[k];
            s.curvature[k] += table.vertex_scale[k] * split[k];
        }
    }

    /// A zero-coupon bond worth `amount` at tenor τ loses τ × amount × 1 bp
    /// when its zero rate rises by a basis point.
    QM_HOST_DEVICE inline void add_bond(const MarginTable &table, Sensitivities &s, Time years, Real amount)
    {
        add_delta(table, s, years, -years * amount * 1e-4);
    }

    /// sqrt(Σ_k Σ_l c_kl v_k v_l), c the correlation or its square.
    QM_HOST_DEVICE inline Real aggregate(const MarginTable &table, const Real *v, bool squared_correlation)
    {
        using std::sqrt;
        Real total = 0.0;
        for (std::size_t k = 0; k < vertices; ++k)
            for (std::size_t l = 0; l < vertices; ++l)
            {
                const Real c = table.correlation[k][l];
                total += (squared_correlation && k != l ? c * c : c) * v[k] * v[l];
            }
        // The matrix is positive definite; rounding can leave -1e-20.
        return sqrt(total < 0.0 ? 0.0 : total);
    }

    /// max(1, sqrt(|Σ v| / threshold)): §7 and §10's concentration factors.
    QM_HOST_DEVICE inline Real concentration(const Real *v, Real threshold)
    {
        using std::fabs;
        using std::sqrt;
        Real sum = 0.0;
        for (std::size_t k = 0; k < vertices; ++k)
            sum += v[k];
        const Real c = sqrt(fabs(sum) / threshold);
        return 1.0 < c ? c : 1.0;
    }

    /// The curvature margin (§11) of exposures that sum to `total`, their
    /// absolute values to `absolute` > 0, K = `aggregated`.
    QM_HOST_DEVICE inline Real curvature_margin(const MarginTable &table, Real total, Real absolute,
                                                Real aggregated)
    {
        const Real ratio = total / absolute;
        const Real theta = ratio < 0.0 ? ratio : 0.0;
        const Real lambda = table.lambda_scale * (1.0 + theta) - theta;
        const Real sum = total + lambda * aggregated;
        return (sum < 0.0 ? 0.0 : sum) / table.squared_volatility_ratio;
    }

    /// two_sided_interest_rate_margin() without its check: a sensitivity that
    /// is not finite gives a margin that is not. Negating every sensitivity
    /// leaves delta, vega and the curvature's K as they are and changes the
    /// sign of Σ CVR: the second side costs one more evaluation of §11's λ.
    QM_HOST_DEVICE inline TwoSidedMargin two_sided_margin_of(const MarginTable &table, const Sensitivities &s)
    {
        using std::fabs;
        TwoSidedMargin both;
        Margin &margin = both.received;
        Real weighted[vertices];

        // Delta (§7): one currency, one sub-curve, so the margin is K.
        const Real cr = concentration(&s.delta[0], table.delta_concentration_threshold);
        for (std::size_t k = 0; k < vertices; ++k)
            weighted[k] = table.risk_weight[k] * s.delta[k] * cr;
        margin.delta = aggregate(table, weighted, false);

        // Vega (§10): the inner adjustment factors are 1 for interest rates.
        const Real vcr = concentration(&s.vega[0], table.vega_concentration_threshold);
        for (std::size_t k = 0; k < vertices; ++k)
            weighted[k] = table.vega_risk_weight * s.vega[k] * vcr;
        margin.vega = aggregate(table, weighted, false);

        // Curvature (§11): squared correlations, then the scale factor
        // HVR^-2 of the interest rate class.
        Real total = 0.0, absolute = 0.0;
        for (std::size_t k = 0; k < vertices; ++k)
        {
            total += s.curvature[k];
            absolute += fabs(s.curvature[k]);
        }
        both.posted = margin;
        if (absolute > 0.0)
        {
            const Real aggregated = aggregate(table, &s.curvature[0], true);
            margin.curvature = curvature_margin(table, total, absolute, aggregated);
            both.posted.curvature = curvature_margin(table, -total, absolute, aggregated);
        }
        else if (!(absolute == 0.0))
            margin.curvature = both.posted.curvature = absolute; // not a number: said, not hidden
        return both;
    }

    /// The margin received alone.
    QM_HOST_DEVICE inline Margin margin_of(const MarginTable &table, const Sensitivities &s)
    {
        return two_sided_margin_of(table, s).received;
    }
} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_MATH_HPP
