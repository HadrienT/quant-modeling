#ifndef ENGINE_PDE_CORE_TIME_STEPPING_HPP
#define ENGINE_PDE_CORE_TIME_STEPPING_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/scheme.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <cstddef>
#include <stdexcept>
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

        /// The adjoint of one use of at(tau): L_bar holds dV/dL(tau) on the
        /// three diagonals for that use; the provider turns it into the
        /// sensitivities of the parameters L(tau) was built from (issue
        /// #568). Called by march_adjoint, once per use, in reverse order.
        virtual void adjoint(Time /*tau*/, const Tridiagonal & /*L_bar*/)
        {
            throw std::logic_error("IOperatorProvider: this operator has no adjoint");
        }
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

        /// The adjoint of one solve: from x_bar (dV/dx, x the solve's
        /// output) to rhs_bar (overwritten) and A_bar (accumulated); the
        /// constraint's own parameters (the floor) are its own business.
        virtual void solve_adjoint(const Tridiagonal & /*A*/, Real /*scale*/, const std::vector<Real> & /*rhs*/,
                                   const std::vector<Real> & /*x*/, Time /*tau*/,
                                   const std::vector<Real> & /*x_bar*/, std::vector<Real> & /*rhs_bar*/,
                                   Tridiagonal & /*A_bar*/)
        {
            throw std::logic_error("IStepConstraint: this constraint has no adjoint");
        }
    };

    /// What march_adjoint needs of a march: every vector it produced, in
    /// order, its input first (the right-hand sides are recomputed).
    struct MarchTape
    {
        std::vector<std::vector<Real>> states;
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
     * @param tape  if set, records what march_adjoint needs.
     */
    void march(std::vector<Real> &u, Time tau0, Time tau1, std::size_t steps,
               const MarchSettings &settings, IOperatorProvider &L, bool smooth_start = true,
               IStepConstraint *constraint = nullptr, MarchTape *tape = nullptr);

    /**
     * @brief The discrete adjoint of march (issue #568): u_bar holds dV/du at
     *        tau1 on entry and dV/du at tau0 on return; every use of the
     *        operator is handed its adjoint (IOperatorProvider::adjoint), and
     *        every constrained solve is reversed by the constraint. The same
     *        arguments as the march, and its tape. Each step costs about one
     *        forward step: a transposed tridiagonal solve per implicit solve.
     */
    void march_adjoint(std::vector<Real> &u_bar, Time tau0, Time tau1, std::size_t steps,
                       const MarchSettings &settings, IOperatorProvider &L, bool smooth_start,
                       IStepConstraint *constraint, const MarchTape &tape);

} // namespace quantModeling::pde

#endif
