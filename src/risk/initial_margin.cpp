#include "quantModeling/risk/initial_margin.hpp"

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// Standard error of the mean of N values, from their sum and the
        /// sum of their squares; 0 below two values.
        Real mean_error(Real sum, Real sum2, std::size_t N)
        {
            if (N < 2)
                return 0.0;
            const Real count = static_cast<Real>(N), mean = sum / count;
            return std::sqrt(std::max(sum2 / count - mean * mean, 0.0) / (count - 1.0));
        }

        std::vector<std::size_t> netted(const ExposurePaths &paths, std::vector<std::size_t> trades)
        {
            if (paths.dates() == 0 || paths.paths == 0 || paths.trades() == 0)
                throw InvalidInput("initial margin: the simulation is empty");
            if (trades.empty())
            {
                trades.resize(paths.trades());
                std::iota(trades.begin(), trades.end(), std::size_t{0});
            }
            for (const std::size_t k : trades)
                if (k >= paths.trades())
                    throw InvalidInput("initial margin: trade index out of range");
            return trades;
        }

        Real value_today(const ExposurePaths &paths, const std::vector<std::size_t> &trades)
        {
            Real v = 0.0;
            for (const std::size_t k : trades)
                v += paths.trade_values_today[k];
            return v;
        }

        /// Value of the netting set at (path, date).
        Real value_at(const ExposurePaths &paths, const std::vector<std::size_t> &trades,
                      std::size_t p, std::size_t i)
        {
            Real v = 0.0;
            for (const std::size_t k : trades)
                v += paths.trade_values[k][p * paths.dates() + i];
            return v;
        }

        /**
         * The move of the netting set over the margin period ending at date
         * `pair.date`: V(t) - V(t - MPoR), plus the flows paid in between
         * when the cube kept them — a coupon the netting set received is not
         * a loss of value.
         */
        Real move(const ExposurePaths &paths, const std::vector<std::size_t> &trades,
                  const MarginPeriod &pair, Real today, std::size_t p)
        {
            const std::size_t n = paths.dates();
            Real m = value_at(paths, trades, p, pair.date) -
                     (pair.lagged == MarginPeriod::kToday ? today
                                                          : value_at(paths, trades, p, pair.lagged));
            if (paths.trade_cashflows.size() == paths.trades())
            {
                const std::size_t first = pair.lagged == MarginPeriod::kToday ? 0 : pair.lagged + 1;
                for (const std::size_t k : trades)
                    for (std::size_t j = first; j <= pair.date; ++j)
                        m += paths.trade_cashflows[k][p * n + j];
            }
            return m;
        }

        std::vector<MarginPeriod> periods(const ExposurePaths &paths, Time mpor)
        {
            if (!(mpor > 0.0) || !std::isfinite(mpor))
                throw InvalidInput("initial margin: the margin period of risk must be > 0");
            const std::vector<MarginPeriod> pairs = margin_periods(paths.times, mpor);
            if (pairs.empty() || pairs.back().date != paths.dates() - 1)
                throw InvalidInput(
                    "initial margin: the last date of the simulation has no lagged date t - MPoR "
                    "on the grid; simulate with grid.margin_period_of_risk set to it");
            return pairs;
        }
    } // namespace

    DynamicInitialMargin DynamicInitialMargin::fit(const ExposurePaths &paths, Time mpor,
                                                   const std::vector<std::size_t> &trades,
                                                   const DimSettings &settings, ThreadPool *pool)
    {
        if (!(settings.confidence > 0.5 && settings.confidence < 1.0))
            throw InvalidInput("initial margin: the confidence level must be in (0.5, 1)");
        if (settings.im_today && !(*settings.im_today >= 0.0))
            throw InvalidInput("initial margin: today's margin must be >= 0");

        DynamicInitialMargin model;
        model.trades_ = netted(paths, trades);
        model.grid_ = paths.times;
        model.mpor_ = mpor;
        model.quantile_ = inverse_normal_cdf(settings.confidence);
        const std::vector<MarginPeriod> pairs = periods(paths, mpor);
        const std::size_t N = paths.paths;
        const Real today = value_today(paths, model.trades_);

        const MarginPeriod *longest_from_today = nullptr;
        model.dates_.reserve(pairs.size());
        for (const MarginPeriod &pair : pairs)
        {
            model.dates_.push_back(Date{pair.date, pair.lagged, {}, {}, 0.0});
            // Periods that start today: one state, nothing to regress. The
            // longest of them is the closest to a full MPoR.
            if (pair.lagged == MarginPeriod::kToday)
                longest_from_today = &pair;
        }
        // The dates are independent: each task fits its own, with its own
        // scratch -- the worker count changes the time, not the bits.
        run_in_chunks(pool, pairs.size(), 1,
                      [&](std::size_t begin, std::size_t end)
                      {
                          std::vector<Real> rows(N), moves(N), targets(N);
                          for (std::size_t d = begin; d < end; ++d)
                          {
                              const MarginPeriod &pair = pairs[d];
                              if (pair.lagged == MarginPeriod::kToday)
                                  continue;
                              Date &date = model.dates_[d];
                              for (std::size_t p = 0; p < N; ++p)
                              {
                                  moves[p] = move(paths, model.trades_, pair, today, p);
                                  rows[p] = value_at(paths, model.trades_, p, pair.lagged);
                              }
                              // The drift first, then the variance around it: once a
                              // swap's last coupon is fixed the move is all drift, and a
                              // variance of the raw move would size the margin on it.
                              date.mean = BucketedRegression::fit(rows, 1, moves, settings.regression);
                              for (std::size_t p = 0; p < N; ++p)
                              {
                                  const Real r = moves[p] - date.mean(&rows[p]);
                                  targets[p] = r * r;
                              }
                              date.variance = BucketedRegression::fit(rows, 1, targets, settings.regression);
                              // Where the quadratic dips to zero or below (it does at the
                              // edges, and on 13 % of the paths at a swap's last quarter),
                              // the date's average residual variance stands in for it.
                              Real mean_square = 0.0;
                              for (std::size_t p = 0; p < N; ++p)
                                  mean_square += targets[p] / static_cast<Real>(N);
                              date.average_variance = mean_square;
                          }
                      });

        // Today's margin: the standard deviation of the move over the longest
        // period that starts today, scaled to a full MPoR by the square root
        // of time.
        if (longest_from_today != nullptr)
        {
            Real squares = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real m = move(paths, model.trades_, *longest_from_today, today, p);
                squares += m * m;
            }
            const Time length = paths.times[longest_from_today->date];
            model.today_ =
                model.quantile_ * std::sqrt(squares / static_cast<Real>(N) * mpor / length);
        }
        if (settings.im_today)
        {
            if (!(model.today_ > 0.0))
                throw InvalidInput("initial margin: the model's margin today is zero, it cannot be "
                                   "scaled to the given amount");
            model.scaling_ = *settings.im_today / model.today_;
        }
        return model;
    }

    DynamicInitialMargin DynamicInitialMargin::scaled(Real scaling) const
    {
        if (!(scaling >= 0.0) || !std::isfinite(scaling))
            throw InvalidInput("initial margin: the scaling must be finite and >= 0");
        DynamicInitialMargin copy = *this;
        copy.scaling_ = scaling;
        return copy;
    }

    InitialMargin DynamicInitialMargin::margin(const ExposurePaths &paths) const
    {
        if (paths.times != grid_)
            throw InvalidInput("initial margin: these paths are not on the grid the model was "
                               "fitted on");
        for (const std::size_t k : trades_)
            if (k >= paths.trades())
                throw InvalidInput("initial margin: trade index out of range");
        const std::size_t n = paths.dates(), N = paths.paths, m = dates_.size();

        InitialMargin out;
        out.paths = N;
        out.today = today();
        out.scaling = scaling_;
        out.margin.resize(N * m);
        out.expected.assign(m, 0.0);
        out.discounted_expected.assign(m, 0.0);
        out.expected_error.assign(m, 0.0);
        for (std::size_t r = 0; r < m; ++r)
        {
            const Date &date = dates_[r];
            out.times.push_back(paths.times[date.index]);
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real im = out.today;
                if (date.lagged != MarginPeriod::kToday)
                {
                    const Real v = value_at(paths, trades_, p, date.lagged);
                    // |drift| + z sd; where the fitted variance is not
                    // positive, the date's average.
                    const Real fitted = date.variance(&v);
                    im = scaling_ * (std::abs(date.mean(&v)) +
                                     quantile_ * std::sqrt(fitted > 0.0 ? fitted : date.average_variance));
                }
                out.margin[p * m + r] = im;
                const Real discounted = paths.discount_weight[p * n + date.index] * im;
                sum += discounted;
                sum2 += discounted * discounted;
            }
            out.discounted_expected[r] = sum / static_cast<Real>(N);
            out.expected[r] = out.discounted_expected[r] / paths.discount[date.index];
            out.expected_error[r] = mean_error(sum, sum2, N) / paths.discount[date.index];
        }
        return out;
    }

    InitialMarginTable DynamicInitialMargin::table() const
    {
        InitialMarginTable t;
        t.today = today();
        t.scaling = scaling_;
        t.quantile = quantile_;
        const auto add = [&t](const BucketedRegression &regression, std::vector<int> &first,
                              std::vector<int> &count)
        {
            first.push_back(static_cast<int>(t.edge.size()));
            count.push_back(static_cast<int>(regression.buckets()));
            for (std::size_t b = 0; b < regression.buckets(); ++b)
            {
                const scripting::ExerciseRegression &c = regression.bucket(b).coefficients();
                if (!c.beta.empty() && c.mean.size() != 1)
                    throw InvalidInput("initial margin: the device evaluates a regression on the value alone");
                if (c.degree > 6)
                    throw InvalidInput("initial margin: the device evaluates degrees up to 6");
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
        };
        for (const Date &date : dates_)
        {
            t.date.push_back(static_cast<int>(date.index));
            t.lagged.push_back(date.lagged == MarginPeriod::kToday ? -1 : static_cast<int>(date.lagged));
            add(date.mean, t.mean_first, t.mean_buckets);
            add(date.variance, t.variance_first, t.variance_buckets);
            t.average_variance.push_back(date.average_variance);
        }
        return t;
    }

    InitialMargin simm_initial_margin(const ExposurePaths &paths, Time mpor)
    {
        const std::size_t n = paths.dates(), N = paths.paths;
        if (paths.simm.size() != N * n || N == 0)
            throw InvalidInput("initial margin: this simulation did not compute SIMM; simulate "
                               "with settings.simm = true");
        const std::vector<MarginPeriod> pairs = periods(paths, mpor);
        const std::size_t m = pairs.size();
        InitialMargin out;
        out.paths = N;
        out.today = paths.simm_today.total();
        out.margin.resize(N * m);
        out.expected.assign(m, 0.0);
        out.discounted_expected.assign(m, 0.0);
        out.expected_error.assign(m, 0.0);
        for (std::size_t r = 0; r < m; ++r)
        {
            const MarginPeriod &pair = pairs[r];
            out.times.push_back(paths.times[pair.date]);
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real im = pair.lagged == MarginPeriod::kToday
                                    ? out.today
                                    : paths.simm[p * n + pair.lagged];
                out.margin[p * m + r] = im;
                const Real discounted = paths.discount_weight[p * n + pair.date] * im;
                sum += discounted;
                sum2 += discounted * discounted;
            }
            out.discounted_expected[r] = sum / static_cast<Real>(N);
            out.expected[r] = out.discounted_expected[r] / paths.discount[pair.date];
            out.expected_error[r] = mean_error(sum, sum2, N) / paths.discount[pair.date];
        }
        return out;
    }

    MarginBacktest backtest_initial_margin(const ExposurePaths &paths, const InitialMargin &margin,
                                           Time mpor, const std::vector<std::size_t> &trades)
    {
        const std::vector<std::size_t> set = netted(paths, trades);
        const std::vector<MarginPeriod> pairs = periods(paths, mpor);
        const std::size_t N = paths.paths, m = pairs.size();
        if (margin.paths != N || margin.times.size() != m || margin.margin.size() != N * m)
            throw InvalidInput("initial margin backtest: the margin is not that of these paths");
        const Real today = value_today(paths, set);

        MarginBacktest out;
        for (std::size_t r = 0; r < m; ++r)
        {
            std::size_t up = 0, down = 0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real mv = move(paths, set, pairs[r], today, p);
                up += mv > margin.margin[p * m + r];
                down += -mv > margin.margin[p * m + r];
            }
            out.times.push_back(paths.times[pairs[r].date]);
            out.uncovered_bank.push_back(static_cast<Real>(up) / static_cast<Real>(N));
            out.uncovered_counterparty.push_back(static_cast<Real>(down) / static_cast<Real>(N));
            out.full_period.push_back(pairs[r].lagged != MarginPeriod::kToday ||
                                      paths.times[pairs[r].date] > mpor - 1e-10);
        }
        return out;
    }

} // namespace quantModeling
