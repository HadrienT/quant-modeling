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

} // namespace quantModeling

#endif
