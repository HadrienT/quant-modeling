#ifndef QM_UTILS_BUCKETED_TABLE_HPP
#define QM_UTILS_BUCKETED_TABLE_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"

#include <vector>

namespace quantModeling
{

    /**
     * @file bucketed_table.hpp
     * @brief Fitted regressions by buckets (utils/bucketed_regression.hpp) of
     *        one regressor, as plain arrays, and their evaluation -- on the
     *        host or in a kernel: the dynamic initial margin's
     *        (risk/initial_margin_path.hpp) and a Bermudan's continuation
     *        value (engines/xva/exposure_program.hpp).
     */

    /// Regressions one after the other. append_buckets() fills it.
    struct BucketTable
    {
        /// Per bucket: its upper edge (the last one's is never read), the
        /// standardisation of the value, its degree and its terms.
        std::vector<Real> edge, center, scale;
        std::vector<int> degree, term_first, terms;
        /// Per term: the power of z and its coefficient.
        std::vector<int> power;
        std::vector<Real> beta;
    };

    /// The same arrays as pointers.
    struct BucketView
    {
        const Real *edge = nullptr, *center = nullptr, *scale = nullptr;
        const int *degree = nullptr, *term_first = nullptr, *terms = nullptr;
        const int *power = nullptr;
        const Real *beta = nullptr;
    };

    inline BucketView bucket_view(const BucketTable &t)
    {
        return {t.edge.data(), t.center.data(), t.scale.data(), t.degree.data(),
                t.term_first.data(), t.terms.data(), t.power.data(), t.beta.data()};
    }

    /// Regression by buckets at `v`: the first bucket whose edge is above
    /// v (std::upper_bound's), then its polynomial; no bucket predicts 0.
    /// `Buckets`: a view with BucketView's arrays.
    template <class Buckets>
    QM_HOST_DEVICE inline Real bucketed_value(const Buckets &m, int first, int buckets, Real v)
    {
        if (buckets == 0)
            return 0.0;
        int b = first;
        while (b < first + buckets - 1 && !(v < m.edge[b]))
            ++b;
        const int count = m.terms[b];
        if (count == 0)
            return 0.0;
        // The powers of z, then one product per term, as
        // PolynomialRegression does (its products by 1.0 are exact).
        Real power[8];
        const Real z = (v - m.center[b]) / m.scale[b];
        power[0] = 1.0;
        for (int d = 1; d <= m.degree[b]; ++d)
            power[d] = power[d - 1] * z;
        Real value = 0.0;
        for (int t = 0; t < count; ++t)
        {
            const int at = m.term_first[b] + t;
            value = value + m.beta[at] * power[m.power[at]];
        }
        return value;
    }

} // namespace quantModeling

#endif // QM_UTILS_BUCKETED_TABLE_HPP
