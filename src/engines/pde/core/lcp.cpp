#include "quantModeling/engines/pde/core/lcp.hpp"

#include <algorithm>
#include <stdexcept>

namespace quantModeling::pde
{
    void LcpSolver::brennan_schwartz(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                     const std::vector<Real> &g, ExerciseSide side, std::vector<Real> &x)
    {
        const std::size_t n = A.size();
        c_.resize(n);
        d_.resize(n);
        if (side == ExerciseSide::High)
        {
            // Eliminate from the low end, substitute from the high end, where
            // the exercise region is: each node then sees its neighbour
            // towards the exercise region already floored.
            Real b = 1.0 + scale * A.diag[0];
            c_[0] = (n > 1 ? scale * A.upper[0] : 0.0) / b;
            d_[0] = rhs[0] / b;
            for (std::size_t i = 1; i < n; ++i)
            {
                const Real a = scale * A.lower[i];
                b = 1.0 + scale * A.diag[i] - a * c_[i - 1];
                c_[i] = (i + 1 < n ? scale * A.upper[i] : 0.0) / b;
                d_[i] = (rhs[i] - a * d_[i - 1]) / b;
            }
            x.resize(n);
            x[n - 1] = std::max(d_[n - 1], g[n - 1]);
            for (std::size_t i = n - 1; i-- > 0;)
                x[i] = std::max(d_[i] - c_[i] * x[i + 1], g[i]);
            return;
        }
        // Low: the mirror image, eliminating from the high end.
        Real b = 1.0 + scale * A.diag[n - 1];
        c_[n - 1] = (n > 1 ? scale * A.lower[n - 1] : 0.0) / b;
        d_[n - 1] = rhs[n - 1] / b;
        for (std::size_t i = n - 1; i-- > 0;)
        {
            const Real a = scale * A.upper[i];
            b = 1.0 + scale * A.diag[i] - a * c_[i + 1];
            c_[i] = (i > 0 ? scale * A.lower[i] : 0.0) / b;
            d_[i] = (rhs[i] - a * d_[i + 1]) / b;
        }
        x.resize(n);
        x[0] = std::max(d_[0], g[0]);
        for (std::size_t i = 1; i < n; ++i)
            x[i] = std::max(d_[i] - c_[i] * x[i - 1], g[i]);
    }

    std::size_t LcpSolver::policy_iteration(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                            const std::vector<Real> &g, std::vector<Real> &x)
    {
        const std::size_t n = A.size();
        rhs_ = rhs; // x may alias rhs
        x.resize(n);
        for (std::size_t i = 0; i < n; ++i)
            x[i] = std::max(x[i], g[i]);
        active_.assign(n, 2); // no policy yet
        lo_.resize(n);
        di_.resize(n);
        up_.resize(n);
        b_.resize(n);
        c_.resize(n);
        d_.resize(n);

        // Howard's iteration: each row takes the branch of the min that is
        // smaller at the current x, the system is solved, until no row
        // changes branch. With an M-matrix it ends in at most n + 1 solves.
        for (std::size_t it = 1; it <= n + 1; ++it)
        {
            A.apply(x, Mx_);
            bool changed = false;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real pde_row = x[i] + scale * Mx_[i] - rhs_[i];
                const char act = (x[i] - g[i] < pde_row) ? 1 : 0;
                changed = changed || act != active_[i];
                active_[i] = act;
            }
            if (!changed)
                return it - 1;
            for (std::size_t i = 0; i < n; ++i)
            {
                if (active_[i])
                {
                    lo_[i] = 0.0;
                    di_[i] = 1.0;
                    up_[i] = 0.0;
                    b_[i] = g[i];
                }
                else
                {
                    lo_[i] = scale * A.lower[i];
                    di_[i] = 1.0 + scale * A.diag[i];
                    up_[i] = scale * A.upper[i];
                    b_[i] = rhs_[i];
                }
            }
            // Thomas on the rows chosen.
            c_[0] = (n > 1 ? up_[0] : 0.0) / di_[0];
            d_[0] = b_[0] / di_[0];
            for (std::size_t i = 1; i < n; ++i)
            {
                const Real den = di_[i] - lo_[i] * c_[i - 1];
                c_[i] = (i + 1 < n ? up_[i] : 0.0) / den;
                d_[i] = (b_[i] - lo_[i] * d_[i - 1]) / den;
            }
            x[n - 1] = d_[n - 1];
            for (std::size_t i = n - 1; i-- > 0;)
                x[i] = d_[i] - c_[i] * x[i + 1];
        }
        throw std::runtime_error("policy_iteration: no convergence (the matrix is not an M-matrix?)");
    }

} // namespace quantModeling::pde
