#ifndef ENGINE_PDE_CORE_TIME_STEPPING_HPP
#define ENGINE_PDE_CORE_TIME_STEPPING_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/scheme.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief The operator L at a time to maturity tau. The returned
     *        reference may be invalidated by the next call.
     */
    class IOperatorProvider
    {
      public:
        virtual ~IOperatorProvider() = default;
        virtual const Tridiagonal &at(Time tau) = 0;
    };

    /**
     * @brief A constraint on the implicit solves of a march, such as early
     *        exercise: solves (I + scale A) x = rhs under it, x being the
     *        values at the time to maturity tau. `x` holds the previous
     *        values on entry and may alias `rhs`.
     */
    class IStepConstraint
    {
      public:
        virtual ~IStepConstraint() = default;
        virtual void solve(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                           std::vector<Real> &x, Time tau) = 0;
    };

    struct MarchSettings
    {
        /// Auto is resolved by the caller (solve_pde_1d); march refuses it.
        PdeScheme scheme = PdeScheme::Auto;
        /// Crank-Nicolson steps replaced, after a non-smooth start, by two
        /// implicit Euler half steps each (Giles & Carter 2006 use 2).
        std::size_t rannacher_steps = 2;
    };

    /**
     * @brief Solves u_tau = L(tau) u from tau0 to tau1 in `steps` equal
     *        steps, in place.
     *
     * @param smooth_start  whether u is non-smooth at tau0 (a payoff, or the
     *        values just after an event): Crank-Nicolson then starts with
     *        Rannacher's implicit half steps. TR-BDF2 needs no start-up.
     * @param constraint  if set, every implicit solve goes through it
     *        (American exercise: each stage is a complementarity problem).
     */
    void march(std::vector<Real> &u, Time tau0, Time tau1, std::size_t steps,
               const MarchSettings &settings, IOperatorProvider &L, bool smooth_start = true,
               IStepConstraint *constraint = nullptr);

} // namespace quantModeling::pde

#endif
