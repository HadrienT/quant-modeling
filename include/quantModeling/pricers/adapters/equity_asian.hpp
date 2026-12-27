#ifndef PRICERS_ADAPTERS_EQUITY_ASIAN_HPP
#define PRICERS_ADAPTERS_EQUITY_ASIAN_HPP

#include "quantModeling/pricers/registry.hpp"

#include <vector>

namespace quantModeling
{

    PricingResult price_equity_asian_bs(const AsianBSInput &in, EngineKind engine);
    /// The Monte-Carlo route: the Asian as a script (WP 26 P3).
    PricingResult price_equity_asian_bs_script(const AsianBSInput &in);

    /// The fixing times of the Monte-Carlo route, round(252 T) evenly
    /// spaced dates on the script's grid, the spot not included: the PDE
    /// route (#493) prices the same contract on them.
    std::vector<Time> asian_bs_fixing_times(Time maturity);

} // namespace quantModeling

#endif
