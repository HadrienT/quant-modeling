// Issue #488: the Longstaff-Schwartz Bermudan put on the 20 rows of LS 2001,
// Table 1, against two oracles -- the exact Bermudan (backward induction on
// the transition density, tests/support/bermudan_put.hpp) and the American
// (Andersen-Lake-Offengenden, tests/support/american_put_alo.hpp):
//
// - the Andersen-Broadie dual bound of the fitted rule at 50 dates a year,
//   its gap and its cost;
// - the LSM price at 25, 50 and 100 dates a year and its exercise-frequency
//   Richardson extrapolations, 2 V(2n) - V(n) and (8 V(4n) - 6 V(2n) + V(n)) / 3.
//
//     build/qm_lsm_dual_bench [paths=100000] [outer=2000] [inner=500] [threads=8] [rows=20]
//                             [inner_control=1]
//
// inner_control = 0 turns off the dual's control variates (issue #638; on by
// default).
//
// Every figure in the issue's report comes from this program.

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/lsm_dual.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "support/american_put_alo.hpp"
#include "support/bermudan_put.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace quantModeling;

namespace
{
    struct Row
    {
        double S, vol, T;
    };

    const Row kRows[] = {{36, .2, 1}, {36, .2, 2}, {36, .4, 1}, {36, .4, 2}, {38, .2, 1}, {38, .2, 2}, {38, .4, 1}, {38, .4, 2}, {40, .2, 1}, {40, .2, 2}, {40, .4, 1}, {40, .4, 2}, {42, .2, 1}, {42, .2, 2}, {42, .4, 1}, {42, .4, 2}, {44, .2, 1}, {44, .2, 2}, {44, .4, 1}, {44, .4, 2}};

    constexpr double K = 40.0, r = 0.06;

    struct Lsm
    {
        double npv, se, seconds;
        std::optional<LsmDualBound> dual;
    };

    Lsm price(const Row &row, int dates, int paths, ThreadPool *pool, const LsmDualSettings *dual)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const ValuationContext ctx{test_support::bermudan_valuation(), &test_support::BermudanDays::instance()};
        ScriptedProduct<Real> product(test_support::bermudan_put_script(K, row.T, dates), ctx, {});
        scripting::ScriptModelSpec spec;
        spec.model = "black_scholes";
        spec.spot = row.S;
        spec.rate = r;
        spec.vol = row.vol;
        auto model = scripting::make_script_model<Real>(spec);
        fit_exercise_policy(product, *model, paths, 1, {}, pool);
        PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = 1;
        s.mc_device = ComputeDevice::Cpu;
        const SimulationMCResult res = simulate_script(product, *model, s, pool);
        Lsm out{res.npv(), res.std_error(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), std::nullopt};
        if (dual)
            out.dual = lsm_dual_bound(product, *model, *dual, 1, pool);
        return out;
    }
} // namespace

int main(int argc, char **argv)
{
    const int paths = argc > 1 ? std::atoi(argv[1]) : 100000;
    LsmDualSettings ds;
    ds.outer_paths = argc > 2 ? std::atoi(argv[2]) : 2000;
    ds.inner_paths = argc > 3 ? std::atoi(argv[3]) : 500;
    const int threads = argc > 4 ? std::atoi(argv[4]) : 8;
    const int n_rows = argc > 5 ? std::atoi(argv[5]) : 20;
    ds.inner_control = argc > 6 ? std::atoi(argv[6]) != 0 : true;
    ThreadPool pool;
    if (threads > 1)
        pool.start(static_cast<std::size_t>(threads - 1));
    ThreadPool *workers = threads > 1 ? &pool : nullptr;

    std::printf("paths %d, dual %d outer x %d inner, %d threads, inner control %s\n", paths, ds.outer_paths,
                ds.inner_paths, threads, ds.inner_control ? "on" : "off");
    std::printf("%-12s %9s %9s | %9s %7s %9s %7s %8s %6s %7s | %8s %8s %8s %8s %8s\n", "case", "american", "berm50",
                "lsm50", "se", "upper50", "se", "gap", "in?", "dual s", "err25", "err50", "err100", "errR2", "errR3");
    double worst_r2 = 0.0, worst_r3 = 0.0, worst50 = 0.0, total_dual = 0.0, total_lsm = 0.0;
    int bracket_berm = 0, bracket_amer = 0, r2_in = 0, r3_in = 0;
    for (int i = 0; i < n_rows && i < 20; ++i)
    {
        const Row &row = kRows[i];
        test_support::AmericanPutAlo alo{K, r, 0.0, row.vol};
        alo.n = 32;
        alo.h = 1.0 / alo.n;
        const double american = alo.price(row.S, row.T);
        const int n50 = static_cast<int>(std::lround(50 * row.T));
        const double berm50 = test_support::bermudan_put_value(row.S, K, r, row.vol, row.T, n50);
        const Lsm v25 = price(row, n50 / 2, paths, workers, nullptr);
        const Lsm v50 = price(row, n50, paths, workers, &ds);
        const Lsm v100 = price(row, 2 * n50, paths, workers, nullptr);
        const LsmDualBound &d = *v50.dual;
        const double r2 = 2.0 * v100.npv - v50.npv, se2 = std::sqrt(4 * v100.se * v100.se + v50.se * v50.se);
        const double r3 = (8.0 * v100.npv - 6.0 * v50.npv + v25.npv) / 3.0,
                     se3 = std::sqrt(64 * v100.se * v100.se + 36 * v50.se * v50.se + v25.se * v25.se) / 3.0;
        // Andersen-Broadie's upper bound: the LSM price plus the gap.
        const double upper = v50.npv + d.gap, upper_se = std::hypot(v50.se, d.gap_std_error);
        const bool in_berm = v50.npv - 2 * v50.se <= berm50 && berm50 <= upper + 2 * upper_se;
        const bool in_amer = v50.npv - 2 * v50.se <= american && american <= upper + 2 * upper_se;
        bracket_berm += in_berm;
        bracket_amer += in_amer;
        r2_in += std::abs(r2 - american) <= 2 * se2;
        r3_in += std::abs(r3 - american) <= 2 * se3;
        worst_r2 = std::max(worst_r2, std::abs(r2 - american) / se2);
        worst_r3 = std::max(worst_r3, std::abs(r3 - american) / se3);
        worst50 = std::max(worst50, (american - v50.npv) / v50.se);
        total_dual += d.seconds;
        total_lsm += v50.seconds;
        std::printf("S%.0f v%.1f T%.0f %9.5f %9.5f | %9.5f %7.5f %9.5f %7.5f %8.5f %3s%3s %7.2f | %8.5f %8.5f %8.5f "
                    "%8.5f %8.5f\n",
                    row.S, row.vol, row.T, american, berm50, v50.npv, v50.se, upper, upper_se, d.gap,
                    in_berm ? "B" : "-", in_amer ? "A" : "-", d.seconds, v25.npv - american, v50.npv - american,
                    v100.npv - american, r2 - american, r3 - american);
        std::printf("%-12s %9s %9s | outer paths: primal %9.5f +- %7.5f, dual %9.5f +- %7.5f, gap se %.5f, %llu sub-paths, R2 se %.5f, "
                    "R3 se %.5f, berm50 - american %.5f\n",
                    "", "", "", d.primal, d.primal_std_error, d.dual, d.dual_std_error, d.gap_std_error, static_cast<unsigned long long>(d.sub_paths), se2, se3,
                    berm50 - american);
        std::fflush(stdout);
    }
    std::printf("bracket (2 s.e.) holds the Bermudan on %d/20 rows, the American on %d/20\n", bracket_berm,
                bracket_amer);
    std::printf("LSM(50) below the American by up to %.1f s.e.; R2 within 2 s.e. on %d/20 (worst %.1f s.e.), R3 on "
                "%d/20 (worst %.1f s.e.)\n",
                worst50, r2_in, worst_r2, r3_in, worst_r3);
    std::printf("time: LSM at 50 dates (pilot + pricing) %.1f s, dual bound %.1f s, over the 20 rows\n", total_lsm,
                total_dual);
    return 0;
}
