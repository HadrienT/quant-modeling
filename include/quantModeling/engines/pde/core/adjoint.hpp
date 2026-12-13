#ifndef ENGINE_PDE_CORE_ADJOINT_HPP
#define ENGINE_PDE_CORE_ADJOINT_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/lcp.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <vector>

/**
 * @file adjoint.hpp
 * @brief The reverse (adjoint) mode of the PDE building blocks (issue #568):
 *        discretise, then differentiate (Homescu 2011; Capriotti, Jiang &
 *        Macrina 2015, §4.2), by hand and without a tape of operations.
 *
 * Each routine takes the adjoint of its outputs (x_bar) and returns the
 * adjoints of its inputs: the right-hand side, the matrix's diagonals and,
 * for a complementarity problem, the floor. Matrix adjoints are
 * *accumulated*, so that the steps of a march sum into one operator adjoint;
 * vector adjoints are overwritten. The grid and the time steps are
 * constants: what is differentiated is the discrete price on a frozen grid.
 */

namespace quantModeling::pde
{
    /**
     * @brief Adjoint of x = (I + scale A)^{-1} rhs solved by Thomas's
     *        algorithm (TridiagonalSolver::solve_shifted):
     *          rhs_bar = (I + scale A)^{-T} x_bar,
     *          A_bar  += -scale rhs_bar x^T   on the three diagonals.
     */
    void solve_shifted_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &x,
                               const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar);

    /**
     * @brief Adjoint of out = in + weight A in: in_bar = out_bar + weight
     *        A^T out_bar, A_bar += weight out_bar in^T on the diagonals.
     */
    void apply_adjoint(const Tridiagonal &A, Real weight, const std::vector<Real> &in,
                       const std::vector<Real> &out_bar, std::vector<Real> &in_bar, Tridiagonal &A_bar);

    /**
     * @brief Adjoint of LcpSolver::brennan_schwartz, reverse mode through
     *        the algorithm itself: the forward elimination, then the back
     *        substitution with its floors x_i = max(y_i, g_i), each max
     *        differentiated on the branch it took (the active set, frozen).
     *        `x` is the solver's output.
     */
    void brennan_schwartz_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                  const std::vector<Real> &g, ExerciseSide side, const std::vector<Real> &x,
                                  const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar,
                                  std::vector<Real> &g_bar);

    /**
     * @brief Adjoint of LcpSolver::policy_iteration at its converged policy:
     *        the exercised rows read x_i = g_i, the others (I + scale A) x =
     *        rhs, and that reduced system is transposed. The policy is the
     *        one the solver stopped on, recomputed from its output (the same
     *        test, on the same numbers). `x` is the solver's output.
     */
    void policy_iteration_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                  const std::vector<Real> &g, const std::vector<Real> &x,
                                  const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar,
                                  std::vector<Real> &g_bar);

} // namespace quantModeling::pde

#endif
