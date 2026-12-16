// Issue #311: the bias / noise trade-off of the Heston variance-parameter
// risks by central differences with common random numbers, below Feller.
//
// A one-year at-the-money call under Heston with 2 kappa theta / xi^2 < 1,
// priced by the script engine on Sobol RQMC replicates (full-truncation
// Euler, as the adjoint run). For each relative bump h, each parameter's
// CRN central difference against the COS price's own derivative (a central
// difference of COS at 1e-5, exact to ~1e-6): the error, the reported
// standard error, their ratio, and the central difference's own bias at
// that bump (on COS, no noise). Then the error at a fixed bump as the
// step shrinks (the Euler scheme's own bias on the derivative).
//
//   qm_heston_crn_bumps [paths=65536] [steps_per_year=365] [case=moderate|spy] [device=cpu|gpu]
//
//   qm_heston_crn_bumps [paths] [steps_per_year] timing [device] [k_points=200] [t_points=200]
//
// timing (#659): the wall time of one pricing, repeated, under Heston and
// under SLV with a unit leverage on a k_points x t_points grid (the site's
// PDE leverage is about 200 x 200), then of the ten CRN-bumped pricings:
// what a bumped SLV pricing costs beyond the kernel.
//
// device=gpu runs every pricing, the bumped ones included, on the GPU's
// price kernel (#640): the same Sobol replicates, so the same values within
// the CPU/GPU tolerance.
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace quantModeling;

namespace
{
    constexpr double S = 100.0, K = 100.0, r = 0.02, T = 1.0;

    double cos_call(const HestonParams &h)
    {
        HestonCOSSettings cs;
        return heston_cos_price(S * std::exp(r * T), K, T, std::exp(-r * T), h, true, cs);
    }

    double cos_derivative(const HestonParams &h, double HestonParams::*f)
    {
        const double x = h.*f;
        const double step = 1e-5 * std::max(std::fabs(x), 0.1);
        HestonParams up = h, dn = h;
        up.*f = x + step;
        dn.*f = x - step;
        return (cos_call(up) - cos_call(dn)) / (2.0 * step);
    }

    int timing(int paths, int steps, const std::string &device, int nk, int nt)
    {
        const HestonParams h{0.0485, 3.314, 0.0374, 1.377, -0.70};
        const ValuationContext ctx{Date::from_iso("2024-06-03")};
        const ScriptedProduct<Real> product("2025-06-03\n    pays max(spot() - 100, 0)\n", ctx);
        PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = 1;
        s.mc_sampler = SamplerKind::Sobol;
        s.mc_device = device == "gpu" ? ComputeDevice::Gpu : ComputeDevice::Cpu;
        ThreadPool pool;
        pool.start_on_demand(std::min(7u, std::max(1u, std::thread::hardware_concurrency()) - 1));
        std::printf("timing: %d paths, %d steps/yr, %s, SLV grid %d x %d\n", paths, steps, device.c_str(), nk, nt);
        for (const char *model : {"heston", "slv"})
        {
            scripting::ScriptModelSpec spec;
            spec.model = model;
            spec.spot = S;
            spec.rate = r;
            spec.heston = h;
            spec.max_dt = 1.0 / steps;
            if (spec.model == "slv")
            {
                for (int i = 0; i < nk; ++i)
                    spec.K_grid.push_back(S * std::exp(-2.0 + 4.0 * i / (nk - 1)));
                for (int j = 0; j < nt; ++j)
                    spec.T_grid.push_back(2.0 * (j + 1) / nt);
                spec.leverage_flat.assign(static_cast<std::size_t>(nk) * nt, 1.0);
            }
            for (int rep = 0; rep < 4; ++rep)
            {
                const auto t0 = std::chrono::steady_clock::now();
                auto m = scripting::make_script_model<Real>(spec);
                const auto t1 = std::chrono::steady_clock::now();
                const SimulationMCResult res = simulate_script(product, *m, s, &pool);
                const auto t2 = std::chrono::steady_clock::now();
                std::printf("  %-6s pricing %d: model %.1f ms, simulate %.1f ms, npv %.6f on the %s\n", model, rep,
                            std::chrono::duration<double, std::milli>(t1 - t0).count(),
                            std::chrono::duration<double, std::milli>(t2 - t1).count(), res.npv(),
                            res.device.c_str());
            }
            std::string why;
            const auto t0 = std::chrono::steady_clock::now();
            const auto crn = variance_parameter_risks_crn(product, spec, s, &pool, why, VarianceBumpSizes{});
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (crn)
                std::printf("  %-6s CRN risks: %d pricings, %.1f ms (%.1f ms each) on the %s\n", model, crn->pricings, ms,
                            ms / crn->pricings, crn->device.c_str());
            else
                std::printf("  %-6s CRN risks refused: %s\n", model, why.c_str());
        }
        return 0;
    }
} // namespace

int main(int argc, char **argv)
{
    const int paths = argc > 1 ? std::atoi(argv[1]) : 65536;
    const int steps = argc > 2 ? std::atoi(argv[2]) : 365;
    const std::string which = argc > 3 ? argv[3] : "moderate";
    const std::string device = argc > 4 ? argv[4] : "cpu";
    if (which == "timing")
        return timing(paths, steps, device, argc > 5 ? std::atoi(argv[5]) : 200, argc > 6 ? std::atoi(argv[6]) : 200);

    // moderate: 2 kappa theta / xi^2 = 0.42 (#311's comment: the flat SLV
    // of qm_gpu_risk_bench); spy: SPY's fit, ratio 0.13 (#317).
    const HestonParams h = which == "spy" ? HestonParams{0.0485, 3.314, 0.0374, 1.377, -0.70}
                                          : HestonParams{0.04, 1.5, 0.05, 0.6, -0.7};
    std::printf("case %s: v0=%.4f kappa=%.3f theta=%.4f xi=%.3f rho=%.2f, Feller ratio %.3f; %d paths, %d "
                "steps/yr\n",
                which.c_str(), h.v0, h.kappa, h.theta, h.xi, h.rho, 2 * h.kappa * h.theta / (h.xi * h.xi), paths,
                steps);

    const ValuationContext ctx{Date::from_iso("2024-06-03")};
    const ScriptedProduct<Real> product("2025-06-03\n    pays max(spot() - 100, 0)\n", ctx);

    scripting::ScriptModelSpec spec;
    spec.model = "heston";
    spec.spot = S;
    spec.rate = r;
    spec.heston = h;
    spec.max_dt = 1.0 / steps;

    PricingSettings s;
    s.mc_paths = paths;
    s.mc_seed = 1;
    s.mc_sampler = SamplerKind::Sobol;
    s.mc_device = device == "gpu" ? ComputeDevice::Gpu : ComputeDevice::Cpu;

    ThreadPool pool;
    const unsigned workers = std::min(7u, std::max(1u, std::thread::hardware_concurrency()) - 1);
    pool.start_on_demand(workers);

    const char *names[] = {"v0", "kappa", "theta", "xi", "rho"};
    double HestonParams::*fields[] = {&HestonParams::v0, &HestonParams::kappa, &HestonParams::theta,
                                      &HestonParams::xi, &HestonParams::rho};
    double exact[5];
    for (int i = 0; i < 5; ++i)
        exact[i] = cos_derivative(h, fields[i]);
    std::printf("COS price %.6f; derivatives:", cos_call(h));
    for (int i = 0; i < 5; ++i)
        std::printf(" %s %.5f", names[i], exact[i]);
    std::printf("\n");

    {
        auto m = scripting::make_script_model<Real>(spec);
        const auto t0 = std::chrono::steady_clock::now();
        const SimulationMCResult base = simulate_script(product, *m, s, &pool);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("MC price %.6f +- %.6f (bias against COS %.6f), one pricing %.3f s\n", base.npv(),
                    base.std_error(), base.npv() - cos_call(h), secs);
    }

    std::printf("\n%-8s %-6s %12s %12s %10s %8s %12s\n", "bump", "param", "crn", "error", "se", "err/se",
                "cos_bias");
    for (double rel : {0.3, 0.2, 0.1, 0.05, 0.03, 0.01, 0.001})
    {
        VarianceBumpSizes b{rel, rel, rel, rel, rel};
        std::string why;
        const auto t0 = std::chrono::steady_clock::now();
        const auto res = variance_parameter_risks_crn(product, spec, s, &pool, why, b);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!res)
        {
            std::printf("%g: %s\n", rel, why.c_str());
            return 1;
        }
        for (int i = 0; i < 5; ++i)
        {
            // The central difference's own bias, on COS at the same bump.
            HestonParams up = h, dn = h;
            up.*fields[i] += res->bumps[i];
            dn.*fields[i] -= res->bumps[i];
            const double cos_bias = (cos_call(up) - cos_call(dn)) / (2.0 * res->bumps[i]) - exact[i];
            std::printf("%-8g %-6s %12.5f %12.5f %10.5f %8.2f %12.5f\n", rel, names[i], res->values[i],
                        res->values[i] - exact[i], res->std_errors[i],
                        (res->values[i] - exact[i]) / res->std_errors[i], cos_bias);
        }
        std::printf("  (%d pricings on the %s, %.3f s)\n", res->pricings, res->device.c_str(), secs);
    }
    return 0;
}
