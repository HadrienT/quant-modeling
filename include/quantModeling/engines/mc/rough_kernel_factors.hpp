#ifndef QM_ENGINES_MC_ROUGH_KERNEL_FACTORS_HPP
#define QM_ENGINES_MC_ROUGH_KERNEL_FACTORS_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::mc
{

    /**
     * @brief The rough kernel's far part as a sum of exponentials (issue #949,
     *        blueprint/wp/41-beyond-multilevel.md §6):
     *
     *            u^(H - 1/2) ~ sum_m weight[m] e^(-rate[m] u),   u in [1, n],
     *
     *        time counted in steps. With the kernel kept exact over the latest
     *        step (the hybrid scheme's own two normals), the variance of rough
     *        Bergomi then needs one Ornstein-Uhlenbeck state per term instead
     *        of the path's whole past: the hybrid multifactor scheme (Teng &
     *        Li, arXiv 2512.00448, eq. 2.3). The nodes and weights here
     *        minimise the L2 error on [1, n].
     *
     * The kernel is homogeneous, so the step size does not enter: a factor's
     * state in time units is dt^(H - 1/2) times this one's.
     */
    struct RoughKernelFactors
    {
        std::vector<Real> rate, weight; ///< per step; rates increasing
        Real relative_error = 0.0;      ///< L2 error over the kernel's L2 norm, both on [1, n]
    };

    /// `terms` exponentials for `n_steps` steps. n_steps <= 1 has no far part:
    /// empty factors. The same bits for the same arguments.
    RoughKernelFactors fit_rough_kernel(Real H, std::size_t n_steps, int terms);

    /**
     * @brief The scheme built on those factors, for a uniform grid of n_steps
     *        steps of dt. With I_i = sqrt(2H) int_0^{t_i} (t_i - s)^(H - 1/2) dW1
     *        and Y_m the factors, one step reads two normals z0 (W1's) and z1
     *        (what the latest step's Volterra integral does not share with it):
     *
     *            p_m = decay[m] Y_m
     *            I   = near0 z0 + near1 z1 + sum_m p_m
     *            Y_m = p_m + gain0[m] z0 + gain1[m] z1
     *
     * The factors hold their kernel weight and sqrt(2H), so a step has no
     * other coefficient. `variance[i]` is the variance of I_i as the scheme
     * draws it, not t^(2H): with it as the Wick exponential's compensator,
     * E[V(t_i)] = xi0(t_i) exactly.
     */
    struct RoughFactorScheme
    {
        Real near0 = 0.0, near1 = 0.0;
        std::vector<Real> decay, gain0, gain1; ///< `terms` each; zeros where the grid needs fewer
        std::vector<Real> variance;            ///< i = 0 .. n_steps

        std::size_t terms() const { return decay.size(); }
    };

    RoughFactorScheme rough_factor_scheme(Real H, Real dt, std::size_t n_steps, int terms);

} // namespace quantModeling::mc

#endif // QM_ENGINES_MC_ROUGH_KERNEL_FACTORS_HPP
