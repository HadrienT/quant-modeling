#include "quantModeling/risk/simm.hpp"

#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::simm
{
    namespace
    {
        /// Where the vertices are does not depend on the currency.
        const MarginTable &any_currency()
        {
            static const MarginTable table = margin_table();
            return table;
        }

        bool listed(const std::vector<std::string> &currencies, const std::string &currency)
        {
            return std::find(currencies.begin(), currencies.end(), currency) != currencies.end();
        }

        void require_finite(const std::array<Real, vertices> &v)
        {
            for (const Real x : v)
                if (!std::isfinite(x))
                    throw InvalidInput("SIMM: a sensitivity is not finite");
        }
    } // namespace

    const ParameterSet &parameter_set(std::string_view version)
    {
        std::string known;
        for (const ParameterSet &p : parameter_sets())
        {
            if (p.version == version)
                return p;
            known += (known.empty() ? "" : ", ") + p.version;
        }
        throw InvalidInput("SIMM: unknown version '" + std::string(version) + "' (" + known + ")");
    }

    CurrencyGroup RatesParameters::group_of(const std::string &currency) const
    {
        for (std::size_t g = 0; g < currencies.size(); ++g)
            if (listed(currencies[g], currency))
                return static_cast<CurrencyGroup>(g);
        return CurrencyGroup::HighVolatility;
    }

    std::size_t FxParameters::volatility_group(const std::string &currency) const
    {
        return listed(high_volatility, currency) ? fx_high : fx_regular;
    }

    std::size_t FxParameters::category(const std::string &currency) const
    {
        for (std::size_t c = 0; c < categories.size(); ++c)
            if (listed(categories[c], currency))
                return c;
        return categories.size();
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

    MarginTable margin_table(CurrencyGroup group, const std::string &version)
    {
        const RatesParameters &p = parameter_set(version).rates;
        const CurrencyParameters &currency = p.groups.at(static_cast<std::size_t>(group));
        MarginTable t{};
        for (std::size_t k = 0; k < vertices; ++k)
        {
            t.vertex_years[k] = p.vertex_years[k];
            t.vertex_scale[k] = curvature_scale(p.vertex_years[k]);
            t.risk_weight[k] = currency.risk_weight[k];
            for (std::size_t l = 0; l < vertices; ++l)
                t.correlation[k][l] = p.correlation[k][l];
        }
        t.delta_concentration_threshold = currency.delta_concentration_threshold;
        t.vega_concentration_threshold = currency.vega_concentration_threshold;
        t.vega_risk_weight = p.vega_risk_weight;
        const Real quantile = inverse_normal_cdf(0.995);
        t.lambda_scale = quantile * quantile - 1.0;
        t.squared_volatility_ratio = p.historical_volatility_ratio * p.historical_volatility_ratio;
        return t;
    }

    TwoSidedMargin two_sided_interest_rate_margin(const Sensitivities &s, const MarginTable &table)
    {
        require_finite(s.delta);
        require_finite(s.vega);
        require_finite(s.curvature);
        return two_sided_margin_of(table, s);
    }

    Margin interest_rate_margin(const Sensitivities &s, const MarginTable &table)
    {
        return two_sided_interest_rate_margin(s, table).received;
    }

    Margin interest_rate_margin(const Sensitivities &s, CurrencyGroup group)
    {
        return interest_rate_margin(s, margin_table(group));
    }

} // namespace quantModeling::simm
