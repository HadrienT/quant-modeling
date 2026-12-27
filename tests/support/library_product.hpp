#ifndef QM_TESTS_SUPPORT_LIBRARY_PRODUCT_HPP
#define QM_TESTS_SUPPORT_LIBRARY_PRODUCT_HPP

// The product library's templates in the C++ tests (blueprint WP 36, lot 6):
// the payoffs the site prices, read from api/app/product_library, either at
// their default terms and dates or rendered on a term sheet by the site's own
// renderer (api/app/product_templates.py). The rendered term sheets are in
// tests/library_cases/rendered.json, written by scripts/gen_library_cases.py
// from tests/library_cases/cases.json; a pytest checks that it is current.
// A test prices a payoff only through these: no payoff is written in C++.

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantModeling::library_test
{
    /// A template's script at its default terms and dates.
    inline std::string template_source(const std::string &slug)
    {
        const std::filesystem::path path = std::filesystem::path(QM_PRODUCT_LIBRARY_DIR) / (slug + ".qms");
        std::ifstream in(path);
        if (!in)
            throw std::runtime_error("no library template " + path.string());
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    /// One term sheet of cases.json, as the site renders it.
    struct RenderedCase
    {
        std::string product;
        Date valuation;
        std::string script;
    };

    /// A copy: a reference into the static table would read as dangling to
    /// GCC's -Wdangling-reference at every call on a temporary id.
    inline RenderedCase rendered(const std::string &id)
    {
        static const std::map<std::string, RenderedCase> cases = []
        {
            const std::filesystem::path path = std::filesystem::path(QM_LIBRARY_CASES_DIR) / "rendered.json";
            const YAML::Node root = YAML::LoadFile(path.string());
            std::map<std::string, RenderedCase> out;
            for (const auto &entry : root)
            {
                const YAML::Node c = entry.second;
                out.emplace(entry.first.as<std::string>(),
                            RenderedCase{c["product"].as<std::string>(),
                                         Date::from_iso(c["valuation_date"].as<std::string>()),
                                         c["script"].as<std::string>()});
            }
            return out;
        }();
        const auto it = cases.find(id);
        if (it == cases.end())
            throw std::runtime_error("no rendered library case '" + id +
                                     "': add it to tests/library_cases/cases.json and run "
                                     "scripts/gen_library_cases.py");
        return it->second;
    }

    /// A product started today, as the site prices it
    /// (api/app/pricing_service._fix_past): its first event, on the valuation
    /// date, fixed on the model's spot(s).
    inline std::map<Date, std::vector<double>> fixed_today(Date valuation, const scripting::ScriptModelSpec &spec)
    {
        return {{valuation, spec.spots.empty() ? std::vector<double>{spec.spot} : spec.spots}};
    }

    /// The year fractions (ACT/365F from `valuation`) of the script's event
    /// dates, in order, the valuation date's (0) first: the fixings an
    /// oracle prices on.
    inline std::vector<double> event_times(const std::string &script, Date valuation)
    {
        const ValuationContext ctx{valuation};
        const scripting::ScriptModelSpec any = []
        { scripting::ScriptModelSpec s; s.spot = 100.0; s.spots.assign(8, 100.0); return s; }();
        std::vector<double> t = ScriptedProduct<Real>(script, ctx, {}, fixed_today(valuation, any)).timeline();
        t.insert(t.begin(), 0.0);
        return t;
    }

    /// The script under a model, by the generic Monte-Carlo engine.
    inline SimulationMCResult price(const std::string &script, Date valuation, const scripting::ScriptModelSpec &spec,
                                    const PricingSettings &settings, const ScriptSettings &script_settings = {})
    {
        const ValuationContext ctx{valuation};
        const ScriptedProduct<Real> product(script, ctx, script_settings, fixed_today(valuation, spec));
        auto model = scripting::make_script_model<Real>(spec);
        return simulate_script(product, *model, settings);
    }

    inline SimulationMCResult price(const RenderedCase &c, const scripting::ScriptModelSpec &spec,
                                    const PricingSettings &settings, const ScriptSettings &script_settings = {})
    {
        return price(c.script, c.valuation, spec, settings, script_settings);
    }

    /// A rendered case on the script route (price_by_script), the path the
    /// site's scripted products take: its bias estimate, its greeks, its
    /// early-exercise rule. The first event is fixed on the spec's spot (the
    /// bumped runs move the paths, not the strike). The dates are the term
    /// sheet's: the route's theta bumps get the same script, so its theta is
    /// not the product's.
    inline ScriptRoute route(const RenderedCase &c, const scripting::ScriptModelSpec &spec)
    {
        ScriptRoute r;
        r.valuation = c.valuation;
        r.calendar_days = true;
        r.model = spec;
        r.historical_fixings = fixed_today(c.valuation, spec);
        r.name = c.product;
        const std::string script = c.script;
        r.script = [script](const scripting::ScriptModelSpec &, int)
        { return script; };
        return r;
    }

    /// The year fraction of the case's last date.
    inline double maturity(const RenderedCase &c)
    {
        return event_times(c.script, c.valuation).back();
    }

    /// Black-Scholes at a flat vol, typed.
    inline scripting::ScriptModelSpec black_scholes(double spot, double rate, double dividend, double vol)
    {
        scripting::ScriptModelSpec s;
        s.model = "black_scholes";
        s.spot = spot;
        s.rate = rate;
        s.dividend = dividend;
        s.vol = vol;
        return s;
    }

    /// Settings of a test pricing: `paths` paths, `seed`, the CPU.
    inline PricingSettings paths(int n, int seed = 1)
    {
        PricingSettings s;
        s.mc_paths = n;
        s.mc_seed = seed;
        return s;
    }

    /// The price of a result (the first label).
    inline double npv(const SimulationMCResult &r)
    {
        return r.values.at(0);
    }
    inline double std_error(const SimulationMCResult &r)
    {
        return r.std_errors.at(0);
    }
} // namespace quantModeling::library_test

#endif
