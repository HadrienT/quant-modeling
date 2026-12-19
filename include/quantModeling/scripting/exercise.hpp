#ifndef QM_SCRIPTING_EXERCISE_HPP
#define QM_SCRIPTING_EXERCISE_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <vector>

namespace quantModeling::scripting
{

    /**
     * @brief The regression of one exercise date (Longstaff & Schwartz 2001):
     *        E[exercise value − continuation | regressors] ≈ β · φ(z), z the
     *        regressors standardised on the pilot paths, φ every monomial of
     *        total degree ≤ `degree` in z.
     */
    struct ExerciseRegression
    {
        std::vector<double> mean;  ///< per regressor, on the pilot paths
        std::vector<double> scale; ///< per regressor (1 when it did not vary)
        int degree = 2;
        std::vector<std::vector<int>> terms; ///< the monomials, monomials(n, degree)
        std::vector<double> beta;            ///< one per monomial
        /// Where the rule may exercise (empty: everywhere): the box of the
        /// regressors of the paths it was fitted on, bounded only on the
        /// sides where paths it was not fitted on lie (issues #228, #639).
        /// Outside, the polynomial is an extrapolation and neither the
        /// holder exercises nor the issuer calls.
        std::vector<double> lo, hi;

        /// β · φ(z): the estimated gain of exercising now over continuing,
        /// in deflated currency, from the holder's side.
        double gain(const std::vector<double> &regressors) const;
        double gain(const double *regressors, std::size_t n) const;
    };

    /// Monomials of total degree ≤ d in n variables, as exponent vectors, in
    /// a fixed order (constant first).
    std::vector<std::vector<int>> monomials(std::size_t n, int degree);

    /// φ(z) for those monomials.
    std::vector<double> basis(const std::vector<double> &z, const std::vector<std::vector<int>> &terms);

    /**
     * @brief The exercise rule a script is priced under: one regression per
     *        event (index in the product's timeline) at which the script
     *        reached exercise() / call() on the pilot paths.
     *
     * The holder exercises when the estimated gain is positive; the issuer
     * calls when it is negative (calling takes away from the holder what the
     * holder would lose by it). An event without a regression never
     * exercises (no pilot path reached it).
     */
    struct ExercisePolicy
    {
        bool issuer = false;
        std::map<std::size_t, ExerciseRegression> by_event;

        bool decide(std::size_t event, const std::vector<double> &regressors) const;
        /// The same on `n` regressors in place (a pilot path's flat row).
        bool decide(std::size_t event, const double *regressors, std::size_t n) const;
        bool empty() const { return by_event.empty(); }
    };

    /**
     * @brief Least squares fit of `targets` on the basis of `rows`
     *        (Longstaff & Schwartz's regression), standardising each column.
     *        Solved by column-pivoting QR, so a basis that is rank deficient
     *        on the data (a regressor constant at this date) still fits.
     */
    ExerciseRegression fit_exercise_regression(const std::vector<std::vector<double>> &rows,
                                               const std::vector<double> &targets, int degree);
    /// The same on m rows of n regressors, row-major, one after the other
    /// (no row copied): the same coefficients, to the bit.
    ExerciseRegression fit_exercise_regression(const double *rows, std::size_t m, std::size_t n,
                                               const double *targets, int degree);

    /**
     * @brief fit_exercise_regression() in two steps, for several targets on
     *        the same rows: the standardisation and the pivoted QR of the
     *        basis depend on the rows alone and are computed once, solve()
     *        gives one target's coefficients -- those of
     *        fit_exercise_regression(), to the bit, which is written with it.
     */
    class ExerciseRegressionDesign
    {
      public:
        /// @param rows m rows of n regressors, row-major; copied.
        ExerciseRegressionDesign(const double *rows, std::size_t m, std::size_t n, int degree);
        ~ExerciseRegressionDesign();
        ExerciseRegressionDesign(ExerciseRegressionDesign &&) noexcept;
        ExerciseRegressionDesign &operator=(ExerciseRegressionDesign &&) noexcept;

        /// `targets` holds one value per row.
        ExerciseRegression solve(const double *targets) const;

      private:
        struct Factorisation;
        std::unique_ptr<Factorisation> f_;
    };

    /**
     * @brief The differential regression (Huge & Savine, Differential
     *        Machine Learning, 2020, appendix; blueprint/wp/25-ml.md §3.3,
     *        lot M2): the same basis fitted to the targets y and to their
     *        derivatives z with respect to the first regressor,
     *
     *   β = argmin |Φβ - y|² + λ λ₀ |Φ₀β - z|²,   Φ₀ = ∂Φ/∂(first regressor),
     *
     * with λ₀ = Var(y) / Var(z), which puts the two sums on one scale, and λ
     * the weight the caller gives the derivatives. Solved as the stacked
     * least-squares problem [Φ; √(λλ₀) Φ₀] β = [y; √(λλ₀) z], by the same
     * column-pivoting QR and the same standardisation as
     * fit_exercise_regression -- which it is, to the bit, when λ = 0, the
     * derivatives are all zero or the targets do not vary. Var(z) is floored
     * at 1e-6 E[z²]: a slope that hardly varies still constrains the fit.
     */
    ExerciseRegression fit_differential_regression(const std::vector<std::vector<double>> &rows,
                                                   const std::vector<double> &targets,
                                                   const std::vector<double> &derivatives, int degree,
                                                   double lambda);

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_EXERCISE_HPP
