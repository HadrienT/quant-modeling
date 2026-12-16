#include "quantModeling/market/heston_calibration.hpp"

#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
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

    std::vector<Real> HestonSurfaceObjective::model_prices(const HestonParams &p, bool calls_only) const
    {
        std::vector<Real> out(n_quotes_);
        for (const Slice &s : slices_)
        {
            const std::vector<Real> calls =
                !rates_ ? heston_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, true, cos_)
                : rates_->approximation == HestonHullWhiteApproximation::H2
                    ? h2hw_cos_prices(s.forward, s.strikes, s.ttm, s.discount, p, *rates_, true, cos_)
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
                                    const calibration::LevenbergMarquardtSettings &settings);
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
        return calibrate(HestonSurfaceObjective(std::move(quotes), spot, rate, dividend, cos, rates), settings);
    }

    namespace
    {
        HestonCalibration calibrate(const HestonSurfaceObjective &objective,
                                    const calibration::LevenbergMarquardtSettings &settings)
        {
            const auto candidates = objective.initial_guess_candidates();

            HestonCalibration result;
            result.n_quotes = objective.num_residuals();
            result.n_starts = candidates.size();

            const auto t0 = std::chrono::steady_clock::now();
            // The starts are independent and the objective is read-only: they run
            // in parallel, at most one per CPU actually available (in the API's
            // container, 2 -- not the host's 56).
            const std::size_t threads = std::max<std::size_t>(1, available_cpus());
            auto run_all = [&](const std::vector<std::vector<Real>> &starts,
                               const calibration::LevenbergMarquardtSettings &s)
            {
                std::vector<calibration::CalibrationReport> out(starts.size());
                for (std::size_t first = 0; first < starts.size(); first += threads)
                {
                    std::vector<std::future<calibration::CalibrationReport>> runs;
                    for (std::size_t i = first; i < std::min(starts.size(), first + threads); ++i)
                        runs.push_back(std::async(std::launch::async, [&objective, &s, start = starts[i]]
                                                  { return calibration::levenberg_marquardt(objective, start, s); }));
                    for (std::size_t i = 0; i < runs.size(); ++i)
                        out[first + i] = runs[i].get();
                }
                return out;
            };

            // Scouting: a few iterations from every start (the kappa/xi valley is
            // flat, so a single start is not reliable)...
            calibration::LevenbergMarquardtSettings scout = settings;
            scout.max_iterations = std::min<std::size_t>(settings.max_iterations, kScoutIterations);
            std::vector<calibration::CalibrationReport> scouted = run_all(candidates, scout);
            std::stable_sort(scouted.begin(), scouted.end(), [](const auto &a, const auto &b)
                             { return a.rmse < b.rmse; });
            // ... then the most promising go on to convergence.
            std::vector<std::vector<Real>> finalists;
            for (std::size_t i = 0; i < std::min<std::size_t>(kFinalists, scouted.size()); ++i)
                finalists.push_back(scouted[i].params);
            std::vector<calibration::CalibrationReport> finals = run_all(finalists, settings);

            Real best = std::numeric_limits<Real>::infinity();
            for (auto &report : finals)
                if (report.rmse < best)
                {
                    best = report.rmse;
                    result.report = std::move(report);
                }
            result.report.wall_time_seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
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
