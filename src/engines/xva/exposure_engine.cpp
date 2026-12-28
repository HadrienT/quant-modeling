#include "quantModeling/engines/xva/exposure_engine.hpp"

#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/gpu/exposure.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/simm_market_rates.hpp"
#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/accumulators.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <numeric>
#include <string>
#include <tuple>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        /// Paths per task. Fixed, so that the split never depends on the
        /// number of threads (the results would not either way: every path
        /// writes its own row).
        constexpr std::size_t kChunk = 256;

        /// The trades of `trades` netted without collateral: their values
        /// summed in that order, path by path.
        ExposurePaths summed(const ExposurePaths &cube, const std::vector<std::size_t> &trades)
        {
            ExposurePaths out;
            out.paths = cube.paths;
            out.measure = cube.measure;
            out.times = cube.times;
            out.discount = cube.discount;
            out.discount_weight = cube.discount_weight;
            out.trade_values.assign(1, std::vector<Real>(cube.paths * cube.dates(), 0.0));
            Real value_today = 0.0;
            for (const std::size_t k : trades)
            {
                value_today += cube.trade_values_today[k];
                const std::vector<Real> &values = cube.trade_values[k];
                for (std::size_t j = 0; j < values.size(); ++j)
                    out.trade_values[0][j] += values[j];
            }
            out.trade_values_today = {value_today};
            return out;
        }

        /// Per path: Σ_r a_r D max(V, 0) over the reporting dates of `netted`.
        std::vector<Real> positive_sums(const ExposurePaths &netted, const std::vector<Real> &a)
        {
            const std::size_t m = netted.dates();
            std::vector<Real> out(netted.paths, 0.0);
            for (std::size_t p = 0; p < netted.paths; ++p)
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real v = netted.discount_weight[p * m + r] * netted.trade_values[0][p * m + r];
                    if (v > 0.0)
                        out[p] += a[r] * v;
                }
            return out;
        }

        Estimate mean_of(const std::vector<Real> &x)
        {
            WelfordAccumulator acc;
            for (const Real v : x)
                acc.add(v);
            return {acc.mean, acc.std_error()};
        }

        /**
         * Per path, the two wrong-way sums of NettingSetWrongWay over the
         * reporting dates of `netted`, the survival `q` on the grid of the
         * cube (the reporting dates are some of its dates):
         *
         *   Σ_r α_r <D max(V, 0)>_r (q_{r-1} - q_r)   and   Σ_r β_r <D min(V, 0)>_r q_{r-1},
         *
         * <.>_r the mean over period r (period_mean(), risk/xva.hpp).
         */
        std::pair<std::vector<Real>, std::vector<Real>> wrong_way_sums(const ExposurePaths &netted,
                                                                       const PathwiseSurvival &q,
                                                                       const std::vector<Real> &alpha,
                                                                       const std::vector<Real> &beta)
        {
            const std::size_t m = netted.dates(), n = q.dates();
            std::vector<std::size_t> at(m);
            std::size_t i = 0;
            for (std::size_t r = 0; r < m; ++r)
            {
                while (i < n && q.times[i] < netted.times[r] - kTimeEps)
                    ++i;
                if (i == n || std::abs(q.times[i] - netted.times[r]) > kTimeEps)
                    throw InvalidInput("exposure engine: a reporting date is not on the simulation grid");
                at[r] = i;
            }
            std::vector<Real> positive(netted.paths, 0.0), negative(netted.paths, 0.0);
            for (std::size_t p = 0; p < netted.paths; ++p)
            {
                Real before = 1.0;
                const auto exposure = [&netted, p, m](std::size_t k)
                { return netted.discount_weight[p * m + k] * netted.trade_values[0][p * m + k]; };
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real now = q.survival[p * n + at[r]];
                    positive[p] += alpha[r] * period_mean(r, [&](std::size_t k)
                                                          { return std::max(exposure(k), 0.0); }) *
                                   (before - now);
                    negative[p] += beta[r] * period_mean(r, [&](std::size_t k)
                                                         { return std::min(exposure(k), 0.0); }) *
                                   before;
                    before = now;
                }
            }
            return {std::move(positive), std::move(negative)};
        }

        /// A subset's per-path sums and, under wrong-way risk, what the
        /// calibration of its a(t) adds to each (empty: nothing).
        struct PathSums
        {
            std::vector<Real> x, noise;
        };

        /// The mean of x, and the error of the mean of x + noise.
        Estimate mean_of(const PathSums &s)
        {
            Estimate e = mean_of(s.x);
            if (!s.noise.empty())
            {
                WelfordAccumulator acc;
                for (std::size_t p = 0; p < s.x.size(); ++p)
                    acc.add(s.x[p] + s.noise[p]);
                e.error = acc.std_error();
            }
            return e;
        }

        /// The calibration's noise in the two wrong-way sums of `netted`:
        /// what wrong_way_calibration_noise() gives the α sum (`positive`)
        /// or the β sum.
        std::vector<Real> wrong_way_noise(const ExposurePaths &netted, const HazardCalibration &full,
                                          const std::vector<Real> &weights,
                                          bool positive)
        {
            const std::size_t m = netted.dates();
            return wrong_way_calibration_noise(
                full, netted.times,
                [&](std::size_t p, std::size_t r)
                {
                    const Real v = period_mean(r, [&](std::size_t k)
                                               {
                                                   const Real e = netted.discount_weight[p * m + k] * netted.trade_values[0][p * m + k];
                                                   return positive ? std::max(e, 0.0) : std::min(e, 0.0); });
                    return positive ? std::pair{weights[r] * v, 0.0} : std::pair{0.0, weights[r] * v};
                });
        }

        /// The trades' contributions on the CPU, from the cube: the
        /// reference the device's reduction is tested against (lot G1).
        /// `netted` is the netting set; `positive(paths, trades, netted)`
        /// the positive per-path sums of a subset of `paths` netted alone
        /// (the CVA weights', or the wrong-way ones with the subset's own
        /// hazard and its calibration's noise).
        template <class Positive>
        std::vector<TradeContribution> cpu_contributions(const ExposurePaths &cube, const NettingSetRequest &request,
                                                         const std::vector<std::size_t> &set,
                                                         const ExposurePaths &netted, const std::vector<Real> &a,
                                                         const Positive &positive)
        {
            const auto net = [&](const ExposurePaths &paths, const std::vector<std::size_t> &trades)
            {
                return request.csa ? collateralise(paths, *request.csa, trades, request.collateral)
                                   : summed(paths, trades);
            };
            const PathSums all = positive(cube, set, netted);
            std::vector<TradeContribution> out;
            for (std::size_t j = 0; j < set.size(); ++j)
            {
                TradeContribution c;
                c.trade = set[j];
                const Estimate alone = mean_of(positive(cube, {set[j]}, net(cube, {set[j]})));
                c.standalone_cva = alone.value;
                c.standalone_cva_error = alone.error;
                std::vector<std::size_t> others = set;
                others.erase(others.begin() + static_cast<std::ptrdiff_t>(j));
                PathSums increment = all;
                // Without its only trade the set keeps its CSA: an independent
                // amount the bank posted is an exposure the trade did not
                // bring (#903).
                const bool empty = others.empty();
                if (!empty || (request.csa && request.csa->independent_amount < 0.0))
                {
                    const ExposurePaths nothing = empty ? without_trades(cube) : ExposurePaths{};
                    const ExposurePaths &paths = empty ? nothing : cube;
                    if (empty)
                        others = {0};
                    const PathSums without = positive(paths, others, net(paths, others));
                    for (std::size_t p = 0; p < increment.x.size(); ++p)
                        increment.x[p] -= without.x[p];
                    for (std::size_t p = 0; p < increment.noise.size(); ++p)
                        increment.noise[p] -= without.noise[p];
                }
                const Estimate incremental = mean_of(increment);
                c.incremental_cva = incremental.value;
                c.incremental_cva_error = incremental.error;
                c.marginal_cva = std::numeric_limits<Real>::quiet_NaN();
                // No Euler share under a CSA, as in xva_report(); under
                // wrong-way risk the caller fills it.
                if (!request.csa && !request.wrong_way)
                {
                    // Euler: D v_j where the netting set's value is positive.
                    const std::size_t n = netted.dates();
                    const std::vector<Real> &values = cube.trade_values[set[j]];
                    std::vector<Real> share(netted.paths, 0.0);
                    for (std::size_t p = 0; p < netted.paths; ++p)
                        for (std::size_t i = 0; i < n; ++i)
                            if (netted.trade_values[0][p * n + i] > 0.0)
                                share[p] += a[i] * (netted.discount_weight[p * n + i] * values[p * n + i]);
                    const Estimate marginal = mean_of(share);
                    c.marginal_cva = marginal.value;
                    c.marginal_cva_error = marginal.error;
                }
                out.push_back(c);
            }
            return out;
        }

        /**
         * The Euler share of each trade under wrong-way risk, without a CSA
         * (#781), as xva_report() computes it: per path
         *
         *   Σ_r α_r <D v_j 1{V > 0}>_r (q_{r-1} - q_r),
         *
         * q the netting set's own survival held, so that the shares add up to
         * the α sum path by path; its error holds the noise of that survival's
         * calibration when `noisy`.
         */
        void wrong_way_euler(const ExposurePaths &cube, const std::vector<std::size_t> &set,
                             const ExposurePaths &netted, const PathwiseSurvival &q, const NettingSetWrongWay &ww,
                             const std::vector<Real> &alpha, bool noisy, std::vector<TradeContribution> &rows)
        {
            const std::size_t m = netted.dates(), n = cube.dates(), N = netted.paths;
            // The grid date of each reporting date: the cube's own grid.
            std::vector<std::size_t> at(m);
            std::size_t i = 0;
            for (std::size_t r = 0; r < m; ++r)
            {
                while (i < n && cube.times[i] < netted.times[r] - kTimeEps)
                    ++i;
                if (i == n || std::abs(cube.times[i] - netted.times[r]) > kTimeEps)
                    throw InvalidInput("exposure engine: a reporting date is not on the simulation grid");
                at[r] = i;
            }
            for (std::size_t j = 0; j < set.size(); ++j)
            {
                const std::vector<Real> &values = cube.trade_values[set[j]];
                // α_r <D v_j 1{V > 0}>_r of path p.
                const auto on_default = [&](std::size_t p, std::size_t r)
                {
                    return alpha[r] * period_mean(r, [&](std::size_t k)
                                                  {
                                                      const std::size_t c = p * m + k;
                                                      return netted.trade_values[0][c] > 0.0
                                                                 ? netted.discount_weight[c] * values[p * n + at[k]]
                                                                 : 0.0; });
                };
                PathSums share;
                share.x.assign(N, 0.0);
                for (std::size_t p = 0; p < N; ++p)
                {
                    Real before = 1.0;
                    for (std::size_t r = 0; r < m; ++r)
                    {
                        const Real now = q.survival[p * n + at[r]];
                        share.x[p] += on_default(p, r) * (before - now);
                        before = now;
                    }
                }
                if (noisy)
                    share.noise = wrong_way_calibration_noise({q, cube.discount_weight, ww.counterparty}, netted.times,
                                                              [&](std::size_t p, std::size_t r)
                                                              { return std::pair{on_default(p, r), 0.0}; });
                const Estimate e = mean_of(share);
                rows[j].marginal_cva = e.value;
                rows[j].marginal_cva_error = e.error;
            }
        }

        /**
         * The regression margin's fit noise (#154 P1): the model was fitted on
         * a pilot drawn apart from the run (fit_initial_margin), so the noise
         * of its coefficients is independent of the run's paths and adds to
         * the dispersion over them, date by date and in the margin sum.
         */
        void add_fit_noise(const DynamicInitialMargin &model, const std::vector<Real> &on_margin,
                           NettingSetExposure &result)
        {
            const std::vector<Real> noise = model.fit_variance_by_date();
            std::vector<Real> &error = result.discounted_expected_initial_margin_error;
            for (std::size_t r = 0; r < error.size() && r < noise.size(); ++r)
                error[r] = std::sqrt(error[r] * error[r] + noise[r]);
            if (!on_margin.empty())
                result.weighted_margin.error = std::sqrt(result.weighted_margin.error * result.weighted_margin.error +
                                                         model.posted().fit_variance(on_margin));
        }

        /// The discount factors simm::to_market_rates() reads at one date, as
        /// functions of the state: P(t, t + tenor | x) = at_zero exp(-G x).
        class MarketRateCurve
        {
          public:
            MarketRateCurve(const HullWhiteCurveModel &model, const simm::MarginTable &table, Time t)
            {
                for (std::size_t j = 0; j < simm::market_rate_points; ++j)
                {
                    const Time T = t + simm::market_rate_tenor(table, j);
                    at_zero_[j] = model.zcb(t, T, 0.0);
                    G_[j] = model.G(t, T);
                }
            }

            void to_market_rates(const simm::MarginTable &table, Real x, simm::Sensitivities &s) const
            {
                std::array<Real, simm::market_rate_points> discount;
                for (std::size_t j = 0; j < discount.size(); ++j)
                    discount[j] = at_zero_[j] * std::exp(-G_[j] * x);
                simm::to_market_rates(table, discount.data(), s.delta.data());
            }

          private:
            std::array<Real, simm::market_rate_points> at_zero_{}, G_{};
        };

        /// SIMM from the exposures the trades report at time t and state x; to
        /// market rates when `curve` is given.
        simm::TwoSidedMargin margin_of(const simm::MarginTable &table, const std::vector<BondExposure> &bonds,
                                       const std::vector<VolExposure> &vols, Time t, const MarketRateCurve *curve,
                                       Real x)
        {
            simm::Sensitivities s;
            for (const BondExposure &b : bonds)
                if (b.maturity > t)
                    simm::add_bond(table, s, b.maturity - t, b.amount);
            for (const VolExposure &v : vols)
                if (v.expiry > t)
                    simm::add_vega(table, s, v.expiry - t, v.vega_times_vol);
            if (curve != nullptr)
                curve->to_market_rates(table, x, s);
            return simm::two_sided_interest_rate_margin(s, table);
        }

        /// What each trade reports is for one unit of it.
        void scale(std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols, std::size_t from_bond,
                   std::size_t from_vol, Real quantity)
        {
            for (std::size_t j = from_bond; j < bonds.size(); ++j)
                bonds[j].amount *= quantity;
            for (std::size_t j = from_vol; j < vols.size(); ++j)
                vols[j].vega_times_vol *= quantity;
        }

        std::vector<Time> sorted_unique(std::vector<Time> dates)
        {
            std::sort(dates.begin(), dates.end());
            std::vector<Time> unique;
            for (const Time t : dates)
                if (unique.empty() || t - unique.back() > kTimeEps)
                    unique.push_back(t);
            return unique;
        }

        /// Adds to `grid` the dates it does not hold yet. Its own stay to the
        /// bit: e + MPoR - MPoR must not replace the payment date e.
        void merge_dates(std::vector<Time> &grid, std::vector<Time> added)
        {
            added.erase(std::remove_if(added.begin(), added.end(),
                                       [&grid](Time t)
                                       {
                                           const auto it = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
                                           return it != grid.end() && *it <= t + kTimeEps;
                                       }),
                        added.end());
            grid.insert(grid.end(), added.begin(), added.end());
            grid = sorted_unique(std::move(grid));
        }

        /**
         * The dates that bound the jumps of the exposure (#886). At an event
         * e the value drops by what is paid, so the grid needs a date just
         * before e. Under a CSA the collateral still reflects the value
         * before the payment until e + MPoR (Andersen, Pykhtin & Sokol
         * 2017): the exposure is another one on [e, e + MPoR), and the
         * initial margin set before the payment stands until e + MPoR
         * included. The grid needs a date on either side of that end too.
         *
         * A date of the grid closer than a day to the one wanted, on the same
         * side of the jump, does its work: trades with daily events do not
         * have their grid multiplied.
         */
        void add_jump_dates(std::vector<Time> &grid, const std::vector<Time> &events, Time mpor)
        {
            const Time day = mpor > kTimeEps ? std::min(1.0 / 365.0, 0.5 * mpor) : 1.0 / 365.0;
            const Time horizon = grid.back();
            std::vector<Time> added;
            // Any date of the grid strictly inside (from, until).
            const auto covered = [&grid](Time from, Time until)
            {
                const auto it = std::upper_bound(grid.begin(), grid.end(), from + kTimeEps);
                return it != grid.end() && *it < until - kTimeEps;
            };
            const auto before = [&](Time jump)
            {
                if (jump - day > kTimeEps && jump - day < horizon && !covered(jump - 2.0 * day, jump))
                    added.push_back(jump - day);
            };
            for (const Time e : events)
            {
                before(e);
                if (mpor <= kTimeEps)
                    continue;
                before(e + mpor);
                if (e + mpor + 0.5 * day < horizon && !covered(e + mpor, e + mpor + day))
                    added.push_back(e + mpor + 0.5 * day);
            }
            merge_dates(grid, std::move(added));
        }
    } // namespace

    std::vector<Time> exposure_grid(Time horizon, const std::vector<Time> &event_times,
                                    const ExposureGridSettings &settings,
                                    const std::vector<Time> &shape_times)
    {
        if (!(horizon > kTimeEps) || !std::isfinite(horizon))
            throw InvalidInput("exposure grid: the horizon must be finite and > 0");
        if (!(settings.weekly_until >= 0.0) || !(settings.monthly_until >= settings.weekly_until))
            throw InvalidInput("exposure grid: need 0 <= weekly_until <= monthly_until");
        if (!(settings.margin_period_of_risk >= 0.0))
            throw InvalidInput("exposure grid: the margin period of risk must be >= 0");

        std::vector<Time> times;
        const auto add_regular = [&](Real steps_per_year, Time from, Time until)
        {
            const Time end = std::min(until, horizon);
            for (long k = 1;; ++k)
            {
                const Time t = static_cast<Real>(k) / steps_per_year;
                if (t > end + kTimeEps)
                    break;
                // `from` itself is kept: without it the step across the
                // boundary would be longer than either regime allows.
                if (t > from - kTimeEps)
                    times.push_back(t);
            }
        };
        add_regular(52.0, 0.0, settings.weekly_until);
        add_regular(12.0, settings.weekly_until, settings.monthly_until);
        add_regular(4.0, settings.monthly_until, horizon);
        std::vector<Time> events;
        for (const Time t : event_times)
            if (t > kTimeEps && t <= horizon + kTimeEps)
                events.push_back(std::min(t, horizon));
        times.insert(times.end(), events.begin(), events.end());
        for (const Time t : shape_times)
            if (t > kTimeEps && t < horizon)
                times.push_back(t);
        times.push_back(horizon);

        std::vector<Time> grid = sorted_unique(std::move(times));
        add_jump_dates(grid, sorted_unique(std::move(events)), settings.margin_period_of_risk);
        if (settings.margin_period_of_risk > kTimeEps)
        {
            std::vector<Time> lagged;
            for (const Time t : grid)
                if (t - settings.margin_period_of_risk > kTimeEps)
                    lagged.push_back(t - settings.margin_period_of_risk);
            merge_dates(grid, std::move(lagged));
        }
        return grid;
    }

    HullWhiteExposureEngine::HullWhiteExposureEngine(const HullWhiteCurveModel &model)
        : model_(model)
    {
    }

    std::size_t HullWhiteExposureEngine::add(const Instrument &instrument, Real quantity)
    {
        return add(make_hull_white_future_value(instrument, model_), quantity);
    }

    std::size_t HullWhiteExposureEngine::add(std::unique_ptr<FutureValue> trade, Real quantity)
    {
        if (!trade)
            throw InvalidInput("exposure engine: null trade");
        if (!std::isfinite(quantity))
            throw InvalidInput("exposure engine: the quantity must be finite");
        trades_.push_back({std::move(trade), quantity});
        bound_.clear();
        return trades_.size() - 1;
    }

    std::vector<Time> HullWhiteExposureEngine::grid(const ExposureGridSettings &settings) const
    {
        if (trades_.empty())
            throw InvalidInput("exposure engine: no trade");
        Time horizon = 0.0;
        std::vector<Time> events;
        for (const Trade &trade : trades_)
        {
            horizon = std::max(horizon, trade.value->maturity());
            const std::vector<Time> times = trade.value->event_times();
            events.insert(events.end(), times.begin(), times.end());
        }
        return exposure_grid(horizon, events, settings);
    }

    HullWhiteExposureEngine::Dynamics HullWhiteExposureEngine::prepare(
        const ExposureSimulationSettings &settings, ExposurePaths &out)
    {
        if (settings.paths == 0)
            throw InvalidInput("exposure engine: at least one path is required");
        out.times = grid(settings.grid);
        out.paths = settings.paths;
        const std::size_t n = out.times.size();

        // Binding forgets the regressions: once per grid.
        if (bound_ != out.times)
        {
            fitted_.reset();
            bound_.clear();
            for (Trade &trade : trades_)
                trade.value->bind(out.times);
            bound_ = out.times;
        }

        // Exact transitions of x under the T*-forward measure, and the
        // discount weight P(0, T*) / P(t, T* | x) = P(0, t) exp(G x + G² y / 2),
        // G = G(t, T*).
        const Time horizon = out.times.back();
        // f(0, t), today's instantaneous forward rate: the slope of -ln P(0, ·).
        const auto forward = [this](Time t)
        {
            constexpr Time h = 1e-4;
            const Time lo = std::max(t - h, 0.0), hi = t + h;
            const Real f =
                std::log(model_.discount().discount(lo) / model_.discount().discount(hi)) / (hi - lo);
            // A curve whose discount factor jumps (held flat before its first
            // pillar, for instance) has no forward rate there: the short rate
            // would start from thousands of percent.
            if (!std::isfinite(f) || std::abs(f) > 1.0)
                throw InvalidInput(
                    "exposure engine: the discount curve has no finite forward rate at t=" +
                    std::to_string(t) +
                    " (a jump in the discount factor); build it with a flat-forward extrapolation");
            return f;
        };
        if (settings.jump_at_default)
            throw InvalidInput("exposure engine: a jump at default moves an exchange rate or a share, and a "
                               "netting set in one currency holds neither");
        if (settings.historical)
        {
            settings.historical->validate();
            out.measure = ExposureMeasure::Historical;
        }
        // The pricing measure's transitions: those of the main simulation
        // unless it is historical, and always those of the pilot.
        Dynamics dynamics;
        std::vector<Real> &q_decay = dynamics.pricing.decay, &q_drift = dynamics.pricing.drift,
                          &q_sd = dynamics.pricing.sd, &q_scale = dynamics.pricing.weight_scale,
                          &q_G = dynamics.pricing.weight_G;
        for (std::vector<Real> *v : {&q_decay, &q_drift, &q_sd, &q_scale, &q_G})
            v->resize(n);
        Time previous = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time t = out.times[i];
            const auto tr = model_.transition(previous, t, horizon);
            q_decay[i] = tr.decay;
            q_drift[i] = tr.drift;
            q_sd[i] = std::sqrt(tr.variance);
            q_G[i] = model_.G(t, horizon);
            q_scale[i] = model_.discount().discount(t) * std::exp(0.5 * q_G[i] * q_G[i] * model_.y(t));
            previous = t;
        }
        dynamics.main = dynamics.pricing;
        std::vector<Real> &decay = dynamics.main.decay, &drift = dynamics.main.drift,
                          &sd = dynamics.main.sd, &weight_scale = dynamics.main.weight_scale,
                          &weight_G = dynamics.main.weight_G;
        previous = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time t = out.times[i];
            if (settings.historical)
            {
                // The short rate is an Ornstein-Uhlenbeck process under the
                // historical measure, with an exact Gaussian transition:
                //   r(t) = θ + (r(s) - θ) b + σ sqrt((1 - b²) / (2a)) Z,
                //   b = exp(-a (t - s)).
                // The model's state is x = r - f(0, ·), so
                //   x(t) = b x(s) + [b f(0, s) + θ (1 - b) - f(0, t)] + ...
                // and x(0) = 0: the rate starts from today's short rate.
                const HistoricalRateDynamics &h = *settings.historical;
                const Real b = std::exp(-h.mean_reversion * (t - previous));
                decay[i] = b;
                drift[i] = b * forward(previous) + h.long_run_rate * (1.0 - b) - forward(t);
                sd[i] = h.sigma * std::sqrt((1.0 - b * b) / (2.0 * h.mean_reversion));
                // Equally likely paths, nothing discounted.
                out.discount.push_back(1.0);
                weight_G[i] = 0.0;
                weight_scale[i] = 1.0;
            }
            else
            {
                out.discount.push_back(model_.discount().discount(t));
            }
            previous = t;
        }
        return dynamics;
    }

    bool HullWhiteExposureEngine::device_can_run(const ExposureSimulationSettings &settings, bool simm,
                                                 std::string &note) const
    {
        if (settings.device == ComputeDevice::Cpu)
            return false;
        std::string why;
        if (gpu::device_count() == 0)
            why = gpu::compiled_with_cuda()
                      ? "this server has no usable CUDA device"
                      : "the pricing library was built without the CUDA backend";
        else
        {
            for (std::size_t k = 0; k < trades_.size() && why.empty(); ++k)
                if (!trades_[k].value->has_program())
                    why = "trade " + std::to_string(k) +
                          " is valued by regression on cash flows only the CPU can replay";
                else if (simm && !trades_[k].value->has_sensitivity_program())
                    why = "the sensitivities of trade " + std::to_string(k) + " on each path are computed on the CPU";
            if (why.empty() && simm && settings.simm_rates == SimmRates::Market)
                why = "SIMM to market rates is computed on the CPU";
        }
        if (why.empty())
            return true;
        if (settings.device == ComputeDevice::Gpu)
        {
            if (gpu::device_count() == 0)
                throw gpu::GpuUnavailable("exposure engine: GPU requested, but " + why);
            throw InvalidInput("exposure engine: GPU requested, but " + why);
        }
        note = why;
        return false;
    }

    xva::ExposureProgram HullWhiteExposureEngine::compiled() const
    {
        xva::ExposureProgram program;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            if (!trades_[k].value->compile(program))
                throw InvalidInput("exposure engine: trade " + std::to_string(k) + " did not compile");
            program.trades.back().quantity = trades_[k].quantity;
        }
        return program;
    }

    std::size_t HullWhiteExposureEngine::pilot_paths(const ExposureSimulationSettings &settings)
    {
        return settings.pilot_paths > 0
                   ? settings.pilot_paths
                   : std::clamp<std::size_t>(4 * settings.paths, 20000, 200000);
    }

    PilotPaths HullWhiteExposureEngine::draw_pilot(const ExposureSimulationSettings &settings,
                                                   const Dynamics &dynamics,
                                                   const std::vector<Time> &times, std::size_t paths)
    {
        const std::vector<Real> &q_decay = dynamics.pricing.decay, &q_drift = dynamics.pricing.drift,
                                &q_sd = dynamics.pricing.sd, &q_scale = dynamics.pricing.weight_scale,
                                &q_G = dynamics.pricing.weight_G;
        const std::vector<Real> &decay = dynamics.main.decay, &drift = dynamics.main.drift,
                                &sd = dynamics.main.sd;
        const std::size_t n = times.size();
        PilotPaths pilot;
        pilot.paths = paths;
        pilot.times = times;
        pilot.state_decay = q_decay;
        pilot.deflator_slope = q_G;
        pilot_dispersion_ = 0.0;
        // The law each date asks a path to start from (PerDate).
        std::vector<Real> start_mean, start_sd;
        if (settings.pilot_dispersion)
        {
            if (!(*settings.pilot_dispersion >= 0.0) || !std::isfinite(*settings.pilot_dispersion))
                throw InvalidInput("exposure engine: the pilot dispersion must be finite and >= 0");
            pilot_dispersion_ = *settings.pilot_dispersion;
        }
        else if (settings.historical && settings.pilot_coverage == PilotCoverage::PerDate)
        {
            std::vector<Real> mean_p(n), sd_p(n);
            Real mean = 0.0, variance = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                mean = decay[i] * mean + drift[i];
                variance = decay[i] * decay[i] * variance + sd[i] * sd[i];
                mean_p[i] = mean;
                sd_p[i] = std::sqrt(variance);
            }
            // Each date's states: four standard deviations of its scenarios,
            // and three of where the pricing measure takes the scenarios of
            // each earlier date.
            pilot.fit_from.resize(n);
            pilot.fit_to.resize(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                pilot.fit_from[i] = mean_p[i] - 4.0 * sd_p[i];
                pilot.fit_to[i] = mean_p[i] + 4.0 * sd_p[i];
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                Real lo = mean_p[i] - 4.0 * sd_p[i], hi = mean_p[i] + 4.0 * sd_p[i], var = 0.0;
                for (std::size_t j = i + 1; j < n; ++j)
                {
                    lo = q_decay[j] * lo + q_drift[j];
                    hi = q_decay[j] * hi + q_drift[j];
                    var = q_decay[j] * q_decay[j] * var + q_sd[j] * q_sd[j];
                    const Real reach = 3.0 * std::sqrt(var);
                    pilot.fit_from[j] = std::min(pilot.fit_from[j], lo - reach);
                    pilot.fit_to[j] = std::max(pilot.fit_to[j], hi + reach);
                }
            }
            // x(t_i) = carried x(0) + N(mean_q, var_q): centred on the
            // date's states, two standard deviations to their edge.
            start_mean.resize(n);
            start_sd.resize(n);
            Real mean_q = 0.0, var_q = 0.0, carried = 1.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                mean_q = q_decay[i] * mean_q + q_drift[i];
                var_q = q_decay[i] * q_decay[i] * var_q + q_sd[i] * q_sd[i];
                carried *= q_decay[i];
                const Real centre = 0.5 * (pilot.fit_from[i] + pilot.fit_to[i]);
                const Real wanted = 0.25 * (pilot.fit_to[i] - pilot.fit_from[i]);
                start_mean[i] = (centre - mean_q) / carried;
                start_sd[i] = std::sqrt(std::max(wanted * wanted - var_q, 0.0)) / carried;
                pilot_dispersion_ = std::max(pilot_dispersion_, start_sd[i]);
            }
        }
        else if (settings.historical)
        {
            // Where the historical scenarios go, the pricing measure's
            // paths may not: start the pilot from a dispersed state
            // x(0) ~ N(0, s0²), s0 the smallest for which, at every date,
            // three standard deviations of the pilot cover four of the
            // historical scenarios around their own mean. The conditional
            // law of the future given x(t_i) is untouched, and it is all
            // a regression estimates.
            Real mean_q = 0.0, var_q = 0.0, carried = 1.0, mean_p = 0.0, var_p = 0.0, s0_sq = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                mean_q = q_decay[i] * mean_q + q_drift[i];
                var_q = q_decay[i] * q_decay[i] * var_q + q_sd[i] * q_sd[i];
                carried *= q_decay[i];
                mean_p = decay[i] * mean_p + drift[i];
                var_p = decay[i] * decay[i] * var_p + sd[i] * sd[i];
                const Real needed = (std::abs(mean_p - mean_q) + 4.0 * std::sqrt(var_p)) / 3.0;
                s0_sq = std::max(s0_sq, (needed * needed - var_q) / (carried * carried));
            }
            pilot_dispersion_ = std::sqrt(std::max(s0_sq, 0.0));
        }
        pilot.state.resize(pilot.paths * n);
        pilot.deflator.resize(pilot.paths * n);
        // A stream the main simulation never draws: the seed's complement.
        PhiloxGaussianSource gaussian(~settings.seed);
        for (std::size_t p = 0; p < pilot.paths; ++p)
        {
            gaussian.set_path(p);
            Real x = start_sd.empty() ? pilot_dispersion_ * gaussian.next()
                                      : start_mean[p % n] + start_sd[p % n] * gaussian.next();
            for (std::size_t i = 0; i < n; ++i)
            {
                x = q_decay[i] * x + q_drift[i] + q_sd[i] * gaussian.next();
                pilot.state[p * n + i] = x;
                pilot.deflator[p * n + i] = q_scale[i] * std::exp(q_G[i] * x);
            }
        }
        return pilot;
    }

    PilotPaths HullWhiteExposureEngine::simulate_pilot(const ExposureSimulationSettings &settings)
    {
        ExposurePaths out;
        const Dynamics dynamics = prepare(settings, out);
        return draw_pilot(settings, dynamics, out.times, pilot_paths(settings));
    }

    void HullWhiteExposureEngine::tabulate(const Dynamics &dynamics)
    {
        if (std::none_of(trades_.begin(), trades_.end(), [](const Trade &trade)
                         { return trade.value->needs_range(); }))
            return;
        // Six standard deviations around the mean of the scenarios, and of
        // the pricing measure's paths, which the bounds of an exercise rule
        // are drawn from whatever the scenarios (exercise_bounds).
        constexpr Real kReach = 6.0;
        const std::size_t n = dynamics.main.decay.size();
        StateRange range{std::vector<Real>(n, std::numeric_limits<Real>::infinity()),
                         std::vector<Real>(n, -std::numeric_limits<Real>::infinity())};
        for (const xva::StateDynamics *law : {&dynamics.main, &dynamics.pricing})
        {
            Real mean = 0.0, variance = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                mean = law->decay[i] * mean + law->drift[i];
                variance = law->decay[i] * law->decay[i] * variance + law->sd[i] * law->sd[i];
                range.from[i] = std::min(range.from[i], mean - kReach * std::sqrt(variance));
                range.to[i] = std::max(range.to[i], mean + kReach * std::sqrt(variance));
            }
        }
        for (Trade &trade : trades_)
            if (trade.value->needs_range())
                trade.value->tabulate(range);
    }

    std::size_t HullWhiteExposureEngine::fit_regressions(const ExposureSimulationSettings &settings,
                                                         const Dynamics &dynamics, const std::vector<Time> &times,
                                                         std::size_t matrices)
    {
        tabulate(dynamics);
        const bool regression = std::any_of(trades_.begin(), trades_.end(), [](const Trade &trade)
                                            { return trade.value->needs_pilot(); });
        if (!regression)
        {
            pilot_dispersion_ = 0.0;
            return 0;
        }
        const std::size_t n = times.size();
        const std::size_t limit_cells = settings.memory_limit_bytes / sizeof(Real);
        const std::size_t pilot_count = pilot_paths(settings);
        if (pilot_count > (limit_cells / n - std::min(limit_cells / n, settings.paths * matrices)) / 2)
            throw InvalidInput(
                "exposure engine: the pilot of " + std::to_string(pilot_count) +
                " paths does not fit in what the cube leaves of the memory limit; reduce "
                "the paths or raise memory_limit_bytes");
        // The trades may still hold the regressions of this very pilot (the
        // netting set's report, then the same without its CSA).
        PilotKey key;
        key.paths = pilot_count;
        key.seed = settings.seed;
        key.dispersion = settings.pilot_dispersion;
        key.coverage = settings.pilot_coverage;
        if (settings.historical)
            key.historical = std::array<Real, 3>{settings.historical->mean_reversion,
                                                 settings.historical->long_run_rate, settings.historical->sigma};
        // Fits that hold the sensitivities serve a run that asks for none.
        key.sensitivities = settings.simm;
        bool held = fitted_ && fitted_->first == key;
        if (fitted_ && !settings.simm)
        {
            PilotKey with = key;
            with.sensitivities = true;
            held = held || fitted_->first == with;
        }
        if (!held)
        {
            // What follows may refuse the run: nothing is held any more.
            fitted_.reset();
            for (Trade &trade : trades_)
                trade.value->request_sensitivities(settings.simm);
        }
        // What the fits work in, on top of the pilot's two matrices: the
        // trades are fitted one after the other, and the cube is only
        // allocated once the pilot is gone (#154 A7).
        std::size_t working = 0;
        for (const Trade &trade : trades_)
            if (trade.value->needs_pilot())
                working = std::max(working, trade.value->fit_memory(pilot_count));
        const std::size_t needed = 2 * pilot_count * n * sizeof(Real) + working;
        if (needed > settings.memory_limit_bytes)
            throw InvalidInput(
                "exposure engine: the pilot of " + std::to_string(pilot_count) + " paths x " +
                std::to_string(n) + " dates and the regressions fitted on it need " +
                std::to_string((needed >> 20) + 1) + " MiB, over the memory limit of " +
                std::to_string(settings.memory_limit_bytes >> 20) +
                " MiB; reduce the paths, the script's events or variables, or raise "
                "memory_limit_bytes");
        if (held)
        {
            pilot_dispersion_ = fitted_->second;
            return pilot_count;
        }
        fitted_.reset();
        const PilotPaths pilot = draw_pilot(settings, dynamics, times, pilot_count);
        for (Trade &trade : trades_)
            if (trade.value->needs_pilot())
                trade.value->fit(pilot);
        fitted_.emplace(key, pilot_dispersion_);
        return pilot.paths;
    }

    simm::TwoSidedMargin HullWhiteExposureEngine::simm_margin_today(const simm::MarginTable &table,
                                                                    SimmRates rates) const
    {
        std::vector<BondExposure> bonds;
        std::vector<VolExposure> vols;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            const std::size_t nb = bonds.size(), nv = vols.size();
            if (!trades_[k].value->sensitivities_today(bonds, vols))
                throw InvalidInput(
                    "exposure engine: trade " + std::to_string(k) +
                    " cannot give the sensitivities SIMM needs; SIMM per path covers swaps, "
                    "European swaptions, Bermudans on nodes and scripts");
            scale(bonds, vols, nb, nv, trades_[k].quantity);
        }
        const MarketRateCurve curve(model_, table, 0.0);
        return margin_of(table, bonds, vols, 0.0, rates == SimmRates::Market ? &curve : nullptr, 0.0);
    }

    ExerciseDualBound HullWhiteExposureEngine::exercise_bounds(std::size_t trade,
                                                               const ExposureSimulationSettings &settings,
                                                               const ExerciseDualSettings &dual, ThreadPool *pool)
    {
        if (trade >= trades_.size())
            throw InvalidInput("exposure engine: there is no trade " + std::to_string(trade));
        ExposurePaths out;
        const Dynamics dynamics = prepare(settings, out);
        fit_regressions(settings, dynamics, out.times, 0);
        const ExerciseRule *rule = trades_[trade].value->exercise_rule();
        if (rule == nullptr)
            throw InvalidInput("exposure engine: trade " + std::to_string(trade) + " has no fitted exercise rule");
        return exercise_dual_bound(*rule, dynamics.pricing, settings.seed, dual, pool);
    }

    RateLevel::RateLevel(const HullWhiteCurveModel &model, Time t, Time tenor)
    {
        if (!(tenor > 0.0) || !std::isfinite(tenor))
            throw InvalidInput("exposure engine: the tenor of the level of rates must be finite and > 0");
        at_zero = -std::log(model.zcb(t, t + tenor, 0.0)) / tenor;
        slope = model.G(t, t + tenor) / tenor;
    }

    RegressionCertificate HullWhiteExposureEngine::certify_regression(
        const std::function<void(const std::vector<Time> &, std::vector<Real> &)> &weights,
        const ExposureSimulationSettings &settings, const RegressionCertificateSettings &certificate, ThreadPool *pool)
    {
        if (settings.historical)
            throw InvalidInput("exposure engine: a CVA's regression is certified under the pricing measure");
        ExposurePaths out;
        const Dynamics dynamics = prepare(settings, out);
        std::vector<Real> on_positive(out.times.size(), 0.0);
        weights(out.times, on_positive);
        fit_regressions(settings, dynamics, out.times, 0);
        std::vector<CertifiedTrade> trades;
        for (const Trade &trade : trades_)
            trades.push_back({trade.value.get(), trade.quantity});
        return regression_certificate(trades, dynamics.pricing, on_positive, settings.seed, certificate, pool);
    }

    ExposurePaths HullWhiteExposureEngine::simulate(const ExposureSimulationSettings &settings,
                                                    ThreadPool *pool)
    {
        ExposurePaths out;
        const Dynamics dynamics = prepare(settings, out);
        const std::vector<Real> &decay = dynamics.main.decay, &drift = dynamics.main.drift,
                                &sd = dynamics.main.sd, &weight_scale = dynamics.main.weight_scale,
                                &weight_G = dynamics.main.weight_G;
        const std::size_t n = out.times.size();
        const std::size_t N = settings.paths;
        const std::size_t K = trades_.size();

        // The options whose underlying price is kept (#154 B5).
        std::vector<std::size_t> options;
        if (settings.option_underlying)
            for (std::size_t k = 0; k < K; ++k)
                if (trades_[k].value->has_underlying_price())
                    options.push_back(k);

        // (trades [× 2 with cash flows] + the discount weights [+ SIMM
        // received and posted]
        // [+ the options' underlying] [+ the level of rates]) matrices of
        // doubles.
        const std::size_t matrices =
            K * (settings.keep_cashflows ? 2 : 1) + 1 + (settings.simm ? 2 : 0) + options.size() +
            (settings.rate_level_tenor ? 1 : 0);
        const std::size_t limit_cells = settings.memory_limit_bytes / sizeof(Real);
        if (N > limit_cells / n / matrices)
            throw InvalidInput(
                "exposure engine: " + std::to_string(K) + " trades x " + std::to_string(N) +
                " paths x " + std::to_string(n) + " dates exceed the memory limit of " +
                std::to_string(settings.memory_limit_bytes >> 20) +
                " MiB; reduce the paths or raise memory_limit_bytes");

        // ── Pilot: fit the trades valued by regression (lot X4) ──────────
        out.pilot_paths = fit_regressions(settings, dynamics, out.times, matrices);
        for (const Trade &trade : trades_)
        {
            out.trade_values_today.push_back(trade.quantity * trade.value->value_today());
            out.trade_values_today_error.push_back(std::abs(trade.quantity) * trade.value->value_today_error());
        }

        const simm::MarginTable simm_table = simm::margin_table(settings.simm_currency_group, settings.simm_version);
        if (settings.simm)
        {
            const simm::TwoSidedMargin today = simm_margin_today(simm_table, settings.simm_rates);
            out.simm_today = today.received;
            out.simm_today_posted = today.posted;
            out.simm_version = settings.simm_version;
            out.simm.resize(N * n);
            out.simm_posted.resize(N * n);
        }

        out.discount_weight.resize(N * n);
        out.trade_values.assign(K, std::vector<Real>(N * n));
        if (settings.keep_cashflows)
            out.trade_cashflows.assign(K, std::vector<Real>(N * n));

        if (settings.option_underlying)
        {
            out.option_underlying.assign(K, {});
            for (const std::size_t k : options)
                out.option_underlying[k].resize(N * n);
        }
        std::vector<RateLevel> rate_level;
        if (settings.rate_level_tenor)
        {
            for (const Time t : out.times)
                rate_level.emplace_back(model_, t, *settings.rate_level_tenor);
            out.rate_level_tenor = *settings.rate_level_tenor;
            out.rate_level.resize(N * n);
        }
        // The state of path p on the grid, from its own draws.
        const auto draw_state = [&](PhiloxGaussianSource &gaussian, std::size_t p, Real *state,
                                    Real *weights)
        {
            gaussian.set_path(p);
            Real x = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                x = decay[i] * x + drift[i] + sd[i] * gaussian.next();
                state[i] = x;
                if (weights != nullptr)
                    weights[i] = weight_scale[i] * std::exp(weight_G[i] * x);
            }
        };
        // What is read off the state alone.
        const auto keep_state_readings = [&](std::size_t row, const Real *state)
        {
            for (std::size_t i = 0; i < rate_level.size(); ++i)
                out.rate_level[row + i] = rate_level[i](state[i]);
            for (const std::size_t k : options)
            {
                std::vector<Real> &stored = out.option_underlying[k];
                for (std::size_t i = 0; i < n; ++i)
                    stored[row + i] = trades_[k].value->underlying_price(i, state);
            }
        };

        if (device_can_run(settings, settings.simm, out.device_note))
        {
            const xva::ExposureProgram program = compiled();
            gpu::ExposureGpuRequest request;
            request.program = &program;
            request.dynamics = &dynamics.main;
            request.seed = settings.seed;
            request.paths = N;
            request.devices = gpu::devices_for(settings.max_gpus);
            request.max_blocks_per_launch = settings.gpu_blocks_per_launch;
            gpu::ExposureCubeTarget target;
            target.discount_weight = out.discount_weight.data();
            for (std::size_t k = 0; k < K; ++k)
            {
                target.values.push_back(out.trade_values[k].data());
                if (settings.keep_cashflows)
                    target.cashflows.push_back(out.trade_cashflows[k].data());
            }
            std::optional<xva::SimmMaturities> maturities;
            if (settings.simm)
            {
                maturities.emplace(program, out.times);
                target.simm = out.simm.data();
                target.simm_posted = out.simm_posted.data();
                target.simm_maturities = &*maturities;
                target.simm_table = simm_table;
            }
            try
            {
                out.gpus = gpu::simulate_exposure_cube(request, target);
                out.device = "gpu";
                // The kernel cannot throw what the CPU's paths would.
                // One side is finite where the other is.
                if (!std::all_of(out.simm.begin(), out.simm.end(), [](Real v)
                                 { return std::isfinite(v); }))
                    throw InvalidInput("SIMM: a sensitivity is not finite");
                // The options' underlying on the CPU, on the same draws: a
                // supervisory delta needs no more than the state, nor does
                // the level of rates.
                if (!options.empty() || !rate_level.empty())
                    run_in_chunks(pool, N, kChunk,
                                  [&](std::size_t first, std::size_t last)
                                  {
                                      std::vector<Real> state(n);
                                      PhiloxGaussianSource gaussian(settings.seed);
                                      for (std::size_t p = first; p < last; ++p)
                                      {
                                          draw_state(gaussian, p, state.data(), nullptr);
                                          keep_state_readings(p * n, state.data());
                                      }
                                      return true;
                                  });
                return out;
            }
            catch (const gpu::GpuUnavailable &e)
            {
                // A card that fails mid-run (its memory is shared) must not
                // fail a simulation that was only allowed to use it.
                if (settings.device == ComputeDevice::Gpu)
                    throw;
                out.device_note = e.what();
            }
        }

        std::vector<MarketRateCurve> curves;
        if (settings.simm)
        {
            for (Trade &trade : trades_)
                trade.value->prepare_sensitivities();
            if (settings.simm_rates == SimmRates::Market)
                for (const Time t : out.times)
                    curves.emplace_back(model_, simm_table, t);
        }

        const auto run_chunk = [&](std::size_t first, std::size_t last)
        {
            std::vector<Real> state(n), values(n), flows(n);
            std::vector<std::size_t> regimes(K);
            std::vector<BondExposure> bonds;
            std::vector<VolExposure> vols;
            // This task's scratch for the trades that value a path
            // sequentially.
            std::vector<std::unique_ptr<FutureValue::Workspace>> workspaces;
            workspaces.reserve(K);
            for (const Trade &trade : trades_)
                workspaces.push_back(trade.value->make_workspace());
            PhiloxGaussianSource gaussian(settings.seed);
            for (std::size_t p = first; p < last; ++p)
            {
                const std::size_t row = p * n;
                draw_state(gaussian, p, state.data(), out.discount_weight.data() + row);
                keep_state_readings(row, state.data());
                for (std::size_t k = 0; k < K; ++k)
                {
                    const Real quantity = trades_[k].quantity;
                    trades_[k].value->evaluate_path(state.data(), n, values.data(),
                                                    settings.keep_cashflows ? flows.data() : nullptr,
                                                    workspaces[k].get());
                    std::vector<Real> &stored = out.trade_values[k];
                    for (std::size_t i = 0; i < n; ++i)
                        stored[row + i] = quantity * values[i];
                    if (settings.keep_cashflows)
                    {
                        std::vector<Real> &stored_flows = out.trade_cashflows[k];
                        for (std::size_t i = 0; i < n; ++i)
                            stored_flows[row + i] = quantity * flows[i];
                    }
                }
                if (settings.simm)
                {
                    for (std::size_t k = 0; k < K; ++k)
                        regimes[k] = trades_[k].value->path_regime(state.data(), n);
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        bonds.clear();
                        vols.clear();
                        for (std::size_t k = 0; k < K; ++k)
                        {
                            const std::size_t nb = bonds.size(), nv = vols.size();
                            if (!trades_[k].value->sensitivities_on_path(workspaces[k].get(), regimes[k], i, state.data(),
                                                                         bonds, vols))
                                throw InvalidInput("exposure engine: trade " + std::to_string(k) +
                                                   " gives no sensitivities on a path");
                            scale(bonds, vols, nb, nv, trades_[k].quantity);
                        }
                        const simm::TwoSidedMargin margin = margin_of(
                            simm_table, bonds, vols, out.times[i], curves.empty() ? nullptr : &curves[i], state[i]);
                        out.simm[row + i] = margin.received.total();
                        out.simm_posted[row + i] = margin.posted.total();
                    }
                }
            }
            return true;
        };

        // Every chunk finishes before leaving, even if one failed: they all
        // write into `out`.
        run_in_chunks(pool, N, kChunk, run_chunk);
        return out;
    }

    NettingSetExposure HullWhiteExposureEngine::simulate_netting_set(ExposureSimulationSettings settings,
                                                                     const NettingSetRequest &request,
                                                                     ThreadPool *pool)
    {
        if (trades_.empty())
            throw InvalidInput("exposure engine: no trade");
        std::vector<std::size_t> set = request.trades;
        if (set.empty())
        {
            set.resize(trades_.size());
            std::iota(set.begin(), set.end(), std::size_t{0});
        }
        std::vector<bool> seen(trades_.size(), false);
        for (const std::size_t k : set)
        {
            if (k >= trades_.size())
                throw InvalidInput("exposure engine: trade index out of range");
            if (seen[k])
                throw InvalidInput("exposure engine: a trade is netted twice");
            seen[k] = true;
        }
        if (!(request.pfe_confidence > 0.0 && request.pfe_confidence < 1.0))
            throw InvalidInput("exposure engine: the PFE confidence must be in (0, 1)");
        for (std::size_t k = 0; k < request.quantile_levels.size(); ++k)
            if (!(request.quantile_levels[k] > 0.0 && request.quantile_levels[k] < 1.0) ||
                (k > 0 && !(request.quantile_levels[k] > request.quantile_levels[k - 1])))
                throw InvalidInput("quantile levels must be in (0, 1) and increasing");
        const CollateralSettings &collateral = request.collateral;
        if (!collateral.initial_margin_received_paths.empty() ||
            !collateral.initial_margin_posted_paths.empty())
            throw InvalidInput("exposure engine: an initial margin that depends on the path needs "
                               "the cube; use simulate(), then collateralise()");
        const bool margined = !collateral.initial_margin_received.empty() ||
                              !collateral.initial_margin_posted.empty();
        if (margined && !request.csa)
            throw InvalidInput("exposure engine: initial margin needs a CSA");
        if (settings.simm)
            throw InvalidInput("exposure engine: SIMM on every path is asked for with margin_fit here; "
                               "ExposureSimulationSettings::simm is simulate()'s");
        if (request.contributions && !request.weights)
            throw InvalidInput("exposure engine: the trades' contributions are read off the weighted sums; "
                               "give the weights");
        if (request.contributions && margined)
            throw InvalidInput("exposure engine: the trades' contributions under initial margin need each "
                               "subset's own margin model: ask for its fit (margin_fit)");
        if (static_cast<int>(request.margin_model.has_value()) + static_cast<int>(request.margin_fit.has_value()) +
                static_cast<int>(request.margin_table.has_value()) >
            1)
            throw InvalidInput("exposure engine: one initial margin at a time: a model, a fit on these paths, or "
                               "the table of another run's fit");
        if (request.margin_fit || request.margin_table)
        {
            if (!request.csa)
                throw InvalidInput("exposure engine: initial margin needs a CSA");
            if (margined)
                throw InvalidInput("exposure engine: give the initial margin as a model or as profiles, not both");
            if (settings.device == ComputeDevice::Cpu)
                throw InvalidInput("exposure engine: an initial margin fitted on the run's own paths is reduced on "
                                   "a device; on the CPU, xva_report() reads it off the cube");
        }
        if (request.margin_table && request.contributions)
            throw InvalidInput("exposure engine: the trades' contributions under initial margin need each "
                               "subset's own margin model: ask for its fit");
        if (request.margin_fit)
        {
            const DimSettings &im = request.margin_fit->settings;
            if (settings.historical)
                throw InvalidInput("exposure engine: the margin model is fitted on a risk-neutral simulation; give "
                                   "the historical scenarios its table");
            if (!(im.confidence > 0.5 && im.confidence < 1.0))
                throw InvalidInput("initial margin: the confidence level must be in (0.5, 1)");
            if (im.im_today && !(*im.im_today >= 0.0))
                throw InvalidInput("initial margin: today's margin must be >= 0");
            if (im.im_today_posted && !(*im.im_today_posted >= 0.0 && im.im_today && *im.im_today > 0.0))
                throw InvalidInput("initial margin: today's posted margin must be >= 0 and needs a positive "
                                   "margin received today");
            if ((request.margin_fit->anchored_on_simm || request.margin_fit->simm_per_path) &&
                set.size() != trades_.size())
                throw InvalidInput("exposure engine: the simulation's SIMM is that of all its trades, not of a "
                                   "subset");
        }
        if (request.margin_model)
        {
            if (!request.csa)
                throw InvalidInput("exposure engine: initial margin needs a CSA");
            if (margined)
                throw InvalidInput("exposure engine: give the initial margin as a model or as profiles, not both");
            if (request.contributions)
                throw InvalidInput("exposure engine: the trades' contributions under initial margin need each "
                                   "subset's own margin model: ask for its fit (margin_fit)");
            if (request.margin_model->trades() != set)
                throw InvalidInput("exposure engine: the margin model was fitted on other trades");
        }
        if (request.wrong_way)
        {
            // As wrong_way_survival() refuses them, before any simulation.
            if (settings.historical)
                throw InvalidInput("wrong-way risk: the hazard is calibrated to market prices and needs "
                                   "a risk-neutral simulation");
            if (!std::isfinite(request.wrong_way->b))
                throw InvalidInput("wrong-way risk: b must be finite");
            if (!request.wrong_way->weights)
                throw InvalidInput("exposure engine: wrong-way risk needs the weights of its two sums");
        }
        if (request.capital)
        {
            const CapitalInputs &c = request.capital->inputs;
            if (c.future_exposure != FutureExposure::ExpectedProfile)
                throw InvalidInput("exposure engine: the exposure at default path by path is fitted on the cube "
                                   "of the paths; use simulate() and xva_report()");
            if (settings.historical)
                throw InvalidInput("capital projection: KVA is a price and needs a risk-neutral simulation");
            if (margined)
                throw InvalidInput("exposure engine: the capital takes the initial margin as a model, not as "
                                   "profiles");
            if (c.method == ExposureMethod::SaCcr && c.trades.size() != set.size())
                throw InvalidInput("exposure engine: the capital inputs must describe each netted trade");
        }
        if (request.csa)
        {
            request.csa->validate();
            settings.grid.margin_period_of_risk = request.csa->margin_period_of_risk;
        }

        NettingSetExposure result;
        result.paths = settings.paths;
        std::vector<Real> on_positive, on_negative, on_unilateral;
        std::vector<Real> on_borrowed, on_lent, on_collateral, on_margin;
        std::vector<Real> on_wrong_way_positive, on_wrong_way_negative, on_capital;
        const auto ask_weights = [&](const std::vector<Time> &times)
        {
            if (request.wrong_way)
            {
                request.wrong_way->weights(times, on_wrong_way_positive, on_wrong_way_negative);
                if (on_wrong_way_positive.size() != times.size() || on_wrong_way_negative.size() != times.size())
                    throw InvalidInput("exposure engine: the wrong-way weights need one value per reporting date");
            }
            if (request.capital && request.capital->weights)
            {
                request.capital->weights(times, on_capital);
                if (!on_capital.empty() && on_capital.size() != times.size())
                    throw InvalidInput("exposure engine: the capital weights need one value per reporting date, "
                                       "or none");
            }
            if ((request.margin_model || request.margin_fit) && request.margin_weights)
            {
                request.margin_weights(times, on_margin);
                if (!on_margin.empty() && on_margin.size() != times.size())
                    throw InvalidInput("exposure engine: the margin weights need one value per reporting date, "
                                       "or none");
            }
            if (request.weights)
            {
                request.weights(times, on_positive, on_negative);
                if (on_positive.size() != times.size() || on_negative.size() != times.size())
                    throw InvalidInput("exposure engine: the weights need one value per reporting date");
            }
            if (request.unilateral_weights)
            {
                request.unilateral_weights(times, on_unilateral);
                if (on_unilateral.size() != times.size())
                    throw InvalidInput("exposure engine: the unilateral weights need one value per reporting date");
            }
            if (request.running_weights)
            {
                request.running_weights(times, on_borrowed, on_lent, on_collateral);
                for (const std::vector<Real> *w : {&on_borrowed, &on_lent, &on_collateral})
                    if (!w->empty() && w->size() != times.size())
                        throw InvalidInput("exposure engine: the running-cost weights need one value per "
                                           "reporting date, or none");
            }
        };
        // The cost of a capital profile: the KVA, with the KVA's weights.
        const auto cost_of_capital = [&on_capital](const CapitalProfile &capital)
        {
            Real sum = 0.0;
            for (std::size_t r = 0; r < on_capital.size(); ++r)
                sum += on_capital[r] * capital.discounted_capital[r];
            return sum;
        };
        const auto to_estimate = [](const WelfordAccumulator &a)
        { return Estimate{a.mean, a.std_error()}; };

        if (settings.device != ComputeDevice::Cpu)
        {
            ExposurePaths head;
            const Dynamics dynamics = prepare(settings, head);
            if (!device_can_run(settings, request.margin_fit && request.margin_fit->simm_per_path, result.device_note))
            {
                if (request.device_only)
                    throw gpu::GpuUnavailable(result.device_note);
            }
            else
            {
                result.pilot_paths = fit_regressions(settings, dynamics, head.times, 0);
                const xva::ExposureProgram program = compiled();
                for (const Trade &trade : trades_)
                {
                    result.trade_values_today.push_back(trade.quantity * trade.value->value_today());
                    result.trade_values_today_error.push_back(std::abs(trade.quantity) *
                                                              trade.value->value_today_error());
                }
                const std::size_t n = head.times.size();
                Real value_today = 0.0;
                for (const std::size_t k : set)
                    value_today += trades_[k].quantity * trades_[k].value->value_today();

                gpu::NettingSetGpuRequest netting;
                for (const std::size_t k : set)
                    netting.trades.push_back(static_cast<int>(k));
                netting.collateralised = request.csa.has_value();
                if (request.csa)
                    netting.plan =
                        collateral_plan(head.times, *request.csa, value_today, collateral.cashflows);
                else
                {
                    netting.plan.reporting.resize(n);
                    std::iota(netting.plan.reporting.begin(), netting.plan.reporting.end(), 0);
                }
                const std::size_t m = netting.plan.reporting.size();
                for (const std::vector<Real> *profile :
                     {&collateral.initial_margin_received, &collateral.initial_margin_posted})
                {
                    if (!profile->empty() && profile->size() != m)
                        throw InvalidInput("collateral: the initial margin profile needs one value "
                                           "per reporting date");
                    for (const Real im : *profile)
                        if (!(im >= 0.0))
                            throw InvalidInput("collateral: initial margin must be >= 0");
                }
                netting.initial_margin_received = collateral.initial_margin_received;
                netting.initial_margin_posted = collateral.initial_margin_posted;
                if (request.contributions)
                {
                    // Lot G1: the 2K subsets in the same launch. Each one's
                    // balance today is the call on its own value today,
                    // summed in the netting set's order as the host does.
                    netting.contributions = true;
                    netting.euler = !request.csa && !request.wrong_way;
                    if (request.csa)
                        for (std::size_t j = 0; j < set.size(); ++j)
                            for (const bool alone : {true, false})
                            {
                                Real today = 0.0;
                                for (std::size_t k = 0; k < set.size(); ++k)
                                    if ((k == j) == alone)
                                        today += trades_[set[k]].quantity * trades_[set[k]].value->value_today();
                                netting.subset_held_today.push_back(balance_after_call(
                                    0.0, variation_margin_required(today, netting.plan.terms), netting.plan.terms));
                            }
                }

                ExposureStatistics &s = result.statistics;
                s.measure = head.measure;
                s.trades = set;
                std::vector<Real> discount;
                for (const int i : netting.plan.reporting)
                {
                    s.times.push_back(head.times[static_cast<std::size_t>(i)]);
                    discount.push_back(head.discount[static_cast<std::size_t>(i)]);
                }
                ask_weights(s.times);
                netting.positive_weights = on_positive;
                netting.negative_weights = on_negative;
                netting.unilateral_weights = on_unilateral;
                netting.funding_positive_weights = on_borrowed;
                netting.funding_negative_weights = on_lent;
                netting.collateral_weights = on_collateral;
                if (request.margin_model)
                {
                    if (request.margin_model->grid() != head.times)
                        throw InvalidInput("exposure engine: the margin model was fitted on another grid");
                    netting.dynamic_margin = true;
                    netting.margin_model = request.margin_model->table();
                    netting.margin_weights = on_margin;
                }
                if (request.margin_table)
                {
                    netting.dynamic_margin = true;
                    netting.margin_model = *request.margin_table;
                }
                std::optional<xva::SimmMaturities> maturities;
                if (request.margin_fit)
                {
                    const NettingSetMargin &asked = *request.margin_fit;
                    netting.margin_weights = on_margin;
                    gpu::MarginFitRequest fit;
                    fit.regression = asked.settings.regression;
                    fit.quantile = inverse_normal_cdf(asked.settings.confidence);
                    fit.margin_period_of_risk = request.csa->margin_period_of_risk;
                    fit.im_today = asked.settings.im_today;
                    fit.im_today_posted = asked.settings.im_today_posted;
                    fit.times = head.times;
                    for (const std::size_t k : set)
                        fit.trade_values_today.push_back(trades_[k].quantity * trades_[k].value->value_today());
                    if (asked.anchored_on_simm || asked.simm_per_path)
                    {
                        fit.simm_table = simm::margin_table(settings.simm_currency_group, settings.simm_version);
                        result.simm_today = simm_margin_today(fit.simm_table, settings.simm_rates);
                        result.simm_version = settings.simm_version;
                        fit.im_today = result.simm_today->received.total();
                        fit.im_today_posted = result.simm_today->posted.total();
                    }
                    if (asked.simm_per_path)
                    {
                        maturities.emplace(program, head.times);
                        fit.simm = true;
                        fit.simm_maturities = &*maturities;
                    }
                    netting.margin_fit = std::move(fit);
                }
                if (request.wrong_way)
                {
                    netting.wrong_way = true;
                    netting.wrong_way_b = request.wrong_way->b;
                    netting.times = head.times;
                    for (const Time t : head.times)
                        netting.survival_target.push_back(request.wrong_way->counterparty.survival(t));
                    netting.wrong_way_positive_weights = on_wrong_way_positive;
                    netting.wrong_way_negative_weights = on_wrong_way_negative;
                    netting.wrong_way_noise = request.wrong_way->hazard_noise_in_errors;
                    netting.wrong_way_euler = request.contributions && !request.csa;
                }

                netting.batches = error_batches(settings.paths);
                const bool sa_ccr = request.capital && request.capital->inputs.method == ExposureMethod::SaCcr;
                if (sa_ccr)
                {
                    // Lot #281-6: the add-ons that every path shares, date by
                    // date, and the options whose delta the path moves.
                    const CapitalInputs &c = request.capital->inputs;
                    std::vector<int> on_path(set.size(), -1), exercise_date;
                    if (request.capital->option_underlying)
                        for (std::size_t j = 0; j < set.size(); ++j)
                            if (c.trades[j].option && trades_[set[j]].value->has_underlying_price())
                            {
                                on_path[j] = static_cast<int>(netting.capital_option_trade.size());
                                netting.capital_option_trade.push_back(static_cast<int>(set[j]));
                            }
                    netting.capital = true;
                    netting.capital_table = sa_ccr_path_table(c, s.times, on_path, exercise_date);
                    for (std::size_t j = 0; j < set.size(); ++j)
                        if (on_path[j] >= 0)
                            netting.capital_exercise_date.push_back(
                                exercise_date[j] < 0
                                    ? -1
                                    : netting.plan.reporting[static_cast<std::size_t>(exercise_date[j])]);
                    for (std::size_t r = 0; r < on_capital.size(); ++r)
                        netting.capital_weights.push_back(on_capital[r] * (netting.capital_table.default_rate[r] +
                                                                           netting.capital_table.cva_rate[r]));
                }

                gpu::ExposureGpuRequest run;
                run.program = &program;
                run.dynamics = &dynamics.main;
                run.seed = settings.seed;
                run.paths = settings.paths;
                run.devices = gpu::devices_for(settings.max_gpus);
                run.max_blocks_per_launch = settings.gpu_blocks_per_launch;
                std::optional<gpu::NettingSetGpuProfile> ran;
                netting.distribution = request.distribution;
                std::string no_distribution;
                try
                {
                    try
                    {
                        ran = gpu::simulate_netting_set(run, netting);
                    }
                    catch (const gpu::GpuUnavailable &e)
                    {
                        // The sorted paths did not fit: the profiles alone.
                        if (!netting.distribution || request.device_only)
                            throw;
                        no_distribution = e.what();
                        netting.distribution = false;
                        ran = gpu::simulate_netting_set(run, netting);
                    }
                }
                catch (const gpu::GpuUnavailable &e)
                {
                    if (settings.device == ComputeDevice::Gpu || request.device_only)
                        throw;
                    result.device_note = e.what();
                }
                if (ran)
                {
                    const gpu::NettingSetGpuProfile &profile = *ran;
                    const bool dynamic = netting.dynamic_margin || netting.margin_fit;
                    const InitialMarginTable &margin_table =
                        netting.margin_fit ? profile.margin_model : netting.margin_model;
                    const Real dynamic_today = dynamic ? margin_table.today : 0.0;
                    const Real dynamic_posted_today = dynamic ? margin_table.today_posted : 0.0;
                    const auto margin = [&](const std::vector<Real> &im, Real amount)
                    { return dynamic ? amount : im.empty() ? 0.0
                                                           : im.front(); };
                    s.value_today =
                        request.csa ? net_of_initial_margin(value_today - netting.plan.held_today -
                                                                request.csa->independent_amount,
                                                            margin(collateral.initial_margin_received, dynamic_today),
                                                            margin(collateral.initial_margin_posted, dynamic_posted_today))
                                    : value_today;
                    for (std::size_t r = 0; r < m; ++r)
                    {
                        const gpu::ExposureDateStats &d = profile.dates[r];
                        s.discounted_ee.push_back(d.positive.mean);
                        s.discounted_ene.push_back(d.negative.mean);
                        s.discounted_efv.push_back(d.value.mean);
                        s.discounted_ee_error.push_back(d.positive.std_error());
                        s.discounted_ene_error.push_back(d.negative.std_error());
                        s.discounted_efv_error.push_back(d.value.std_error());
                        s.ee.push_back(d.positive.mean / discount[r]);
                        s.ene.push_back(d.negative.mean / discount[r]);
                        s.efv.push_back(d.value.mean / discount[r]);
                    }
                    s.epe = expected_positive_exposure(s.times, s.ee);
                    s.eepe = effective_expected_positive_exposure(s.times, s.ee);
                    s.pfe_confidence = request.pfe_confidence;
                    // The expected exposure of each batch of paths, for the
                    // errors of what is not an average over paths.
                    const std::size_t B = profile.batch_positive.size();
                    std::vector<std::vector<Real>> batch_ee = profile.batch_positive;
                    std::vector<Real> batch_epe(B), batch_eepe(B), batch_count(B);
                    for (std::size_t b = 0; b < B; ++b)
                    {
                        const std::size_t size = settings.paths / B;
                        batch_count[b] = static_cast<Real>(b + 1 < B ? size : settings.paths - b * size);
                        for (std::size_t r = 0; r < m; ++r)
                            batch_ee[b][r] /= batch_count[b] * discount[r];
                        batch_epe[b] = expected_positive_exposure(s.times, batch_ee[b]);
                        batch_eepe[b] = effective_expected_positive_exposure(s.times, batch_ee[b]);
                    }
                    s.epe_error = batch_error(batch_epe);
                    s.eepe_error = batch_error(batch_eepe);
                    if (request.capital && !sa_ccr)
                    {
                        // The internal models method reads the expected
                        // exposures alone (CRE53).
                        const Real today = std::max(s.value_today, 0.0);
                        const CapitalInputs &c = request.capital->inputs;
                        result.capital = internal_model_capital(s.times, discount, s.ee, batch_ee, today, c);
                        std::vector<Real> batches(B);
                        for (std::size_t b = 0; b < B; ++b)
                            batches[b] =
                                cost_of_capital(internal_model_capital(s.times, discount, batch_ee[b], {}, today, c));
                        result.weighted_capital = {cost_of_capital(*result.capital), batch_error(batches)};
                    }
                    else if (sa_ccr)
                    {
                        CapitalProfile capital;
                        capital.times = s.times;
                        sa_ccr_capital_today(
                            capital, request.capital->inputs,
                            value_today -
                                (request.csa ? netting.plan.held_today + request.csa->independent_amount : 0.0),
                            dynamic_today);
                        for (std::size_t r = 0; r < m; ++r)
                        {
                            const WelfordAccumulator &d = profile.capital_dates[r].positive;
                            capital.expected_ead.push_back(d.mean / discount[r]);
                            capital.expected_ead_error.push_back(d.std_error() / discount[r]);
                            capital.discounted_default_capital.push_back(netting.capital_table.default_rate[r] * d.mean);
                            capital.discounted_cva_capital.push_back(netting.capital_table.cva_rate[r] * d.mean);
                            capital.discounted_capital.push_back(capital.discounted_default_capital.back() +
                                                                 capital.discounted_cva_capital.back());
                        }
                        // The KVA is linear in the EAD: a batch's is the mean
                        // of its paths'.
                        std::vector<Real> batches = profile.batch_capital;
                        for (std::size_t b = 0; b < batches.size(); ++b)
                            batches[b] /= batch_count[b];
                        result.weighted_capital = {cost_of_capital(capital), batch_error(batches)};
                        result.capital = std::move(capital);
                    }
                    if (!profile.sorted.empty())
                    {
                        // The PFE and the quantiles, read as on the CPU
                        // (weighted_quantiles) off the devices' sorted paths,
                        // merged by value.
                        s.quantile_levels = request.quantile_levels;
                        s.value_quantiles.assign(request.quantile_levels.size(), std::vector<Real>(m));
                        s.pfe.resize(m);
                        s.pfe_error.resize(m);
                        std::vector<std::pair<Real, Real>> order, merged, part;
                        const auto by_value = [](const std::pair<Real, Real> &a, const std::pair<Real, Real> &b)
                        { return a.first < b.first; };
                        for (std::size_t r = 0; r < m; ++r)
                        {
                            order.clear();
                            for (const std::vector<gpu::SortedExposures> &device : profile.sorted)
                            {
                                if (device.empty())
                                    continue;
                                const gpu::SortedExposures &d = device[r];
                                part.resize(d.value.size());
                                for (std::size_t p = 0; p < part.size(); ++p)
                                    part[p] = {d.value[p], d.weight[p]};
                                merged.resize(order.size() + part.size());
                                std::merge(order.begin(), order.end(), part.begin(), part.end(), merged.begin(),
                                           by_value);
                                order.swap(merged);
                            }
                            Real weights = 0.0, weights2 = 0.0;
                            for (const auto &[value, weight] : order)
                            {
                                weights += weight;
                                weights2 += weight * weight;
                            }
                            const WeightedQuantiles q = weighted_quantiles(order, weights, weights2,
                                                                           request.pfe_confidence,
                                                                           request.quantile_levels);
                            s.pfe[r] = q.pfe;
                            s.pfe_error[r] = q.pfe_error;
                            for (std::size_t level = 0; level < q.levels.size(); ++level)
                                s.value_quantiles[level][r] = q.levels[level];
                        }
                    }
                    else if (!no_distribution.empty())
                        result.device_note = "no PFE: " + no_distribution;
                    result.weighted_positive = {profile.weighted.positive.mean,
                                                profile.weighted.positive.std_error()};
                    result.weighted_negative = {profile.weighted.negative.mean,
                                                profile.weighted.negative.std_error()};
                    if (request.unilateral_weights)
                        result.weighted_unilateral = to_estimate(profile.weighted.value);
                    // #781: with the calibration's noise, each wrong-way
                    // value keeps its plain mean and takes its error from
                    // the paths' sum plus their noise, as on the CPU.
                    const bool noisy = request.wrong_way && profile.wrong_way_with_noise.positive.n > 0;
                    const auto with_noise = [](const WelfordAccumulator &plain, const WelfordAccumulator &noisy_sum)
                    { return Estimate{plain.mean, noisy_sum.std_error()}; };
                    if (request.wrong_way)
                    {
                        result.wrong_way_positive =
                            noisy ? with_noise(profile.wrong_way.positive, profile.wrong_way_with_noise.positive)
                                  : to_estimate(profile.wrong_way.positive);
                        result.wrong_way_negative =
                            noisy ? with_noise(profile.wrong_way.negative, profile.wrong_way_with_noise.negative)
                                  : to_estimate(profile.wrong_way.negative);
                        result.wrong_way_a = profile.wrong_way_a;
                    }
                    // Under wrong-way risk the trades' rows are the subsets'
                    // wrong-way sums, as xva_report() gives them.
                    const std::vector<gpu::ExposureDateStats> &subsets =
                        request.wrong_way ? profile.wrong_way_subsets : profile.subsets;
                    const bool subsets_noisy = noisy && profile.wrong_way_subsets_with_noise.size() == subsets.size();
                    for (std::size_t j = 0; j < subsets.size() / 2; ++j)
                    {
                        TradeContribution c;
                        c.trade = set[j];
                        const Estimate standalone =
                            subsets_noisy ? with_noise(subsets[2 * j].positive,
                                                       profile.wrong_way_subsets_with_noise[2 * j].positive)
                                          : to_estimate(subsets[2 * j].positive);
                        const Estimate incremental =
                            subsets_noisy ? with_noise(subsets[2 * j + 1].positive,
                                                       profile.wrong_way_subsets_with_noise[2 * j + 1].positive)
                                          : to_estimate(subsets[2 * j + 1].positive);
                        c.standalone_cva = standalone.value;
                        c.standalone_cva_error = standalone.error;
                        c.incremental_cva = incremental.value;
                        c.incremental_cva_error = incremental.error;
                        c.marginal_cva = std::numeric_limits<Real>::quiet_NaN();
                        if (j < profile.euler.size())
                        {
                            c.marginal_cva = profile.euler[j].positive.mean;
                            c.marginal_cva_error = profile.euler[j].positive.std_error();
                        }
                        else if (j < profile.wrong_way_euler.size())
                        {
                            // The share, its error with its noise.
                            c.marginal_cva = profile.wrong_way_euler[j].positive.mean;
                            c.marginal_cva_error = profile.wrong_way_euler[j].value.std_error();
                        }
                        result.contributions.push_back(c);
                    }
                    if (request.margin_model)
                    {
                        result.initial_margin_today = dynamic_today;
                        result.initial_margin_posted_today = dynamic_posted_today;
                        // The two sides are one regression on two anchors.
                        const InitialMarginTable &sides = netting.margin_model;
                        const Real posted_ratio =
                            request.margin_model->two_sided() ? sides.scaling_posted / sides.scaling : 1.0;
                        for (std::size_t r = 0; r < m; ++r)
                        {
                            const WelfordAccumulator &d = profile.margin_dates[r].positive;
                            result.discounted_expected_initial_margin.push_back(d.mean);
                            result.discounted_expected_initial_margin_error.push_back(d.std_error());
                            result.expected_initial_margin.push_back(d.mean / discount[r]);
                            result.expected_initial_margin_posted.push_back(posted_ratio * d.mean / discount[r]);
                        }
                        result.weighted_margin = to_estimate(profile.margin.positive);
                        add_fit_noise(*request.margin_model, on_margin, result);
                    }
                    if (request.margin_fit)
                    {
                        result.initial_margin_today = dynamic_today;
                        result.initial_margin_posted_today = dynamic_posted_today;
                        result.margin_table = profile.margin_model;
                        // The posted side is the received one's regression on
                        // another anchor, noise included; SIMM's is its own.
                        const bool simm = request.margin_fit->simm_per_path;
                        const Real ratio = margin_table.scaling > 0.0
                                               ? margin_table.scaling_posted / margin_table.scaling
                                               : 1.0;
                        for (std::size_t r = 0; r < m; ++r)
                        {
                            const gpu::ExposureDateStats &d = profile.margin_dates[r];
                            // The kernel cannot throw what the CPU's paths would.
                            if (!std::isfinite(d.positive.mean) || !std::isfinite(d.value.mean))
                                throw InvalidInput(simm ? "SIMM: a sensitivity is not finite"
                                                        : "initial margin: the fitted margin is not finite");
                            result.discounted_expected_initial_margin.push_back(d.positive.mean);
                            result.discounted_expected_initial_margin_error.push_back(d.negative.std_error());
                            result.expected_initial_margin.push_back(d.positive.mean / discount[r]);
                            result.expected_initial_margin_posted.push_back(d.value.mean / discount[r]);
                            result.expected_initial_margin_error.push_back(d.negative.std_error() / discount[r]);
                            result.expected_initial_margin_posted_error.push_back(
                                (simm ? d.value.std_error() : ratio * d.negative.std_error()) / discount[r]);
                        }
                        result.weighted_margin = {profile.margin.positive.mean, profile.margin.negative.std_error()};
                    }
                    if (request.running_weights)
                    {
                        result.funding_positive = to_estimate(profile.funding.positive);
                        result.funding_negative = to_estimate(profile.funding.negative);
                        result.funding = to_estimate(profile.funding.value);
                        result.weighted_collateral = to_estimate(profile.collateral.positive);
                    }
                    result.device = "gpu";
                    result.gpus = profile.gpus;
                    return result;
                }
                result.statistics = {};
            }
        }

        // On the CPU: the cube, then the post-processing of risk/.
        if (request.margin_fit || request.margin_table)
            throw gpu::GpuUnavailable("exposure engine: an initial margin fitted on the run's own paths is "
                                      "reduced on a device: " +
                                      result.device_note);
        if (request.device_only)
            throw gpu::GpuUnavailable("exposure engine: a run on the device alone was asked of the CPU");
        settings.device = ComputeDevice::Cpu;
        settings.keep_cashflows = request.csa && collateral.cashflows != MarginPeriodCashflows::Paid;
        settings.option_underlying = request.capital && request.capital->option_underlying &&
                                     request.capital->inputs.method == ExposureMethod::SaCcr;
        const ExposurePaths cube = simulate(settings, pool);
        result.pilot_paths = cube.pilot_paths;
        result.trade_values_today = cube.trade_values_today;
        result.trade_values_today_error = cube.trade_values_today_error;
        ExposurePaths netted;
        std::optional<InitialMargin> dynamic, dynamic_posted;
        if (request.margin_model)
        {
            // The margins of every path, on each side's anchor.
            dynamic = request.margin_model->margin(cube);
            if (request.margin_model->two_sided())
                dynamic_posted = request.margin_model->posted().margin(cube);
            CollateralSettings with_margin;
            with_margin.cashflows = collateral.cashflows;
            with_margin.initial_margin_received_paths = dynamic->margin;
            with_margin.initial_margin_posted_paths = (dynamic_posted ? *dynamic_posted : *dynamic).margin;
            netted = collateralise(cube, *request.csa, set, with_margin);
        }
        else if (request.csa)
            netted = collateralise(cube, *request.csa, set, collateral);
        else
        {
            netted.paths = cube.paths;
            netted.measure = cube.measure;
            netted.times = cube.times;
            netted.discount = cube.discount;
            netted.discount_weight = cube.discount_weight;
            netted.trade_values.assign(1, std::vector<Real>(cube.paths * cube.dates(), 0.0));
            Real value_today = 0.0;
            for (const std::size_t k : set)
            {
                value_today += cube.trade_values_today[k];
                const std::vector<Real> &values = cube.trade_values[k];
                for (std::size_t j = 0; j < values.size(); ++j)
                    netted.trade_values[0][j] += values[j];
            }
            netted.trade_values_today = {value_today};
        }
        result.statistics = exposure_statistics(netted, {}, request.pfe_confidence, request.quantile_levels);
        result.statistics.trades = set;
        ask_weights(netted.times);
        if (request.weights)
        {
            const std::size_t m = netted.dates();
            WelfordAccumulator positive, negative;
            for (std::size_t p = 0; p < netted.paths; ++p)
            {
                Real gain = 0.0, loss = 0.0;
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real v = netted.discount_weight[p * m + r] * netted.trade_values[0][p * m + r];
                    if (v > 0.0)
                        gain += on_positive[r] * v;
                    if (v < 0.0)
                        loss += on_negative[r] * v;
                }
                positive.add(gain);
                negative.add(loss);
            }
            result.weighted_positive = {positive.mean, positive.std_error()};
            result.weighted_negative = {negative.mean, negative.std_error()};
        }
        if (request.unilateral_weights)
        {
            const std::size_t m = netted.dates();
            WelfordAccumulator unilateral;
            for (std::size_t p = 0; p < netted.paths; ++p)
            {
                Real loss = 0.0;
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real v = netted.discount_weight[p * m + r] * netted.trade_values[0][p * m + r];
                    if (v > 0.0)
                        loss += on_unilateral[r] * v;
                }
                unilateral.add(loss);
            }
            result.weighted_unilateral = to_estimate(unilateral);
        }
        // U: the value after variation margin, without the initial margin,
        // what is funded and what capital starts from.
        const bool margined_here = margined || request.margin_model.has_value();
        ExposurePaths variation;
        if (margined_here && (request.running_weights || request.capital))
        {
            CollateralSettings vm_only;
            vm_only.cashflows = collateral.cashflows;
            variation = collateralise(cube, *request.csa, set, vm_only);
        }
        const ExposurePaths &funded = margined_here ? variation : netted;
        if (request.capital)
        {
            CapitalInputs c = request.capital->inputs;
            c.option_underlying.clear();
            if (settings.option_underlying)
            {
                // Each European option's own path of P, exercised where it
                // ends in the money.
                c.option_underlying.resize(set.size());
                for (std::size_t j = 0; j < set.size(); ++j)
                    if (c.trades[j].option && !cube.option_underlying[set[j]].empty())
                        c.option_underlying[j] = OptionUnderlyingPaths{cube.option_underlying[set[j]], true};
            }
            std::tie(result.capital, result.weighted_capital) = capital_and_cost(
                funded, cube.times, c, dynamic ? &*dynamic : nullptr, cost_of_capital, pool);
        }
        if (request.running_weights)
        {
            // C: the collateral held, as xva_report() reads it.
            const std::vector<Real> held =
                request.csa ? discounted_collateral_paths(cube, *request.csa, set) : std::vector<Real>{};
            const std::size_t m = funded.dates();
            WelfordAccumulator borrowed, lent, both, collateral_sum;
            for (std::size_t p = 0; p < funded.paths; ++p)
            {
                Real b = 0.0, l = 0.0, c = 0.0;
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real u = funded.discount_weight[p * m + r] * funded.trade_values[0][p * m + r];
                    if (!on_borrowed.empty() && u > 0.0)
                        b += on_borrowed[r] * u;
                    if (!on_lent.empty() && u < 0.0)
                        l += on_lent[r] * u;
                    if (!on_collateral.empty() && !held.empty())
                        c += on_collateral[r] * held[p * m + r];
                }
                borrowed.add(b);
                lent.add(l);
                both.add(b + l);
                collateral_sum.add(c);
            }
            result.funding_positive = to_estimate(borrowed);
            result.funding_negative = to_estimate(lent);
            result.funding = to_estimate(both);
            result.weighted_collateral = to_estimate(collateral_sum);
        }
        if (dynamic)
        {
            const InitialMargin &posted = dynamic_posted ? *dynamic_posted : *dynamic;
            result.initial_margin_today = dynamic->today;
            result.expected_initial_margin = dynamic->expected;
            result.initial_margin_posted_today = posted.today;
            result.expected_initial_margin_posted = posted.expected;
            const std::size_t m = netted.dates();
            std::vector<WelfordAccumulator> by_date(m);
            WelfordAccumulator cost;
            for (std::size_t p = 0; p < netted.paths; ++p)
            {
                Real sum = 0.0;
                for (std::size_t r = 0; r < m; ++r)
                {
                    const Real w = netted.discount_weight[p * m + r];
                    by_date[r].add(w * dynamic->margin[p * m + r]);
                    // The MVA is the cost of what is posted.
                    if (!on_margin.empty())
                        sum += on_margin[r] * (w * posted.margin[p * m + r]);
                }
                cost.add(sum);
            }
            for (const WelfordAccumulator &d : by_date)
            {
                result.discounted_expected_initial_margin.push_back(d.mean);
                result.discounted_expected_initial_margin_error.push_back(d.std_error());
            }
            result.weighted_margin = to_estimate(cost);
            add_fit_noise(*request.margin_model, on_margin, result);
        }
        if (request.wrong_way)
        {
            // The report's own survival (risk/wrong_way_risk.hpp), solved on
            // the cube's grid: the reference the device is held to.
            const NettingSetWrongWay &ww = *request.wrong_way;
            const PathwiseSurvival q = wrong_way_survival(cube, set, ww.counterparty, ww.b);
            result.wrong_way_a = q.a;
            const bool noisy = ww.hazard_noise_in_errors && !q.a.empty();
            const HazardCalibration solved{q, cube.discount_weight, ww.counterparty};
            auto [positive, negative] = wrong_way_sums(netted, q, on_wrong_way_positive, on_wrong_way_negative);
            result.wrong_way_positive = mean_of(
                PathSums{positive, noisy ? wrong_way_noise(netted, solved, on_wrong_way_positive, true)
                                         : std::vector<Real>{}});
            result.wrong_way_negative = mean_of(
                PathSums{negative, noisy ? wrong_way_noise(netted, solved, on_wrong_way_negative, false)
                                         : std::vector<Real>{}});
            if (request.contributions)
            {
                result.contributions = cpu_contributions(
                    cube, request, set, netted, on_positive,
                    [&](const ExposurePaths &paths, const std::vector<std::size_t> &trades,
                        const ExposurePaths &subset)
                    {
                        const PathwiseSurvival own = wrong_way_survival(paths, trades, ww.counterparty, ww.b);
                        PathSums s;
                        s.x = wrong_way_sums(subset, own, on_wrong_way_positive, on_wrong_way_negative).first;
                        if (noisy)
                            s.noise = wrong_way_noise(subset, {own, cube.discount_weight, ww.counterparty}, on_wrong_way_positive, true);
                        return s;
                    });
                if (!request.csa)
                    wrong_way_euler(cube, set, netted, q, ww, on_wrong_way_positive, noisy, result.contributions);
            }
        }
        else if (request.contributions)
            result.contributions =
                cpu_contributions(cube, request, set, netted, on_positive,
                                  [&](const ExposurePaths &, const std::vector<std::size_t> &, const ExposurePaths &subset)
                                  { return PathSums{positive_sums(subset, on_positive), {}}; });
        return result;
    }

    DynamicInitialMargin HullWhiteExposureEngine::fit_initial_margin(ExposureSimulationSettings settings,
                                                                     const Csa &csa,
                                                                     const std::vector<std::size_t> &trades,
                                                                     const DimSettings &margin,
                                                                     std::size_t pilot_paths, ThreadPool *pool)
    {
        csa.validate();
        settings.grid.margin_period_of_risk = csa.margin_period_of_risk;
        settings.paths = pilot_paths > 0 ? pilot_paths : std::clamp<std::size_t>(settings.paths, 10000, 20000);
        // A stream the run never draws, as the regression pilot's.
        settings.seed = ~settings.seed;
        settings.keep_cashflows = true;
        settings.simm = false;
        std::vector<std::size_t> set = trades;
        if (set.empty())
        {
            set.resize(trades_.size());
            std::iota(set.begin(), set.end(), std::size_t{0});
        }
        return DynamicInitialMargin::fit(simulate(settings, pool), csa.margin_period_of_risk, set, margin, pool);
    }

} // namespace quantModeling
