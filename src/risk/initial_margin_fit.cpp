#include "quantModeling/risk/initial_margin_fit.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        /// Smallest pivot of the basis, relative to its largest, the normal
        /// equations are trusted with: they lose twice its digits, 1e-3
        /// leaves ten.
        constexpr Real kSmallestPivot = 1e-3;

        /// x with S x = g in the least-squares sense: the basis the pivoted QR
        /// left rank-deficient (a value that does not vary, after a swap's
        /// last fixing) is solved on the span it kept.
        Eigen::VectorXd solve_normal(const Eigen::MatrixXd &S, const Eigen::VectorXd &g)
        {
            Eigen::CompleteOrthogonalDecomposition<Eigen::MatrixXd> cod;
            cod.setThreshold(1e-10);
            cod.compute(S);
            return cod.solve(g);
        }
    } // namespace

    bool solve_polynomial(const Real *power, const Real *rhs, int degree, Real *beta)
    {
        const int K = degree + 1;
        std::fill(beta, beta + K, 0.0);
        if (degree == 0 || power[2] == 0.0)
        {
            beta[0] = rhs[0] / power[0];
            return true;
        }
        // Cholesky with diagonal pivoting: the pivots are the squares of
        // those of a pivoted QR of the basis.
        Real a[kMarginFitTerms][kMarginFitTerms], b[kMarginFitTerms];
        int order[kMarginFitTerms];
        for (int i = 0; i < K; ++i)
        {
            order[i] = i;
            b[i] = rhs[i];
            for (int j = 0; j < K; ++j)
                a[i][j] = power[i + j];
        }
        Real largest = 0.0;
        for (int k = 0; k < K; ++k)
        {
            int at = k;
            for (int i = k + 1; i < K; ++i)
                if (a[i][i] > a[at][at])
                    at = i;
            if (at != k)
            {
                for (int j = 0; j < K; ++j)
                    std::swap(a[k][j], a[at][j]);
                for (int i = 0; i < K; ++i)
                    std::swap(a[i][k], a[i][at]);
                std::swap(b[k], b[at]);
                std::swap(order[k], order[at]);
            }
            largest = std::max(largest, a[k][k]);
            if (!(a[k][k] > kSmallestPivot * kSmallestPivot * largest))
                return false;
            for (int i = k + 1; i < K; ++i)
            {
                const Real f = a[i][k] / a[k][k];
                for (int j = k + 1; j < K; ++j)
                    a[i][j] -= f * a[k][j];
                b[i] -= f * b[k];
            }
        }
        for (int k = K - 1; k >= 0; --k)
        {
            Real x = b[k];
            for (int j = k + 1; j < K; ++j)
                x -= a[k][j] * b[j];
            b[k] = x / a[k][k];
            beta[order[k]] = b[k];
        }
        return true;
    }

    void margin_noise_coefficients(int K, const Real *S, const Real *E, const Real *g_mean,
                                   const Real *g_variance, Real *k_mean, Real *k_variance)
    {
        const auto matrix = [K](const Real *x) -> Eigen::MatrixXd
        { return Eigen::Map<const Eigen::MatrixXd>(x, K, K); };
        const auto vector = [K](const Real *x) -> Eigen::VectorXd
        { return Eigen::Map<const Eigen::VectorXd>(x, K); };
        const Eigen::MatrixXd s = matrix(S), e = matrix(E);
        const Eigen::VectorXd x_variance = solve_normal(s, vector(g_variance));
        const Eigen::VectorXd x_mean =
            solve_normal(s, vector(g_mean)) - solve_normal(s, Eigen::VectorXd(2.0 * (e * x_variance)));
        std::copy(x_mean.data(), x_mean.data() + K, k_mean);
        std::copy(x_variance.data(), x_variance.data() + K, k_variance);
    }

} // namespace quantModeling
