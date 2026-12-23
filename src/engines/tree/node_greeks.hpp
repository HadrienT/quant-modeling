#ifndef QM_SRC_ENGINES_TREE_NODE_GREEKS_HPP
#define QM_SRC_ENGINES_TREE_NODE_GREEKS_HPP

#include "quantModeling/core/types.hpp"

namespace quantModeling::tree
{
    // Delta and gamma from the values at neighbouring nodes of one step of the
    // tree (Hull, Options, Futures, and Other Derivatives, 11th ed., section
    // 21.1, eq. 21.8 and 21.9, pp. 476-477). The nodes are S / ratio, S and
    // S * ratio. All of them share the lattice's position against the strike,
    // so its error is smooth from one to the next and is not amplified by the
    // difference, as it is between trees rebuilt at bumped spots (#832).
    // The estimates are those of the step they are read at, not of today: an
    // error of order one in the step, like the price's own.
    //
    // Not within about one node of an American's exercise boundary: gamma jumps
    // to 0 there, and nodes on both sides of the boundary mix the two regions,
    // even for a spot that should be exercised now. Delta's largest error falls
    // like the node spacing (order one half in the step), gamma's stays about
    // half of the jump at any step count.

    /// Hull's eq. 21.8: the slope between the two outer nodes.
    inline Real node_delta(Real S, Real ratio, Real f_down, Real f_up)
    {
        return (f_up - f_down) / (S * (ratio - 1.0 / ratio));
    }

    /// Hull's eq. 21.9: the change of slope between the two halves, over the
    /// distance between their midpoints.
    inline Real node_gamma(Real S, Real ratio, Real f_down, Real f_mid, Real f_up)
    {
        const Real h_up = S * (ratio - 1.0), h_down = S * (1.0 - 1.0 / ratio);
        return ((f_up - f_mid) / h_up - (f_mid - f_down) / h_down) / (0.5 * (h_up + h_down));
    }
} // namespace quantModeling::tree

#endif
