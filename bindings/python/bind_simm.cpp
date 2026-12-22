// Python bindings, ISDA SIMM of a portfolio (blueprint/wp/38-simm.md).

#include "common.hpp"

#include "quantModeling/risk/simm_portfolio.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
    std::string text_of(const py::dict &row, const char *key)
    {
        return row.contains(key) && !row[key].is_none() ? row[key].cast<std::string>() : std::string();
    }

    std::optional<qm_::Real> number_of(const py::dict &row, const char *key)
    {
        if (!row.contains(key) || row[key].is_none())
            return std::nullopt;
        return row[key].cast<qm_::Real>();
    }

    qm_::simm::CrifRecord record_of(const py::dict &row, std::size_t position)
    {
        static const std::vector<std::string> columns = {"ProductClass", "RiskType", "Qualifier",
                                                         "Bucket", "Label1", "Label2",
                                                         "Amount", "AmountCurrency", "AmountUSD"};
        for (const auto &item : row)
        {
            const auto key = item.first.cast<std::string>();
            if (std::find(columns.begin(), columns.end(), key) == columns.end())
                throw qm_::InvalidInput("SIMM, row " + std::to_string(position) + ": unknown column '" + key + "'");
        }
        qm_::simm::CrifRecord r;
        r.product_class = text_of(row, "ProductClass");
        r.risk_type = text_of(row, "RiskType");
        r.qualifier = text_of(row, "Qualifier");
        r.bucket = text_of(row, "Bucket");
        r.label1 = text_of(row, "Label1");
        r.label2 = text_of(row, "Label2");
        r.amount_currency = text_of(row, "AmountCurrency");
        r.amount_usd = number_of(row, "AmountUSD");
        const std::optional<qm_::Real> amount = number_of(row, "Amount");
        if (!amount && !r.amount_usd)
            throw qm_::InvalidInput("SIMM, row " + std::to_string(position) + ": no amount");
        r.amount = amount ? *amount : *r.amount_usd;
        return r;
    }

    py::dict simm_margin_impl(const std::vector<py::dict> &rows, const std::string &calculation_currency,
                              const std::string &version, const std::string &side)
    {
        namespace simm = qm_::simm;
        std::vector<simm::CrifRecord> records;
        records.reserve(rows.size());
        for (const py::dict &row : rows)
            records.push_back(record_of(row, records.size() + 1));
        const simm::PortfolioMargin m = simm::portfolio_margin(records, calculation_currency, version,
                                                               simm::side_named(side));

        py::dict products;
        for (std::size_t p = 0; p < simm::product_classes; ++p)
        {
            const simm::ProductClassMargin &product = m.product[p];
            py::dict classes;
            for (std::size_t r = 0; r < simm::risk_classes; ++r)
            {
                const simm::RiskClassMargin &risk = product.risk[r];
                py::dict d;
                d["delta"] = risk.delta;
                d["vega"] = risk.vega;
                d["curvature"] = risk.curvature;
                d["base_correlation"] = risk.base_correlation;
                d["total"] = risk.total();
                classes[simm::name_of(static_cast<simm::RiskClass>(r))] = d;
            }
            py::dict d;
            d["risk_classes"] = classes;
            d["simm"] = product.simm;
            d["multiplier"] = product.multiplier;
            products[simm::name_of(static_cast<simm::ProductClass>(p))] = d;
        }
        py::dict out;
        out["version"] = m.version;
        out["side"] = simm::name_of(m.side);
        out["calculation_currency"] = m.calculation_currency;
        out["product_classes"] = products;
        out["simm"] = m.simm;
        out["add_on"] = m.add_on;
        out["additional"] = m.additional;
        out["total"] = m.total();
        return out;
    }

    std::vector<py::dict> simm_versions_impl()
    {
        std::vector<py::dict> out;
        for (const qm_::simm::ParameterSet &set : qm_::simm::parameter_sets())
        {
            py::dict d;
            d["version"] = set.version;
            d["effective_date"] = set.effective_date;
            d["calibration"] = set.calibration;
            d["source"] = set.source;
            d["every_risk_class"] = set.portfolio.has_value();
            d["default"] = set.version == qm_::simm::default_version;
            out.push_back(std::move(d));
        }
        return out;
    }
} // namespace

void register_simm(py::module_ &m)
{
    m.def("simm_margin", &simm_margin_impl, py::arg("records"), py::arg("calculation_currency"),
          py::arg("version"), py::arg("side"),
          "ISDA SIMM of a portfolio from its sensitivities: records are dicts with the columns "
          "ProductClass, RiskType, Qualifier, Bucket, Label1, Label2, Amount, AmountCurrency and "
          "AmountUSD (risk/simm_portfolio.hpp says what each risk type reads). Margins are in USD, by "
          "product class, risk class and margin type. The version of the methodology has to be named "
          "(simm_versions()), and so has the side: amounts are changes of value to the caller; 'collect' "
          "is the margin the caller receives, on the amounts as given, 'post' the margin it gives, on "
          "their opposites; the two differ by the curvature. Param_AddOnNotionalFactor is a percentage: "
          "5 is 5 %, 0.05 is 0.05 %.");
    m.def("simm_versions", &simm_versions_impl,
          "The versions of the ISDA SIMM methodology the library carries, oldest first: version, "
          "effective_date, calibration, source, every_risk_class (False: the rates of one currency "
          "only), default (what the xVA uses when none is named).");
}
