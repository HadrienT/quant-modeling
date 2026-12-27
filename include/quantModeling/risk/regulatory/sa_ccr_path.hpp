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
    QM_HOST_DEVICE inline Real rate_effective_notional(Real d0, Real d1, Real d2)
    {
        using std::sqrt;
        const Real squared = d0 * d0 + d1 * d1 + d2 * d2 + 1.4 * d0 * d1 + 1.4 * d1 * d2 + 0.6 * d0 * d2;
        return sqrt(squared > 0.0 ? squared : 0.0);
    }

    /// CRE52.23, for an add-on > 0.
    QM_HOST_DEVICE inline Real multiplier_of(Real value_minus_collateral, Real add_on)
    {
        using std::exp;
        const Real exponent = value_minus_collateral / (2.0 * (1.0 - multiplier_floor) * add_on);
        const Real m = multiplier_floor + (1.0 - multiplier_floor) * exp(exponent);
        return m < 1.0 ? m : 1.0;
    }

    /// alpha (RC + PFE), the PFE zero with a zero add-on.
    QM_HOST_DEVICE inline Real ead_of(Real replacement_cost, Real value_minus_collateral, Real add_on)
    {
        const Real pfe = add_on > 0.0 ? multiplier_of(value_minus_collateral, add_on) * add_on : 0.0;
        return alpha * (replacement_cost + pfe);
    }

    /// The EAD without a margin agreement.
    QM_HOST_DEVICE inline Real unmargined_ead(Real value_minus_collateral, Real add_on)
    {
        return ead_of(value_minus_collateral > 0.0 ? value_minus_collateral : 0.0, value_minus_collateral, add_on);
    }

    /// The EAD under a margin agreement, `largest_uncalled` = TH + MTA - NICA
    /// (CRE52.18), capped at the unmargined one (CRE52.2).
    QM_HOST_DEVICE inline Real margined_ead(Real value_minus_collateral, Real add_on_unmargined,
                                            Real largest_uncalled, Real add_on_margined)
    {
        Real rc = value_minus_collateral > largest_uncalled ? value_minus_collateral : largest_uncalled;
        rc = rc > 0.0 ? rc : 0.0;
        const Real margined = ead_of(rc, value_minus_collateral, add_on_margined);
        const Real unmargined = unmargined_ead(value_minus_collateral, add_on_unmargined);
        return unmargined < margined ? unmargined : margined;
    }

} // namespace quantModeling::sa_ccr

#endif // QM_RISK_REGULATORY_SA_CCR_PATH_HPP
