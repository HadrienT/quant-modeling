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

    struct MarchSettings
    {
        PdeScheme scheme = PdeScheme::CrankNicolsonRannacher;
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
     */
    void march(std::vector<Real> &u, Time tau0, Time tau1, std::size_t steps,
               const MarchSettings &settings, IOperatorProvider &L, bool smooth_start = true);

} // namespace quantModeling::pde

#endif
