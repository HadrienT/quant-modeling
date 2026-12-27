#ifndef QM_TESTS_MULTI_ASSET_LV_FIXTURES_HPP
#define QM_TESTS_MULTI_ASSET_LV_FIXTURES_HPP

// Local vol on several underlyings, shared by the IR's CPU tests and the
// GPU's (issue #644): the library's scripts and a model whose assets have
// grids of different sizes.

#include "quantModeling/core/date.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"

#include <Eigen/Core>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace quantModeling::multi_lv
{
    inline const ValuationContext kCtx{Date::from_iso("2026-06-01")};

    inline std::string library_script(const std::string &name)
    {
        std::ifstream in(std::filesystem::path(QM_PRODUCT_LIBRARY_DIR) / (name + ".qms"));
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    /// Asset a's grid: its own strikes (relative to its spot) and times,
    /// of different sizes from one asset to the next, so that the grids'
    /// offsets are exercised; skewed, with a smile and a term structure.
    template <class T>
    typename MultiAssetLocalVolSimModel<T>::Surface surface(int a, double spot)
    {
        const int nK = 6 + 2 * a, nT = 4 + a;
        typename MultiAssetLocalVolSimModel<T>::Surface s;
        for (int i = 0; i < nK; ++i)
            s.K_grid.push_back(spot * std::exp(-0.9 + 1.8 * i / (nK - 1)));
        for (int j = 0; j < nT; ++j)
            s.T_grid.push_back(0.1 + 2.5 * j / (nT - 1));
        for (int i = 0; i < nK; ++i)
            for (int j = 0; j < nT; ++j)
            {
                const double k = std::log(s.K_grid[static_cast<std::size_t>(i)] / spot);
                s.sigma_loc.push_back(
                    T(0.22 + 0.03 * a - 0.12 * k + 0.08 * k * k + 0.01 * s.T_grid[static_cast<std::size_t>(j)]));
            }
        return s;
    }

    /// `spot_shift`: added to each asset's spot, its grid left where it is
    /// (a bumped spot, as simulate_script_second_order_gpu bumps it).
    template <class T>
    std::unique_ptr<ISimulationModel<T>> model(std::size_t n, double max_dt = 1.0 / 26.0,
                                               const std::vector<double> &spot_shift = {})
    {
        const double spots[4] = {100.0, 80.0, 120.0, 95.0}, divs[4] = {0.01, 0.0, 0.02, 0.005};
        std::vector<T> s0, q;
        std::vector<typename MultiAssetLocalVolSimModel<T>::Surface> surfaces;
        Eigen::MatrixXd corr(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(n));
        for (std::size_t i = 0; i < n; ++i)
        {
            s0.push_back(T(spots[i] + (i < spot_shift.size() ? spot_shift[i] : 0.0)));
            q.push_back(T(divs[i]));
            surfaces.push_back(surface<T>(static_cast<int>(i), spots[i]));
            for (std::size_t j = 0; j < n; ++j)
                corr(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(j)) =
                    i == j ? 1.0 : 0.3 + 0.1 * static_cast<double>((i + j) % 3);
        }
        return std::make_unique<MultiAssetLocalVolSimModel<T>>(s0, T(0.03), q, surfaces, corr, max_dt);
    }

} // namespace quantModeling::multi_lv

#endif // QM_TESTS_MULTI_ASSET_LV_FIXTURES_HPP
