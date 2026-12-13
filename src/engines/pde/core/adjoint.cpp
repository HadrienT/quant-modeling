#include "quantModeling/engines/pde/core/adjoint.hpp"

#include <cstddef>

namespace quantModeling::pde
{
    namespace
    {
        /**
         * Reverse mode of Thomas's algorithm on the matrix M given by its
         * diagonals, with an optional floor taken in the back substitution
         * (Brennan-Schwartz). `reversed` eliminates from the high end and
         * substitutes from the low end, as brennan_schwartz does for
         * ExerciseSide::Low. The forward pass is recomputed from `rhs` (the
         * same operations, so the same numbers), and each floor is
         * differentiated on the branch std::max took.
         *
         * rhs_bar is overwritten; lo_bar, di_bar, up_bar and g_bar are
         * accumulated.
         */
        void thomas_adjoint(const std::vector<Real> &lo, const std::vector<Real> &di, const std::vector<Real> &up,
                            const std::vector<Real> &rhs, const std::vector<Real> *g, bool reversed,
                            const std::vector<Real> &x, std::vector<Real> xb, std::vector<Real> &rhs_bar,
                            std::vector<Real> &lo_bar, std::vector<Real> &di_bar, std::vector<Real> &up_bar,
                            std::vector<Real> *g_bar)
        {
            const std::size_t n = di.size();
            const auto P = [&](std::size_t k)
            { return reversed ? n - 1 - k : k; };
            // The coefficient on the row's neighbour already eliminated
            // ("prev") and on the one substituted first ("next").
            const std::vector<Real> &prev_of = reversed ? up : lo;
            const std::vector<Real> &next_of = reversed ? lo : up;
            std::vector<Real> &prev_bar = reversed ? up_bar : lo_bar;
            std::vector<Real> &next_bar = reversed ? lo_bar : up_bar;

            std::vector<Real> b(n), c(n, 0.0), d(n);
            b[0] = di[P(0)];
            c[0] = (n > 1 ? next_of[P(0)] : 0.0) / b[0];
            d[0] = rhs[P(0)] / b[0];
            for (std::size_t k = 1; k < n; ++k)
            {
                const Real a = prev_of[P(k)];
                b[k] = di[P(k)] - a * c[k - 1];
                c[k] = (k + 1 < n ? next_of[P(k)] : 0.0) / b[k];
                d[k] = (rhs[P(k)] - a * d[k - 1]) / b[k];
            }

            // Back substitution, reversed: it ran from k = n - 1 down to 0.
            std::vector<Real> db(n, 0.0), cb(n, 0.0), bb(n, 0.0);
            for (std::size_t k = 0; k < n; ++k)
            {
                const Real xk_bar = xb[P(k)];
                const bool last = k + 1 == n;
                const Real y = last ? d[k] : d[k] - c[k] * x[P(k + 1)];
                const bool free = g == nullptr || !(y < (*g)[P(k)]);
                if (free)
                {
                    db[k] += xk_bar;
                    if (!last)
                    {
                        cb[k] -= xk_bar * x[P(k + 1)];
                        xb[P(k + 1)] -= xk_bar * c[k];
                    }
                }
                else
                    (*g_bar)[P(k)] += xk_bar;
            }

            // Forward elimination, reversed.
            rhs_bar.assign(n, 0.0);
            for (std::size_t k = n - 1; k >= 1; --k)
            {
                const Real a = prev_of[P(k)];
                const Real t = db[k] / b[k];
                rhs_bar[P(k)] = t;
                Real a_bar = -t * d[k - 1];
                db[k - 1] -= t * a;
                bb[k] -= t * d[k];
                if (k + 1 < n)
                {
                    next_bar[P(k)] += cb[k] / b[k];
                    bb[k] -= cb[k] * c[k] / b[k];
                }
                di_bar[P(k)] += bb[k];
                a_bar -= bb[k] * c[k - 1];
                cb[k - 1] -= bb[k] * a;
                prev_bar[P(k)] += a_bar;
            }
            const Real t = db[0] / b[0];
            rhs_bar[P(0)] = t;
            bb[0] -= t * d[0];
            if (n > 1)
            {
                next_bar[P(0)] += cb[0] / b[0];
                bb[0] -= cb[0] * c[0] / b[0];
            }
            di_bar[P(0)] += bb[0];
        }

        /// The diagonals of I + scale A.
        void shifted_diagonals(const Tridiagonal &A, Real scale, std::vector<Real> &lo, std::vector<Real> &di,
                               std::vector<Real> &up)
        {
            const std::size_t n = A.size();
            lo.resize(n);
            di.resize(n);
            up.resize(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                lo[i] = scale * A.lower[i];
                di[i] = 1.0 + scale * A.diag[i];
                up[i] = scale * A.upper[i];
            }
        }

        void ensure(Tridiagonal &A_bar, std::size_t n)
        {
            if (A_bar.size() != n)
                A_bar = Tridiagonal(n);
        }
    } // namespace

    void solve_shifted_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &x,
                               const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar)
    {
        // rhs_bar = M^{-T} x_bar by the transposed system, and M_bar = -rhs_bar x^T:
        // the same as the reverse sweep, at half its cost.
        const std::size_t n = A.size();
        ensure(A_bar, n);
        thread_local std::vector<Real> c, d;
        c.resize(n);
        d.resize(n);
        // M^T: row i is upper[i-1] y[i-1] + (1 + s diag[i]) y[i] + lower[i+1] y[i+1].
        Real b = 1.0 + scale * A.diag[0];
        c[0] = (n > 1 ? scale * A.lower[1] : 0.0) / b;
        d[0] = x_bar[0] / b;
        for (std::size_t i = 1; i < n; ++i)
        {
            const Real a = scale * A.upper[i - 1];
            b = 1.0 + scale * A.diag[i] - a * c[i - 1];
            c[i] = (i + 1 < n ? scale * A.lower[i + 1] : 0.0) / b;
            d[i] = (x_bar[i] - a * d[i - 1]) / b;
        }
        rhs_bar.resize(n);
        rhs_bar[n - 1] = d[n - 1];
        for (std::size_t i = n - 1; i-- > 0;)
            rhs_bar[i] = d[i] - c[i] * rhs_bar[i + 1];
        for (std::size_t i = 0; i < n; ++i)
        {
            const Real w = -scale * rhs_bar[i];
            if (i > 0)
                A_bar.lower[i] += w * x[i - 1];
            A_bar.diag[i] += w * x[i];
            if (i + 1 < n)
                A_bar.upper[i] += w * x[i + 1];
        }
    }

    void apply_adjoint(const Tridiagonal &A, Real weight, const std::vector<Real> &in,
                       const std::vector<Real> &out_bar, std::vector<Real> &in_bar, Tridiagonal &A_bar)
    {
        const std::size_t n = A.size();
        ensure(A_bar, n);
        in_bar.resize(n);
        for (std::size_t j = 0; j < n; ++j)
        {
            Real s = A.diag[j] * out_bar[j];
            if (j > 0)
                s += A.upper[j - 1] * out_bar[j - 1];
            if (j + 1 < n)
                s += A.lower[j + 1] * out_bar[j + 1];
            in_bar[j] = out_bar[j] + weight * s;
        }
        for (std::size_t i = 0; i < n; ++i)
        {
            const Real w = weight * out_bar[i];
            if (i > 0)
                A_bar.lower[i] += w * in[i - 1];
            A_bar.diag[i] += w * in[i];
            if (i + 1 < n)
                A_bar.upper[i] += w * in[i + 1];
        }
    }

    void brennan_schwartz_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                  const std::vector<Real> &g, ExerciseSide side, const std::vector<Real> &x,
                                  const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar,
                                  std::vector<Real> &g_bar)
    {
        const std::size_t n = A.size();
        ensure(A_bar, n);
        g_bar.assign(n, 0.0);
        std::vector<Real> lo, di, up;
        shifted_diagonals(A, scale, lo, di, up);
        std::vector<Real> lo_bar(n, 0.0), di_bar(n, 0.0), up_bar(n, 0.0);
        thomas_adjoint(lo, di, up, rhs, &g, side == ExerciseSide::Low, x, x_bar, rhs_bar, lo_bar, di_bar, up_bar,
                       &g_bar);
        for (std::size_t i = 0; i < n; ++i)
        {
            A_bar.lower[i] += scale * lo_bar[i];
            A_bar.diag[i] += scale * di_bar[i];
            A_bar.upper[i] += scale * up_bar[i];
        }
    }

    void policy_iteration_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                                  const std::vector<Real> &g, const std::vector<Real> &x,
                                  const std::vector<Real> &x_bar, std::vector<Real> &rhs_bar, Tridiagonal &A_bar,
                                  std::vector<Real> &g_bar)
    {
        const std::size_t n = A.size();
        ensure(A_bar, n);
        std::vector<Real> Mx;
        A.apply(x, Mx);
        std::vector<char> active(n);
        std::vector<Real> lo(n), di(n), up(n), b(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            // LcpSolver::policy_iteration's test, at its output.
            const Real pde_row = x[i] + scale * Mx[i] - rhs[i];
            active[i] = (x[i] - g[i] < pde_row) ? 1 : 0;
            if (active[i])
            {
                lo[i] = up[i] = 0.0;
                di[i] = 1.0;
                b[i] = g[i];
            }
            else
            {
                lo[i] = scale * A.lower[i];
                di[i] = 1.0 + scale * A.diag[i];
                up[i] = scale * A.upper[i];
                b[i] = rhs[i];
            }
        }
        std::vector<Real> lo_bar(n, 0.0), di_bar(n, 0.0), up_bar(n, 0.0), b_bar;
        thomas_adjoint(lo, di, up, b, nullptr, false, x, x_bar, b_bar, lo_bar, di_bar, up_bar, nullptr);
        rhs_bar.assign(n, 0.0);
        g_bar.assign(n, 0.0);
        for (std::size_t i = 0; i < n; ++i)
        {
            if (active[i])
            {
                g_bar[i] = b_bar[i];
                continue;
            }
            rhs_bar[i] = b_bar[i];
            A_bar.lower[i] += scale * lo_bar[i];
            A_bar.diag[i] += scale * di_bar[i];
            A_bar.upper[i] += scale * up_bar[i];
        }
    }

} // namespace quantModeling::pde
