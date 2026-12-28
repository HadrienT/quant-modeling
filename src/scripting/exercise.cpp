#include "quantModeling/scripting/exercise.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace quantModeling::scripting
{

    std::vector<std::vector<int>> monomials(std::size_t n, int degree)
    {
        std::vector<std::vector<int>> out;
        std::vector<int> e(n, 0);
        // Every exponent vector of total degree ≤ degree, by increasing total
        // degree, then lexicographically: 1, z0, z1, z0², z0 z1, z1², ...
        for (int total = 0; total <= degree; ++total)
        {
            std::function<void(std::size_t, int)> fill = [&](std::size_t i, int left)
            {
                if (i + 1 == n || n == 0)
                {
                    if (n > 0)
                        e[i] = left;
                    if (n > 0 || left == 0)
                        out.push_back(e);
                    return;
                }
                for (int k = left; k >= 0; --k)
                {
                    e[i] = k;
                    fill(i + 1, left - k);
                }
            };
            fill(0, total);
        }
        return out;
    }

    std::vector<double> basis(const std::vector<double> &z, const std::vector<std::vector<int>> &terms)
    {
        std::vector<double> phi(terms.size(), 1.0);
        for (std::size_t t = 0; t < terms.size(); ++t)
            for (std::size_t i = 0; i < z.size(); ++i)
                for (int k = 0; k < terms[t][i]; ++k)
                    phi[t] *= z[i];
        return phi;
    }

    namespace
    {
        /// basis()'s products, for one monomial, without a vector.
        double monomial(const double *z, std::size_t n, const std::vector<int> &term)
        {
            double phi = 1.0;
            for (std::size_t i = 0; i < n; ++i)
                for (int k = 0; k < term[i]; ++k)
                    phi *= z[i];
            return phi;
        }
    } // namespace

    double ExerciseRegression::gain(const std::vector<double> &regressors) const
    {
        return gain(regressors.data(), regressors.size());
    }

    double ExerciseRegression::gain(const double *regressors, std::size_t n) const
    {
        // The same operations as basis() then the dot product, without
        // allocating: it runs for every pilot path at every date, and for
        // every decision the tree evaluator prices (WP 26 §17).
        constexpr std::size_t kSmall = 16;
        double small[kSmall];
        std::vector<double> large;
        double *z = small;
        if (n > kSmall)
        {
            large.resize(n);
            z = large.data();
        }
        for (std::size_t i = 0; i < n; ++i)
            z[i] = (regressors[i] - mean[i]) / scale[i];
        double g = 0.0;
        for (std::size_t t = 0; t < terms.size(); ++t)
            g += beta[t] * monomial(z, n, terms[t]);
        return g;
    }

    bool ExercisePolicy::decide(std::size_t event, const std::vector<double> &regressors) const
    {
        return decide(event, regressors.data(), regressors.size());
    }

    bool ExercisePolicy::decide(std::size_t event, const double *regressors, std::size_t n) const
    {
        const auto it = by_event.find(event);
        if (it == by_event.end())
            return false;
        if (n != it->second.mean.size())
            throw InvalidInput("exercise(): the number of regressors changed between the pilot and the pricing");
        const ExerciseRegression &reg = it->second;
        for (std::size_t i = 0; i < reg.lo.size() && i < n; ++i)
            if (regressors[i] < reg.lo[i] || regressors[i] > reg.hi[i])
                return false; // outside where the rule was fitted
        const double g = reg.gain(regressors, n);
        return issuer ? g < 0.0 : g > 0.0;
    }

    namespace
    {
        /// Mean and scale of each regressor over the rows.
        void standardise(const std::vector<std::vector<double>> &rows, ExerciseRegression &r)
        {
            const std::size_t n = rows.front().size(), m = rows.size();
            r.mean.assign(n, 0.0);
            r.scale.assign(n, 1.0);
            for (const auto &row : rows)
                for (std::size_t i = 0; i < n; ++i)
                    r.mean[i] += row[i] / static_cast<double>(m);
            for (std::size_t i = 0; i < n; ++i)
            {
                double var = 0.0;
                for (const auto &row : rows)
                    var += (row[i] - r.mean[i]) * (row[i] - r.mean[i]);
                const double sd = std::sqrt(var / static_cast<double>(m));
                r.scale[i] = sd > 1e-12 * (1.0 + std::abs(r.mean[i])) ? sd : 1.0;
            }
        }

        /// standardise() on a row-major matrix of m rows of n: the same
        /// operations in the same order.
        void standardise(const double *rows, std::size_t m, std::size_t n, ExerciseRegression &r)
        {
            r.mean.assign(n, 0.0);
            r.scale.assign(n, 1.0);
            for (std::size_t p = 0; p < m; ++p)
                for (std::size_t i = 0; i < n; ++i)
                    r.mean[i] += rows[p * n + i] / static_cast<double>(m);
            for (std::size_t i = 0; i < n; ++i)
            {
                double var = 0.0;
                for (std::size_t p = 0; p < m; ++p)
                    var += (rows[p * n + i] - r.mean[i]) * (rows[p * n + i] - r.mean[i]);
                const double sd = std::sqrt(var / static_cast<double>(m));
                r.scale[i] = sd > 1e-12 * (1.0 + std::abs(r.mean[i])) ? sd : 1.0;
            }
        }

        using PivotedQr = Eigen::ColPivHouseholderQR<Eigen::MatrixXd>;

        PivotedQr factorise(const Eigen::MatrixXd &A)
        {
            // A rank threshold well above rounding: regressors collinear on the
            // fitted paths (the payoff and the spot of a put, in the money,
            // where max(K - S, 0) = K - S) leave pivots of 1e-14 that the default
            // threshold keeps, and dividing by them fills beta with cancelling
            // giants whose rounding is the prediction (issue #228).
            //
            // The threshold has to be applied here: Eigen's solve() keeps
            // every pivot above machine epsilon (nonZeroPivots()), and the
            // prescribed threshold only reaches rank(). Until 2026-11-17 the
            // rule of a Bermudan put on (max(K - S, 0), S) still carried
            // coefficients of 1e13-1e14 that cancelled, and decided by the
            // last bits of the spot (WP 26 §16). So: the first rank()
            // pivoted columns, R's leading block solved, the others 0.
            PivotedQr qr;
            qr.setThreshold(1e-10);
            qr.compute(A);
            return qr;
        }

        /// β from the factorised rows A β = b (see factorise()).
        void solve(const PivotedQr &qr, const Eigen::VectorXd &b, ExerciseRegression &r)
        {
            const Eigen::Index rank = qr.rank();
            Eigen::VectorXd c = b;
            c.applyOnTheLeft(qr.householderQ().setLength(rank).adjoint());
            Eigen::VectorXd y = Eigen::VectorXd::Zero(qr.cols());
            if (rank > 0)
                y.head(rank) = qr.matrixR().topLeftCorner(rank, rank).triangularView<Eigen::Upper>().solve(c.head(rank));
            const Eigen::VectorXd beta = qr.colsPermutation() * y;
            r.beta.assign(beta.data(), beta.data() + beta.size());
        }

        /// β from the stacked rows A β = b.
        void solve(const Eigen::MatrixXd &A, const Eigen::VectorXd &b, ExerciseRegression &r)
        {
            solve(factorise(A), b, r);
        }

        double variance(const std::vector<double> &x)
        {
            double mean = 0.0, var = 0.0;
            for (const double v : x)
                mean += v / static_cast<double>(x.size());
            for (const double v : x)
                var += (v - mean) * (v - mean) / static_cast<double>(x.size());
            return var;
        }
    } // namespace

    ExerciseRegression fit_exercise_regression(const std::vector<std::vector<double>> &rows,
                                               const std::vector<double> &targets, int degree)
    {
        if (rows.empty() || rows.size() != targets.size())
            throw InvalidInput("exercise regression: need as many targets as rows, and at least one");
        const std::size_t n = rows.front().size();
        std::vector<double> flat;
        flat.reserve(rows.size() * n);
        for (const auto &row : rows)
            flat.insert(flat.end(), row.begin(), row.begin() + static_cast<std::ptrdiff_t>(n));
        return fit_exercise_regression(flat.data(), rows.size(), n, targets.data(), degree);
    }

    ExerciseRegression fit_exercise_regression(const double *rows, std::size_t m, std::size_t n,
                                               const double *targets, int degree)
    {
        return ExerciseRegressionDesign(rows, m, n, degree).solve(targets);
    }

    /// What depends on the rows alone: the standardisation and the monomials
    /// (`shape`, without coefficients), and the basis factorised.
    struct ExerciseRegressionDesign::Factorisation
    {
        ExerciseRegression shape;
        PivotedQr qr;
    };

    ExerciseRegressionDesign::~ExerciseRegressionDesign() = default;
    ExerciseRegressionDesign::ExerciseRegressionDesign(ExerciseRegressionDesign &&) noexcept = default;
    ExerciseRegressionDesign &ExerciseRegressionDesign::operator=(ExerciseRegressionDesign &&) noexcept = default;

    ExerciseRegressionDesign::ExerciseRegressionDesign(const double *rows, std::size_t m, std::size_t n, int degree)
        : f_(std::make_unique<Factorisation>())
    {
        if (m == 0)
            throw InvalidInput("exercise regression: need as many targets as rows, and at least one");
        ExerciseRegression &r = f_->shape;
        r.degree = degree;
        standardise(rows, m, n, r);
        const auto terms = monomials(n, degree);
        Eigen::MatrixXd A(static_cast<Eigen::Index>(m), static_cast<Eigen::Index>(terms.size()));
        std::vector<double> z(n);
        for (std::size_t p = 0; p < m; ++p)
        {
            for (std::size_t i = 0; i < n; ++i)
                z[i] = (rows[p * n + i] - r.mean[i]) / r.scale[i];
            for (std::size_t t = 0; t < terms.size(); ++t)
                A(static_cast<Eigen::Index>(p), static_cast<Eigen::Index>(t)) = monomial(z.data(), n, terms[t]);
        }
        r.terms = terms;
        f_->qr = factorise(A);
    }

    ExerciseRegression ExerciseRegressionDesign::solve(const double *targets) const
    {
        ExerciseRegression r = f_->shape;
        const Eigen::VectorXd b = Eigen::Map<const Eigen::VectorXd>(targets, f_->qr.rows());
        scripting::solve(f_->qr, b, r);
        return r;
    }

    namespace
    {
        constexpr std::size_t kLeaf = BlockedExerciseRegression::kLeafRows;
        constexpr std::size_t kLanes = 8;
        static_assert(kLeaf % kLanes == 0);

        // The leaf's loops are compiled twice, for the baseline ISA and for
        // AVX2, picked at load time: the same operations on the same kLanes
        // partial sums, without FMA, hence the same bits on both. Not under
        // the sanitizers, whose runtime is not up yet when the pick is made.
#if defined(__x86_64__) && defined(__GNUC__) && !defined(__clang__) && !defined(__SANITIZE_ADDRESS__) && \
    !defined(__SANITIZE_THREAD__) && defined(__gnu_linux__)
#define QM_LEAF_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define QM_LEAF_CLONES
#endif

        /// kLanes partial sums, added in one order.
        inline double sum_lanes(const double *lane)
        {
            return ((lane[0] + lane[4]) + (lane[2] + lane[6])) + ((lane[1] + lane[5]) + (lane[3] + lane[7]));
        }

        /// Folds a leaf of kLeaf rows (columns of kLeaf, zeros below its
        /// last row) into the k x k upper triangle R (by columns): R
        /// becomes the triangle of [R; leaf], the leaf is destroyed. The
        /// reflection of column j, H = I - tau v v' with v = (1, leaf_j /
        /// pivot), touches row j of R and the leaf alone.
        ///
        /// Column by column, each through all the reflections before it: one
        /// pass over the leaf's rows subtracts a reflection and takes the
        /// product the next one needs.
        QM_LEAF_CLONES
        void fold_leaf(double *__restrict R, double *__restrict leaf, std::size_t k, double *__restrict pivot,
                       double *__restrict tau)
        {
            for (std::size_t c = 0; c < k; ++c)
            {
                double *__restrict y = leaf + c * kLeaf;
                double *__restrict top = R + c * k;
                // The product with the first reflection, or the column's own
                // square when there is none.
                double lane[kLanes] = {};
                const double *__restrict v0 = leaf;
                for (std::size_t r = 0; r < kLeaf; r += kLanes)
                    for (std::size_t l = 0; l < kLanes; ++l)
                        lane[l] += v0[r + l] * y[r + l];
                double product = sum_lanes(lane);
                for (std::size_t j = 0; j < c; ++j)
                {
                    const double w = tau[j] * (top[j] + product / pivot[j]);
                    top[j] -= w;
                    const double a = w / pivot[j];
                    const double *__restrict v = leaf + j * kLeaf;
                    double next[kLanes] = {};
                    if (j + 1 < c)
                    {
                        const double *__restrict u = v + kLeaf;
                        for (std::size_t r = 0; r < kLeaf; r += kLanes)
                            for (std::size_t l = 0; l < kLanes; ++l)
                            {
                                const double x = y[r + l] - a * v[r + l];
                                y[r + l] = x;
                                next[l] += u[r + l] * x;
                            }
                    }
                    else
                        for (std::size_t r = 0; r < kLeaf; r += kLanes)
                            for (std::size_t l = 0; l < kLanes; ++l)
                            {
                                const double x = y[r + l] - a * v[r + l];
                                y[r + l] = x;
                                next[l] += x * x;
                            }
                    product = sum_lanes(next);
                }
                // Column c's own reflection, from what is left of it.
                if (product == 0.0)
                {
                    tau[c] = 0.0; // nothing to eliminate
                    pivot[c] = 1.0;
                    continue;
                }
                const double alpha = top[c];
                const double norm = std::sqrt(alpha * alpha + product);
                // Reflected to the side opposite to alpha: no cancellation.
                const double beta = alpha > 0.0 ? -norm : norm;
                pivot[c] = alpha - beta;
                tau[c] = -pivot[c] / beta;
                top[c] = beta;
            }
        }
    } // namespace

    void BlockedExerciseRegression::Block::reset(std::size_t n, std::size_t capacity, std::size_t n_controls)
    {
        rows = 0;
        stride = capacity;
        regressors.resize(n * capacity);
        targets.resize(capacity);
        gains.resize(capacity);
        controls.resize(n_controls * capacity);
        explained.resize(n_controls > 0 ? capacity : 0);
    }

    BlockedExerciseRegression::BlockedExerciseRegression(std::size_t n, int degree, std::size_t n_controls,
                                                         int control_degree)
        : n_controls_(n_controls)
    {
        if (control_degree > degree)
            throw InvalidInput("exercise regression: a control's degree cannot exceed the basis's");
        // monomials() goes by total degree: the first ones of the basis.
        control_terms_ = n_controls > 0 ? monomials(n, control_degree).size() : 0;
        fit_.degree = degree;
        fit_.terms = monomials(n, degree);
        // basis() multiplies by the last factor last: a monomial is the one
        // with that factor taken away times that regressor, the same
        // products in the same order.
        parent_.assign(fit_.terms.size(), 0);
        factor_.assign(fit_.terms.size(), 0);
        for (std::size_t t = 1; t < fit_.terms.size(); ++t)
        {
            std::vector<int> e = fit_.terms[t];
            std::size_t i = n;
            while (e[i - 1] == 0)
                --i;
            --e[i - 1];
            factor_[t] = i - 1;
            parent_[t] = static_cast<std::size_t>(std::find(fit_.terms.begin(), fit_.terms.end(), e) -
                                                  fit_.terms.begin());
        }
    }

    void BlockedExerciseRegression::moments(Block &block) const
    {
        const std::size_t n = block.stride > 0 ? block.regressors.size() / block.stride : 0;
        block.mean.assign(n, 0.0);
        block.squares.assign(n, 0.0);
        block.lo.assign(n, std::numeric_limits<double>::infinity());
        block.hi.assign(n, -std::numeric_limits<double>::infinity());
        if (block.rows == 0)
            return;
        for (std::size_t i = 0; i < n; ++i)
        {
            // About the first row: a constant regressor has its own value
            // for mean, and no spread.
            const double *x = block.regressors.data() + i * block.stride;
            const double origin = x[0];
            double sum = 0.0, sum2 = 0.0;
            for (std::size_t r = 0; r < block.rows; ++r)
            {
                const double d = x[r] - origin;
                sum += d;
                sum2 += d * d;
                block.lo[i] = std::min(block.lo[i], x[r]);
                block.hi[i] = std::max(block.hi[i], x[r]);
            }
            const auto m = static_cast<double>(block.rows);
            block.mean[i] = origin + sum / m;
            block.squares[i] = std::max(sum2 - sum * (sum / m), 0.0);
        }
    }

    void BlockedExerciseRegression::standardise(const std::vector<Block> &blocks)
    {
        std::vector<double> mean, squares;
        double count = 0.0;
        for (const Block &b : blocks)
        {
            if (b.rows == 0)
                continue;
            const auto m = static_cast<double>(b.rows);
            if (count == 0.0)
                mean = b.mean, squares = b.squares;
            else
                // Chan, Golub & LeVeque (1983): two samples' moments merged.
                for (std::size_t i = 0; i < mean.size(); ++i)
                {
                    const double d = b.mean[i] - mean[i];
                    squares[i] += b.squares[i] + d * d * (count * m / (count + m));
                    mean[i] += d * (m / (count + m));
                }
            count += m;
        }
        if (count == 0.0)
            throw InvalidInput("exercise regression: need as many targets as rows, and at least one");
        fit_.mean = mean;
        fit_.scale.assign(mean.size(), 1.0);
        for (std::size_t i = 0; i < mean.size(); ++i)
        {
            const double sd = std::sqrt(squares[i] / count);
            if (sd > 1e-12 * (1.0 + std::abs(mean[i])))
                fit_.scale[i] = sd;
        }
    }

    void BlockedExerciseRegression::leaf(const Block &block, std::size_t first, std::size_t count, double *phi,
                                         double *z) const
    {
        const std::size_t n = fit_.mean.size(), T = fit_.terms.size();
        for (std::size_t i = 0; i < n; ++i)
        {
            const double *x = block.regressors.data() + i * block.stride + first;
            double *zi = z + i * kLeaf;
            for (std::size_t r = 0; r < count; ++r)
                zi[r] = (x[r] - fit_.mean[i]) / fit_.scale[i];
            std::fill(zi + count, zi + kLeaf, 0.0);
        }
        std::fill(phi, phi + count, 1.0);
        std::fill(phi + count, phi + kLeaf, 0.0);
        for (std::size_t t = 1; t < T; ++t)
        {
            const double *__restrict from = phi + parent_[t] * kLeaf;
            const double *__restrict by = z + factor_[t] * kLeaf;
            double *__restrict to = phi + t * kLeaf;
            for (std::size_t r = 0; r < kLeaf; ++r)
                to[r] = from[r] * by[r];
        }
    }

    void BlockedExerciseRegression::reduce(Block &block) const
    {
        const std::size_t T = fit_.terms.size(), k = columns() + 1;
        block.triangle.assign(k * k, 0.0);
        std::vector<double> pivot(k), tau(k);
        block.leaf_storage.resize((k + fit_.mean.size()) * kLeaf);
        double *phi = block.leaf_storage.data();
        for (std::size_t first = 0; first < block.rows; first += kLeaf)
        {
            const std::size_t count = std::min(kLeaf, block.rows - first);
            leaf(block, first, count, phi, phi + k * kLeaf);
            for (std::size_t c = 0; c < n_controls_; ++c)
            {
                const double *control = block.controls.data() + c * block.stride + first;
                for (std::size_t t = 0; t < control_terms_; ++t)
                {
                    const double *__restrict from = phi + t * kLeaf;
                    double *__restrict to = phi + (T + c * control_terms_ + t) * kLeaf;
                    for (std::size_t r = 0; r < count; ++r)
                        to[r] = control[r] * from[r];
                    std::fill(to + count, to + kLeaf, 0.0);
                }
            }
            double *y = phi + (k - 1) * kLeaf;
            std::copy_n(block.targets.data() + first, count, y);
            std::fill(y + count, y + kLeaf, 0.0);
            fold_leaf(block.triangle.data(), phi, k, pivot.data(), tau.data());
        }
    }

    void BlockedExerciseRegression::solve(const std::vector<Block> &blocks)
    {
        const std::size_t T = fit_.terms.size(), k = columns() + 1;
        std::vector<double> R(k * k, 0.0), rows(k * kLeaf), pivot(k), tau(k);
        // The triangles folded in block order, as many at a time as a leaf
        // holds (their rows below the diagonal are zero).
        std::size_t filled = 0;
        std::fill(rows.begin(), rows.end(), 0.0);
        const auto fold = [&]
        {
            fold_leaf(R.data(), rows.data(), k, pivot.data(), tau.data());
            std::fill(rows.begin(), rows.end(), 0.0);
            filled = 0;
        };
        for (const Block &b : blocks)
        {
            if (b.rows == 0)
                continue;
            for (std::size_t r = 0; r < k; ++r)
            {
                for (std::size_t c = r; c < k; ++c)
                    rows[c * kLeaf + filled] = b.triangle[c * k + r];
                if (++filled == kLeaf)
                    fold();
            }
        }
        if (filled > 0)
            fold();
        const Eigen::Map<const Eigen::MatrixXd> folded(R.data(), static_cast<Eigen::Index>(k),
                                                       static_cast<Eigen::Index>(k));
        const auto t = static_cast<Eigen::Index>(k - 1);
        const Eigen::MatrixXd A = folded.topLeftCorner(t, t);
        const Eigen::VectorXd b = folded.col(t).head(t);
        scripting::solve(A, b, fit_);
        control_beta_.assign(fit_.beta.begin() + static_cast<std::ptrdiff_t>(T), fit_.beta.end());
        fit_.beta.resize(T);
    }

    void BlockedExerciseRegression::gains(Block &block) const
    {
        const std::size_t T = fit_.terms.size();
        block.leaf_storage.resize((T + fit_.mean.size()) * kLeaf);
        double *phi = block.leaf_storage.data();
        for (std::size_t first = 0; first < block.rows; first += kLeaf)
        {
            const std::size_t count = std::min(kLeaf, block.rows - first);
            leaf(block, first, count, phi, phi + T * kLeaf);
            double *__restrict g = block.gains.data() + first;
            std::fill(g, g + count, 0.0);
            for (std::size_t t = 0; t < T; ++t)
            {
                const double beta = fit_.beta[t];
                const double *__restrict column = phi + t * kLeaf;
                for (std::size_t r = 0; r < count; ++r)
                    g[r] += beta * column[r];
            }
            if (n_controls_ == 0)
                continue;
            double *__restrict explained = block.explained.data() + first;
            std::fill(explained, explained + count, 0.0);
            for (std::size_t c = 0; c < n_controls_; ++c)
            {
                const double *__restrict control = block.controls.data() + c * block.stride + first;
                for (std::size_t t = 0; t < control_terms_; ++t)
                {
                    const double beta = control_beta_[c * control_terms_ + t];
                    const double *__restrict column = phi + t * kLeaf;
                    for (std::size_t r = 0; r < count; ++r)
                        explained[r] += beta * (control[r] * column[r]);
                }
            }
        }
    }

    ExerciseRegression fit_differential_regression(const std::vector<std::vector<double>> &rows,
                                                   const std::vector<double> &targets,
                                                   const std::vector<double> &derivatives, int degree,
                                                   double lambda)
    {
        if (rows.empty() || rows.size() != targets.size() || derivatives.size() != targets.size())
            throw InvalidInput("differential regression: need as many targets and derivatives as rows");
        if (!(lambda >= 0.0) || !std::isfinite(lambda))
            throw InvalidInput("differential regression: the weight of the derivatives must be >= 0");
        // λ₀ = Var(y) / Var(z); a slope that hardly varies (a swap's, in a
        // narrow bucket) is information all the same: its variance is
        // floored at a millionth of its mean square. Derivatives all zero (an
        // expired option) and targets that do not vary leave the plain fit.
        double square_z = 0.0;
        for (const double v : derivatives)
            square_z += v * v / static_cast<double>(derivatives.size());
        if (lambda == 0.0 || !(square_z > 0.0))
            return fit_exercise_regression(rows, targets, degree);
        const double weight = std::sqrt(lambda * variance(targets) / std::max(variance(derivatives), 1e-6 * square_z));
        if (!(weight > 0.0) || !std::isfinite(weight))
            return fit_exercise_regression(rows, targets, degree);

        const std::size_t n = rows.front().size(), m = rows.size();
        ExerciseRegression r;
        r.degree = degree;
        standardise(rows, r);
        const auto terms = monomials(n, degree);
        const auto T = static_cast<Eigen::Index>(terms.size());
        Eigen::MatrixXd A(static_cast<Eigen::Index>(2 * m), T);
        Eigen::VectorXd b(static_cast<Eigen::Index>(2 * m));
        std::vector<double> z(n);
        for (std::size_t p = 0; p < m; ++p)
        {
            for (std::size_t i = 0; i < n; ++i)
                z[i] = (rows[p][i] - r.mean[i]) / r.scale[i];
            const auto row = static_cast<Eigen::Index>(p), drow = static_cast<Eigen::Index>(m + p);
            for (Eigen::Index t = 0; t < T; ++t)
            {
                const std::vector<int> &e = terms[static_cast<std::size_t>(t)];
                double phi = 1.0, dphi = 0.0;
                // d/dx0 of Π z_k^e_k, with z0 = (x0 - mean) / scale.
                if (e[0] > 0)
                {
                    dphi = static_cast<double>(e[0]) / r.scale[0];
                    for (int k = 1; k < e[0]; ++k)
                        dphi *= z[0];
                }
                for (std::size_t i = 0; i < n; ++i)
                    for (int k = 0; k < e[i]; ++k)
                        phi *= z[i];
                for (std::size_t i = 1; i < n; ++i)
                    for (int k = 0; k < e[i]; ++k)
                        dphi *= z[i];
                A(row, t) = phi;
                A(drow, t) = weight * dphi;
            }
            b(row) = targets[p];
            b(drow) = weight * derivatives[p];
        }
        solve(A, b, r);
        r.terms = terms;
        return r;
    }

} // namespace quantModeling::scripting
