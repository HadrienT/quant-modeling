#ifndef ENGINE_ANALYTIC_DISCRETE_BARRIER_HPP
#define ENGINE_ANALYTIC_DISCRETE_BARRIER_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/engines/analytic/barrier.hpp"

namespace quantModeling
{
    /**
     * @brief A single barrier monitored on m equally spaced dates
     *        t_k = k T / m (the last at maturity) under Black-Scholes,
     *        without approximation (issue #490).
     *
     * Between two dates the log-spot moves by a Gaussian, so the value
     * just after a date is the discounted integral of the value on the
     * next date against that Gaussian, over the region the barrier left
     * alive. The engine runs that recursion backwards:
     *
     * - the last interval in closed form (a vanilla payoff cut at the
     *   barrier, against one Gaussian);
     * - each earlier one by Nystrom's method: the integral is a sum over
     *   Gauss-Legendre panels that start on the barrier, the nodes are the
     *   points where the value is kept. The value is analytic on the alive
     *   side, so the rule converges spectrally; the error is at the level
     *   of rounding (1e-10 or better against Fusai, Abrahams & Sgarra 2006);
     * - the first interval from the spot alone, whose derivatives in the
     *   spot give delta and gamma exactly. Vega, rho and theta are five-point
     *   differences on the same nodes.
     *
     * Knock-ins by in + out = vanilla + rebate e^{-rT}. A spot already on
     * the wrong side of the barrier gives the discounted rebate (out) or the
     * vanilla (in), as the continuous formula does. One date is a closed
     * form, differentiated by automatic differentiation.
     *
     * Its cost grows as m^{3/2}: 1.5 ms at m = 52 (18 ms with the greeks),
     * 86 ms at m = 1000 (1.1 s), 0.24 s at m = 2000 (3.2 s). Beyond
     * kMaxDates the engine refuses; continuous monitoring or the PDE engine
     * are the routes there.
     *
     * Broadie, Glasserman & Kou's shifted barrier (broadie_glasserman_kou_barrier)
     * stays an approximation: 16 % off with the barrier 0.1 % from the spot.
     */
    PricingResult discrete_barrier_quadrature(const BarrierClosedFormTerms &terms, int monitoring_dates,
                                              bool compute_greeks = true);

    namespace discrete_barrier
    {
        constexpr int kMaxDates = 2000;
    }

} // namespace quantModeling

#endif
