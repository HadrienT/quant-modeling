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

        /// The rows, sorted by their one regressor, that are worth no more
        /// than `floor`.
        RowRange worthless_rows(const std::vector<Real> &rows, const std::vector<std::size_t> &order, Real floor)
        {
            const auto first = std::partition_point(order.begin(), order.end(),
                                                    [&](std::size_t r)
                                                    { return rows[r] < -floor; });
            const auto last = std::partition_point(first, order.end(), [&](std::size_t r)
                                                   { return rows[r] <= floor; });
            return {static_cast<std::size_t>(first - order.begin()), static_cast<std::size_t>(last - order.begin())};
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
                settings.differential, settings.target};
    }

    BucketPlan bucket_plan(std::size_t count, std::size_t n, const RegressionSettings &settings,
                           RowRange worthless)
    {
        const RegressionSettings s = resolved(settings);
        const std::size_t buckets = bucket_count(count, n, s);
        BucketPlan plan;
        for (std::size_t b = 0; b <= buckets; ++b)
            plan.cut.push_back(b * count / buckets);
        const auto among = [&worthless](std::size_t cut)
        { return cut > worthless.first && cut < worthless.last; };
        const bool apart = std::any_of(plan.cut.begin() + 1, plan.cut.end() - 1, among);
        if (apart)
        {
            const std::size_t thin = kRowsPerTerm * scripting::monomials(n, s.degree).size();
            std::vector<std::size_t> cut{0};
            for (std::size_t b = 1; b < buckets; ++b)
                if (plan.cut[b] + thin <= worthless.first)
                    cut.push_back(plan.cut[b]);
            if (worthless.first > 0)
                cut.push_back(worthless.first);
            if (worthless.last < count)
                cut.push_back(worthless.last);
            for (std::size_t b = 1; b < buckets; ++b)
                if (plan.cut[b] >= worthless.last + thin)
                    cut.push_back(plan.cut[b]);
            cut.push_back(count);
            plan.cut = std::move(cut);
        }
        for (std::size_t b = 0; b + 1 < plan.cut.size(); ++b)
            plan.degree.push_back(apart && plan.cut[b] == worthless.first
                                      ? 0
                                      : trusted_degree(plan.cut[b + 1] - plan.cut[b], n, s.degree));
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

    PolynomialRegression PolynomialRegression::of_one_regressor(Real centre, Real scale, std::vector<Real> beta)
    {
        if (beta.empty() || beta.size() > static_cast<std::size_t>(kMaxDegree) + 1 || !(scale > 0.0))
            throw InvalidInput("regression: a polynomial needs 1 to " + std::to_string(kMaxDegree + 1) +
                               " coefficients and a positive scale");
        PolynomialRegression out;
        out.fit_.mean = {centre};
        out.fit_.scale = {scale};
        out.fit_.degree = static_cast<int>(beta.size()) - 1;
        out.fit_.terms = scripting::monomials(1, out.fit_.degree);
        out.fit_.beta = std::move(beta);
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

    BucketedRegression BucketedRegression::of_pieces(std::vector<Real> edges, std::vector<PolynomialRegression> pieces)
    {
        if (pieces.empty() || edges.size() + 1 != pieces.size() || !std::is_sorted(edges.begin(), edges.end()))
            throw InvalidInput("regression: the pieces need increasing edges, one between two of them");
        BucketedRegression out;
        out.edges_ = std::move(edges);
        out.buckets_ = std::move(pieces);
        return out;
    }

    BucketedRegressionDesign::BucketedRegressionDesign(const std::vector<Real> &rows, std::size_t n,
                                                       std::size_t count, const RegressionSettings &settings,
                                                       bool worthless_apart)
    {
        const RegressionSettings s = resolved(settings);
        if (count == 0)
            return;
        if (n == 0 || n > kMaxRegressors || rows.size() != count * n)
            throw InvalidInput("regression: inconsistent regressors");
        if (worthless_apart && n != 1)
            throw InvalidInput("regression: only values, one regressor, can be worth nothing");
        order_ = by_first_regressor(rows, n, count);
        RowRange worthless;
        if (worthless_apart)
        {
            Real squares = 0.0;
            for (const Real v : rows)
                squares += v * v;
            floor_ = kWorthless * std::sqrt(squares / static_cast<Real>(count));
            worthless = worthless_rows(rows, order_, floor_);
        }
        const BucketPlan plan = bucket_plan(count, n, s, worthless);
        cut_ = plan.cut;
        const std::size_t buckets = plan.buckets();
        std::vector<Real> bucket_rows;
        for (std::size_t b = 0; b < buckets; ++b)
        {
            const std::size_t first = cut_[b], last = cut_[b + 1];
            bucket_rows.clear();
            for (std::size_t r = first; r < last; ++r)
                bucket_rows.insert(bucket_rows.end(), rows.begin() + static_cast<std::ptrdiff_t>(order_[r] * n),
                                   rows.begin() + static_cast<std::ptrdiff_t>((order_[r] + 1) * n));
            buckets_.emplace_back(bucket_rows.data(), last - first, n, plan.degree[b]);
            if (b + 1 < buckets)
                edges_.push_back(0.5 * (rows[order_[last - 1] * n] + rows[order_[last] * n]));
        }
    }

    BucketedRegression BucketedRegressionDesign::fit(const std::vector<Real> &targets, Real nothing) const
    {
        if (targets.size() != order_.size())
            throw InvalidInput("regression: one target per row is needed");
        BucketedRegression out;
        out.edges_ = edges_;
        std::vector<Real> bucket_targets;
        for (std::size_t b = 0; b < buckets_.size(); ++b)
        {
            const std::size_t first = cut_[b], last = cut_[b + 1];
            bucket_targets.clear();
            Real total = 0.0;
            for (std::size_t r = first; r < last; ++r)
            {
                bucket_targets.push_back(targets[order_[r]]);
                total += bucket_targets.back();
            }
            PolynomialRegression polynomial;
            polynomial.fit_ = buckets_[b].solve(bucket_targets.data());
            if (nothing > 0.0 && total < nothing * static_cast<Real>(last - first))
            {
                // The first monomial is the constant.
                std::fill(polynomial.fit_.beta.begin(), polynomial.fit_.beta.end(), 0.0);
                polynomial.fit_.beta[0] = nothing;
            }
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
