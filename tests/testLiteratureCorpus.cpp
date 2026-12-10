// The literature reference corpus (blueprint/wp/34-literature-corpus.md): every
// case of tests/literature/*.yaml becomes one GoogleTest, so one ctest entry.
//
// A case pins a value a paper or a book publishes, with its provenance: the
// kbase document (`provenance.doc_key`, listed in tests/literature/sources.yaml),
// where in it (`locator`), what kind of value it is (`status`) and how it was
// checked after the table was read (`checked`). The tolerance is
// `abs + std_errors * (the engine's Monte-Carlo standard error)`, as in
// qmharness, which reads the same files.
//
// A case with `known_issue` that still misses is skipped with the issue in its
// message; one that now passes fails, so that the fix drops the flag.

#include <gtest/gtest.h>
#include <yaml-cpp/yaml.h>

#include "quantModeling/pricers/adapters/commodity.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iostream>
#include <iomanip>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        namespace fs = std::filesystem;

        const char *const kCorpusDir = QM_LITERATURE_DIR;

        // Statuses of the closed-form survey (AgenticEnv,
        // documents/research/closed-form-oracles/report.md). A QuantLib-internal
        // regression (QL-REG) or an unverified value (UNV) is no golden reference.
        const std::set<std::string> kGoldenStatuses{"IND", "HAUG", "ERRATUM", "RECOMP", "QL-HP"};
        const std::set<std::string> kChecks{"pdf", "text", "recomputed", "both"};

        struct LiteratureCase
        {
            std::string file;
            std::string id;
            std::string instrument;
            std::string model;
            std::string method;
            YAML::Node inputs;
            std::map<std::string, double> expected;
            std::map<std::string, double> tolerance;
            std::string doc_key;
            std::string locator;
            std::string known_issue;
            // Set when the case could not be read: the test then fails with it, so a
            // malformed file shows up as a red case instead of vanishing.
            std::string load_error;
        };

        // gtest prints a failing parameter; the id is enough, not its bytes.
        void PrintTo(const LiteratureCase &c, std::ostream *os)
        {
            *os << c.file << ": " << c.id;
        }

        std::string str(const YAML::Node &node, const char *key)
        {
            const YAML::Node v = node[key];
            if (!v || v.IsNull())
                return {};
            return v.as<std::string>();
        }

        std::map<std::string, double> numbers(const YAML::Node &node)
        {
            std::map<std::string, double> out;
            if (node && node.IsMap())
                for (const auto &kv : node)
                    out[kv.first.as<std::string>()] = kv.second.as<double>();
            return out;
        }

        std::set<std::string> load_sources(const fs::path &dir)
        {
            std::set<std::string> keys;
            const YAML::Node root = YAML::LoadFile((dir / "sources.yaml").string());
            for (const auto &entry : root["sources"])
                keys.insert(entry["doc_key"].as<std::string>());
            return keys;
        }

        std::string validate(const YAML::Node &node, const std::set<std::string> &sources)
        {
            if (str(node, "family") != "golden")
                return "family '" + str(node, "family") + "': only golden cases are run here";
            const YAML::Node prov = node["provenance"];
            if (!prov)
                return "no provenance block";
            const std::string doc_key = str(prov, "doc_key");
            if (sources.count(doc_key) == 0)
                return "provenance.doc_key '" + doc_key + "' is not in sources.yaml";
            if (str(prov, "locator").empty())
                return "provenance.locator is empty";
            if (kGoldenStatuses.count(str(prov, "status")) == 0)
                return "provenance.status '" + str(prov, "status") +
                       "' cannot back a golden value";
            if (kChecks.count(str(prov, "checked")) == 0)
                return "provenance.checked '" + str(prov, "checked") + "' is not one of " +
                       "pdf, text, recomputed, both";
            if (!node["expected"] || !node["expected"]["price"])
                return "no expected.price";
            return {};
        }

        std::vector<LiteratureCase> load_corpus()
        {
            std::vector<LiteratureCase> cases;
            const fs::path dir{kCorpusDir};
            std::set<std::string> sources;
            try
            {
                sources = load_sources(dir);
            }
            catch (const std::exception &e)
            {
                cases.push_back({"sources.yaml", "sources", {}, {}, {}, {}, {}, {}, {}, {}, {}, std::string("cannot read sources.yaml: ") + e.what()});
                return cases;
            }

            std::vector<fs::path> files;
            for (const auto &entry : fs::directory_iterator(dir))
                if (entry.path().extension() == ".yaml" && entry.path().filename() != "sources.yaml")
                    files.push_back(entry.path());
            std::sort(files.begin(), files.end());

            std::set<std::string> seen;
            for (const auto &path : files)
            {
                const std::string file = path.filename().string();
                YAML::Node root;
                try
                {
                    root = YAML::LoadFile(path.string());
                }
                catch (const std::exception &e)
                {
                    cases.push_back({file, file, {}, {}, {}, {}, {}, {}, {}, {}, {}, std::string("YAML error: ") + e.what()});
                    continue;
                }
                for (const auto &node : root)
                {
                    LiteratureCase c;
                    c.file = file;
                    c.id = str(node, "id");
                    try
                    {
                        c.load_error = validate(node, sources);
                        if (!seen.insert(c.id).second)
                            c.load_error = "duplicate id";
                        c.instrument = str(node, "instrument");
                        c.model = str(node, "model");
                        c.method = str(node, "method");
                        c.inputs = node["inputs"];
                        c.expected = numbers(node["expected"]);
                        c.tolerance = numbers(node["tolerance"]);
                        c.doc_key = str(node["provenance"], "doc_key");
                        c.locator = str(node["provenance"], "locator");
                        c.known_issue = str(node, "known_issue");
                    }
                    catch (const std::exception &e)
                    {
                        c.load_error = std::string("malformed case: ") + e.what();
                    }
                    cases.push_back(std::move(c));
                }
            }
            return cases;
        }

        // --- Inputs: a case names the fields of the library's input structs
        // (pricers/inputs.hpp), with qmharness's two aliases (`option_type`,
        // `maturity_years`) and enums by member name.

        template <class In>
        bool assign_market(In &in, const std::string &key, const YAML::Node &v)
        {
            if (key == "spot")
                in.spot = v.as<Real>();
            else if (key == "strike")
                in.strike = v.as<Real>();
            else if (key == "maturity" || key == "maturity_years")
                in.maturity = v.as<Real>();
            else if (key == "rate")
                in.rate = v.as<Real>();
            else if (key == "dividend")
                in.dividend = v.as<Real>();
            else if (key == "vol")
                in.vol = v.as<Real>();
            else if (key == "option_type")
            {
                const std::string type = v.as<std::string>();
                if (type != "call" && type != "put")
                    throw std::invalid_argument("option_type '" + type + "'");
                in.is_call = type == "call";
            }
            else
                return false;
            return true;
        }

        template <class E>
        E enum_member(const YAML::Node &v, const std::map<std::string, E> &members)
        {
            const std::string name = v.as<std::string>();
            const auto it = members.find(name);
            if (it == members.end())
                throw std::invalid_argument("unknown enum member '" + name + "'");
            return it->second;
        }

        bool assign(VanillaBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "n_paths")
                in.n_paths = v.as<int>();
            else if (k == "seed")
                in.seed = v.as<int>();
            else if (k == "tree_steps")
                in.tree_steps = v.as<int>();
            else if (k == "pde_space_steps")
                in.pde_space_steps = v.as<int>();
            else if (k == "pde_time_steps")
                in.pde_time_steps = v.as<int>();
            else
                return false;
            return true;
        }

        bool assign(AmericanVanillaBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "tree_steps")
                in.tree_steps = v.as<int>();
            else if (k == "pde_space_steps")
                in.pde_space_steps = v.as<int>();
            else if (k == "pde_time_steps")
                in.pde_time_steps = v.as<int>();
            else if (k == "n_paths")
                in.n_paths = v.as<int>();
            else if (k == "seed")
                in.seed = v.as<int>();
            else if (k == "exercise_per_year")
                in.exercise_per_year = v.as<int>();
            else if (k == "compute_greeks")
                in.compute_greeks = v.as<bool>();
            else
                return false;
            return true;
        }

        bool assign(BarrierBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "barrier_type")
                in.barrier_type = enum_member<BarrierType>(v, {{"UpAndIn", BarrierType::UpAndIn},
                                                               {"UpAndOut", BarrierType::UpAndOut},
                                                               {"DownAndIn", BarrierType::DownAndIn},
                                                               {"DownAndOut", BarrierType::DownAndOut}});
            else if (k == "barrier_level")
                in.barrier_level = v.as<Real>();
            else if (k == "rebate")
                in.rebate = v.as<Real>();
            else if (k == "n_steps")
                in.n_steps = v.as<int>();
            else if (k == "brownian_bridge")
                in.brownian_bridge = v.as<bool>();
            else if (k == "n_paths")
                in.n_paths = v.as<int>();
            else if (k == "seed")
                in.seed = v.as<int>();
            else if (k == "compute_greeks")
                in.compute_greeks = v.as<bool>();
            else if (k == "pde_space_steps")
                in.pde_space_steps = v.as<int>();
            else if (k == "pde_time_steps")
                in.pde_time_steps = v.as<int>();
            else
                return false;
            return true;
        }

        bool assign(DigitalBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "payoff_type")
                in.payoff_type = enum_member<DigitalPayoffType>(
                    v, {{"CashOrNothing", DigitalPayoffType::CashOrNothing},
                        {"AssetOrNothing", DigitalPayoffType::AssetOrNothing}});
            else if (k == "cash_amount")
                in.cash_amount = v.as<Real>();
            else if (k == "pde_space_steps")
                in.pde_space_steps = v.as<int>();
            else if (k == "pde_time_steps")
                in.pde_time_steps = v.as<int>();
            else
                return false;
            return true;
        }

        bool assign(AsianBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "average_type")
                in.average_type = enum_member<AsianAverageType>(
                    v, {{"Arithmetic", AsianAverageType::Arithmetic},
                        {"Geometric", AsianAverageType::Geometric}});
            else if (k == "n_paths")
                in.n_paths = v.as<int>();
            else if (k == "seed")
                in.seed = v.as<int>();
            else if (k == "compute_greeks")
                in.compute_greeks = v.as<bool>();
            else
                return false;
            return true;
        }

        bool assign(LookbackBSInput &in, const std::string &k, const YAML::Node &v)
        {
            if (assign_market(in, k, v))
                return true;
            if (k == "style")
                in.style = enum_member<LookbackStyle>(
                    v, {{"FixedStrike", LookbackStyle::FixedStrike},
                        {"FloatingStrike", LookbackStyle::FloatingStrike}});
            else if (k == "extremum")
                in.extremum = enum_member<LookbackExtremum>(
                    v, {{"Minimum", LookbackExtremum::Minimum},
                        {"Maximum", LookbackExtremum::Maximum}});
            else if (k == "n_steps")
                in.n_steps = v.as<int>();
            else if (k == "n_paths")
                in.n_paths = v.as<int>();
            else if (k == "seed")
                in.seed = v.as<int>();
            else if (k == "compute_greeks")
                in.compute_greeks = v.as<bool>();
            else
                return false;
            return true;
        }

        template <class In>
        PricingResult price_through_registry(InstrumentKind instrument, EngineKind engine,
                                             const YAML::Node &inputs)
        {
            In in{};
            for (const char *required : {"spot", "strike", "rate", "vol", "option_type"})
                if (!inputs[required])
                    throw std::invalid_argument(std::string("missing input '") + required + "'");
            if (!inputs["maturity"] && !inputs["maturity_years"])
                throw std::invalid_argument("missing input 'maturity_years'");
            for (const auto &kv : inputs)
            {
                const std::string key = kv.first.as<std::string>();
                if (!assign(in, key, kv.second))
                    throw std::invalid_argument("unknown input '" + key + "'");
            }
            return default_registry().price(
                PricingRequest{instrument, ModelKind::BlackScholes, engine, PricingInput{in}});
        }

        // FX and commodity inputs name their rates differently from the equity
        // ones (lot 12); everything else is shared.
        template <class In>
        void read_inputs(In &in, const YAML::Node &inputs, const std::vector<std::string> &required,
                         const std::function<bool(In &, const std::string &, const YAML::Node &)> &extra)
        {
            for (const auto &name : required)
                if (!inputs[name])
                    throw std::invalid_argument("missing input '" + name + "'");
            for (const auto &kv : inputs)
            {
                const std::string key = kv.first.as<std::string>();
                if (key == "spot")
                    in.spot = kv.second.as<Real>();
                else if (key == "strike")
                    in.strike = kv.second.as<Real>();
                else if (key == "maturity" || key == "maturity_years")
                    in.maturity = kv.second.as<Real>();
                else if (key == "vol")
                    in.vol = kv.second.as<Real>();
                else if (key == "option_type")
                {
                    const std::string type = kv.second.as<std::string>();
                    if (type != "call" && type != "put")
                        throw std::invalid_argument("option_type '" + type + "'");
                    in.is_call = type == "call";
                }
                else if (!extra(in, key, kv.second))
                    throw std::invalid_argument("unknown input '" + key + "'");
            }
        }

        PricingResult price_fx_option(const YAML::Node &inputs)
        {
            FXOptionInput in{};
            read_inputs<FXOptionInput>(
                in, inputs, {"spot", "strike", "rate_domestic", "rate_foreign", "vol", "maturity_years", "option_type"},
                [](FXOptionInput &x, const std::string &k, const YAML::Node &v)
                {
                    if (k == "rate_domestic")
                        x.rate_domestic = v.as<Real>();
                    else if (k == "rate_foreign")
                        x.rate_foreign = v.as<Real>();
                    else
                        return false;
                    return true;
                });
            return price_fx_option_analytic(in);
        }

        PricingResult price_commodity_option(const YAML::Node &inputs)
        {
            CommodityOptionInput in{};
            read_inputs<CommodityOptionInput>(
                in, inputs, {"spot", "strike", "rate", "vol", "maturity_years", "option_type"},
                [](CommodityOptionInput &x, const std::string &k, const YAML::Node &v)
                {
                    if (k == "rate")
                        x.rate = v.as<Real>();
                    else if (k == "storage_cost")
                        x.storage_cost = v.as<Real>();
                    else if (k == "convenience_yield")
                        x.convenience_yield = v.as<Real>();
                    else
                        return false;
                    return true;
                });
            return price_commodity_option_analytic(in);
        }

        using Pricer = std::function<PricingResult(const YAML::Node &)>;

        // (instrument, model, method) as the cases name them -- qmharness's names
        // (AgenticEnv configs/qmharness.yaml) -- to a library entry point. Each
        // lot of WP 34 adds the entries of its domain.
        const std::map<std::string, Pricer> &dispatch()
        {
            using IK = InstrumentKind;
            using EK = EngineKind;
            static const std::map<std::string, Pricer> table{
                {"EquityEuropeanOption/black_scholes/analytic",
                 [](const YAML::Node &n)
                 { return price_through_registry<VanillaBSInput>(IK::EquityVanillaOption, EK::Analytic, n); }},
                {"EquityEuropeanOption/black_scholes/monte_carlo",
                 [](const YAML::Node &n)
                 { return price_through_registry<VanillaBSInput>(IK::EquityVanillaOption, EK::MonteCarlo, n); }},
                {"EquityEuropeanOption/black_scholes/binomial",
                 [](const YAML::Node &n)
                 { return price_through_registry<VanillaBSInput>(IK::EquityVanillaOption, EK::BinomialTree, n); }},
                {"EquityEuropeanOption/black_scholes/trinomial",
                 [](const YAML::Node &n)
                 { return price_through_registry<VanillaBSInput>(IK::EquityVanillaOption, EK::TrinomialTree, n); }},
                {"EquityEuropeanOption/black_scholes/pde",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<VanillaBSInput>(IK::EquityVanillaOption,
                                                                   EK::PDEFiniteDifference, n);
                 }},
                {"EquityAmericanOption/black_scholes/binomial",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<AmericanVanillaBSInput>(IK::EquityAmericanVanillaOption,
                                                                           EK::BinomialTree, n);
                 }},
                {"EquityAmericanOption/black_scholes/trinomial",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<AmericanVanillaBSInput>(IK::EquityAmericanVanillaOption,
                                                                           EK::TrinomialTree, n);
                 }},
                {"EquityAmericanOption/black_scholes/monte_carlo",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<AmericanVanillaBSInput>(IK::EquityAmericanVanillaOption,
                                                                           EK::MonteCarlo, n);
                 }},
                {"EquityAmericanOption/black_scholes/pde",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<AmericanVanillaBSInput>(IK::EquityAmericanVanillaOption,
                                                                           EK::PDEFiniteDifference, n);
                 }},
                {"EquityBarrierOption/black_scholes/analytic",
                 [](const YAML::Node &n)
                 { return price_through_registry<BarrierBSInput>(IK::EquityBarrierOption, EK::Analytic, n); }},
                {"EquityBarrierOption/black_scholes/monte_carlo",
                 [](const YAML::Node &n)
                 { return price_through_registry<BarrierBSInput>(IK::EquityBarrierOption, EK::MonteCarlo, n); }},
                {"EquityBarrierOption/black_scholes/pde",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<BarrierBSInput>(IK::EquityBarrierOption,
                                                                   EK::PDEFiniteDifference, n);
                 }},
                {"EquityDigitalOption/black_scholes/analytic",
                 [](const YAML::Node &n)
                 { return price_through_registry<DigitalBSInput>(IK::EquityDigitalOption, EK::Analytic, n); }},
                {"EquityDigitalOption/black_scholes/pde",
                 [](const YAML::Node &n)
                 {
                     return price_through_registry<DigitalBSInput>(IK::EquityDigitalOption,
                                                                   EK::PDEFiniteDifference, n);
                 }},
                {"EquityAsianOption/black_scholes/analytic",
                 [](const YAML::Node &n)
                 { return price_through_registry<AsianBSInput>(IK::EquityAsianOption, EK::Analytic, n); }},
                {"EquityAsianOption/black_scholes/monte_carlo",
                 [](const YAML::Node &n)
                 { return price_through_registry<AsianBSInput>(IK::EquityAsianOption, EK::MonteCarlo, n); }},
                {"EquityLookbackOption/black_scholes/monte_carlo",
                 [](const YAML::Node &n)
                 { return price_through_registry<LookbackBSInput>(IK::EquityLookbackOption, EK::MonteCarlo, n); }},
                {"FXOption/garman_kohlhagen/analytic", price_fx_option},
                {"CommodityOption/black76/analytic", price_commodity_option},
            };
            return table;
        }

        // The other keys of `expected` a case may pin besides the price.
        bool observed_value(const PricingResult &r, const std::string &key, double &out)
        {
            const std::map<std::string, std::optional<Real>> greeks{
                {"delta", r.greeks.delta}, {"gamma", r.greeks.gamma}, {"vega", r.greeks.vega}, {"theta", r.greeks.theta}, {"rho", r.greeks.rho}};
            const auto it = greeks.find(key);
            if (it == greeks.end() || !it->second)
                return false;
            out = *it->second;
            return true;
        }

        // Every way the case misses its references; empty when it passes.
        std::vector<std::string> misses(const LiteratureCase &c, const PricingResult &r)
        {
            std::vector<std::string> out;
            std::ostringstream msg;
            msg.precision(10);
            const auto tol_of = [&](const std::string &key, double default_abs)
            {
                const auto it = c.tolerance.find(key);
                return it == c.tolerance.end() ? default_abs : it->second;
            };
            const double k = tol_of("std_errors", 0.0);
            const double tol = tol_of("abs", 1.0e-8) + k * r.mc_std_error;
            const double want = c.expected.at("price");
            if (!(std::abs(r.npv - want) <= tol))
            {
                msg << "price " << r.npv << ", expected " << want << " +- " << tol;
                if (r.mc_std_error > 0.0)
                    msg << " (" << std::abs(r.npv - want) / r.mc_std_error << " standard errors)";
                out.push_back(msg.str());
            }
            for (const auto &[key, value] : c.expected)
            {
                if (key == "price")
                    continue;
                const auto tk = c.tolerance.find(key);
                double got = 0.0;
                if (tk == c.tolerance.end())
                    out.push_back("expects '" + key + "' without a tolerance for it");
                else if (!observed_value(r, key, got))
                    out.push_back("'" + key + "' not returned by the engine");
                else if (!(std::abs(got - value) <= tk->second))
                {
                    std::ostringstream m;
                    m.precision(10);
                    m << key << " " << got << ", expected " << value << " +- " << tk->second;
                    out.push_back(m.str());
                }
            }
            return out;
        }

        // How much of its tolerance the case uses, in the JUnit XML and the log:
        // a case that passes only through a wide band must show it (WP 34 §6).
        void record_margin(const LiteratureCase &c, const PricingResult &r)
        {
            const auto tol_of = [&](const std::string &key, double default_abs)
            {
                const auto it = c.tolerance.find(key);
                return it == c.tolerance.end() ? default_abs : it->second;
            };
            const double want = c.expected.at("price");
            const double err = std::abs(r.npv - want);
            const double tol = tol_of("abs", 1.0e-8) + tol_of("std_errors", 0.0) * r.mc_std_error;
            ::testing::Test::RecordProperty("observed", std::to_string(r.npv));
            ::testing::Test::RecordProperty("error", std::to_string(err));
            ::testing::Test::RecordProperty("tolerance", std::to_string(tol));
            ::testing::Test::RecordProperty("mc_std_error", std::to_string(r.mc_std_error));
            std::ostringstream line;
            line.precision(4);
            line << "[margin] " << c.id << " observed=" << std::setprecision(10) << r.npv << " expected=" << want
                 << std::setprecision(3) << " error=" << err << " tolerance=" << tol
                 << " used=" << (tol > 0.0 ? err / tol : 0.0) << " mc_std_error=" << r.mc_std_error;
            std::cout << line.str() << "\n";
        }

        class LiteratureCorpus : public ::testing::TestWithParam<LiteratureCase>
        {
        };

        TEST_P(LiteratureCorpus, MatchesPublishedValue)
        {
            const LiteratureCase &c = GetParam();
            ASSERT_TRUE(c.load_error.empty()) << c.file << ": " << c.id << ": " << c.load_error;

            const std::string key = c.instrument + "/" + c.model + "/" + c.method;
            const auto it = dispatch().find(key);
            ASSERT_NE(it, dispatch().end()) << c.file << ": no library entry point for " << key;

            PricingResult result;
            try
            {
                result = it->second(c.inputs);
            }
            catch (const std::exception &e)
            {
                FAIL() << c.file << ": " << c.id << ": " << e.what();
            }

            record_margin(c, result);
            const std::vector<std::string> off = misses(c, result);
            std::string joined;
            for (const auto &m : off)
                joined += (joined.empty() ? "" : "; ") + m;
            const std::string where = c.doc_key + ", " + c.locator;

            if (!c.known_issue.empty())
            {
                if (off.empty())
                    FAIL() << c.id << " passes now: if " << c.known_issue
                           << " is fixed, drop `known_issue` from the case (" << c.file << ")";
                GTEST_SKIP() << "known issue " << c.known_issue << ": " << joined;
            }
            EXPECT_TRUE(off.empty()) << c.id << " (" << where << "): " << joined;
        }

        std::string case_name(const ::testing::TestParamInfo<LiteratureCase> &info)
        {
            std::string name = info.param.id.empty() ? "case" + std::to_string(info.index)
                                                     : info.param.id;
            std::replace_if(
                name.begin(), name.end(), [](unsigned char ch)
                { return !std::isalnum(ch); }, '_');
            return name;
        }

        INSTANTIATE_TEST_SUITE_P(Literature, LiteratureCorpus, ::testing::ValuesIn(load_corpus()),
                                 case_name);

        // The ids must stay unique and the corpus non-empty: an empty list would
        // instantiate no test at all, and CI would report green on nothing.
        TEST(LiteratureCorpusFiles, LoadsAtLeastOneCase)
        {
            EXPECT_FALSE(load_corpus().empty());
        }
    } // namespace
} // namespace quantModeling
