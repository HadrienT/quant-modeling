#ifndef ENGINE_MC_PATH_SIMULATION_HPP
#define ENGINE_MC_PATH_SIMULATION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace quantModeling
{

    struct PathSimulationSettings
    {
        std::size_t n_steps = 100;
        long long n_paths = 30; ///< a display chart, not a pricing estimator -- a few dozen paths is plenty to look at
        std::uint64_t seed = 1;
    };

    struct SimulatedPaths
    {
        std::vector<Real> time_grid;          ///< size n_steps + 1, time_grid[0] = 0
        std::vector<std::vector<Real>> paths; ///< paths[p][i] = underlying at time_grid[i] on path p
    };

    /**
     * Exact GBM paths under the risk-neutral (or T-forward, with q=0) measure:
     * S_{t+dt} = S_t * exp((r - q - 0.5*sigma^2)*dt + sigma*sqrt(dt)*Z). No
     * discretisation error -- this is the exact transition density of Black-
     * Scholes, so there is nothing to verify beyond the standard GBM
     * closed-form solution.
     */
    SimulatedPaths simulate_black_scholes_paths(
        Real spot, Real r, Real q, Real sigma, Real ttm,
        const PathSimulationSettings &settings = {});

    /**
     * SABR paths, dF = alpha*F^beta*dW1, dalpha = nu*alpha*dW2,
     * dW1 dW2 = rho dt, drawn by SABRSimModel
     * (models/equity/sabr_sim_model.hpp) through simulate_model_paths, so
     * the chart shows the same law as the distribution and the Monte Carlo
     * prices (#602). The forward is absorbed at 0.
     */
    SimulatedPaths simulate_sabr_paths(
        Real forward, const SABRParams &params, Real ttm,
        const PathSimulationSettings &settings = {});

    /**
     * Paths of any timeline simulation model (models/simulation_model.hpp) --
     * local vol, Heston, SLV, multi-asset Black-Scholes -- on a regular grid
     * of n_steps dates up to ttm: the model is initialised with that grid as
     * its product timeline, so it takes its own internal steps between the
     * dates (an Euler model refines them to its max_dt) and reports the spot
     * of asset 0 at each. `spot` is the value shown at time 0 (the model
     * does not expose its own).
     */
    SimulatedPaths simulate_model_paths(
        ISimulationModel<Real> &model, Real spot, Real ttm,
        const PathSimulationSettings &settings = {});

} // namespace quantModeling

#endif
