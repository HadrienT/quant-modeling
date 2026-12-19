#include "quantModeling/market/heston_calibration.hpp"

#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>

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
        /// The exact route's polish ends when no quote's gap between the
        /// exact route and the stand-in moved by more than this between two
        /// rounds, in vol: 0.001 bp.
        constexpr Real kExactGapTol = 1e-7;
        /// Rounds before the polish falls back on the exact route's own
        /// Levenberg-Marquardt, stopped at a relative cost change of 1e-6
        /// (5e-7 of the fit's RMSE). SPY and AAPL take one or two.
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
                                                   std::optional<HullWhiteRatesForEquity> rates)
        : quotes_(std::move(quotes)), n_quotes_(quotes_.size()), cos_(cos), rates_(rates)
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
        for (const Slice &s : slices_)
        {
            const std::vector<Real> calls =
                !rates_ ? heston_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, true, cos_)
                : exact ? hhw_exact_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, true, cos_)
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
        const std::vector<Real> model = model_prices(unpack(params), false);
        std::vector<Real> r(n_quotes_);
        for (std::size_t i = 0; i < n_quotes_; ++i)
            r[i] = (model[i] - market_price_[i]) / market_vega_[i];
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
                                    const std::vector<const HestonSurfaceObjective *> &polishes = {});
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
        //   the two (polish_on_the_gap());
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
        const HestonSurfaceObjective exact(std::move(quotes), spot, rate, dividend, cos, rates);
        return calibrate(search, settings, {&linear, &exact});
    }

    namespace
    {
        /// A cheap objective plus a fixed correction of each residual.
        class ShiftedObjective final : public calibration::ObjectiveFunction
        {
          public:
            ShiftedObjective(const HestonSurfaceObjective &base, std::vector<Real> shift)
                : base_(base), shift_(std::move(shift)) {}

            std::size_t num_params() const override { return base_.num_params(); }
            std::size_t num_residuals() const override { return base_.num_residuals(); }
            std::vector<Real> residuals(const std::vector<Real> &params) const override
            {
                std::vector<Real> r = base_.residuals(params);
                for (std::size_t i = 0; i < r.size(); ++i)
                    r[i] += shift_[i];
                return r;
            }
            std::vector<Real> weights() const override { return base_.weights(); }
            std::vector<Real> lower_bounds() const override { return base_.lower_bounds(); }
            std::vector<Real> upper_bounds() const override { return base_.upper_bounds(); }

          private:
            const HestonSurfaceObjective &base_;
            std::vector<Real> shift_;
        };

        /**
         * The fit on the exact route from the stand-in's optimum, at two or
         * three exact surfaces instead of the twenty a finite-difference
         * Jacobian asks for (#769). The gap exact - stand-in is a few bp and
         * hardly moves with the parameters: hold it, refit stand-in + gap,
         * measure the gap again there, until it stops moving. The fixed point
         * has the exact route's residuals; its gradient differs from the
         * exact fit's by the gap's own derivative only. False when the gap
         * has not settled.
         */
        bool polish_on_the_gap(const HestonSurfaceObjective &stand_in, const HestonSurfaceObjective &exact,
                               const calibration::LevenbergMarquardtSettings &settings,
                               calibration::CalibrationReport &report)
        {
            const auto start = std::chrono::steady_clock::now();
            std::vector<Real> params = report.params, residuals;
            const auto gap_at = [&](const std::vector<Real> &p)
            {
                residuals = exact.residuals(p);
                std::vector<Real> gap = stand_in.residuals(p);
                for (std::size_t i = 0; i < gap.size(); ++i)
                    gap[i] = residuals[i] - gap[i];
                return gap;
            };
            std::vector<Real> gap = gap_at(params);
            std::size_t iterations = 0;
            for (std::size_t round = 0; round < kExactGapRounds; ++round)
            {
                const calibration::CalibrationReport fit =
                    calibration::levenberg_marquardt(ShiftedObjective(stand_in, gap), params, settings);
                iterations += fit.iterations;
                params = fit.params;
                std::vector<Real> next = gap_at(params);
                Real moved = 0.0;
                for (std::size_t i = 0; i < gap.size(); ++i)
                {
                    if (!std::isfinite(next[i]))
                        return false;
                    moved = std::max(moved, std::fabs(next[i] - gap[i]));
                }
                gap = std::move(next);
                if (moved > kExactGapTol)
                    continue;
                report.params = params;
                report.iterations = iterations;
                report.converged = fit.converged;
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

        HestonCalibration calibrate(const HestonSurfaceObjective &search,
                                    const calibration::LevenbergMarquardtSettings &settings,
                                    const std::vector<const HestonSurfaceObjective *> &polishes)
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
                rest.max_iterations = std::max<std::size_t>(
                    1, settings.max_iterations > searched.iterations ? settings.max_iterations - searched.iterations
                                                                     : 1);
                // One start: the CPUs go to the Jacobian's five columns.
                rest.jacobian_threads = std::min<std::size_t>(objective.num_params(), multi.threads);
                const bool on_the_gap = polish->exact_route() && previous != nullptr &&
                                        polish_on_the_gap(*previous, *polish, rest, result.report);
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
