// Python bindings, ISDA SIMM of a portfolio (blueprint/wp/38-simm.md).

#include "common.hpp"

#include "quantModeling/risk/simm_portfolio.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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

    // ── Parameters the caller holds ─────────────────────────────────────────
    // The layout of src/risk/simm_parameters/isda-simm-<version>.json, whose
    // checks are those of scripts/gen_simm_parameters.py.

    enum class Figure
    {
        None,
        Positive,   ///< a risk weight, a concentration threshold, a volatility ratio
        Correlation ///< in [-1, 1]
    };

    /// What a key of the file holds, by its name.
    Figure figure_of(const std::string &key)
    {
        const auto has = [&key](const char *part)
        { return key.find(part) != std::string::npos; };
        if (has("risk_weight") || has("concentration_threshold") || has("historical_volatility_ratio"))
            return Figure::Positive;
        return has("correlation") ? Figure::Correlation : Figure::None;
    }

    void check_figure(const py::handle &x, const std::string &name, Figure figure)
    {
        if (py::isinstance<py::sequence>(x) && !py::isinstance<py::str>(x))
        {
            std::size_t i = 0;
            for (const py::handle &child : x)
                check_figure(child, name + "[" + std::to_string(i++) + "]", figure);
            return;
        }
        qm_::Real v = 0.0;
        try
        {
            v = x.cast<qm_::Real>();
        }
        catch (const py::cast_error &)
        {
            throw qm_::InvalidInput("SIMM parameters: '" + name + "' is not a number");
        }
        const std::string got = ", not " + std::string(py::str(x));
        if (figure == Figure::Positive && !(std::isfinite(v) && v > 0.0))
            throw qm_::InvalidInput("SIMM parameters: '" + name + "' must be finite and > 0" + got);
        if (figure == Figure::Correlation && !(v >= -1.0 && v <= 1.0))
            throw qm_::InvalidInput("SIMM parameters: '" + name + "' must be a correlation, in [-1, 1]" + got);
    }

    /// Every figure of the file can be computed with: a threshold or a ratio
    /// of 0 divides, a NaN goes through to the margin (#871). A figure's kind
    /// is that of the nearest key above it that says one.
    void check_figures(const py::dict &d, const std::string &path = {}, Figure inherited = Figure::None)
    {
        for (const auto &item : d)
        {
            const std::string key = py::str(item.first);
            const std::string name = path.empty() ? key : path + "." + key;
            const Figure own = figure_of(key), figure = own != Figure::None ? own : inherited;
            if (py::isinstance<py::dict>(item.second))
                check_figures(item.second.cast<py::dict>(), name, figure);
            else if (own != Figure::None ||
                     (figure != Figure::None && (key == "value" || key == "values" || key == "matrix")))
                check_figure(item.second, name, figure);
        }
    }

    py::dict node(const py::dict &d, const char *key)
    {
        if (!d.contains(key))
            throw qm_::InvalidInput(std::string("SIMM parameters: '") + key + "' is missing");
        return d[key].cast<py::dict>();
    }

    template <class T>
    T item(const py::dict &d, const char *key)
    {
        if (!d.contains(key))
            throw qm_::InvalidInput(std::string("SIMM parameters: '") + key + "' is missing");
        return d[key].cast<T>();
    }

    std::vector<qm_::Real> numbers(const py::dict &d, const char *key, std::size_t n)
    {
        auto v = item<std::vector<qm_::Real>>(d, key);
        if (v.size() != n)
            throw qm_::InvalidInput(std::string("SIMM parameters: '") + key + "' has " + std::to_string(v.size()) +
                                    " values, " + std::to_string(n) + " expected");
        return v;
    }

    std::vector<std::vector<qm_::Real>> symmetric(const py::dict &d, const std::string &what, std::size_t n,
                                                  bool unit_diagonal)
    {
        auto m = item<std::vector<std::vector<qm_::Real>>>(d, "matrix");
        bool good = m.size() == n;
        for (std::size_t i = 0; good && i < n; ++i)
        {
            good = m[i].size() == n && (!unit_diagonal || m[i][i] == 1.0);
            for (std::size_t j = 0; good && j < i; ++j)
                good = m[i][j] == m[j][i];
        }
        if (!good)
            throw qm_::InvalidInput("SIMM parameters: '" + what + "' is not a symmetric " + std::to_string(n) + " x " +
                                    std::to_string(n) + " matrix" + (unit_diagonal ? " with 1 on its diagonal" : ""));
        return m;
    }

    template <std::size_t N>
    std::array<std::array<qm_::Real, N>, N> fixed(const std::vector<std::vector<qm_::Real>> &m)
    {
        std::array<std::array<qm_::Real, N>, N> out{};
        for (std::size_t i = 0; i < N; ++i)
            std::copy(m[i].begin(), m[i].end(), out[i].begin());
        return out;
    }

    std::vector<qm_::Real> millions(std::vector<qm_::Real> v)
    {
        for (qm_::Real &x : v)
            x *= 1e6;
        return v;
    }

    /// A class that is not there has no bucket: its rows are refused.
    qm_::simm::BucketedParameters buckets_from(const py::dict &set, const char *name)
    {
        qm_::simm::BucketedParameters p{};
        p.historical_volatility_ratio = 1.0;
        if (!set.contains(name))
            return p;
        const auto d = set[name].cast<py::dict>();
        p.buckets = item<std::size_t>(d, "buckets");
        p.residual = item<bool>(d, "residual");
        const std::size_t n = p.buckets + (p.residual ? 1 : 0);
        p.risk_weight = numbers(node(d, "risk_weight"), "values", n);
        p.vega_risk_weight = numbers(node(d, "vega_risk_weight"), "values", n);
        p.delta_concentration_threshold =
            millions(numbers(node(d, "delta_concentration_threshold_usd_mm"), "values", n));
        p.vega_concentration_threshold =
            millions(numbers(node(d, "vega_concentration_threshold_usd_mm"), "values", n));
        p.same_name_correlation = d.contains("same_name_correlation")
                                      ? numbers(node(d, "same_name_correlation"), "values", n)
                                      : std::vector<qm_::Real>(n, 1.0);
        p.other_name_correlation = numbers(node(d, "other_name_correlation"), "values", n);
        p.bucket_correlation = symmetric(node(d, "bucket_correlation"), "bucket_correlation", p.buckets, true);
        if (d.contains("historical_volatility_ratio"))
            p.historical_volatility_ratio = item<qm_::Real>(node(d, "historical_volatility_ratio"), "value");
        return p;
    }

    qm_::simm::ParameterSet parameters_from(const py::dict &d)
    {
        namespace simm = qm_::simm;
        check_figures(d);
        const auto value = [](const py::dict &parent, const char *key)
        { return item<qm_::Real>(node(parent, key), "value"); };
        simm::ParameterSet out;
        out.version = item<std::string>(d, "version");
        out.effective_date = item<std::string>(d, "effective_date");

        // The vertices are those of every version (§14), and not read.
        const py::dict ir = node(d, "interest_rate");
        out.rates = simm::parameter_set().rates;
        out.rates.correlation =
            fixed<simm::vertices>(symmetric(node(ir, "correlation"), "correlation", simm::vertices, true));
        out.rates.vega_risk_weight = value(ir, "vega_risk_weight");
        out.rates.historical_volatility_ratio = value(ir, "historical_volatility_ratio");
        const py::dict groups = node(ir, "currency_groups");
        const std::array<const char *, simm::currency_groups> names = {"regular_well_traded", "regular_less_traded",
                                                                       "low_volatility", "high_volatility"};
        for (std::size_t g = 0; g < names.size(); ++g)
        {
            const py::dict group = node(groups, names[g]);
            const auto weights = numbers(group, "risk_weight", simm::vertices);
            simm::CurrencyParameters &p = out.rates.groups[g];
            std::copy(weights.begin(), weights.end(), p.risk_weight.begin());
            p.delta_concentration_threshold =
                1e6 * item<qm_::Real>(group, "delta_concentration_threshold_usd_mm_per_bp");
            p.vega_concentration_threshold = 1e6 * item<qm_::Real>(group, "vega_concentration_threshold_usd_mm");
            if (g < out.rates.currencies.size())
                out.rates.currencies[g] = item<std::vector<std::string>>(group, "currencies");
        }

        simm::PortfolioParameters p{};
        const py::dict r = node(d, "interest_rate_portfolio");
        p.rates = {value(r, "inflation_risk_weight"), value(r, "cross_currency_basis_risk_weight"),
                   value(r, "sub_curve_correlation"), value(r, "inflation_correlation"),
                   value(r, "cross_currency_basis_correlation"), value(r, "currency_correlation")};
        p.credit_qualifying = buckets_from(d, "credit_qualifying");
        if (p.credit_qualifying.buckets > 0)
        {
            const py::dict base = node(d, "base_correlation");
            p.base_correlation_risk_weight = value(base, "risk_weight");
            p.base_correlation_correlation = value(base, "correlation");
        }
        p.credit_non_qualifying = buckets_from(d, "credit_non_qualifying");
        p.equity = buckets_from(d, "equity");
        p.commodity = buckets_from(d, "commodity");
        const py::dict fx = node(d, "fx");
        const auto two = [&fx](const char *key)
        { return fixed<2>(symmetric(node(fx, key), key, 2, false)); };
        p.fx.high_volatility = item<std::vector<std::string>>(node(fx, "high_volatility"), "currencies");
        p.fx.risk_weight = two("risk_weight");
        p.fx.historical_volatility_ratio = value(fx, "historical_volatility_ratio");
        p.fx.vega_risk_weight = value(fx, "vega_risk_weight");
        p.fx.correlation = {two("correlation_regular_calculation_currency"),
                            two("correlation_high_calculation_currency")};
        p.fx.vega_correlation = value(fx, "vega_correlation");
        const py::dict categories = node(fx, "categories");
        p.fx.categories = {item<std::vector<std::string>>(categories, "category_1"),
                           item<std::vector<std::string>>(categories, "category_2")};
        const auto delta = millions(numbers(node(fx, "delta_concentration_threshold_usd_mm"), "values", 3));
        std::copy(delta.begin(), delta.end(), p.fx.delta_concentration_threshold.begin());
        const char *vega = "vega_concentration_threshold_usd_mm";
        p.fx.vega_concentration_threshold = fixed<3>(symmetric(node(fx, vega), vega, 3, false));
        for (auto &line : p.fx.vega_concentration_threshold)
            for (qm_::Real &x : line)
                x *= 1e6;
        const py::dict psi = node(d, "risk_class_correlation");
        const std::vector<std::string> order = {"interest_rate", "credit_qualifying", "credit_non_qualifying",
                                                "equity", "commodity", "fx"};
        if (item<std::vector<std::string>>(psi, "order") != order)
            throw qm_::InvalidInput("SIMM parameters: 'risk_class_correlation' is not in the library's order");
        p.risk_class_correlation =
            fixed<simm::risk_classes>(symmetric(psi, "risk_class_correlation", simm::risk_classes, true));
        out.portfolio = std::move(p);
        return out;
    }

    py::dict simm_margin_impl(const std::vector<py::dict> &rows, const std::string &calculation_currency,
                              const std::string &version, const std::string &side,
                              const std::optional<py::dict> &parameters)
    {
        namespace simm = qm_::simm;
        std::optional<simm::ParameterSet> given;
        if (parameters)
        {
            given = parameters_from(*parameters);
            if (given->version != version)
                throw qm_::InvalidInput("SIMM: version " + version + " is asked for, the parameters given are those of " +
                                        given->version);
        }
        std::vector<simm::CrifRecord> records;
        records.reserve(rows.size());
        for (const py::dict &row : rows)
            records.push_back(record_of(row, records.size() + 1));
        const simm::PortfolioMargin m = simm::portfolio_margin(
            records, calculation_currency, given ? *given : simm::parameter_set(version), simm::side_named(side));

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
          py::arg("version"), py::arg("side"), py::arg("parameters") = py::none(),
          "ISDA SIMM of a portfolio from its sensitivities: records are dicts with the columns "
          "ProductClass, RiskType, Qualifier, Bucket, Label1, Label2, Amount, AmountCurrency and "
          "AmountUSD (risk/simm_portfolio.hpp says what each risk type reads). Margins are in USD, by "
          "product class, risk class and margin type. The version of the methodology has to be named "
          "(simm_versions()), and so has the side: amounts are changes of value to the caller; 'collect' "
          "is the margin the caller receives, on the amounts as given, 'post' the margin it gives, on "
          "their opposites; the two differ by the curvature. Param_AddOnNotionalFactor is a percentage: "
          "5 is 5 %, 0.05 is 0.05 %. `parameters`: the figures of a version the library does not carry, "
          "in the layout of src/risk/simm_parameters/*.json; a risk class left out is refused.");
    m.def("simm_versions", &simm_versions_impl,
          "The versions of the ISDA SIMM methodology the library carries, oldest first: version, "
          "effective_date, calibration, source, every_risk_class (False: the rates of one currency "
          "only), default (what the xVA uses when none is named).");
}
