#ifndef QM_ENGINES_XVA_FORWARD_RATE_TODAY_HPP
#define QM_ENGINES_XVA_FORWARD_RATE_TODAY_HPP

#include "quantModeling/market/discount_curve.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace quantModeling
{

    /// f(0, t), today's instantaneous forward rate: the slope of -ln P(0, ·).
    /// What a short rate simulated under the historical measure is brought
    /// back to the model's state with, x = r - f(0, ·).
    inline Real forward_rate_today(const DiscountCurve &curve, Time t)
    {
        constexpr Time h = 1e-4;
        const Time lo = std::max(t - h, 0.0), hi = t + h;
        const Real f = std::log(curve.discount(lo) / curve.discount(hi)) / (hi - lo);
        // A curve whose discount factor jumps (held flat before its first
        // pillar, for instance) has no forward rate there: the short rate
        // would start from thousands of percent.
        if (!std::isfinite(f) || std::abs(f) > 1.0)
            throw InvalidInput("exposure engine: the discount curve has no finite forward rate at t=" +
                               std::to_string(t) +
                               " (a jump in the discount factor); build it with a flat-forward extrapolation");
        return f;
    }

} // namespace quantModeling

#endif // QM_ENGINES_XVA_FORWARD_RATE_TODAY_HPP
