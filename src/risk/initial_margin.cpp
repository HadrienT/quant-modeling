#include "quantModeling/risk/initial_margin.hpp"

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/initial_margin_fit.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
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

        /// Most basis functions of one bucket: a polynomial of degree 6 in
        /// the value (bucketed_regression.cpp's limit).
        constexpr std::size_t kMaxTerms = 7;

        /// The bucket a value falls in, as BucketedRegression evaluates it.
        std::size_t bucket_of(const BucketedRegression &regression, Real v)
        {
            return static_cast<std::size_t>(
                std::upper_bound(regression.edges().begin(), regression.edges().end(), v) -
                regression.edges().begin());
        }

        /// The basis the bucket's polynomial is a combination of, at v: the
        /// powers of the standardised value its coefficients multiply.
        std::size_t basis_at(const PolynomialRegression &polynomial, Real v, std::array<Real, kMaxTerms> &phi)
        {
            const scripting::ExerciseRegression &c = polynomial.coefficients();
            if (c.beta.empty())
                return 0;
            if (c.mean.size() != 1 || c.beta.size() > kMaxTerms)
                throw InvalidInput("initial margin: a regression on the value alone was expected");
            const Real z = (v - c.mean[0]) / c.scale[0];
            for (std::size_t k = 0; k < c.beta.size(); ++k)
            {
                Real x = 1.0;
                for (int d = 0; d < c.terms[k][0]; ++d)
                    x *= z;
                phi[k] = x;
            }
            return c.beta.size();
        }

        /// Per-bucket sums of the delta method at one date (see fit()).
        struct BucketSums
        {
            std::size_t K = 0;
            Eigen::MatrixXd S, E;
            Eigen::VectorXd g_mean, g_variance;
            /// The coefficients of φ e and φ (e² - σ²) in a path's influence.
            Eigen::VectorXd k_mean, k_variance;
        };
    } // namespace

    DynamicInitialMargin DynamicInitialMargin::fit(const ExposurePaths &paths, Time mpor,
                                                   const std::vector<std::size_t> &trades,
                                                   const DimSettings &settings, ThreadPool *pool,
                                                   const std::vector<Real> *weight)
    {
        return fit_paths(paths, mpor, trades, settings, pool, nullptr, weight);
    }

    InitialMargin DynamicInitialMargin::fitted_margin(const ExposurePaths &paths, Time mpor,
                                                      const std::vector<std::size_t> &trades,
                                                      const DimSettings &settings, Real scaling)
    {
        InitialMargin out;
        const DynamicInitialMargin model =
            fit_paths(paths, mpor, trades, settings, nullptr, &out.margin).scaled(scaling);
        const std::size_t n = paths.dates(), N = paths.paths, m = model.dates_.size();
        out.paths = N;
        out.today = model.today();
        out.scaling = scaling;
        out.expected.assign(m, 0.0);
        out.discounted_expected.assign(m, 0.0);
        for (std::size_t r = 0; r < m; ++r)
        {
            const Date &date = model.dates_[r];
            out.times.push_back(paths.times[date.index]);
            Real sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real &im = out.margin[p * m + r];
                im = date.lagged != MarginPeriod::kToday ? scaling * im : out.today;
                sum += paths.discount_weight[p * n + date.index] * im;
            }
            out.discounted_expected[r] = sum / static_cast<Real>(N);
            out.expected[r] = out.discounted_expected[r] / paths.discount[date.index];
        }
        return out;
    }

    DynamicInitialMargin DynamicInitialMargin::fit_paths(const ExposurePaths &paths, Time mpor,
                                                         const std::vector<std::size_t> &trades,
                                                         const DimSettings &settings, ThreadPool *pool,
                                                         std::vector<Real> *raw, const std::vector<Real> *weight)
    {
        if (weight != nullptr && weight->size() != paths.discount_weight.size())
            throw InvalidInput("initial margin: one weight per path and date is needed");
        const std::vector<Real> &weights = weight != nullptr ? *weight : paths.discount_weight;
        if (!(settings.confidence > 0.5 && settings.confidence < 1.0))
            throw InvalidInput("initial margin: the confidence level must be in (0.5, 1)");
        if (settings.im_today && !(*settings.im_today >= 0.0))
            throw InvalidInput("initial margin: today's margin must be >= 0");
        if (settings.im_today_posted &&
            !(*settings.im_today_posted >= 0.0 && settings.im_today && *settings.im_today > 0.0))
            throw InvalidInput("initial margin: today's posted margin must be >= 0 and needs a positive "
                               "margin received today");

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
        const std::size_t m = pairs.size(), n = paths.dates();
        auto influence = std::make_shared<Influence>();
        influence->paths = N;
        if (raw == nullptr)
        {
            influence->unit.assign(N * m, 0.0);
            influence->today.assign(N, 0.0);
            influence->expected.assign(m, 0.0);
        }
        else
            raw->assign(N * m, 0.0);
        // The dates are independent: each task fits its own, with its own
        // scratch -- the worker count changes the time, not the bits.
        run_in_chunks(
            pool, pairs.size(), 1,
            [&](std::size_t begin, std::size_t end)
            {
                std::vector<Real> rows(N), moves(N), targets(N), drift(N), variance(N);
                std::vector<std::array<Real, kMaxTerms>> phis(raw == nullptr ? N : 0);
                std::vector<std::size_t> bucket(raw == nullptr ? N : 0);
                std::vector<BucketSums> sums;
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
                    // Both are on the same values: one factorisation (#154 B4).
                    // Values worth nothing are not ranked (#899).
                    const BucketedRegressionDesign design(rows, 1, N, settings.regression, true);
                    date.mean = design.fit(moves);
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        drift[p] = date.mean(&rows[p]);
                        const Real r = moves[p] - drift[p];
                        targets[p] = r * r;
                    }
                    // Where the quadratic dips to zero or below (it does at the
                    // edges, and on 13 % of the paths at a swap's last quarter),
                    // the date's average residual variance stands in for it.
                    Real mean_square = 0.0;
                    for (std::size_t p = 0; p < N; ++p)
                        mean_square += targets[p] / static_cast<Real>(N);
                    date.average_variance = mean_square;
                    // A bucket whose moves are all drift (an option about to
                    // expire worthless) has no variance: neither the average
                    // nor the sign its rounding digits give it (#899).
                    const Real nothing = design.floor() * design.floor();
                    date.variance = design.fit(targets, nothing < mean_square ? nothing : 0.0);
                    if (raw != nullptr)
                    {
                        // margin()'s amount, from the drift already evaluated.
                        for (std::size_t p = 0; p < N; ++p)
                        {
                            const Real fitted_variance = date.variance(&rows[p]);
                            (*raw)[p * m + d] =
                                std::abs(drift[p]) +
                                model.quantile_ * std::sqrt(fitted_variance > 0.0 ? fitted_variance
                                                                                  : date.average_variance);
                        }
                        continue;
                    }

                    // The regression's noise, path by path (#154 P1). The
                    // estimate E[D IM] = (1/N) Σ D_p IM(v_p; β, γ, a) depends
                    // on the fitted coefficients β (the drift's), γ (the
                    // variance's) and the average a; linearised around them
                    // (the delta method, Glasserman 2003 §4.1.4 eq. 4.26), the
                    // least-squares normal equations Σ φ e = 0 and Σ φ (e² -
                    // φ'γ) = 0 give each path's share of their noise:
                    //
                    //   influence_p = g_β' S⁻¹ φ_p e_p
                    //               + g_γ' S⁻¹ [φ_p (e_p² - σ²_p) - 2 E S⁻¹ φ_p e_p]
                    //               + g_a (e_p² - a)
                    //
                    // with S = Σ φφ', E = Σ e φφ' (how γ's equation moves with
                    // β), g_β = Σ D sign(μ) φ, g_γ = Σ_{σ² > 0} D z φ / (2σ),
                    // g_a = (1/N) Σ_{σ² <= 0} D z / (2 √a), bucket by bucket.
                    // Its dispersion is the sandwich S⁻¹ (Σ e² φφ') S⁻¹ of
                    // White (1980; Tsay 2010 eq. 2.49) carried to E[D IM].
                    const BucketedRegression &mean = date.mean;
                    sums.assign(mean.buckets(), BucketSums{});
                    for (std::size_t b = 0; b < mean.buckets(); ++b)
                    {
                        BucketSums &s = sums[b];
                        s.K = mean.bucket(b).coefficients().beta.size();
                        const auto K = static_cast<Eigen::Index>(s.K);
                        s.S = Eigen::MatrixXd::Zero(K, K);
                        s.E = Eigen::MatrixXd::Zero(K, K);
                        s.g_mean = Eigen::VectorXd::Zero(K);
                        s.g_variance = Eigen::VectorXd::Zero(K);
                    }
                    const bool fallback_positive = date.average_variance > 0.0;
                    Real g_average = 0.0, expected = 0.0;
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        const Real v = rows[p];
                        variance[p] = date.variance(&v);
                        const Real D = weights[p * n + pair.date];
                        const bool fitted = variance[p] > 0.0;
                        const Real sd = std::sqrt(fitted ? variance[p] : date.average_variance);
                        expected += D * (std::abs(drift[p]) + model.quantile_ * sd);
                        if (!fitted && fallback_positive)
                            g_average += D * model.quantile_ / (2.0 * sd);
                        if (sums.empty())
                            continue;
                        bucket[p] = bucket_of(mean, v);
                        BucketSums &s = sums[bucket[p]];
                        const std::array<Real, kMaxTerms> &phi = phis[p];
                        if (basis_at(mean.bucket(bucket[p]), v, phis[p]) == 0)
                            continue;
                        const Real e = moves[p] - drift[p];
                        const Real sign = drift[p] > 0.0 ? 1.0 : (drift[p] < 0.0 ? -1.0 : 0.0);
                        const Real on_variance = fitted ? D * model.quantile_ / (2.0 * sd) : 0.0;
                        for (std::size_t i = 0; i < s.K; ++i)
                        {
                            const auto I = static_cast<Eigen::Index>(i);
                            s.g_mean(I) += D * sign * phi[i];
                            s.g_variance(I) += on_variance * phi[i];
                            for (std::size_t j = i; j < s.K; ++j)
                            {
                                const auto J = static_cast<Eigen::Index>(j);
                                const Real pp = phi[i] * phi[j];
                                s.S(I, J) += pp;
                                s.E(I, J) += e * pp;
                            }
                        }
                    }
                    influence->expected[d] = expected / static_cast<Real>(N);
                    g_average /= static_cast<Real>(N);
                    for (BucketSums &s : sums)
                    {
                        if (s.K == 0)
                            continue;
                        s.S = s.S.selfadjointView<Eigen::Upper>();
                        s.E = s.E.selfadjointView<Eigen::Upper>();
                        s.k_mean.resize(s.S.rows());
                        s.k_variance.resize(s.S.rows());
                        margin_noise_coefficients(static_cast<int>(s.K), s.S.data(), s.E.data(), s.g_mean.data(),
                                                  s.g_variance.data(), s.k_mean.data(), s.k_variance.data());
                    }
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        const Real e = moves[p] - drift[p];
                        Real c = fallback_positive ? g_average * (e * e - date.average_variance) : 0.0;
                        if (!sums.empty())
                        {
                            const BucketSums &s = sums[bucket[p]];
                            for (std::size_t i = 0; i < s.K; ++i)
                            {
                                const auto I = static_cast<Eigen::Index>(i);
                                c += phis[p][i] * (s.k_mean(I) * e + s.k_variance(I) * (e * e - variance[p]));
                            }
                        }
                        influence->unit[p * m + d] = c;
                    }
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
                const Real m0 = move(paths, model.trades_, *longest_from_today, today, p);
                if (raw == nullptr)
                    influence->today[p] = m0 * m0;
                squares += m0 * m0;
            }
            const Time length = paths.times[longest_from_today->date];
            model.today_ =
                model.quantile_ * std::sqrt(squares / static_cast<Real>(N) * mpor / length);
            // log today_ = log z + ½ log(mean of m²) + const: each path's
            // influence is ½ (m_p² - mean) / mean.
            const Real average = squares / static_cast<Real>(N);
            for (std::size_t p = 0; p < N && raw == nullptr; ++p)
                influence->today[p] = average > 0.0 ? 0.5 * (influence->today[p] - average) / average : 0.0;
        }
        for (std::size_t d = 0; d < m && raw == nullptr; ++d)
            if (pairs[d].lagged == MarginPeriod::kToday)
            {
                Real discount = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                    discount += weights[p * n + pairs[d].date];
                influence->expected[d] = model.today_ * discount / static_cast<Real>(N);
            }
        if (settings.im_today)
        {
            if (!(model.today_ > 0.0))
                throw InvalidInput("initial margin: the model's margin today is zero, it cannot be "
                                   "scaled to the given amount");
            model.scaling_ = *settings.im_today / model.today_;
            model.posted_scaling_ = settings.im_today_posted ? *settings.im_today_posted / model.today_
                                                             : model.scaling_;
            model.anchored_ = true;
        }
        if (raw == nullptr)
            model.influence_ = std::move(influence);
        return model;
    }

    DynamicInitialMargin DynamicInitialMargin::scaled(Real scaling) const
    {
        if (!(scaling >= 0.0) || !std::isfinite(scaling))
            throw InvalidInput("initial margin: the scaling must be finite and >= 0");
        DynamicInitialMargin copy = *this;
        copy.scaling_ = scaling;
        copy.posted_scaling_ = scaling;
        // A factor given, not estimated: its noise is the caller's.
        copy.anchored_ = false;
        return copy;
    }

    DynamicInitialMargin DynamicInitialMargin::posted() const
    {
        DynamicInitialMargin copy = *this;
        copy.scaling_ = posted_scaling_;
        return copy;
    }

    Real DynamicInitialMargin::influence_at(std::size_t p, std::size_t r, Real expected) const
    {
        const Influence &f = *influence_;
        const std::size_t m = dates_.size();
        // Today's margin today_ is an estimate too. Anchored, the profile is
        // im_today / today_ times the raw model: the regression dates move
        // with -log today_, the dates still on today's margin (im_today)
        // not at all. Otherwise those dates are today_ itself.
        const bool from_today = dates_[r].lagged == MarginPeriod::kToday;
        const Real on_today = from_today ? (anchored_ ? 0.0 : 1.0) : (anchored_ ? -1.0 : 0.0);
        return scaling_ * (f.unit[p * m + r] + on_today * expected * f.today[p]);
    }

    Real DynamicInitialMargin::fit_variance(const std::vector<Real> &weights) const
    {
        if (weights.size() != dates_.size())
            throw InvalidInput("initial margin: one weight per reporting date is needed");
        if (!influence_ || influence_->paths < 2)
            return 0.0;
        const std::size_t N = influence_->paths, m = dates_.size();
        Real sum = 0.0, sum2 = 0.0;
        for (std::size_t p = 0; p < N; ++p)
        {
            Real x = 0.0;
            for (std::size_t r = 0; r < m; ++r)
                if (weights[r] != 0.0)
                    x += weights[r] * influence_at(p, r, influence_->expected[r]);
            sum += x;
            sum2 += x * x;
        }
        const Real e = mean_error(sum, sum2, N);
        return e * e;
    }

    std::vector<Real> DynamicInitialMargin::fit_variance_by_date() const
    {
        const std::size_t m = dates_.size();
        std::vector<Real> out(m, 0.0);
        if (!influence_ || influence_->paths < 2)
            return out;
        for (std::size_t r = 0; r < m; ++r)
        {
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < influence_->paths; ++p)
            {
                const Real c = influence_at(p, r, influence_->expected[r]);
                sum += c;
                sum2 += c * c;
            }
            const Real e = mean_error(sum, sum2, influence_->paths);
            out[r] = e * e;
        }
        return out;
    }

    InitialMargin DynamicInitialMargin::margin(const ExposurePaths &paths, MarginPaths sample,
                                               const std::vector<Real> *weight) const
    {
        if (paths.times != grid_)
            throw InvalidInput("initial margin: these paths are not on the grid the model was "
                               "fitted on");
        for (const std::size_t k : trades_)
            if (k >= paths.trades())
                throw InvalidInput("initial margin: trade index out of range");
        if (weight != nullptr && weight->size() != paths.discount_weight.size())
            throw InvalidInput("initial margin: one weight per path and date is needed");
        const std::vector<Real> &weights = weight != nullptr ? *weight : paths.discount_weight;
        const std::size_t n = paths.dates(), N = paths.paths, m = dates_.size();
        const bool fitted = sample == MarginPaths::Fitted;
        if (fitted && (!influence_ || influence_->paths != N))
            throw InvalidInput("initial margin: these are not the paths the model was fitted on");

        InitialMargin out;
        out.paths = N;
        out.today = today();
        out.scaling = scaling_;
        out.margin.resize(N * m);
        out.expected.assign(m, 0.0);
        out.discounted_expected.assign(m, 0.0);
        out.expected_error.assign(m, 0.0);
        if (fitted)
            out.influence.resize(N * m);
        const std::vector<Real> noise = fitted ? std::vector<Real>{} : fit_variance_by_date();
        for (std::size_t r = 0; r < m; ++r)
        {
            const Date &date = dates_[r];
            out.times.push_back(paths.times[date.index]);
            Real sum = 0.0, sum2 = 0.0, raw_sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real raw = today_;
                if (date.lagged != MarginPeriod::kToday)
                {
                    const Real v = value_at(paths, trades_, p, date.lagged);
                    // |drift| + z sd; where the fitted variance is not
                    // positive, the date's average.
                    const Real fitted_variance = date.variance(&v);
                    raw = std::abs(date.mean(&v)) +
                          quantile_ * std::sqrt(fitted_variance > 0.0 ? fitted_variance : date.average_variance);
                }
                const Real im = date.lagged != MarginPeriod::kToday ? scaling_ * raw : out.today;
                out.margin[p * m + r] = im;
                const Real discounted = weights[p * n + date.index] * im;
                raw_sum += weights[p * n + date.index] * raw;
                sum += discounted;
                sum2 += discounted * discounted;
            }
            out.discounted_expected[r] = sum / static_cast<Real>(N);
            out.expected[r] = out.discounted_expected[r] / paths.discount[date.index];
            if (!influence_)
            {
                out.expected_error[r] = mean_error(sum, sum2, N) / paths.discount[date.index];
                continue;
            }
            if (fitted)
            {
                // The estimator linearised path by path: D IM + influence.
                const Real expected = raw_sum / static_cast<Real>(N);
                Real lin = 0.0, lin2 = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real c = influence_at(p, r, expected);
                    out.influence[p * m + r] = c;
                    const Real x = weights[p * n + date.index] * out.margin[p * m + r] + c;
                    lin += x;
                    lin2 += x * x;
                }
                out.expected_error[r] = mean_error(lin, lin2, N) / paths.discount[date.index];
            }
            else
            {
                // Independent paths: the fit's variance adds to theirs.
                const Real own = mean_error(sum, sum2, N);
                out.expected_error[r] = std::sqrt(own * own + noise[r]) / paths.discount[date.index];
            }
        }
        return out;
    }

    InitialMarginTable DynamicInitialMargin::table() const
    {
        InitialMarginTable t;
        t.today = today();
        t.scaling = scaling_;
        t.today_posted = posted_scaling_ * today_;
        t.scaling_posted = posted_scaling_;
        t.quantile = quantile_;
        const auto add = [&t](const BucketedRegression &regression, std::vector<int> &first,
                              std::vector<int> &count)
        {
            first.push_back(static_cast<int>(t.edge.size()));
            count.push_back(static_cast<int>(regression.buckets()));
            append_buckets(t, regression);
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

    InitialMargin simm_initial_margin(const ExposurePaths &paths, Time mpor, MarginSide side)
    {
        const std::size_t n = paths.dates(), N = paths.paths;
        const bool received = side == MarginSide::Received;
        const std::vector<Real> &simm = received ? paths.simm : paths.simm_posted;
        if (simm.size() != N * n || N == 0)
            throw InvalidInput("initial margin: this simulation did not compute SIMM; simulate "
                               "with settings.simm = true");
        const std::vector<MarginPeriod> pairs = periods(paths, mpor);
        const std::size_t m = pairs.size();
        InitialMargin out;
        out.paths = N;
        out.today = (received ? paths.simm_today : paths.simm_today_posted).total();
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
                                    : simm[p * n + pair.lagged];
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
