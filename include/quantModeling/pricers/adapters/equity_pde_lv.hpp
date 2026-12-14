#ifndef PRICERS_ADAPTERS_EQUITY_PDE_LV_HPP
#define PRICERS_ADAPTERS_EQUITY_PDE_LV_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/pricers/inputs.hpp"

namespace quantModeling
{
    /**
     * @brief Prices a PdeLocalVolInput with the 1D PDE (blueprint/wp/33-pde.md
     *        P1): what the Pricing page runs by default for vanillas,
     *        digitals, Americans and barriers under local vol (decision D6).
     *
     * Delta, gamma and theta come off the grid; vega and rho by central
     * bumps when compute_greeks; discretisation_bias from the half and
     * quarter grids (pde::price_local_vol_pde).
     */
    PricingResult price_pde_local_vol(const PdeLocalVolInput &in);

    /**
     * @brief The same products under Heston or SLV with the 2D PDE
     *        (pde::solve_pde_2d, modified Craig-Sneyd): delta and gamma off
     *        the grid, dV/dv0 in the diagnostics; discretisation_bias from a
     *        solve on half the cells and steps, (half - fine) / 3 (second
     *        order, measured in P3). With product.compute_greeks and
     *        product.risk_report, the adjoint of the fine solve (#614) in
     *        risks: the Heston parameters, rate, div and, for SLV, dV/dL per
     *        leverage node.
     */
    PricingResult price_pde_stoch_vol(const PdeStochVolInput &in);

} // namespace quantModeling

#endif
