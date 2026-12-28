#include "quantModeling/market/smile_nodes.hpp"

#include "quantModeling/market/smile_factors.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// Times the integral of the squared second derivative: a smile bending
        /// by 1 over the whole range costs as much as one quote missed by 0.3
        /// vol point.
        constexpr Real kPenalty = 5e-6;
        constexpr Real kLeastVol = 0.01;
        constexpr std::size_t kLeastQuotes = 5;

        [[noreturn]] void fail(const std::string &what)
        {
            throw InvalidInput("smile nodes: " + what);
        }

        Eigen::Index at(std::size_t i)
        {
            return static_cast<Eigen::Index>(i);
        }

        /// The second derivatives of the natural spline at its nodes, as a
        /// matrix on its values there.
        Eigen::MatrixXd second_derivatives(const std::vector<Real> &x)
        {
            const Eigen::Index n = at(x.size());
            Eigen::MatrixXd a = Eigen::MatrixXd::Identity(n, n), b = Eigen::MatrixXd::Zero(n, n);
            for (std::size_t k = 1; k + 1 < x.size(); ++k)
            {
                const Eigen::Index i = at(k);
                const Real before = x[k] - x[k - 1], after = x[k + 1] - x[k];
                a(i, i - 1) = before / 6.0;
                a(i, i) = (before + after) / 3.0;
                a(i, i + 1) = after / 6.0;
                b(i, i - 1) = 1.0 / before;
                b(i, i) = -1.0 / before - 1.0 / after;
                b(i, i + 1) = 1.0 / after;
            }
            return a.partialPivLu().solve(b);
        }

        /// A quantity of the spline at one x: a combination of the vols and of
        /// the second derivatives at the ends of one interval.
        struct Weights
        {
            std::size_t i; ///< the interval's first node
            Real vol0, vol1, bend0, bend1;

            Real of(const std::vector<Real> &vols, const std::vector<Real> &bends) const
            {
                return vol0 * vols[i] + vol1 * vols[i + 1] + bend0 * bends[i] + bend1 * bends[i + 1];
            }
        };

        Weights slope_at(const std::vector<Real> &nodes, Real x)
        {
            const Real inside = std::clamp(x, nodes.front(), nodes.back());
            const std::size_t above =
                static_cast<std::size_t>(std::upper_bound(nodes.begin(), nodes.end(), inside) - nodes.begin());
            const std::size_t i = std::min(above, nodes.size() - 1) - 1;
            const Real h = nodes[i + 1] - nodes[i], b = (inside - nodes[i]) / h, a = 1.0 - b;
            return {i, -1.0 / h, 1.0 / h, (1.0 - 3.0 * a * a) * h / 6.0, (3.0 * b * b - 1.0) * h / 6.0};
        }

        /// Straight beyond the nodes.
        Weights vol_at(const std::vector<Real> &nodes, Real x)
        {
            const Weights slope = slope_at(nodes, x);
            const std::size_t i = slope.i;
            const Real inside = std::clamp(x, nodes.front(), nodes.back()), past = x - inside;
            const Real h = nodes[i + 1] - nodes[i], b = (inside - nodes[i]) / h, a = 1.0 - b;
            return {i, a + past * slope.vol0, b + past * slope.vol1, (a * a * a - a) * h * h / 6.0 + past * slope.bend0,
                    (b * b * b - b) * h * h / 6.0 + past * slope.bend1};
        }
    } // namespace

    void SmileNodeGrid::check() const
    {
        if (nodes.size() < 3)
            fail("at least three nodes are needed");
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (!std::isfinite(nodes[i]) || (i > 0 && !(nodes[i] > nodes[i - 1])))
                fail("the nodes must be finite and increasing");
        if (!std::isfinite(lowest) || !std::isfinite(highest) || !(lowest <= nodes.front()) ||
            !(highest >= nodes.back()) || !(lowest < 0.0) || !(highest > 0.0))
            fail("the range must hold the nodes and the money");
    }

    SmileNodes::SmileNodes(const SmileNodeGrid &grid, std::vector<Real> vols)
        : grid_(grid), vols_(std::move(vols))
    {
        grid_.check();
        if (vols_.size() != grid_.nodes.size())
            fail("one vol per node");
        for (const Real v : vols_)
            if (!(v > 0.0) || !std::isfinite(v))
                fail("a vol must be finite and > 0");
        const Eigen::VectorXd bends =
            second_derivatives(grid_.nodes) * Eigen::Map<const Eigen::VectorXd>(vols_.data(), at(vols_.size()));
        bends_.assign(bends.data(), bends.data() + bends.size());
    }

    Real SmileNodes::vol(Real x) const
    {
        return vol_at(grid_.nodes, std::clamp(x, grid_.lowest, grid_.highest)).of(vols_, bends_);
    }

    Real SmileNodes::slope(Real x) const
    {
        return x < grid_.lowest || x > grid_.highest ? 0.0 : slope_at(grid_.nodes, x).of(vols_, bends_);
    }

    SmileNodes fit_smile_nodes(const std::vector<Real> &strikes, const std::vector<Real> &vols, Real forward,
                               Time expiry, const SmileNodeGrid &grid)
    {
        grid.check();
        if (strikes.size() != vols.size())
            fail("one vol per strike");
        const auto positive = [](Real v, const char *what)
        {
            if (!(v > 0.0) || !std::isfinite(v))
                fail(std::string(what) + " must be finite and > 0");
        };
        positive(forward, "the forward");
        positive(expiry, "the expiry");
        std::vector<Real> x, y;
        for (std::size_t i = 0; i < strikes.size(); ++i)
        {
            positive(strikes[i], "a strike");
            positive(vols[i], "a vol");
            const Real m = smile_moneyness(strikes[i], forward, expiry);
            if (m >= grid.lowest && m <= grid.highest)
            {
                x.push_back(m);
                y.push_back(vols[i]);
            }
        }
        if (x.size() < kLeastQuotes)
            fail("at least five quotes in the range are needed");

        // The spline at each quote as a row on the node vols.
        const std::vector<Real> &nodes = grid.nodes;
        const std::size_t n = nodes.size();
        const Eigen::MatrixXd bend = second_derivatives(nodes);
        Eigen::MatrixXd rows = Eigen::MatrixXd::Zero(at(x.size()), at(n));
        for (std::size_t q = 0; q < x.size(); ++q)
        {
            const Weights w = vol_at(nodes, x[q]);
            rows(at(q), at(w.i)) += w.vol0;
            rows(at(q), at(w.i + 1)) += w.vol1;
            rows.row(at(q)) += w.bend0 * bend.row(at(w.i)) + w.bend1 * bend.row(at(w.i + 1));
        }
        // The integral of the squared second derivative, linear on each interval.
        Eigen::MatrixXd mass = Eigen::MatrixXd::Zero(at(n), at(n));
        for (std::size_t i = 0; i + 1 < n; ++i)
        {
            const Real h = nodes[i + 1] - nodes[i];
            mass(at(i), at(i)) += h / 3.0;
            mass(at(i + 1), at(i + 1)) += h / 3.0;
            mass(at(i), at(i + 1)) += h / 6.0;
            mass(at(i + 1), at(i)) += h / 6.0;
        }
        const Eigen::MatrixXd normal = rows.transpose() * rows + kPenalty * bend.transpose() * mass * bend;
        const Eigen::VectorXd fitted =
            normal.ldlt().solve(rows.transpose() * Eigen::Map<const Eigen::VectorXd>(y.data(), at(y.size())));
        std::vector<Real> out(n);
        for (std::size_t i = 0; i < n; ++i)
            out[i] = std::max(fitted(at(i)), kLeastVol);
        return SmileNodes(grid, std::move(out));
    }

    void SmileNodeCurve::check() const
    {
        grid.check();
        if (expiries.empty() || expiries.size() != vols.size())
            fail("one row of vols per expiry, at least one expiry");
        for (std::size_t i = 0; i < expiries.size(); ++i)
        {
            if (!(expiries[i] > (i ? expiries[i - 1] : 0.0)) || !std::isfinite(expiries[i]))
                fail("the expiries must be > 0 and increasing");
            if (vols[i].size() != grid.nodes.size())
                fail("one vol per node");
            for (const Real v : vols[i])
                if (!(v > 0.0) || !std::isfinite(v))
                    fail("a vol must be finite and > 0");
        }
    }

    SmileNodes SmileNodeCurve::at(Time t) const
    {
        if (t <= expiries.front())
            return SmileNodes(grid, vols.front());
        if (t >= expiries.back())
            return SmileNodes(grid, vols.back());
        const std::size_t i =
            static_cast<std::size_t>(std::upper_bound(expiries.begin(), expiries.end(), t) - expiries.begin());
        const Time t0 = expiries[i - 1], t1 = expiries[i];
        const Real w = (t - t0) / (t1 - t0);
        std::vector<Real> here(grid.nodes.size());
        for (std::size_t k = 0; k < here.size(); ++k)
        {
            const Real v0 = vols[i - 1][k], v1 = vols[i][k];
            here[k] = std::sqrt(((1.0 - w) * v0 * v0 * t0 + w * v1 * v1 * t1) / t);
        }
        return SmileNodes(grid, std::move(here));
    }

    SmileNodeCurve SmileNodeCurve::on(const std::vector<Time> &pillars) const
    {
        check();
        SmileNodeCurve out;
        out.grid = grid;
        out.expiries = pillars;
        for (const Time t : pillars)
            out.vols.push_back(at(t).vols());
        out.check();
        return out;
    }
} // namespace quantModeling
