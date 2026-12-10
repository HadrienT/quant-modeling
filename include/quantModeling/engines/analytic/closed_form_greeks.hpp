#ifndef ENGINES_ANALYTIC_CLOSED_FORM_GREEKS_HPP
#define ENGINES_ANALYTIC_CLOSED_FORM_GREEKS_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/jet.hpp"

/**
 * @file closed_form_greeks.hpp
 * @brief The greeks of an analytic engine, by automatic differentiation of
 *        its closed form (issue #550).
 *
 * An analytic engine writes its price once, templated on the number type,
 * and evaluates it on the five Number inputs seed() returns. The Jet that
 * comes out holds the price and its exact derivatives; fill() writes them
 * into the PricingResult with the library's conventions:
 *
 *   delta = dV/dS, gamma = d2V/dS2, vega = dV/dsigma,
 *   rho   = dV/dr  (r moves both the drift and the discount factor),
 *   theta = -dV/dT, per year.
 *
 * No derivative is written by hand, so a new closed form gets its greeks
 * with nothing more to derive or to get wrong (three of the seven wrong
 * numbers of WP 34's first batch were hand-written greeks: #491, #492, #523).
 * The fifth input is the closed form's second rate: the dividend yield, the
 * foreign rate, the convenience yield. Its derivative is computed and not
 * published, as PricingResult has no slot for it.
 *
 * The discount factor is exp(-r T) inside the closed form: every model the
 * registry pairs with these engines discounts on a flat curve built from r,
 * whose discount(T) is that same expression.
 */

namespace quantModeling
{
    namespace closed_form
    {
        enum Input : int
        {
            Spot = 0,
            Vol = 1,
            Rate = 2,
            Yield = 3,
            Maturity = 4,
            InputCount = 5,
        };

        using Number = Jet<InputCount>;

        struct Inputs
        {
            Number S, sigma, r, q, T;
        };

        /// The five inputs, each its own direction of differentiation.
        inline Inputs seed(Real S, Real sigma, Real r, Real q, Real T)
        {
            return {Number::variable(S, Spot), Number::variable(sigma, Vol), Number::variable(r, Rate),
                    Number::variable(q, Yield), Number::variable(T, Maturity)};
        }

        /// The price and the greeks of one unit, times the notional.
        inline void fill(PricingResult &out, const Number &v, Real notional)
        {
            out.npv = notional * v.value();
            out.greeks.delta = notional * v.gradient(Spot);
            out.greeks.gamma = notional * v.hessian(Spot, Spot);
            out.greeks.vega = notional * v.gradient(Vol);
            out.greeks.rho = notional * v.gradient(Rate);
            out.greeks.theta = -notional * v.gradient(Maturity);
        }
    } // namespace closed_form
} // namespace quantModeling

#endif // ENGINES_ANALYTIC_CLOSED_FORM_GREEKS_HPP
