// The Pricing page's default request of a product on several underlyings
// under model 'auto' (issue #615): local vol on three Dupire surfaces, the
// adjoint risks on the CPU tape (the fallback without a GPU) or, in mode
// `gpu`, on the GPU's per-path adjoint (#644).
//
// The himalaya of the product library, three underlyings, each on a
// 100 x 50 Dupire grid (market_snapshot.py's N_STRIKES x N_MATURITIES; since
// #880 an eSSVI grid adds strikes below the quotes, up to 199 in all) shaped like an SSVI surface's local vol (skewed, smile, term structure),
// 252 steps a year, Sobol RQMC + Brownian bridge (the API's default
// sampler), simulate_aad on `threads` threads (the production container has
// two cores: run it under `taskset -c a,b`). Median of `reps` timed runs
// after a warm-up.
//
//   build/qm_multi_asset_lv_bench [product=himalaya] [paths=20000] [threads=2] [reps=3]
//                                 [mode=aad|price|profile|gpu] [budget_ms=0] [eps=0]
//
// `product` is a library script on 2 to 4 underlyings (its "# underlyings:"
// line), its dates as written in the .qms. `profile` splits one thread's
// adjoint run into its phases (path generation on the tape, the payoff,
// the backward sweep to the mark, the sweep to the parameters) and counts
// the tape's nodes per path. `gpu` runs the same request on the GPU's
// per-path adjoint (#644; `threads` unused). `budget_ms` > 0 makes it a gate: the exit
// status is 1 when the median exceeds it (scripts/page_budget.py). `eps` > 0
// smooths the script's comparisons at that half-width (fuzzy, in the units
// they compare: a performance for these products) in modes aad, profile and
// gpu: the greeks run the Price page makes for a product with `# eps:`
// (#721); `price` stays the unsmoothed run that prices it.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

namespace qm = quantModeling;

namespace
{
    std::string read_script(const std::string &name)
    {
        std::ifstream in(std::filesystem::path(QM_PRODUCT_LIBRARY_DIR) / (name + ".qms"));
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    /// A Dupire grid shaped like an SSVI surface's local vol: strikes
    /// log-spaced over [0.25, 3] x spot, maturities over [0.02, 5] years,
    /// an at-the-money term structure, a skew flattening in sqrt(T), a
    /// smile, floored.
    void surface(double spot, double atm, double skew, qm::scripting::ScriptModelSpec &s)
    {
        constexpr int nK = 100, nT = 50;
        std::vector<double> K(nK), T(nT), v;
        for (int i = 0; i < nK; ++i)
            K[i] = spot * std::exp(std::log(0.25) + (std::log(3.0) - std::log(0.25)) * i / (nK - 1));
        for (int j = 0; j < nT; ++j)
            T[j] = 0.02 + (5.0 - 0.02) * std::pow(static_cast<double>(j) / (nT - 1), 1.5);
        for (int i = 0; i < nK; ++i)
            for (int j = 0; j < nT; ++j)
            {
                const double k = std::log(K[i] / spot) / std::sqrt(std::max(T[j], 0.05));
                const double a = atm * (1.0 + 0.15 * std::exp(-T[j] / 0.5));
                v.push_back(std::max(0.05, a * (1.0 - skew * k + 0.35 * k * k / (1.0 + std::abs(k)))));
            }
        s.K_grids.push_back(K);
        s.T_grids.push_back(T);
        s.sigma_loc_flats.push_back(v);
    }

    /// n underlyings (2 to 4), each on its own surface, correlations
    /// 0.5 to 0.65.
    qm::scripting::ScriptModelSpec spec(std::size_t n)
    {
        const double spots[4] = {230.0, 420.0, 170.0, 190.0}, divs[4] = {0.005, 0.008, 0.0, 0.0};
        const double atm[4] = {0.27, 0.23, 0.30, 0.33}, skew[4] = {0.30, 0.25, 0.28, 0.26};
        qm::scripting::ScriptModelSpec s;
        s.model = "local_vol";
        s.rate = 0.04;
        s.max_dt = 1.0 / 252.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            s.spots.push_back(spots[i]);
            s.dividends.push_back(divs[i]);
            surface(spots[i], atm[i], skew[i], s);
            for (std::size_t j = 0; j < n; ++j)
                s.correlation.push_back(i == j ? 1.0 : 0.5 + 0.05 * static_cast<double>((i + j) % 4));
        }
        return s;
    }

    std::size_t underlyings(const std::string &script)
    {
        const auto at = script.find("# underlyings:");
        return at == std::string::npos ? 1 : static_cast<std::size_t>(std::atoi(script.c_str() + at + 14));
    }

    double ms_since(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    template <class F>
    double median_ms(int reps, F &&f)
    {
        f(); // warm-up
        std::vector<double> ms;
        for (int k = 0; k < reps; ++k)
        {
            const auto t0 = std::chrono::steady_clock::now();
            f();
            ms.push_back(ms_since(t0));
        }
        std::sort(ms.begin(), ms.end());
        return ms[ms.size() / 2];
    }

    /// One thread's adjoint run split into its phases, Philox paths.
    void profile(const qm::ScriptedProduct<qm::aad::Number> &product, qm::ISimulationModel<qm::aad::Number> &model,
                 std::size_t paths)
    {
        using qm::aad::Number;
        qm::aad::Tape &tape = *Number::tape;
        tape.rewind();
        model.put_parameters_on_tape();
        model.init(product.timeline(), product.defline());
        tape.mark();
        qm::Scenario<Number> path;
        qm::allocate_scenario(path, product.defline(), model.n_underlyings());
        std::vector<Number> payoffs(product.payoff_labels().size());
        std::vector<double> gauss(model.sim_dim());
        double t_draw = 0, t_gen = 0, t_pay = 0, t_back = 0, t_mark = 0;
        std::size_t nodes = 0;
        for (std::size_t p = 0; p < paths; ++p)
        {
            tape.rewind_to_mark();
            auto t0 = std::chrono::steady_clock::now();
            for (std::size_t d = 0; d < gauss.size(); ++d)
                gauss[d] = qm::inverse_normal_cdf(qm::philox_uniform(1, p, static_cast<std::uint32_t>(d)));
            t_draw += ms_since(t0);
            t0 = std::chrono::steady_clock::now();
            model.generate_path(gauss, path);
            t_gen += ms_since(t0);
            t0 = std::chrono::steady_clock::now();
            product.payoffs(path, payoffs);
            Number result = payoffs.front();
            t_pay += ms_since(t0);
            if (p == 0)
                for (auto it = tape.mark_it(); it != tape.end(); ++it)
                    ++nodes;
            t0 = std::chrono::steady_clock::now();
            result.propagate_to_mark();
            t_back += ms_since(t0);
            if ((p + 1) % 64 == 0)
            {
                t0 = std::chrono::steady_clock::now();
                Number::propagate_mark_to_start();
                tape.reset_adjoints_before_mark();
                t_mark += ms_since(t0);
            }
        }
        tape.clear();
        const double total = t_draw + t_gen + t_pay + t_back + t_mark;
        std::printf("one thread, %zu Philox paths, %zu tape nodes a path (%zu steps x %zu assets)\n", paths, nodes,
                    model.sim_timeline().size(), model.n_underlyings());
        std::printf("  draws          %9.1f ms  %5.1f %%\n", t_draw, 100 * t_draw / total);
        std::printf("  generate_path  %9.1f ms  %5.1f %%\n", t_gen, 100 * t_gen / total);
        std::printf("  payoff         %9.1f ms  %5.1f %%\n", t_pay, 100 * t_pay / total);
        std::printf("  sweep to mark  %9.1f ms  %5.1f %%\n", t_back, 100 * t_back / total);
        std::printf("  mark -> params %9.1f ms  %5.1f %%\n", t_mark, 100 * t_mark / total);
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string name = argc > 1 ? argv[1] : "himalaya";
    const std::size_t paths = argc > 2 ? static_cast<std::size_t>(std::atol(argv[2])) : 20000;
    const std::size_t threads = argc > 3 ? static_cast<std::size_t>(std::atol(argv[3])) : 2;
    const int reps = argc > 4 ? std::atoi(argv[4]) : 3;
    const std::string mode = argc > 5 ? argv[5] : "aad";
    const double budget_ms = argc > 6 ? std::atof(argv[6]) : 0.0;
    const double eps = argc > 7 ? std::atof(argv[7]) : 0.0;
    qm::ScriptSettings smoothed;
    if (eps > 0.0)
    {
        smoothed.fuzzy = true;
        smoothed.default_eps = eps;
    }

    const qm::ValuationContext ctx{qm::Date::from_iso("2026-12-14")};
    const std::string script = read_script(name);
    const std::size_t n = underlyings(script);
    if (script.empty() || n < 2 || n > 4)
    {
        std::fprintf(stderr, "%s: not a library script on 2 to 4 underlyings\n", name.c_str());
        return 2;
    }
    const qm::scripting::ScriptModelSpec s = spec(n);

    if (mode == "profile")
    {
        const qm::ScriptedProduct<qm::aad::Number> product(script, ctx, smoothed);
        auto model = qm::scripting::make_script_model<qm::aad::Number>(s);
        profile(product, *model, paths);
        return 0;
    }
    if (mode == "price")
    {
        const qm::ScriptedProduct<qm::Real> product(script, ctx);
        auto model = qm::scripting::make_script_model<qm::Real>(s);
        qm::PricingSettings ps;
        ps.mc_paths = static_cast<int>(paths);
        ps.mc_seed = 1;
        ps.mc_rng = qm::RngKind::Philox;
        ps.mc_sampler = qm::SamplerKind::Sobol;
        ps.mc_device = qm::ComputeDevice::Cpu;
        qm::ThreadPool pool;
        if (threads > 1)
            pool.start_on_demand(threads - 1);
        double npv = 0.0;
        const double ms = median_ms(reps, [&]
                                    { npv = qm::simulate_script(product, *model, ps, threads > 1 ? &pool : nullptr).npv(); });
        std::printf("%s price  %zu paths, %zu threads: %.0f ms (median of %d)  npv %.17g\n", name.c_str(), paths,
                    threads, ms, reps, npv);
        return budget_ms > 0.0 && ms > budget_ms ? 1 : 0;
    }

    if (mode == "gpu")
    {
        // The same request on the GPU's per-path adjoint (#644): the first
        // run compiles the kernel (or reads it from the cache), the median
        // is of the runs after it.
        const qm::ScriptedProduct<qm::Real> product(script, ctx, smoothed);
        auto model = qm::scripting::make_script_model<qm::Real>(s);
        std::optional<qm::AADSimulResults> res;
        std::string why;
        const auto t0 = std::chrono::steady_clock::now();
        res = qm::simulate_script_aad_gpu(product, *model, paths, 1, why, qm::SamplerKind::Sobol);
        const double first = ms_since(t0);
        if (!res)
        {
            std::fprintf(stderr, "not on the GPU: %s\n", why.c_str());
            return 2;
        }
        const double ms = median_ms(reps, [&]
                                    { res = qm::simulate_script_aad_gpu(product, *model, paths, 1, why,
                                                                        qm::SamplerKind::Sobol); });
        std::printf("%s gpu  %lld paths: %.0f ms (median of %d; first run %.0f ms)  %s\n", name.c_str(), res->n_paths,
                    ms, reps, first, res->diagnostics.c_str());
        std::printf("price %.17g +- %.3g\n", res->price, res->price_std_error);
        double sum_vega = 0.0;
        for (std::size_t j = 0; j < res->risks.size(); ++j)
            if (res->risk_labels[j].rfind("lvol", 0) == 0)
                sum_vega += res->risks[j];
        for (std::size_t j = 0; j < res->risks.size() && j < 7; ++j)
            std::printf("  %-10s %.17g\n", res->risk_labels[j].c_str(), res->risks[j]);
        std::printf("  sum lvol   %.17g  (%zu risks)\n", sum_vega, res->risks.size());
        return budget_ms > 0.0 && ms > budget_ms ? 1 : 0;
    }

    const qm::ScriptedProduct<qm::aad::Number> product(script, ctx, smoothed);
    auto model = qm::scripting::make_script_model<qm::aad::Number>(s);
    qm::ThreadPool pool;
    if (threads > 1)
        pool.start_on_demand(threads - 1);
    qm::AADSimulResults res;
    const double ms = median_ms(reps,
                                [&]
                                {
                                    res = qm::simulate_aad(product, *model, paths, 1, qm::first_aad_payoff,
                                                           qm::RngKind::Philox, qm::SamplerKind::Sobol, nullptr,
                                                           threads > 1 ? &pool : nullptr);
                                });
    double sum_vega = 0.0;
    for (std::size_t j = 0; j < res.risks.size(); ++j)
        if (res.risk_labels[j].rfind("lvol", 0) == 0)
            sum_vega += res.risks[j];
    std::printf("%s aad%s  %lld paths, %zu threads: %.0f ms (median of %d)  %s\n", name.c_str(),
                eps > 0.0 ? " smoothed" : "", res.n_paths, threads, ms, reps, res.diagnostics.c_str());
    std::printf("price %.17g +- %.3g\n", res.price, res.price_std_error);
    for (std::size_t j = 0; j < res.risks.size() && j < 7; ++j)
        std::printf("  %-10s %.17g\n", res.risk_labels[j].c_str(), res.risks[j]);
    std::printf("  sum lvol   %.17g  (%zu risks)\n", sum_vega, res.risks.size());
    if (budget_ms > 0.0 && ms > budget_ms)
    {
        std::printf("OVER BUDGET: %.0f ms > %.0f ms\n", ms, budget_ms);
        return 1;
    }
    return 0;
}
