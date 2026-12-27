#include "quantModeling/risk/regulatory/frtb_rrao.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::frtb
{

    const std::vector<ResidualRisk> &residual_risks()
    {
        // "Annex": of Delegated Regulation (EU) 2022/2328.
        static const std::vector<ResidualRisk> all{
            // MAR23.3, footnote 1 and FAQ1; Del. Reg. 2022/2328, Art. 1.
            {"LONGEVITY", true, false},
            {"WEATHER", true, false},
            {"NATURAL_DISASTER", true, false},
            {"FUTURE_REALISED_VOLATILITY", true, true}, // Art. 495p(a)
            {"OTHER_EXOTIC", true, false},              // the definition itself: outside every other charge
            // MAR23.5(1), gap risk.
            {"PATH_DEPENDENT", false, false}, // Annex, 1
            {"DISCONTINUOUS", false, false},  // Annex, 4
            // MAR23.4(1): no finite combination of vanilla options.
            {"FORWARD_START", false, false},         // Annex, 2
            {"COMPOUND", false, false},              // Annex, 3
            {"HOLDER_MODIFIES_TERMS", false, false}, // Annex, 5
            // MAR23.5(2), correlation risk; MAR23.4 FAQ1 for a bond with several call dates.
            {"BERMUDAN", false, true},                 // Annex, 6; Art. 495p(b)
            {"QUANTO", false, false},                  // Annex, 7
            {"MULTI_UNDERLYING", false, false},        // Annex, 8; not what MAR23.6(3) or Art. 3(c), (d) exempts
            {"SAME_CURRENCY_CMS_SPREAD", false, true}, // Annex, 8; Art. 495p(c)
            {"BEHAVIOURAL", false, false},             // MAR23.5(3); Annex, 9, its three conditions met
            {"CORRELATION_TRADING", false, false},     // MAR23.4(2); Art. 325u(2)(b)(ii), hedges excepted
        };
        return all;
    }

    Real residual_risk_weight(const RuleSet &rules, const ResidualInstrument &x)
    {
        const ResidualRules &r = rules.residual_risk;
        if (!std::isfinite(x.notional) || x.notional <= 0.0)
            throw InvalidInput("FRTB residual risk: the gross notional must be positive and finite");
        if (x.simple_option && !r.simple_options_exempt)
            throw InvalidInput("FRTB residual risk: the exclusion of simple options is not in the rule set " +
                               rules.name);
        bool exotic = false, relieved = true;
        for (const std::string &wanted : x.risks)
        {
            const auto &all = residual_risks();
            const auto it = std::find_if(all.begin(), all.end(), [&](const ResidualRisk &k)
                                         { return wanted == k.name; });
            if (it == all.end())
                throw InvalidInput("FRTB: unknown residual risk '" + wanted + "'");
            exotic = exotic || it->exotic;
            // Art. 495p: "that would not attract a residual risk add-on for
            // other reasons", read with recital 11 of Regulation 2026/1221:
            // instruments that "attract an RRAO charge only for those reasons".
            // Two of the three together are still relieved.
            relieved = relieved && it->relieved;
        }
        if (x.risks.empty() || x.back_to_back || (r.temporary_relief && relieved))
            return 0.0;
        if (x.simple_option && !exotic) // US § .211(b)(1)(iii)
            return 0.0;
        // MAR23.7, UK Art. 325u(4), US § .211(b)(1)(i) and (ii): listing and
        // clearing exempt the other residual risks only; CRR Art. 325u(4)(a)
        // and (b): both.
        if ((x.listed || x.clearable) && (!exotic || r.listing_exempts_exotic))
            return 0.0;
        // One weight: an exotic underlying is outside vega and curvature, which
        // the definition of the others requires (MAR23.4(1), Art. 325u(2)(b)(i)).
        return exotic ? r.exotic_weight : r.other_weight;
    }

    Real residual_risk_add_on(const RuleSet &rules, const std::vector<ResidualInstrument> &instruments)
    {
        Real sum = 0.0;
        for (const ResidualInstrument &x : instruments)
            sum += residual_risk_weight(rules, x) * x.notional;
        if (!std::isfinite(sum))
            throw InvalidInput("FRTB residual risk: the add-on is not finite: the notionals are too large");
        return sum;
    }

} // namespace quantModeling::frtb
