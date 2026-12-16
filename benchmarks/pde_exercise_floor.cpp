// Issue #686: the time error of a daily Bermudan (the American call / put of
// the Price page) against the floor of steps after each exercise date.
//
// PdeSettings1D::min_steps_per_event_interval / event_steps_per_cell were
// measured on discretely monitored barriers (#489, #603), where every date
// leaves a jump. An exercise date leaves only a kink (the projection onto
// the payoff). This study prices the page's daily American put and call at
// 800 cells with the exercise floor at 1, 2, 4, ... steps an interval, and
// compares each with the same grid at 256 steps an interval (the time
// reference: what is left is the space error, the same in every row), and
// with the page's settings, before #686 (the barrier floor, 64 an interval
// at 800 cells) and now (the exercise floor, 32).
//
//   qm_pde_exercise_floor [market.txt ...]
//
// Each market file is what benchmarks/data/american_pde_*.txt holds: one
// `name n v1 ... vn` line per PdeLocalVolInput field the page sets (spot,
// forwards, the local-vol grid, the exercise dates; vol for a flat model,
// whose K_grid is then empty). Without arguments: Black-Scholes, S = K =
// 100, 20 %, r = 4 %, q = 1.5 %, 1 year, 250 daily dates.

#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    using Fields = std::map<std::string, std::vector<double>>;

    Fields read_market(const std::string &path)
    {
        Fields f;
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line))
        {
            std::istringstream s(line);
            std::string name;
            std::size_t n = 0;
            if (!(s >> name >> n))
                continue;
            std::vector<double> v(n);
            for (double &x : v)
                s >> x;
            f[name] = std::move(v);
        }
        return f;
    }

    Fields flat_market()
    {
        Fields f;
        f["spot"] = {100.0};
        f["rate"] = {0.04};
        f["dividend"] = {0.015};
        f["vol"] = {0.2};
        f["strike"] = {100.0};
        f["maturity"] = {1.0};
        std::vector<double> dates;
        for (int k = 1; k < 250; ++k)
            dates.push_back(k / 250.0);
        f["exercise_dates"] = dates;
        return f;
    }

    struct Case
    {
        std::string name;
        Fields f;
    };

    double first(const Fields &f, const char *k)
    {
        return f.at(k).front();
    }

    struct Run
    {
        double value, bias, seconds;
    };

    /// floor = 0: the exercise floor at its defaults (the page today).
    Run price(const Case &c, bool call, std::size_t cells, std::size_t floor, double per_cell, std::size_t steps)
    {
        const Fields &f = c.f;
        const double S = first(f, "spot"), K = first(f, "strike"), T = first(f, "maturity");
        const ForwardCurve curve = f.count("forward_times") && !f.at("forward_times").empty()
                                       ? ForwardCurve::from_pillars(S, f.at("forward_times"), f.at("forwards"),
                                                                    f.at("forward_dfs"))
                                       : ForwardCurve::flat(S, first(f, "rate"), first(f, "dividend"));
        std::unique_ptr<IVolatility> vol;
        if (f.count("K_grid") && !f.at("K_grid").empty())
            vol = std::make_unique<GridLocalVol>(f.at("K_grid"), f.at("T_grid"), f.at("sigma_loc_flat"));
        else
            vol = std::make_unique<FlatVol>(first(f, "vol"));
        pde::PdeProblem1D p;
        p.maturity = T;
        p.payoff = [=](Real s)
        { return std::max(call ? s - K : K - s, Real(0.0)); };
        p.kinks = {K};
        pde::PdeExercise ex;
        ex.value = p.payoff;
        ex.continuous = false;
        ex.dates = f.at("exercise_dates");
        p.exercise = ex;
        pde::PdeSettings1D s;
        s.space_intervals = cells;
        s.time_steps = steps;
        s.min_steps_per_event_interval = floor;
        s.event_steps_per_cell = per_cell;
        if (floor > 0)
        {
            s.min_steps_per_exercise_interval = floor;
            s.exercise_steps_per_cell = per_cell;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const PricingResult r = pde::price_local_vol_pde({{1.0, p}}, curve, *vol, s, 1.0, "bermudan");
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return {r.npv, r.discretisation_bias.value_or(0.0), dt};
    }
} // namespace

int main(int argc, char **argv)
{
    std::vector<Case> cases;
    if (argc < 2)
        cases.push_back({"flat BS 100/20%", flat_market()});
    for (int i = 1; i < argc; ++i)
        cases.push_back({argv[i], read_market(argv[i])});

    const std::size_t cells = 800;
    for (const Case &c : cases)
        for (bool call : {false, true})
        {
            const std::size_t n_dates = c.f.at("exercise_dates").size();
            // time_steps small: the floor alone sets the steps.
            const std::size_t base = 4;
            const Run ref = price(c, call, cells, 256, 0.0, base);
            // The page: time_steps = 32 (dates + 1); before #686 the
            // barrier's floor, max(32, 0.08 x cells) = 64 an interval, now
            // the exercise's defaults (32 at 800 cells).
            const Run before = price(c, call, cells, 32, 0.08, 32 * (n_dates + 1));
            const Run page = price(c, call, cells, 0, 0.0, 32 * (n_dates + 1));
            std::printf("\n%s, %s, %zu dates, %zu cells: reference (256 an interval) %.8f\n", c.name.c_str(),
                        call ? "call" : "put", n_dates, cells, ref.value);
            std::printf("  page before #686 (64 an interval): %.8f  error %+.2e  bias estimate %+.2e  %.2f s\n",
                        before.value, before.value - ref.value, before.bias, before.seconds);
            std::printf("  page now (exercise floor):         %.8f  error %+.2e  bias estimate %+.2e  %.2f s\n",
                        page.value, page.value - ref.value, page.bias, page.seconds);
            if (std::getenv("QM_FLOOR_SPACE") != nullptr)
            {
                // The space error too: 1600 and 3200 cells at 256 an
                // interval, extrapolated in the cell (second order).
                const Run r1600 = price(c, call, 2 * cells, 256, 0.0, base);
                const Run r3200 = price(c, call, 4 * cells, 256, 0.0, base);
                const double exact = r3200.value + (r3200.value - r1600.value) / 3.0;
                std::printf("  1600 cells %.8f, 3200 cells %.8f, extrapolated %.8f: the page's total error %+.2e "
                            "(before #686 %+.2e), the 800-cell reference's (space) %+.2e\n",
                            r1600.value, r3200.value, exact, page.value - exact, before.value - exact,
                            ref.value - exact);
            }
            std::printf("  %8s %16s %12s %12s %12s %8s\n", "floor", "value", "err vs ref", "rel err", "bias est",
                        "seconds");
            for (std::size_t floor : {1, 2, 4, 8, 16, 32, 64})
            {
                const Run r = price(c, call, cells, floor, 0.0, base);
                std::printf("  %8zu %16.8f %+12.2e %+12.2e %+12.2e %8.2f\n", floor, r.value, r.value - ref.value,
                            (r.value - ref.value) / ref.value, r.bias, r.seconds);
            }
        }
    return 0;
}
