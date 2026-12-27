#include "quantModeling/utils/bucketed_regression.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// Points per basis function below which a degree is not trusted.
        constexpr std::size_t kRowsPerTerm = 10;
        constexpr int kMaxDegree = 6;
        constexpr int kMaxBuckets = 64;

        /// Fewer points than the basis can be trusted with: a lower degree,
        /// down to the mean of the targets.
        int trusted_degree(std::size_t count, std::size_t n, int degree)
        {
            while (degree > 0 && count < kRowsPerTerm * scripting::monomials(n, degree).size())
                --degree;
            return degree;
        }

        /// As many buckets as asked, unless they would be too thin for the
        /// polynomial each one carries.
        std::size_t bucket_count(std::size_t count, std::size_t n, const RegressionSettings &s)
        {
            const std::size_t terms = scripting::monomials(n, s.degree).size();
            return std::clamp<std::size_t>(count / (kRowsPerTerm * terms), 1, static_cast<std::size_t>(s.buckets));
        }

        /// The rows by increasing first regressor. Ties keep the order of the
        /// paths: the fit does not depend on the sorting algorithm.
        std::vector<std::size_t> by_first_regressor(const std::vector<Real> &rows, std::size_t n, std::size_t count)
        {
            std::vector<std::size_t> order(count);
            for (std::size_t r = 0; r < count; ++r)
                order[r] = r;
            std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
                             { return rows[a * n] < rows[b * n]; });
            return order;
        }
    } // namespace

    RegressionSettings resolved(const RegressionSettings &settings)
    {
        if (settings.degree < 0 || settings.degree > kMaxDegree)
            throw InvalidInput("regression: the degree of the basis must be between 0 (automatic) and " +
                               std::to_string(kMaxDegree));
        if (settings.buckets < 0 || settings.buckets > kMaxBuckets)
            throw InvalidInput("regression: the number of buckets must be between 0 (automatic) and " +
                               std::to_string(kMaxBuckets));
        if (!(settings.differential >= 0.0) || !std::isfinite(settings.differential))
            throw InvalidInput("regression: the weight of the differentials must be finite and >= 0");
        return {settings.degree > 0 ? settings.degree : 2, settings.buckets > 0 ? settings.buckets : 4,
                settings.differential};
    }

    BucketPlan bucket_plan(std::size_t count, std::size_t n, const RegressionSettings &settings)
    {
        const RegressionSettings s = resolved(settings);
        BucketPlan plan;
        plan.buckets = bucket_count(count, n, s);
        for (std::size_t b = 0; b < plan.buckets; ++b)
            plan.degree.push_back(
                trusted_degree((b + 1) * count / plan.buckets - b * count / plan.buckets, n, s.degree));
        return plan;
    }

    std::size_t regression_memory(std::size_t count, std::size_t n, const RegressionSettings &settings)
    {
        if (count == 0)
            return 0;
        const RegressionSettings s = resolved(settings);
        const std::size_t terms = scripting::monomials(n, s.degree).size();
        const std::size_t buckets = bucket_count(count, n, s);
        const std::size_t points = (count + buckets - 1) / buckets;
        // One bucket: its rows as gathered (a vector that grows by doubling)
        // and as the table and the flat matrix fit() makes of them, its
        // targets, the design matrix and the QR's copy of it, and the
        // right-hand sides.
        const std::size_t table = sizeof(std::vector<double>) + n * sizeof(Real);
        const std::size_t per_point = (2 * n + 2 + n + 2 * terms + 2) * sizeof(Real) + table;
        return count * sizeof(std::size_t) + points * per_point;
    }

    PolynomialRegression PolynomialRegression::fit(const std::vector<Real> &rows, std::size_t n,
                                                   const std::vector<Real> &targets, int degree)
    {
        static const std::vector<Real> none;
        return fit(rows, n, targets, none, degree, 0.0);
    }

    PolynomialRegression PolynomialRegression::fit(const std::vector<Real> &rows, std::size_t n,
                                                   const std::vector<Real> &targets,
                                                   const std::vector<Real> &derivatives, int degree, Real lambda)
    {
        PolynomialRegression out;
        const std::size_t count = targets.size();
        if (count == 0)
            return out;
        if (n == 0 || n > kMaxRegressors || rows.size() != count * n)
            throw InvalidInput("regression: inconsistent regressors");
        const bool differential = lambda > 0.0;
        if (differential && derivatives.size() != count)
            throw InvalidInput("regression: one derivative per row is needed");
        degree = trusted_degree(count, n, degree);
        std::vector<std::vector<double>> table(count, std::vector<double>(n));
        for (std::size_t r = 0; r < count; ++r)
            std::copy_n(rows.begin() + static_cast<std::ptrdiff_t>(r * n), n, table[r].begin());
        out.fit_ = differential ? scripting::fit_differential_regression(table, targets, derivatives, degree, lambda)
                                : scripting::fit_exercise_regression(table, targets, degree);
        return out;
    }

    Real PolynomialRegression::operator()(const Real *regressors) const
    {
        if (fit_.beta.empty())
            return 0.0;
        // Powers of each standardised regressor, then one product per monomial.
        std::array<std::array<Real, kMaxDegree + 1>, kMaxRegressors> power;
        const std::size_t n = fit_.mean.size();
        for (std::size_t k = 0; k < n; ++k)
        {
            const Real z = (regressors[k] - fit_.mean[k]) / fit_.scale[k];
            power[k][0] = 1.0;
            for (int d = 1; d <= fit_.degree; ++d)
                power[k][static_cast<std::size_t>(d)] = power[k][static_cast<std::size_t>(d - 1)] * z;
        }
        Real value = 0.0;
        for (std::size_t t = 0; t < fit_.terms.size(); ++t)
        {
            Real phi = 1.0;
            for (std::size_t k = 0; k < n; ++k)
                phi *= power[k][static_cast<std::size_t>(fit_.terms[t][k])];
            value += fit_.beta[t] * phi;
        }
        return value;
    }

    BucketedRegression BucketedRegression::fit(const std::vector<Real> &rows, std::size_t n,
                                               const std::vector<Real> &targets,
                                               const RegressionSettings &settings)
    {
        RegressionSettings plain = settings;
        plain.differential = 0.0;
        static const std::vector<Real> none;
        return fit(rows, n, targets, none, plain);
    }

    BucketedRegression BucketedRegression::fit(const std::vector<Real> &rows, std::size_t n,
                                               const std::vector<Real> &targets,
                                               const std::vector<Real> &derivatives,
                                               const RegressionSettings &settings)
    {
        const RegressionSettings s = resolved(settings);
        const bool differential = s.differential > 0.0;
        if (differential && derivatives.size() != targets.size())
            throw InvalidInput("regression: one derivative per row is needed");
        BucketedRegression out;
        const std::size_t count = targets.size();
        if (count == 0)
            return out;
        if (n == 0 || n > kMaxRegressors || rows.size() != count * n)
            throw InvalidInput("regression: inconsistent regressors");

        const std::size_t buckets = bucket_count(count, n, s);
        const std::vector<std::size_t> order = by_first_regressor(rows, n, count);
        std::vector<Real> bucket_rows, bucket_targets, bucket_derivatives;
        for (std::size_t b = 0; b < buckets; ++b)
        {
            const std::size_t first = b * count / buckets, last = (b + 1) * count / buckets;
            bucket_rows.clear();
            bucket_targets.clear();
            bucket_derivatives.clear();
            for (std::size_t r = first; r < last; ++r)
            {
                const std::size_t row = order[r];
                bucket_rows.insert(bucket_rows.end(),
                                   rows.begin() + static_cast<std::ptrdiff_t>(row * n),
                                   rows.begin() + static_cast<std::ptrdiff_t>((row + 1) * n));
                bucket_targets.push_back(targets[row]);
                if (differential)
                    bucket_derivatives.push_back(derivatives[row]);
            }
            out.buckets_.push_back(PolynomialRegression::fit(bucket_rows, n, bucket_targets, bucket_derivatives,
                                                             s.degree, s.differential));
            if (b + 1 < buckets)
                out.edges_.push_back(0.5 * (rows[order[last - 1] * n] + rows[order[last] * n]));
        }
        return out;
    }

    BucketedRegressionDesign::BucketedRegressionDesign(const std::vector<Real> &rows, std::size_t n,
                                                       std::size_t count, const RegressionSettings &settings)
    {
        const RegressionSettings s = resolved(settings);
        if (count == 0)
            return;
        if (n == 0 || n > kMaxRegressors || rows.size() != count * n)
            throw InvalidInput("regression: inconsistent regressors");
        const std::size_t buckets = bucket_count(count, n, s);
        order_ = by_first_regressor(rows, n, count);
        std::vector<Real> bucket_rows;
        for (std::size_t b = 0; b < buckets; ++b)
        {
            const std::size_t first = b * count / buckets, last = (b + 1) * count / buckets;
            bucket_rows.clear();
            for (std::size_t r = first; r < last; ++r)
                bucket_rows.insert(bucket_rows.end(), rows.begin() + static_cast<std::ptrdiff_t>(order_[r] * n),
                                   rows.begin() + static_cast<std::ptrdiff_t>((order_[r] + 1) * n));
            buckets_.emplace_back(bucket_rows.data(), last - first, n, trusted_degree(last - first, n, s.degree));
            if (b + 1 < buckets)
                edges_.push_back(0.5 * (rows[order_[last - 1] * n] + rows[order_[last] * n]));
        }
    }

    BucketedRegression BucketedRegressionDesign::fit(const std::vector<Real> &targets) const
    {
        if (targets.size() != order_.size())
            throw InvalidInput("regression: one target per row is needed");
        BucketedRegression out;
        out.edges_ = edges_;
        const std::size_t count = order_.size(), buckets = buckets_.size();
        std::vector<Real> bucket_targets;
        for (std::size_t b = 0; b < buckets; ++b)
        {
            const std::size_t first = b * count / buckets, last = (b + 1) * count / buckets;
            bucket_targets.clear();
            for (std::size_t r = first; r < last; ++r)
                bucket_targets.push_back(targets[order_[r]]);
            PolynomialRegression polynomial;
            polynomial.fit_ = buckets_[b].solve(bucket_targets.data());
            out.buckets_.push_back(std::move(polynomial));
        }
        return out;
    }

    Real BucketedRegression::operator()(const Real *regressors) const
    {
        if (buckets_.empty())
            return 0.0;
        const std::size_t b = static_cast<std::size_t>(
            std::upper_bound(edges_.begin(), edges_.end(), regressors[0]) - edges_.begin());
        return buckets_[b](regressors);
    }

    void append_buckets(BucketTable &t, const BucketedRegression &regression)
    {
        for (std::size_t b = 0; b < regression.buckets(); ++b)
        {
            const scripting::ExerciseRegression &c = regression.bucket(b).coefficients();
            if (!c.beta.empty() && c.mean.size() != 1)
                throw InvalidInput("regression: only one of a single regressor is evaluated from a table");
            if (c.degree > 6)
                throw InvalidInput("regression: a table is evaluated for degrees up to 6");
            t.edge.push_back(b < regression.edges().size() ? regression.edges()[b]
                                                           : std::numeric_limits<Real>::infinity());
            t.center.push_back(c.beta.empty() ? 0.0 : c.mean[0]);
            t.scale.push_back(c.beta.empty() ? 1.0 : c.scale[0]);
            t.degree.push_back(c.beta.empty() ? 0 : c.degree);
            t.term_first.push_back(static_cast<int>(t.beta.size()));
            t.terms.push_back(static_cast<int>(c.beta.size()));
            for (std::size_t k = 0; k < c.beta.size(); ++k)
            {
                t.power.push_back(c.terms[k][0]);
                t.beta.push_back(c.beta[k]);
            }
        }
    }

} // namespace quantModeling
