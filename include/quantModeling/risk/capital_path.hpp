#ifndef QM_RISK_CAPITAL_PATH_HPP
#define QM_RISK_CAPITAL_PATH_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/regulatory/sa_ccr_path.hpp"

#include <vector>

/**
 * @file capital_path.hpp
 * @brief The SA-CCR exposure at default of one path at each reporting date,
 *        as plain arrays and their evaluation -- on the host or in a kernel
 *        (#281 step 6, blueprint/wp/23-xva.md §20).
 *
 * projected_capital() ages the trades and aggregates their add-ons on every
 * path. Most of that is the same on every path: sa_ccr_path_table() does it
 * once per date, and keeps apart only the options whose supervisory delta,
 * or whose exercise, is read off the path (CapitalInputs::option_underlying,
 * #154 B5): their effective notional is a coefficient times Φ(d), added to
 * its hedging set's maturity bucket before the aggregation of CRE52.57.
 */

namespace quantModeling
{

    /// An option at one reporting date, its effective notional read off the
    /// path.
    struct CapitalPathOption
    {
        /// Before the last exercise date the delta moves with the path's P;
        /// after it the underlying is there where P ended in the money.
        enum Mode : int
        {
            Live = 0,
            Exercised = 1
        };
        int option; ///< index among the options read on the path
        int set;    ///< its interest rate hedging set
        int bucket; ///< its maturity bucket (0, 1, 2)
        int mode;
        int call;
        int padding = 0;
        Real shift;
        Real strike; ///< K, without the shift
        Real sigma;
        Time exercise; ///< time left to the last exercise date
        /// Signed: adjusted notional × maturity factor, + for a bought
        /// option (Live) or for an underlying long the rate (Exercised).
        Real unmargined, margined;
    };

    struct CapitalPathTable
    {
        /// Per reporting date: the add-ons that are the same on every path
        /// -- all of them at a date with no option read on the path, those
        /// outside the interest rate class at the others.
        std::vector<Real> add_on_unmargined, add_on_margined;
        /// Per reporting date, the first of its options, and one more entry.
        std::vector<int> option_first;
        std::vector<CapitalPathOption> options;
        /// [(date × sets + set) × 3 + bucket]: the effective notional of the
        /// trades that do not depend on the path, at the dates with options.
        std::vector<Real> rate_unmargined, rate_margined;
        /// Per hedging set: the supervisory factor with its scaling.
        std::vector<Real> set_factor;
        /// TH + MTA - NICA under a margin agreement.
        bool margined = false;
        Real largest_uncalled = 0.0;
        /// Per reporting date: the capital per unit of EAD.
        std::vector<Real> default_rate, cva_rate;

        std::size_t dates() const { return add_on_unmargined.size(); }
    };

    struct CapitalPathView
    {
        const Real *add_on_unmargined = nullptr, *add_on_margined = nullptr;
        const int *option_first = nullptr;
        const CapitalPathOption *options = nullptr;
        const Real *rate_unmargined = nullptr, *rate_margined = nullptr;
        const Real *set_factor = nullptr;
        int sets = 0;
        bool margined = false;
        Real largest_uncalled = 0.0;
    };

    inline CapitalPathView view(const CapitalPathTable &t)
    {
        return {t.add_on_unmargined.data(),
                t.add_on_margined.data(),
                t.option_first.data(),
                t.options.data(),
                t.rate_unmargined.data(),
                t.rate_margined.data(),
                t.set_factor.data(),
                static_cast<int>(t.set_factor.size()),
                t.margined,
                t.largest_uncalled};
    }

    /// The part of its coefficients an option counts for on a path:
    /// `underlying` is P at the date (Live) or at the last exercise date
    /// (Exercised). As aged_trade(trade, t, state) followed by
    /// sa_ccr::supervisory_delta().
    QM_HOST_DEVICE inline Real capital_option_weight(const CapitalPathOption &o, Real underlying)
    {
        if (o.mode == CapitalPathOption::Exercised)
            return (o.call != 0 ? underlying > o.strike : underlying < o.strike) ? 1.0 : 0.0;
        if (!(underlying + o.shift > 0.0))
            return o.call != 0 ? 0.0 : -1.0; // the limits of Φ(d) and -Φ(-d)
        return sa_ccr::bought_option_delta(o.call != 0, underlying + o.shift, o.strike + o.shift, o.sigma, o.exercise);
    }

    /**
     * @brief EAD of one path at reporting date r.
     * @param value_minus_collateral V - C before any initial margin.
     * @param margin_held            the initial margin held on the path: it
     *        lowers V - C and counts as NICA.
     * @param underlying             underlying(o): P for the entry `o` of the
     *        table, at the date its mode reads -- or anything else
     *        capital_option_weight() has an overload for.
     *
     * `T` is a double, or the differentiable number of the adjoint runs.
     */
    template <class T, class Underlying>
    QM_HOST_DEVICE inline T capital_path_ead(const CapitalPathView &c, int r, const T &value_minus_collateral,
                                             const T &margin_held, const Underlying &underlying)
    {
        T unmargined(c.add_on_unmargined[r]), margined(c.margined ? c.add_on_margined[r] : 0.0);
        const int first = c.option_first[r], last = c.option_first[r + 1];
        if (first < last)
            for (int h = 0; h < c.sets; ++h)
            {
                const int at = (r * c.sets + h) * 3;
                T u[3], m[3];
                for (int b = 0; b < 3; ++b)
                {
                    u[b] = T(c.rate_unmargined[at + b]);
                    m[b] = T(c.margined ? c.rate_margined[at + b] : 0.0);
                }
                for (int j = first; j < last; ++j)
                {
                    const CapitalPathOption &o = c.options[j];
                    if (o.set != h)
                        continue;
                    const T weight = capital_option_weight(o, underlying(o));
                    u[o.bucket] += weight * o.unmargined;
                    m[o.bucket] += weight * o.margined;
                }
                unmargined += c.set_factor[h] * sa_ccr::rate_effective_notional(u[0], u[1], u[2]);
                margined += c.set_factor[h] * sa_ccr::rate_effective_notional(m[0], m[1], m[2]);
            }
        const T net = value_minus_collateral - margin_held;
        if (c.margined)
            return sa_ccr::margined_ead(net, unmargined, T(c.largest_uncalled - margin_held), margined);
        return sa_ccr::unmargined_ead(net, unmargined);
    }

} // namespace quantModeling

#endif // QM_RISK_CAPITAL_PATH_HPP
