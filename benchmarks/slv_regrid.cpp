// A frozen market (benchmarks/slv_freeze_market.py) with the local-vol grid
// the library makes today: the grid's strikes were carried further down after
// SPY's was frozen (issue #880), and freezing again reads the database.
//
//   qm_slv_regrid benchmarks/data/slv_spy_2026-12-04.txt validation/autocall_slv/market.txt
//
// The surface is the file's own SVI slices, which are eSSVI ones written as
// SVI (essvi_to_svi, inverted here), so nothing is fitted. The strikes below
// the file's lowest are placed as calibrate_vol_surface places them: whole
// steps, down to kESSVIGridKMin. The former nodes must come back to 1e-9 in
// vol, or nothing is written.
#include "quantModeling/market/dupire_from_svi.hpp"
#include "quantModeling/market/essvi.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/vol_surface_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace quantModeling;

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        std::fprintf(stderr, "usage: %s <frozen market> <out>\n", argv[0]);
        return 2;
    }
    std::vector<std::string> kept; // every line but the grid's
    std::map<std::string, std::vector<Real>> raw;
    std::vector<ESSVISliceFit> fits;
    Real k_lo = 0.0, k_hi = 0.0;
    std::ifstream in(argv[1]);
    for (std::string line; std::getline(in, line);)
    {
        std::istringstream words(line);
        std::string key;
        words >> key;
        std::vector<Real> v;
        for (Real x; words >> x;)
            v.push_back(x);
        if (key == "slice")
        {
            // essvi_to_svi: b = psi / 2, a = theta (1 - rho^2) / 2.
            ESSVISliceFit f;
            f.ttm = v[0];
            f.params.psi = 2.0 * v[2];
            f.params.rho = v[3];
            f.params.theta = 2.0 * v[1] / (1.0 - v[3] * v[3]);
            f.feasible = true;
            fits.push_back(f);
            k_lo = std::min(k_lo, v[6]);
            k_hi = std::max(k_hi, v[7]);
        }
        if (key != "K_grid" && key != "T_grid" && key != "sigma_loc")
            kept.push_back(line);
        raw[key] = std::move(v);
    }
    const std::vector<Real> &K = raw["K_grid"], &T = raw["T_grid"], &old = raw["sigma_loc"];
    if (K.size() < 2 || T.empty() || old.size() != K.size() * T.size() || fits.empty())
    {
        std::fprintf(stderr, "%s: not a frozen market\n", argv[1]);
        return 1;
    }

    const Real spot = raw["spot"][0], rate = raw["rate"][0], dividend = raw["dividend"][0];
    const ForwardCurve curve =
        ForwardCurve::from_pillars(spot, raw["curve_times"], raw["curve_forwards"], raw["curve_dfs"]);
    const Real step = (k_hi - k_lo) / static_cast<Real>(K.size() - 1);
    const std::size_t extra =
        std::min(static_cast<std::size_t>(std::ceil((k_lo - kESSVIGridKMin) / step)), K.size() - 1);
    const GridLocalVol grid = build_local_vol_grid(
        ESSVISurface(fits), spot, rate, dividend, k_lo - static_cast<Real>(extra) * step, k_hi, K.size() + extra,
        T.size(), DupireFromSVIParams{}, nullptr, &curve);

    Real strike_gap = 0.0, vol_gap = 0.0;
    for (std::size_t i = 0; i < K.size(); ++i)
    {
        strike_gap = std::max(strike_gap, std::fabs(grid.K_grid()[extra + i] / K[i] - 1.0));
        for (std::size_t j = 0; j < T.size(); ++j)
            vol_gap = std::max(vol_gap, std::fabs(grid.sigma_loc()[(extra + i) * T.size() + j] - old[i * T.size() + j]));
    }
    std::printf("%zu strikes added; former nodes: strikes within %.1e (relative), vols within %.1e\n", extra,
                strike_gap, vol_gap);
    if (!(strike_gap < 1e-9 && vol_gap < 1e-9))
    {
        std::fprintf(stderr, "the former grid does not come back: nothing written\n");
        return 1;
    }

    std::ofstream out(argv[2]);
    out << std::setprecision(17);
    bool written = false;
    const auto vector = [&](const char *key, const std::vector<Real> &v)
    {
        out << key;
        for (const Real x : v)
            out << ' ' << x;
        out << '\n';
    };
    for (std::size_t i = 0; i < kept.size(); ++i)
    {
        if (!written && kept[i].rfind("slice", 0) == 0)
        {
            vector("K_grid", grid.K_grid());
            vector("T_grid", grid.T_grid());
            vector("sigma_loc", grid.sigma_loc());
            written = true;
        }
        out << kept[i] << '\n';
        if (i == 0)
            out << "# local-vol grid rebuilt on the same surface by benchmarks/slv_regrid.cpp\n";
    }
    return out ? 0 : 1;
}
