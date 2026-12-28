// The FRTB standardised approach: sensitivities-based method, default risk
// charge, residual risk add-on (risk/regulatory/frtb_*.hpp, WP 37): positions as plain dictionaries.

#include "common.hpp"
#include "dictionaries.hpp"

#include "quantModeling/risk/regulatory/frtb_drc.hpp"
#include "quantModeling/risk/regulatory/frtb_look_through.hpp"
#include "quantModeling/risk/regulatory/frtb_rrao.hpp"
#include "quantModeling/risk/regulatory/frtb_sbm.hpp"
#include "quantModeling/risk/regulatory/frtb_securitisation.hpp"

#include <pybind11/functional.h>

#include <algorithm>
#include <map>
#include <optional>
#include <initializer_list>
#include <limits>

namespace
{
    namespace frtb = qm_::frtb;

    using namespace dictionaries;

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
    frtb::RuleSet rules_with(const std::string &name, const std::optional<std::map<std::string, qm_::Real>> &bands,
                             bool girr_vega_delta_correlation)
    {
        frtb::RuleSet r = frtb::rule_set(name);
        if (!girr_vega_delta_correlation && r.vega.girr_delta_correlation_prescribed)
            throw qm_::InvalidInput("FRTB: the text of the rule set " + name +
                                    " applies the delta correlation to the vegas of inflation and of the basis");
        r.vega.girr_delta_correlation = girr_vega_delta_correlation;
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
        out["floored"] = c.floored;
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
                              const std::optional<std::map<std::string, qm_::Real>> &erm2_bands,
                              bool girr_vega_delta_correlation)
    {
        std::vector<frtb::Sensitivity> s;
        for (const py::dict &d : sensitivities)
            s.push_back(sensitivity(d));
        std::vector<frtb::CurvatureExposure> x;
        for (const py::dict &d : curvature)
            x.push_back(curvature_exposure(d));
        const frtb::RuleSet r = rules_with(rules, erm2_bands, girr_vega_delta_correlation);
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
        out["applies_from"] = r.applies_from.empty() ? py::object(py::none()) : py::object(py::str(r.applies_from));
        out["applies_to"] = r.applies_to.empty() ? py::object(py::none()) : py::object(py::str(r.applies_to));
        out["reporting_currency"] = reporting_currency;
        out["scenarios"] = scenarios;
        out["binding_scenario"] = names.at(k.binding);
        out["multiplier"] = r.multiplier;
        out["requirement"] = k.requirement;
        return out;
    }

    template <class T>
    T from_name(const std::map<std::string, T> &names, const std::string &wanted, const char *what)
    {
        const auto it = names.find(wanted);
        if (it == names.end())
            throw qm_::InvalidInput(std::string("FRTB default risk: unknown ") + what + " '" + wanted + "'");
        return it->second;
    }

    const std::map<std::string, frtb::Seniority> &seniorities()
    {
        static const std::map<std::string, frtb::Seniority> ranks{
            {"COVERED", frtb::Seniority::CoveredBond},
            {"SENIOR", frtb::Seniority::Senior},
            {"NON_SENIOR", frtb::Seniority::NonSenior},
            {"EQUITY", frtb::Seniority::Equity},
        };
        return ranks;
    }

    frtb::DefaultExposure default_exposure(const py::dict &d)
    {
        using I = frtb::DefaultInstrument;
        static const std::map<std::string, I> kinds{
            {"BOND", I::Bond},
            {"CDS", I::Cds},
            {"EQUITY", I::Equity},
            {"EQUITY_DERIVATIVE", I::EquityDerivative},
            {"DEBT_DERIVATIVE", I::DebtDerivative},
            {"UNLINKED", I::Unlinked},
        };
        static const std::map<std::string, frtb::IssuerClass> issuers{
            {"", frtb::IssuerClass::Ordinary},
            {"US_PSE", frtb::IssuerClass::UsPse},
            {"GSE_GUARANTEED", frtb::IssuerClass::GseGuaranteed},
        };
        check_keys(d, {"obligor", "bucket", "quality", "zero_weight", "seniority", "issuer_class", "instrument", "value", "notional",
                       "value_at_zero", "value_at_recovery", "maturity", "hedged_maturity"});
        constexpr qm_::Real absent = frtb::DefaultExposure::absent;
        frtb::DefaultExposure x;
        x.obligor = text(need(d, "obligor"));
        x.bucket = frtb::default_bucket_from_name(text(need(d, "bucket")));
        x.quality = text(need(d, "quality"));
        x.zero_weight = optional<bool>(d, "zero_weight", false);
        x.seniority = from_name(seniorities(), text(need(d, "seniority")), "seniority");
        x.issuer = from_name(issuers, optional<std::string>(d, "issuer_class", ""), "issuer class");
        x.instrument = from_name(kinds, text(need(d, "instrument")), "instrument");
        x.value = py::cast<qm_::Real>(need(d, "value"));
        x.notional = optional<qm_::Real>(d, "notional", absent);
        x.value_at_zero = optional<qm_::Real>(d, "value_at_zero", absent);
        x.value_at_recovery = optional<qm_::Real>(d, "value_at_recovery", absent);
        x.maturity = optional<qm_::Time>(d, "maturity", absent);
        x.hedged_maturity = optional<qm_::Time>(d, "hedged_maturity", absent);
        return x;
    }

    py::dict frtb_default_risk_charge(const std::vector<py::dict> &exposures, const std::string &rules,
                                      bool shares_at_three_months, bool equity_derivatives_at_three_months)
    {
        std::vector<frtb::DefaultExposure> x;
        for (const py::dict &d : exposures)
            x.push_back(default_exposure(d));
        const frtb::RuleSet &r = frtb::rule_set(rules);
        const frtb::DefaultCharge charge =
            frtb::default_charge(r, x, {shares_at_three_months, equity_derivatives_at_three_months});
        py::dict out, buckets;
        for (frtb::DefaultBucket b : frtb::default_buckets)
        {
            if (!r.default_risk.risk_weights.contains(b))
                continue;
            const frtb::DefaultBucketCharge &c = charge.of(b);
            py::dict one;
            one["net_long"] = c.net_long;
            one["net_short"] = c.net_short;
            one["hedge_benefit_ratio"] = c.hedge_benefit_ratio;
            one["requirement"] = c.requirement;
            buckets[frtb::name(b)] = one;
        }
        py::list gross;
        for (const frtb::DefaultExposure &e : x)
            gross.append(frtb::gross_jump_to_default(r, e));
        out["rules"] = r.name;
        out["gross"] = gross;
        out["buckets"] = buckets;
        out["requirement"] = charge.requirement;
        return out;
    }

    qm_::Real frtb_residual_risk_add_on(const std::vector<py::dict> &instruments, const std::string &rules)
    {
        std::vector<frtb::ResidualInstrument> x;
        for (const py::dict &d : instruments)
        {
            check_keys(d, {"notional", "risks", "listed", "clearable", "back_to_back", "simple_option"});
            x.push_back({py::cast<qm_::Real>(need(d, "notional")), py::cast<std::vector<std::string>>(need(d, "risks")),
                         optional<bool>(d, "listed", false), optional<bool>(d, "clearable", false),
                         optional<bool>(d, "back_to_back", false), optional<bool>(d, "simple_option", false)});
        }
        return frtb::residual_risk_add_on(frtb::rule_set(rules), x);
    }
    py::dict securitisation_charge_dict(const frtb::RuleSet &r, const frtb::SecuritisationCharge &charge)
    {
        py::dict out, buckets;
        for (const frtb::SecuritisationBucketCharge &b : charge.buckets)
        {
            py::dict one;
            one["net_long"] = b.charge.net_long;
            one["net_short"] = b.charge.net_short;
            one["hedge_benefit_ratio"] = b.charge.hedge_benefit_ratio;
            one["requirement"] = b.charge.requirement;
            buckets[py::str(b.bucket)] = one;
        }
        out["rules"] = r.name;
        out["buckets"] = buckets;
        out["requirement"] = charge.requirement;
        return out;
    }

    py::dict frtb_securitisation_default_charge(const std::vector<py::dict> &exposures, const std::string &rules)
    {
        std::vector<frtb::SecuritisationExposure> x;
        for (const py::dict &d : exposures)
        {
            check_keys(d, {"pool", "tranche", "asset_class", "region", "value", "maturity", "risk_weight"});
            x.push_back({text(need(d, "pool")), text(need(d, "tranche")), text(need(d, "asset_class")),
                         optional<std::string>(d, "region", ""), py::cast<qm_::Real>(need(d, "value")),
                         py::cast<qm_::Time>(need(d, "maturity")), py::cast<qm_::Real>(need(d, "risk_weight"))});
        }
        const frtb::RuleSet &r = frtb::rule_set(rules);
        return securitisation_charge_dict(r, frtb::securitisation_default_charge(r, x));
    }

    py::dict frtb_correlation_trading_default_charge(const std::vector<py::dict> &exposures, const std::string &rules)
    {
        std::vector<frtb::CorrelationTradingExposure> x;
        for (const py::dict &d : exposures)
        {
            check_keys(d, {"index", "name", "value", "maturity", "risk_weight", "bucket", "quality", "seniority",
                           "zero_weight"});
            x.push_back({text(need(d, "index")), text(need(d, "name")), py::cast<qm_::Real>(need(d, "value")),
                         py::cast<qm_::Time>(need(d, "maturity")),
                         optional<qm_::Real>(d, "risk_weight", frtb::DefaultExposure::absent),
                         frtb::default_bucket_from_name(optional<std::string>(d, "bucket", "CORPORATE")),
                         optional<std::string>(d, "quality", ""),
                         from_name(seniorities(), optional<std::string>(d, "seniority", "SENIOR"), "seniority"),
                         optional<bool>(d, "zero_weight", false)});
        }
        const frtb::RuleSet &r = frtb::rule_set(rules);
        return securitisation_charge_dict(r, frtb::correlation_trading_default_charge(r, x));
    }

    qm_::Real frtb_tranche_risk_weight(const py::dict &d, const std::string &approach, const std::string &rules)
    {
        const frtb::RuleSet &r = frtb::rule_set(rules);
        const frtb::Tranche t{py::cast<qm_::Real>(need(d, "attachment")), py::cast<qm_::Real>(need(d, "detachment")),
                              optional<bool>(d, "senior", false), optional<bool>(d, "simple", false),
                              optional<bool>(d, "resecuritisation", false)};
        qm_::Real weight = 0.0;
        if (approach == "SEC_ERBA")
        {
            check_keys(d, {"attachment", "detachment", "senior", "simple", "resecuritisation", "rating", "short_term",
                           "pool_average_weight"});
            weight = frtb::external_tranche_weight(r, t, text(need(d, "rating")), optional<bool>(d, "short_term", false));
        }
        else if (approach == "SEC_SA" || approach == "SEC_IRBA")
        {
            check_keys(d, {"attachment", "detachment", "senior", "simple", "resecuritisation", "capital_charge",
                           "delinquent_share", "unknown_share", "effective_number", "loss_given_default", "retail",
                           "p_from_pool", "maturity", "pool_average_weight"});
            constexpr qm_::Real absent = frtb::SecuritisedPool::absent;
            const frtb::SecuritisedPool pool{
                py::cast<qm_::Real>(need(d, "capital_charge")), optional<qm_::Real>(d, "delinquent_share", 0.0),
                optional<qm_::Real>(d, "unknown_share", 0.0), optional<qm_::Real>(d, "effective_number", absent),
                optional<qm_::Real>(d, "loss_given_default", absent), optional<bool>(d, "retail", false),
                optional<qm_::Real>(d, "maturity", absent)};
            weight = approach == "SEC_SA"
                         ? frtb::standardised_tranche_weight(r, t, pool, optional<bool>(d, "p_from_pool", false))
                         : frtb::internal_tranche_weight(r, t, pool);
        }
        else
            throw qm_::InvalidInput("FRTB securitisation: the approach is SEC_IRBA, SEC_ERBA or SEC_SA, not '" + approach + "'");
        if (d.contains("pool_average_weight") && !d["pool_average_weight"].is_none())
            weight = frtb::senior_tranche_cap(r, t, weight, py::cast<qm_::Real>(d["pool_average_weight"]));
        return weight;
    }

    frtb::Index index_of(const py::dict &d)
    {
        check_keys(d, {"name", "risk_class", "constituents", "listed", "capitalisation"});
        frtb::Index x;
        x.name = text(need(d, "name"));
        x.risk_class = frtb::risk_class_from_name(text(need(d, "risk_class")));
        x.listed = optional<bool>(d, "listed", false);
        x.capitalisation = optional<qm_::Real>(d, "capitalisation", 0.0);
        for (const py::dict &c : py::cast<std::vector<py::dict>>(need(d, "constituents")))
        {
            check_keys(c, {"name", "weight", "bucket", "upper_quality", "default_bucket", "quality", "zero_weight",
                           "seniority"});
            x.constituents.push_back(
                {text(need(c, "name")), py::cast<qm_::Real>(need(c, "weight")), text(need(c, "bucket")),
                 optional<bool>(c, "upper_quality", false),
                 frtb::default_bucket_from_name(optional<std::string>(c, "default_bucket", "CORPORATE")),
                 optional<std::string>(c, "quality", ""), optional<bool>(c, "zero_weight", false),
                 from_name(seniorities(), optional<std::string>(c, "seniority", "SENIOR"), "seniority")});
        }
        return x;
    }

    /// The index as one name: whether it may be, and its bucket.
    py::dict frtb_index_as_one_name(const py::dict &index, const std::string &rules)
    {
        const frtb::RuleSet &r = frtb::rule_set(rules);
        const frtb::Index x = index_of(index);
        const std::string refusal = frtb::single_name_refusal(r, x);
        py::dict out;
        out["allowed"] = refusal.empty();
        out["refusal"] = refusal.empty() ? py::object(py::none()) : py::object(py::str(refusal));
        out["bucket"] = frtb::index_bucket(r, x);
        return out;
    }

    /// Entries in the form frtb_sbm_capital reads.
    py::list frtb_index_look_through(const py::dict &index, const std::vector<py::dict> &deltas, const std::string &rules)
    {
        const frtb::RuleSet &r = frtb::rule_set(rules);
        const frtb::Index x = index_of(index);
        py::list out;
        for (const py::dict &d : deltas)
        {
            const std::vector<frtb::Sensitivity> shares = frtb::look_through(r, x, sensitivity(d));
            for (const frtb::Sensitivity &s : shares)
            {
                py::dict one;
                for (const auto &item : d)
                    one[item.first] = item.second;
                one["name"] = s.name;
                one["bucket"] = s.bucket;
                one["amount"] = s.amount;
                out.append(one);
            }
        }
        return out;
    }

    py::list frtb_index_curvature(const py::dict &index, qm_::Real value, qm_::Real delta,
                                  const frtb::IndexRevalue &revalue, const std::string &rules)
    {
        py::list out;
        for (const frtb::CurvatureExposure &x :
             frtb::look_through_curvature(frtb::rule_set(rules), index_of(index), value, delta, revalue))
        {
            py::dict one;
            one["risk_class"] = frtb::name(x.risk_class);
            one["bucket"] = x.bucket;
            one["name"] = x.name;
            one["up"] = x.up;
            one["down"] = x.down;
            out.append(one);
        }
        return out;
    }

    /// Entries in the form frtb_default_risk_charge reads.
    py::list frtb_index_default_exposures(const py::dict &index, qm_::Real value, qm_::Time maturity,
                                          const std::function<qm_::Real(const std::string &, qm_::Real)> &revalue,
                                          const std::string &rules)
    {
        const auto by_name = [&](const frtb::IndexConstituent &c, qm_::Real loss)
        { return revalue(c.name, loss); };
        py::list out;
        for (const frtb::DefaultExposure &x :
             frtb::look_through_default(frtb::rule_set(rules), index_of(index), value, maturity, by_name))
        {
            py::dict one;
            one["obligor"] = x.obligor;
            one["bucket"] = frtb::name(x.bucket);
            one["quality"] = x.quality;
            one["zero_weight"] = x.zero_weight;
            for (const auto &[label, seniority] : seniorities())
                if (seniority == x.seniority)
                    one["seniority"] = label;
            one["instrument"] = "UNLINKED";
            one["value"] = x.value;
            one["value_at_zero"] = x.value_at_zero;
            one["maturity"] = x.maturity;
            out.append(one);
        }
        return out;
    }

    std::vector<std::string> frtb_fund_treatments(const py::dict &fund, const std::string &rules)
    {
        check_keys(fund, {"visible_share", "tracks_index", "tracking_difference", "mandate_known", "daily_quotes"});
        // An index tracked at an unknown distance must not pass for tracked exactly.
        const bool tracks = optional<bool>(fund, "tracks_index", false);
        const frtb::RuleSet &r = frtb::rule_set(rules);
        const qm_::Real difference = tracks && r.look_through.tracking_difference
                                         ? py::cast<qm_::Real>(need(fund, "tracking_difference"))
                                         : optional<qm_::Real>(fund, "tracking_difference", 0.0);
        const frtb::FundFacts facts{py::cast<qm_::Real>(need(fund, "visible_share")), tracks, difference,
                                    optional<bool>(fund, "mandate_known", false),
                                    optional<bool>(fund, "daily_quotes", false)};
        std::vector<std::string> out;
        for (frtb::FundTreatment t : frtb::fund_treatments(r, facts))
            out.push_back(frtb::name(t));
        return out;
    }

    py::dict frtb_fund_as_equity(const std::string &fund, qm_::Real value, const std::string &rules)
    {
        const frtb::FundAsEquity x = frtb::fund_as_equity(frtb::rule_set(rules), fund, value);
        py::dict delta, exposure, out;
        delta["risk_class"] = frtb::name(x.delta.risk_class);
        delta["measure"] = "DELTA";
        delta["bucket"] = x.delta.bucket;
        delta["factor"] = "SPOT";
        delta["name"] = x.delta.name;
        delta["amount"] = x.delta.amount;
        exposure["obligor"] = x.exposure.obligor;
        exposure["bucket"] = frtb::name(x.exposure.bucket);
        exposure["quality"] = x.exposure.quality;
        exposure["seniority"] = "EQUITY";
        exposure["instrument"] = "EQUITY";
        exposure["value"] = x.exposure.value;
        out["delta"] = delta;
        out["default_exposure"] = exposure;
        out["sensitivities_apart"] = x.sensitivities_apart;
        out["default_apart"] = x.default_apart;
        return out;
    }
} // namespace

void register_frtb(py::module_ &m)
{
    m.def("frtb_default_risk_charge", &frtb_default_risk_charge, py::arg("exposures"), py::kw_only(), py::arg("rules"),
          py::arg("shares_at_three_months") = false, py::arg("equity_derivatives_at_three_months") = false,
          "Default risk charge of non-securitisations (MAR22.9 to 22.26; CRR and UK Art. 325v to 325y; US section "
          ".210(b)).\n\n"
          "exposures: dicts with obligor, bucket (CORPORATE, SOVEREIGN, LOCAL_GOVERNMENT), quality (AAA to CCC under "
          "BASEL and UK, CQS1 to CQS6 under EU and EU_RELIEF, UNRATED, DEFAULTED), zero_weight, seniority (COVERED, "
          "SENIOR, NON_SENIOR, EQUITY), instrument, value (market value, signed), maturity (years, none for a share), and:\n"
          "- BOND: notional, the face value; CDS: notional, positive when protection is sold;\n"
          "- EQUITY: nothing else; hedged_maturity under EU_RELIEF (Art. 495q(a)) and US;\n"
          "- EQUITY_DERIVATIVE, UNLINKED: value_at_zero, the value after the default;\n"
          "- DEBT_DERIVATIVE: value_at_zero and value_at_recovery, the values if the debt recovers 0 and 1 - LGD.\n"
          "Under US, the buckets are CORPORATE, SOVEREIGN (not the United States, which is out of the charge), PSE_GSE "
          "and DEFAULTED, the qualities INVESTMENT_GRADE, SPECULATIVE, SUB_SPECULATIVE, and DEFAULTED in the bucket of "
          "that name only; issuer_class (US_PSE, GSE_GUARANTEED) sets the loss of senior debt of PSE_GSE; the shares and subordinated debt "
          "of a GSE are CORPORATE; a BOND may have the "
          "hedged_maturity of a derivative it can be delivered into; zero_weight is for sovereigns.\n"
          "equity_derivatives_at_three_months: EU_RELIEF and UK.\n"
          "gross in the result: jump-to-default of each exposure before the maturity scaling, a loss positive.\n"
          "Securitisations are refused: frtb_securitisation_default_charge and frtb_correlation_trading_default_charge. An "
          "index or a fund enters by its constituents: frtb_index_default_exposures.");
    m.def("frtb_residual_risk_add_on", &frtb_residual_risk_add_on, py::arg("instruments"), py::kw_only(),
          py::arg("rules"),
          "Residual risk add-on (MAR23; CRR Art. 325u, Delegated Regulation (EU) 2022/2328; UK Art. 325u; US section "
          ".211).\n\n"
          "instruments: dicts with notional (gross, positive), risks (LONGEVITY, WEATHER, NATURAL_DISASTER, "
          "FUTURE_REALISED_VOLATILITY, OTHER_EXOTIC; PATH_DEPENDENT, DISCONTINUOUS, FORWARD_START, COMPOUND, "
          "HOLDER_MODIFIES_TERMS, BERMUDAN, QUANTO, MULTI_UNDERLYING, SAME_CURRENCY_CMS_SPREAD, BEHAVIOURAL, "
          "CORRELATION_TRADING), listed, clearable, back_to_back, and under US simple_option (section .211(b)(1)(iii)).");
    m.def("frtb_sbm_capital", &frtb_sbm_capital, py::arg("sensitivities"), py::arg("curvature") = py::list(),
          py::kw_only(), py::arg("rules"), py::arg("reporting_currency"), py::arg("erm2_bands") = py::none(),
          py::arg("girr_vega_delta_correlation") = true,
          "Sensitivities-based requirement of the FRTB standardised approach (MAR21; CRR and UK Art. 325d to 325ay; US "
          "sections .206 to .209) from given sensitivities.\n\n"
          "sensitivities: dicts with risk_class (GIRR, CSR_NON_SEC, EQUITY, COMMODITY, FX, CSR_SEC_NON_CTP, CSR_SEC_CTP), measure (DELTA, VEGA), "
          "bucket, factor (YIELD, INFLATION, XCCY, BOND, CDS, SPOT, REPO), name, tenor, underlying_tenor, location, "
          "best_quality_covered_bond, amount. The name is a tranche in CSR_SEC_NON_CTP, the issuer under the tranche, or "
          "an index as a whole, in CSR_SEC_CTP. A field without a meaning for the class is refused.\n"
          "amount, in the reporting currency:\n"
          "- DELTA of GIRR, credit spreads and equity REPO: change of value for 1 bp divided by 0.0001;\n"
          "- DELTA of equity SPOT, COMMODITY and FX: change of value for 1 % divided by 0.01;\n"
          "- VEGA: vega times the implied volatility.\n"
          "curvature: dicts with risk_class, bucket, name, up, down (CVR+ and CVR-, a loss positive), "
          "fx_without_reporting_currency. Under US, the name of a GIRR exposure is its curve, or absent for every "
          "exposure of the currency when the bank elected one curve per currency.\n"
          "rules: BASEL, EU, UK (PRA2026/1, from 2027-01-01), US (final rule of 10 December 2026, from 2028-01-01) or "
          "EU_RELIEF (Delegated Regulation (EU) 2026/1221, from 2027-01-01 to 2029-12-31; the "
          "function takes no date and returns applies_from and applies_to). Neither the rules nor the reporting "
          "currency has a default: the CRR and the US number the credit buckets otherwise than Basel. erm2_bands replaces the "
          "EU's ERM II currencies and fluctuation bands.\n"
          "girr_vega_delta_correlation: multiplies the correlation of an inflation or basis vega with another GIRR "
          "vega by their delta correlation (40 %, 0 %), as most banks do; False is the letter of MAR21.93, the option "
          "maturities alone (WP 37, reading 3), refused under US, whose text applies the correlation.\n\n"
          "In each charge, floored says that the sum over the buckets was negative and taken as 0.\n"
          "The default risk charge and the residual risk add-on are apart: frtb_default_risk_charge, "
          "frtb_securitisation_default_charge, frtb_correlation_trading_default_charge, frtb_residual_risk_add_on.");
    m.def(
        "frtb_curvature_risk_weight",
        [](const std::string &risk_class, const std::string &bucket, const std::string &rules,
           const std::string &reporting_currency)
        {
            return frtb::curvature_risk_weight(frtb::rule_set(rules), reporting_currency,
                                               frtb::risk_class_from_name(risk_class), bucket);
        },
        py::arg("risk_class"), py::arg("bucket"), py::kw_only(), py::arg("rules"), py::arg("reporting_currency"),
        "Size of the curvature shock of a bucket (MAR21.98, 21.99): the highest delta risk weight.");
    m.def("frtb_tranche_risk_weight", &frtb_tranche_risk_weight, py::arg("tranche"), py::kw_only(), py::arg("approach"),
          py::arg("rules"),
          "Banking book risk weight of a tranche for the default risk, as a fraction (12.5 is 1250 %): SEC_IRBA (CRE44; CRR and UK "
          "Art. 259, 260), SEC_ERBA (CRE42; Art. 263, 264) or SEC_SA (CRE41; Art. 261, 262, 269; US section .133, the "
          "only one there).\n\n"
          "tranche: dict with attachment, detachment, senior, simple (STC or STS), resecuritisation, and:\n"
          "- SEC_SA: capital_charge (K_SA), delinquent_share (W), unknown_share; in the UK p_from_pool with "
          "effective_number, loss_given_default, retail and maturity (1 to 5 years);\n"
          "- SEC_IRBA: capital_charge (K_IRB with the expected losses), effective_number, loss_given_default, retail;\n"
          "- SEC_ERBA: rating (AAA to B-, CCC, BELOW_CCC under BASEL; CQS1 to CQS17, OTHER under EU and UK), short_term "
          "(A-1 to A-3, or CQS1 to CQS3, and OTHER).\n"
          "pool_average_weight caps the weight of a senior tranche (CRE40.50, Art. 267, US section .132(k)).");
    m.def("frtb_securitisation_default_charge", &frtb_securitisation_default_charge, py::arg("exposures"), py::kw_only(),
          py::arg("rules"),
          "Default risk of securitisations outside the correlation trading portfolio (MAR22.27 to 22.35; CRR and UK Art. "
          "325z, 325aa; US section .210(c)).\n\n"
          "exposures: dicts with pool, tranche, asset_class (CORPORATE without a region, or ABCP, AUTO, RMBS, "
          "CREDIT_CARDS, CMBS, CLO, CDO_SQUARED, SME, STUDENT_LOANS, OTHER_RETAIL, OTHER_WHOLESALE), region (ASIA, EUROPE, "
          "NORTH_AMERICA, OTHER), value (market value of the tranche, positive when long the pool's credit), maturity, "
          "risk_weight (of the banking book, 12.5 for 1250 %: frtb_tranche_risk_weight).");
    m.def("frtb_correlation_trading_default_charge", &frtb_correlation_trading_default_charge, py::arg("exposures"),
          py::kw_only(), py::arg("rules"),
          "Default risk of the correlation trading portfolio and its hedges (MAR22.36 to 22.45; CRR and UK Art. 325ab to "
          "325ad; US section .210(d)).\n\n"
          "exposures: dicts with index (the bucket), name (one for what differs by the maturity only), value, maturity, "
          "and either risk_weight, for a tranche or an Nth-to-default, or quality with bucket, seniority and zero_weight, as in "
          "frtb_default_risk_charge, for an index without tranches or a single name. The requirement of a bucket may be "
          "negative, except under UK.");
    m.def("frtb_nth_to_default_points", &frtb::nth_to_default_points, py::arg("n"), py::arg("names"),
          "Attachment and detachment points of an Nth-to-default (MAR22.38, Art. 325ac(3)).");
    m.def("frtb_index_as_one_name", &frtb_index_as_one_name, py::arg("index"), py::kw_only(), py::arg("rules"),
          "Whether an index may be one sensitivity for delta and curvature, the reason if not, and its bucket, which is "
          "also that of its vega (MAR21.31 to 21.34, 21.38; CRR and UK Art. 325i; US section .205(d)).\n\n"
          "index: dict with name, risk_class (EQUITY, CSR_NON_SEC, CSR_SEC_CTP), listed, capitalisation (in USD under "
          "BASEL, EUR under EU, GBP under UK) and constituents: dicts with name, weight, bucket, upper_quality (large and "
          "advanced, or investment grade), and for the default risk default_bucket, quality, zero_weight, seniority.");
    m.def("frtb_index_look_through", &frtb_index_look_through, py::arg("index"), py::arg("deltas"), py::kw_only(),
          py::arg("rules"),
          "Delta sensitivities to an index, shared between its constituents by weight, as frtb_sbm_capital reads them.");
    m.def("frtb_index_curvature", &frtb_index_curvature, py::arg("index"), py::arg("value"), py::arg("delta"),
          py::arg("revalue"), py::kw_only(), py::arg("rules"),
          "Curvature losses of a position on an index, constituent by constituent. revalue(move): its value after a move "
          "of the index, relative for equity, of the spread for credit.");
    m.def("frtb_index_default_exposures", &frtb_index_default_exposures, py::arg("index"), py::arg("value"),
          py::arg("maturity"), py::arg("revalue"), py::kw_only(), py::arg("rules"),
          "Jumps-to-default of a position on an index, constituent by constituent, as frtb_default_risk_charge reads them "
          "(MAR22.5 FAQ1, Art. 325v(3), US section .205(d)(3)(i)). revalue(name, loss): its value when this constituent "
          "alone defaults and loses that share of its value.");
    m.def("frtb_fund_treatments", &frtb_fund_treatments, py::arg("fund"), py::kw_only(), py::arg("rules"),
          "The treatments open to a position in a fund (MAR21.35 to 21.37; Art. 325j, 495o; US section .205(e)).\n\n"
          "fund: dict with visible_share, tracks_index, tracking_difference, mandate_known, daily_quotes.");
    m.def("frtb_fund_as_equity", &frtb_fund_as_equity, py::arg("fund"), py::arg("value"), py::kw_only(), py::arg("rules"),
          "A fund as one share of the other sector bucket: its delta, its default exposure, and whether each must be "
          "charged in a call of its own.");
    m.def(
        "frtb_fund_default_weight",
        [](const std::map<std::string, qm_::Real> &limits, const std::string &rules)
        { return frtb::fund_default_weight(frtb::rule_set(rules), limits); },
        py::arg("limits"), py::kw_only(), py::arg("rules"),
        "Default risk weight of a fund taken as one share, from the largest shares its mandate allows of DEFAULTED, CCC, "
        "B and BB names (MAR22.8; BASEL only).");
}
