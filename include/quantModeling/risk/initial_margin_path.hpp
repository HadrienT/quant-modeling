#ifndef QM_RISK_INITIAL_MARGIN_PATH_HPP
#define QM_RISK_INITIAL_MARGIN_PATH_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/bucketed_table.hpp"

#include <cmath>
#include <vector>

namespace quantModeling
{

    /**
     * @file initial_margin_path.hpp
     * @brief A fitted dynamic initial margin (risk/initial_margin.hpp) as
     *        plain arrays, and its evaluation on one path -- on the host or
     *        in a kernel (#281 step 4, lot G8 of blueprint/wp/23-xva.md §20).
     *
     * Per reporting date r, with V the netting set's value at the lagged
     * date t_r - MPoR:
     *
     *   IM(t_r) = s (|μ_r(V)| + q sqrt(σ²_r(V)))      (σ²_r(V) <= 0: its average)
     *
     * and the scaled margin of today where the lagged date is today. The
     * amount in brackets covers both sides; the scaling s is that of the
     * margin received or of the margin posted, when today's amounts they are
     * anchored on differ (DimSettings::im_today_posted, #824). μ_r
     * and σ²_r are regressions by buckets on V, each bucket a polynomial
     * in the standardised value z = (V - mean) / scale -- what
     * BucketedRegression evaluates, in the same order of operations.
     */

    /// The fitted model, flattened. DynamicInitialMargin::table() fills it.
    /// Its regressions are BucketTable's arrays.
    struct InitialMarginTable : BucketTable
    {
        /// Per reporting date: its index on the grid, that of its lagged
        /// date (-1: today), the first bucket and the bucket count of the
        /// mean's regression and of the variance's, and the residuals'
        /// average square.
        std::vector<int> date, lagged;
        std::vector<int> mean_first, mean_buckets, variance_first, variance_buckets;
        std::vector<Real> average_variance;
        /// The scaled margin in place today, the scaling and the quantile q.
        Real today = 0.0;
        Real scaling = 1.0;
        Real quantile = 0.0;
        /// Today's margin and the scaling of the margin posted.
        Real today_posted = 0.0;
        Real scaling_posted = 1.0;

        std::size_t dates() const { return date.size(); }
    };

    /// The same arrays as pointers, for a kernel (or the host).
    struct InitialMarginView
    {
        const int *lagged = nullptr;
        const int *mean_first = nullptr, *mean_buckets = nullptr, *variance_first = nullptr,
                  *variance_buckets = nullptr;
        const Real *average_variance = nullptr;
        const Real *edge = nullptr, *center = nullptr, *scale = nullptr;
        const int *degree = nullptr, *term_first = nullptr, *terms = nullptr;
        const int *power = nullptr;
        const Real *beta = nullptr;
        Real today = 0.0;
        Real scaling = 1.0;
        Real quantile = 0.0;
        Real today_posted = 0.0;
        Real scaling_posted = 1.0;
    };

    /// The margin in place on one path at one date, each way.
    struct InitialMarginAmounts
    {
        Real received = 0.0;
        Real posted = 0.0;
    };

    inline InitialMarginView view(const InitialMarginTable &t)
    {
        return {t.lagged.data(),
                t.mean_first.data(),
                t.mean_buckets.data(),
                t.variance_first.data(),
                t.variance_buckets.data(),
                t.average_variance.data(),
                t.edge.data(),
                t.center.data(),
                t.scale.data(),
                t.degree.data(),
                t.term_first.data(),
                t.terms.data(),
                t.power.data(),
                t.beta.data(),
                t.today,
                t.scaling,
                t.quantile,
                t.today_posted,
                t.scaling_posted};
    }

    /// The margins in place at reporting date r of a path whose netting set
    /// is worth `value_lagged` at the lagged date (unread when it is today).
    QM_HOST_DEVICE inline InitialMarginAmounts initial_margins_at(const InitialMarginView &m, int r, Real value_lagged)
    {
        if (m.lagged[r] < 0)
            return {m.today, m.today_posted};
        const Real fitted = bucketed_value(m, m.variance_first[r], m.variance_buckets[r], value_lagged);
        const Real raw = fabs(bucketed_value(m, m.mean_first[r], m.mean_buckets[r], value_lagged)) +
                         m.quantile * sqrt(fitted > 0.0 ? fitted : m.average_variance[r]);
        return {m.scaling * raw, m.scaling_posted * raw};
    }

} // namespace quantModeling

#endif // QM_RISK_INITIAL_MARGIN_PATH_HPP
