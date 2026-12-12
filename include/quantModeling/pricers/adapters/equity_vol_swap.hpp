#ifndef ADAPTERS_EQUITY_VOL_SWAP_HPP
#define ADAPTERS_EQUITY_VOL_SWAP_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{

    PricingResult price_variance_swap_bs_analytic(const VarianceSwapBSInput &in);

} // namespace quantModeling

#endif
