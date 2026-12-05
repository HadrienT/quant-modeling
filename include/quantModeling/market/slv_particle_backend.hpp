#ifndef MARKET_SLV_PARTICLE_BACKEND_HPP
#define MARKET_SLV_PARTICLE_BACKEND_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "quantModeling/market/slv_particles.hpp"

namespace quantModeling::slv
{
    /// What a backend's particles start from (#432, lot 3).
    struct ParticleSetup
    {
        std::size_t n_particles = 0;
        double s0 = 0.0, v0 = 0.0;
        ParticleParams params{};
        std::vector<double> K_grid, log_K;
        double uniform_log_step = 0.0; ///< log_K's spacing when uniform, else 0
        bool exact = true;             ///< form the conditional Gaussians
    };

    /**
     * @brief The calibration's particles, wherever they run: the CPU's
     *        threads (market/slv_calibration.cpp) or a GPU
     *        (src/gpu/slv_calibration.cu). calibrate_slv_leverage drives
     *        either the same way, column by column, and keeps on the host
     *        what is small and sequential: the leverage column, its
     *        regularisation, the clamped mass.
     */
    class ParticleBackend
    {
      public:
        virtual ~ParticleBackend() = default;

        /// Every particle one Euler step on draws (seed, particle, substep),
        /// its leverage read on prev_column at its spot before the step.
        virtual void step(const std::vector<double> &prev_column, double mu, double dt, std::uint32_t substep) = 0;

        /// After step(): the sums of ExactSum by strike, strike-major
        /// (sums[i * n_exact_sums + k]), formed over blocks of exact_block
        /// particles in particle order and folded in block order. Without
        /// `exact`, only the bucket sums.
        virtual void exact_sums(std::vector<double> &sums) = 0;
    };

} // namespace quantModeling::slv

#endif
