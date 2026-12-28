#include "quantModeling/risk/xva_report.hpp"

#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/funding.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// The initial margin of a set of trades on these paths, with the
        /// netting set's scaling; the amounts alone, not their errors.
        InitialMargin initial_margin(const ExposurePaths &paths, const XvaInputs &in,
                                     const std::vector<std::size_t> &trades, Real scaling)
        {
            DimSettings settings = *in.initial_margin;
            settings.im_today.reset();
            settings.im_today_posted.reset();
            return DynamicInitialMargin::fitted_margin(paths, in.csa->margin_period_of_risk, trades, settings,
                                                       scaling);
        }

        /// The margin model of the netting set fitted on the pricing cube:
        /// the regression, anchored on today's SIMM when the margin comes
        /// from SIMM.
        DynamicInitialMargin netting_set_margin_model(const ExposurePaths &paths, const XvaInputs &in,
                                                      const std::vector<std::size_t> &trades, ThreadPool *pool,
                                                      const std::vector<Real> *weight = nullptr)
        {
            DimSettings settings = *in.initial_margin;
            if (in.margin_model != XvaInputs::MarginModel::Regression)
            {
                if (paths.simm.empty())
                    throw InvalidInput("xVA report: a SIMM margin needs a simulation that computed "
                                       "SIMM (settings.simm = true)");
                if (trades.size() != paths.trades())
                    throw InvalidInput("xVA report: the simulation's SIMM is that of all its "
                                       "trades, not of a subset");
                // Today's margin is the rule's, not the model's.
                settings.im_today = paths.simm_today.total();
                settings.im_today_posted.reset();
                if (paths.simm_today_posted.total() != paths.simm_today.total())
                    settings.im_today_posted = paths.simm_today_posted.total();
            }
            return DynamicInitialMargin::fit(paths, in.csa->margin_period_of_risk, trades, settings, pool, weight);
        }

        /// The margins of the netting set, received and posted; `other` is
        /// empty where the two are the same amounts.
        struct TwoWayMargin
        {
            InitialMargin received;
            std::optional<InitialMargin> other;
            const InitialMargin &posted() const { return other ? *other : received; }
        };

        TwoWayMargin two_way_margin(const DynamicInitialMargin &model, const ExposurePaths &paths,
                                    MarginPaths sample, const std::vector<Real> *weight = nullptr)
        {
            TwoWayMargin out{model.margin(paths, sample, weight), {}};
            if (model.two_sided())
                out.other = model.posted().margin(paths, sample, weight);
            return out;
        }

        TwoWayMargin two_way_simm(const ExposurePaths &paths, Time mpor)
        {
            TwoWayMargin out{simm_initial_margin(paths, mpor), {}};
            if (paths.simm_posted != paths.simm)
                out.other = simm_initial_margin(paths, mpor, MarginSide::Posted);
            return out;
        }

        /// The cube of one netting set: collateralised when there is a CSA
        /// (with the initial margins when they are given: our exposure is
        /// what the margin `received` leaves, the counterparty's what the
        /// margin `posted` does), the given trades otherwise. `closeout`:
        /// the cube of the close-out values when they are not those the
        /// margin was called on (a jump at default).
        ExposurePaths netting_set_cube(const ExposurePaths &paths, const XvaInputs &in,
                                       const std::vector<std::size_t> &trades,
                                       const InitialMargin *received = nullptr,
                                       const InitialMargin *posted = nullptr,
                                       const ExposurePaths *closeout = nullptr)
        {
            if (in.csa)
            {
                if (received == nullptr)
                    return collateralise(paths, *in.csa, trades, in.collateral, closeout);
                CollateralSettings settings = in.collateral;
                settings.initial_margin_received_paths = received->margin;
                settings.initial_margin_posted_paths = (posted != nullptr ? posted : received)->margin;
                return collateralise(paths, *in.csa, trades, settings, closeout);
            }
            ExposurePaths out;
            out.measure = paths.measure;
            out.times = paths.times;
            out.discount = paths.discount;
            out.paths = paths.paths;
            out.discount_weight = paths.discount_weight;
            out.trade_values.assign(1, std::vector<Real>(paths.paths * paths.dates(), 0.0));
            Real today = 0.0;
            for (const std::size_t k : trades)
            {
                today += paths.trade_values_today[k];
                const std::vector<Real> &values = (closeout != nullptr ? *closeout : paths).trade_values[k];
                for (std::size_t j = 0; j < values.size(); ++j)
                    out.trade_values[0][j] += values[j];
            }
            out.trade_values_today = {today};
            return out;
        }

        /// The mean of N path values and its standard error, from their sum
        /// and the sum of their squares.
        Estimate estimate_from_sums(Real sum, Real sum2, std::size_t N)
        {
            const Real count = static_cast<Real>(N);
            Estimate e;
            e.value = sum / count;
            if (N > 1)
                e.error = std::sqrt(std::max(sum2 / count - e.value * e.value, 0.0) / (count - 1.0));
            return e;
        }

        /// CVA and DVA of a single-trade cube, path by path: the mean of the
        /// per-path losses is the integral of the mean exposure, and their
        /// dispersion gives the Monte-Carlo error, correlations between
        /// dates included.
        void pathwise_adjustments(const ExposurePaths &cube, const XvaInputs &in, Estimate &cva,
                                  Estimate &dva)
        {
            const std::size_t n = cube.dates(), N = cube.paths;
            const std::vector<Real> pd_counterparty = first_to_default_weights(cube.times, in.counterparty, in.own);
            const std::vector<Real> pd_own = first_to_default_weights(cube.times, in.own, in.counterparty);
            Real c = 0.0, c2 = 0.0, d = 0.0, d2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real loss = 0.0, gain = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real v = cube.discount_weight[p * n + i] * cube.trade_values[0][p * n + i];
                    loss += std::max(v, 0.0) * pd_counterparty[i];
                    gain += std::min(v, 0.0) * pd_own[i];
                }
                loss *= -in.lgd_counterparty;
                gain *= -in.lgd_own;
                c += loss;
                c2 += loss * loss;
                d += gain;
                d2 += gain * gain;
            }
            cva = estimate_from_sums(c, c2, N);
            dva = estimate_from_sums(d, d2, N);
        }

        /**
         * The Monte-Carlo error of running-cost adjustments
         *
         *   -rate Σ_i w_i E[X*(t_i)]
         *
         * (risk/xva.hpp, running_cost_adjustment; w as running_cost_weights) from the quantity on each
         * path: `discounted(p, i, out)` writes the discounted X of path p at
         * times[i] for each of the K adjustments, already times its rate.
         * The last output is the error of their sum.
         */
        template <std::size_t K, class F>
        std::array<Real, K + 1> running_cost_errors(const std::vector<Time> &times, std::size_t N,
                                                    const XvaInputs &in, F discounted)
        {
            const std::size_t n = times.size();
            const std::vector<Real> weight = running_cost_weights(times, in.counterparty, in.own, -1.0);
            std::array<Real, K + 1> sum{}, sum2{}, errors{};
            std::array<Real, K> x{};
            for (std::size_t p = 0; p < N; ++p)
            {
                std::array<Real, K + 1> path{};
                for (std::size_t i = 0; i < n; ++i)
                {
                    discounted(p, i, x);
                    for (std::size_t k = 0; k < K; ++k)
                        path[k] -= x[k] * weight[i];
                }
                for (std::size_t k = 0; k < K; ++k)
                    path[K] += path[k];
                for (std::size_t k = 0; k <= K; ++k)
                {
                    sum[k] += path[k];
                    sum2[k] += path[k] * path[k];
                }
            }
            if (N < 2)
                return errors;
            const Real count = static_cast<Real>(N);
            for (std::size_t k = 0; k <= K; ++k)
            {
                const Real mean = sum[k] / count;
                errors[k] = std::sqrt(std::max(sum2[k] / count - mean * mean, 0.0) / (count - 1.0));
            }
            return errors;
        }

        /// The unilateral CVA of a netting set's cube: a bank that never
        /// defaults, and the market's hazard.
        Estimate unilateral_cva(const ExposurePaths &cube, const ExposureProfile &profile, const XvaInputs &in)
        {
            Estimate out;
            out.value = cva_unilateral(profile, in.counterparty, in.lgd_counterparty);
            // Per path: -LGD Σ_i w_i D max(V, 0), w the default weights of a
            // bank that never defaults.
            const std::size_t n = cube.dates(), N = cube.paths;
            const std::vector<Real> pd = first_to_default_weights(cube.times, in.counterparty, CreditCurve(0.0));
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real loss = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                    loss += std::max(cube.discount_weight[p * n + i] * cube.trade_values[0][p * n + i], 0.0) * pd[i];
                loss *= -in.lgd_counterparty;
                sum += loss;
                sum2 += loss * loss;
            }
            out.error = estimate_from_sums(sum, sum2, N).error;
            return out;
        }

        /// The adjustments that accrue while both parties are alive, but the
        /// KVA.
        struct RunningCosts
        {
            Estimate fca, fba, fva, colva, mva;
        };

        /**
         * They are read under the market's survival curves on the paths of
         * `paths`, the trades'; `variation_only` is their netting set under
         * variation margin alone (segregated initial margin funds nothing),
         * `funding` its exposure profile, `margin` the initial margins on its
         * dates, or nullptr.
         */
        RunningCosts running_costs(const ExposurePaths &paths, const XvaInputs &in,
                                   const std::vector<std::size_t> &trades, const ExposurePaths &variation_only,
                                   const ExposureProfile &funding, const TwoWayMargin *margin)
        {
            RunningCosts out;
            const std::size_t N = paths.paths, n = variation_only.dates();
            out.fca.value = fca(funding, in.counterparty, in.own, in.borrowing_spread);
            out.fba.value = fba(funding, in.counterparty, in.own, in.lending_spread);
            out.fva.value = out.fca.value + out.fba.value;
            const auto errors = running_cost_errors<2>(
                variation_only.times, N, in,
                [&variation_only, &in, n](std::size_t p, std::size_t i, std::array<Real, 2> &x)
                {
                    const Real v = variation_only.discount_weight[p * n + i] * variation_only.trade_values[0][p * n + i];
                    x[0] = in.borrowing_spread * std::max(v, 0.0);
                    x[1] = in.lending_spread * std::min(v, 0.0);
                });
            out.fca.error = errors[0];
            out.fba.error = errors[1];
            out.fva.error = errors[2];
            if (margin != nullptr)
            {
                // The bank funds what it posts. A regression margin adds each
                // path's influence on the fit: the MVA's error then holds the
                // regression's noise (#154 P1).
                const std::vector<Real> &posted = margin->posted().margin, &influence = margin->posted().influence;
                out.mva.value = mva(margin->posted().times, margin->posted().discounted_expected, in.counterparty,
                                    in.own, in.initial_margin_spread);
                out.mva.error = running_cost_errors<1>(
                    variation_only.times, N, in,
                    [&variation_only, &posted, &in, &influence, n](std::size_t p, std::size_t i, std::array<Real, 1> &x)
                    {
                        x[0] = influence.empty()
                                   ? in.initial_margin_spread * variation_only.discount_weight[p * n + i] *
                                         posted[p * n + i]
                                   : in.initial_margin_spread * (variation_only.discount_weight[p * n + i] *
                                                                     posted[p * n + i] +
                                                                 influence[p * n + i]);
                    })[0];
            }
            if (in.csa)
            {
                const std::vector<Real> collateral = discounted_collateral_paths(paths, *in.csa, trades);
                std::vector<Real> expected(n, 0.0);
                for (std::size_t r = 0; r < n; ++r)
                {
                    Real sum = 0.0;
                    for (std::size_t p = 0; p < N; ++p)
                        sum += collateral[p * n + r];
                    expected[r] = sum / static_cast<Real>(N);
                }
                out.colva.value = colva(variation_only.times, expected, in.counterparty, in.own,
                                        in.collateral_spread);
                out.colva.error = running_cost_errors<1>(
                    variation_only.times, N, in,
                    [&collateral, &in, n](std::size_t p, std::size_t r, std::array<Real, 1> &x)
                    { x[0] = in.collateral_spread * collateral[p * n + r]; })[0];
            }
            return out;
        }

        /// The paths [first, first + count) of a one-trade cube, and of the
        /// margin that goes with it.
        ExposurePaths batch_of(const ExposurePaths &cube, std::size_t first, std::size_t count)
        {
            const std::size_t n = cube.dates();
            const auto rows = [first, count, n](const std::vector<Real> &all)
            {
                return std::vector<Real>(all.begin() + static_cast<std::ptrdiff_t>(first * n),
                                         all.begin() + static_cast<std::ptrdiff_t>((first + count) * n));
            };
            ExposurePaths out;
            out.measure = cube.measure;
            out.times = cube.times;
            out.discount = cube.discount;
            out.paths = count;
            out.discount_weight = rows(cube.discount_weight);
            out.trade_values = {rows(cube.trade_values[0])};
            out.trade_values_today = cube.trade_values_today;
            return out;
        }

        /// The same paths of each option's underlying (#154 B5), on a grid
        /// of `dates` dates.
        CapitalInputs batch_of(const CapitalInputs &capital, std::size_t dates, std::size_t first,
                               std::size_t count)
        {
            CapitalInputs out;
            static_cast<CapitalTerms &>(out) = capital;
            if (const std::vector<Real> &v = capital.value_before_collateral; !v.empty())
                out.value_before_collateral.assign(v.begin() + static_cast<std::ptrdiff_t>(first * dates),
                                                   v.begin() + static_cast<std::ptrdiff_t>((first + count) * dates));
            for (const std::optional<OptionUnderlyingPaths> &u : capital.option_underlying)
            {
                std::optional<OptionUnderlyingPaths> &rows = out.option_underlying.emplace_back();
                if (!u || u->values.size() < (first + count) * dates)
                {
                    rows = u;
                    continue;
                }
                rows.emplace();
                rows->exercise_by_moneyness = u->exercise_by_moneyness;
                rows->values.assign(u->values.begin() + static_cast<std::ptrdiff_t>(first * dates),
                                    u->values.begin() + static_cast<std::ptrdiff_t>((first + count) * dates));
                if (u->exercised_at.size() >= first + count)
                    rows->exercised_at.assign(
                        u->exercised_at.begin() + static_cast<std::ptrdiff_t>(first),
                        u->exercised_at.begin() + static_cast<std::ptrdiff_t>(first + count));
                else
                    rows->exercised_at = u->exercised_at;
            }
            return out;
        }

        /// Each option's underlying (#154 B5) on the reporting dates `dates`
        /// of a netting set's cube, read off the simulation grid `grid`
        /// (a collateralised cube leaves the margin period's dates out).
        CapitalInputs on_dates(CapitalInputs out, const std::vector<Time> &grid,
                               const std::vector<Time> &dates, std::size_t paths)
        {
            if (dates == grid)
                return out;
            std::vector<std::size_t> column;
            column.reserve(dates.size());
            for (const Time t : dates)
            {
                const auto at = std::lower_bound(grid.begin(), grid.end(), t);
                if (at == grid.end() || *at != t)
                    throw InvalidInput("xVA report: a reporting date is not on the simulation grid");
                column.push_back(static_cast<std::size_t>(at - grid.begin()));
            }
            const std::size_t n = grid.size(), m = dates.size();
            const auto pick = [&](std::vector<Real> &values)
            {
                if (values.size() != paths * n)
                    return;
                std::vector<Real> picked(paths * m);
                for (std::size_t p = 0; p < paths; ++p)
                    for (std::size_t r = 0; r < m; ++r)
                        picked[p * m + r] = values[p * n + column[r]];
                values = std::move(picked);
            };
            pick(out.value_before_collateral);
            for (std::optional<OptionUnderlyingPaths> &u : out.option_underlying)
                if (u)
                    pick(u->values);
            return out;
        }

        InitialMargin batch_of(const InitialMargin &margin, std::size_t first, std::size_t count)
        {
            const std::size_t n = margin.times.size();
            InitialMargin out;
            out.times = margin.times;
            out.paths = count;
            out.today = margin.today;
            out.scaling = margin.scaling;
            out.margin.assign(margin.margin.begin() + static_cast<std::ptrdiff_t>(first * n),
                              margin.margin.begin() + static_cast<std::ptrdiff_t>((first + count) * n));
            return out;
        }

        /// What the counterparty's hazard depends on.
        HazardDrivers hazard_drivers(const XvaInputs &in)
        {
            return {in.wrong_way_b, in.wrong_way_rates};
        }

        /// The survival of every path on the dates of `cube` (the reporting
        /// dates of a collateralised cube are some of the grid's).
        PathwiseSurvival on_dates_of(const PathwiseSurvival &full, const ExposurePaths &cube)
        {
            if (full.times == cube.times)
                return full;
            PathwiseSurvival out;
            out.times = cube.times;
            out.paths = full.paths;
            out.drivers = full.drivers;
            const std::size_t n = full.dates(), m = cube.dates();
            out.survival.resize(full.paths * m);
            std::size_t i = 0;
            for (std::size_t r = 0; r < m; ++r)
            {
                while (i < n && full.times[i] < cube.times[r] - 1e-10)
                    ++i;
                if (i == n || std::abs(full.times[i] - cube.times[r]) > 1e-10)
                    throw InvalidInput("xVA report: a reporting date is not on the simulation grid");
                for (std::size_t p = 0; p < full.paths; ++p)
                    out.survival[p * m + r] = full.survival[p * n + i];
            }
            return out;
        }

        template <class Terms>
        std::vector<Real> hazard_noise(const HazardCalibration &full, const ExposurePaths &cube, const Terms &terms)
        {
            return wrong_way_calibration_noise(full, cube.times, terms);
        }

        /// The error of the mean of per-path terms that holds the noise of a
        /// calibration: the dispersion of x + noise.
        Real error_with_noise(const std::vector<Real> &x, const std::vector<Real> &noise)
        {
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < x.size(); ++p)
            {
                const Real v = x[p] + noise[p];
                sum += v;
                sum2 += v * v;
            }
            return estimate_from_sums(sum, sum2, x.size()).error;
        }

        /// S_I(t_{r-1}) and S_I(t_{r-1}) - S_I(t_r) on the reporting dates.
        struct OwnSurvival
        {
            std::vector<Real> before, defaults;
            OwnSurvival(const std::vector<Time> &times, const CreditCurve &own)
            {
                Time previous = 0.0;
                for (const Time t : times)
                {
                    before.push_back(own.survival(previous));
                    defaults.push_back(before.back() - own.survival(t));
                    previous = t;
                }
            }
        };

        /**
         * CVA and DVA when the counterparty's survival is the path's own
         * (wrong-way risk). Per path,
         *
         *   loss = -LGD_C Σ_i <D max(V, 0)>_i S_I(t_{i-1}) (q_{i-1} - q_i)
         *   gain = -LGD_I Σ_i <D min(V, 0)>_i q_{i-1} (S_I(t_{i-1}) - S_I(t_i))
         *
         * <.>_i the mean over the period (period_mean()), which are those of pathwise_adjustments when q is the market curve.
         * Their errors hold the noise of a(t) when `full`, the survival on
         * the simulation grid, is given; nullptr leaves them conditional on
         * it.
         */
        void wrong_way_adjustments(const ExposurePaths &cube, const XvaInputs &in, const PathwiseSurvival &q,
                                   const HazardCalibration *full, Estimate &cva, Estimate &dva)
        {
            const std::size_t n = cube.dates(), N = cube.paths;
            const OwnSurvival own(cube.times, in.own);
            const std::vector<Real> &own_before = own.before, &own_default = own.defaults;
            const auto positive = [&cube, n](std::size_t p, std::size_t r)
            {
                return period_mean(r, [&](std::size_t k)
                                   { return std::max(cube.discount_weight[p * n + k] * cube.trade_values[0][p * n + k], 0.0); });
            };
            const auto negative = [&cube, n](std::size_t p, std::size_t r)
            {
                return period_mean(r, [&](std::size_t k)
                                   { return std::min(cube.discount_weight[p * n + k] * cube.trade_values[0][p * n + k], 0.0); });
            };
            std::vector<Real> losses(N), gains(N);
            Real c = 0.0, c2 = 0.0, d = 0.0, d2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                Real loss = 0.0, gain = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real before = q.before(p, i);
                    loss += positive(p, i) * own_before[i] * (before - q.survival[p * n + i]);
                    gain += negative(p, i) * before * own_default[i];
                }
                loss *= -in.lgd_counterparty;
                gain *= -in.lgd_own;
                losses[p] = loss;
                gains[p] = gain;
                c += loss;
                c2 += loss * loss;
                d += gain;
                d2 += gain * gain;
            }
            cva = estimate_from_sums(c, c2, N);
            dva = estimate_from_sums(d, d2, N);
            if (full == nullptr)
                return;
            cva.error = error_with_noise(
                losses, hazard_noise(*full, cube,
                                     [&](std::size_t p, std::size_t r)
                                     { return std::pair{-in.lgd_counterparty * own_before[r] * positive(p, r), 0.0}; }));
            dva.error = error_with_noise(
                gains, hazard_noise(*full, cube,
                                    [&](std::size_t p, std::size_t r)
                                    { return std::pair{0.0, -in.lgd_own * own_default[r] * negative(p, r)}; }));
        }

        /**
         * The CVA of each path, -LGD_C Σ_i D max(V, 0) times the
         * first-to-default weight of the date: the terms whose mean is
         * pathwise_adjustments()'s CVA, or wrong_way_adjustments()'s when the
         * counterparty's survival `q` is the path's own. Kept path by path,
         * the CVA of two netting sets on the same paths gives the error of
         * their difference (item P1 of blueprint/wp/23-xva.md §20). With
         * `full`, the survival on the simulation grid, each path carries its
         * share of the calibration's noise too, which leaves the mean where
         * it is (#154 C4).
         */
        std::vector<Real> cva_of_each_path(const ExposurePaths &cube, const XvaInputs &in,
                                           const PathwiseSurvival *q, const HazardCalibration *full)
        {
            const std::size_t n = cube.dates(), N = cube.paths;
            std::vector<Real> weight(n), own_before(n);
            if (q == nullptr)
                weight = first_to_default_weights(cube.times, in.counterparty, in.own);
            else // per period, here
            {
                Time previous = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    own_before[i] = in.own.survival(previous);
                    previous = cube.times[i];
                }
            }
            const auto positive = [&cube, n](std::size_t p, std::size_t k)
            { return std::max(cube.discount_weight[p * n + k] * cube.trade_values[0][p * n + k], 0.0); };
            const auto over_period = [&positive](std::size_t p, std::size_t r)
            { return period_mean(r, [&](std::size_t k)
                                 { return positive(p, k); }); };
            std::vector<Real> out(N, 0.0);
            for (std::size_t p = 0; p < N; ++p)
            {
                Real loss = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                    loss += q == nullptr
                                ? positive(p, i) * weight[i]
                                : over_period(p, i) * own_before[i] * (q->before(p, i) - q->survival[p * n + i]);
                out[p] = -in.lgd_counterparty * loss;
            }
            if (full != nullptr)
            {
                const std::vector<Real> noise =
                    hazard_noise(*full, cube,
                                 [&](std::size_t p, std::size_t r)
                                 { return std::pair{-in.lgd_counterparty * own_before[r] * over_period(p, r), 0.0}; });
                for (std::size_t p = 0; p < N; ++p)
                    out[p] += noise[p];
            }
            return out;
        }

        /// The mean of path values and its standard error.
        Estimate mean_of(const std::vector<Real> &x)
        {
            Real sum = 0.0, sum2 = 0.0;
            for (const Real v : x)
            {
                sum += v;
                sum2 += v * v;
            }
            return estimate_from_sums(sum, sum2, x.size());
        }

        /**
         * Both parties' survivals on each path (#154 C5), on the reporting
         * dates, with what their a(t) were solved on when the errors hold its
         * noise. A party without a wrong-way parameter has the market's curve
         * on every path, and no calibration.
         */
        class PathCredit
        {
          public:
            /// `grid` and `dates`: the counterparty's survival, solved on the
            /// simulation grid, and on the dates of `cube`; none when
            /// nothing drives its hazard.
            PathCredit(const ExposurePaths &paths, const std::vector<std::size_t> &trades, const XvaInputs &in,
                       const ExposurePaths &cube, const std::optional<PathwiseSurvival> &grid,
                       const std::optional<PathwiseSurvival> &dates)
                : in_(in), times_(cube.times), discount_(paths.discount_weight), paths_(paths.paths), steps_(running_cost_weights(cube.times, CreditCurve(0.0), CreditCurve(0.0), -1.0))
            {
                if (in.own_wrong_way_b != 0.0)
                {
                    own_grid_ = wrong_way_survival(paths, trades, in.own, -in.own_wrong_way_b);
                    if (own_grid_->times != cube.times)
                        own_dates_ = on_dates_of(*own_grid_, cube);
                }
                counterparty_ = party(in.counterparty, grid ? &*grid : nullptr, dates ? &*dates : nullptr, paths.times);
                own_ = party(in.own, own_grid_ ? &*own_grid_ : nullptr, own_dates_ ? &*own_dates_ : nullptr,
                             paths.times);
            }
            PathCredit(const PathCredit &) = delete;
            PathCredit &operator=(const PathCredit &) = delete;

            /// D(t) q_C(t) q_I(t) on the simulation grid.
            std::vector<Real> weight(const ExposurePaths &paths) const
            {
                std::vector<Real> out = paths.discount_weight;
                const std::size_t n = paths.dates();
                for (std::size_t p = 0; p < paths_; ++p)
                    for (std::size_t i = 0; i < n; ++i)
                        out[p * n + i] *= counterparty_.on_grid(p, i) * own_.on_grid(p, i);
                return out;
            }

            /// What each path adds to a mean, and to its noise.
            struct Sums
            {
                std::vector<Real> x, noise;
                Estimate estimate() const { return {mean_of(x).value, error_with_noise(x, noise)}; }
            };

            /// -LGD_C Σ_r <e>_r q_I(t_{r-1}) (q_C(t_{r-1}) - q_C(t_r)),
            /// `e(p, k)` the discounted exposure; `unilateral` leaves q_I out.
            template <class Exposure>
            Sums counterparty_default(const Exposure &e, bool unilateral) const
            {
                return first_default(counterparty_, unilateral ? nullptr : &own_, in_.lgd_counterparty, e);
            }
            /// The same with the two parties exchanged: the DVA.
            template <class Exposure>
            Sums own_default(const Exposure &e) const
            {
                return first_default(own_, &counterparty_, in_.lgd_own, e);
            }

            /// -rate Σ_r <x q_C q_I>_r Δt_r, `x(p, k)` the discounted
            /// quantity, for the paths [first, first + count).
            template <class Quantity>
            std::vector<Real> running(const Quantity &x, Real rate, std::size_t first, std::size_t count) const
            {
                const std::size_t n = times_.size();
                std::vector<Real> out(count);
                for (std::size_t p = 0; p < count; ++p)
                {
                    Real sum = 0.0;
                    for (std::size_t r = 0; r < n; ++r)
                        sum += steps_[r] * x(p, r) * counterparty_.at(first + p, r) * own_.at(first + p, r);
                    out[p] = -rate * sum + 0.0;
                }
                return out;
            }
            /// The noise of both a(t) in it.
            template <class Quantity>
            std::vector<Real> running_noise(const Quantity &x, Real rate) const
            {
                // c q_r = -c (q_{r-1} - q_r) + c q_{r-1}.
                const auto through = [&](const Party &other)
                {
                    return [&](std::size_t p, std::size_t r)
                    {
                        const Real c = -rate * steps_[r] * x(p, r) * other.at(p, r);
                        return std::pair{-c, c};
                    };
                };
                std::vector<Real> out(paths_, 0.0);
                add_noise(out, counterparty_, through(own_));
                add_noise(out, own_, through(counterparty_));
                return out;
            }
            template <class Quantity>
            Sums running_cost(const Quantity &x, Real rate) const
            {
                return {running(x, rate, 0, paths_), running_noise(x, rate)};
            }

          private:
            /// One party's survival: the path's own, or the market's.
            struct Party
            {
                const CreditCurve *curve = nullptr;
                const PathwiseSurvival *grid = nullptr, *dates = nullptr;
                std::vector<Real> market_grid, market_dates;

                Real on_grid(std::size_t p, std::size_t i) const
                {
                    return grid != nullptr ? grid->survival[p * grid->dates() + i] : market_grid[i];
                }
                Real at(std::size_t p, std::size_t r) const
                {
                    return dates != nullptr ? dates->survival[p * dates->dates() + r] : market_dates[r];
                }
                Real before(std::size_t p, std::size_t r) const { return r == 0 ? 1.0 : at(p, r - 1); }
            };

            /// `dates` nullptr: those of the grid.
            Party party(const CreditCurve &curve, const PathwiseSurvival *grid, const PathwiseSurvival *dates,
                        const std::vector<Time> &grid_times) const
            {
                Party out;
                out.curve = &curve;
                out.grid = grid;
                out.dates = dates != nullptr ? dates : grid;
                if (grid != nullptr)
                    return out;
                for (const Time t : grid_times)
                    out.market_grid.push_back(curve.survival(t));
                for (const Time t : times_)
                    out.market_dates.push_back(curve.survival(t));
                return out;
            }

            template <class Terms>
            void add_noise(std::vector<Real> &into, const Party &party, const Terms &terms) const
            {
                if (!in_.hazard_noise_in_errors || party.grid == nullptr)
                    return;
                const std::vector<Real> noise =
                    wrong_way_calibration_noise({*party.grid, discount_, *party.curve}, times_, terms);
                for (std::size_t p = 0; p < into.size(); ++p)
                    into[p] += noise[p];
            }

            /// `other` nullptr: a party that never defaults.
            template <class Exposure>
            Sums first_default(const Party &defaulter, const Party *other, Real lgd, const Exposure &e) const
            {
                const auto loss = [&](std::size_t p, std::size_t r)
                { return -lgd * period_mean(r, [&](std::size_t k)
                                            { return e(p, k); }); };
                const auto on_default = [&](std::size_t p, std::size_t r)
                { return loss(p, r) * (other != nullptr ? other->before(p, r) : 1.0); };
                const auto defaults = [&](std::size_t p, std::size_t r)
                { return defaulter.before(p, r) - defaulter.at(p, r); };
                Sums out{std::vector<Real>(paths_, 0.0), std::vector<Real>(paths_, 0.0)};
                for (std::size_t p = 0; p < paths_; ++p)
                    for (std::size_t r = 0; r < times_.size(); ++r)
                        out.x[p] += on_default(p, r) * defaults(p, r);
                add_noise(out.noise, defaulter, [&](std::size_t p, std::size_t r)
                          { return std::pair{on_default(p, r), 0.0}; });
                if (other != nullptr)
                    add_noise(out.noise, *other, [&](std::size_t p, std::size_t r)
                              { return std::pair{0.0, loss(p, r) * defaults(p, r)}; });
                return out;
            }

            const XvaInputs &in_;
            const std::vector<Time> &times_;
            const std::vector<Real> &discount_;
            std::size_t paths_;
            /// The length each date stands for.
            std::vector<Real> steps_;
            std::optional<PathwiseSurvival> own_grid_, own_dates_;
            Party counterparty_, own_;
        };

        /// The adjustments under a hazard that follows the value, but the
        /// KVA; `report` holds the CVA and DVA under the counterparty's.
        WrongWayAdjustments adjustments_on_paths(const PathCredit &credit, const ExposurePaths &paths,
                                                 const XvaInputs &in, const std::vector<std::size_t> &trades,
                                                 const ExposurePaths &cube, const ExposurePaths &variation_only,
                                                 const TwoWayMargin *margin, const XvaReport &report, ThreadPool *pool)
        {
            const std::size_t n = cube.dates();
            const auto discounted = [n](const ExposurePaths &c, std::size_t p, std::size_t i)
            { return c.discount_weight[p * n + i] * c.trade_values[0][p * n + i]; };
            const auto positive = [&](std::size_t p, std::size_t i)
            { return std::max(discounted(cube, p, i), 0.0); };
            const auto negative = [&](std::size_t p, std::size_t i)
            { return std::min(discounted(cube, p, i), 0.0); };

            WrongWayAdjustments out;
            out.cva = report.cva;
            out.dva = report.dva;
            std::vector<std::function<void()>> figures;
            figures.emplace_back([&]
                                 { out.cva_unilateral = credit.counterparty_default(positive, true).estimate(); });
            if (in.own_wrong_way_b != 0.0)
            {
                figures.emplace_back([&]
                                     { out.cva = credit.counterparty_default(positive, false).estimate(); });
                figures.emplace_back([&]
                                     { out.dva = credit.own_default(negative).estimate(); });
            }
            figures.emplace_back(
                [&]
                {
                    const PathCredit::Sums cost = credit.running_cost(
                        [&](std::size_t p, std::size_t i)
                        { return std::max(discounted(variation_only, p, i), 0.0); },
                        in.borrowing_spread);
                    PathCredit::Sums benefit = credit.running_cost(
                        [&](std::size_t p, std::size_t i)
                        { return std::min(discounted(variation_only, p, i), 0.0); },
                        in.lending_spread);
                    out.fca = cost.estimate();
                    out.fba = benefit.estimate();
                    for (std::size_t p = 0; p < cost.x.size(); ++p)
                    {
                        benefit.x[p] += cost.x[p];
                        benefit.noise[p] += cost.noise[p];
                    }
                    out.fva = benefit.estimate();
                    out.fva.value = out.fca.value + out.fba.value;
                });
            if (in.csa && in.collateral_spread != 0.0)
                figures.emplace_back(
                    [&]
                    {
                        const std::vector<Real> held = discounted_collateral_paths(paths, *in.csa, trades);
                        out.colva = credit.running_cost([&](std::size_t p, std::size_t i)
                                                        { return held[p * n + i]; },
                                                        in.collateral_spread)
                                        .estimate();
                    });
            run_in_chunks(pool, figures.size(), 1,
                          [&](std::size_t begin, std::size_t end)
                          {
                              for (std::size_t f = begin; f < end; ++f)
                                  figures[f]();
                          });
            if (margin != nullptr && in.initial_margin_spread != 0.0)
            {
                const std::vector<Real> &posted = margin->posted().margin;
                PathCredit::Sums mva = credit.running_cost([&](std::size_t p, std::size_t i)
                                                           { return cube.discount_weight[p * n + i] * posted[p * n + i]; },
                                                           in.initial_margin_spread);
                if (in.margin_model != XvaInputs::MarginModel::SimmPerPath)
                {
                    // The regression's noise in E[D q_C q_I IM]: the same fit,
                    // its influence on that mean.
                    const std::vector<Real> weight = credit.weight(paths);
                    const TwoWayMargin weighted = two_way_margin(netting_set_margin_model(paths, in, trades, pool, &weight),
                                                                 paths, MarginPaths::Fitted, &weight);
                    const std::vector<Real> &influence = weighted.posted().influence;
                    const std::vector<Real> steps =
                        running_cost_weights(cube.times, CreditCurve(0.0), CreditCurve(0.0), in.initial_margin_spread);
                    for (std::size_t p = 0; p < mva.noise.size(); ++p)
                        for (std::size_t i = 0; i < n; ++i)
                            mva.noise[p] += steps[i] * influence[p * n + i];
                }
                out.mva = mva.estimate();
            }
            return out;
        }

        /// A subset's CVA and the CVA of each of its paths.
        struct SubsetCva
        {
            Real value = 0.0;
            std::vector<Real> paths;
        };

        /// Bilateral CVA of a subset of the trades, under the same CSA and,
        /// when there is one, its own initial margin; under wrong-way risk,
        /// with the hazard driven by the subset's own value -- or `shared`,
        /// solved already, when the trades do not enter it. With the CVA of
        /// each path, for the Monte-Carlo errors of the trades' shares.
        /// `closeout` as in netting_set_cube().
        SubsetCva bilateral_cva(const ExposurePaths &paths, const XvaInputs &in,
                                const std::vector<std::size_t> &trades, Real margin_scaling,
                                const ExposurePaths *closeout, const PathwiseSurvival *shared)
        {
            ExposurePaths cube;
            if (in.initial_margin)
            {
                // Its CVA reads the positive exposure alone: the margin
                // received (`margin_scaling` is that side's).
                const InitialMargin margin = initial_margin(paths, in, trades, margin_scaling);
                cube = netting_set_cube(paths, in, trades, &margin, nullptr, closeout);
            }
            else
                cube = netting_set_cube(paths, in, trades, nullptr, nullptr, closeout);
            SubsetCva out;
            if (const HazardDrivers drivers = hazard_drivers(in); drivers.any())
            {
                std::optional<PathwiseSurvival> solved;
                const PathwiseSurvival &full =
                    shared != nullptr ? *shared
                                      : solved.emplace(wrong_way_survival(paths, trades, in.counterparty, drivers));
                const PathwiseSurvival q = on_dates_of(full, cube);
                Estimate cva, dva;
                wrong_way_adjustments(cube, in, q, nullptr, cva, dva);
                out.value = cva.value;
                const HazardCalibration calibration{full, paths.discount_weight, in.counterparty};
                out.paths = cva_of_each_path(cube, in, &q, in.hazard_noise_in_errors ? &calibration : nullptr);
                return out;
            }
            out.value = cva_bilateral(exposure_profile(cube), in.counterparty, in.own, in.lgd_counterparty);
            out.paths = cva_of_each_path(cube, in, nullptr, nullptr);
            return out;
        }
    } // namespace

    std::vector<Real> first_to_default_weights(const std::vector<Time> &times,
                                               const CreditCurve &defaulter, const CreditCurve &other)
    {
        std::vector<Real> weights(times.size());
        Time previous = 0.0;
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            weights[i] = other.survival(previous) *
                         (defaulter.survival(previous) - defaulter.survival(times[i]));
            previous = times[i];
        }
        return weights_of_dates(weights);
    }

    std::vector<Real> running_cost_weights(const std::vector<Time> &times, const CreditCurve &counterparty,
                                           const CreditCurve &own, Real rate)
    {
        std::vector<Real> steps(times.size());
        Time previous = 0.0;
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            steps[i] = times[i] - previous;
            previous = times[i];
        }
        std::vector<Real> weights = weights_of_dates(steps);
        for (std::size_t i = 0; i < times.size(); ++i)
            weights[i] *= -rate * counterparty.survival(times[i]) * own.survival(times[i]);
        return weights;
    }

    Real cva_rule_of_thumb(const ExposureStatistics &exposure, const XvaInputs &in)
    {
        const Time maturity = exposure.times.back();
        const Real average_hazard = -std::log(in.counterparty.survival(maturity)) / maturity;
        return cva_spread_approximation(in.lgd_counterparty * average_hazard,
                                        expected_positive_exposure(exposure.times, exposure.discounted_ee),
                                        maturity);
    }

    namespace
    {
        /// One calibration of the exposure model: V - C on its paths, the
        /// margin held, and the capital inputs, all on the reporting dates.
        struct CapitalCase
        {
            const ExposurePaths &netting_set;
            CapitalInputs inputs;
            const InitialMargin *margin;
        };

        struct CapitalCosts
        {
            CapitalProfile profile;
            Estimate cost;
            CapitalComparison comparison;
            /// CostOnPaths of the capital retained.
            Estimate on_paths;
        };

        /// A second cost of the same projection, read off the capital of each
        /// path (CapitalProfile::discounted_capital_paths).
        struct CostOnPaths
        {
            /// The cost of the capital of `count` paths, `first` the first.
            std::function<Real(const std::vector<Real> &capital, std::size_t first, std::size_t count)> value;
            /// What each path adds to the cost of all of them through other
            /// estimates than the capital (the calibration of a(t)); empty
            /// for nothing.
            std::function<std::vector<Real>(const std::vector<Real> &capital)> noise;
        };

        /**
         * The capital of the current calibration, or the greater of it and of
         * the stressed one, and its cost with its error by batch means. A
         * batch takes the same paths under both calibrations, which share
         * their draws, and the greater of the two again.
         */
        CapitalCosts capital_costs(const CapitalCase &current, const CapitalCase *stressed,
                                   const std::function<Real(const CapitalProfile &)> &cost, ThreadPool *pool,
                                   const CostOnPaths *on_paths = nullptr)
        {
            const std::size_t N = current.netting_set.paths;
            const bool path_by_path = current.inputs.future_exposure == FutureExposure::PathByPath;

            // What one set of paths gives.
            struct Figures
            {
                CapitalProfile current, stressed, chosen;
                Real cost = 0.0, current_cost = 0.0, stressed_cost = 0.0, expected_cost = 0.0, path_cost = 0.0;
            };
            const auto figures = [&](const CapitalCase &now, const CapitalCase *under_stress, bool errors,
                                     ThreadPool *workers, std::size_t first)
            {
                const auto greater = [&](FutureExposure future, CapitalProfile &a, CapitalProfile &b)
                {
                    const auto project = [&](const CapitalCase &c)
                    {
                        if (c.inputs.future_exposure == future)
                            return projected_capital(c.netting_set, c.inputs, c.margin, errors, workers);
                        CapitalInputs other = c.inputs;
                        other.future_exposure = future;
                        other.keep_paths = false;
                        return projected_capital(c.netting_set, other, c.margin, false, workers);
                    };
                    a = project(now);
                    if (under_stress == nullptr)
                        return a;
                    b = project(*under_stress);
                    return greater_of_calibrations(a, b);
                };
                Figures f;
                f.chosen = greater(now.inputs.future_exposure, f.current, f.stressed);
                f.current.discounted_capital_paths = {};
                f.cost = cost(f.chosen);
                if (on_paths != nullptr)
                    f.path_cost = on_paths->value(f.chosen.discounted_capital_paths, first, now.netting_set.paths);
                if (under_stress != nullptr)
                {
                    f.current_cost = cost(f.current);
                    f.stressed_cost = cost(f.stressed);
                }
                if (path_by_path)
                {
                    CapitalProfile a, b;
                    f.expected_cost = cost(greater(FutureExposure::ExpectedProfile, a, b));
                }
                return f;
            };

            // Path by path the errors of the EAD come from the batches below,
            // which fit the same regressions.
            Figures all = figures(current, stressed, !path_by_path, pool, 0);
            const std::size_t B = error_batches(N);
            std::vector<Figures> batches(B);
            run_in_chunks(pool, B, 1,
                          [&](std::size_t begin, std::size_t end)
                          {
                              for (std::size_t b = begin; b < end; ++b)
                              {
                                  const std::size_t size = N / B, first = b * size;
                                  const std::size_t count = b + 1 < B ? size : N - first;
                                  const auto part = [&](const CapitalCase &c, ExposurePaths &paths,
                                                        std::optional<InitialMargin> &held)
                                  {
                                      paths = batch_of(c.netting_set, first, count);
                                      if (c.margin != nullptr)
                                          held = batch_of(*c.margin, first, count);
                                      return CapitalCase{paths, batch_of(c.inputs, paths.dates(), first, count),
                                                         held ? &*held : nullptr};
                                  };
                                  ExposurePaths paths, stressed_paths;
                                  std::optional<InitialMargin> held, stressed_held;
                                  const CapitalCase now = part(current, paths, held);
                                  std::optional<CapitalCase> under_stress;
                                  if (stressed != nullptr)
                                      under_stress.emplace(part(*stressed, stressed_paths, stressed_held));
                                  batches[b] = figures(now, under_stress ? &*under_stress : nullptr, false, nullptr, first);
                                  batches[b].chosen.discounted_capital_paths = {};
                              }
                          });
            const auto error_of = [&batches](const auto &figure)
            {
                std::vector<Real> values;
                values.reserve(batches.size());
                for (const Figures &f : batches)
                    values.push_back(figure(f));
                return batch_error(values);
            };
            if (path_by_path)
                for (CapitalProfile Figures::*profile : {&Figures::current, &Figures::stressed, &Figures::chosen})
                    for (std::size_t i = 0; i < (all.*profile).times.size(); ++i)
                        (all.*profile).expected_ead_error[i] =
                            error_of([&](const Figures &f)
                                     { return (f.*profile).expected_ead[i]; });

            CapitalCosts out;
            out.cost = {all.cost, error_of([](const Figures &f)
                                           { return f.cost; })};
            if (on_paths != nullptr)
            {
                // Each batch moves with its own paths and with their share of
                // the other estimates' noise.
                const std::vector<Real> noise = on_paths->noise ? on_paths->noise(all.chosen.discounted_capital_paths)
                                                                : std::vector<Real>{};
                std::vector<Real> values;
                for (std::size_t b = 0; b < B; ++b)
                {
                    const std::size_t size = N / B, first = b * size, last = b + 1 < B ? first + size : N;
                    Real sum = 0.0;
                    for (std::size_t p = first; p < last && !noise.empty(); ++p)
                        sum += noise[p];
                    values.push_back(batches[b].path_cost + sum / static_cast<Real>(last - first));
                }
                out.on_paths = {all.path_cost, batch_error(values)};
                all.chosen.discounted_capital_paths = {};
            }
            if (stressed != nullptr)
            {
                out.comparison.kva_current = Estimate{all.current_cost, error_of([](const Figures &f)
                                                                                 { return f.current_cost; })};
                out.comparison.kva_stressed = Estimate{all.stressed_cost, error_of([](const Figures &f)
                                                                                   { return f.stressed_cost; })};
                out.comparison.current = std::move(all.current);
                out.comparison.stressed = std::move(all.stressed);
            }
            if (path_by_path)
            {
                out.comparison.kva_expected_profile =
                    Estimate{all.expected_cost, error_of([](const Figures &f)
                                                         { return f.expected_cost; })};
                out.comparison.kva_dispersion =
                    Estimate{all.cost - all.expected_cost, error_of([](const Figures &f)
                                                                    { return f.cost - f.expected_cost; })};
            }
            out.profile = std::move(all.chosen);
            return out;
        }

        /// The value of the netted trades before collateral, on the grid.
        std::vector<Real> netted_values(const ExposurePaths &paths, const std::vector<std::size_t> &trades)
        {
            std::vector<Real> out(paths.paths * paths.dates(), 0.0);
            for (const std::size_t k : trades)
                for (std::size_t c = 0; c < out.size(); ++c)
                    out[c] += paths.trade_values[k][c];
            return out;
        }
    } // namespace

    std::pair<CapitalProfile, Estimate> capital_and_cost(const ExposurePaths &netting_set,
                                                         const std::vector<Time> &grid,
                                                         const CapitalInputs &inputs, const InitialMargin *margin,
                                                         const std::function<Real(const CapitalProfile &)> &cost,
                                                         ThreadPool *pool)
    {
        CapitalCosts out = capital_costs(
            {netting_set, on_dates(inputs, grid, netting_set.times, netting_set.paths), margin}, nullptr, cost, pool);
        return {std::move(out.profile), out.cost};
    }

    XvaReport xva_report(const ExposurePaths &paths, const XvaInputs &in, ThreadPool *pool,
                         const ExposurePaths *stressed)
    {
        if (paths.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("xVA report: adjustments are prices and need a risk-neutral "
                               "simulation; this one ran under the historical measure");
        std::vector<std::size_t> trades = in.trades;
        if (trades.empty())
        {
            trades.resize(paths.trades());
            std::iota(trades.begin(), trades.end(), std::size_t{0});
        }
        std::vector<bool> seen(paths.trades(), false);
        for (const std::size_t k : trades)
        {
            if (k >= paths.trades())
                throw InvalidInput("xVA report: trade index out of range");
            if (seen[k])
                throw InvalidInput("xVA report: a trade is netted twice");
            seen[k] = true;
        }
        if (!(in.lgd_counterparty >= 0.0 && in.lgd_counterparty <= 1.0) ||
            !(in.lgd_own >= 0.0 && in.lgd_own <= 1.0))
            throw InvalidInput("xVA report: loss given default must be in [0, 1]");

        if (in.initial_margin && !in.csa)
            throw InvalidInput("xVA report: initial margin needs a collateral agreement");
        if (in.collateral_choice && !in.csa)
            throw InvalidInput("xVA report: the choice of the collateral needs a collateral agreement");
        if (in.capital && in.capital->method == ExposureMethod::SaCcr &&
            in.capital->trades.size() != trades.size())
            throw InvalidInput("xVA report: the capital inputs must describe each netted trade");
        if (!std::isfinite(in.initial_margin_spread) || !std::isfinite(in.collateral_spread) ||
            !(in.cost_of_capital >= 0.0))
            throw InvalidInput("xVA report: spreads must be finite and the cost of capital >= 0");
        if (stressed != nullptr)
        {
            if (!in.capital || in.capital->method != ExposureMethod::InternalModel)
                throw InvalidInput("xVA report: the stressed calibration is that of the internal models method "
                                   "(CRE53.7); it needs its capital inputs");
            if (stressed->measure != ExposureMeasure::RiskNeutral)
                throw InvalidInput("xVA report: the stressed simulation must be under the pricing measure, as "
                                   "the current one");
            if (stressed->times != paths.times || stressed->paths != paths.paths ||
                stressed->trades() != paths.trades())
                throw InvalidInput("xVA report: the stressed simulation must have the trades, the dates and the "
                                   "number of paths of the current one");
        }
        if (paths.jump)
        {
            // The compensator of the jump is a function of time because the
            // hazard is; a hazard that follows the value would make it one of
            // the path.
            if (hazard_drivers(in).any())
                throw InvalidInput("xVA report: a jump at default and a hazard that depends on the exposure or on "
                                   "rates are two scenarios of wrong-way risk; ask for one at a time");
            for (std::size_t i = 0; i < paths.dates(); ++i)
                if (std::abs(paths.jump->survival[i] - in.counterparty.survival(paths.times[i])) > 1e-12)
                    throw InvalidInput("xVA report: the jump at default was simulated with another survival "
                                       "curve than the counterparty's");
        }

        if (in.leverage && !in.capital)
            throw InvalidInput("xVA report: the leverage ratio reads the trades of the capital inputs, which are "
                               "missing");
        if (!std::isfinite(in.own_wrong_way_b))
            throw InvalidInput("xVA report: the bank's own wrong-way parameter must be finite");
        if (in.own_wrong_way_b != 0.0 && !in.wrong_way_everywhere)
            throw InvalidInput("xVA report: the bank's own wrong-way hazard is read by the adjustments of "
                               "wrong_way_everywhere alone; ask for them");
        if (in.own_wrong_way_b != 0.0 && paths.jump)
            throw InvalidInput("xVA report: a jump at the counterparty's default and a hazard of the bank that "
                               "depends on the exposure are two scenarios; ask for one at a time");
        if (in.wrong_way_everywhere && stressed != nullptr)
            throw InvalidInput("xVA report: wrong-way risk in every adjustment is not computed with a stressed "
                               "calibration: the hazard is solved on the current simulation, not on the stressed one");
        const bool hazard_everywhere =
            in.wrong_way_everywhere && (hazard_drivers(in).any() || in.own_wrong_way_b != 0.0);

        XvaReport report;
        // Without initial margin: what variation margin alone leaves, the
        // funding requirement, and the collateral that capital recognises.
        const ExposurePaths variation_only = netting_set_cube(paths, in, trades);
        std::optional<TwoWayMargin> margin;
        // The margin received on the stressed scenarios.
        std::optional<InitialMargin> stressed_margin;
        Real margin_scaling = 1.0;
        if (in.initial_margin)
        {
            const DynamicInitialMargin model = netting_set_margin_model(paths, in, trades, pool);
            // The factor the shares of each trade are computed with.
            margin_scaling = model.scaling();
            margin = in.margin_model == XvaInputs::MarginModel::SimmPerPath
                         ? two_way_simm(paths, in.csa->margin_period_of_risk)
                         : two_way_margin(model, paths, MarginPaths::Fitted);
            if (stressed != nullptr)
            {
                // The margin is what the counterparty posts in that state of
                // the world: the same rule, or the same fitted model, read on
                // the stressed scenarios; today's is today's.
                stressed_margin = in.margin_model == XvaInputs::MarginModel::SimmPerPath
                                      ? two_way_simm(*stressed, in.csa->margin_period_of_risk).received
                                      : model.margin(*stressed, MarginPaths::Independent);
                stressed_margin->today = margin->received.today;
            }
            const InitialMargin &received = margin->received, &posted = margin->posted();
            report.initial_margin_today = received.today;
            report.expected_initial_margin = received.expected;
            report.expected_initial_margin_error = received.expected_error;
            report.initial_margin_posted_today = posted.today;
            report.expected_initial_margin_posted = posted.expected;
            report.expected_initial_margin_posted_error = posted.expected_error;
        }
        const std::size_t N = paths.paths;
        const ExposurePaths cube =
            margin ? netting_set_cube(paths, in, trades, &margin->received, &margin->posted()) : variation_only;
        report.exposure = exposure_statistics(cube, {}, in.pfe_confidence, in.quantile_levels);
        const ExposureProfile profile = report.exposure.profile();

        pathwise_adjustments(cube, in, report.cva_independent, report.dva_independent);
        std::optional<PathwiseSurvival> wrong_way, wrong_way_grid;
        // The survival on the simulation grid, when the errors hold the
        // calibration's noise.
        std::optional<HazardCalibration> solved;
        const HazardCalibration *calibration = nullptr;
        if (hazard_drivers(in).any())
        {
            wrong_way_grid = wrong_way_survival(paths, trades, in.counterparty, hazard_drivers(in));
            wrong_way = on_dates_of(*wrong_way_grid, cube);
            if (in.hazard_noise_in_errors)
                calibration = &solved.emplace(HazardCalibration{*wrong_way_grid, paths.discount_weight, in.counterparty});
            wrong_way_adjustments(cube, in, *wrong_way, calibration, report.cva, report.dva);
        }
        else
        {
            report.cva = report.cva_independent;
            report.dva = report.dva_independent;
        }
        // With a jump at default the CVA and the trades' shares are read on
        // the close-out values of the paths that have jumped, against the
        // collateral called before.
        const ExposurePaths *closeout = nullptr, *called_on = &paths;
        ExposurePaths jumped;
        std::optional<TwoWayMargin> alive_margin;
        if (paths.jump)
        {
            closeout = &paths.jump->at_default;
            called_on = &paths.jump->alive;
            if (margin)
            {
                const DynamicInitialMargin model = netting_set_margin_model(*called_on, in, trades, pool);
                margin_scaling = model.scaling();
                alive_margin = two_way_margin(model, *called_on, MarginPaths::Fitted);
            }
            const InitialMargin *received = alive_margin ? &alive_margin->received : nullptr;
            const InitialMargin *posted = alive_margin ? &alive_margin->posted() : nullptr;
            jumped = netting_set_cube(*called_on, in, trades, received, posted, closeout);
            Estimate unused;
            pathwise_adjustments(jumped, in, report.cva, unused);
            pathwise_adjustments(netting_set_cube(*called_on, in, trades, received, posted), in, unused, report.dva);
            report.exposure_at_default = exposure_statistics(jumped, {}, in.pfe_confidence, in.quantile_levels);
        }
        const ExposurePaths &on_default_cube = paths.jump ? jumped : cube;
        const Estimate unilateral = unilateral_cva(cube, profile, in);
        report.cva_unilateral = unilateral.value;
        report.cva_unilateral_error = unilateral.error;
        const RunningCosts costs = running_costs(paths, in, trades, variation_only,
                                                 margin ? exposure_profile(variation_only) : profile,
                                                 margin ? &*margin : nullptr);
        report.fca = costs.fca.value;
        report.fca_error = costs.fca.error;
        report.fba = costs.fba.value;
        report.fba_error = costs.fba.error;
        report.fva_error = costs.fva.error;
        report.mva = costs.mva.value;
        report.mva_error = costs.mva.error;
        report.colva = costs.colva.value;
        report.colva_error = costs.colva.error;
        if (in.funding_detail)
        {
            // What running_costs() reads for the funding, and no more.
            XvaInputs open;
            open.counterparty = in.counterparty;
            open.own = in.own;
            open.borrowing_spread = in.borrowing_spread;
            open.lending_spread = in.lending_spread;
            ExposurePaths called_today;
            if (in.csa)
            {
                Csa unlagged = *in.csa;
                unlagged.margin_period_of_risk = 0.0;
                called_today = collateralise(paths, unlagged, trades);
            }
            const ExposurePaths &funded = in.csa ? called_today : variation_only;
            const RunningCosts on_the_day = running_costs(paths, open, trades, funded, exposure_profile(funded), nullptr);
            report.funding = FundingDetail{on_the_day.fca, on_the_day.fba, on_the_day.fva,
                                           recursive_fva(funded, in.csa ? netted_values(paths, trades) : std::vector<Real>{},
                                                         in.counterparty, in.own,
                                                         {in.borrowing_spread, in.lending_spread})};
        }
        if (in.collateral_choice)
            report.collateral_choice = cheapest_to_deliver_colva(paths, *in.csa, trades, in.counterparty, in.own,
                                                                 *in.collateral_choice);
        std::optional<PathCredit> credit;
        // The netting set under variation margin while the counterparty is
        // alive, its spot drifting to the jump.
        ExposurePaths variation_alive;
        if (hazard_everywhere)
        {
            credit.emplace(paths, trades, in, cube, wrong_way_grid, wrong_way);
            report.wrong_way = adjustments_on_paths(*credit, paths, in, trades, cube, variation_only,
                                                    margin ? &*margin : nullptr, report, pool);
        }
        else if (in.wrong_way_everywhere && paths.jump)
        {
            variation_alive = netting_set_cube(*called_on, in, trades);
            const RunningCosts alive = running_costs(*called_on, in, trades, variation_alive,
                                                     exposure_profile(variation_alive),
                                                     alive_margin ? &*alive_margin : nullptr);
            report.wrong_way = WrongWayAdjustments{report.cva,
                                                   report.dva,
                                                   unilateral_cva(jumped, report.exposure_at_default->profile(), in),
                                                   alive.fca,
                                                   alive.fba,
                                                   alive.fva,
                                                   alive.colva,
                                                   alive.mva,
                                                   {}};
        }
        else if (in.wrong_way_everywhere)
            report.wrong_way = WrongWayAdjustments{report.cva, report.dva, unilateral, costs.fca, costs.fba, costs.fva, costs.colva, costs.mva, {}};
        if (in.capital)
        {
            // The EAD is our exposure: the margin received lowers it.
            const auto cost = [&in](const CapitalProfile &capital)
            {
                return kva(capital.times, capital.discounted_capital, in.counterparty, in.own, in.cost_of_capital);
            };
            const bool state_before_collateral =
                in.capital->future_exposure == FutureExposure::PathByPath && in.csa.has_value();
            const auto inputs_on = [&](const ExposurePaths &simulated)
            {
                CapitalInputs c = *in.capital;
                if (state_before_collateral && c.value_before_collateral.empty())
                    c.value_before_collateral = netted_values(simulated, trades);
                return on_dates(std::move(c), paths.times, variation_only.times, N);
            };
            std::optional<CapitalCase> current;
            current.emplace(CapitalCase{variation_only, inputs_on(paths), margin ? &margin->received : nullptr});
            CapitalCosts capital;
            if (credit)
            {
                // The capital of each scenario, or its expected profile, held
                // as long as both parties live on that path.
                const std::size_t n = variation_only.dates();
                const Real rate = in.cost_of_capital;
                CostOnPaths on_paths;
                on_paths.value = [&credit, n, rate](const std::vector<Real> &k, std::size_t first, std::size_t count)
                {
                    return mean_of(credit->running([&k, n](std::size_t p, std::size_t i)
                                                   { return k[p * n + i]; },
                                                   rate, first, count))
                        .value;
                };
                on_paths.noise = [&credit, n, rate](const std::vector<Real> &k)
                {
                    return credit->running_noise([&k, n](std::size_t p, std::size_t i)
                                                 { return k[p * n + i]; },
                                                 rate);
                };
                current->inputs.keep_paths = true;
                capital = capital_costs(*current, nullptr, cost, pool, &on_paths);
                report.wrong_way->kva = capital.on_paths;
            }
            else if (stressed == nullptr)
                capital = capital_costs(*current, nullptr, cost, pool);
            else
            {
                ExposurePaths variation_stressed = netting_set_cube(*stressed, in, trades);
                variation_stressed.trade_values_today = variation_only.trade_values_today;
                const CapitalCase other{variation_stressed, inputs_on(*stressed),
                                        stressed_margin ? &*stressed_margin : nullptr};
                capital = capital_costs(*current, &other, cost, pool);
            }
            if (report.wrong_way && paths.jump)
            {
                current.reset(); // its copy of the options' paths
                CapitalInputs c = *in.capital;
                for (std::size_t j = 0; j < c.option_underlying.size() && j < trades.size(); ++j)
                {
                    // The option's own moneyness drifts with its spot.
                    if (trades[j] >= paths.jump->underlying_factor.size() || !c.option_underlying[j])
                        continue;
                    const std::vector<Real> &factor = paths.jump->underlying_factor[trades[j]];
                    std::vector<Real> &values = c.option_underlying[j]->values;
                    for (std::size_t at = 0; !factor.empty() && at < values.size(); ++at)
                        values[at] *= factor[at % factor.size()];
                }
                if (state_before_collateral)
                    c.value_before_collateral = netted_values(*called_on, trades);
                const CapitalCase alive{variation_alive, on_dates(std::move(c), paths.times, variation_alive.times, N),
                                        alive_margin ? &alive_margin->received : nullptr};
                report.wrong_way->kva = capital_costs(alive, nullptr, cost, pool).cost;
            }
            else if (report.wrong_way && !credit)
                report.wrong_way->kva = capital.cost;
            report.capital = std::move(capital.profile);
            report.kva = capital.cost.value;
            report.kva_error = capital.cost.error;
            if (stressed != nullptr || in.capital->future_exposure == FutureExposure::PathByPath)
                report.capital_comparison = std::move(capital.comparison);
        }

        if (in.leverage)
        {
            const ExposurePaths on_the_day = in.csa ? cash_margined(paths, *in.csa, trades) : variation_only;
            report.leverage = projected_leverage(
                on_the_day, on_dates(*in.capital, paths.times, on_the_day.times, N), *in.leverage,
                running_cost_weights(on_the_day.times, in.counterparty, in.own, in.cost_of_capital));
        }

        report.cva_rule_of_thumb = cva_rule_of_thumb(report.exposure, in);

        // Euler allocation of the uncollateralised CVA: the trade's
        // contribution to EE*, integrated against the same default weights --
        // under wrong-way risk each path's own, held fixed
        // (TradeContribution::marginal_cva).
        std::vector<Real> marginal(trades.size(), std::numeric_limits<Real>::quiet_NaN());
        std::vector<Real> marginal_error(trades.size(), std::numeric_limits<Real>::quiet_NaN());
        if (!in.csa && !wrong_way)
        {
            const ExposurePaths &valued = closeout != nullptr ? *closeout : paths;
            const ExposureStatistics by_trade = exposure_statistics(valued, trades, in.pfe_confidence);
            const std::vector<Real> weights = first_to_default_weights(by_trade.times, in.counterparty, in.own);
            for (std::size_t j = 0; j < trades.size(); ++j)
            {
                Real sum = 0.0;
                for (std::size_t i = 0; i < weights.size(); ++i)
                    sum += by_trade.discounted_ee_contributions[j][i] * weights[i];
                marginal[j] = -in.lgd_counterparty * sum;
            }
            // Its error from the share of each path, -LGD Σ_i w_i D v_j
            // 1{V > 0}: the cube without a CSA is the trades summed.
            const std::size_t n = cube.dates();
            const std::vector<Real> &netted = on_default_cube.trade_values[0];
            std::vector<Real> share(N);
            for (std::size_t j = 0; j < trades.size(); ++j)
            {
                const std::vector<Real> &values = valued.trade_values[trades[j]];
                for (std::size_t p = 0; p < N; ++p)
                {
                    Real sum = 0.0;
                    for (std::size_t i = 0; i < n; ++i)
                        if (netted[p * n + i] > 0.0)
                            sum += weights[i] * (paths.discount_weight[p * n + i] * values[p * n + i]);
                    share[p] = -in.lgd_counterparty * sum;
                }
                marginal_error[j] = mean_of(share).error;
            }
        }
        else if (!in.csa)
        {
            const std::size_t n = cube.dates();
            const std::vector<Real> &netted = cube.trade_values[0];
            const std::vector<Real> own_before = OwnSurvival(cube.times, in.own).before;
            std::vector<Real> share(N);
            for (std::size_t j = 0; j < trades.size(); ++j)
            {
                const std::vector<Real> &values = paths.trade_values[trades[j]];
                // -LGD_C S_I(t_{r-1}) <D v_j 1{V > 0}>_r.
                const auto on_default = [&](std::size_t p, std::size_t r)
                {
                    return -in.lgd_counterparty * own_before[r] *
                           period_mean(r, [&](std::size_t k)
                                       {
                                           const std::size_t c = p * n + k;
                                           return netted[c] > 0.0 ? paths.discount_weight[c] * values[c] : 0.0; });
                };
                for (std::size_t p = 0; p < N; ++p)
                {
                    Real sum = 0.0;
                    for (std::size_t r = 0; r < n; ++r)
                        sum += on_default(p, r) * (wrong_way->before(p, r) - wrong_way->survival[p * n + r]);
                    share[p] = sum;
                }
                const Estimate conditional = mean_of(share);
                marginal[j] = conditional.value;
                marginal_error[j] =
                    calibration == nullptr
                        ? conditional.error
                        : error_with_noise(share, hazard_noise(*calibration, cube,
                                                               [&](std::size_t p, std::size_t r)
                                                               { return std::pair{on_default(p, r), 0.0}; }));
            }
        }

        // 2K independent netting sets: task 2j is trade j alone, task 2j + 1
        // the netting set without it. Each writes its own slot. Of two
        // trades, each one alone is the netting set without the other: task
        // 2j fills both slots and task 2j + 1 has nothing left to do (#154 B4).
        // The incremental CVA's error is that of the paired difference,
        // path by path, against the netting set's own CVA of each path.
        const std::vector<Real> all = cva_of_each_path(on_default_cube, in, wrong_way ? &*wrong_way : nullptr, calibration);
        // A hazard the trades do not enter is the same for every subset.
        const PathwiseSurvival *shared = in.wrong_way_b == 0.0 && wrong_way_grid ? &*wrong_way_grid : nullptr;
        const std::size_t K = trades.size();
        const auto increment_error = [&all, N](std::vector<Real> rest)
        {
            for (std::size_t p = 0; p < N; ++p)
                rest[p] = all[p] - rest[p];
            return mean_of(rest).error;
        };
        std::vector<Real> standalone(K, 0.0), without(K, 0.0), standalone_error(K, 0.0),
            incremental_error(K, 0.0);
        run_in_chunks(pool, 2 * K, 1,
                      [&](std::size_t begin, std::size_t end)
                      {
                          for (std::size_t task = begin; task < end; ++task)
                          {
                              const std::size_t j = task / 2;
                              if (task % 2 == 0)
                              {
                                  const SubsetCva alone = bilateral_cva(*called_on, in, {trades[j]}, margin_scaling, closeout, shared);
                                  standalone[j] = alone.value;
                                  standalone_error[j] = mean_of(alone.paths).error;
                                  if (K == 2)
                                  {
                                      without[1 - j] = alone.value;
                                      incremental_error[1 - j] = increment_error(alone.paths);
                                  }
                                  continue;
                              }
                              if (K == 2)
                                  continue;
                              std::vector<std::size_t> others = trades;
                              others.erase(others.begin() + static_cast<std::ptrdiff_t>(j));
                              // Without its only trade the set keeps its CSA: an
                              // independent amount the bank posted is an exposure
                              // the trade did not bring (#903).
                              const bool empty = others.empty();
                              if (empty && !(in.csa && in.csa->independent_amount < 0.0))
                              {
                                  incremental_error[j] = mean_of(all).error;
                                  continue;
                              }
                              // No trade left, nothing a jump at default moves.
                              SubsetCva rest =
                                  empty ? bilateral_cva(without_trades(*called_on), in, {0}, margin_scaling, nullptr, shared)
                                        : bilateral_cva(*called_on, in, others, margin_scaling, closeout, shared);
                              without[j] = rest.value;
                              incremental_error[j] = increment_error(std::move(rest.paths));
                          }
                      });
        for (std::size_t j = 0; j < K; ++j)
        {
            TradeContribution c;
            c.trade = trades[j];
            c.standalone_cva = standalone[j];
            c.incremental_cva = report.cva.value - without[j];
            c.marginal_cva = marginal[j];
            c.standalone_cva_error = standalone_error[j];
            c.incremental_cva_error = incremental_error[j];
            c.marginal_cva_error = marginal_error[j];
            report.contributions.push_back(c);
        }
        return report;
    }

    ExposureStatistics historical_exposure(const ExposurePaths &pricing, const ExposurePaths &real_world,
                                           const XvaInputs &in, ThreadPool *pool)
    {
        if (pricing.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("historical exposure: the margin model is fitted on a risk-neutral "
                               "simulation; the first cube ran under the historical measure");
        if (real_world.measure != ExposureMeasure::Historical)
            throw InvalidInput("historical exposure: the scenarios must be drawn under the historical "
                               "measure");
        if (real_world.times != pricing.times || real_world.trades() != pricing.trades())
            throw InvalidInput("historical exposure: both simulations must have the same grid and "
                               "the same trades");
        if (in.initial_margin && !in.csa)
            throw InvalidInput("historical exposure: initial margin needs a collateral agreement");
        std::vector<std::size_t> trades = in.trades;
        if (trades.empty())
        {
            trades.resize(real_world.trades());
            std::iota(trades.begin(), trades.end(), std::size_t{0});
        }
        if (!in.initial_margin)
            return exposure_statistics(netting_set_cube(real_world, in, trades), {}, in.pfe_confidence,
                                       in.quantile_levels);
        // The margin is a function of the netting set's value at the lagged
        // date, fitted where the model prices; a historical scenario reaches
        // values the pricing paths cover, and the function is read there.
        const DynamicInitialMargin model = netting_set_margin_model(pricing, in, trades, pool);
        const TwoWayMargin margin = two_way_margin(model, real_world, MarginPaths::Independent);
        return exposure_statistics(netting_set_cube(real_world, in, trades, &margin.received, &margin.posted()), {}, in.pfe_confidence,
                                   in.quantile_levels);
    }

} // namespace quantModeling
