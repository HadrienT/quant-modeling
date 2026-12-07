#ifndef ENGINE_PDE_CORE_GRID_HPP
#define ENGINE_PDE_CORE_GRID_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A non-uniform 1D grid: strictly increasing nodes x_0 < ... < x_n
     *        (blueprint/wp/33-pde.md §4.2).
     */
    struct Grid1D
    {
        std::vector<Real> x;
        /// The index of the anchor node (the spot): x[anchor] is the anchor
        /// exactly, so the price is read off a node, not interpolated.
        std::size_t anchor = 0;

        std::size_t size() const noexcept { return x.size(); }
    };

    /**
     * @brief Nodes concentrated around `center` by a sinh map (Tavella &
     *        Randall 2000; in 't Hout & Foulon 2010): x = center + alpha
     *        sinh(xi), xi uniform. A smaller alpha concentrates more; the
     *        spacing near the center is about alpha times the xi step.
     *
     * The xi grid is shifted, not stretched, so that `anchor` falls exactly
     * on a node: the map stays smooth (no node is moved on its own) and the
     * domain moves by less than one xi step from [lo, hi].
     *
     * @param intervals  the number of cells; the grid has intervals + 1 nodes.
     */
    Grid1D make_sinh_grid(Real lo, Real hi, Real center, Real alpha,
                          std::size_t intervals, Real anchor);

    /**
     * @brief Nodes concentrated around several centers, with several points
     *        exactly on nodes (barriers, the spot), the ends included.
     *
     * The node density is sum_k 1 / sqrt(1 + ((x - c_k)/alpha)^2), so with
     * one center the map is make_sinh_grid's. Its primitive
     * J(x) = sum_k alpha asinh((x - c_k)/alpha) is cut at the anchors; each
     * piece takes a share of the intervals in proportion to its J-length
     * (largest remainders, one at least), and its nodes sit at equal steps
     * of J. A node is therefore never moved on its own: the spacing changes
     * smoothly except by a factor 1 + O(1/intervals) across an anchor.
     *
     * @param anchors  points of (lo, hi) to put on nodes; `spot` must be one.
     *                 Grid1D::anchor is the spot's node.
     */
    Grid1D make_anchored_grid(Real lo, Real hi, const std::vector<Real> &centers, Real alpha,
                              std::size_t intervals, std::vector<Real> anchors, Real spot);

} // namespace quantModeling::pde

#endif
