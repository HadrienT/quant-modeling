#ifndef QM_ENGINES_XVA_BERMUDAN_NODES_HPP
#define QM_ENGINES_XVA_BERMUDAN_NODES_HPP

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include <cstddef>
#include <functional>
#include <vector>

namespace quantModeling
{

    /**
     * @brief The continuation value of a Hull-White Bermudan at every date of
     *        an exposure grid, as piecewise polynomials of the state
     *        (blueprint/wp/23-xva.md §14.25; issue #946).
     *
     * The state's transition is an exact Gaussian, so a value on nodes at one
     * exercise date gives the value at any earlier date and state by a closed
     * form: the lattice's (HullWhiteBermudanLattice::value). It is asked at a
     * few nodes a date and interpolated between them, where a regression
     * estimates the same function from the noise of a pilot's paths.
     *
     * **The cells.** The value bends around the exercise boundary carried back
     * to the date, over the standard deviation the state still has to go: one
     * day's move on the day before an exercise. The cells grow with their
     * distance to that point, and one is cut in two while the last
     * coefficients of its polynomial say it is not resolved. Each holds the
     * interpolant of degree 6 at the Chebyshev-Lobatto points: neighbours
     * share a node, so the value is continuous. Beyond the range asked for,
     * it is prolonged by its tangent.
     *
     * The result is a BucketedRegression, the form a fit takes: the host, the
     * device and the exercise rule read it the same way.
     *
     * @param lattice  must cover the range.
     * @param times    the exposure grid.
     * @param exercise grid index of each right, increasing.
     * @param right    right(k, x): what exercising the k-th right is worth at
     *                 the state x of its date.
     * @param range    the states to cover, per grid date.
     * @return one per grid date; empty from the last exercise date on.
     */
    std::vector<BucketedRegression> bermudan_continuation(const HullWhiteBermudanLattice &lattice,
                                                          const HullWhiteCurveModel &model,
                                                          const std::vector<Time> &times,
                                                          const std::vector<std::size_t> &exercise,
                                                          const std::function<Real(std::size_t, Real)> &right,
                                                          const StateRange &range);

} // namespace quantModeling

#endif // QM_ENGINES_XVA_BERMUDAN_NODES_HPP
