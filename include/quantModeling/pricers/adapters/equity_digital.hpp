#ifndef PRICERS_ADAPTERS_EQUITY_DIGITAL_HPP
#define PRICERS_ADAPTERS_EQUITY_DIGITAL_HPP

#include "quantModeling/pricers/registry.hpp"

namespace quantModeling
{
    PricingResult price_equity_digital_bs_analytic(const DigitalBSInput &in);
    /// Analytic or PDEFiniteDifference.
    PricingResult price_equity_digital_bs(const DigitalBSInput &in, EngineKind engine);
} // namespace quantModeling

#endif
