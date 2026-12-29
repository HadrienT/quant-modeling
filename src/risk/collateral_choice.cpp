#include "quantModeling/risk/collateral_choice.hpp"

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/utils/gaussian_source.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>

namespace quantModeling
{
    namespace
    {
        constexpr Time kLongestStep = 1.0 / 52.0;

        /// (1 - e^{-κ t}) / κ, t at κ = 0.
        Real decayed_length(Real kappa, Time t)
        {
            return kappa * t < 1e-12 ? t : -std::expm1(-kappa * t) / kappa;
        }

        Real expected_spread(const CollateralAsset &asset, Real forward, Time t)
        {
            const Real B = decayed_length(asset.mean_reversion, t);
            return forward + 0.5 * asset.volatility * asset.volatility * B * B;
        }

        /// L with L L^T = the matrix, a zero column where a pivot vanishes (a
        /// spread that is known, or that the ones before determine).
        /// @return false when it is not positive semi-definite.
        bool factor(std::vector<Real> &a, std::size_t K)
        {
            for (std::size_t j = 0; j < K; ++j)
            {
                const Real scale = a[j * K + j];
                Real pivot = scale;
                for (std::size_t m = 0; m < j; ++m)
                    pivot -= a[j * K + m] * a[j * K + m];
                // Rounding, divided by the root of the smallest pivot kept,
                // stays far below what is refused.
                if (pivot < -1e-6 * scale)
                    return false;
                const bool known = pivot <= 1e-8 * scale;
                const Real root = known ? 0.0 : std::sqrt(pivot);
                for (std::size_t i = j + 1; i < K; ++i)
                {
                    Real rest = a[i * K + j];
                    for (std::size_t m = 0; m < j; ++m)
                        rest -= a[i * K + m] * a[j * K + m];
                    if (known && std::abs(rest) > 1e-3 * std::sqrt(scale * a[i * K + i]))
                        return false;
                    a[i * K + j] = known ? 0.0 : rest / root;
                }
                a[j * K + j] = root;
                for (std::size_t i = j + 1; i < K; ++i)
                    a[j * K + i] = 0.0;
            }
            return true;
        }

        /// The exact transition of x over one step.
        struct Step
        {
            std::vector<Real> decay, factor;
        };

        Step transition(const CollateralChoice &choice, Time length)
        {
            const std::size_t K = choice.assets.size();
            Step out{std::vector<Real>(K), std::vector<Real>(K * K)};
            for (std::size_t i = 0; i < K; ++i)
            {
                const CollateralAsset &a = choice.assets[i];
                out.decay[i] = std::exp(-a.mean_reversion * length);
                for (std::size_t j = 0; j < K; ++j)
                {
                    const CollateralAsset &b = choice.assets[j];
                    const Real rho = choice.correlation.empty() ? (i == j ? 1.0 : 0.0) : choice.correlation[i * K + j];
                    out.factor[i * K + j] = rho * a.volatility * b.volatility *
                                            decayed_length(a.mean_reversion + b.mean_reversion, length);
                }
            }
            if (!factor(out.factor, K))
                throw InvalidInput("collateral choice: the correlation matrix is not positive semi-definite");
            return out;
        }

        void advance(const Step &step, const std::vector<Real> &z, std::vector<Real> &x)
        {
            const std::size_t K = x.size();
            for (std::size_t i = 0; i < K; ++i)
            {
                x[i] *= step.decay[i];
                for (std::size_t j = 0; j <= i; ++j)
                    x[i] += step.factor[i * K + j] * z[j];
            }
        }

        std::vector<std::size_t> all_or(const std::vector<std::size_t> &list, std::size_t K)
        {
            if (!list.empty())
                return list;
            std::vector<std::size_t> out(K);
            std::iota(out.begin(), out.end(), std::size_t{0});
            return out;
        }

        void validate_list(const std::vector<std::size_t> &list, std::size_t K)
        {
            std::vector<bool> seen(K, false);
            for (const std::size_t k : list)
            {
                if (k >= K)
                    throw InvalidInput("collateral choice: index of an eligible collateral out of range");
                if (seen[k])
                    throw InvalidInput("collateral choice: a collateral is listed twice");
                seen[k] = true;
            }
        }

        /// The largest over `list` of mean[k] + x[k].
        Real best(const std::vector<std::size_t> &list, const Real *mean, const std::vector<Real> &x)
        {
            Real out = mean[list[0]] + x[list[0]];
            for (std::size_t j = 1; j < list.size(); ++j)
                out = std::max(out, mean[list[j]] + x[list[j]]);
            return out;
        }

        struct Moments
        {
            Real sum = 0.0, sum2 = 0.0;
            void add(Real x)
            {
                sum += x;
                sum2 += x * x;
            }
            Estimate estimate(std::size_t n) const
            {
                const Real count = static_cast<Real>(n);
                Estimate out;
                out.value = sum / count;
                if (n > 1)
                    out.error = std::sqrt(std::max(sum2 / count - out.value * out.value, 0.0) / (count - 1.0));
                return out;
            }
        };
    } // namespace

    Real CollateralAsset::forward_spread(Time t) const
    {
        const auto i = static_cast<std::size_t>(std::lower_bound(until.begin(), until.end(), t) - until.begin());
        return forward_spreads[std::min(i, forward_spreads.size() - 1)];
    }

    CollateralAsset collateral_from_curves(const DiscountCurve &collateral, const DiscountCurve &reference,
                                           const std::vector<Time> &dates, Real mean_reversion, Real volatility)
    {
        if (dates.empty())
            throw InvalidInput("collateral choice: the forward spreads need a date");
        CollateralAsset out;
        out.until = dates;
        out.forward_spreads.clear();
        out.mean_reversion = mean_reversion;
        out.volatility = volatility;
        Time before = 0.0;
        Real log_before = 0.0;
        for (const Time t : dates)
        {
            if (!(t > before) || !std::isfinite(t))
                throw InvalidInput("collateral choice: the dates must increase from above zero");
            const Real log_ratio = std::log(collateral.discount(t) / reference.discount(t));
            out.forward_spreads.push_back((log_before - log_ratio) / (t - before));
            before = t;
            log_before = log_ratio;
        }
        return out;
    }

    void CollateralChoice::validate() const
    {
        const std::size_t K = assets.size();
        if (K == 0)
            throw InvalidInput("collateral choice: needs an eligible collateral");
        for (const CollateralAsset &a : assets)
        {
            const std::size_t n = a.until.size(), m = a.forward_spreads.size();
            if (m == 0 || (m != n && m != n + 1))
                throw InvalidInput("collateral choice: needs one forward spread per date, and at most one after");
            for (std::size_t i = 0; i < n; ++i)
                if (!(a.until[i] > (i == 0 ? 0.0 : a.until[i - 1])) || !std::isfinite(a.until[i]))
                    throw InvalidInput("collateral choice: the dates must increase from above zero");
            for (const Real f : a.forward_spreads)
                if (!(std::abs(f) <= 1.0))
                    throw InvalidInput("collateral choice: a forward spread is a decimal within 100 % a year");
            if (!(a.mean_reversion >= 0.0) || !std::isfinite(a.mean_reversion) || !(a.volatility >= 0.0) ||
                !(a.volatility <= 1.0))
                throw InvalidInput("collateral choice: the mean reversion must be finite and >= 0, the volatility "
                                   "within [0, 1]");
        }
        validate_list(from_counterparty, K);
        validate_list(from_bank, K);
        if (correlation.empty())
            return;
        if (correlation.size() != K * K)
            throw InvalidInput("collateral choice: the correlation matrix must be of the number of collaterals");
        for (std::size_t i = 0; i < K; ++i)
            for (std::size_t j = 0; j <= i; ++j)
            {
                const Real rho = correlation[i * K + j];
                if (!(std::abs(rho) <= 1.0) || std::abs(rho - correlation[j * K + i]) > 1e-12 ||
                    (i == j && std::abs(rho - 1.0) > 1e-12))
                    throw InvalidInput("collateral choice: not a correlation matrix");
            }
        std::vector<Real> copy = correlation;
        if (!factor(copy, K))
            throw InvalidInput("collateral choice: the correlation matrix is not positive semi-definite");
    }

    CollateralChoiceCurve collateral_choice_curve(const CollateralChoice &choice, const std::vector<Time> &times,
                                                  const std::vector<std::size_t> &eligible, std::size_t paths)
    {
        choice.validate();
        const std::size_t K = choice.assets.size(), n = times.size();
        validate_list(eligible, K);
        const std::vector<std::size_t> list = all_or(eligible, K);
        if (n == 0 || paths < 2)
            throw InvalidInput("collateral choice: the curve needs a date and two pairs of paths");
        for (std::size_t i = 0; i < n; ++i)
            if (!(times[i] > (i == 0 ? 0.0 : times[i - 1])) || !std::isfinite(times[i]))
                throw InvalidInput("collateral choice: the dates must increase from above zero");

        // The dates asked for, those where a forward spread jumps, and steps
        // of a week at most between them. Inside a step the forwards are
        // constant: both ends read the same.
        std::vector<Time> knots = times;
        for (const CollateralAsset &a : choice.assets)
            for (const Time t : a.until)
                if (t < times.back())
                    knots.push_back(t);
        std::sort(knots.begin(), knots.end());
        knots.erase(std::unique(knots.begin(), knots.end()), knots.end());

        struct Period
        {
            Time length;
            Step step;
            std::vector<Real> start, end; // the mean of each spread
            std::size_t reports;          // index in `times`, or n
        };
        std::vector<Period> periods;
        std::vector<Real> intrinsic(n);
        Time from = 0.0;
        Real known = 0.0;
        std::size_t next = 0;
        for (const Time to : knots)
        {
            const auto steps = static_cast<std::size_t>(std::ceil((to - from) / kLongestStep));
            const Time length = (to - from) / static_cast<Real>(steps);
            const Step step = transition(choice, length);
            std::vector<Real> forward(K);
            for (std::size_t k = 0; k < K; ++k)
                forward[k] = choice.assets[k].forward_spread(to);
            for (std::size_t s = 0; s < steps; ++s)
            {
                Period p{length, step, std::vector<Real>(K), std::vector<Real>(K), n};
                for (std::size_t k = 0; k < K; ++k)
                {
                    const Time start = from + static_cast<Real>(s) * length;
                    p.start[k] = expected_spread(choice.assets[k], forward[k], start);
                    p.end[k] = expected_spread(choice.assets[k], forward[k], start + length);
                }
                periods.push_back(std::move(p));
            }
            known += (to - from) * best(list, forward.data(), std::vector<Real>(K, 0.0));
            if (to == times[next])
            {
                periods.back().reports = next;
                intrinsic[next++] = std::exp(-known);
            }
            from = to;
        }

        std::vector<Moments> spread(n), discount(n);
        InverseNormalSource normal(Pcg32(choice.seed, 1));
        std::vector<std::vector<Real>> z(periods.size(), std::vector<Real>(K));
        std::vector<Real> pair_spread(n), pair_discount(n), x(K), minus(K);
        for (std::size_t p = 0; p < paths; ++p)
        {
            for (std::vector<Real> &row : z)
                for (Real &value : row)
                    value = normal.next();
            std::fill(pair_spread.begin(), pair_spread.end(), 0.0);
            std::fill(pair_discount.begin(), pair_discount.end(), 0.0);
            for (const bool mirrored : {false, true})
            {
                std::fill(x.begin(), x.end(), 0.0);
                Real integral = 0.0;
                for (std::size_t i = 0; i < periods.size(); ++i)
                {
                    const Period &period = periods[i];
                    const Real start = best(list, period.start.data(), x);
                    for (std::size_t k = 0; k < K; ++k)
                        minus[k] = mirrored ? -z[i][k] : z[i][k];
                    advance(period.step, minus, x);
                    const Real end = best(list, period.end.data(), x);
                    integral += 0.5 * period.length * (start + end);
                    if (period.reports < n)
                    {
                        pair_spread[period.reports] += 0.5 * end;
                        pair_discount[period.reports] += 0.5 * std::exp(-integral);
                    }
                }
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                spread[i].add(pair_spread[i]);
                discount[i].add(pair_discount[i]);
            }
        }
        CollateralChoiceCurve out;
        out.times = times;
        out.intrinsic_discount = std::move(intrinsic);
        for (std::size_t i = 0; i < n; ++i)
        {
            out.expected_spread.push_back(spread[i].estimate(paths));
            out.discount.push_back(discount[i].estimate(paths));
        }
        return out;
    }

    CollateralChoiceCost cheapest_to_deliver_colva(const ExposurePaths &paths, const Csa &csa,
                                                   const std::vector<std::size_t> &trades,
                                                   const CreditCurve &counterparty, const CreditCurve &own,
                                                   const CollateralChoice &choice)
    {
        choice.validate();
        if (paths.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("collateral choice: the ColVA is a price and needs a risk-neutral simulation");
        const std::vector<Real> collateral = discounted_collateral_paths(paths, csa, trades);
        std::vector<Time> times;
        for (const std::size_t i : collateral_reporting_dates(paths, csa.margin_period_of_risk))
            times.push_back(paths.times[i]);
        const std::size_t K = choice.assets.size(), n = times.size(), N = paths.paths;
        const std::vector<std::size_t> held = all_or(choice.from_counterparty, K);
        const std::vector<std::size_t> posted = all_or(choice.from_bank, K);
        // The dates of the cube, and between them those where a forward jumps:
        // both ends of a period read the forwards of that period.
        struct Period
        {
            Time length;
            Step step;
            std::vector<Real> forward, start, end;
            std::size_t date; // the date of the cube it ends at, or comes before
            Real position;    // of its end, from the date before (0) to `date` (1)
        };
        std::vector<Period> periods;
        std::vector<Real> survival(n); // of both parties
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time before = i == 0 ? 0.0 : times[i - 1];
            survival[i] = counterparty.survival(times[i]) * own.survival(times[i]);
            std::vector<Time> ends{times[i]};
            for (const CollateralAsset &a : choice.assets)
                for (const Time t : a.until)
                    if (t > before && t < times[i])
                        ends.push_back(t);
            std::sort(ends.begin(), ends.end());
            ends.erase(std::unique(ends.begin(), ends.end()), ends.end());
            Time from = before;
            for (const Time to : ends)
            {
                Period p{to - from, transition(choice, to - from), std::vector<Real>(K), std::vector<Real>(K),
                         std::vector<Real>(K), i, to == times[i] ? 1.0 : (to - before) / (times[i] - before)};
                for (std::size_t k = 0; k < K; ++k)
                {
                    p.forward[k] = choice.assets[k].forward_spread(to);
                    p.start[k] = expected_spread(choice.assets[k], p.forward[k], from);
                    p.end[k] = expected_spread(choice.assets[k], p.forward[k], to);
                }
                periods.push_back(std::move(p));
                from = to;
            }
        }

        // What the spreads cost a path, period after period, each discounted
        // at the spreads paid before it.
        struct Charge
        {
            Real cost = 0.0, discount = 1.0;
            void add(Time length, Real c_start, Real c_end, Real s_start, Real s_end)
            {
                const Real paid = 0.5 * length * (s_start + s_end);
                // (1 - e^{-paid}) / paid: a constant collateral costs
                // 1 - e^{-∫ s} of itself, to rounding.
                const Real within = std::abs(paid) < 1e-12 ? 1.0 : -std::expm1(-paid) / paid;
                cost -= 0.5 * length * (c_start * s_start + c_end * s_end) * discount * within;
                discount *= std::exp(-paid);
            }
        };

        Moments colva, intrinsic, time_value;
        InverseNormalSource normal(Pcg32(choice.seed, 2));
        std::vector<Real> x(K), z(K);
        const std::vector<Real> nothing(K, 0.0);
        // What the collateral c of a date earns whoever posted it; without
        // any, the trades are discounted at their own rate.
        const auto rate = [&held, &posted](Real c, const std::vector<Real> &mean, const std::vector<Real> &moves)
        { return c == 0.0 ? 0.0 : best(c > 0.0 ? held : posted, mean.data(), moves); };
        for (std::size_t p = 0; p < N; ++p)
        {
            std::fill(x.begin(), x.end(), 0.0);
            Charge cost, known;
            Real c_end = 0.0;
            for (std::size_t j = 0; j < periods.size(); ++j)
            {
                const Period &period = periods[j];
                const std::size_t i = period.date;
                const Real at_date = survival[i] * collateral[p * n + i];
                // The first period counts for its end alone (risk/xva.hpp);
                // between two dates the collateral is on the line that joins
                // them, as the trapezoid has it.
                const Real at_before = i == 0 ? at_date : survival[i - 1] * collateral[p * n + i - 1];
                const Real c_start = j == 0 ? at_date : c_end;
                c_end = period.position == 1.0 ? at_date : at_before + period.position * (at_date - at_before);
                const Real s_start = rate(c_start, period.start, x);
                for (Real &value : z)
                    value = normal.next();
                advance(period.step, z, x);
                cost.add(period.length, c_start, c_end, s_start, rate(c_end, period.end, x));
                known.add(period.length, c_start, c_end, rate(c_start, period.forward, nothing),
                          rate(c_end, period.forward, nothing));
            }
            colva.add(cost.cost);
            intrinsic.add(known.cost);
            time_value.add(cost.cost - known.cost);
        }
        return {colva.estimate(N), intrinsic.estimate(N), time_value.estimate(N)};
    }
} // namespace quantModeling
