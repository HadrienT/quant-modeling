#include "quantModeling/engines/analytic/bond_yield.hpp"

#include <cmath>
#include <limits>
#include <string>

namespace quantModeling
{

    namespace
    {
        void check_one_yield(const std::vector<BondFlow> &flows, Real price)
        {
            if (!std::isfinite(price) || price == 0.0)
                throw InvalidInput("Bond yield: the price is " + std::to_string(price) +
                                   ", so the bond has no yield, duration or convexity");
            int changes = 0;
            bool positive = price < 0.0; // the sign of -price
            for (const BondFlow &flow : flows)
                if (flow.amount != 0.0 && (flow.amount > 0.0) != positive)
                {
                    positive = !positive;
                    ++changes;
                }
            if (changes != 1)
                throw InvalidInput("Bond yield: the price and the flows change sign " + std::to_string(changes) +
                                   " times, not once, so no yield or several give this price back (is the coupon "
                                   "rate very negative?); the durations, the convexity and the DV01 are to that yield");
        }
    } // namespace

    Real continuous_yield(const std::vector<BondFlow> &flows, Real price)
    {
        check_one_yield(flows, price);

        // Newton on ln(value / price), convex and nearly linear in z when the
        // flows are positive. The bracket (low, high) holds the root; a step
        // that leaves it, or does not halve the gap, is replaced by half the
        // bracket, or by a longer and longer stride while one end is open. So
        // the loop ends: at the tolerance, or on a bracket of two neighbouring
        // doubles.
        constexpr Real tolerance = 1e-12;
        Real low = -std::numeric_limits<Real>::infinity();
        Real high = std::numeric_limits<Real>::infinity();
        Real stride = 1.0 / flows.back().t;
        Real last_gap = std::numeric_limits<Real>::infinity();
        Real z = 0.0;
        for (;;)
        {
            Real value = 0.0;
            Real moment = 0.0;
            for (const BondFlow &flow : flows)
            {
                const Real pv = flow.amount * std::exp(-z * flow.t);
                value += pv;
                moment += flow.t * pv;
            }
            const Real gap = std::log(value / price); // NaN when the value has the other sign: z too high
            const Real newton = z + gap * value / moment;
            if (std::abs(gap) <= tolerance)
                return newton; // quadratic: what is left of the gap is rounding
            (gap > 0.0 ? low : high) = z;

            Real next = newton;
            if (!(next > low && next < high) || !(std::abs(gap) < 0.5 * last_gap))
            {
                if (std::isfinite(low) && std::isfinite(high))
                    next = low + 0.5 * (high - low);
                else
                {
                    next = std::isfinite(low) ? z + stride : z - stride;
                    stride *= 2.0;
                }
                if (!(next > low && next < high))
                    throw InvalidInput("Bond yield: the flows cancel too much for a yield to give the price back "
                                       "to 1e-12");
            }
            last_gap = std::abs(gap);
            z = next;
        }
    }

    BondAnalytics bond_analytics_at_own_yield(const std::vector<BondFlow> &flows, Real price, int frequency,
                                              Real notional)
    {
        if (frequency < 1)
            throw InvalidInput("Bond yield: the compounding frequency must be >= 1");

        const Real z = continuous_yield(flows, price);
        const Real f = static_cast<Real>(frequency);
        const Real growth = std::exp(z / f); // 1 + y / f
        Real value = 0.0;
        Real first = 0.0;
        Real second = 0.0;
        for (const BondFlow &flow : flows)
        {
            const Real pv = flow.amount * std::exp(-z * flow.t);
            value += pv;
            first += flow.t * pv;
            second += flow.t * (flow.t + 1.0 / f) * pv;
        }

        BondAnalytics out;
        out.macaulay_duration = first / value;
        out.modified_duration = *out.macaulay_duration / growth;
        out.convexity = second / (value * growth * growth);
        out.dv01 = *out.modified_duration * price * notional * 0.0001;
        return out;
    }

} // namespace quantModeling
