#ifndef ENGINE_ANALYTIC_BARRIER_HPP
#define ENGINE_ANALYTIC_BARRIER_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/equity/barrier.hpp"

namespace quantModeling
{
    /// A single-barrier option on a vanilla payoff under Black-Scholes, as
    /// the closed forms below take it. The rebate is paid at maturity: for a
    /// knock-out when the barrier was touched, for a knock-in when it was
    /// not (BarrierOption's convention).
    struct BarrierClosedFormTerms
    {
        BarrierType type = BarrierType::DownAndOut;
        bool is_call = true;
        Real spot = 100.0, strike = 100.0, barrier = 90.0, rebate = 0.0;
        Time maturity = 1.0;
        Real rate = 0.0, dividend = 0.0, vol = 0.2;
    };

    /**
     * @brief Continuous monitoring: Reiner & Rubinstein (1991), in Haug's
     *        layout (The Complete Guide to Option Pricing Formulas, 2nd ed.,
     *        §4.17.1, terms A to E). Haug's F pays a knock-out's rebate when
     *        the barrier is hit; here it is paid at maturity, R e^{-rT} - E,
     *        E being the probability-weighted rebate of the knock-in.
     *        A barrier already breached gives the vanilla (in) or the
     *        discounted rebate (out).
     */
    Real reiner_rubinstein_barrier(const BarrierClosedFormTerms &terms);

    /**
     * @brief Discrete monitoring on m equally spaced dates (the last at
     *        maturity), by Broadie, Glasserman & Kou (1997)'s continuity
     *        correction: the continuous formula with the barrier moved away
     *        from the spot by e^{+-beta sigma sqrt(T/m)},
     *        beta = -zeta(1/2)/sqrt(2 pi) ~ 0.5826. Its error is o(1/sqrt(m)),
     *        but large with the barrier near the spot: -9.8 % at 1 %, -16 % at
     *        0.1 % on five dates (Fusai, Abrahams & Sgarra 2006). An
     *        approximation; the registry prices discrete monitoring with the
     *        exact discrete_barrier_quadrature (discrete_barrier.hpp, #490).
     */
    Real broadie_glasserman_kou_barrier(const BarrierClosedFormTerms &terms, int monitoring_dates);

    /**
     * @brief The price of one unit and its greeks, by automatic
     *        differentiation of the closed form (closed_form_greeks.hpp,
     *        #550): Reiner-Rubinstein when monitoring_dates is 0,
     *        Broadie-Glasserman-Kou on that many dates otherwise (its
     *        shifted barrier moves with sigma and T, and the greeks see it).
     */
    PricingResult barrier_closed_form(const BarrierClosedFormTerms &terms, int monitoring_dates);

} // namespace quantModeling

#endif
