#ifndef ADAPTERS_EQUITY_VOL_SWAP_HPP
#define ADAPTERS_EQUITY_VOL_SWAP_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{

    PricingResult price_variance_swap_bs_analytic(const VarianceSwapBSInput &in);
    PricingResult price_volatility_swap_bs_analytic(const VolatilitySwapBSInput &in);

    /// Heston when in.jump_intensity is 0, Bates otherwise.
    PricingResult price_variance_swap_heston_analytic(const RealisedVarianceHestonInput &in);
    PricingResult price_volatility_swap_heston_analytic(const RealisedVarianceHestonInput &in);

    PricingResult price_variance_swap_merton_analytic(const RealisedVarianceMertonInput &in);
    PricingResult price_volatility_swap_merton_analytic(const RealisedVarianceMertonInput &in);

} // namespace quantModeling

#endif
