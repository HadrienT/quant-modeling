#ifndef ENGINE_PDE_CORE_TRIDIAGONAL_HPP
#define ENGINE_PDE_CORE_TRIDIAGONAL_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief A tridiagonal matrix by its three diagonals, row i being
     *        lower[i] x[i-1] + diag[i] x[i] + upper[i] x[i+1]
     *        (lower[0] and upper[n-1] are ignored).
     */
    struct Tridiagonal
    {
        std::vector<Real> lower, diag, upper;

        explicit Tridiagonal(std::size_t n = 0)
            : lower(n, 0.0), diag(n, 0.0), upper(n, 0.0) {}
        std::size_t size() const noexcept { return diag.size(); }

        /// out = this * in.
        void apply(const std::vector<Real> &in, std::vector<Real> &out) const
        {
            const std::size_t n = size();
            out.resize(n);
            if (n == 1)
            {
                out[0] = diag[0] * in[0];
                return;
            }
            out[0] = diag[0] * in[0] + upper[0] * in[1];
            for (std::size_t i = 1; i + 1 < n; ++i)
                out[i] = lower[i] * in[i - 1] + diag[i] * in[i] + upper[i] * in[i + 1];
            out[n - 1] = lower[n - 1] * in[n - 2] + diag[n - 1] * in[n - 1];
        }
    };

    /**
     * @brief Thomas's algorithm, with a reusable workspace. No pivoting: the
     *        systems it solves, I - theta dt L with L an M-matrix-like
     *        operator, are diagonally dominant.
     */
    class TridiagonalSolver
    {
      public:
        /// Solves (I + scale * A) x = rhs, with A given by its diagonals.
        /// `x` may alias `rhs`.
        void solve_shifted(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                           std::vector<Real> &x)
        {
            const std::size_t n = A.size();
            c_.resize(n);
            d_.resize(n);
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
            x[n - 1] = d_[n - 1];
            for (std::size_t i = n - 1; i-- > 0;)
                x[i] = d_[i] - c_[i] * x[i + 1];
        }

      private:
        std::vector<Real> c_, d_;
    };

} // namespace quantModeling::pde

#endif
