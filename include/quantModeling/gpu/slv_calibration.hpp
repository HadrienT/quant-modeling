#ifndef GPU_SLV_CALIBRATION_HPP
#define GPU_SLV_CALIBRATION_HPP

#include <memory>

#include "quantModeling/gpu/device.hpp"
#include "quantModeling/market/slv_particle_backend.hpp"

/**
 * @file slv_calibration.hpp
 * @brief The SLV leverage calibration's particles on a GPU (#432, lot 3).
 *
 * calibrate_slv_leverage drives them as it drives the CPU's: the GPU steps
 * the particles (slv::euler_step, the CPU's code) and forms the exact
 * estimator's sums by strike; the host keeps the columns and their
 * regularisation. Muguruza's estimator only: the kernel regression's
 * sorting by spot stays on the CPU.
 */

namespace quantModeling::gpu
{
    /// Particles on `device`; throws GpuUnavailable when it cannot run
    /// them (no CUDA build, no device, or out of memory).
    std::unique_ptr<slv::ParticleBackend> make_slv_particles(const slv::ParticleSetup &setup, int device);

} // namespace quantModeling::gpu

#endif
