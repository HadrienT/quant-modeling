#ifndef ENGINE_PDE_CORE_OPERATOR_1D_HPP
#define ENGINE_PDE_CORE_OPERATOR_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief Coefficients of the generator on x = ln(S/F(t)):
     *          L u = a (u_xx - u_x) + b u_x + c u.
     *
     * The first term is the diffusion with its Ito convexity correction.
     * Under a model where S/F(t) is a martingale, b = 0 and c = 0.
     */
    struct Coefficients1D
    {
        std::vector<Real> a, b, c;

        void resize(std::size_t n)
        {
            a.assign(n, 0.0);
            b.assign(n, 0.0);
            c.assign(n, 0.0);
        }
    };

    /**
     * @brief The semi-discrete operator L as a tridiagonal matrix.
     *
     * **Interior.** u_xx - u_x = y^2 u_yy with y = e^x, discretised as a
     * difference of the slopes in y:
     *   (u_xx - u_x)_i ~ 2/(h0 + h1) [ (u_{i+1} - u_i)/expm1(h1)
     *                                 - (u_i - u_{i-1})/(-expm1(-h0)) ].
     * The scheme is second order, and its off-diagonal weights are positive
     * (an M-matrix, so it is monotone). It annihilates both 1 and e^x
     * exactly: the discrete forward is a martingale, put-call parity holds
     * to rounding, and the forward Fokker-Planck scheme (P2) conserves mass
     * and the forward. b u_x takes central differences, and c the diagonal.
     * Where a cell is so drift-dominated that central differences break
     * down (a cell Peclet number past 1e3, a vol near 0, #593), b u_x is
     * upwinded as a one-sided slope in y instead. That slope is exact on 1
     * and e^x too, so the cell stays monotone and martingale.
     *
     * **Boundaries.** Both ends take "linear in S", V_SS = 0
     * (Windcliff, Forsyth & Vetzal 2004), which depends on no product
     * (blueprint/wp/33-pde.md §4.3). It zeroes the first term, leaving
     * b u_x (one-sided) + c u. With b = c = 0 the boundary value is frozen,
     * as the far-field limit of the forward value is.
     */
    void build_operator(const Grid1D &grid, const Coefficients1D &coef, Tridiagonal &L);

    /// The adjoint of build_operator (issue #568): from dV/dL on the three
    /// diagonals to dV/da, dV/db, dV/dc on the nodes (coef_bar, resized and
    /// overwritten). The upwinding switch is taken as build_operator takes
    /// it, from coef: a branch, frozen.
    void build_operator_adjoint(const Grid1D &grid, const Coefficients1D &coef, const Tridiagonal &L_bar,
                                Coefficients1D &coef_bar);

    /// u_y and u_yy at an interior node, y = e^x: the slopes in y on each
    /// side, combined to second order. Exact for u linear in y.
    struct NodeDerivatives
    {
        Real uy = 0.0;
        Real uyy = 0.0;
    };
    NodeDerivatives derivatives_in_y(const Grid1D &grid, const std::vector<Real> &u, std::size_t i);

} // namespace quantModeling::pde

#endif
