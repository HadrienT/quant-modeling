#ifndef UTILS_SPECIAL_FUNCTIONS_HPP
#define UTILS_SPECIAL_FUNCTIONS_HPP

#include "quantModeling/core/types.hpp"

/**
 * @file special_functions.hpp
 * @brief Regularised incomplete gamma functions and the non-central
 *        chi-square distribution, each side to full relative precision.
 *
 * The CIR bond option (Cox, Ingersoll & Ross 1985; Brigo & Mercurio 2006
 * eq. 3.78) is a difference of two non-central chi-square CDFs; pricing the
 * cheaper side directly, with the CDF or its complement, keeps the digits
 * a deep in-the-money option would lose in 1 - CDF.
 */
namespace quantModeling
{
    /// P(a, x) = gamma(a, x) / Gamma(a), a > 0, x >= 0.
    Real regularized_gamma_p(Real a, Real x);

    /// Q(a, x) = 1 - P(a, x), computed directly where it is the small one.
    Real regularized_gamma_q(Real a, Real x);

    /// CDF of a non-central chi-square with k > 0 degrees of freedom and
    /// non-centrality lambda >= 0 at x: sum_j Pois(j; lambda/2) P(k/2 + j, x/2),
    /// summed from the Poisson mode outwards so that a large lambda does not
    /// underflow the first weights.
    Real noncentral_chi2_cdf(Real x, Real k, Real lambda);

    /// 1 - noncentral_chi2_cdf, summed from Q directly.
    Real noncentral_chi2_ccdf(Real x, Real k, Real lambda);

    /// Density of the same non-central chi-square at x > 0.
    Real noncentral_chi2_pdf(Real x, Real k, Real lambda);

    /// Quantile of the same non-central chi-square at the standard normal
    /// quantile z, that is at p = Phi(z): the x with CDF(x) = Phi(z), solved
    /// on the CDF below the median and on the complementary CDF above it, so
    /// that both tails keep their relative precision (#517). Newton from
    /// Patnaik's scaled chi-square with Wilson-Hilferty, kept in a bracket
    /// and falling back on bisection.
    Real noncentral_chi2_quantile_from_normal(Real z, Real k, Real lambda);
} // namespace quantModeling

#endif
