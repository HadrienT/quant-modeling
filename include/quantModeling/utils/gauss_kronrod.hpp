#pragma once
/**
 * @file gauss_kronrod.hpp
 * @brief Globally adaptive Gauss-Kronrod quadrature of bounded work (#819).
 *
 * The scheme of QUADPACK's dqage (Piessens et al. 1983): the panel of the
 * largest |Kronrod - Gauss| is cut in two until the estimates add up to the
 * tolerance, or until kMaxPanels panels are in place. ADONET in Genz's TVPACK
 * does the same with a 23-point Kronrod rule, 100 panels at most, and stops on
 * 4 times the root of the sum of the squared estimates. A recursion that
 * holds every panel to its share of the tolerance has no such bound: where the
 * integrand's own rounding is above that share, no panel passes and their
 * number doubles at each level.
 *
 * |Kronrod - Gauss| sees what the 15 nodes see. A part of f that falls
 * between two nodes, or between the last node and the end of its panel, leaves
 * both rules at the same wrong value and the estimate at zero. The caller, who
 * knows f, gives the panels to start from, none much wider than f's scale of
 * variation there.
 */
#include "quantModeling/core/types.hpp"

#include <array>
#include <cmath>
#include <span>

namespace quantModeling
{
    struct QuadratureSum
    {
        Real value = 0.0;
        /// Sum of the panels' |Kronrod - Gauss|: far above the value's error
        /// where f is smooth, of its order at a kink or a step.
        Real error_estimate = 0.0;
        long evaluations = 0;
    };

    /// Most panels of one quadrature, TVPACK's cap: at most 15 x (2 x 100 - 1)
    /// = 2,985 evaluations of the integrand.
    inline constexpr int kMaxPanels = 100;

    /// Gauss-Kronrod (7, 15) of f from the first to the last of `edges`, the
    /// increasing ends of the panels to start from. It returns once the error
    /// estimate is <= tol. With kMaxPanels in place it returns what it has if
    /// the estimate is <= worst_error, and throws a PricingError otherwise.
    template <class F>
    QuadratureSum gauss_kronrod_adaptive(const F &f, std::span<const Real> edges, Real tol, Real worst_error)
    {
        if (edges.size() < 2 || edges.size() > kMaxPanels + 1)
            throw InvalidInput("gauss_kronrod_adaptive: 1 to kMaxPanels panels to start from");
        static constexpr Real xk[8] = {0.991455371120812639206854697526329, 0.949107912342758524526189684047851,
                                       0.864864423359769072789712788640926, 0.741531185599394439863864773280788,
                                       0.586087235467691130294144845693013, 0.405845151377397166906606412076961,
                                       0.207784955007898467600689403773245, 0.0};
        static constexpr Real wk[8] = {0.022935322010529224963732008058970, 0.063092092629978553290700663189204,
                                       0.104790010322250183839876322541518, 0.140653259715525918745189590510238,
                                       0.169004726639267902826583426598550, 0.190350578064785409913256402421014,
                                       0.204432940075298892414161999234649, 0.209482141084727828012999174891714};
        static constexpr Real wg[4] = {0.129484966168869693270611432679082, 0.279705391489276667901467771423780,
                                       0.381830050505118944950369775488975, 0.417959183673469387755102040816327};
        struct Panel
        {
            Real a, b, value, error;
        };
        QuadratureSum out;
        const auto rule = [&](Real lo, Real hi)
        {
            const Real c = 0.5 * (lo + hi), h = 0.5 * (hi - lo);
            Real k = 0.0, g = 0.0;
            for (int i = 0; i < 7; ++i)
            {
                const Real s = f(c - h * xk[i]) + f(c + h * xk[i]);
                k += wk[i] * s;
                if (i % 2 == 1)
                    g += wg[i / 2] * s;
            }
            const Real f0 = f(c);
            k = h * (k + wk[7] * f0);
            g = h * (g + wg[3] * f0);
            out.evaluations += 15;
            return Panel{lo, hi, k, std::abs(k - g)};
        };
        std::array<Panel, kMaxPanels> panels;
        const int start = static_cast<int>(edges.size()) - 1;
        for (int i = 0; i < start; ++i)
            panels[i] = rule(edges[i], edges[i + 1]);
        for (int n = start;; ++n)
        {
            out.value = out.error_estimate = 0.0;
            int worst = 0;
            for (int i = 0; i < n; ++i)
            {
                out.value += panels[i].value;
                out.error_estimate += panels[i].error;
                if (panels[i].error > panels[worst].error)
                    worst = i;
            }
            if (out.error_estimate <= tol)
                return out;
            if (n == kMaxPanels)
            {
                if (!(out.error_estimate <= worst_error)) // a NaN too
                    throw PricingError("gauss_kronrod_adaptive: the quadrature did not converge");
                return out;
            }
            const Real lo = panels[worst].a, hi = panels[worst].b, mid = 0.5 * (lo + hi);
            panels[worst] = rule(lo, mid);
            panels[n] = rule(mid, hi);
        }
    }
} // namespace quantModeling
