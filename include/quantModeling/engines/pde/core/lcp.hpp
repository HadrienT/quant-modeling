#ifndef ENGINE_PDE_CORE_LCP_HPP
#define ENGINE_PDE_CORE_LCP_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::pde
{
    /// Where the exercise region lies on the grid: at small x (a put) or at
    /// large x (a call).
    enum class ExerciseSide
    {
        Low,
        High
    };

    /// How a time step with early exercise is solved (blueprint/wp/33-pde.md
    /// §4.5).
    enum class LcpMethod
    {
        /// Brennan-Schwartz when the exercise value is monotone on the grid
        /// (one exercise boundary), policy iteration otherwise.
        Auto,
        /// Brennan & Schwartz (1977): one Thomas sweep with the floor taken
        /// in the back substitution. O(n), and exact when the exercise
        /// region is one interval at an end of the grid (Jaillet, Lamberton
        /// & Lapeyre 1990).
        BrennanSchwartz,
        /// Howard's policy iteration (Reisinger & Witte 2012): exact for any
        /// exercise region, a few tridiagonal solves per step.
        PolicyIteration
    };

    /**
     * @brief Solves the linear complementarity problem of an implicit step
     *        with early exercise:
     *            min((I + scale A) x - rhs, x - g) = 0,
     *        that is x >= g, (I + scale A) x >= rhs, one of them an
     *        equality on every row. (I + scale A) must be an M-matrix.
     */
    class LcpSolver
    {
      public:
        /// `x` may alias `rhs`.
        void brennan_schwartz(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                              const std::vector<Real> &g, ExerciseSide side, std::vector<Real> &x);

        /// `x` holds the starting guess (the previous step's values do) and
        /// may alias `rhs`. Returns the number of tridiagonal solves.
        std::size_t policy_iteration(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                     const std::vector<Real> &g, std::vector<Real> &x);

      private:
        std::vector<Real> c_, d_, rhs_, lo_, di_, up_, b_, Mx_;
        std::vector<char> active_;
    };

} // namespace quantModeling::pde

#endif
