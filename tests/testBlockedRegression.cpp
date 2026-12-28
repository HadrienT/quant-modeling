// The exercise rule's regression by blocks (issue #782):
// scripting::BlockedExerciseRegression against the column-pivoted QR of the
// whole matrix, fit_exercise_regression().

#include <gtest/gtest.h>

#include "quantModeling/scripting/exercise.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using scripting::BlockedExerciseRegression;
        using Block = BlockedExerciseRegression::Block;

        struct Data
        {
            std::size_t n = 0;
            std::vector<double> rows, targets; ///< row-major
            std::size_t size() const { return targets.size(); }
        };

        /// `m` rows of a spot ratio, a volatility and whatever `more` adds.
        Data sample(std::size_t m, std::size_t n, const std::function<void(double *)> &more = {})
        {
            std::mt19937_64 gen(11);
            std::normal_distribution<double> z;
            Data d;
            d.n = n;
            for (std::size_t p = 0; p < m; ++p)
            {
                double x[4] = {std::exp(0.2 * z(gen)), 0.0, 0.0, 0.0};
                x[1] = std::abs(0.2 + 0.1 * z(gen) - 0.3 * (x[0] - 1.0));
                if (more)
                    more(x);
                d.rows.insert(d.rows.end(), x, x + n);
                d.targets.push_back(1.0 - x[0] - 0.4 * x[1] * x[0] + 0.1 * z(gen));
            }
            return d;
        }

        std::vector<Block> cut(const Data &d, std::size_t block_rows)
        {
            std::vector<Block> blocks;
            for (std::size_t first = 0; first < d.size(); first += block_rows)
            {
                const std::size_t m = std::min(block_rows, d.size() - first);
                Block b;
                b.reset(d.n, block_rows);
                b.rows = m;
                for (std::size_t r = 0; r < m; ++r)
                {
                    for (std::size_t i = 0; i < d.n; ++i)
                        b.regressors[i * b.stride + r] = d.rows[(first + r) * d.n + i];
                    b.targets[r] = d.targets[first + r];
                }
                blocks.push_back(std::move(b));
            }
            return blocks;
        }

        scripting::ExerciseRegression fit(std::vector<Block> &blocks, std::size_t n, int degree)
        {
            BlockedExerciseRegression r(n, degree);
            for (Block &b : blocks)
                r.moments(b);
            r.standardise(blocks);
            for (Block &b : blocks)
                r.reduce(b);
            r.solve(blocks);
            for (Block &b : blocks)
                r.gains(b);
            return r.regression();
        }

        /// The largest difference of the two fits' values on the rows.
        double largest_gap(const Data &d, const scripting::ExerciseRegression &a,
                           const scripting::ExerciseRegression &b)
        {
            double gap = 0.0;
            for (std::size_t p = 0; p < d.size(); ++p)
                gap = std::max(gap, std::abs(a.gain(&d.rows[p * d.n], d.n) - b.gain(&d.rows[p * d.n], d.n)));
            return gap;
        }

        std::size_t dropped(const scripting::ExerciseRegression &r)
        {
            return static_cast<std::size_t>(std::count(r.beta.begin(), r.beta.end(), 0.0));
        }
    } // namespace

    /// A backward-stable QR moves the fitted values by about
    /// cond(Phi) * 1e-16 times their size: the bases here have condition
    /// numbers up to 1e3, so 1e-11 leaves two decades.
    TEST(BlockedRegression, FitsWhatTheWholeMatrixDoes)
    {
        for (const std::size_t n : {1u, 2u})
            for (const int degree : {1, 3, 4})
                for (const std::size_t m : {37u, 256u, 5000u, 20011u})
                {
                    const Data d = sample(m, n);
                    const auto whole = scripting::fit_exercise_regression(d.rows.data(), m, n, d.targets.data(), degree);
                    std::vector<Block> blocks = cut(d, 1500);
                    const auto blocked = fit(blocks, n, degree);
                    EXPECT_LT(largest_gap(d, whole, blocked), 1e-11) << n << " regressors, degree " << degree << ", " << m;
                }
    }

    /// The pilot decides on gains(), the pricing on gain(): one rule.
    TEST(BlockedRegression, TheBlocksValuesAreTheRulesToTheBit)
    {
        const Data d = sample(5000, 2);
        std::vector<Block> blocks = cut(d, 1500);
        const auto r = fit(blocks, 2, 4);
        for (std::size_t p = 0; p < d.size(); ++p)
            ASSERT_EQ(blocks[p / 1500].gains[p % 1500], r.gain(&d.rows[p * 2], 2)) << p;
    }

    /// Controls: the basis's fit leaves them out, gains() gives their part
    /// row by row (the exercise rule's hedge, issue #782).
    TEST(BlockedRegression, GivesTheControlsPartApart)
    {
        Data d = sample(6000, 2);
        std::mt19937_64 gen(5);
        std::normal_distribution<double> z;
        std::vector<double> basis(d.size()), hedge(d.size()), moves(2 * d.size());
        for (std::size_t p = 0; p < d.size(); ++p)
        {
            const double x = d.rows[2 * p], v = d.rows[2 * p + 1];
            const double a = moves[2 * p] = z(gen), b = moves[2 * p + 1] = z(gen);
            basis[p] = 1.0 - x + 0.5 * x * v * v;
            hedge[p] = (0.3 - x) * a + (0.1 + 0.2 * v) * b;
            d.targets[p] = basis[p] + hedge[p];
        }
        constexpr std::size_t kRows = 1500;
        std::vector<Block> blocks = cut(d, kRows);
        BlockedExerciseRegression r(2, 3, 2, 1);
        for (std::size_t b = 0; b < blocks.size(); ++b)
        {
            const std::vector<double> regressors = blocks[b].regressors, targets = blocks[b].targets;
            const std::size_t rows = blocks[b].rows;
            blocks[b].reset(2, kRows, 2);
            blocks[b].rows = rows, blocks[b].regressors = regressors, blocks[b].targets = targets;
            for (std::size_t row = 0; row < rows; ++row)
                for (std::size_t c = 0; c < 2; ++c)
                    blocks[b].controls[c * kRows + row] = moves[2 * (b * kRows + row) + c];
            r.moments(blocks[b]);
        }
        r.standardise(blocks);
        for (Block &b : blocks)
            r.reduce(b);
        r.solve(blocks);
        for (Block &b : blocks)
            r.gains(b);
        for (std::size_t p = 0; p < d.size(); ++p)
        {
            ASSERT_NEAR(blocks[p / kRows].gains[p % kRows], basis[p], 1e-10) << p;
            ASSERT_NEAR(blocks[p / kRows].explained[p % kRows], hedge[p], 1e-10) << p;
        }
    }

    /// Regressors that say nothing new are dropped, as in the whole matrix:
    /// the coefficients stay of the targets' size instead of cancelling
    /// giants (issue #228).
    TEST(BlockedRegression, DropsWhatIsRankDeficient)
    {
        struct Case
        {
            const char *name;
            std::size_t n;
            std::function<void(double *)> more;
        };
        const Case cases[] = {
            {"a constant regressor", 2, [](double *x)
             { x[1] = 0.3; }},
            {"two collinear regressors", 2, [](double *x)
             { x[1] = 1.7 - x[0]; }},
            {"one regressor twice", 3, [](double *x)
             { x[2] = x[0]; }},
            {"three values in all", 1, [](double *x)
             { x[0] = std::floor(3.0 * std::min(x[0], 1.5) / 1.6); }},
        };
        for (const Case &c : cases)
        {
            const Data d = sample(6000, c.n, c.more);
            const auto whole = scripting::fit_exercise_regression(d.rows.data(), d.size(), c.n, d.targets.data(), 4);
            std::vector<Block> blocks = cut(d, 1024);
            const auto blocked = fit(blocks, c.n, 4);
            EXPECT_GT(dropped(blocked), 0u) << c.name;
            EXPECT_EQ(dropped(blocked), dropped(whole)) << c.name;
            EXPECT_LT(largest_gap(d, whole, blocked), 1e-9) << c.name;
            for (const double beta : blocked.beta)
                EXPECT_LT(std::abs(beta), 100.0) << c.name;
        }
    }

    /// Fewer rows than monomials, spread over blocks that hold less than a
    /// triangle each, some none: the rows are interpolated, by any solution
    /// of the rank the rows have.
    TEST(BlockedRegression, FitsFewRows)
    {
        for (const std::size_t m : {1u, 2u, 7u, 14u, 15u})
        {
            const Data d = sample(m, 2);
            std::vector<Block> blocks = cut(d, 3);
            blocks.insert(blocks.begin() + 1, Block{});
            blocks[1].reset(2, 3);
            const auto r = fit(blocks, 2, 4);
            for (std::size_t p = 0; p < m; ++p)
                EXPECT_NEAR(r.gain(&d.rows[p * 2], 2), d.targets[p], 1e-7) << m << " rows";
            for (const double beta : r.beta)
                EXPECT_TRUE(std::isfinite(beta));
        }
        std::vector<Block> none(2);
        none[0].reset(2, 3);
        none[1].reset(2, 3);
        EXPECT_THROW(fit(none, 2, 4), InvalidInput);
    }

    /// A control beside the basis (issue #782): noise it explains, by a
    /// coefficient that moves with the regressors, leaves the fit; the
    /// basis's coefficients are those of the targets without it.
    TEST(BlockedRegression, AControlTakesOutTheNoiseItExplains)
    {
        const std::size_t m = 6000, rows = 1024;
        Data d = sample(m, 2);
        const auto clean = scripting::fit_exercise_regression(d.rows.data(), m, 2, d.targets.data(), 4);
        std::mt19937_64 gen(5);
        std::normal_distribution<double> z;
        std::vector<double> control(m);
        Data noisy = d;
        for (std::size_t p = 0; p < m; ++p)
        {
            control[p] = z(gen);
            const double x = d.rows[2 * p], v = d.rows[2 * p + 1];
            // The clean targets' own noise is left out: what is fitted is
            // then exactly the basis and the control.
            noisy.targets[p] = clean.gain(&d.rows[2 * p], 2) + control[p] * (2.0 - 3.0 * x + v * x);
        }
        const auto fitted = [&](std::size_t n_controls)
        {
            std::vector<Block> blocks = cut(noisy, rows);
            for (std::size_t b = 0; b < blocks.size(); ++b)
            {
                blocks[b].controls.assign(n_controls * rows, 0.0);
                for (std::size_t r = 0; n_controls > 0 && r < blocks[b].rows; ++r)
                    blocks[b].controls[r] = control[b * rows + r];
            }
            BlockedExerciseRegression r(2, 4, n_controls, 2);
            EXPECT_EQ(r.columns(), 15u + 6u * n_controls);
            for (Block &b : blocks)
                r.moments(b);
            r.standardise(blocks);
            for (Block &b : blocks)
                r.reduce(b);
            r.solve(blocks);
            EXPECT_EQ(r.regression().beta.size(), 15u);
            return largest_gap(d, clean, r.regression());
        };
        EXPECT_LT(fitted(1), 1e-10);
        EXPECT_GT(fitted(0), 1e-2) << "the noise is too small for the test to prove anything";
        EXPECT_THROW(BlockedExerciseRegression(2, 1, 1, 2), InvalidInput);
    }
} // namespace quantModeling
