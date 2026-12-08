#ifndef PRICERS_ADAPTERS_EQUITY_BARRIER_HPP
#define PRICERS_ADAPTERS_EQUITY_BARRIER_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{
    PricingResult price_equity_barrier_bs_mc(const BarrierBSInput &in);

    /// The closed forms (EngineKind::Analytic): Reiner-Rubinstein with the
    /// Brownian bridge (continuous monitoring), Broadie-Glasserman-Kou on
    /// n_steps dates (52 a year at 0) without; or the 1D PDE
    /// (EngineKind::PDEFiniteDifference) on the same monitoring.
    PricingResult price_equity_barrier_bs(const BarrierBSInput &in, EngineKind engine);

} // namespace quantModeling

#endif // PRICERS_ADAPTERS_EQUITY_BARRIER_HPP
