// Python bindings, market (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/engines/mc/path_distribution.hpp"
#include "quantModeling/engines/mc/path_simulation.hpp"
#include "quantModeling/engines/mc/sabr_path_distribution.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#include "quantModeling/market/fx_conventions.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/market/jump_calibration.hpp"
#include "quantModeling/market/sabr_calibration.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/engines/pde/sabr_pde_2d.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/market/superbucket.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/engines/analytic/curve_closed_forms.hpp"
#include "quantModeling/market/vol_surface_pipeline.hpp"
#include "quantModeling/market/rough_bergomi_calibration.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <array>
#include <atomic>
#include <thread>
#include <map>
#include <tuple>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;

// ── Rough Bergomi (market/rough_bergomi_calibration.hpp) ─────────────────────

static py::dict calibrate_rough_bergomi_impl(const std::vector<std::tuple<double, double, double>> &targets,
                                             const std::vector<double> &ttm,
                                             const std::vector<double> &total_variance, int n_paths,
                                             int steps_per_year, std::uint64_t seed, const py::object &cancel)
{
    using namespace quantModeling;
    const calibration::StopTest stop = stop_test(cancel);
    std::vector<RoughBergomiTarget> t;
    for (const auto &[T, k, v] : targets)
        t.push_back({T, k, v});
    RoughBergomiSurfaceSettings mc;
    mc.n_paths = n_paths;
    mc.steps_per_year = steps_per_year;
    mc.seed = seed;
    RoughBergomiCalibration c;
    {
        py::gil_scoped_release release;
        c = calibrate_rough_bergomi(t, ttm, total_variance, mc, kRoughBergomiStart, stop);
    }
    py::dict out;
    out["H"] = c.params.H;
    out["eta"] = c.params.eta;
    out["rho"] = c.params.rho;
    out["xi_times"] = c.xi.times;
    out["xi_values"] = c.xi.xi;
    out["xi_floored"] = c.xi_floored;
    out["iv_rmse"] = c.iv_rmse;
    out["iv_worst"] = c.iv_worst;
    out["n_quotes"] = c.n_quotes;
    out["n_unpriced"] = c.n_unpriced;
    out["iterations"] = c.report.iterations;
    out["converged"] = c.report.converged;
    out["seconds"] = c.report.wall_time_seconds;
    out["model_vols"] = c.model_vols;
    out["model_vol_errors"] = c.model_vol_errors;
    return out;
}

// The implied-vol errors of given rough Bergomi parameters on the targets a
// calibration fitted (issue #402, a model scenario): the same surface, the
// same paths (seed, steps) and the same forward variance, so the calibrated
// parameters give the calibration's own errors.
static py::dict rough_bergomi_iv_errors_impl(const std::vector<std::tuple<double, double, double>> &targets,
                                             const std::vector<double> &xi_times,
                                             const std::vector<double> &xi_values, double H, double eta,
                                             double rho, int n_paths, int steps_per_year, std::uint64_t seed)
{
    using namespace quantModeling;
    if (targets.empty())
        throw std::invalid_argument("rough_bergomi_iv_errors: no target");
    std::vector<RoughBergomiQuote> quotes;
    for (const auto &[T, k, v] : targets)
        quotes.push_back({T, k});
    RoughBergomiSurfaceSettings mc;
    mc.n_paths = n_paths;
    mc.steps_per_year = steps_per_year;
    mc.seed = seed;
    RoughBergomiParams params;
    params.H = H;
    params.eta = eta;
    params.rho = rho;
    const ForwardVarianceCurve xi{xi_times, xi_values};
    RoughBergomiSurface s;
    {
        py::gil_scoped_release release;
        s = rough_bergomi_surface(params, xi, quotes, mc);
    }
    std::vector<double> errors;
    double sum2 = 0.0, worst = 0.0;
    int n = 0;
    for (std::size_t i = 0; i < targets.size(); ++i)
    {
        const double v = s.implied_vols[i];
        const double e = std::isfinite(v) ? v - std::get<2>(targets[i]) : std::numeric_limits<double>::quiet_NaN();
        errors.push_back(e);
        if (std::isfinite(e))
        {
            sum2 += e * e;
            worst = std::max(worst, std::abs(e));
            ++n;
        }
    }
    py::dict out;
    out["iv_rmse"] = n > 0 ? std::sqrt(sum2 / n) : std::numeric_limits<double>::quiet_NaN();
    out["iv_worst"] = worst;
    out["n_quotes"] = n;
    out["n_unpriced"] = static_cast<int>(targets.size()) - n;
    out["iv_errors"] = errors;
    return out;
}

// ── Vol surface calibration: raw quotes -> SVI per maturity -> Dupire grid ──
//
// Replaces api/app/local_vol/{fetcher,cleaner,iv_surface,dupire,cpp_bridge}.py
// and routers/market_iv_surface.py's independent yfinance/griddata path: one
// C++ pipeline, called from Python with the raw quotes it already has (from
// data-ingest's Postgres or a live yfinance fetch), returning a grid in
// exactly the K_grid/T_grid/sigma_loc_flat shape LocalVolInput above expects.

static quantModeling::SurfaceModel surface_model_of(const std::string &name, const char *caller)
{
    if (name == "svi")
        return quantModeling::SurfaceModel::SVI;
    if (name == "essvi")
        return quantModeling::SurfaceModel::ESSVI;
    if (name == "andreasen_huge")
        return quantModeling::SurfaceModel::AndreasenHuge;
    throw std::invalid_argument(std::string(caller) + ": surface_model is 'svi', 'essvi' or 'andreasen_huge'");
}

static py::dict calibrate_vol_surface_impl(
    std::vector<quantModeling::RawOptionQuote> quotes,
    quantModeling::Real spot, quantModeling::Real rate, quantModeling::Real dividend,
    quantModeling::Real k_min, quantModeling::Real k_max,
    std::size_t n_strikes, std::size_t n_maturities, std::size_t min_quotes_per_slice,
    const quantModeling::CleaningParams &cleaning_params, const std::string &surface_model,
    double essvi_forward_smoothing, double essvi_min_forward_vol, const std::vector<double> &forward_times,
    const std::vector<double> &forwards, const std::vector<double> &forward_dfs, double essvi_grid_k_min,
    double ah_smoothing)
{
    const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
    quantModeling::ESSVICalibrationSettings essvi;
    essvi.forward_smoothing = essvi_forward_smoothing;
    essvi.min_forward_vol = essvi_min_forward_vol;
    quantModeling::AndreasenHugeSettings andreasen_huge;
    andreasen_huge.smoothing = ah_smoothing;
    const quantModeling::SurfaceModel model = surface_model_of(surface_model, "calibrate_vol_surface");
    const auto result = quantModeling::calibrate_vol_surface(
        std::move(quotes), spot, rate, dividend, k_min, k_max, n_strikes, n_maturities,
        min_quotes_per_slice, cleaning_params, {}, {}, {},
        model, essvi, curve ? &*curve : nullptr, essvi_grid_k_min, andreasen_huge);

    py::list slices;
    for (const auto &s : result.slices)
    {
        py::dict sd;
        sd["ttm"] = static_cast<double>(s.ttm);
        sd["a"] = static_cast<double>(s.params.a);
        sd["b"] = static_cast<double>(s.params.b);
        sd["rho"] = static_cast<double>(s.params.rho);
        sd["m"] = static_cast<double>(s.params.m);
        sd["sigma"] = static_cast<double>(s.params.sigma);
        sd["rmse"] = static_cast<double>(s.rmse);
        sd["worst_residual"] = static_cast<double>(s.worst_residual);
        sd["n_quotes"] = s.n_quotes;
        sd["iterations"] = s.iterations;
        sd["converged"] = s.converged;
        sd["butterfly_arbitrage_free"] = s.butterfly_arbitrage_free;
        sd["in_surface"] = s.in_surface;
        sd["in_calibration"] = s.in_calibration;
        // The band the slice's SVI is trusted on (WP 26 §9.3).
        sd["k_lo"] = static_cast<double>(s.band.lo);
        sd["k_hi"] = static_cast<double>(s.band.hi);
        py::list quotes;
        for (const auto &q : s.quotes)
            quotes.append(py::make_tuple(q.log_moneyness, q.market_iv, q.weight));
        sd["quotes"] = quotes;
        if (!s.levels.empty())
        {
            // The local vol fitted on the interval that ends at ttm.
            sd["level_nodes"] = s.level_nodes;
            sd["levels"] = s.levels;
        }
        slices.append(sd);
    }

    py::dict cleaning_stats;
    cleaning_stats["raw_count"] = result.cleaning_stats.raw_count;
    cleaning_stats["after_liquidity"] = result.cleaning_stats.after_liquidity;
    cleaning_stats["after_moneyness"] = result.cleaning_stats.after_moneyness;
    cleaning_stats["after_calendar_arbitrage"] = result.cleaning_stats.after_calendar_arbitrage;
    cleaning_stats["after_butterfly_arbitrage"] = result.cleaning_stats.after_butterfly_arbitrage;
    cleaning_stats["final_count"] = result.cleaning_stats.final_count;

    py::dict out;
    out["cleaning_stats"] = cleaning_stats;
    out["slices"] = slices;
    out["calendar_arbitrage_free"] = result.calendar_arbitrage_free;
    out["K_grid"] = result.K_grid;
    out["T_grid"] = result.T_grid;
    out["sigma_loc_flat"] = result.sigma_loc;
    // The log-moneyness range of the grid above (VolSurfacePipelineResult::
    // k_min in vol_surface_pipeline.hpp), and where the quoted strikes start:
    // a display grid built from `slices` should span [quoted_k_min, k_max]
    // rather than guess its own range.
    out["quoted_k_min"] = static_cast<double>(result.quoted_k_min);
    out["k_min"] = static_cast<double>(result.k_min);
    out["k_max"] = static_cast<double>(result.k_max);
    // What the superbucket needs to rerun the calibration it differentiates.
    out["surface_model"] = surface_model;
    out["essvi_forward_smoothing"] = essvi_forward_smoothing;
    out["essvi_min_forward_vol"] = essvi_min_forward_vol;
    out["ah_smoothing"] = ah_smoothing;
    return out;
}

// ── SABR calibration ─────────────────────────────────────────────────────────

static py::dict calibrate_sabr_slice_impl(
    std::vector<quantModeling::SABRSliceQuote> quotes,
    quantModeling::Real forward, quantModeling::Real ttm, quantModeling::Real beta, const py::object &cancel)
{
    quantModeling::calibration::LevenbergMarquardtSettings settings;
    settings.stop = stop_test(cancel);
    quantModeling::SABRSliceCalibration result;
    {
        py::gil_scoped_release release;
        result = quantModeling::calibrate_sabr_slice(std::move(quotes), forward, ttm, beta, settings);
    }

    py::dict out;
    out["ttm"] = static_cast<double>(result.ttm);
    out["alpha"] = static_cast<double>(result.params.alpha);
    out["beta"] = static_cast<double>(result.params.beta);
    out["rho"] = static_cast<double>(result.params.rho);
    out["nu"] = static_cast<double>(result.params.nu);
    out["rmse"] = static_cast<double>(result.report.rmse);
    out["worst_residual"] = static_cast<double>(result.report.worst_residual);
    out["iterations"] = result.report.iterations;
    out["converged"] = result.report.converged;
    return out;
}

// ── Stochastic-vol calibration: Heston on an implied-vol surface, then the
//    SLV leverage on the Dupire grid of that same surface ───────────────────

// The Hull-White rates of a Heston fit under stochastic rates (issue 616):
// {mean_reversion, sigma, rho, rho_variance}; empty: deterministic rates.
// `approximation`: what prices the quotes, "exact" (issue 769), "linear"
// (issue 714), "h1" or "h2".
static std::optional<quantModeling::HullWhiteRatesForEquity>
hull_white_rates_from_py(const std::map<std::string, double> &hw, const std::string &approximation)
{
    using quantModeling::HestonHullWhiteApproximation;
    static const std::map<std::string, HestonHullWhiteApproximation> kNames{
        {"exact", HestonHullWhiteApproximation::Exact},
        {"linear", HestonHullWhiteApproximation::H1Linear},
        {"h1", HestonHullWhiteApproximation::H1},
        {"h2", HestonHullWhiteApproximation::H2}};
    const auto name = kNames.find(approximation);
    if (name == kNames.end())
        throw std::invalid_argument("hull_white_approximation: 'exact', 'linear', 'h1' or 'h2', not '" +
                                    approximation + "'");
    if (hw.empty())
        return std::nullopt;
    const auto get = [&](const char *k)
    {
        const auto it = hw.find(k);
        if (it == hw.end())
            throw std::invalid_argument(std::string("hull_white: missing '") + k + "'");
        return it->second;
    };
    return quantModeling::HullWhiteRatesForEquity{get("mean_reversion"), get("sigma"), get("rho"),
                                                  get("rho_variance"), name->second};
}

static py::dict calibrate_heston_impl(const std::vector<double> &strikes,
                                      const std::vector<double> &ttms,
                                      const std::vector<double> &implied_vols,
                                      double spot, double rate, double dividend,
                                      const std::map<std::string, double> &hull_white,
                                      const std::string &hull_white_approximation, const py::object &cancel)
{
    using namespace quantModeling;
    if (strikes.size() != ttms.size() || strikes.size() != implied_vols.size())
        throw std::invalid_argument("calibrate_heston: strikes, ttms and implied_vols must have the same length");

    std::vector<HestonCalibrationQuote> quotes;
    quotes.reserve(strikes.size());
    for (std::size_t i = 0; i < strikes.size(); ++i)
        quotes.push_back({strikes[i], ttms[i], implied_vols[i], 1.0});

    calibration::LevenbergMarquardtSettings settings = heston_lm_settings();
    settings.stop = stop_test(cancel);
    HestonCalibration res;
    {
        py::gil_scoped_release release;
        const auto rates = hull_white_rates_from_py(hull_white, hull_white_approximation);
        res = rates ? calibrate_heston_hull_white(std::move(quotes), spot, rate, dividend, *rates, settings)
                    : calibrate_heston(std::move(quotes), spot, rate, dividend, settings);
    }

    py::dict out;
    out["v0"] = res.params.v0;
    out["kappa"] = res.params.kappa;
    out["theta"] = res.params.theta;
    out["xi"] = res.params.xi;
    out["rho"] = res.params.rho;
    out["iv_rmse"] = res.iv_rmse;
    out["iv_worst"] = res.iv_worst;
    out["n_quotes"] = res.n_quotes;
    out["n_unpriced"] = res.n_unpriced;
    out["n_maturities"] = res.n_maturities;
    out["n_starts"] = res.n_starts;
    out["iterations"] = res.report.iterations;
    out["converged"] = res.report.converged;
    out["feller"] = res.feller;
    out["wall_time_seconds"] = res.report.wall_time_seconds;
    out["iv_errors"] = res.iv_errors; // per quote, input order; NaN: unpriced
    return out;
}

static quantModeling::JumpModel jump_model_from_py(const std::string &model)
{
    if (model == "bates")
        return quantModeling::JumpModel::Bates;
    if (model == "merton")
        return quantModeling::JumpModel::Merton;
    if (model == "kou")
        return quantModeling::JumpModel::Kou;
    throw std::invalid_argument("jump model '" + model + "': expected 'bates', 'merton' or 'kou'");
}

static std::vector<quantModeling::HestonCalibrationQuote> surface_quotes(const std::vector<double> &strikes,
                                                                         const std::vector<double> &ttms,
                                                                         const std::vector<double> &implied_vols)
{
    if (strikes.size() != ttms.size() || strikes.size() != implied_vols.size())
        throw std::invalid_argument("strikes, ttms and implied_vols must have the same length");
    std::vector<quantModeling::HestonCalibrationQuote> quotes;
    quotes.reserve(strikes.size());
    for (std::size_t i = 0; i < strikes.size(); ++i)
        quotes.push_back({strikes[i], ttms[i], implied_vols[i], 1.0});
    return quotes;
}

static py::dict jump_params_to_py(quantModeling::JumpModel model, const std::vector<double> &params)
{
    py::dict out;
    const std::vector<std::string> &names = quantModeling::jump_parameter_names(model);
    for (std::size_t j = 0; j < names.size(); ++j)
        out[py::str(names[j])] = params[j];
    return out;
}

static std::vector<double> jump_params_from_py(quantModeling::JumpModel model,
                                               const std::map<std::string, double> &params)
{
    std::vector<double> out;
    for (const std::string &name : quantModeling::jump_parameter_names(model))
    {
        const auto it = params.find(name);
        if (it == params.end())
            throw std::invalid_argument("jump model: missing '" + name + "'");
        out.push_back(it->second);
    }
    return out;
}

// Bates, Merton or Kou fitted to a surface (market/jump_calibration.hpp).
static py::dict calibrate_jumps_impl(const std::string &model, const std::vector<double> &strikes,
                                     const std::vector<double> &ttms, const std::vector<double> &implied_vols,
                                     double spot, double rate, double dividend,
                                     const std::map<std::string, double> &heston,
                                     const std::vector<double> &profile_intensities, double prior_weight,
                                     const py::object &cancel)
{
    using namespace quantModeling;
    const JumpModel m = jump_model_from_py(model);
    const auto quotes = surface_quotes(strikes, ttms, implied_vols);
    std::optional<HestonParams> start;
    if (!heston.empty())
        start = heston_from_py(heston);
    calibration::LevenbergMarquardtSettings settings = heston_lm_settings();
    settings.stop = stop_test(cancel);
    JumpCalibration res;
    {
        py::gil_scoped_release release;
        res = calibrate_jumps(m, quotes, spot, rate, dividend, profile_intensities, start, settings, prior_weight);
    }
    py::dict out;
    out["params"] = jump_params_to_py(m, res.params);
    out["iv_rmse"] = res.iv_rmse;
    out["iv_worst"] = res.iv_worst;
    out["n_quotes"] = res.n_quotes;
    out["n_unpriced"] = res.n_unpriced;
    out["n_maturities"] = res.n_maturities;
    out["n_starts"] = res.n_starts;
    out["iterations"] = res.report.iterations;
    out["converged"] = res.report.converged;
    out["iv_errors"] = res.iv_errors;
    py::list profile;
    for (const JumpProfilePoint &p : res.profile)
    {
        py::dict point;
        point["params"] = jump_params_to_py(m, p.params);
        point["iv_rmse"] = p.iv_rmse;
        profile.append(point);
    }
    out["profile"] = profile;
    return out;
}

static py::dict jump_iv_errors_impl(const std::string &model, const std::vector<double> &strikes,
                                    const std::vector<double> &ttms, const std::vector<double> &implied_vols,
                                    double spot, double rate, double dividend,
                                    const std::map<std::string, double> &params)
{
    using namespace quantModeling;
    const JumpModel m = jump_model_from_py(model);
    const JumpSurfaceObjective objective(m, surface_quotes(strikes, ttms, implied_vols), spot, rate, dividend);
    const std::vector<Real> errors = objective.implied_vol_errors(jump_params_from_py(m, params));
    double sq = 0.0, worst = 0.0;
    std::size_t n = 0;
    for (const Real e : errors)
        if (std::isfinite(e))
        {
            sq += e * e;
            worst = std::max(worst, std::fabs(e));
            ++n;
        }
    py::dict out;
    out["iv_rmse"] = n > 0 ? std::sqrt(sq / static_cast<double>(n)) : std::numeric_limits<double>::quiet_NaN();
    out["iv_worst"] = worst;
    out["n_quotes"] = n;
    out["n_unpriced"] = errors.size() - n;
    out["iv_errors"] = errors;
    return out;
}

// The implied-vol errors of given Heston parameters on a surface (issue
// #402, a model scenario): the objective the calibration fits, so the
// calibrated parameters give the calibration's own iv_rmse and iv_worst.
static py::dict heston_iv_errors_impl(const std::vector<double> &strikes, const std::vector<double> &ttms,
                                      const std::vector<double> &implied_vols, double spot, double rate,
                                      double dividend, const std::map<std::string, double> &heston,
                                      const std::map<std::string, double> &hull_white,
                                      const std::string &hull_white_approximation)
{
    using namespace quantModeling;
    if (strikes.size() != ttms.size() || strikes.size() != implied_vols.size())
        throw std::invalid_argument("heston_iv_errors: strikes, ttms and implied_vols must have the same length");
    std::vector<HestonCalibrationQuote> quotes;
    for (std::size_t i = 0; i < strikes.size(); ++i)
        quotes.push_back({strikes[i], ttms[i], implied_vols[i], 1.0});
    auto at = [&](const char *k)
    {
        const auto it = heston.find(k);
        if (it == heston.end())
            throw std::invalid_argument(std::string("heston_iv_errors: missing '") + k + "'");
        return it->second;
    };
    HestonParams p;
    p.v0 = at("v0");
    p.kappa = at("kappa");
    p.theta = at("theta");
    p.xi = at("xi");
    p.rho = at("rho");
    std::vector<Real> errors;
    {
        py::gil_scoped_release release;
        const HestonSurfaceObjective objective(std::move(quotes), spot, rate, dividend, {},
                                               hull_white_rates_from_py(hull_white, hull_white_approximation));
        errors = objective.implied_vol_errors(p);
    }
    double sum2 = 0.0, worst = 0.0;
    int n = 0;
    for (const Real e : errors)
        if (std::isfinite(e))
        {
            sum2 += e * e;
            worst = std::max(worst, std::abs(e));
            ++n;
        }
    py::dict out;
    out["iv_rmse"] = n > 0 ? std::sqrt(sum2 / n) : std::numeric_limits<double>::quiet_NaN();
    out["iv_worst"] = worst;
    out["n_quotes"] = n;
    out["n_unpriced"] = static_cast<int>(errors.size()) - n;
    out["iv_errors"] = errors;
    out["feller"] = feller_condition_satisfied(p);
    return out;
}

static py::dict calibrate_slv_leverage_impl(double spot, double rate, double dividend,
                                            const std::map<std::string, double> &heston,
                                            const std::vector<double> &K_grid,
                                            const std::vector<double> &T_grid,
                                            const std::vector<double> &sigma_loc_flat,
                                            std::size_t n_particles, int seed,
                                            const std::vector<double> &forward_times,
                                            const std::vector<double> &forwards,
                                            const std::vector<double> &forward_dfs,
                                            double tikhonov_tau, double max_dt,
                                            std::size_t threads, const std::string &device)
{
    using namespace quantModeling;
    const HestonParams h = heston_from_py(heston);
    SLVCalibrationSettings settings;
    settings.n_particles = n_particles;
    settings.tikhonov_tau = tikhonov_tau;
    if (!(max_dt > 0.0))
        throw std::invalid_argument("calibrate_slv_leverage: max_dt must be > 0");
    settings.max_dt = max_dt;
    settings.threads = threads;
    settings.seed = static_cast<std::uint64_t>(seed > 0 ? seed : 1);
    if (device == "cpu")
        settings.device = SLVCalibrationDevice::cpu;
    else if (device == "gpu")
        settings.device = SLVCalibrationDevice::gpu;
    else if (device == "auto")
        settings.device = SLVCalibrationDevice::automatic;
    else
        throw std::invalid_argument("calibrate_slv_leverage: device must be cpu, gpu or auto");

    SLVLeverageGrid grid;
    {
        py::gil_scoped_release release;
        const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
        grid = calibrate_slv_leverage(spot, rate, dividend, h, K_grid, T_grid,
                                      sigma_loc_flat, settings, curve ? &*curve : nullptr);
    }
    py::dict out;
    out["K_grid"] = grid.K_grid;
    out["T_grid"] = grid.T_grid;
    out["leverage_flat"] = grid.leverage;
    out["n_particles"] = settings.n_particles;
    out["clamped_mass"] = grid.clamped_mass;
    out["on_gpu"] = grid.on_gpu;
    // The clamp a bucket's estimate is held to where E[v|S] is unreliable:
    // a caller can count how much of the grid sits on it.
    out["leverage_floor"] = settings.leverage_floor;
    out["leverage_cap"] = settings.leverage_cap;
    return out;
}

// ── Dupire superbucket (lot 17h): dV/dsigma_loc -> dV/d(quoted implied vol) ─

static py::dict dupire_superbucket_impl(const py::list &slices_py, double spot, double rate,
                                        double dividend, double k_min, double k_max,
                                        std::size_t n_strikes, std::size_t n_maturities,
                                        const std::vector<double> &dV_dsigma_loc,
                                        const std::string &surface_model, double essvi_forward_smoothing,
                                        double essvi_min_forward_vol, const std::vector<double> &forward_times,
                                        const std::vector<double> &forwards,
                                        const std::vector<double> &forward_dfs, double ah_smoothing)
{
    using namespace quantModeling;
    const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
    const SurfaceModel model = surface_model_of(surface_model, "dupire_superbucket");
    std::vector<AndreasenHugeSlice> ah_slices;
    std::vector<SVISliceCalibration> slices;
    std::vector<std::vector<SVISliceQuote>> quotes;
    std::vector<Real> ttms;
    std::vector<std::array<Real, 3>> reported; // eSSVI: in_surface slices' (theta, rho, psi), as reported
    std::vector<std::size_t> reported_at;
    for (const py::handle h : slices_py)
    {
        const py::dict d = py::reinterpret_borrow<py::dict>(h);
        if (model == SurfaceModel::AndreasenHuge)
        {
            // The expiries the local vol was fitted to, with their levels:
            // nothing is recalibrated.
            if (!d["in_calibration"].cast<bool>())
                continue;
            AndreasenHugeSlice s;
            s.ttm = d["ttm"].cast<double>();
            s.nodes = d["level_nodes"].cast<std::vector<double>>();
            s.levels = d["levels"].cast<std::vector<double>>();
            ah_slices.push_back(std::move(s));
            std::vector<SVISliceQuote> q;
            for (const py::handle t : d["quotes"].cast<py::list>())
            {
                const auto [k, iv, w] = t.cast<std::tuple<double, double, double>>();
                q.push_back({k, iv, w});
            }
            quotes.push_back(std::move(q));
            continue;
        }
        if (surface_model == "essvi")
        {
            // Every slice the eSSVI calibration read, in its order.
            if (!d.contains("in_calibration") || !d["in_calibration"].cast<bool>())
                continue;
            std::vector<SVISliceQuote> q;
            for (const py::handle t : d["quotes"].cast<py::list>())
            {
                const auto [k, iv, w] = t.cast<std::tuple<double, double, double>>();
                q.push_back({k, iv, w});
            }
            if (d["in_surface"].cast<bool>())
            {
                // back from raw SVI: psi = 2 b, theta = w(0)
                const SVIParams p{d["a"].cast<double>(), d["b"].cast<double>(), d["rho"].cast<double>(),
                                  d["m"].cast<double>(), d["sigma"].cast<double>()};
                reported.push_back({svi_total_variance(0.0, p), p.rho, 2.0 * p.b});
                reported_at.push_back(ttms.size());
            }
            ttms.push_back(d["ttm"].cast<double>());
            quotes.push_back(std::move(q));
            continue;
        }
        // Only the slices the grid was built from (calibrate_vol_surface's
        // select_surface_slices); a slice left out moves no local vol.
        if (d.contains("in_surface") && !d["in_surface"].cast<bool>())
            continue;
        SVISliceCalibration c;
        c.ttm = d["ttm"].cast<double>();
        c.params = SVIParams{d["a"].cast<double>(), d["b"].cast<double>(),
                             d["rho"].cast<double>(), d["m"].cast<double>(),
                             d["sigma"].cast<double>()};
        std::vector<SVISliceQuote> q;
        for (const py::handle t : d["quotes"].cast<py::list>())
        {
            const auto [k, iv, w] = t.cast<std::tuple<double, double, double>>();
            q.push_back({k, iv, w});
        }
        slices.push_back(c);
        quotes.push_back(std::move(q));
    }
    SuperbucketResult r;
    if (model == SurfaceModel::AndreasenHuge)
    {
        AndreasenHugeSettings settings;
        settings.smoothing = ah_smoothing;
        py::gil_scoped_release release;
        r = andreasen_huge_superbucket(quotes, AndreasenHugeSurface(std::move(ah_slices)), settings, spot, rate,
                                       dividend, k_min, k_max, n_strikes, n_maturities, dV_dsigma_loc,
                                       curve ? &*curve : nullptr);
    }
    else if (surface_model == "essvi")
    {
        ESSVICalibrationSettings settings;
        settings.forward_smoothing = essvi_forward_smoothing;
        settings.min_forward_vol = essvi_min_forward_vol;
        {
            py::gil_scoped_release release;
            // The calibration the superbucket reruns must be the one the grid
            // came from: same slices, same settings, same parameters.
            const std::vector<ESSVISliceFit> fits = calibrate_essvi_slices(quotes, ttms, settings);
            const std::vector<bool> pillar = essvi_surface_pillars(fits, settings.surface_min_relative_gap);
            std::size_t next = 0;
            for (std::size_t s = 0; s < fits.size(); ++s)
            {
                if (!fits[s].feasible || !pillar[s])
                    continue;
                if (next >= reported.size() || reported_at[next] != s)
                    throw InvalidInput("dupire_superbucket: the slices are not the ones this eSSVI calibration keeps");
                const ESSVIParams &p = fits[s].params;
                const std::array<Real, 3> want{p.theta, p.rho, p.psi};
                for (std::size_t j = 0; j < 3; ++j)
                    if (std::fabs(want[j] - reported[next][j]) > 1e-9 * (1.0 + std::fabs(want[j])))
                        throw InvalidInput("dupire_superbucket: the eSSVI settings differ from the calibration's");
                ++next;
            }
            if (next != reported.size())
                throw InvalidInput("dupire_superbucket: the slices are not the ones this eSSVI calibration keeps");
            r = essvi_superbucket(quotes, ttms, settings, spot, rate, dividend, k_min, k_max, n_strikes, n_maturities,
                                  dV_dsigma_loc, {}, curve ? &*curve : nullptr);
        }
    }
    else
    {
        py::gil_scoped_release release;
        r = dupire_superbucket(slices, quotes, spot, rate, dividend, k_min, k_max, n_strikes,
                               n_maturities, dV_dsigma_loc, {}, curve ? &*curve : nullptr);
    }
    py::list rows;
    for (const QuoteVega &v : r.quotes)
    {
        py::dict d;
        d["slice"] = v.slice;
        d["ttm"] = v.ttm;
        d["log_moneyness"] = v.log_moneyness;
        d["strike"] = v.strike;
        d["implied_vol"] = v.implied_vol;
        d["vega"] = v.vega;
        rows.append(d);
    }
    py::dict out;
    out["quotes"] = rows;
    out["dV_dsvi"] = r.dV_dsvi;
    out["at_bound"] = r.at_bound;
    out["dV_dessvi"] = r.dV_dessvi;
    return out;
}

static py::dict smile_to_py(const quantModeling::SmileEstimate &s)
{
    py::dict d;
    d["date"] = s.date;
    d["ttm"] = s.ttm;
    d["forward"] = s.forward;
    d["moneyness"] = s.moneyness;
    d["strikes"] = s.strikes;
    d["prices"] = s.prices;
    d["price_stderr"] = s.price_stderr;
    d["implied_vols"] = s.implied_vols;
    d["iv_stderr"] = s.iv_stderr;
    d["absorbed"] = s.absorbed;
    return d;
}

static py::dict distribution_to_py(const quantModeling::PathDistribution &r)
{
    py::dict out;
    out["time_grid"] = r.time_grid;
    out["n_paths"] = r.n_paths;
    out["paths"] = r.paths;
    out["vols"] = r.vols;
    out["has_vol"] = r.has_vol;
    out["quantile_levels"] = r.quantile_levels;
    out["spot_quantiles"] = r.spot_quantiles;
    out["vol_quantiles"] = r.vol_quantiles;
    out["deflated_mean"] = r.deflated_mean;
    out["deflated_stderr"] = r.deflated_stderr;
    out["deflated_exact"] = r.deflated_exact;
    out["atm_vol"] = r.atm_vol;
    out["atm_vol_stderr"] = r.atm_vol_stderr;
    out["hist_lo"] = r.hist_lo;
    out["hist_hi"] = r.hist_hi;
    out["hist_counts"] = r.hist_counts;
    py::list smiles;
    for (const auto &s : r.smiles)
        smiles.append(smile_to_py(s));
    out["smiles"] = smiles;
    out["forward_smile"] = r.has_forward_smile ? py::object(smile_to_py(r.forward_smile)) : py::none();
    if (r.has_barrier)
    {
        py::dict b;
        b["price"] = r.barrier_price;
        b["stderr"] = r.barrier_stderr;
        b["vanilla_price"] = r.vanilla_price;
        b["vanilla_stderr"] = r.vanilla_stderr;
        out["barrier"] = b;
    }
    else
        out["barrier"] = py::none();
    out["device"] = r.device;
    out["device_note"] = r.device_note;
    return out;
}

namespace
{
    /// closed_form_on_curve (WP 32 F6): a library closed form on the
    /// market's forward curve, with its risk per pillar.
    py::dict closed_form_on_curve_impl(const std::string &product, double spot, double rate, double vol,
                                       double strike, double maturity, bool is_call, double payout,
                                       const std::vector<double> &forward_times, const std::vector<double> &forwards,
                                       const std::vector<double> &forward_dfs, const std::vector<double> &fixings,
                                       bool geometric)
    {
        using namespace quantModeling;
        const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
        if (!curve)
            throw std::invalid_argument("closed_form_on_curve: forward_times are required");
        const ForwardCurve &c = *curve;
        CurveClosedForm v;
        if (product == "vanilla")
            v = black_scholes_vanilla(c, vol, strike, maturity, is_call);
        else if (product == "digital")
            v = black_scholes_digital(c, vol, strike, maturity, is_call, payout);
        else if (product == "forward")
            v = equity_forward(c, strike, maturity);
        else if (product == "asian")
            v = geometric ? geometric_asian(c, vol, strike, is_call, fixings, maturity)
                          : arithmetic_asian_levy(c, vol, strike, is_call, fixings, maturity);
        else
            throw std::invalid_argument("closed_form_on_curve: product is vanilla, digital, forward or asian");
        const auto [rho, dq] = curve_parallel_risks(v.sensitivity);
        py::list pillars;
        for (const PillarRisk &p : curve_pillar_risks(c, v.sensitivity))
        {
            py::dict d;
            d["label"] = p.label;
            d["value"] = p.value;
            pillars.append(d);
        }
        py::dict out;
        out["price"] = v.price;
        out["forward"] = c.forward(maturity);
        out["discount"] = c.discount(maturity);
        out["rho"] = rho;
        out["dividend_risk"] = dq;
        out["pillars"] = pillars;
        return out;
    }

    /// heston_closed_form_on_curve (#380): a Heston European on the
    /// market's forward curve, with every risk the scripted Heston Monte
    /// Carlo reports, labelled as it labels them.
    py::dict heston_closed_form_on_curve_impl(const std::string &kind, double spot, double rate, double dividend,
                                              const py::dict &heston, double strike, double maturity, double units,
                                              const std::vector<double> &forward_times,
                                              const std::vector<double> &forwards,
                                              const std::vector<double> &forward_dfs)
    {
        using namespace quantModeling;
        const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
        const ForwardCurve c = curve ? *curve : ForwardCurve::flat(spot, rate, dividend);
        HestonCurveClosedForm v;
        if (kind == "stock")
        {
            // units x S(T): units DF F, linear in F
            v.value = equity_forward(c, 0.0, maturity);
            v.value.price *= units;
            for (auto &e : v.value.sensitivity.log_forward)
                e.second *= units;
            for (auto &e : v.value.sensitivity.log_discount)
                e.second *= units;
            v.d2_log_forward = v.value.price;
        }
        else if (kind == "call" || kind == "put")
        {
            const auto at = [&](const char *k)
            { return heston[k].cast<double>(); };
            const HestonParams p{at("v0"), at("kappa"), at("theta"), at("xi"), at("rho")};
            v = heston_vanilla(c, p, strike, maturity, kind == "call", units);
        }
        else
            throw std::invalid_argument("heston_closed_form_on_curve: kind is call, put or stock");
        const Real g1 = v.value.sensitivity.log_forward.front().second;
        const auto [rho, dq] = curve_parallel_risks(v.value.sensitivity);
        py::list pillars;
        for (const PillarRisk &pr : curve_pillar_risks(c, v.value.sensitivity))
        {
            py::dict d;
            d["label"] = pr.label;
            d["value"] = pr.value;
            pillars.append(d);
        }
        py::dict params;
        const char *names[5] = {"v0", "kappa", "theta", "xi", "rho"};
        for (int i = 0; i < 5; ++i)
            params[names[i]] = v.d_params[i];
        py::dict out;
        out["price"] = v.value.price;
        out["forward"] = c.forward(maturity);
        out["discount"] = c.discount(maturity);
        // F(T) moves with the spot, ln F(T) by d ln S
        out["delta"] = g1 / spot;
        out["gamma"] = (v.d2_log_forward - g1) / (spot * spot);
        out["rho"] = rho;
        out["dividend_risk"] = dq;
        out["pillars"] = pillars;
        out["heston"] = params;
        return out;
    }
} // namespace

void register_market(py::module_ &m)
{
    // The equity forward curve (WP 32): what the models will read in place of
    // a scalar rate and dividend yield. Times in years, rates integrated.
    py::class_<quantModeling::ForwardCurve>(m, "ForwardCurve",
                                            "Equity forward curve: spot, forwards F(t) and discount "
                                            "factors DF(t) on pillars (blueprint/wp/32-forward-curve.md).")
        .def(py::init(&quantModeling::ForwardCurve::from_pillars), py::arg("spot"), py::arg("times"),
             py::arg("forwards"), py::arg("discount_factors"),
             "Forwards and discount factors on the same pillars (the market's expiries); ln F and "
             "ln DF linear in t between them, flat carry and forward rate outside.")
        .def_static("flat", &quantModeling::ForwardCurve::flat, py::arg("spot"), py::arg("rate"),
                    py::arg("dividend"), "The flat curve of a scalar rate and dividend yield.")
        .def_property_readonly("spot", &quantModeling::ForwardCurve::spot)
        .def_property_readonly("is_flat", &quantModeling::ForwardCurve::is_flat)
        .def("forward", &quantModeling::ForwardCurve::forward, py::arg("t"), "F(t).")
        .def("discount", &quantModeling::ForwardCurve::discount, py::arg("t"), "DF(t).")
        .def("carry", &quantModeling::ForwardCurve::carry, py::arg("t1"), py::arg("t2"),
             "ln F(t2) / F(t1).")
        .def("rate", &quantModeling::ForwardCurve::rate, py::arg("t1"), py::arg("t2"),
             "ln DF(t1) / DF(t2).")
        .def("dividend", &quantModeling::ForwardCurve::dividend, py::arg("t1"), py::arg("t2"),
             "rate(t1, t2) - carry(t1, t2): the integrated dividend yield, repo included.");

    m.def("closed_form_on_curve", &closed_form_on_curve_impl, py::arg("product"), py::arg("spot"),
          py::arg("rate"), py::arg("vol"), py::arg("strike"), py::arg("maturity"), py::arg("is_call") = true,
          py::arg("payout") = 1.0, py::arg("forward_times") = std::vector<double>{},
          py::arg("forwards") = std::vector<double>{}, py::arg("forward_dfs") = std::vector<double>{},
          py::arg("fixings") = std::vector<double>{}, py::arg("geometric") = false,
          "A Black-Scholes closed form on the market's forward curve (blueprint/wp/32-forward-curve.md F6): "
          "product 'vanilla', 'digital' (payout), 'forward' (S(T) - strike) or 'asian' (fixings, geometric "
          "exact, arithmetic by Levy's moment matching), paid at `maturity`. forward_times / forwards / "
          "forward_dfs as price_script takes them (no forward_dfs: discounted at `rate`). Returns price, "
          "forward and discount at maturity, rho and dividend_risk (parallel shifts) and pillars: "
          "[{label, value}] per pillar, zero[t] and div_yield[t] as the Monte Carlo's, summing to them.");

    m.def("heston_closed_form_on_curve", &heston_closed_form_on_curve_impl, py::arg("kind"), py::arg("spot"),
          py::arg("rate"), py::arg("dividend"), py::arg("heston"), py::arg("strike"), py::arg("maturity"),
          py::arg("units") = 1.0, py::arg("forward_times") = std::vector<double>{},
          py::arg("forwards") = std::vector<double>{}, py::arg("forward_dfs") = std::vector<double>{},
          "A Heston European paid at `maturity` (#380): kind 'call' or 'put' (units x max(+-(S(T) - strike), 0), "
          "the COS price on F(T) and DF(T)) or 'stock' (units x S(T)), on the market's forward curve (none: "
          "flat at rate and dividend). Returns price, forward, discount, delta and gamma in the spot, rho and "
          "dividend_risk (parallel), pillars [{label, value}] labelled as the Monte Carlo's zero[t] and "
          "div_yield[t], and heston {v0, kappa, theta, xi, rho}: the price's derivatives, by central "
          "differences of the closed form.");

    m.def("dupire_superbucket", &dupire_superbucket_impl, py::arg("slices"), py::arg("spot"),
          py::arg("rate"), py::arg("dividend"), py::arg("k_min"), py::arg("k_max"),
          py::arg("n_strikes"), py::arg("n_maturities"), py::arg("dV_dsigma_loc"),
          py::arg("surface_model") = "svi", py::arg("essvi_forward_smoothing") = 0.1,
          py::arg("essvi_min_forward_vol") = 0.05, py::arg("forward_times") = std::vector<double>{},
          py::arg("forwards") = std::vector<double>{}, py::arg("forward_dfs") = std::vector<double>{},
          py::arg("ah_smoothing") = quantModeling::AndreasenHugeSettings{}.smoothing,
          "dV / d(each quoted implied vol) from dV/dsigma_loc (the local-vol AAD "
          "risks, K-major): through Dupire on an AAD tape, then through each SVI "
          "fit by the implicit function theorem (market/superbucket.hpp, lot 17h). "
          "`slices` are calibrate_vol_surface's, with their `quotes`; "
          "surface_model and the eSSVI settings are the calibration's (its result "
          "carries them). With 'essvi', every slice of the eSSVI calibration gets "
          "rows, and the calibration is checked to give the reported slices back "
          "(market/superbucket.hpp, essvi_superbucket; WP 30 E3). With "
          "'andreasen_huge', the fitted expiries' quotes, from their reported "
          "levels; n_maturities is then the number of columns of the grid.");
    m.def("calibrate_heston", &calibrate_heston_impl, py::arg("strikes"),
          py::arg("ttms"), py::arg("implied_vols"), py::arg("spot"), py::arg("rate"),
          py::arg("dividend"), py::arg("hull_white") = std::map<std::string, double>{},
          py::arg("hull_white_approximation") = "exact", py::arg("cancel") = py::none(),
          "Fit Heston (v0, kappa, theta, xi, rho) to an implied-vol surface by "
          "Levenberg-Marquardt on COS prices (market/heston_calibration.hpp). "
          "iv_rmse / iv_worst are the exact implied-vol errors, in vol points. "
          "hull_white = {mean_reversion, sigma, rho, rho_variance}: Heston under "
          "those Hull-White rates (calibrate_heston_hull_white); rho then stays "
          "where the (S, v, r) correlation matrix is positive semi-definite. "
          "hull_white_approximation: what prices the quotes, 'exact' (the model's "
          "own characteristic function, heston_hull_white_exact.hpp), or the affine "
          "approximations 'linear', 'h1' and 'h2' (heston_hull_white_h1.hpp). Those "
          "have no price where they are no distribution: the fit never steps there, "
          "and an InvalidInput names the regime when it has nowhere else to end. "
          "cancel: a callable without argument, read once per iteration; when it returns True the fit "
          "stops with CalibrationStopped. It never changes the result of a fit that is not stopped.");
    m.def("calibrate_jumps", &calibrate_jumps_impl, py::arg("model"), py::arg("strikes"), py::arg("ttms"),
          py::arg("implied_vols"), py::arg("spot"), py::arg("rate"), py::arg("dividend"),
          py::arg("heston") = std::map<std::string, double>{},
          py::arg("profile_intensities") = std::vector<double>{},
          py::arg("prior_weight") = quantModeling::kJumpPriorWeight, py::arg("cancel") = py::none(),
          "Fit a model with jumps to an implied-vol surface (market/jump_calibration.hpp): 'bates' (params v0, "
          "kappa, theta, xi, rho, jump_intensity, jump_mean, jump_vol), 'merton' (sigma, jump_intensity, "
          "jump_mean, jump_vol) or 'kou' (sigma, jump_intensity, jump_prob_up, jump_eta_up, jump_eta_down). "
          "heston: Bates's starting point, fitted here when empty. profile_intensities: refits of the other "
          "parameters with the intensity held at each, `profile` = [{params, iv_rmse}]: settings that reprice "
          "the surface about as well are the calibration's uncertainty. cancel: as calibrate_heston's.");
    m.def("jump_iv_errors", &jump_iv_errors_impl, py::arg("model"), py::arg("strikes"), py::arg("ttms"),
          py::arg("implied_vols"), py::arg("spot"), py::arg("rate"), py::arg("dividend"), py::arg("params"),
          "Implied-vol errors (model - market) of given parameters of a calibrate_jumps model: iv_rmse, iv_worst, "
          "n_quotes, n_unpriced, iv_errors.");
    m.def("heston_iv_errors", &heston_iv_errors_impl, py::arg("strikes"), py::arg("ttms"),
          py::arg("implied_vols"), py::arg("spot"), py::arg("rate"), py::arg("dividend"), py::arg("heston"),
          py::arg("hull_white") = std::map<std::string, double>{}, py::arg("hull_white_approximation") = "exact",
          "Implied-vol errors (model - market, vol points) of given Heston parameters on the surface "
          "calibrate_heston fits: iv_rmse, iv_worst, n_quotes, n_unpriced, iv_errors, feller. RuntimeError where "
          "the approximation asked for is no distribution.");
    m.def("rough_bergomi_iv_errors", &rough_bergomi_iv_errors_impl, py::arg("targets"), py::arg("xi_times"),
          py::arg("xi_values"), py::arg("H"), py::arg("eta"), py::arg("rho"), py::arg("n_paths") = 20000,
          py::arg("steps_per_year") = 400, py::arg("seed") = 1,
          "Implied-vol errors of given rough Bergomi (H, eta, rho) on targets [(ttm, k, vol)] and a "
          "forward variance curve, on the calibration's paths: iv_rmse, iv_worst, n_quotes, iv_errors.");
    m.def(
        "calibrate_slv_leverage_pde",
        [](double spot, double rate, double dividend, const std::map<std::string, double> &heston,
           const std::vector<double> &K_grid, const std::vector<double> &T_grid,
           const std::vector<double> &sigma_loc_flat, const std::vector<double> &forward_times,
           const std::vector<double> &forwards, const std::vector<double> &forward_dfs, std::size_t x_intervals,
           std::size_t v_intervals, double steps_per_year, double x_concentration, std::size_t corrector_iterations)
        {
            using namespace quantModeling;
            const HestonParams h = heston_from_py(heston);
            SLVPdeCalibrationSettings settings;
            settings.x_intervals = x_intervals;
            settings.x_concentration = x_concentration;
            settings.corrector_iterations = corrector_iterations;
            settings.v_intervals = v_intervals;
            settings.steps_per_year = steps_per_year;
            SLVLeverageGrid grid;
            {
                py::gil_scoped_release release;
                const auto curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
                grid = calibrate_slv_leverage_pde(spot, rate, dividend, h, K_grid, T_grid, sigma_loc_flat, settings,
                                                  curve ? &*curve : nullptr);
            }
            py::dict out;
            out["K_grid"] = grid.K_grid;
            out["T_grid"] = grid.T_grid;
            out["leverage_flat"] = grid.leverage;
            out["clamped_mass"] = grid.clamped_mass;
            out["leverage_floor"] = settings.leverage_floor;
            out["leverage_cap"] = settings.leverage_cap;
            out["method"] = std::string("pde");
            return out;
        },
        py::arg("spot"), py::arg("rate"), py::arg("dividend"), py::arg("heston"), py::arg("K_grid"),
        py::arg("T_grid"), py::arg("sigma_loc_flat"), py::arg("forward_times") = std::vector<double>{},
        py::arg("forwards") = std::vector<double>{}, py::arg("forward_dfs") = std::vector<double>{},
        py::arg("x_intervals") = quantModeling::SLVPdeCalibrationSettings{}.x_intervals,
        py::arg("v_intervals") = quantModeling::SLVPdeCalibrationSettings{}.v_intervals,
        py::arg("steps_per_year") = quantModeling::SLVPdeCalibrationSettings{}.steps_per_year,
        py::arg("x_concentration") = quantModeling::SLVPdeCalibrationSettings{}.x_concentration,
        py::arg("corrector_iterations") = quantModeling::SLVPdeCalibrationSettings{}.corrector_iterations,
        "The SLV leverage by the forward Fokker-Planck PDE (WP 33 P4, #456): deterministic, no seed. The same "
        "dict as calibrate_slv_leverage (its own K and T grids, a staircase in T). x_concentration: the x "
        "grid's sinh concentration around the spot, a share of the horizon's sd (#662). corrector_iterations: "
        "each step's leverage re-read from the density averaged over the step, second order in the step "
        "instead of first (#694).");

    m.def("calibrate_slv_leverage", &calibrate_slv_leverage_impl, py::arg("spot"),
          py::arg("rate"), py::arg("dividend"), py::arg("heston"), py::arg("K_grid"),
          py::arg("T_grid"), py::arg("sigma_loc_flat"), py::arg("n_particles") = 50000,
          py::arg("seed") = 1, py::arg("forward_times") = std::vector<double>{},
          py::arg("forwards") = std::vector<double>{}, py::arg("forward_dfs") = std::vector<double>{},
          py::arg("tikhonov_tau") = quantModeling::SLVCalibrationSettings{}.tikhonov_tau,
          py::arg("max_dt") = quantModeling::SLVCalibrationSettings{}.max_dt,
          py::arg("threads") = quantModeling::SLVCalibrationSettings{}.threads,
          py::arg("device") = "cpu",
          "Leverage L(K, T) such that Heston dynamics times L reproduce the "
          "given Dupire grid's marginals (particle method, "
          "market/slv_calibration.hpp). Same K-major layout as sigma_loc_flat. "
          "tikhonov_tau: each column regularised in ln K, chi^2 = tau * strikes "
          "(Morozov's discrepancy principle); 0 for the raw estimate. "
          "max_dt: the particles' step and the returned columns' spacing; pass the "
          "step the SLV is priced on (1 / steps_per_year): the leverage is the "
          "fixed point of that scheme (#432). threads: the particles' threads, 0 for "
          "the hardware's (at most 16); the leverage does not depend on it. "
          "device: cpu, gpu (GpuUnavailable when it cannot) or auto (the GPU when "
          "it can, else the CPU); on_gpu in the result says which ran (#432).");
    m.def("calibrate_rough_bergomi", &calibrate_rough_bergomi_impl, py::arg("targets"), py::arg("ttm"),
          py::arg("total_variance"), py::arg("n_paths") = 20000, py::arg("steps_per_year") = 400,
          py::arg("seed") = 1, py::arg("cancel") = py::none(),
          "Calibrate rough Bergomi (H, eta, rho) to implied vols [(ttm, k = ln K/F, vol)] on the "
          "forward variance curve of the variance-swap total variances w_VS(T) at `ttm`; Monte-Carlo on "
          "common random numbers. cancel: as calibrate_heston's.");
    m.def("calibrate_vol_surface", &calibrate_vol_surface_impl,
          py::arg("quotes"), py::arg("spot"), py::arg("rate"), py::arg("dividend"),
          py::arg("k_min") = -0.6, py::arg("k_max") = 0.6,
          py::arg("n_strikes") = 100, py::arg("n_maturities") = 50,
          py::arg("min_quotes_per_slice") = 6,
          py::arg("cleaning_params") = quantModeling::CleaningParams{}, py::arg("surface_model") = "svi",
          py::arg("essvi_forward_smoothing") = 0.1, py::arg("essvi_min_forward_vol") = 0.05,
          py::arg("forward_times") = std::vector<double>{}, py::arg("forwards") = std::vector<double>{},
          py::arg("forward_dfs") = std::vector<double>{},
          py::arg("essvi_grid_k_min") = quantModeling::kESSVIGridKMin,
          py::arg("ah_smoothing") = quantModeling::AndreasenHugeSettings{}.smoothing,
          "Clean raw option quotes, calibrate one SVI slice per maturity, and build the "
          "Dupire local-vol grid (K_grid/T_grid/sigma_loc_flat) that the local_vol script model consumes. "
          "Raises RuntimeError (InvalidInput) if fewer than 2 maturities have enough clean quotes. "
          "forward_times / forwards / forward_dfs: the market's forward curve (WP 32), at whose "
          "forwards the grid's strikes are placed, K = F(T) e^k; empty: the flat spot e^{(rate - dividend) T}. "
          "essvi_grid_k_min: under 'essvi', how far down in log-moneyness the grid is carried below the lowest "
          "quoted strike, at the same spacing (K_grid then has more than n_strikes nodes). "
          "surface_model: 'svi', 'essvi' or 'andreasen_huge' (market/andreasen_huge.hpp), whose grid has at "
          "least n_strikes strikes and n_maturities maturities; ah_smoothing: its levels' smoothing.");

    // ── LocalVolSurface sub-struct ─────────────────────────────────────────────────────────────
    m.def("calibrate_sabr_slice", &calibrate_sabr_slice_impl,
          py::arg("quotes"), py::arg("forward"), py::arg("ttm"), py::arg("beta") = 0.5,
          py::arg("cancel") = py::none(),
          "Fit SABR (alpha, rho, nu; beta fixed) to one maturity slice's quotes via "
          "Levenberg-Marquardt multi-start. cancel: as calibrate_heston's.");

    // SABR's smile two ways (issue #632): Hagan 2002's expansion and the
    // model's own 2D PDE (engines/pde/sabr_pde_2d.hpp), which converges
    // at any maturity and vol-of-vol, so that the Simulation page shows
    // where the expansion breaks down. One PDE solve per (maturity, strike)
    // pair; the solves are independent and run on `threads` threads (the
    // caller, the API, picks the count).
    m.def(
        "sabr_reference_smile",
        [](double forward, const std::vector<double> &ttms, const std::vector<double> &strikes, double alpha,
           double beta, double rho, double nu, bool pde, std::size_t threads, std::size_t x_intervals,
           std::size_t y_intervals, std::size_t time_steps)
        {
            if (ttms.size() != strikes.size())
                throw std::invalid_argument("sabr_reference_smile: ttms and strikes must have the same length");
            const quantModeling::SABRParams p{alpha, beta, rho, nu};
            quantModeling::SABRPDE2DSettings settings{};
            if (x_intervals)
                settings.x_intervals = x_intervals;
            if (y_intervals)
                settings.y_intervals = y_intervals;
            if (time_steps)
                settings.time_steps = time_steps;
            const std::size_t n = strikes.size();
            constexpr double nan = std::numeric_limits<double>::quiet_NaN();
            std::vector<double> hagan(n), calls(n, nan), pde_iv(n, nan);
            for (std::size_t i = 0; i < n; ++i)
                hagan[i] = quantModeling::sabr_implied_vol(forward, strikes[i], ttms[i], p);
            auto solve = [&](std::size_t i)
            {
                calls[i] =
                    quantModeling::sabr_pde_2d_prices(forward, ttms[i], p, {strikes[i]}, settings).call_prices[0];
            };
            if (pde && n > 0)
            {
                // The first solve on the caller's thread: a bad input raises
                // here instead of terminating in a worker.
                solve(0);
                py::gil_scoped_release release;
                std::atomic<std::size_t> next{1};
                auto work = [&]
                {
                    for (std::size_t i = next++; i < n; i = next++)
                        solve(i);
                };
                std::vector<std::thread> pool;
                for (std::size_t t = 1; t < std::min(std::max<std::size_t>(threads, 1), n); ++t)
                    pool.emplace_back(work);
                work();
                for (auto &t : pool)
                    t.join();
                for (std::size_t i = 0; i < n; ++i)
                    pde_iv[i] = quantModeling::black76_implied_vol(calls[i], forward, strikes[i], ttms[i], 1.0);
            }
            py::dict out;
            out["hagan_iv"] = hagan;
            out["pde_iv"] = pde_iv;
            out["pde_calls"] = calls;
            out["pde_grid"] = py::make_tuple(settings.x_intervals, settings.y_intervals, settings.time_steps);
            return out;
        },
        py::arg("forward"), py::arg("ttms"), py::arg("strikes"), py::arg("alpha"), py::arg("beta"), py::arg("rho"),
        py::arg("nu"), py::arg("pde") = true, py::arg("threads") = 1, py::arg("x_intervals") = 0,
        py::arg("y_intervals") = 0, py::arg("time_steps") = 0,
        "SABR implied lognormal vols at the pairs (ttms[i], strikes[i]): Hagan 2002's expansion "
        "(hagan_iv) and, with pde, the model's 2D PDE (pde_iv, Black-76 on the undiscounted call "
        "pde_calls, NaN outside the no-arbitrage bounds; grid pde_grid = (x, y, time steps)). One "
        "solve per pair, on `threads` threads.");

    // ── Path simulation (display/illustration, not a pricing engine) ────────────────
    m.def(
        "simulate_model_paths",
        [](const std::string &model, double spot, double rate, double dividend, double vol,
           const std::vector<double> &K_grid, const std::vector<double> &T_grid,
           const std::vector<double> &sigma_loc_flat,
           const std::map<std::string, double> &heston,
           const std::vector<double> &leverage_flat, double ttm, std::size_t n_steps,
           long long n_paths, int seed, int steps_per_year)
        {
            using namespace quantModeling;
            scripting::ScriptModelSpec spec;
            spec.model = model;
            spec.spot = spot;
            spec.rate = rate;
            spec.dividend = dividend;
            spec.vol = vol;
            spec.K_grid = K_grid;
            spec.T_grid = T_grid;
            spec.sigma_loc_flat = sigma_loc_flat;
            spec.leverage_flat = leverage_flat;
            if (model == "heston" || model == "slv")
                spec.heston = heston_from_py(heston);
            spec.max_dt = 1.0 / static_cast<double>(std::max(steps_per_year, 1));

            PathSimulationSettings settings;
            settings.n_steps = n_steps;
            settings.n_paths = n_paths;
            settings.seed = static_cast<std::uint64_t>(seed > 0 ? seed : 1);
            SimulatedPaths res;
            {
                py::gil_scoped_release release;
                auto sim = scripting::make_script_model<Real>(spec);
                res = simulate_model_paths(*sim, spot, ttm, settings);
            }
            py::dict out;
            out["time_grid"] = res.time_grid;
            out["paths"] = res.paths;
            return out;
        },
        py::arg("model"), py::arg("spot"), py::arg("rate"), py::arg("dividend"),
        py::arg("vol") = 0.0, py::arg("K_grid") = std::vector<double>{},
        py::arg("T_grid") = std::vector<double>{},
        py::arg("sigma_loc_flat") = std::vector<double>{},
        py::arg("heston") = std::map<std::string, double>{},
        py::arg("leverage_flat") = std::vector<double>{}, py::arg("ttm") = 1.0,
        py::arg("n_steps") = 100, py::arg("n_paths") = 30, py::arg("seed") = 1,
        py::arg("steps_per_year") = 252,
        "Illustrative paths of a script model (black_scholes, local_vol, heston, slv) "
        "with its calibrated inputs, on a regular grid of n_steps dates to ttm.");
    m.def(
        "simulate_path_distribution",
        [](const std::string &model, double spot, double rate, double dividend, double vol,
           const std::vector<double> &K_grid, const std::vector<double> &T_grid,
           const std::vector<double> &sigma_loc_flat,
           const std::map<std::string, double> &heston,
           const std::vector<double> &leverage_flat, const std::map<std::string, double> &sabr,
           double ttm, std::size_t n_steps, long long n_paths, long long n_display, int seed,
           int steps_per_year, const std::vector<double> &quantiles, std::size_t n_bins,
           const std::vector<std::size_t> &smile_dates, const std::vector<double> &smile_moneyness,
           std::size_t forward_start, double barrier, double barrier_strike, const std::string &device)
        {
            using namespace quantModeling;
            if (device != "auto" && device != "cpu" && device != "gpu")
                throw std::invalid_argument("simulate_path_distribution: device must be 'auto', 'cpu' or 'gpu'");
            DistributionSettings settings;
            settings.n_steps = n_steps;
            settings.n_paths = n_paths;
            settings.n_display = n_display;
            settings.seed = static_cast<std::uint64_t>(seed > 0 ? seed : 1);
            settings.quantiles = quantiles;
            settings.n_bins = n_bins;
            settings.smile_dates = smile_dates;
            settings.smile_moneyness = smile_moneyness;
            settings.forward_start = forward_start;
            settings.barrier = barrier;
            settings.barrier_strike = barrier_strike;
            const double max_dt = 1.0 / static_cast<double>(std::max(steps_per_year, 1));

            PathDistribution res;
            if (model == "sabr")
            {
                // `spot` is the forward, a martingale: no drift, so q = r.
                auto get = [&](const char *k)
                {
                    const auto it = sabr.find(k);
                    if (it == sabr.end())
                        throw std::invalid_argument(std::string("simulate_path_distribution: sabr needs '") + k + "'");
                    return it->second;
                };
                // Issue #600: the paths on the GPU when there is one (Auto),
                // the CPU's exact scheme otherwise -- the same step code and
                // the same draws, so the same numbers to the CPU/GPU
                // tolerance.
                const SabrPathModel m{spot, rate, get("alpha"), get("beta"), get("rho"), get("nu"), max_dt};
                const ComputeDevice d = device == "gpu"   ? ComputeDevice::Gpu
                                        : device == "cpu" ? ComputeDevice::Cpu
                                                          : ComputeDevice::Auto;
                py::gil_scoped_release release;
                res = simulate_sabr_path_distribution(m, ttm, settings, d);
            }
            else
            {
                scripting::ScriptModelSpec spec;
                spec.model = model;
                spec.spot = spot;
                spec.rate = rate;
                spec.dividend = dividend;
                spec.vol = vol;
                spec.K_grid = K_grid;
                spec.T_grid = T_grid;
                spec.sigma_loc_flat = sigma_loc_flat;
                spec.leverage_flat = leverage_flat;
                if (model == "heston" || model == "slv")
                    spec.heston = heston_from_py(heston);
                spec.max_dt = max_dt;
                py::gil_scoped_release release;
                auto sim = scripting::make_script_model<Real>(spec);
                res = simulate_path_distribution(*sim, spot, rate, dividend, ttm, settings);
            }
            return distribution_to_py(res);
        },
        py::arg("model"), py::arg("spot"), py::arg("rate"), py::arg("dividend"),
        py::arg("vol") = 0.0, py::arg("K_grid") = std::vector<double>{},
        py::arg("T_grid") = std::vector<double>{},
        py::arg("sigma_loc_flat") = std::vector<double>{},
        py::arg("heston") = std::map<std::string, double>{},
        py::arg("leverage_flat") = std::vector<double>{},
        py::arg("sabr") = std::map<std::string, double>{}, py::arg("ttm") = 1.0,
        py::arg("n_steps") = 100, py::arg("n_paths") = 10000, py::arg("n_display") = 30,
        py::arg("seed") = 1, py::arg("steps_per_year") = 252,
        py::arg("quantiles") = std::vector<double>{0.05, 0.25, 0.5, 0.75, 0.95},
        py::arg("n_bins") = 50, py::arg("smile_dates") = std::vector<std::size_t>{},
        py::arg("smile_moneyness") = std::vector<double>{}, py::arg("forward_start") = 0,
        py::arg("barrier") = 0.0, py::arg("barrier_strike") = 0.0, py::arg("device") = "auto",
        "The law of a model's paths and the prices they imply "
        "(engines/mc/path_distribution.hpp): quantiles and histograms of S_t, "
        "instantaneous vol, martingale check, ATM vol term structure, vanilla "
        "smiles, forward smile and an up-and-out call, each with its standard "
        "error. Models: black_scholes, sabr (spot = the forward), local_vol, heston, slv. "
        "device (sabr only; the others run on the CPU): 'auto' (the GPU when the server has one, "
        "else the CPU), 'cpu' or 'gpu'; the result's 'device' says where the paths ran.");

    // ── FX quoting conventions (issue #524) ──────────────────────────────────────────
    py::enum_<quantModeling::FxDeltaType>(m, "FxDeltaType")
        .value("SpotPips", quantModeling::FxDeltaType::SpotPips)
        .value("ForwardPips", quantModeling::FxDeltaType::ForwardPips)
        .value("SpotPremiumAdjusted", quantModeling::FxDeltaType::SpotPremiumAdjusted)
        .value("ForwardPremiumAdjusted", quantModeling::FxDeltaType::ForwardPremiumAdjusted);
    py::enum_<quantModeling::FxAtmConvention>(m, "FxAtmConvention")
        .value("Forward", quantModeling::FxAtmConvention::Forward)
        .value("DeltaNeutral", quantModeling::FxAtmConvention::DeltaNeutral)
        .value("DeltaNeutralPips", quantModeling::FxAtmConvention::DeltaNeutralPips);
    m.def(
        "fx_delta", [](double spot, double rate_domestic, double rate_foreign, double maturity, quantModeling::FxDeltaType type, double strike, double vol, bool is_call)
        { return quantModeling::fx_delta({spot, rate_domestic, rate_foreign, maturity}, type, strike, vol, is_call); },
        py::arg("spot"), py::arg("rate_domestic"), py::arg("rate_foreign"), py::arg("maturity"), py::arg("type"),
        py::arg("strike"), py::arg("vol"), py::arg("is_call"),
        "FX delta of one of the four types (Reiswich-Wystup 2010 eqs. 10-17).");
    m.def(
        "fx_strike_from_delta", [](double spot, double rate_domestic, double rate_foreign, double maturity, quantModeling::FxDeltaType type, double delta, double vol, bool is_call)
        { return quantModeling::fx_strike_from_delta({spot, rate_domestic, rate_foreign, maturity}, type, delta, vol, is_call); },
        py::arg("spot"), py::arg("rate_domestic"), py::arg("rate_foreign"), py::arg("maturity"), py::arg("type"),
        py::arg("delta"), py::arg("vol"), py::arg("is_call"),
        "The strike of a given FX delta (signed: puts < 0); premium-adjusted calls: the strike right of the delta's maximum.");
    m.def(
        "fx_atm_strike", [](double spot, double rate_domestic, double rate_foreign, double maturity, quantModeling::FxAtmConvention atm, quantModeling::FxDeltaType type, double atm_vol)
        { return quantModeling::fx_atm_strike({spot, rate_domestic, rate_foreign, maturity}, atm, type, atm_vol); },
        py::arg("spot"), py::arg("rate_domestic"), py::arg("rate_foreign"), py::arg("maturity"), py::arg("atm"),
        py::arg("type"), py::arg("atm_vol"), "The ATM strike of an FX convention (ATMF or delta-neutral straddle).");
    m.def(
        "calibrate_fx_smile",
        [](double spot, double rate_domestic, double rate_foreign, double maturity, double atm_vol,
           double risk_reversal, double broker_strangle, double delta, quantModeling::FxDeltaType type,
           quantModeling::FxAtmConvention atm, const std::string &family)
        {
            const quantModeling::FxMarket mk{spot, rate_domestic, rate_foreign, maturity};
            const quantModeling::FxSmileQuote q{atm_vol, risk_reversal, broker_strangle, delta, type, atm};
            py::dict out;
            quantModeling::FxSmileReport r;
            if (family == "sabr")
            {
                const auto cal = quantModeling::calibrate_fx_sabr_smile(mk, q);
                out["alpha"] = cal.params.alpha;
                out["beta"] = cal.params.beta;
                out["rho"] = cal.params.rho;
                out["nu"] = cal.params.nu;
                r = cal.report;
            }
            else if (family == "parabolic")
            {
                const auto cal = quantModeling::calibrate_fx_parabolic_smile(mk, q);
                r = cal.report;
            }
            else
                throw std::invalid_argument("calibrate_fx_smile: family must be 'sabr' or 'parabolic'");
            out["atm_strike"] = r.atm_strike;
            out["call_strike"] = r.call_strike;
            out["put_strike"] = r.put_strike;
            out["call_vol"] = r.call_vol;
            out["put_vol"] = r.put_vol;
            out["smile_strangle"] = r.smile_strangle;
            out["market_strangle_vol"] = r.market_strangle.vol;
            out["market_strangle_call_strike"] = r.market_strangle.call_strike;
            out["market_strangle_put_strike"] = r.market_strangle.put_strike;
            out["market_strangle_price"] = r.market_strangle.price;
            out["max_residual"] = r.max_residual;
            return out;
        },
        py::arg("spot"), py::arg("rate_domestic"), py::arg("rate_foreign"), py::arg("maturity"), py::arg("atm_vol"),
        py::arg("risk_reversal"), py::arg("broker_strangle"), py::arg("delta") = 0.25,
        py::arg("type") = quantModeling::FxDeltaType::SpotPips,
        py::arg("atm") = quantModeling::FxAtmConvention::DeltaNeutral, py::arg("family") = "sabr",
        "One expiry's FX smile from ATM / risk reversal / broker strangle quotes (Clark 2011 s3.7): "
        "family 'sabr' (beta = 1, Clark s3.10.1) or 'parabolic' (Reiswich-Wystup 2012).");
}
