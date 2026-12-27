// Issue #692: the cost of the LSM pilot (ScriptedProduct::exercise_pilot),
// compiled and on the tree evaluator, and the prices it leads to.
//
//     build/qm_lsm_pilot_bench pilot [paths=20000] [reps=3] [tree=1]
//         The library's daily American put and call under Black-Scholes:
//         each pilot path through exercise_pilot, timed, with the heap
//         allocations it makes (a counting operator new), on the bytecode
//         and (tree=1) on the tree evaluator (ScriptSettings::bytecode =
//         false). Then fit_exercise_policy whole, timed. One thread.
//
//     build/qm_lsm_pilot_bench prices [pilot=2000] [paths=2000]
//         Every early-exercise script of the product library (daily and
//         weekly American put and call, chooser, compound, Bermudan
//         swaption) under Black-Scholes, local vol and Heston (Hull-White
//         for the swaption), bytecode and tree, seeds 1 to 3: the price, its
//         standard error and a hash of the fitted rule's bits, to 17 digits.
//         A cost change must leave every line of this output unchanged.
//
//     build/qm_lsm_pilot_bench regressors [paths=262144] [seeds=3]
//         Issue #782: the chooser and the compound of the library under
//         Heston (SPY's fit of issue #691) and SLV (the same with a skewed
//         leverage), decided on spot() and on spot(), vol(): the difference
//         of the two prices on the same Sobol points, and its error. Both
//         are lower bounds: the larger is the better rule.

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    std::atomic<std::uint64_t> g_allocations{0};
}

void *operator new(std::size_t n)
{
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void *p = std::malloc(n == 0 ? 1 : n))
        return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept
{
    std::free(p);
}
void operator delete(void *p, std::size_t) noexcept
{
    std::free(p);
}

using namespace quantModeling;

namespace
{
    std::string library(const std::string &name)
    {
        std::ifstream in(std::string(QM_SOURCE_DIR) + "/api/app/product_library/" + name);
        if (!in)
            throw std::runtime_error("cannot read " + name);
        std::stringstream s;
        s << in.rdbuf();
        return s.str();
    }

    std::string replace(std::string s, const std::string &from, const std::string &to)
    {
        const auto at = s.find(from);
        if (at == std::string::npos)
            throw std::runtime_error("no " + from);
        return s.replace(at, from.size(), to);
    }

    const ValuationContext &ctx()
    {
        static const ValuationContext c{Date::from_iso("2027-01-01")};
        return c;
    }

    scripting::ScriptModelSpec model_spec(const std::string &name)
    {
        scripting::ScriptModelSpec s;
        s.model = name;
        s.spot = 100.0;
        s.rate = 0.04;
        s.dividend = 0.02;
        s.vol = 0.25;
        if (name == "local_vol")
        {
            s.K_grid = {50, 75, 100, 125, 175};
            s.T_grid = {0.25, 0.5, 1.0, 2.0};
            for (const double k : s.K_grid)
                for (std::size_t t = 0; t < s.T_grid.size(); ++t)
                    s.sigma_loc_flat.push_back(0.22 + 0.15 * (100.0 - k) / 100.0 + 0.01 * static_cast<double>(t));
        }
        return s;
    }

    std::uint64_t rule_hash(const ScriptedProduct<Real> &product)
    {
        std::uint64_t h = 1469598103934665603ull;
        const auto mix = [&](double x)
        {
            std::uint64_t b;
            std::memcpy(&b, &x, sizeof b);
            h = (h ^ b) * 1099511628211ull;
        };
        for (const auto &[event, reg] : product.exercise_policy().by_event)
        {
            mix(static_cast<double>(event));
            for (const double x : reg.beta)
                mix(x);
            for (const double x : reg.mean)
                mix(x);
            for (const double x : reg.scale)
                mix(x);
            for (const double x : reg.lo)
                mix(x);
            for (const double x : reg.hi)
                mix(x);
        }
        return h;
    }

    ScriptSettings settings(bool bytecode)
    {
        ScriptSettings s;
        s.bytecode = bytecode;
        return s;
    }

    double seconds_since(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    int pilot(int paths, int reps, bool tree)
    {
        const std::pair<const char *, std::string> products[] = {{"american-put", library("american-put.qms")},
                                                                 {"american-call", library("american-call.qms")}};
        std::printf("%-14s %-8s %6s %12s %14s %12s\n", "product", "pilot", "paths", "pilot_s", "allocations",
                    "fit_s");
        for (const auto &[name, script] : products)
            for (const bool bytecode : {true, false})
            {
                if (!bytecode && !tree)
                    continue;
                for (int rep = 0; rep < reps; ++rep)
                {
                    ScriptedProduct<Real> product(script, ctx(), settings(bytecode));
                    auto model = scripting::make_script_model<Real>(model_spec("black_scholes"));
                    model->init(product.timeline(), product.defline());
                    const std::size_t dim = model->sim_dim();
                    Scenario<Real> path;
                    allocate_scenario(path, product.defline(), model->n_underlyings());
                    std::vector<double> gauss(std::max<std::size_t>(dim, 1));
                    PhiloxGaussianSource source(~std::uint64_t{1});
                    const auto state = product.make_pilot_state();
                    std::vector<ExercisePilotPath> out(static_cast<std::size_t>(paths));
                    double pilot_s = 0.0;
                    std::uint64_t allocations = 0;
                    for (int p = 0; p < paths; ++p)
                    {
                        source.set_path(static_cast<std::uint64_t>(p));
                        for (std::size_t d = 0; d < dim; ++d)
                            gauss[d] = source.next();
                        model->generate_path(std::span<const double>(gauss.data(), dim), path);
                        const std::uint64_t a0 = g_allocations.load(std::memory_order_relaxed);
                        const auto t0 = std::chrono::steady_clock::now();
                        out[static_cast<std::size_t>(p)] = product.exercise_pilot(path, *state);
                        pilot_s += seconds_since(t0);
                        allocations += g_allocations.load(std::memory_order_relaxed) - a0;
                    }
                    out.clear();
                    LsmSettings ls;
                    ls.pilot_paths = paths;
                    const auto t1 = std::chrono::steady_clock::now();
                    fit_exercise_policy(product, *model, paths, 1, ls);
                    const double fit_s = seconds_since(t1);
                    std::printf("%-14s %-8s %6d %12.3f %14llu %12.3f\n", name, bytecode ? "bytecode" : "tree", paths,
                                pilot_s, static_cast<unsigned long long>(allocations), fit_s);
                    std::fflush(stdout);
                }
            }
        return 0;
    }

    int prices(int pilot_paths, int paths)
    {
        const std::string put = library("american-put.qms"), call = library("american-call.qms");
        const std::pair<const char *, std::string> products[] = {
            {"american-put-daily", put},
            {"american-call-daily", call},
            {"american-put-weekly", replace(put, ", 1D, ", ", 1W, ")},
            {"american-call-weekly", replace(call, ", 1D, ", ", 1W, ")},
            {"chooser", library("chooser.qms")},
            {"compound", library("compound.qms")},
            {"bermudan-swaption", library("bermudan-swaption.qms")}};
        for (const auto &[name, script] : products)
        {
            const bool rates = std::string(name) == "bermudan-swaption";
            const std::vector<std::string> models =
                rates ? std::vector<std::string>{"hull_white"}
                      : std::vector<std::string>{"black_scholes", "local_vol", "heston"};
            for (const std::string &m : models)
                for (const bool bytecode : {true, false})
                    for (std::uint64_t seed = 1; seed <= 3; ++seed)
                    {
                        ScriptedProduct<Real> product(script, ctx(), settings(bytecode));
                        auto model = scripting::make_script_model<Real>(model_spec(m));
                        LsmSettings ls;
                        ls.pilot_paths = pilot_paths;
                        fit_exercise_policy(product, *model, paths, seed, ls);
                        PricingSettings s;
                        s.mc_paths = paths;
                        s.mc_seed = seed;
                        s.mc_device = ComputeDevice::Cpu;
                        const SimulationMCResult r = simulate_script(product, *model, s);
                        std::printf("%-21s %-13s %-8s seed %llu  npv %.17g  se %.17g  rule %016llx\n", name,
                                    m.c_str(), bytecode ? "bytecode" : "tree", static_cast<unsigned long long>(seed),
                                    r.npv(), r.std_error(), static_cast<unsigned long long>(rule_hash(product)));
                        std::fflush(stdout);
                    }
        }
        return 0;
    }

    int regressors(int paths, int seeds)
    {
        ThreadPool pool;
        pool.start(7);
        std::printf("%-9s %-7s %-6s %4s %12s %10s %10s\n", "product", "model", "strike", "seed", "spot", "vol - spot",
                    "se");
        for (const std::string product : {"chooser", "compound"})
            for (const std::string name : {"heston", "slv"})
                for (const char *strike : {"0.9", "1.0", "1.1"})
                    for (int seed = 1; seed <= seeds; ++seed)
                    {
                        scripting::ScriptModelSpec spec = model_spec(name);
                        spec.max_dt = 1.0 / 252.0;
                        spec.variance_scheme = mc::VarianceScheme::QE;
                        spec.heston = HestonParams{0.05592444, 3.27534265, 0.05943444, 1.19057180, -0.75353287};
                        if (name == "slv")
                        {
                            spec.K_grid = {50, 75, 100, 125, 175};
                            spec.T_grid = {0.25, 0.5, 1.0, 2.0};
                            for (const double k : spec.K_grid)
                                spec.leverage_flat.insert(spec.leverage_flat.end(), 4, 1.0 + 0.4 * (100.0 - k) / 100.0);
                        }
                        const std::string script =
                            replace(library(product + ".qms"), "strike = 1.0\n", std::string("strike = ") + strike + "\n");
                        const auto price = [&](const std::string &source)
                        {
                            ScriptedProduct<Real> p(source, ctx());
                            auto model = scripting::make_script_model<Real>(spec);
                            fit_exercise_policy(p, *model, 0, static_cast<std::uint64_t>(seed), {}, &pool);
                            PricingSettings s;
                            s.mc_paths = paths;
                            s.mc_seed = seed;
                            s.mc_sampler = SamplerKind::Sobol;
                            s.mc_device = ComputeDevice::Cpu;
                            return simulate_script(p, *model, s, &pool);
                        };
                        const std::string alone = "exercise(spot())", both = "exercise(spot(), vol())";
                        const bool has_vol = script.find(alone) == std::string::npos;
                        const auto a = price(has_vol ? replace(script, both, alone) : script);
                        const auto b = price(has_vol ? script : replace(script, alone, both));
                        const std::size_t B = a.replicates.size();
                        double mean = 0.0, sq = 0.0;
                        for (std::size_t r = 0; r < B; ++r)
                            mean += (b.replicates[r] - a.replicates[r]) / static_cast<double>(B);
                        for (std::size_t r = 0; r < B; ++r)
                            sq += std::pow(b.replicates[r] - a.replicates[r] - mean, 2);
                        std::printf("%-9s %-7s %-6s %4d %12.5f %10.5f %10.5f\n", product.c_str(), name.c_str(), strike,
                                    seed, a.npv(), mean, std::sqrt(sq / static_cast<double>(B * (B - 1))));
                        std::fflush(stdout);
                    }
        return 0;
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "pilot";
    if (mode == "pilot")
        return pilot(argc > 2 ? std::atoi(argv[2]) : 20000, argc > 3 ? std::atoi(argv[3]) : 3,
                     argc > 4 ? std::atoi(argv[4]) != 0 : true);
    if (mode == "prices")
        return prices(argc > 2 ? std::atoi(argv[2]) : 2000, argc > 3 ? std::atoi(argv[3]) : 2000);
    if (mode == "regressors")
        return regressors(argc > 2 ? std::atoi(argv[2]) : 262144, argc > 3 ? std::atoi(argv[3]) : 3);
    std::fprintf(stderr, "usage: qm_lsm_pilot_bench pilot|prices|regressors ...\n");
    return 2;
}
