// The sensitivities-based method of the FRTB standardised approach
// (risk/regulatory/frtb_sbm.hpp, WP 37): positions as plain dictionaries.

#include "common.hpp"

#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <initializer_list>
#include <limits>

namespace
{
    namespace frtb = qm_::frtb;

    std::string text(const py::handle &h)
    {
        return py::cast<std::string>(h);
    }

    /// Refuses a key the function does not read: a misspelt one would
    /// otherwise be ignored and change the capital in silence.
    void check_keys(const py::dict &d, std::initializer_list<const char *> known)
    {
        for (const auto &item : d)
        {
            const std::string k = text(item.first);
            if (std::find_if(known.begin(), known.end(), [&](const char *x)
                             { return k == x; }) == known.end())
                throw qm_::InvalidInput("FRTB: unknown key '" + k + "' in a position");
        }
    }

    py::handle need(const py::dict &d, const char *key)
    {
        if (!d.contains(key))
            throw qm_::InvalidInput(std::string("FRTB: a position has no '") + key + "'");
        return d[key];
    }

    template <class T>
    T optional(const py::dict &d, const char *key, T fallback)
    {
        return d.contains(key) && !d[key].is_none() ? py::cast<T>(d[key]) : fallback;
    }

    frtb::Factor factor_from_name(const std::string &wanted)
    {
        static const std::map<std::string, frtb::Factor> names{
            {"", frtb::Factor::None},
            {"YIELD", frtb::Factor::Yield},
            {"INFLATION", frtb::Factor::Inflation},
            {"XCCY", frtb::Factor::Basis},
            {"BOND", frtb::Factor::Bond},
            {"CDS", frtb::Factor::Cds},
            {"SPOT", frtb::Factor::Spot},
            {"REPO", frtb::Factor::Repo},
        };
        const auto it = names.find(wanted);
        if (it == names.end())
            throw qm_::InvalidInput("FRTB: unknown factor '" + wanted + "'");
        return it->second;
    }

    frtb::Sensitivity sensitivity(const py::dict &d)
    {
        check_keys(d, {"risk_class", "measure", "bucket", "factor", "name", "tenor", "underlying_tenor", "location",
                       "best_quality_covered_bond", "amount"});
        frtb::Sensitivity s;
        s.risk_class = frtb::risk_class_from_name(text(need(d, "risk_class")));
        const std::string measure = text(need(d, "measure"));
        if (measure != "DELTA" && measure != "VEGA")
            throw qm_::InvalidInput("FRTB: a sensitivity's measure is DELTA or VEGA, not '" + measure + "'");
        s.measure = measure == "DELTA" ? frtb::Measure::Delta : frtb::Measure::Vega;
        s.bucket = text(need(d, "bucket"));
        s.factor = factor_from_name(optional<std::string>(d, "factor", ""));
        s.name = optional<std::string>(d, "name", "");
        // An absent tenor stays NaN, which no prescribed tenor equals: a
        // commodity delta has a zero tenor, so 0 cannot mean "absent".
        constexpr qm_::Time absent = std::numeric_limits<qm_::Time>::quiet_NaN();
        s.tenor = optional<qm_::Time>(d, "tenor", absent);
        s.underlying_tenor = optional<qm_::Time>(d, "underlying_tenor", absent);
        s.location = optional<std::string>(d, "location", "");
        s.best_quality_covered_bond = optional<bool>(d, "best_quality_covered_bond", false);
        s.amount = py::cast<qm_::Real>(need(d, "amount"));
        return s;
    }

    frtb::CurvatureExposure curvature_exposure(const py::dict &d)
    {
        check_keys(d, {"risk_class", "bucket", "name", "up", "down", "fx_without_reporting_currency"});
        frtb::CurvatureExposure x;
        x.risk_class = frtb::risk_class_from_name(text(need(d, "risk_class")));
        x.bucket = text(need(d, "bucket"));
        x.name = optional<std::string>(d, "name", "");
        x.up = py::cast<qm_::Real>(need(d, "up"));
        x.down = py::cast<qm_::Real>(need(d, "down"));
        x.fx_without_reporting_currency = optional<bool>(d, "fx_without_reporting_currency", false);
        return x;
    }

    /// A named rule set, with the ERM II bands of another date when given.
    frtb::RuleSet rules_with(const std::string &name, const std::optional<std::map<std::string, qm_::Real>> &bands)
    {
        frtb::RuleSet r = frtb::rule_set(name);
        if (bands)
        {
            if (r.erm2.standard_risk_weight <= 0.0)
                throw qm_::InvalidInput("FRTB: the rule set " + name + " has no ERM II treatment");
            for (const auto &[currency, band] : *bands)
                if (!(band > 0.0 && band <= r.erm2.standard_band))
                    throw qm_::InvalidInput("FRTB: the ERM II band of " + currency + " must be in (0, 0.15]");
            r.erm2.bands = *bands;
        }
        return r;
    }

    py::dict charge_dict(const frtb::Charge &c, bool curvature)
    {
        py::dict out;
        out["value"] = c.value;
        if (!curvature)
            out["alternative_s"] = c.alternative_s;
        py::list buckets;
        for (const frtb::BucketCharge &b : c.buckets)
        {
            py::dict x;
            x["bucket"] = b.bucket;
            x["k"] = b.k;
            x["s"] = b.s;
            if (curvature)
                x["upward"] = b.upward;
            buckets.append(x);
        }
        out["buckets"] = buckets;
        return out;
    }

    py::dict frtb_sbm_capital(const std::vector<py::dict> &sensitivities, const std::vector<py::dict> &curvature,
                              const std::string &rules, const std::string &reporting_currency,
                              const std::optional<std::map<std::string, qm_::Real>> &erm2_bands)
    {
        std::vector<frtb::Sensitivity> s;
        for (const py::dict &d : sensitivities)
            s.push_back(sensitivity(d));
        std::vector<frtb::CurvatureExposure> x;
        for (const py::dict &d : curvature)
            x.push_back(curvature_exposure(d));
        const frtb::RuleSet r = rules_with(rules, erm2_bands);
        const frtb::Capital k = frtb::capital(r, reporting_currency, s, x);

        const std::map<frtb::Scenario, const char *> names{
            {frtb::Scenario::Low, "LOW"}, {frtb::Scenario::Medium, "MEDIUM"}, {frtb::Scenario::High, "HIGH"}};
        py::dict out, scenarios;
        for (const auto &[scenario, label] : names)
        {
            const frtb::ScenarioCharges &charges = k.of(scenario);
            py::dict classes;
            for (frtb::RiskClass c : frtb::risk_classes)
            {
                py::dict one;
                one["DELTA"] = charge_dict(charges.of(c).delta, false);
                one["VEGA"] = charge_dict(charges.of(c).vega, false);
                one["CURVATURE"] = charge_dict(charges.of(c).curvature, true);
                classes[frtb::name(c)] = one;
            }
            py::dict item;
            item["classes"] = classes;
            item["total"] = charges.total;
            scenarios[label] = item;
        }
        out["rules"] = r.name;
        out["reporting_currency"] = reporting_currency;
        out["scenarios"] = scenarios;
        out["binding_scenario"] = names.at(k.binding);
        out["multiplier"] = r.multiplier;
        out["requirement"] = k.requirement;
        return out;
    }
} // namespace

void register_frtb(py::module_ &m)
{
    m.def("frtb_sbm_capital", &frtb_sbm_capital, py::arg("sensitivities"), py::arg("curvature") = py::list(),
          py::arg("rules") = "BASEL", py::arg("reporting_currency") = "EUR", py::arg("erm2_bands") = py::none(),
          "Sensitivities-based requirement of the FRTB standardised approach (MAR21; CRR Art. 325d to 325ay) from "
          "given sensitivities.\n\n"
          "sensitivities: dicts with risk_class (GIRR, CSR_NON_SEC, EQUITY, COMMODITY, FX), measure (DELTA, VEGA), "
          "bucket, factor (YIELD, INFLATION, XCCY, BOND, CDS, SPOT, REPO), name, tenor, underlying_tenor, location, "
          "best_quality_covered_bond, amount.\n"
          "curvature: dicts with risk_class, bucket, name, up, down (CVR+ and CVR-, a loss positive), "
          "fx_without_reporting_currency.\n"
          "rules: BASEL, EU, or EU_RELIEF (Delegated Regulation (EU) 2026/1221). erm2_bands replaces the EU's "
          "ERM II currencies and fluctuation bands.\n\n"
          "Securitisations, the default risk charge and the residual risk add-on are not covered.");
    m.def(
        "frtb_curvature_risk_weight",
        [](const std::string &risk_class, const std::string &bucket, const std::string &rules,
           const std::string &reporting_currency)
        {
            return frtb::curvature_risk_weight(frtb::rule_set(rules), reporting_currency,
                                               frtb::risk_class_from_name(risk_class), bucket);
        },
        py::arg("risk_class"), py::arg("bucket"), py::arg("rules") = "BASEL", py::arg("reporting_currency") = "EUR",
        "Size of the curvature shock of a bucket (MAR21.98, 21.99): the highest delta risk weight.");
}
