#ifndef QM_ADAPTERS_COMMODITY_SCHWARTZ_SMITH_HPP
#define QM_ADAPTERS_COMMODITY_SCHWARTZ_SMITH_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/pricers/inputs.hpp"

namespace quantModeling
{

    /// Schwartz-Smith (2000) futures, closed form (equation (9)).
    PricingResult price_commodity_future_schwartz_smith_analytic(const SchwartzSmithFutureInput &in);
    /// European option on a futures, closed form (section 3.2).
    PricingResult price_commodity_future_option_schwartz_smith_analytic(const SchwartzSmithFutureOptionInput &in);
    /// The same option by exact simulation of (chi, xi) to the expiry
    /// (SchwartzSmithSimModel), the futures price read in closed form there.
    PricingResult price_commodity_future_option_schwartz_smith_mc(const SchwartzSmithFutureOptionInput &in);

} // namespace quantModeling

#endif // QM_ADAPTERS_COMMODITY_SCHWARTZ_SMITH_HPP
