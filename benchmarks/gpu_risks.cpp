// Benchmark of blueprint/wp/19-gpu.md §6 and §9 (lot G3): a script's model
// risks on one V100 against the CPU tape on one thread, on the same Philox
// paths -- so both columns compute the same numbers, and the largest gap
// between the two risk vectors is printed beside the times.
//
//   build-cuda/qm_gpu_risk_bench [paths=100000] [gpu|all] [script/model]
//
// Local vol (the superbucket's input: dV/dsigma_loc on a 30 x 12 Dupire
// grid, the market_vega endpoint's size), by the per-path adjoint; Black-
// Scholes and Heston by forward-mode duals; SLV (8 parameters and the
// leverage grid) by the generated adjoint. The `_page` models have the page's
// 100 x 129 grid (issue #342: the adjoint's per-thread gradient row).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/vanilla_bs.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"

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

    double ms_since(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }

    // A 30 x 12 grid as the market_vega endpoint builds it (strikes 70..140).
    std::vector<qm::Real> strikes()
    {
        std::vector<qm::Real> k;
        for (int i = 0; i < 30; ++i)
            k.push_back(70.0 + 70.0 * i / 29.0);
        return k;
    }
    std::vector<qm::Real> maturities()
    {
        std::vector<qm::Real> t;
        for (int j = 0; j < 12; ++j)
            t.push_back(0.1 + 2.9 * j / 11.0);
        return t;
    }
    template <class T>
    std::vector<T> sigma_loc()
    {
        std::vector<T> g;
        for (qm::Real k : strikes())
            for (qm::Real t : maturities())
                g.push_back(T(0.2 + 0.25 * (100.0 - k) / 100.0 + 0.01 * t));
        return g;
    }

    // The page's size (issue #342): 100 strikes (40..200) by 129 dates over
    // two years, the leverage grid of a calibrated SLV -- 12 900 nodes, of
    // which a path's steps touch a few hundred.
    std::vector<qm::Real> page_strikes()
    {
        std::vector<qm::Real> k;
        for (int i = 0; i < 100; ++i)
            k.push_back(40.0 + 160.0 * i / 99.0);
        return k;
    }
    std::vector<qm::Real> page_maturities()
    {
        std::vector<qm::Real> t;
        for (int j = 0; j < 129; ++j)
            t.push_back(2.0 * (j + 1) / 129.0);
        return t;
    }

    /// QM_BENCH_SCHEME=before: the local-vol models step Milstein before the
    /// dates (#371), to time the risk kernels through its step (#725).
    template <class T>
    std::unique_ptr<qm::ISimulationModel<T>> milstein_if_asked(std::unique_ptr<qm::LocalVolSimModel<T>> m)
    {
        const char *scheme = std::getenv("QM_BENCH_SCHEME");
        if (scheme && std::string(scheme) == "before")
            m->set_milstein_before_dates(true);
        return m;
    }

    template <class T>
    std::unique_ptr<qm::ISimulationModel<T>> make(const std::string &model)
    {
        if (model == "lv_page" || model == "slv_page")
        {
            std::vector<T> g;
            for (qm::Real k : page_strikes())
                for (qm::Real t : page_maturities())
                    g.push_back(model == "slv_page" ? T(1.0 + 0.6 * (100.0 - k) / 100.0 + 0.02 * t)
                                                    : T(0.2 + 0.25 * (100.0 - k) / 100.0 + 0.01 * t));
            if (model == "lv_page")
                return milstein_if_asked(std::make_unique<qm::LocalVolSimModel<T>>(
                    T(100.0), T(0.03), T(0.01), page_strikes(), page_maturities(), g, 1.0 / 252.0));
            return std::make_unique<qm::SLVSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.04), T(1.5), T(0.05), T(0.6),
                                                        T(-0.7), page_strikes(), page_maturities(), g, 1.0 / 252.0);
        }
        if (model == "local_vol")
            return milstein_if_asked(std::make_unique<qm::LocalVolSimModel<T>>(T(100.0), T(0.03), T(0.01), strikes(),
                                                                               maturities(), sigma_loc<T>(), 1.0 / 252.0));
        if (model == "slv")
        {
            // A leverage around 1 on the same 30 x 12 grid, skewed like the
            // local vol above.
            std::vector<T> leverage;
            for (qm::Real k : strikes())
                for (qm::Real t : maturities())
                    leverage.push_back(T(1.0 + 0.6 * (100.0 - k) / 100.0 + 0.02 * t));
            return std::make_unique<qm::SLVSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.04), T(1.5), T(0.05), T(0.6),
                                                        T(-0.7), strikes(), maturities(), leverage, 1.0 / 252.0);
        }
        if (model == "heston")
            return std::make_unique<qm::BatesSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.04), T(1.5), T(0.05),
                                                          T(0.6), T(-0.7), T(0.0), T(0.0), T(0.0), 1.0 / 252.0);
        return std::make_unique<qm::BlackScholesSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.25));
    }
} // namespace

int main(int argc, char **argv)
{
    const std::size_t paths = argc > 1 ? static_cast<std::size_t>(std::atol(argv[1])) : 100000;
    const bool gpu_only = argc > 2 && std::string(argv[2]) == "gpu"; // skip the CPU tape (minutes at 1M paths)
    // one case only, "script/model" (to profile it)
    const std::string only = argc > 3 ? argv[3] : "";
    if (qm::gpu::device_count() == 0)
    {
        std::fprintf(stderr, "no CUDA device\n");
        return 1;
    }
    qm::gpu::warm_up(0);
    const qm::ValuationContext ctx{qm::Date::from_iso("2026-06-01")};
    const std::uint64_t seed = 7;

    std::printf("%zu paths, Philox, one CPU thread (tape) against one %s\n\n", paths,
                qm::gpu::device_name(0).c_str());
    std::printf("%-18s %-10s %7s %11s %11s %9s %12s\n", "script", "model", "risks", "CPU tape ms", "GPU ms",
                "speed-up", "max |gap|");
    const std::pair<const char *, const char *> cases[] = {
        {"european-call", "local_vol"}, {"up-and-out-call", "local_vol"}, {"phoenix-autocall", "local_vol"}, {"variance-swap", "local_vol"}, {"phoenix-autocall", "black_scholes"}, {"phoenix-autocall", "heston"}, {"up-and-out-call", "heston"}, {"european-call", "slv"}, {"up-and-out-call", "slv"}, {"european-call", "lv_page"}, {"phoenix-autocall", "lv_page"}, {"phoenix-autocall", "slv_page"}, {"digital-call", "slv_page"}, {"up-and-out-call", "slv_page"}};
    for (const auto &[name, model] : cases)
    {
        if (!only.empty() && only != std::string(name) + "/" + model)
            continue;
        const std::string src = read_script(name);
        const qm::ScriptedProduct<qm::Real> product(src, ctx);
        auto gpu_model = make<qm::Real>(model);
        std::string why;
        // The first call of a script pays for its kernel (compiled, or read
        // from the cache and loaded on the card); the time is the median of
        // the next three.
        auto t0 = std::chrono::steady_clock::now();
        auto gpu = qm::simulate_script_aad_gpu(product, *gpu_model, paths, seed, why);
        const double first_ms = ms_since(t0);
        double runs[3] = {first_ms, first_ms, first_ms};
        for (double &r : runs)
        {
            if (!gpu)
                break;
            auto again = make<qm::Real>(model);
            t0 = std::chrono::steady_clock::now();
            gpu = qm::simulate_script_aad_gpu(product, *again, paths, seed, why);
            r = ms_since(t0);
        }
        std::sort(runs, runs + 3);
        const double gpu_ms = runs[1];
        if (!gpu)
        {
            std::printf("%-18s %-10s  (GPU: %s)\n", name, model, why.c_str());
            continue;
        }

        // QM_RISK_DUMP=<dir>: the GPU's risks, 17 digits, one file a case --
        // to compare two builds bit for bit (`cmp`), or within a tolerance.
        if (const char *dump = std::getenv("QM_RISK_DUMP"); dump && *dump)
        {
            std::ofstream out(std::filesystem::path(dump) / (std::string(name) + "_" + model + ".txt"));
            char line[32];
            for (const double r : gpu->risks)
            {
                std::snprintf(line, sizeof line, "%.17g\n", r);
                out << line;
            }
        }
        if (gpu_only)
        {
            std::printf("%-18s %-10s %7zu %11s %11.1f %9s %12s   (first call %.0f ms; %s)\n", name, model,
                        gpu->risks.size(), "-", gpu_ms, "-", "-", first_ms, gpu->diagnostics.c_str());
            continue;
        }
        const qm::ScriptedProduct<qm::aad::Number> tape_product(src, ctx);
        auto tape_model = make<qm::aad::Number>(model);
        t0 = std::chrono::steady_clock::now();
        const qm::AADSimulResults cpu = qm::simulate_aad(tape_product, *tape_model, paths, seed,
                                                         qm::first_aad_payoff, qm::RngKind::Philox);
        const double cpu_ms = ms_since(t0);

        double gap = 0.0, scale = 1e-300;
        for (std::size_t i = 0; i < cpu.risks.size(); ++i)
        {
            gap = std::max(gap, std::abs(cpu.risks[i] - gpu->risks[i]));
            scale = std::max(scale, std::abs(cpu.risks[i]));
        }
        std::printf("%-18s %-10s %7zu %11.0f %11.1f %9.0f %12.1e   (first call %.0f ms)\n", name, model,
                    cpu.risks.size(), cpu_ms, gpu_ms, cpu_ms / gpu_ms, gap / scale, first_ms);
    }
    std::printf("\nmax |gap|: largest difference between the two risk vectors, relative to the largest risk\n"
                "(the tape averages batches of 64 paths: exact only when the path count is a multiple of 64).\n");
    return 0;
}
