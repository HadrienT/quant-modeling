#ifndef QM_RISK_INITIAL_MARGIN_FIT_HPP
#define QM_RISK_INITIAL_MARGIN_FIT_HPP

#include "quantModeling/core/types.hpp"

namespace quantModeling
{

    /**
     * @file initial_margin_fit.hpp
     * @brief The small linear systems of the dynamic initial margin's
     *        regressions (risk/initial_margin.hpp), once the sums over the
     *        paths are known: what the card's fit (gpu/exposure.hpp,
     *        MarginFitRequest) leaves to the host (#281).
     */

    /// Degree and terms the sums below are kept for (RegressionSettings
    /// allows no more).
    inline constexpr int kMarginFitDegree = 6;
    inline constexpr int kMarginFitTerms = kMarginFitDegree + 1;
    inline constexpr int kMarginFitPowers = 2 * kMarginFitDegree + 1;

    /**
     * @brief The least-squares polynomial of degree `degree` in z from its
     *        normal equations: `power[k]` = Σ z^k for k <= 2 degree, `rhs[k]`
     *        = Σ z^k y for k <= degree; `beta` receives degree + 1
     *        coefficients.
     *
     * @return false when the basis is too close to rank-deficient for the
     *         normal equations, which square its condition: the caller fits
     *         these rows with the pivoted QR (scripting::
     *         ExerciseRegressionDesign), whose rank rule is the CPU's. A
     *         value that does not vary at all (every z zero) is not such a
     *         case: the fit is the mean, as the QR's.
     */
    bool solve_polynomial(const Real *power, const Real *rhs, int degree, Real *beta);

    /**
     * @brief The coefficients of φ e and of φ (e² - σ²) in a path's influence
     *        on the regression margin's expectation, for one bucket (see
     *        DynamicInitialMargin::fit(), the delta method of #154 P1).
     *
     * @param K terms of the basis; S = Σ φφ' and E = Σ e φφ' are K x K,
     *        symmetric; the gradients and the results have K entries.
     */
    void margin_noise_coefficients(int K, const Real *S, const Real *E, const Real *g_mean,
                                   const Real *g_variance, Real *k_mean, Real *k_variance);

} // namespace quantModeling

#endif // QM_RISK_INITIAL_MARGIN_FIT_HPP
