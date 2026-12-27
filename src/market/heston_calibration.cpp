#include "quantModeling/market/heston_calibration.hpp"

#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace quantModeling
{

    namespace
    {
        /// A vega this small (relative to the forward) means the quote says
        /// nothing about volatility; the floor keeps its residual finite.
        constexpr Real kRelativeVegaFloor = 1e-8;
        /// Scouting iterations per start, and starts kept to convergence.
        constexpr std::size_t kScoutIterations = 10;
        constexpr std::size_t kFinalists = 2;
        /// Iterations each polish may use, however many the search took (#862):
        /// from a search stopped at its cap, 5 to 10 reach the exact route's
        /// optimum, by its tolerance (WP 34 "§ #862").
        constexpr std::size_t kPolishIterations = 20;
        /// The exact route's polish ends when every quote's gap between the
        /// exact route and the stand-in is the one predicted to within this,
        /// in vol: 0.001 bp.
        constexpr Real kExactGapTol = 1e-7;
        /// Relative parameter bump of the gap's slope. From 0.1 % to 3 % the
        /// fit stays within 0.032 bp of the exact route's own (WP 34 "§ #789").
        constexpr Real kGapSlopeBump = 0.01;
        /// Rounds before the polish falls back on the exact route's own
        /// Levenberg-Marquardt, stopped at a relative cost change of 1e-6
        /// (5e-7 of the fit's RMSE). SPY takes one.
        constexpr std::size_t kExactGapRounds = 6;
        constexpr Real kExactPolishCostTol = 1e-6;
    } // namespace

    calibration::LevenbergMarquardtSettings heston_lm_settings()
    {
        calibration::LevenbergMarquardtSettings s;
        s.central_differences = false;
        s.cost_tol = 1e-9;
        s.gradient_tol = 1e-7;
        s.max_iterations = 100;
        return s;
    }

    HestonSurfaceObjective::HestonSurfaceObjective(std::vector<HestonCalibrationQuote> quotes,
                                                   Real spot, Real rate, Real dividend,
                                                   const HestonCOSSettings &cos,
                                                   std::optional<HullWhiteRatesForEquity> rates,
                                                   const HestonHullWhitePdeSettings &pde)
        : quotes_(std::move(quotes)), n_quotes_(quotes_.size()), cos_(cos), rates_(rates), pde_(pde)
    {
        if (quotes_.empty())
            throw InvalidInput("calibrate_heston: no quotes to fit");
        if (!(spot > 0.0))
            throw InvalidInput("calibrate_heston: spot must be > 0");

        std::map<Real, std::size_t> slice_of_ttm;
        for (std::size_t i = 0; i < quotes_.size(); ++i)
        {
            const HestonCalibrationQuote &q = quotes_[i];
            if (!(q.strike > 0.0) || !(q.ttm > 0.0) || !(q.implied_vol > 0.0))
                throw InvalidInput("calibrate_heston: every quote needs strike, ttm and implied_vol > 0");
            auto [it, inserted] = slice_of_ttm.emplace(q.ttm, slices_.size());
            if (inserted)
                slices_.push_back(Slice{q.ttm, spot * std::exp((rate - dividend) * q.ttm), std::exp(-rate * q.ttm), {}, {}});
            Slice &s = slices_[it->second];
            s.index.push_back(i);
            s.strikes.push_back(q.strike);
        }

        market_price_.resize(n_quotes_);
        market_vega_.resize(n_quotes_);
        is_call_.resize(n_quotes_);
        for (const Slice &s : slices_)
            for (std::size_t j = 0; j < s.index.size(); ++j)
            {
                const std::size_t i = s.index[j];
                const HestonCalibrationQuote &q = quotes_[i];
                const Real call = black76_call_price(s.forward, q.strike, s.ttm, q.implied_vol, s.discount);
                is_call_[i] = q.strike >= s.forward;
                market_price_[i] = is_call_[i] ? call : call - s.discount * (s.forward - q.strike);
                market_vega_[i] = std::max(black76_vega(s.forward, q.strike, s.ttm, q.implied_vol, s.discount),
                                           kRelativeVegaFloor * s.forward);
            }
    }

    bool HestonSurfaceObjective::exact_route() const noexcept
    {
        // Without rates correlations H1-HW is exact, and in closed form.
        return rates_ && rates_->approximation == HestonHullWhiteApproximation::Exact &&
               (rates_->rho_spot != 0.0 || rates_->rho_variance != 0.0);
    }

    std::vector<Real> HestonSurfaceObjective::model_prices(const HestonParams &p, bool calls_only) const
    {
        std::vector<Real> out(n_quotes_);
        const bool exact = exact_route();
        // The route's prices, or NaN where it has none: a series that has not
        // converged (WP 34 "§ #852", "§ #851") or a put outside its bounds.
        const auto exact_calls = [&](const Slice &s)
        {
            std::vector<Real> puts = hhw_exact_unfloored_puts(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, cos_, pde_);
            if (first_put_outside_its_bounds(puts, s.forward, s.strikes, s.ttm, s.discount) < puts.size())
                return std::vector<Real>(puts.size(), std::numeric_limits<Real>::quiet_NaN());
            return cos_prices_from_puts(std::move(puts), s.forward, s.strikes, s.discount, true);
        };
        const auto heston_calls = [&](const Slice &s)
        {
            // A region without a value next to the optimum would hold the fit at
            // its edge: up to eight times the terms before giving up (#851).
            HestonCOSSettings cos = cos_;
            for (std::size_t more = 1; more <= 8; more *= 2)
            {
                cos.max_terms = more * cos_.max_terms;
                try
                {
                    return heston_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, true, cos);
                }
                catch (const COSSeriesNotConverged &)
                {
                }
            }
            return std::vector<Real>(s.strikes.size(), std::numeric_limits<Real>::quiet_NaN());
        };
        for (const Slice &s : slices_)
        {
            const std::vector<Real> calls =
                !rates_ ? heston_calls(s)
                : exact ? exact_calls(s)
                : rates_->approximation == HestonHullWhiteApproximation::H2
                    ? h2hw_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, true, cos_)
                : rates_->approximation == HestonHullWhiteApproximation::H1Linear
                    ? h1linear_hw_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, true, cos_)
                    : h1hw_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, true, cos_);
            for (std::size_t j = 0; j < s.index.size(); ++j)
            {
                const std::size_t i = s.index[j];
                out[i] = (calls_only || is_call_[i])
                             ? calls[j]
                             : calls[j] - s.discount * (s.forward - s.strikes[j]);
            }
        }
        return out;
    }

    std::vector<Real> HestonSurfaceObjective::residuals(const std::vector<Real> &params) const
    {
        // An infinite cost, which Levenberg-Marquardt never steps to (#829).
        const std::vector<Real> no_value(n_quotes_, std::numeric_limits<Real>::infinity());
        std::vector<Real> model;
        try
        {
            model = model_prices(unpack(params), false);
        }
        catch (const HestonHullWhiteApproximationRefused &)
        {
            return no_value;
        }
        std::vector<Real> r(n_quotes_);
        for (std::size_t i = 0; i < n_quotes_; ++i)
        {
            if (!std::isfinite(model[i]))
                return no_value;
            r[i] = (model[i] - market_price_[i]) / market_vega_[i];
        }
        return r;
    }

    std::vector<Real> HestonSurfaceObjective::weights() const
    {
        std::vector<Real> w(n_quotes_);
        for (std::size_t i = 0; i < n_quotes_; ++i)
            w[i] = quotes_[i].weight;
        return w;
    }

    // Bounds wide enough for any listed equity underlying (instantaneous and
    // long-run vol up to ~140 %), tight enough to keep the characteristic
    // function well conditioned: kappa and xi bounded away from 0.
    std::vector<Real> HestonSurfaceObjective::lower_bounds() const
    {
        Real rho_lo = -0.99;
        if (rates_)
            rho_lo = std::max(rho_lo, spot_variance_correlation_interval(rates_->rho_spot, rates_->rho_variance).lo + 1e-3);
        return {1e-4, 0.05, 1e-4, 0.05, rho_lo};
    }

    std::vector<Real> HestonSurfaceObjective::upper_bounds() const
    {
        Real rho_hi = 0.99;
        if (rates_)
            rho_hi = std::min(rho_hi, spot_variance_correlation_interval(rates_->rho_spot, rates_->rho_variance).hi - 1e-3);
        return {2.0, 15.0, 2.0, 4.0, rho_hi};
    }

    HestonParams HestonSurfaceObjective::unpack(const std::vector<Real> &params) noexcept
    {
        HestonParams p;
        p.v0 = params[0];
        p.kappa = params[1];
        p.theta = params[2];
        p.xi = params[3];
        p.rho = params[4];
        return p;
    }

    std::vector<Real> HestonSurfaceObjective::pack(const HestonParams &p)
    {
        return {p.v0, p.kappa, p.theta, p.xi, p.rho};
    }

    std::vector<std::vector<Real>> HestonSurfaceObjective::initial_guess_candidates() const
    {
        const Slice &shortest = *std::min_element(
            slices_.begin(), slices_.end(), [](const Slice &a, const Slice &b)
            { return a.ttm < b.ttm; });
        std::size_t atm = shortest.index.front();
        for (const std::size_t i : shortest.index)
            if (std::fabs(std::log(quotes_[i].strike / shortest.forward)) <
                std::fabs(std::log(quotes_[atm].strike / shortest.forward)))
                atm = i;
        const Real var0 = quotes_[atm].implied_vol * quotes_[atm].implied_vol;

        const Real rho_lo = lower_bounds()[4], rho_hi = upper_bounds()[4];
        std::vector<std::vector<Real>> candidates;
        for (const Real kappa0 : {1.0, 4.0})
            for (const Real xi0 : {0.3, 1.0})
                for (const Real rho0 : {-0.7, -0.3})
                    candidates.push_back({var0, kappa0, var0, xi0, std::clamp(rho0, rho_lo, rho_hi)});
        return candidates;
    }

    std::vector<Real> HestonSurfaceObjective::implied_vol_errors(const HestonParams &p) const
    {
        const std::vector<Real> calls = model_prices(p, true);
        std::vector<Real> err(n_quotes_, std::numeric_limits<Real>::quiet_NaN());
        for (const Slice &s : slices_)
            for (std::size_t j = 0; j < s.index.size(); ++j)
            {
                const std::size_t i = s.index[j];
                const Real iv = black76_implied_vol(calls[i], s.forward, s.strikes[j], s.ttm, s.discount);
                if (std::isfinite(iv))
                    err[i] = iv - quotes_[i].implied_vol;
            }
        return err;
    }

    namespace
    {
        HestonCalibration calibrate(const HestonSurfaceObjective &objective,
                                    const calibration::LevenbergMarquardtSettings &settings,
                                    const std::vector<const HestonSurfaceObjective *> &polishes = {},
                                    const HestonSurfaceObjective *exact_for_slope = nullptr);
    } // namespace

    HestonCalibration calibrate_heston(
        std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const calibration::LevenbergMarquardtSettings &settings,
        const HestonCOSSettings &cos)
    {
        return calibrate(HestonSurfaceObjective(std::move(quotes), spot, rate, dividend, cos), settings);
    }

    HestonCalibration calibrate_heston_hull_white(
        std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const HullWhiteRatesForEquity &rates,
        const calibration::LevenbergMarquardtSettings &settings,
        const HestonCOSSettings &cos)
    {
        const CorrelationInterval band = spot_variance_correlation_interval(rates.rho_spot, rates.rho_variance);
        if (!(rates.rho_spot > -1.0 && rates.rho_spot < 1.0 && rates.rho_variance > -1.0 && rates.rho_variance < 1.0))
            throw InvalidInput("calibrate_heston_hull_white: rho_{S,r} and rho_{v,r} must lie in (-1, 1)");
        if (!(band.hi - band.lo > 2e-3))
            throw InvalidInput("calibrate_heston_hull_white: no rho_{S,v} keeps the correlation matrix positive "
                               "semi-definite");
        if (rates.approximation == HestonHullWhiteApproximation::H2)
            return calibrate(HestonSurfaceObjective(std::move(quotes), spot, rate, dividend, cos, rates), settings);
        // The multi-start search runs on H1-HW at rho_{v,r} = 0, whose
        // characteristic function is in closed form, and Levenberg-Marquardt
        // then polishes its winner on the approximation and rho_{v,r} asked
        // for, which prices every quote of the result:
        // - the exact route (#769) costs about twice the linear stand-in, so it
        //   only corrects the stand-in's own optimum, through the gap between
        //   the two and that gap's slope, read on the PDE's coarser grid, a
        //   fifth of the cells x steps (polish_on_the_gap());
        // - the linear stand-in costs about eight H1-HW evaluations per
        //   characteristic-function call (36 Riccati intervals against a
        //   closed form), and the two fits' optima differ by a few bp of vol
        //   at most (WP 34 "§ #714");
        // - at rho_{v,r} != 0 H1-HW integrates a time-dependent coefficient
        //   numerically, 4 to 5 times the closed form's cost, and the optimum
        //   moves little with rho_{v,r} (SPY: kappa 3.05 -> 3.17, the other
        //   parameters by under 1 %), so the eight starts need not pay it
        //   (#746 item 3; measured in WP 34 "§ #746").
        // Each polish starts from the previous stage's winner clamped into its
        // own rho_{S,v} band, which depends on rho_{v,r}.
        // With both correlations at 0 H1-HW is the model itself.
        HullWhiteRatesForEquity scout = rates;
        scout.approximation = HestonHullWhiteApproximation::H1;
        scout.rho_variance = 0.0;
        if (rates.rho_variance == 0.0 &&
            (rates.approximation == HestonHullWhiteApproximation::H1 ||
             (rates.approximation == HestonHullWhiteApproximation::Exact && rates.rho_spot == 0.0)))
            return calibrate(HestonSurfaceObjective(std::move(quotes), spot, rate, dividend, cos, rates), settings);
        const HestonSurfaceObjective search(quotes, spot, rate, dividend, cos, scout);
        if (rates.approximation != HestonHullWhiteApproximation::Exact)
        {
            const HestonSurfaceObjective polish(std::move(quotes), spot, rate, dividend, cos, rates);
            return calibrate(search, settings, {&polish});
        }
        HullWhiteRatesForEquity stand_in = rates;
        stand_in.approximation = HestonHullWhiteApproximation::H1Linear;
        const HestonSurfaceObjective linear(quotes, spot, rate, dividend, cos, stand_in);
        HestonHullWhitePdeSettings coarse;
        coarse.extrapolate = false;
        const HestonSurfaceObjective slope(quotes, spot, rate, dividend, cos, rates, coarse);
        const HestonSurfaceObjective exact(std::move(quotes), spot, rate, dividend, cos, rates);
        return calibrate(search, settings, {&linear, &exact}, &slope);
    }

    namespace
    {
        /// The gap exact - stand-in of each residual, to first order around
        /// `at`: value + slope (params - at), slope quotes x parameters.
        struct LinearGap
        {
            std::vector<Real> at;
            std::vector<Real> value;
            std::vector<std::vector<Real>> slope; ///< one column per parameter

            std::vector<Real> operator()(const std::vector<Real> &params) const
            {
                std::vector<Real> g = value;
                for (std::size_t j = 0; j < slope.size(); ++j)
                    for (std::size_t i = 0; i < g.size(); ++i)
                        g[i] += slope[j][i] * (params[j] - at[j]);
                return g;
            }
        };

        /// The stand-in plus the gap.
        class CorrectedObjective final : public calibration::ObjectiveFunction
        {
          public:
            CorrectedObjective(const HestonSurfaceObjective &base, const LinearGap &gap)
                : base_(base), gap_(gap) {}

            std::size_t num_params() const override { return base_.num_params(); }
            std::size_t num_residuals() const override { return base_.num_residuals(); }
            std::vector<Real> residuals(const std::vector<Real> &params) const override
            {
                std::vector<Real> r = base_.residuals(params);
                const std::vector<Real> g = gap_(params);
                for (std::size_t i = 0; i < r.size(); ++i)
                    r[i] += g[i];
                return r;
            }
            std::vector<Real> weights() const override { return base_.weights(); }
            std::vector<Real> lower_bounds() const override { return base_.lower_bounds(); }
            std::vector<Real> upper_bounds() const override { return base_.upper_bounds(); }

          private:
            const HestonSurfaceObjective &base_;
            const LinearGap &gap_;
        };

        std::vector<Real> gap_between(const std::vector<Real> &exact, const std::vector<Real> &stand_in)
        {
            std::vector<Real> gap(exact.size());
            for (std::size_t i = 0; i < gap.size(); ++i)
                gap[i] = exact[i] - stand_in[i];
            return gap;
        }

        /// d(exact - stand-in) / d(parameters) at `params`, by one-sided
        /// differences inside the bounds, on at most `threads` threads; `stop`
        /// is read before each batch of points.
        std::vector<std::vector<Real>> gap_slope(const HestonSurfaceObjective &stand_in,
                                                 const HestonSurfaceObjective &exact,
                                                 const std::vector<Real> &params, std::size_t threads,
                                                 const calibration::StopTest &stop)
        {
            const std::vector<Real> upper = stand_in.upper_bounds();
            const std::size_t n = params.size();
            // n bumped points, then the base point.
            std::vector<std::vector<Real>> at(n + 1, params), gap(n + 1);
            for (std::size_t j = 0; j < n; ++j)
            {
                const Real h = kGapSlopeBump * std::fabs(params[j]);
                at[j][j] += params[j] + h <= upper[j] ? h : -h;
            }
            const auto point = [&](std::size_t k)
            { gap[k] = gap_between(exact.residuals(at[k]), stand_in.residuals(at[k])); };
            const std::size_t batch = std::max<std::size_t>(1, threads);
            for (std::size_t first = 0; first <= n; first += batch)
            {
                calibration::check_stop(stop);
                std::vector<std::future<void>> others;
                for (std::size_t k = first + 1; k < std::min(n + 1, first + batch); ++k)
                    others.push_back(std::async(std::launch::async, point, k));
                point(first);
                for (auto &f : others)
                    f.get();
            }
            std::vector<std::vector<Real>> slope(n, std::vector<Real>(stand_in.num_residuals(), 0.0));
            for (std::size_t j = 0; j < n; ++j)
                if (const Real h = at[j][j] - params[j]; h != 0.0)
                    for (std::size_t i = 0; i < slope[j].size(); ++i)
                        slope[j][i] = (gap[j][i] - gap[n][i]) / h;
            return slope;
        }

        /**
         * The fit on the exact route from the stand-in's optimum, without a
         * Jacobian of the exact surface per iteration (#769). The gap
         * exact - stand-in is a few bp and nearly linear in the parameters:
         * measure it and its slope there, refit stand-in + gap, measure the
         * gap again at the new optimum, until it is the one predicted. The
         * fixed point has the exact route's residuals, and its gradient to
         * the slope's own error. With the gap held constant, as before #789,
         * the gradient missed the slope's term, which a surface badly fitted
         * makes large: 0.4 bp of vol on one quote.
         * `exact_for_slope` prices the slope only, on a coarser grid: it
         * corrects a correction. False when the gap has not settled.
         */
        bool polish_on_the_gap(const HestonSurfaceObjective &stand_in, const HestonSurfaceObjective &exact,
                               const HestonSurfaceObjective &exact_for_slope,
                               const calibration::LevenbergMarquardtSettings &settings,
                               calibration::CalibrationReport &report)
        {
            const auto start = std::chrono::steady_clock::now();
            std::vector<Real> residuals = exact.residuals(report.params);
            LinearGap gap{report.params, gap_between(residuals, stand_in.residuals(report.params)), {}};
            gap.slope = gap_slope(stand_in, exact_for_slope, report.params, settings.jacobian_threads, settings.stop);
            // Either route may have no price at a bumped point (#829).
            for (const std::vector<Real> &column : gap.slope)
                for (const Real g : column)
                    if (!std::isfinite(g))
                        return false;
            std::size_t iterations = 0;
            for (std::size_t round = 0; round < kExactGapRounds; ++round)
            {
                const calibration::CalibrationReport fit =
                    calibration::levenberg_marquardt(CorrectedObjective(stand_in, gap), gap.at, settings);
                iterations += fit.iterations;
                if (fit.met_no_value) // held at the edge of the stand-in's region
                    return false;
                const std::vector<Real> predicted = gap(fit.params);
                residuals = exact.residuals(fit.params);
                std::vector<Real> measured = gap_between(residuals, stand_in.residuals(fit.params));
                Real missed = 0.0;
                for (std::size_t i = 0; i < measured.size(); ++i)
                {
                    if (!std::isfinite(measured[i]))
                        return false;
                    missed = std::max(missed, std::fabs(measured[i] - predicted[i]));
                }
                gap.at = fit.params;
                gap.value = std::move(measured);
                if (!(missed <= kExactGapTol))
                    continue;
                report.params = fit.params;
                report.iterations = iterations;
                report.converged = fit.converged;
                report.met_no_value = fit.met_no_value;
                Real sq = 0.0;
                report.worst_residual = 0.0;
                for (const Real r : residuals)
                {
                    sq += r * r;
                    report.worst_residual = std::max(report.worst_residual, std::fabs(r));
                }
                report.rmse = std::sqrt(sq / static_cast<Real>(residuals.size()));
                report.wall_time_seconds =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                return true;
            }
            return false;
        }

        /// Whether `params` is still one of `starts`, to 5 % on each of v0,
        /// kappa, theta and xi: on a quiet surface ten iterations moved it by
        /// 1 %. rho is left out: every stage clamps it to its own band.
        bool at_a_start(const std::vector<Real> &params, const std::vector<std::vector<Real>> &starts)
        {
            return std::any_of(starts.begin(), starts.end(), [&](const std::vector<Real> &start)
                               { return std::equal(params.begin(), params.begin() + 4, start.begin(), [](Real p, Real s)
                                                   { return std::fabs(p - s) <= 0.05 * std::fabs(s); }); });
        }

        HestonCalibration calibrate(const HestonSurfaceObjective &search,
                                    const calibration::LevenbergMarquardtSettings &settings,
                                    const std::vector<const HestonSurfaceObjective *> &polishes,
                                    const HestonSurfaceObjective *exact_for_slope)
        {
            const HestonSurfaceObjective &objective = polishes.empty() ? search : *polishes.back();
            const auto candidates = search.initial_guess_candidates();

            HestonCalibration result;
            result.n_quotes = objective.num_residuals();
            result.n_starts = candidates.size();

            // The starts run in parallel, at most one per CPU actually available
            // (in the API's container, 2 -- not the host's 56); the reported
            // iterations are the winning start's over both legs (#715).
            calibration::MultiStartSettings multi;
            multi.scout_iterations = kScoutIterations;
            multi.finalists = kFinalists;
            multi.threads = std::max<std::size_t>(1, available_cpus());
            result.report = calibration::multi_start_levenberg_marquardt(search, candidates, settings, multi);
            const HestonSurfaceObjective *previous = nullptr;
            for (const HestonSurfaceObjective *polish : polishes)
            {
                // The report is the last polish's, its iterations and wall
                // time those of every stage.
                const calibration::CalibrationReport searched = result.report;
                calibration::LevenbergMarquardtSettings rest = settings;
                // What the search left of the budget, and enough to finish
                // when it left less (#862).
                const std::size_t left = settings.max_iterations - std::min(settings.max_iterations, searched.iterations);
                rest.max_iterations = std::max(left, std::min(settings.max_iterations, kPolishIterations));
                // One start: the CPUs go to the Jacobian's five columns.
                rest.jacobian_threads = std::min<std::size_t>(objective.num_params(), multi.threads);
                const bool on_the_gap = polish->exact_route() && previous != nullptr &&
                                        polish_on_the_gap(*previous, *polish, *exact_for_slope, rest, result.report);
                previous = polish;
                if (!on_the_gap)
                {
                    if (polish->exact_route())
                        rest.cost_tol = std::max(rest.cost_tol, kExactPolishCostTol);
                    result.report = calibration::levenberg_marquardt(*polish, searched.params, rest);
                }
                result.report.iterations += searched.iterations;
                result.report.wall_time_seconds += searched.wall_time_seconds;
            }
            result.params = HestonSurfaceObjective::unpack(result.report.params);
            result.feller = feller_condition_satisfied(result.params);

            result.n_maturities = objective.num_maturities();

            // A quote whose model price has no Black-76 implied vol is counted in
            // n_unpriced, never folded into the RMSE as a silent zero.
            Real sq = 0.0;
            std::size_t n = 0;
            result.iv_errors = objective.implied_vol_errors(result.params);
            // Held at a starting guess by points without a price: the guess
            // may reprice the surface to 1 vol point and is still no fit.
            if (result.report.met_no_value && at_a_start(result.report.params, candidates))
            {
                std::ostringstream what;
                what << "the fit never left its starting guess (kappa = " << result.params.kappa << ", xi = " << result.params.xi
                     << "): the model has no price at the points next to it, so nothing was fitted to this surface";
                throw InvalidInput(what.str());
            }
            for (const Real e : result.iv_errors)
            {
                if (!std::isfinite(e))
                {
                    ++result.n_unpriced;
                    continue;
                }
                result.iv_worst = std::max(result.iv_worst, std::fabs(e));
                sq += e * e;
                ++n;
            }
            result.iv_rmse = n > 0 ? std::sqrt(sq / static_cast<Real>(n))
                                   : std::numeric_limits<Real>::quiet_NaN();
            return result;
        }
    } // namespace

} // namespace quantModeling
