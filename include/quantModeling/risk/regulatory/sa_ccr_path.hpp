#ifndef QM_RISK_REGULATORY_SA_CCR_PATH_HPP
#define QM_RISK_REGULATORY_SA_CCR_PATH_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"

#include <cmath>

/**
 * @file sa_ccr_path.hpp
 * @brief The formulas of SA-CCR (risk/regulatory/sa_ccr.hpp, CRE52) that a
 *        path of the capital projection evaluates, written once for the host
 *        and for the device (#281 step 6, blueprint/wp/23-xva.md §20).
 *
 * No validation here: a kernel cannot throw. The functions of sa_ccr.hpp
 * check their inputs, then call these.
 */

namespace quantModeling::sa_ccr
{

    /// alpha of CRE52.1.
    inline constexpr Real alpha = 1.4;
    /// Floor of the PFE multiplier (CRE52.23).
    inline constexpr Real multiplier_floor = 0.05;

    /// |delta| with its call / put sign, for a bought option (CRE52.40):
    /// +Φ(d) for a call, -Φ(-d) for a put, `price` and `strike` with the
    /// shift λ already added, both > 0.
    QM_HOST_DEVICE inline Real bought_option_delta(bool call, Real price, Real strike, Real sigma, Time exercise)
    {
        using std::erfc;
        using std::log;
        using std::sqrt;
        const Real d = (log(price / strike) + 0.5 * sigma * sigma * exercise) / (sigma * sqrt(exercise));
        // Φ(x) = erfc(-x / √2) / 2, as utils/stats.hpp writes it.
        return call ? 0.5 * erfc(-d / 1.4142135623730951) : -(0.5 * erfc(d / 1.4142135623730951));
    }

    /// The effective notional of an interest rate hedging set from its three
    /// maturity buckets, partial offset between them (CRE52.57 step 5).
    ///
    /// From here on `T` is a double, or the differentiable number of the
    /// adjoint runs (src/engines/xva/path_adjustments.hpp).
    template <class T>
    QM_HOST_DEVICE inline T rate_effective_notional(const T &d0, const T &d1, const T &d2)
    {
        using std::sqrt;
        const T squared = d0 * d0 + d1 * d1 + d2 * d2 + 1.4 * d0 * d1 + 1.4 * d1 * d2 + 0.6 * d0 * d2;
        if (squared > 0.0)
            return T(sqrt(squared));
        return T(0.0);
    }

    /// CRE52.23, for an add-on > 0.
    template <class T>
    QM_HOST_DEVICE inline T multiplier_of(const T &value_minus_collateral, const T &add_on)
    {
        using std::exp;
        // Not below zero: one, without the exponential, which overflows on a
        // small add-on and would leave an infinite slope on a tape.
        if (!(value_minus_collateral < 0.0))
            return T(1.0);
        // The exponential below exp(-50) does not move the floor by a bit.
        // Decided before the division: the add-on of an option about to
        // expire out of the money underflows, and the slope is then 0 x inf.
        if (value_minus_collateral < -50.0 * 2.0 * (1.0 - multiplier_floor) * add_on)
            return T(multiplier_floor);
        const T exponent = value_minus_collateral / (2.0 * (1.0 - multiplier_floor) * add_on);
        const T m = multiplier_floor + (1.0 - multiplier_floor) * exp(exponent);
        if (m < 1.0)
            return m;
        return T(1.0);
    }

    /// alpha (RC + PFE), the PFE zero with a zero add-on.
    template <class T>
    QM_HOST_DEVICE inline T ead_of(const T &replacement_cost, const T &value_minus_collateral, const T &add_on)
    {
        if (add_on > 0.0)
            return T(alpha * (replacement_cost + multiplier_of(value_minus_collateral, add_on) * add_on));
        return T(alpha * replacement_cost);
    }

    /// The EAD without a margin agreement.
    template <class T>
    QM_HOST_DEVICE inline T unmargined_ead(const T &value_minus_collateral, const T &add_on)
    {
        if (value_minus_collateral > 0.0)
            return ead_of(value_minus_collateral, value_minus_collateral, add_on);
        return ead_of(T(0.0), value_minus_collateral, add_on);
    }

    /// The EAD under a margin agreement, `largest_uncalled` = TH + MTA - NICA
    /// (CRE52.18), capped at the unmargined one (CRE52.2).
    template <class T>
    QM_HOST_DEVICE inline T margined_ead(const T &value_minus_collateral, const T &add_on_unmargined,
                                         const T &largest_uncalled, const T &add_on_margined)
    {
        T rc = largest_uncalled;
        if (value_minus_collateral > largest_uncalled)
            rc = value_minus_collateral;
        if (!(rc > 0.0))
            rc = T(0.0);
        const T margined = ead_of(rc, value_minus_collateral, add_on_margined);
        const T unmargined = unmargined_ead(value_minus_collateral, add_on_unmargined);
        if (unmargined < margined)
            return unmargined;
        return margined;
    }

} // namespace quantModeling::sa_ccr

#endif // QM_RISK_REGULATORY_SA_CCR_PATH_HPP
