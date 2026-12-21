#include "quantModeling/risk/simm.hpp"

#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <cmath>

namespace quantModeling::simm
{
    namespace
    {
        /// Where the vertices are does not depend on the currency.
        const MarginTable &any_currency()
        {
            static const MarginTable table = margin_table(regular_well_traded());
            return table;
        }

        void require_finite(const std::array<Real, vertices> &v)
        {
            for (const Real x : v)
                if (!std::isfinite(x))
                    throw InvalidInput("SIMM: a sensitivity is not finite");
        }
    } // namespace

    namespace
    {
        CurrencyParameters of(const parameters::CurrencyGroup &group)
        {
            return {group.risk_weight, group.delta_concentration_threshold, group.vega_concentration_threshold};
        }
    } // namespace

    CurrencyParameters regular_well_traded()
    {
        return of(parameters::regular_well_traded);
    }

    CurrencyParameters regular_less_traded()
    {
        return of(parameters::regular_less_traded);
    }

    CurrencyParameters low_volatility()
    {
        return of(parameters::low_volatility);
    }

    CurrencyParameters high_volatility()
    {
        return of(parameters::high_volatility);
    }

    Real scaling_function(Time expiry_years)
    {
        return curvature_scale(expiry_years);
    }

    void Sensitivities::add_delta(Time years, Real pv01)
    {
        simm::add_delta(any_currency(), *this, years, pv01);
    }

    void Sensitivities::add_vega(Time expiry_years, Real vega_times_vol)
    {
        simm::add_vega(any_currency(), *this, expiry_years, vega_times_vol);
    }

    MarginTable margin_table(const CurrencyParameters &currency)
    {
        MarginTable t{};
        for (std::size_t k = 0; k < vertices; ++k)
        {
            t.vertex_years[k] = vertex_years[k];
            t.risk_weight[k] = currency.risk_weight[k];
            for (std::size_t l = 0; l < vertices; ++l)
                t.correlation[k][l] = correlation[k][l];
        }
        t.delta_concentration_threshold = currency.delta_concentration_threshold;
        t.vega_concentration_threshold = currency.vega_concentration_threshold;
        t.vega_risk_weight = vega_risk_weight;
        const Real quantile = inverse_normal_cdf(0.995);
        t.lambda_scale = quantile * quantile - 1.0;
        t.squared_volatility_ratio = historical_volatility_ratio * historical_volatility_ratio;
        return t;
    }

    Margin interest_rate_margin(const Sensitivities &s, const MarginTable &table)
    {
        require_finite(s.delta);
        require_finite(s.vega);
        require_finite(s.curvature);
        return margin_of(table, s);
    }

    Margin interest_rate_margin(const Sensitivities &s, const CurrencyParameters &currency)
    {
        return interest_rate_margin(s, margin_table(currency));
    }

} // namespace quantModeling::simm
