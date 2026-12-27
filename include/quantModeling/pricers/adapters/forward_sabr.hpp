#ifndef ADAPTERS_FORWARD_SABR_HPP
#define ADAPTERS_FORWARD_SABR_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{

    /// Hagan et al. 2002's implied vol into Black-76, on the shifted forward
    /// and strike: the market's SABR, right to O(nu^2 T) in implied vol.
    PricingResult price_forward_option_sabr_analytic(const ForwardOptionSABRInput &in);

    /// The model's own 2D PDE (sabr_pde_2d_prices): no expansion, the error is
    /// the grid's. The call is solved; the put follows by parity on the
    /// forward, E[F_T] = F_0 (F + shift is a martingale, absorbed at 0).
    /// The diagnostics give the grid, the PDE's Black vol and Hagan's.
    PricingResult price_forward_option_sabr_pde(const ForwardOptionSABRInput &in);

} // namespace quantModeling

#endif
