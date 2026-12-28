#ifndef MARKET_SMILE_NODES_HPP
#define MARKET_SMILE_NODES_HPP

#include "quantModeling/core/types.hpp"

#include <vector>

/**
 * @file
 * @brief An implied-vol surface reduced to the vols of the smile at a few fixed
 *        moneynesses, its nodes, at each pillar maturity.
 *
 * The finer sibling of market/smile_factors.hpp: a parabola misses the shape of
 * the smile between the strikes, which was most of the P&L a delta- and
 * vega-hedged book of S&P 500 options left unexplained
 * (blueprint/wp/40-exotic-desk.md, sections 10 to 12). On one expiry T, with F
 * its forward and x = ln(K / F) / sqrt(T), the vol is the natural cubic spline
 * through the nodes: straight beyond the first and the last, and flat beyond
 * the range the quotes were taken from.
 *
 * As there, a surface to follow a risk from day to day and not one to price from:
 * nothing keeps it free of arbitrage.
 */
namespace quantModeling
{
    struct SmileNodeGrid
    {
        /// Increasing, closer together near the money, where the vega is. The
        /// default is the set section 12 retained.
        std::vector<Real> nodes = {-1.0, -0.6, -0.35, -0.15, 0.0, 0.15, 0.35};
        /// The range of x the quotes are taken from, around the nodes.
        Real lowest = -1.5, highest = 0.8;

        bool operator==(const SmileNodeGrid &) const = default;

        /// @throws InvalidInput for fewer than three nodes, nodes that do not
        ///         increase, or a range that does not hold them and x = 0.
        void check() const;
    };

    /// The smile of one maturity: a vol per node of the grid.
    class SmileNodes
    {
      public:
        /// @throws InvalidInput unless there is one finite vol > 0 a node.
        SmileNodes(const SmileNodeGrid &grid, std::vector<Real> vols);

        Real vol(Real x) const;
        /// dvol/dx.
        Real slope(Real x) const;
        const std::vector<Real> &vols() const { return vols_; }

      private:
        SmileNodeGrid grid_;
        std::vector<Real> vols_, bends_; ///< bends: the second derivatives at the nodes
    };

    /// The least-squares spline through the quotes of one expiry inside the
    /// grid's range, every quote with the same weight. A small penalty on the
    /// squared second derivative (5e-6 times its integral) settles the nodes no
    /// quote is near. A node's vol is 1 % at least.
    /// @throws InvalidInput for fewer than five quotes in the range, or a
    ///         strike, forward, expiry or vol that is not finite and > 0.
    SmileNodes fit_smile_nodes(const std::vector<Real> &strikes, const std::vector<Real> &vols, Real forward,
                               Time expiry, const SmileNodeGrid &grid = {});

    /// The nodes of a surface on increasing maturities. Between two of them
    /// each node is linear in total variance; outside, flat.
    struct SmileNodeCurve
    {
        SmileNodeGrid grid;
        std::vector<Time> expiries;
        std::vector<std::vector<Real>> vols; ///< one row an expiry, one vol a node

        SmileNodes at(Time t) const;

        /// The same surface seen on other maturities.
        SmileNodeCurve on(const std::vector<Time> &pillars) const;

        /// @throws InvalidInput when empty, not increasing or not finite.
        void check() const;
    };
} // namespace quantModeling

#endif
