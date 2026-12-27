// Issue #494: is the scripted Monte Carlo's randomised-QMC standard error
// merely noisy, or also biased low?
//
// The Pricing page's route (price_by_script, Sobol, the CPU), Heston with the
// variance by QE at 64 steps a year, on the exact cases of
// tests/testHestonLiterature.cpp (Lewis's formula, 40-digit values). The
// route prices with every step halved and reads its discretisation bias from
// the unhalved run; the price and SE studied are the ones it returns. One run
// per seed; the printed lines are read by benchmarks/rqmc_se_study.py, which
// runs the seeds in parallel and does the statistics.
//
//   build/qm_rqmc_se_study <case> <batches> <paths> <seed_from> <seed_to>
//
// Output, one line per seed: case,batches,paths,seed,npv,std_error,exact.

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include "quantModeling/core/date.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/script_route.hpp"

using namespace quantModeling;

namespace
{
    struct Case
    {
        const char *id;
        double S, r, q, v0, kappa, theta, xi, rho;
        bool call;
        double exact; ///< tests/testHestonLiterature.cpp, all_cases()
    };

    // T = 1 (2026-06-01 to 2027-06-01, ACT/365F), strike 1.0 or 0.8 of the
    // spot: the library's rendered Europeans (tests/library_cases).
    const Case kCases[] = {
        {"fang_oosterlee_T1", 100.0, 0.0, 0.0, 0.0175, 1.5768, 0.0398, 0.5751, -0.5711, true, 5.7851554343761893},
        {"benchop_S100", 100.0, 0.03, 0.0, 0.0225, 2.0, 0.0225, 0.25, -0.5, true, 7.3798324961494456},
        {"lewis_call_K100", 100.0, 0.01, 0.02, 0.04, 4.0, 0.25, 1.0, -0.5, true, 16.070154917028834278},
        {"lewis_put_K80", 100.0, 0.01, 0.02, 0.04, 4.0, 0.25, 1.0, -0.5, false, 7.958878113256768285},
    };

    const char *kCall = "2026-06-01\n    strike = 1\n    s0 = spot()\n\n"
                        "2027-06-01\n    pays max(spot() - strike * s0, 0)\n";
    const char *kPut = "2026-06-01\n    strike = 0.8\n    s0 = spot()\n\n"
                       "2027-06-01\n    pays max(strike * s0 - spot(), 0)\n";
} // namespace

int main(int argc, char **argv)
{
    if (argc != 6)
    {
        std::fprintf(stderr, "usage: %s <case> <batches> <paths> <seed_from> <seed_to>\n", argv[0]);
        return 2;
    }
    const std::string id = argv[1];
    const int batches = std::atoi(argv[2]);
    const int paths = std::atoi(argv[3]);
    const int from = std::atoi(argv[4]), to = std::atoi(argv[5]);

    const Case *c = nullptr;
    for (const auto &k : kCases)
        if (id == k.id)
            c = &k;
    if (!c)
    {
        std::fprintf(stderr, "unknown case %s\n", id.c_str());
        return 2;
    }

    scripting::ScriptModelSpec m;
    m.model = "heston";
    m.spot = c->S;
    m.rate = c->r;
    m.dividend = c->q;
    m.heston = HestonParams{c->v0, c->kappa, c->theta, c->xi, c->rho};
    m.max_dt = 1.0 / 64.0;
    m.variance_scheme = mc::VarianceScheme::QE;

    const Date valuation = Date::from_iso("2026-06-01");
    ScriptRoute route;
    route.valuation = valuation;
    route.calendar_days = true;
    route.model = m;
    route.historical_fixings = {{valuation, std::vector<double>{c->S}}};
    route.name = c->call ? "european-call" : "european-put";
    const std::string script = c->call ? kCall : kPut;
    route.script = [script](const scripting::ScriptModelSpec &, int)
    { return script; };

    for (int seed = from; seed <= to; ++seed)
    {
        PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = seed;
        s.mc_device = ComputeDevice::Cpu;
        s.mc_rqmc_batches = batches;
        s.mc_threads = 1; // the same bits on any number of threads; the driver runs seeds in parallel
        const auto r = price_by_script(route, s, false);
        std::printf("%s,%d,%d,%d,%.15g,%.15g,%.17g\n", c->id, batches, paths, seed, r.npv, r.mc_std_error,
                    c->exact);
        std::fflush(stdout);
    }
    return 0;
}
