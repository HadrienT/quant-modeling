#ifndef PRICERS_ADAPTERS_EQUITY_BARRIER_HPP
#define PRICERS_ADAPTERS_EQUITY_BARRIER_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{
    PricingResult price_equity_barrier_bs_mc(const BarrierBSInput &in);

    /// EngineKind::Analytic: Reiner-Rubinstein's closed form with the
    /// Brownian bridge (continuous monitoring); without it, the exact
    /// quadrature on n_steps dates (52 a year at 0, discrete_barrier.hpp,
    /// #490; Broadie-Glasserman-Kou's shift is no longer used). Or the 1D PDE
    /// (EngineKind::PDEFiniteDifference) on the same monitoring.
    PricingResult price_equity_barrier_bs(const BarrierBSInput &in, EngineKind engine);

} // namespace quantModeling

#endif // PRICERS_ADAPTERS_EQUITY_BARRIER_HPP
