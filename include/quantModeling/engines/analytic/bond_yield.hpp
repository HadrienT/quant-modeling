#ifndef ENGINE_ANALYTIC_BOND_YIELD_HPP
#define ENGINE_ANALYTIC_BOND_YIELD_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"

#include <vector>

namespace quantModeling
{

    /// A payment of a bond, per unit of its notional.
    struct BondFlow
    {
        Time t;
        Real amount;
    };

    /**
     * @brief A bond's own yield, continuously compounded: the one rate z that
     *        gives its price back, Σ amount · e^{-z t} = price (Hull 11e,
     *        section 4.6 "Bond Yield", and equation 4.7).
     *
     * Any real z is a yield: compounded f times a year it is
     * y = f (e^{z / f} - 1), above -f.
     *
     * z exists and is unique when -price followed by the flows in time order
     * changes sign once: with tau between the last term of one sign and the
     * first of the other, (Σ amount · e^{-z t} - price) · e^{z tau} is monotone
     * in z and takes every value. A coupon of zero or more is always in that
     * case. A negative coupon is while the price keeps the sign of the last
     * payment; past that, two yields or none give the price back.
     *
     * The yield returned gives the price back to better than 1e-12 relative.
     *
     * @throws InvalidInput when the price is zero or not finite, when the
     *         yield is not unique, or when the flows cancel so much that no
     *         rate gives the price back to 1e-12.
     */
    Real continuous_yield(const std::vector<BondFlow> &flows, Real price);

    /**
     * @brief The four numbers of BondAnalytics at the bond's own yield y,
     *        compounded `frequency` times a year.
     *
     * With z the continuous yield and 1 + y / f = e^{z / f}:
     *   Macaulay duration  D  = Σ t · amount · e^{-z t} / price
     *   modified duration  D* = D / (1 + y / f) = -(dP / dy) / P
     *   convexity          Σ t (t + 1 / f) · amount · e^{-z t} / (price · (1 + y / f)²)
     *                         = (d²P / dy²) / P
     *   DV01               D* · price · notional · 1e-4
     * (Hull 11e, section 4.10, equations 4.8 and 4.13, and section 4.11; the
     * convexity there is to z, here to y.) Every flow is discounted at the
     * yield, not at a zero rate of its own (section 4.10 says so of the
     * duration), whatever curve or model gave the price.
     *
     * @param price per unit of notional, like the flows.
     * @throws InvalidInput as continuous_yield, and for a frequency below 1.
     */
    BondAnalytics bond_analytics_at_own_yield(const std::vector<BondFlow> &flows, Real price, int frequency,
                                              Real notional);

} // namespace quantModeling

#endif
