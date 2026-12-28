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
     * @brief fit_exercise_regression() by blocks of rows, for the exercise
     *        rule's pilot (issue #782): the regression of 25,000 to 100,000
     *        rows at each of 250 dates is most of the fit's time.
     *
     * A TSQR (Demmel, Grigori, Hoemmen & Langou 2012, "Communication-optimal
     * parallel and sequential QR and LU factorizations", SIAM J. Sci. Comput.
     * 34(1)): each block of rows [Phi | y] is reduced to its triangle by
     * Householder reflections, kLeafRows rows at a time so that they stay in
     * the L1 cache, then the blocks' triangles are reduced to one, in block
     * order. That triangle has Phi's R up to an orthogonal factor, hence its
     * column norms and its singular values: the column-pivoted QR of
     * fit_exercise_regression() runs on it, with the same rank threshold.
     * Never the normal equations, which would square the condition number.
     *
     * The caller cuts the rows into blocks; the coefficients depend on that
     * cut and not on who runs the blocks: their bits are the same on any
     * number of threads as long as the cut is fixed. moments(), reduce() and
     * gains() only read the object: blocks may run concurrently, each with
     * its own Block.
     *
     * Control variates of the targets (`n_controls` columns a block): values
     * whose expectation given the regressors is zero. Each one enters the
     * least squares times every monomial up to `control_degree`, so its
     * coefficient may move with the state. regression() leaves them out: the
     * basis's coefficients keep their expectation and lose the part of the
     * noise the controls explain (see engines/mc/lsm.hpp). gains() gives
     * that part apart, row by row (Block::explained).
     */
    class BlockedExerciseRegression
    {
      public:
        static constexpr std::size_t kLeafRows = 256;

        /// One block: its rows, column by column (`rows` of regressor i from
        /// i * stride on), and what is computed from them.
        struct Block
        {
            std::size_t rows = 0, stride = 0;
            std::vector<double> regressors; ///< n columns of `stride`
            std::vector<double> targets;    ///< `rows` of them
            std::vector<double> controls;   ///< n_controls columns of `stride`
            std::vector<double> gains;      ///< the fitted values (gains())
            std::vector<double> explained;  ///< the controls' part of the targets (gains())
            // Of each regressor: mean, sum of squares about it, range.
            std::vector<double> mean, squares, lo, hi;
            std::vector<double> triangle;     ///< [R | Q'y], square, by columns
            std::vector<double> leaf_storage; ///< scratch

            /// Room for `capacity` rows of n regressors, and no row.
            void reset(std::size_t n, std::size_t capacity, std::size_t n_controls = 0);
        };

        /// `control_degree` at most `degree`.
        BlockedExerciseRegression(std::size_t n, int degree, std::size_t n_controls = 0, int control_degree = 0);

        /// The columns of the least squares: monomials, then controls.
        std::size_t columns() const { return fit_.terms.size() + n_controls_ * control_terms_; }

        /// The block's moments and range, from its rows.
        void moments(Block &block) const;
        /// The standardisation, from every block's moments in block order.
        void standardise(const std::vector<Block> &blocks);
        /// The block's triangle, from its rows and targets.
        void reduce(Block &block) const;
        /// The coefficients, from every block's triangle in block order.
        void solve(const std::vector<Block> &blocks);
        /// The fitted values on the block's own rows: gain()'s, to the bit
        /// when the compiler does not contract into FMAs (the library's
        /// builds do not).
        void gains(Block &block) const;

        /// What was fitted; `lo` and `hi` are left to the caller.
        const ExerciseRegression &regression() const { return fit_; }

      private:
        /// Phi on rows [first, first + count) into `phi`, columns of kLeafRows,
        /// the standardised regressors into `z`.
        void leaf(const Block &block, std::size_t first, std::size_t count, double *phi, double *z) const;

        ExerciseRegression fit_;
        std::size_t n_controls_ = 0;
        std::size_t control_terms_ = 0;    ///< a control's monomials: the first ones of the basis
        std::vector<double> control_beta_; ///< control_terms_ a control
        /// Monomial t = monomial parent_[t] times regressor factor_[t].
        std::vector<std::size_t> parent_, factor_;
    };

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
