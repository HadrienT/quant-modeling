// The FRTB standardised approach: sensitivities-based method, default risk
// charge, residual risk add-on (risk/regulatory/frtb_*.hpp, WP 37): positions as plain dictionaries.

#include "common.hpp"
#include "dictionaries.hpp"

#include "quantModeling/risk/regulatory/frtb_drc.hpp"
#include "quantModeling/risk/regulatory/frtb_rrao.hpp"
#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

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
        static const std::map<std::string, frtb::Seniority> ranks{
            {"COVERED", frtb::Seniority::CoveredBond},
            {"SENIOR", frtb::Seniority::Senior},
            {"NON_SENIOR", frtb::Seniority::NonSenior},
            {"EQUITY", frtb::Seniority::Equity},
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
        x.seniority = from_name(ranks, text(need(d, "seniority")), "seniority");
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
          "Securitisations are refused; an index or a fund enters by its constituents.");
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
          "sensitivities: dicts with risk_class (GIRR, CSR_NON_SEC, EQUITY, COMMODITY, FX), measure (DELTA, VEGA), "
          "bucket, factor (YIELD, INFLATION, XCCY, BOND, CDS, SPOT, REPO), name, tenor, underlying_tenor, location, "
          "best_quality_covered_bond, amount. A field without a meaning for the class is refused.\n"
          "amount, in the reporting currency:\n"
          "- DELTA of GIRR, CSR_NON_SEC and equity REPO: change of value for 1 bp divided by 0.0001;\n"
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
          "Securitisations are not covered; the default risk charge and the residual risk add-on are "
          "frtb_default_risk_charge and frtb_residual_risk_add_on.");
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
}
