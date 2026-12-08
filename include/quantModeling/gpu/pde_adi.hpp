#ifndef GPU_PDE_ADI_HPP
#define GPU_PDE_ADI_HPP

#include <cstddef>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/gpu/device.hpp"

/**
 * @file pde_adi.hpp
 * @brief The 2D ADI backward solve on a GPU, for a batch of problems that
 *        share one operator (blueprint/wp/33-pde.md lot G, issue #463):
 *        a strip of strikes, the shape a smile or a calibration asks for.
 *
 * The CPU builds the operator (pde_solver_2d.cpp's SplitOperator) and the
 * terminal values; the GPU runs the same steps (modified Craig-Sneyd,
 * Douglas theta = 1 for the damping half steps) with one thread per line of
 * each problem's tridiagonal solves, the batch index fastest in memory so
 * that a warp's loads are contiguous. Nothing is reduced across threads:
 * the result does not depend on the launch, and it agrees with the CPU's
 * within the WP 26 tolerance (FMA contraction differs).
 */

namespace quantModeling::gpu
{
    /// A constant split operator on an nx x nv grid, by its diagonals.
    struct AdiOperator2D
    {
        std::size_t nx = 0, nv = 0;
        /// A1: line j of x at [j nx, (j + 1) nx).
        std::vector<Real> l1_lo, l1_di, l1_up;
        /// A2: line i of v at [i nv, (i + 1) nv).
        std::vector<Real> l2_lo, l2_di, l2_up;
        /// A0's coefficient rho xi L v at i + nx j (0 on the edges), and the
        /// central first-derivative weights at each interior node of x and v
        /// (3 a node: previous, own, next).
        std::vector<Real> mix, wx, wv;
    };

    /// One backward step: modified Craig-Sneyd (theta 1/3) or Douglas.
    struct AdiStep
    {
        Real dt = 0.0;
        bool douglas = false;
        Real theta = 1.0 / 3.0;
    };

    /**
     * @brief Applies `steps` in order to the batch `u` (B problems, value of
     *        problem b at node (i, j) in u[b + B (i + nx j)]), in place, on
     *        `device`. Splits the batch to half the free memory. Throws
     *        GpuUnavailable without a CUDA build or device, or out of memory.
     */
    void adi_backward_batch(const AdiOperator2D &op, const std::vector<AdiStep> &steps, std::vector<Real> &u,
                            std::size_t batch, int device = 0);

} // namespace quantModeling::gpu

#endif
