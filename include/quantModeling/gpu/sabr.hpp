#ifndef GPU_SABR_HPP
#define GPU_SABR_HPP

#include <cstdint>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/gpu/device.hpp"

/**
 * @file sabr.hpp
 * @brief SABR paths on the GPU, one thread per path (issue #600).
 *
 * The step is SABRSimModel's own (models/equity/sabr_step.hpp): the vol's
 * exact lognormal step through its mid-step bridge, then the forward
 * conditional on the vol path by the Strang split around the absorbed
 * squared-Bessel quantile (models/equity/cev_transition.hpp, issue #601),
 * the same code the CPU runs. Path p draws the gaussians the CPU route
 * draws for it: NormalBoxMuller on the PCG32 stream 0 of `seed`
 * (RngFactory(seed).make(0)) from its 3 n_steps p-th gaussian on (the
 * second half of a pair when that index is odd), z_f, z_v then z_m at each
 * step. Fed the same draws, CPU and GPU follow the same path to the
 * library's CPU/GPU tolerance (device libm; tests/gpu/testGpuSabr.cpp).
 *
 * No reduction here: the paths go back to the host, which measures them in
 * path order as for the CPU's own (engines/mc/sabr_path_distribution.hpp).
 */

namespace quantModeling::gpu
{

    struct SabrPathRequest
    {
        Real f0 = 1.0, alpha0 = 0.2, beta = 0.5, rho = 0.0, nu = 0.3;
        std::vector<Time> times;        ///< the model's step grid (strictly increasing, > 0)
        std::vector<int> event_of_step; ///< per step: the output date it fills, or -1
        int n_events = 0;
        uint64_t n_paths = 0;
        uint64_t seed = 1;
        bool inst_vol = true; ///< also alpha F^(beta - 1) at each output date
        int device = 0;
    };

    /// Date-major: forward[e * stride + p] is path p's forward at output
    /// date e; inst_vol likewise (empty without request.inst_vol). A row is
    /// n_paths values padded to an odd number of cache lines, so that the
    /// host reading a path across the rows does not land every row in the
    /// same cache sets.
    struct SabrPaths
    {
        std::size_t stride = 0;
        std::vector<double> forward, inst_vol;
    };

    /// Throws GpuUnavailable without a device, or when the device fails (out
    /// of memory included: the cards are shared).
    SabrPaths simulate_sabr_paths(const SabrPathRequest &request);

} // namespace quantModeling::gpu

#endif // GPU_SABR_HPP
