#ifndef ENGINE_MC_SABR_PATH_DISTRIBUTION_HPP
#define ENGINE_MC_SABR_PATH_DISTRIBUTION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/mc/path_distribution.hpp"
#include "quantModeling/pricers/context.hpp"

namespace quantModeling
{

    /// SABRSimModel's inputs: the forward (a martingale, no drift), the rate
    /// of the numeraire, the SABR parameters and the largest step.
    struct SabrPathModel
    {
        Real forward = 1.0, rate = 0.0;
        Real alpha = 0.2, beta = 0.5, rho = 0.0, nu = 0.3;
        Time max_dt = 1.0 / 252.0;
    };

    /**
     * simulate_path_distribution on SABRSimModel's paths (issue #600), the
     * paths simulated on the GPU when asked for and possible (gpu/sabr.hpp),
     * on the CPU otherwise:
     *
     *  - Cpu: the model itself, the oracle;
     *  - Gpu: the GPU, or GpuUnavailable;
     *  - Auto: the GPU when the server has one, the CPU when it has none or
     *    the GPU fails (out of memory: the cards are shared), the reason in
     *    PathDistribution::device_note.
     *
     * Both draw the same gaussians (settings.seed's PCG32 stream, as
     * simulate_model_paths) and run the same step code
     * (models/equity/sabr_step.hpp): the GPU's paths are the CPU's to the
     * library's CPU/GPU tolerance, and every measure is then taken on the
     * host, in path order, by the same code. The forward is the spot: q = r.
     */
    PathDistribution simulate_sabr_path_distribution(const SabrPathModel &model, Real ttm,
                                                     const DistributionSettings &settings,
                                                     ComputeDevice device = ComputeDevice::Auto, int gpu = 0);

} // namespace quantModeling

#endif
