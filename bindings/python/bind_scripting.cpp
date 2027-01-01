// Python bindings, scripting (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/engines/mc/path_simulation.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/instruments/equity/simulatable_asian.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/market/conventions.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/market/vol_surface_pipeline.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/scripting/model_advice.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <algorithm>
#include <array>
#include <future>
#include <map>
#include <tuple>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;

static py::dict recommendation_to_py(const quantModeling::scripting::Recommendation &r)
{
    py::dict d;
    d["model"] = std::string(quantModeling::scripting::model_name(r.model));
    d["code"] = r.code;
    d["reason"] = r.reason;
    return d;
}

// ── Path simulation (display/illustration, not a pricing engine) ───────────

static py::dict simulate_black_scholes_paths_impl(
    quantModeling::Real spot, quantModeling::Real rate, quantModeling::Real dividend,
    quantModeling::Real vol, quantModeling::Real ttm,
    std::size_t n_steps, long long n_paths, int seed)
{
    quantModeling::PathSimulationSettings settings;
    settings.n_steps = n_steps;
    settings.n_paths = n_paths;
    settings.seed = static_cast<std::uint64_t>(seed > 0 ? seed : 1);

    const auto result = quantModeling::simulate_black_scholes_paths(spot, rate, dividend, vol, ttm, settings);
    py::dict out;
    out["time_grid"] = result.time_grid;
    out["paths"] = result.paths;
    return out;
}

static py::dict simulate_sabr_paths_impl(
    quantModeling::Real forward, quantModeling::Real alpha, quantModeling::Real beta,
    quantModeling::Real rho, quantModeling::Real nu, quantModeling::Real ttm,
    std::size_t n_steps, long long n_paths, int seed)
{
    const quantModeling::SABRParams params{alpha, beta, rho, nu};
    quantModeling::PathSimulationSettings settings;
    settings.n_steps = n_steps;
    settings.n_paths = n_paths;
    settings.seed = static_cast<std::uint64_t>(seed > 0 ? seed : 1);

    const auto result = quantModeling::simulate_sabr_paths(forward, params, ttm, settings);
    py::dict out;
    out["time_grid"] = result.time_grid;
    out["paths"] = result.paths;
    return out;
}

// ── Dated Asian: the timeline / calendar architecture, end to end ──────────
//
// Fixings arrive as ISO-8601 date strings and are resolved to year-fractions
// against a valuation date and a day-count basis, then priced by the generic
// SimulationMCEngine + BlackScholesSimModel. No registry, no PricingInput
// variant — this is the new architecture, wired directly.

static const quantModeling::DayCounter &day_counter_by_name(const std::string &name)
{
    using namespace quantModeling;
    if (name == "ACT/360")
        return Actual360::instance();
    if (name == "30/360")
        return Thirty360::instance();
    if (name == "ACT/ACT")
        return ActualActualISDA::instance();
    if (name == "ACT/365F" || name.empty())
        return Actual365Fixed::instance();
    throw std::invalid_argument("unknown day-count basis: " + name);
}

static py::dict price_dated_asian(double spot, double rate, double dividend,
                                  double vol, const std::string &valuation_date,
                                  const std::vector<std::string> &fixing_dates,
                                  double strike, bool is_call, bool geometric,
                                  const std::string &day_count, int n_paths,
                                  int seed, const std::string &sampler)
{
    using namespace quantModeling;

    const Date valuation = Date::from_iso(valuation_date);
    const DayCounter &basis = day_counter_by_name(day_count);
    const ValuationContext ctx{valuation, &basis, &NullCalendar::instance()};

    std::vector<Time> fixings;
    fixings.reserve(fixing_dates.size());
    for (const std::string &iso : fixing_dates)
    {
        const Date d = Date::from_iso(iso);
        if (!(valuation < d))
            throw std::invalid_argument("fixing date " + iso +
                                        " must fall after the valuation date");
        fixings.push_back(ctx.t(d));
    }

    SimulatableAsian<Real> product(std::move(fixings), strike, is_call, geometric);
    BlackScholesSimModel<Real> model(spot, rate, dividend, vol);

    PricingSettings settings;
    settings.mc_paths = n_paths > 0 ? n_paths : 200000;
    settings.mc_seed = seed > 0 ? seed : 1;
    settings.mc_antithetic = true;
    settings.mc_sampler =
        (sampler == "sobol") ? SamplerKind::Sobol : SamplerKind::PseudoRandom;

    const SimulationMCResult mc = simulate<Real>(product, model, settings);

    PricingResult res;
    res.npv = mc.npv();
    res.mc_std_error = mc.std_error();
    res.diagnostics = mc.diagnostics + " | " +
                      std::to_string(fixing_dates.size()) + " fixings, basis " +
                      basis.name();
    return pricing_result_to_dict(res);
}

// ── Scripted product: WP 16 — a payoff described in text, priced by the same
//    generic Monte-Carlo engine as every other ISimulatableProduct. A parse
//    error (ScriptError) propagates as a Python RuntimeError carrying the
//    pointed line/column message; the API layer turns that into a 422.
//
// The script never says which dynamics its price depends on -- the model is
// a separate choice, made here (recommend_script_model says which one the
// script needs; the API picks it when asked for 'auto'):
//   model = "black_scholes": one flat vol (`vol`); for a script reading
//                            spot(1), spot(2)...: `spots`, `dividends`,
//                            `vols` (one per asset) and `correlation`
//                            (row-major n x n).
//   model = "local_vol":     a Dupire surface (K_grid / T_grid /
//                            sigma_loc_flat, the shape calibrate_vol_surface
//                            returns), simulated by Euler steps of
//                            1/steps_per_year.
//   model = "heston":        calibrated Heston parameters (`heston`, the
//                            dict calibrate_heston returns).
//   model = "slv":           `heston` plus the leverage grid
//                            calibrate_slv_leverage returns (K_grid /
//                            T_grid / leverage_flat).
// Whatever the choice, `warnings` reports what the script's price depends on
// that the chosen model cannot capture (scripting/model_advice.hpp) --
// structural facts read off the script, never a guess at the size of the
// error.
//
// greeks_method == "aad" reprices with T = aad::Number instead of Real
// (blueprint/wp/17-aad.md §7): every model parameter's sensitivity comes
// back in `risks`, at roughly 3-5x the cost of one price rather than 2N+1
// bumped reprices -- for local_vol that is one local vega per surface point.
// Sobol is not offered under AAD yet (skip_to for the adjoint engine is lot
// 17d) -- requesting it there falls back to pseudo-random and says so in
// `diagnostics` rather than silently ignoring it.
static py::list advice_to_py(const std::vector<quantModeling::scripting::Advice> &adv)
{
    py::list out;
    for (const auto &a : adv)
    {
        py::dict d;
        d["code"] = a.code;
        d["severity"] = a.severity;
        d["message"] = a.message;
        out.append(d);
    }
    return out;
}

/// A multilevel run that stopped short of its bias target (issue #383).
static quantModeling::scripting::Advice bias_advice(const std::string &message)
{
    return {"discretisation_bias_target", "warning", message};
}

/// The exercise rule a price_script run fitted, handed as it is to a second run
/// of the same request: opaque to Python.
struct FittedExerciseRule
{
    quantModeling::scripting::ExercisePolicy policy;
    std::string note;
    /// The rules of the pilot's disjoint parts (fit_exercise_policy), for the
    /// rule's share of the greeks' errors.
    std::vector<quantModeling::scripting::ExercisePolicy> groups;
};

static py::dict price_script(const std::string &script, double spot, double rate,
                             double dividend, double vol,
                             const std::string &valuation_date,
                             const std::string &day_count, bool fuzzy,
                             double default_eps, int n_paths, int seed,
                             const std::string &sampler,
                             const std::string &greeks_method,
                             const std::string &model,
                             const std::vector<double> &K_grid,
                             const std::vector<double> &T_grid,
                             const std::vector<double> &sigma_loc_flat,
                             int steps_per_year,
                             const std::map<std::string, std::vector<double>>
                                 &historical_fixings,
                             const std::map<std::string, double> &heston,
                             const std::vector<double> &leverage_flat,
                             const std::vector<double> &spots,
                             const std::vector<double> &dividends,
                             const std::vector<double> &vols,
                             const std::vector<double> &correlation,
                             const std::string &device, const std::string &rng,
                             bool control_variate, bool antithetic, bool importance_sampling,
                             const std::vector<std::vector<double>> &K_grids,
                             const std::vector<std::vector<double>> &T_grids,
                             const std::vector<std::vector<double>> &sigma_loc_flats,
                             const std::map<std::string, double> &rough_bergomi,
                             const std::vector<double> &xi_times,
                             const std::vector<double> &xi_values,
                             const std::map<std::string, double> &hull_white,
                             const std::vector<double> &curve_times,
                             const std::vector<double> &curve_dfs, std::size_t threads,
                             double mlmc_eps, bool milstein, double mlmc_rel_eps, bool bias_estimate,
                             bool second_order, bool terms_as_parameters,
                             const std::vector<double> &curve_factor_basis,
                             const std::vector<std::string> &curve_factor_labels,
                             const std::vector<double> &curve_factor_mean_reversion,
                             const std::vector<double> &curve_factor_sigma,
                             bool past_rights_unexercised, const std::string &variance_scheme,
                             bool knock_outs_as_thresholds, double time_limit,
                             const std::vector<double> &forward_times, const std::vector<double> &forwards,
                             const std::vector<double> &forward_dfs,
                             const std::vector<double> &carry_times,
                             const std::vector<double> &carry_dfs, bool milstein_before_dates,
                             bool second_order_jumps_measured,
                             const std::shared_ptr<FittedExerciseRule> &exercise_rule,
                             bool return_exercise_rule, const std::string &exercise_variance_scheme,
                             bool exercise_rule_error, const std::string &variance_bump_scheme,
                             int variance_bump_steps_per_year, int exercise_steps_per_year,
                             const py::object &cancel, bool preintegration,
                             const std::map<std::string, double> &jumps,
                             const std::vector<std::map<std::string, double>> &asset_params,
                             double common_jump_share)
{
    using namespace quantModeling;
    // When the route gives up (issue #383): a multilevel run stops there.
    if (time_limit < 0.0)
        throw InvalidInput("time_limit must be >= 0 (0: no limit)");
    const std::optional<std::chrono::steady_clock::time_point> deadline =
        time_limit > 0.0 ? std::optional(std::chrono::steady_clock::now() +
                                         std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                             std::chrono::duration<double>(time_limit)))
                         : std::nullopt;

    const Date valuation = Date::from_iso(valuation_date);
    // Past events (on or before the valuation date) are replayed once against
    // these observed spots (ScriptedProduct, lot 16e): a seasoned product's
    // running average, extremum or barrier state enters today's price.
    std::map<Date, std::vector<double>> fixings;
    for (const auto &[iso, spots] : historical_fixings)
        fixings.emplace(Date::from_iso(iso), spots);
    const DayCounter &basis = day_counter_by_name(day_count);
    const ValuationContext ctx{valuation, &basis, &NullCalendar::instance()};
    const int paths = n_paths > 0 ? n_paths : 200000;
    const std::uint64_t seed_value = static_cast<std::uint64_t>(seed > 0 ? seed : 1);
    if (steps_per_year < 1)
        throw std::invalid_argument("price_script: steps_per_year must be >= 1");
    const double max_dt = 1.0 / static_cast<double>(steps_per_year);
    // A library product's numbers are its terms: read as data by the GPU's
    // compiled kernel, so one kernel serves every term sheet (same bits).
    ScriptSettings script_settings{fuzzy, default_eps};
    script_settings.terms_as_parameters = terms_as_parameters;
    script_settings.past_rights_unexercised = past_rights_unexercised;
    script_settings.knock_outs_as_thresholds = knock_outs_as_thresholds;
    if (preintegration && greeks_method != "aad")
        throw InvalidInput("preintegration is for the adjoint risks (greeks_method='aad')");
    script_settings.preintegration = preintegration;
    // One poll for every run of this call: once told to stop, none goes on.
    if (auto stop = stop_test(cancel))
        script_settings.stop = std::make_shared<StopPoll>(std::move(stop));
    // The flows a seasoned product already paid (its historical events'
    // `pays`, undiscounted): not in today's price, but a holder received them.
    const double historical_payments = [&]
    {
        const py::gil_scoped_release release; // issue #967, as validate_script
        return fixings.empty() ? 0.0
                               : ScriptedProduct<Real>(script, ctx, script_settings, fixings).historical_payments();
    }();

    scripting::ScriptModelSpec spec;
    spec.model = model;
    spec.spot = spot;
    spec.rate = rate;
    spec.dividend = dividend;
    // The market's forward curve (WP 32 F5): the single-underlying equity
    // models step on it, and rate and dividend are then not read.
    spec.forward_curve = forward_curve_of(spot, rate, forward_times, forwards, forward_dfs);
    spec.vol = vol;
    spec.K_grid = K_grid;
    spec.T_grid = T_grid;
    spec.sigma_loc_flat = sigma_loc_flat;
    spec.leverage_flat = leverage_flat;
    spec.spots = spots;
    spec.dividends = dividends;
    spec.vols = vols;
    spec.correlation = correlation;
    spec.K_grids = K_grids;
    spec.T_grids = T_grids;
    spec.sigma_loc_flats = sigma_loc_flats;
    spec.max_dt = max_dt;
    // WP 26 P4b: the Milstein step under local vol (CPU only).
    spec.milstein = milstein;
    // WP 26 §26.5, #725: Milstein on the steps that reach no date, a step
    // ending at each of the grid's maturity jumps. One underlying, and not
    // with the Milstein step everywhere; the route sets it, see below for
    // early exercise.
    if (milstein_before_dates && (model != "local_vol" || spots.size() > 1 || milstein))
        throw InvalidInput("price_script: milstein_before_dates is for model 'local_vol' on one underlying, "
                           "without milstein");
    // Early exercise has no multilevel (each level would need its own rule):
    // it keeps the plain engine's log-Euler, as before #725.
    spec.milstein_before_dates = milstein_before_dates && [&]
    {
        const py::gil_scoped_release release; // issue #967, as validate_script
        return !ScriptedProduct<Real>(script, ctx, script_settings, fixings).has_exercise();
    }();
    if (variance_scheme != "euler" && variance_scheme != "qe")
        throw InvalidInput("variance_scheme must be 'euler' or 'qe'");
    spec.variance_scheme = variance_scheme == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler;
    if (!exercise_variance_scheme.empty() && exercise_variance_scheme != "euler" && exercise_variance_scheme != "qe")
        throw InvalidInput("exercise_variance_scheme must be 'euler', 'qe' or '' (the run's own)");
    if (variance_bump_scheme != "euler" && variance_bump_scheme != "qe")
        throw InvalidInput("variance_bump_scheme must be 'euler' or 'qe'");
    if (variance_bump_steps_per_year < 0)
        throw InvalidInput("variance_bump_steps_per_year must be >= 0 (0: the run's own)");
    if (exercise_steps_per_year < 0)
        throw InvalidInput("exercise_steps_per_year must be >= 0 (0: the run's own)");
    if (model == "rough_bergomi")
    {
        const auto get = [&](const char *k, double fallback)
        {
            const auto it = rough_bergomi.find(k);
            return it == rough_bergomi.end() ? fallback : it->second;
        };
        spec.rb_H = get("H", spec.rb_H);
        spec.rb_eta = get("eta", spec.rb_eta);
        spec.rb_rho = get("rho", spec.rb_rho);
        spec.xi_times = xi_times;
        spec.xi_values = xi_values;
    }
    if (model == "hull_white" || model == "heston_hull_white")
    {
        const auto get = [&](const char *k, double fallback)
        {
            const auto it = hull_white.find(k);
            return it == hull_white.end() ? fallback : it->second;
        };
        spec.hw_mean_reversion = get("mean_reversion", spec.hw_mean_reversion);
        spec.hw_sigma = get("sigma", spec.hw_sigma);
        spec.hw_rho = get("rho", spec.hw_rho);
        spec.hw_rho_variance = get("rho_variance", spec.hw_rho_variance);
        spec.curve_times = curve_times;
        spec.curve_dfs = curve_dfs;
        spec.curve_factor_basis = curve_factor_basis;
        spec.curve_factor_labels = curve_factor_labels;
        spec.curve_factor_mean_reversion = curve_factor_mean_reversion;
        spec.curve_factor_sigma = curve_factor_sigma;
        spec.carry_times = carry_times;
        spec.carry_dfs = carry_dfs;
    }
    else if (!carry_times.empty())
        throw InvalidInput("price_script: carry_times / carry_dfs are read by hull_white and heston_hull_white only");

    scripting::ModelKind kind = scripting::ModelKind::BlackScholesFlatVol;
    std::string model_note =
        spots.size() > 1
            ? " | model black_scholes (" + std::to_string(spots.size()) +
                  " correlated assets, flat vols)"
            : " | model black_scholes (flat vol)";
    const bool multi_local_vol = spots.size() > 1 && model == "local_vol";
    const bool multi_bates = spots.size() > 1 && model == "bates";
    if (spots.size() > 1 && model != "black_scholes" && !multi_local_vol && !multi_bates)
        throw std::invalid_argument(
            "price_script: model '" + model +
            "' is single-underlying; several underlyings are priced under "
            "black_scholes, local_vol or bates");
    const std::string grid = std::to_string(K_grid.size()) + "x" +
                             std::to_string(T_grid.size());
    const std::string steps = std::to_string(steps_per_year) + " steps/yr";
    if (multi_local_vol)
    {
        kind = scripting::ModelKind::LocalVolSurface;
        model_note = " | model local_vol (" + std::to_string(spots.size()) +
                     " correlated assets, one Dupire surface each, " + steps + ")";
    }
    else if (multi_bates)
    {
        for (const auto &p : asset_params)
        {
            spec.hestons.push_back(heston_from_py(p));
            const auto at = [&](const char *k)
            {
                const auto it = p.find(k);
                if (it == p.end())
                    throw InvalidInput(std::string("price_script: bates on several underlyings needs asset_params[i]['") +
                                       k + "']");
                return it->second;
            };
            spec.asset_jumps.push_back({at("jump_intensity"), at("jump_mean"), at("jump_vol")});
        }
        spec.common_jump_share = common_jump_share;
        kind = scripting::ModelKind::Bates;
        model_note = " | model bates (" + std::to_string(spots.size()) + " correlated assets, one Bates each, " +
                     std::to_string(common_jump_share) + " of the slowest one's jumps common, " + steps +
                     (variance_scheme == "qe" ? ", variance by QE)" : ", variance by Euler)");
    }
    else if (model == "local_vol")
    {
        kind = scripting::ModelKind::LocalVolSurface;
        model_note = " | model local_vol (" + grid + " surface, " + steps +
                     (spec.milstein_before_dates ? ", Milstein before the dates" : spec.milstein ? ", Milstein"
                                                                                                 : "") +
                     ")";
    }
    else if (model == "rough_bergomi")
    {
        kind = scripting::ModelKind::Heston; // a stochastic vol: its own forward smile
        model_note = " | model rough_bergomi (H=" + std::to_string(spec.rb_H) + " eta=" +
                     std::to_string(spec.rb_eta) + " rho=" + std::to_string(spec.rb_rho) +
                     ", forward variance curve, daily grid, the kernel as six exponentials)";
    }
    else if (model == "hull_white")
    {
        model_note = " | model hull_white (flat equity vol, Hull-White rates a=" +
                     std::to_string(spec.hw_mean_reversion) + " sigma=" + std::to_string(spec.hw_sigma) +
                     " rho=" + std::to_string(spec.hw_rho) +
                     (curve_times.empty() ? ", flat curve)" : ", fitted to the discount curve)");
    }
    else if (model == "heston_hull_white")
    {
        spec.heston = heston_from_py(heston);
        kind = scripting::ModelKind::Heston; // a stochastic vol: its own forward smile
        model_note = " | model heston_hull_white (Heston by QE, " + steps + ", Hull-White rates a=" +
                     std::to_string(spec.hw_mean_reversion) + " sigma=" + std::to_string(spec.hw_sigma) +
                     " rho_S_r=" + std::to_string(spec.hw_rho) + " rho_v_r=" + std::to_string(spec.hw_rho_variance) +
                     (curve_times.empty() ? ", flat curve)" : ", fitted to the discount curve)");
    }
    else if (model == "bates" || model == "merton" || model == "kou")
    {
        const auto at = [&](const char *k)
        {
            const auto it = jumps.find(k);
            if (it == jumps.end())
                throw InvalidInput("price_script: model '" + model + "' needs jumps['" + k + "']");
            return it->second;
        };
        spec.jumps.intensity = at("jump_intensity");
        if (model == "kou")
        {
            spec.kou_prob_up = at("jump_prob_up");
            spec.kou_eta_up = at("jump_eta_up");
            spec.kou_eta_down = at("jump_eta_down");
        }
        else
        {
            spec.jumps.mean = at("jump_mean");
            spec.jumps.vol = at("jump_vol");
        }
        const std::string frequency = std::to_string(spec.jumps.intensity) + " jumps a year";
        if (model == "bates")
        {
            spec.heston = heston_from_py(heston);
            kind = scripting::ModelKind::Bates;
            model_note = " | model bates (Heston plus " + frequency + ", " + steps +
                         (variance_scheme == "qe" ? ", variance by QE)" : ", variance by Euler)");
        }
        else
        {
            kind = scripting::ModelKind::JumpDiffusion;
            model_note = " | model " + model + " (flat diffusion vol plus " + frequency + ", exact steps)";
        }
    }
    else if (model == "heston" || model == "slv")
    {
        spec.heston = heston_from_py(heston);
        kind = model == "heston" ? scripting::ModelKind::Heston
                                 : scripting::ModelKind::StochasticLocalVol;
        const std::string scheme = variance_scheme == "qe" ? ", variance by QE" : ", variance by Euler";
        model_note = model == "heston"
                         ? " | model heston (" + steps + scheme + ")"
                         : " | model slv (" + grid + " leverage, " + steps + scheme + ")";
    }
    const bool has_surface = kind == scripting::ModelKind::LocalVolSurface ||
                             kind == scripting::ModelKind::StochasticLocalVol;
    double surface_T = (has_surface && !T_grid.empty()) ? T_grid.back() : 0.0;
    if (multi_local_vol) // the shortest of the surfaces
        for (std::size_t i = 0; i < T_grids.size(); ++i)
            if (!T_grids[i].empty())
                surface_T = i == 0 ? T_grids[i].back() : std::min(surface_T, T_grids[i].back());

    auto check_underlyings = [&](std::size_t needed, std::size_t available)
    {
        if (needed > available)
            throw std::invalid_argument(
                "price_script: the script reads spot(" + std::to_string(needed - 1) +
                ") but model '" + model + "' carries " +
                std::to_string(available) + " underlying(s)");
    };

    if (greeks_method == "aad")
    {
        // The tape is thread_local (aad::Number::tape), so the adjoint
        // simulation releases the GIL like the plain one: independent AAD
        // runs (the superbucket's batches) go in parallel on Python threads.
        //
        // On the GPU (blueprint/wp/19-gpu.md §6, lot G3) there is no tape:
        // duals under Black-Scholes and Heston, the per-path adjoint under
        // local vol -- same labels, same Philox paths as the CPU tape with
        // rng = philox. 'auto' falls back to the tape and says why.
        std::optional<AADSimulResults> aad_res;
        std::vector<scripting::Advice> aad_advice;
        // The script's analysis, for the risks withheld after the run.
        const scripting::ScriptAnalysis aad_analysis = [&]
        {
            const py::gil_scoped_release release; // issue #967, as validate_script
            return ScriptedProduct<Real>(script, ctx, script_settings, fixings).analysis();
        }();
        // Asked before the run (#747): a refused one would differentiate the
        // hard payoff, or leave the card for the CPU's tape.
        if (preintegration)
        {
            const std::string refused = [&]
            {
                const py::gil_scoped_release release;
                return preintegrated_risks_refusal(ScriptedProduct<Real>(script, ctx, script_settings, fixings),
                                                   *scripting::make_script_model<Real>(spec), device != "cpu");
            }();
            if (!refused.empty())
                throw PreintegrationRefused(refused);
        }
        std::size_t aad_events = 0;
        std::string aad_device = "cpu", gpu_note, lsm_note;
        // Both adjoint engines take Sobol RQMC with the Brownian bridge
        // (blueprint/wp/19-gpu.md §2.2); stratification stays pseudo-random.
        const SamplerKind aad_sampler = sampler == "sobol" ? SamplerKind::Sobol : SamplerKind::PseudoRandom;
        const bool want_multilevel = mlmc_eps > 0.0 || mlmc_rel_eps > 0.0;
        bool multilevel_done = false;
        std::string multilevel_note;
        // Early exercise: the rule is fitted once, on doubles, and the
        // adjoint pass differentiates the price under it (the decision is
        // held fixed: at the optimal boundary its own sensitivity
        // vanishes, the envelope argument). The bumped variance risks
        // (#311) keep it too.
        std::optional<scripting::ExercisePolicy> policy;
        std::vector<scripting::ExercisePolicy> group_rules;
        {
            py::gil_scoped_release release;
            if (exercise_rule)
            {
                policy = exercise_rule->policy;
                if (exercise_rule_error)
                    group_rules = exercise_rule->groups;
                lsm_note = exercise_rule->note + ", shared with the price run";
            }
            else
            {
                ScriptedProduct<Real> probe(script, ctx, script_settings, fixings);
                if (probe.has_exercise())
                {
                    // The scheme and step the rule is fitted under, when not
                    // the run's: the greeks then hold the price's rule.
                    scripting::ScriptModelSpec rule_spec = spec;
                    if (!exercise_variance_scheme.empty())
                        rule_spec.variance_scheme =
                            exercise_variance_scheme == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler;
                    if (exercise_steps_per_year > 0)
                        rule_spec.max_dt = 1.0 / static_cast<double>(exercise_steps_per_year);
                    auto m = scripting::make_script_model<Real>(rule_spec);
                    check_underlyings(probe.n_underlyings(), m->n_underlyings());
                    // the pilot on the request's threads (§17)
                    ThreadPool pilot_pool;
                    const std::size_t pilot_workers =
                        threads > 0 ? threads - 1 : std::min<std::size_t>(available_cpus(), 16) - 1;
                    if (pilot_workers > 0)
                        pilot_pool.start_on_demand(pilot_workers);
                    lsm_note = " | " + fit_exercise_policy(probe, *m, paths, seed_value, {},
                                                           pilot_workers > 0 ? &pilot_pool : nullptr,
                                                           exercise_rule_error ? &group_rules : nullptr)
                                           .note();
                    policy = probe.exercise_policy();
                }
            }
            // The risks under each group's rule: an eighth of the paths each,
            // so one more run's worth in all.
            std::vector<std::vector<Real>> group_risks;
            const std::size_t group_paths =
                std::max<std::size_t>(static_cast<std::size_t>(paths) / LsmSettings::kErrorGroups, 1);
            // Multilevel (WP 26 §10.2): the price and its risks from the
            // same levels, on the GPU's per-path adjoint. Otherwise the
            // plain engine below, saying why.
            if (want_multilevel && !policy && (device == "gpu" || device == "auto"))
            {
                std::string why = "Sobol points only";
                if (sampler == "sobol")
                {
                    ScriptedProduct<Real> product(script, ctx, script_settings, fixings);
                    auto sim_model = scripting::make_script_model<Real>(spec);
                    check_underlyings(product.n_underlyings(), sim_model->n_underlyings());
                    // The target as simulate_script's: a share of the price,
                    // floored at 1e-5 of the spot, or the absolute one.
                    const double floor = mlmc_eps > 0.0 ? mlmc_eps : 1e-5 * (spots.empty() ? spot : spots.front());
                    aad_res = simulate_script_aad_mlqmc_gpu(product, *sim_model, floor, mlmc_rel_eps, seed_value, why,
                                                            0, deadline);
                    if (aad_res)
                    {
                        multilevel_done = true;
                        aad_device = "gpu";
                        aad_events = product.timeline().size();
                        aad_advice =
                            scripting::advise(product.analysis(), kind, product.timeline().back(), surface_T);
                    }
                }
                if (!aad_res)
                    multilevel_note = " | no multilevel risks (" + why + ") -- used the plain engine";
            }
            // Early exercise too (WP 26 §16): the kernels compiled from the
            // IR decide under the rule fitted above.
            if (!aad_res && (device == "gpu" || device == "auto"))
            {
                ScriptedProduct<Real> product(script, ctx, script_settings, fixings);
                if (policy)
                    product.set_exercise_policy(*policy);
                auto sim_model = scripting::make_script_model<Real>(spec);
                check_underlyings(product.n_underlyings(), sim_model->n_underlyings());
                std::string why;
                aad_res = simulate_script_aad_gpu(product, *sim_model, static_cast<std::size_t>(paths),
                                                  seed_value, why, aad_sampler);
                if (aad_res)
                {
                    aad_device = "gpu";
                    aad_events = product.timeline().size();
                    aad_advice = scripting::advise(product.analysis(), kind,
                                                   product.timeline().back(), surface_T);
                }
                else if (device == "gpu")
                    throw InvalidInput("GPU: " + why);
                else
                    gpu_note = " (on the CPU: " + why + ")";
            }
            if (!aad_res)
            {
                ScriptedProduct<aad::Number> product(
                    script, ctx, script_settings, fixings);
                if (policy)
                    product.set_exercise_policy(*policy);
                auto sim_model = scripting::make_script_model<aad::Number>(spec);
                check_underlyings(product.n_underlyings(), sim_model->n_underlyings());
                // The tape on several threads, as the plain run (WP 26):
                // Sobol replicates or Philox batches, one tape per thread,
                // the same bits on any number of them (early exercise too:
                // each thread its copy of the tree evaluator). PCG32 stays
                // on one thread.
                ThreadPool aad_pool;
                const std::size_t aad_workers =
                    threads > 0 ? threads - 1 : std::min<std::size_t>(available_cpus(), 16) - 1;
                if (aad_workers > 0)
                    aad_pool.start_on_demand(aad_workers);
                const auto run = [&](std::size_t n)
                {
                    return simulate_aad(product, *sim_model, n, seed_value, first_aad_payoff,
                                        rng == "philox" ? RngKind::Philox : RngKind::Pcg32, aad_sampler,
                                        nullptr, aad_workers > 0 ? &aad_pool : nullptr);
                };
                aad_res = run(static_cast<std::size_t>(paths));
                aad_events = product.timeline().size();
                aad_advice = scripting::advise(product.analysis(), kind,
                                               product.timeline().back(), surface_T);
                for (const scripting::ExercisePolicy &rule : group_rules)
                {
                    product.set_exercise_policy(rule);
                    group_risks.push_back(run(group_paths).risks);
                }
            }
            else if (aad_device == "gpu" && !group_rules.empty())
            {
                // Two at a time: a run this short is mostly its setup on the
                // host (0.21 s each on SPY's SLV). Each keeps its own product
                // and model; the values do not depend on the order.
                group_risks.resize(group_rules.size());
                const auto every = [&](std::size_t first, std::size_t stride)
                {
                    ScriptedProduct<Real> product(script, ctx, script_settings, fixings);
                    auto sim_model = scripting::make_script_model<Real>(spec);
                    for (std::size_t g = first; g < group_rules.size(); g += stride)
                    {
                        product.set_exercise_policy(group_rules[g]);
                        std::string why;
                        auto under =
                            simulate_script_aad_gpu(product, *sim_model, group_paths, seed_value, why, aad_sampler);
                        if (!under)
                            throw InvalidInput("GPU: the exercise rule's error: " + why);
                        group_risks[g] = std::move(under->risks);
                    }
                };
                const std::size_t lanes = std::min<std::size_t>(threads > 0 ? threads : available_cpus(), 2);
                std::future<void> other;
                if (lanes == 2)
                    other = std::async(std::launch::async, every, std::size_t{1}, lanes);
                every(0, lanes);
                if (other.valid())
                    other.get();
            }
            // What the rule's own noise adds to the errors (issue #790).
            if (!group_risks.empty())
            {
                add_exercise_rule_error(aad_res->risk_std_errors, group_risks);
                lsm_note += "; the greeks' errors include the rule's own, from " + std::to_string(group_risks.size()) +
                            " fits on disjoint parts of the pilot";
            }
        }

        PricingResult res = to_pricing_result(*aad_res);
        bool greeks_withheld = false;
        std::string bump_note;
        if (res.risks)
        {
            // Neither remedy is for rough Bergomi, whose kind is Heston's too:
            // its variance is lognormal, with no Feller condition (#949). Nor
            // for Heston-Hull-White: its lastStepDigital is the simulated
            // spot's, with no volatility to divide by (the API warns that its
            // greeks miss the jump), and its adjoint is that of QE's own path,
            // within its errors of the bumps below Feller too (WP 34 § #749).
            const bool euler_adjoint = model != "heston_hull_white" && model != "rough_bergomi";
            std::optional<scripting::Advice> withheld;
            if (multi_bates)
                if (auto assets = scripting::withhold_asset_variance_risks(*res.risks, spec.hestons))
                    aad_advice.push_back(*assets);
            if (euler_adjoint && !preintegration) // whose greeks divide by no volatility
                withheld = scripting::withhold_last_step_digital_greeks(
                    *res.risks, aad_analysis, spec.heston,
                    kind == scripting::ModelKind::Bates && spec.jumps.intensity == 0.0 ? scripting::ModelKind::Heston : kind);
            if (withheld)
            {
                res.greeks = Greeks{};
                greeks_withheld = true;
                aad_advice.push_back(*withheld);
            }
            else if (euler_adjoint && scripting::variance_parameter_risks_unreliable(*res.risks, spec.heston, kind))
            {
                // Below Feller (#311): the variance parameters' risks by
                // central differences with common random numbers, ten
                // pricings on the request's paths, seed and device; withheld
                // as before when they cannot be paired.
                std::optional<CrnBumpRisks> crn;
                std::string why;
                const VarianceBumpSizes bumps;
                // Prices, not adjoints: their own scheme and step (#888).
                scripting::ScriptModelSpec bump_spec = spec;
                bump_spec.variance_scheme =
                    variance_bump_scheme == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler;
                if (variance_bump_steps_per_year > 0)
                    bump_spec.max_dt = 1.0 / static_cast<double>(variance_bump_steps_per_year);
                {
                    py::gil_scoped_release release;
                    ScriptedProduct<Real> product(script, ctx, script_settings, fixings);
                    if (policy)
                        product.set_exercise_policy(*policy);
                    PricingSettings bump_settings;
                    bump_settings.mc_paths = paths;
                    bump_settings.mc_seed = static_cast<int>(seed_value);
                    bump_settings.mc_sampler = SamplerKind::Sobol;
                    bump_settings.mc_device = device == "gpu"    ? ComputeDevice::Gpu
                                              : device == "auto" ? ComputeDevice::Auto
                                                                 : ComputeDevice::Cpu;
                    bump_settings.mc_deadline = deadline;
                    ThreadPool bump_pool;
                    const std::size_t bump_workers =
                        threads > 0 ? threads - 1 : std::min<std::size_t>(available_cpus(), 16) - 1;
                    if (bump_workers > 0)
                        bump_pool.start_on_demand(bump_workers);
                    crn = variance_parameter_risks_crn(product, bump_spec, bump_settings,
                                                       bump_workers > 0 ? &bump_pool : nullptr, why, bumps);
                }
                if (crn)
                {
                    aad_advice.push_back(scripting::replace_variance_parameter_risks(
                        *res.risks, spec.heston, crn->labels, crn->values, crn->std_errors, bumps.v0, crn->bumps.back()));
                    bump_note = " | variance-parameter risks by bumping: " + std::to_string(crn->pricings) +
                                " pricings on the " + crn->device +
                                (variance_bump_scheme == "qe" ? ", variance by QE at " : ", variance by Euler at ") +
                                std::to_string(variance_bump_steps_per_year > 0 ? variance_bump_steps_per_year
                                                                                : steps_per_year) +
                                " steps/yr";
                }
                else
                {
                    if (auto withheld = scripting::withhold_variance_parameter_risks(*res.risks, spec.heston, kind))
                        aad_advice.push_back(*withheld);
                    bump_note = " | variance-parameter risks not bumped (" + why + ")";
                }
            }
        }
        res.diagnostics += gpu_note + " | scripted, " + std::to_string(aad_events) + " events" +
                           (preintegration ? ", thresholds integrated"
                            : fuzzy        ? ", fuzzy"
                                           : ", hard") +
                           model_note + lsm_note + bump_note;
        res.device = aad_device;
        if (sampler == "stratified")
            res.diagnostics += " | stratified sampling is not available under AAD -- used "
                               "pseudo-random instead";
        if (importance_sampling)
            res.diagnostics += " | importance sampling is not available under AAD";
        if (want_multilevel && !multilevel_done)
            res.diagnostics += multilevel_note.empty()
                                   ? " | multilevel risks run on the GPU (device 'gpu' or 'auto') -- used the "
                                     "plain engine"
                                   : multilevel_note;
        if (bias_estimate && !multilevel_done)
            res.diagnostics += " | discretisation bias not estimated under AAD";
        if (spec.variance_scheme == mc::VarianceScheme::QE && (model == "heston" || model == "bates" || model == "slv"))
            res.diagnostics += " | the adjoint run (its price and risks) steps the variance by Euler: QE's "
                               "branches have no pathwise derivative";
        py::dict out = pricing_result_to_dict(res);
        if (!res.discretisation_bias_warning.empty())
            aad_advice.push_back(bias_advice(res.discretisation_bias_warning));
        out["warnings"] = advice_to_py(aad_advice);
        // Second order (WP 27 §14.10): gamma, vanna and volga by the bump on
        // the GPU's adjoint, the method said next to them. The first-order
        // answer stands when the GPU cannot take it; the diagnostics say why.
        // None when the first order was withheld: the bump differentiates it.
        if (second_order && !greeks_withheld)
        {
            // A hard payoff that jumps takes Vibrato (the CPU); the others the
            // bump on the GPU's adjoint.
            std::optional<ScriptSecondOrderResults> so;
            std::string why = "early exercise is not covered by the second order";
            if (lsm_note.empty())
            {
                py::gil_scoped_release release;
                ScriptedProduct<Real> product(script, ctx, script_settings, fixings);
                auto sim_model = scripting::make_script_model<Real>(spec);
                const bool vibrato =
                    product.analysis().spot_comparison && !fuzzy && !second_order_jumps_measured && !preintegration;
                if (device == "cpu" && !vibrato)
                    why = "the second order of this payoff runs on the GPU and the request asked for the CPU";
                else
                    so = simulate_script_second_order(product, *sim_model, static_cast<std::size_t>(paths),
                                                      seed_value, why, second_order_jumps_measured);
            }
            py::dict greeks = out["greeks"].cast<py::dict>();
            if (so)
            {
                const std::size_t n_assets = so->spot_labels.size();
                // One underlying: the greeks' gamma, vanna and volga, as
                // before. Several (issue #696): no single gamma -- the
                // second-order block below carries the matrix.
                if (n_assets <= 1)
                {
                    greeks["gamma"] = so->gamma;
                    greeks["gamma_std_error"] = so->gamma_std_error;
                    if (so->vanna)
                    {
                        greeks["vanna"] = *so->vanna;
                        greeks["vanna_std_error"] = *so->vanna_std_error;
                        greeks["volga"] = *so->volga;
                        greeks["volga_std_error"] = *so->volga_std_error;
                    }
                }
                const auto matrix = [n_assets](const std::vector<Real> &flat)
                {
                    py::list rows;
                    for (std::size_t a = 0; a < n_assets; ++a)
                        rows.append(py::cast(std::vector<Real>(flat.begin() + static_cast<std::ptrdiff_t>(a * n_assets),
                                                               flat.begin() +
                                                                   static_cast<std::ptrdiff_t>((a + 1) * n_assets))));
                    return rows;
                };
                py::dict block;
                block["labels"] = so->spot_labels;
                block["gamma"] = matrix(so->gamma_matrix);
                block["gamma_std_error"] = matrix(so->gamma_matrix_std_errors);
                block["spot_bumps"] = so->spot_bumps;
                if (!so->vannas.empty())
                {
                    block["vanna"] = so->vannas;
                    block["vanna_std_error"] = so->vanna_std_errors;
                    block["volga"] = so->volgas;
                    block["volga_std_error"] = so->volga_std_errors;
                    block["vol_bump"] = so->vol_bump;
                }
                out["second_order"] = block;
                out["second_order_method"] = so->method;
            }
            else
                out["diagnostics"] = out["diagnostics"].cast<std::string>() + " | no second-order risks (" + why + ")";
        }
        out["historical_payments"] = historical_payments;
        return out;
    }

    // The simulation is pure C++ on arguments pybind11 has already converted:
    // release the GIL for it, so that several scripts (a portfolio's
    // positions, a history's days) can be priced on parallel Python threads.
    // Only building the Python result needs it back.
    std::optional<SimulationMCResult> mc;
    std::vector<scripting::Advice> advice;
    std::size_t n_events = 0;
    std::string lsm_note, control_note;
    std::shared_ptr<FittedExerciseRule> fitted_rule;
    std::vector<scripting::ExercisePolicy> fitted_groups;
    {
        py::gil_scoped_release release;
        ScriptedProduct<Real> product(script, ctx, script_settings,
                                      fixings);
        auto sim_model = scripting::make_script_model<Real>(spec);
        check_underlyings(product.n_underlyings(), sim_model->n_underlyings());
        // controlPays (WP 26 P2): under Black-Scholes the engine knows the
        // closed forms of a vanilla, a forward and a fixed amount, so the
        // control's expectation is its own and the variance reduction runs.
        if (spec.model == "black_scholes" && product.control_variable() >= 0)
        {
            const bool multi = spec.spots.size() >= 2;
            const std::optional<double> mean = product.black_scholes_control_mean(
                multi ? spec.spots : std::vector<Real>{spec.spot}, spec.rate,
                multi ? spec.dividends : std::vector<Real>{spec.dividend},
                multi ? spec.vols : std::vector<Real>{spec.vol},
                spec.forward_curve ? &*spec.forward_curve : nullptr);
            product.set_control_mean(mean);
            control_note = mean ? " | controlPays: its Black-Scholes expectation computed by the engine"
                                : " | controlPays ignored: a cash flow with no closed form the engine knows "
                                  "(vanilla, forward or fixed amount on a date, outside an if)";
        }
        else if (product.control_variable() >= 0)
            control_note = " | controlPays ignored: its expectation is known in closed form under Black-Scholes only";

        PricingSettings settings;
        settings.mc_paths = paths;
        settings.mc_seed = static_cast<int>(seed_value);
        settings.mc_antithetic = antithetic;
        settings.mc_sampler = sampler == "sobol"        ? SamplerKind::Sobol
                              : sampler == "stratified" ? SamplerKind::Stratified
                                                        : SamplerKind::PseudoRandom;
        // blueprint/wp/19-gpu.md §2.5: the deflated spots as control variates.
        settings.mc_spot_control = control_variate;
        // ... and a GHS drift, kept when a pilot shows it pays.
        settings.mc_importance_drift = importance_sampling;
        // blueprint/wp/19-gpu.md §8: CPU, GPU, or GPU when present.
        settings.mc_device = device == "gpu"    ? ComputeDevice::Gpu
                             : device == "auto" ? ComputeDevice::Auto
                                                : ComputeDevice::Cpu;
        settings.mc_rng = (rng == "philox") ? RngKind::Philox : RngKind::Pcg32;
        // WP 26 P4c, §9.4: multilevel Monte Carlo over the time step, to an
        // absolute target or a share of the price (floored at 1e-5 of the
        // spot, so that an option worth nothing still stops).
        settings.mc_mlmc_eps = mlmc_eps;
        settings.mc_mlmc_rel_eps = mlmc_rel_eps;
        if (mlmc_rel_eps > 0.0 && !(mlmc_eps > 0.0))
            settings.mc_mlmc_eps = 1e-5 * (spots.empty() ? spot : spots.front());
        // ... and the plain run's discretisation bias.
        settings.mc_bias_estimate = bias_estimate;
        settings.mc_deadline = deadline;

        // blueprint/wp/26-performance.md, P1e: the CPU run on several
        // threads, the same bits on any number of them (the default, as the
        // xVA's: the available CPUs, at most 16) -- the exercise rule's pilot
        // too (§17).
        ThreadPool pool;
        const std::size_t workers =
            threads > 0 ? threads - 1 : std::min<std::size_t>(available_cpus(), 16) - 1;
        if (workers > 0)
            pool.start_on_demand(workers);
        if (product.has_exercise())
            lsm_note = " | " + fit_exercise_policy(product, *sim_model, paths, seed_value, {},
                                                   workers > 0 ? &pool : nullptr,
                                                   return_exercise_rule && exercise_rule_error ? &fitted_groups : nullptr)
                                   .note();
        if (return_exercise_rule && product.has_exercise())
            fitted_rule = std::make_shared<FittedExerciseRule>(FittedExerciseRule{product.exercise_policy(), lsm_note, std::move(fitted_groups)});
        mc = simulate_script(product, *sim_model, settings, workers > 0 ? &pool : nullptr);
        n_events = product.timeline().size();
        advice = scripting::advise(product.analysis(), kind, product.timeline().back(),
                                   surface_T);
    }

    PricingResult res;
    res.npv = mc->npv();
    res.mc_std_error = mc->std_error();
    res.diagnostics = mc->diagnostics + " | scripted, " + std::to_string(n_events) +
                      " events" + (fuzzy ? ", fuzzy" : ", hard") + model_note + lsm_note + control_note;
    res.device = mc->device;
    res.gpus = mc->gpus;
    res.discretisation_bias = mc->discretisation_bias;
    res.discretisation_bias_std_error = mc->discretisation_bias_std_error;
    if (!mc->discretisation_bias_warning.empty())
        advice.push_back(bias_advice(mc->discretisation_bias_warning));
    py::dict out = pricing_result_to_dict(res);
    out["warnings"] = advice_to_py(advice);
    out["historical_payments"] = historical_payments;
    if (fitted_rule)
        out["exercise_rule"] = fitted_rule;
    return out;
}

// ── Validate a script without pricing it: parse + the pre-processing passes
//    only, no model, no Monte-Carlo. Lets a UI show the resolved timeline and
//    the detected variables (or the pointed parse error) instantly, before
//    committing to a full simulation.
using FixingsByIso = std::map<std::string, std::vector<double>>;

/// Observed spots by ISO date, for the events on or before the valuation date.
static std::map<quantModeling::Date, std::vector<double>> fixings_by_date(const FixingsByIso &by_iso)
{
    std::map<quantModeling::Date, std::vector<double>> out;
    for (const auto &[iso, spots] : by_iso)
        out.emplace(quantModeling::Date::from_iso(iso), spots);
    return out;
}

static py::dict validate_script(const std::string &script,
                                const std::string &valuation_date,
                                const std::string &day_count,
                                const FixingsByIso &historical_fixings,
                                bool past_rights_unexercised)
{
    using namespace quantModeling;

    const Date valuation = Date::from_iso(valuation_date);
    const DayCounter &basis = day_counter_by_name(day_count);
    const ValuationContext ctx{valuation, &basis, &NullCalendar::instance()};

    // Past events are fixings: replayed, and left out of the analysis (a
    // strike struck on a known close is a constant, not a path state).
    ScriptSettings settings;
    settings.past_rights_unexercised = past_rights_unexercised;
    const std::map<Date, std::vector<double>> fixings = fixings_by_date(historical_fixings);
    // Without the GIL (issue #967): a script long to analyse holds its own
    // thread, not every request of the API.
    const ScriptedProduct<Real> product = [&]
    {
        const py::gil_scoped_release release;
        return ScriptedProduct<Real>(script, ctx, settings, fixings);
    }();

    const std::vector<Date> dates = product.event_dates();
    const TimeLine &times = product.timeline();

    py::list events;
    for (std::size_t i = 0; i < dates.size(); ++i)
    {
        py::dict e;
        e["date"] = dates[i].to_iso();
        e["t"] = times[i];
        events.append(e);
    }

    py::list variables;
    for (const std::string &name : product.variable_names())
        variables.append(name);

    const scripting::ScriptAnalysis &a = product.analysis();
    py::dict analysis;
    analysis["n_underlyings"] = a.n_underlyings;
    analysis["nonlinear_in_spot"] = a.nonlinear_in_spot;
    analysis["spot_threshold_test"] = a.spot_threshold_test;
    analysis["spot_comparison"] = a.spot_comparison;
    analysis["last_step_digital"] = a.last_step_digital;
    analysis["knock_out"] = a.knock_out;
    analysis["knock_outs_on_thresholds"] = a.knock_outs_on_thresholds;
    analysis["path_dependent"] = a.path_dependent;
    // The flags a fuzzy run tests in the `if` that resets them, by name
    // (#752): the API warns when the request runs fuzzy.
    py::list self_referencing;
    for (const std::size_t slot : a.fuzzy_self_referencing_flags)
        self_referencing.append(product.variable_names().at(slot));
    analysis["fuzzy_self_referencing_flags"] = self_referencing;

    // The flows the past events paid (undiscounted, at their dates): an
    // expired product's settlement (WP 36).
    py::list flows;
    for (const auto &[when, amount] : product.historical_flows())
    {
        py::dict f;
        f["date"] = when.to_iso();
        f["amount"] = amount;
        flows.append(f);
    }

    py::dict out;
    out["events"] = events;
    out["variables"] = variables;
    out["analysis"] = analysis;
    out["historical_flows"] = flows;
    out["historical_payments"] = product.historical_payments();
    // What 'auto' picks when the market surface and its stochastic-vol
    // calibration are both available -- the usual case, announced before
    // pricing; price_script's caller reports the actual choice.
    out["recommendation"] = recommendation_to_py(
        scripting::recommend(a, scripting::ModelAvailability{true, true}));
    return out;
}

void register_scripting(py::module_ &m)
{
    m.def("price_dated_asian", &price_dated_asian, py::arg("spot"),
          py::arg("rate"), py::arg("dividend"), py::arg("vol"),
          py::arg("valuation_date"), py::arg("fixing_dates"), py::arg("strike"),
          py::arg("is_call"), py::arg("geometric"), py::arg("day_count"),
          py::arg("n_paths"), py::arg("seed"), py::arg("sampler"),
          "Price an average-price Asian from ISO-8601 fixing dates via the "
          "timeline simulation engine (calendar / day-count layer).");
    py::class_<FittedExerciseRule, std::shared_ptr<FittedExerciseRule>>(
        m, "ExerciseRule", "The early-exercise rule a price_script run fitted (opaque).");
    m.def("price_script", &price_script, py::arg("script"), py::arg("spot"),
          py::arg("rate"), py::arg("dividend"), py::arg("vol"),
          py::arg("valuation_date"), py::arg("day_count") = "ACT/365F",
          py::arg("fuzzy") = false, py::arg("default_eps") = 0.01,
          py::arg("n_paths") = 200000, py::arg("seed") = 1,
          py::arg("sampler") = "sobol", py::arg("greeks_method") = "none",
          py::arg("model") = "black_scholes",
          py::arg("K_grid") = std::vector<double>{},
          py::arg("T_grid") = std::vector<double>{},
          py::arg("sigma_loc_flat") = std::vector<double>{},
          py::arg("steps_per_year") = 52,
          py::arg("historical_fixings") =
              std::map<std::string, std::vector<double>>{},
          py::arg("heston") = std::map<std::string, double>{},
          py::arg("leverage_flat") = std::vector<double>{},
          py::arg("spots") = std::vector<double>{},
          py::arg("dividends") = std::vector<double>{},
          py::arg("vols") = std::vector<double>{},
          py::arg("correlation") = std::vector<double>{},
          py::arg("device") = "cpu", py::arg("rng") = "pcg32",
          py::arg("control_variate") = false, py::arg("antithetic") = true,
          py::arg("importance_sampling") = false,
          py::arg("K_grids") = std::vector<std::vector<double>>{},
          py::arg("T_grids") = std::vector<std::vector<double>>{},
          py::arg("sigma_loc_flats") = std::vector<std::vector<double>>{},
          py::arg("rough_bergomi") = std::map<std::string, double>{},
          py::arg("xi_times") = std::vector<double>{},
          py::arg("xi_values") = std::vector<double>{},
          py::arg("hull_white") = std::map<std::string, double>{},
          py::arg("curve_times") = std::vector<double>{},
          py::arg("curve_dfs") = std::vector<double>{}, py::arg("threads") = 0,
          py::arg("mlmc_eps") = 0.0, py::arg("milstein") = false, py::arg("mlmc_rel_eps") = 0.0,
          py::arg("bias_estimate") = false, py::arg("second_order") = false,
          py::arg("terms_as_parameters") = false,
          py::arg("curve_factor_basis") = std::vector<double>{},
          py::arg("curve_factor_labels") = std::vector<std::string>{},
          py::arg("curve_factor_mean_reversion") = std::vector<double>{},
          py::arg("curve_factor_sigma") = std::vector<double>{},
          py::arg("past_rights_unexercised") = false, py::arg("variance_scheme") = "euler",
          py::arg("knock_outs_as_thresholds") = false, py::arg("time_limit") = 0.0,
          py::arg("forward_times") = std::vector<double>{}, py::arg("forwards") = std::vector<double>{},
          py::arg("forward_dfs") = std::vector<double>{},
          py::arg("carry_times") = std::vector<double>{}, py::arg("carry_dfs") = std::vector<double>{},
          py::arg("milstein_before_dates") = false, py::arg("second_order_jumps_measured") = false,
          py::arg("exercise_rule") = std::shared_ptr<FittedExerciseRule>{}, py::arg("return_exercise_rule") = false,
          py::arg("exercise_variance_scheme") = "", py::arg("exercise_rule_error") = false,
          py::arg("variance_bump_scheme") = "euler", py::arg("variance_bump_steps_per_year") = 0,
          py::arg("exercise_steps_per_year") = 0, py::arg("cancel") = py::none(),
          py::arg("preintegration") = false, py::arg("jumps") = std::map<std::string, double>{},
          py::arg("asset_params") = std::vector<std::map<std::string, double>>{}, py::arg("common_jump_share") = 0.0,
          "Price a payoff script (blueprint/wp/16-scripting.md) via the "
          "timeline simulation engine. cancel: a callable without argument, true to stop; a simulation "
          "on the CPU reads it about every 50 ms and ends with SimulationStopped (a run on the GPU does not). "
          "It never changes the result of a run that is not stopped. preintegration: the adjoint risks integrate "
          "the script's thresholds along the spot's own Brownian motion instead of smoothing them (issue #747; "
          "WP 26); PreintegrationRefused, before any simulation, when the script or the model does not allow it. return_exercise_rule: a price run returns the early-exercise "
          "rule it fitted as 'exercise_rule', which an adjoint run of the same request takes as "
          "exercise_rule instead of fitting its own; exercise_variance_scheme: the scheme an adjoint "
          "run fits its rule under when it has to ('' : its own), at exercise_steps_per_year (0: its own); "
          "exercise_rule_error: an adjoint run "
          "adds to each risk's error what the noise of the fitted rule does to it (one more run's worth of "
          "paths; WP 16 § 16), and the price run that returns the rule must ask for it too. variance_bump_scheme, "
          "variance_bump_steps_per_year: how an adjoint run under Heston or SLV steps the bumped prices that "
          "replace its risks to the variance parameters below Feller (0: the run's steps). second_order_jumps_measured: a hard payoff "
          "comparing the spot takes the bump on the GPU's hard adjoint for its "
          "second order (a library product whose jumps were measured to cost that "
          "adjoint less than its error, # greeks: unsmoothed; WP 26 § #744). "
          "terms_as_parameters: the script's numbers "
          "are a product's terms (a library product), read as data by the GPU's "
          "compiled kernel so that one kernel serves every set of terms; same bits. "
          "threads: CPU threads of a CPU run "
          "(0, the default: the available CPUs, at most 16); Philox, Sobol and "
          "stratified runs give the same bits on any number of them (a script "
          "with early exercise included), a PCG32 run stays on one thread "
          "(blueprint/wp/26-performance.md, P1e). Raises on a malformed script, with "
          "the offending line and column in the message. mlmc_eps > 0: "
          "multilevel Monte Carlo over the time step to that root-mean-square "
          "error, when the script suits it (local vol, one payoff, no early "
          "exercise; CPU, pseudo-random; blueprint/wp/26-performance.md §8); "
          "milstein: the Milstein step under local vol. mlmc_rel_eps > 0: "
          "the multilevel target as a share of the price (floored at mlmc_eps, "
          "or 1e-5 of the spot). bias_estimate: estimate the discretisation "
          "bias of a plain run (steps halved; 0 for a model simulated exactly), "
          "returned as discretisation_bias. greeks_method: "
          "'none' (default) or 'aad' -- every model parameter's sensitivity "
          "(blueprint/wp/17-aad.md), at roughly 3-5x one price's cost "
          "regardless of how many; on the GPU (device 'gpu' or 'auto') by "
          "forward-mode duals or the per-path adjoint (blueprint/wp/19-gpu.md "
          "§6). 'bump' is not offered for scripted payoffs. sampler: "
          "'sobol' (the default: randomised QMC, Brownian bridge), 'pseudo' "
          "or 'stratified' (terminal value stratified, "
          "path by Brownian bridge); control_variate: regress the deflated "
          "spots out of the payoff (blueprint/wp/19-gpu.md §2.5); antithetic: "
          "pair each path with its mirror (price only; the default); "
          "importance_sampling: a Glasserman-Heidelberger-Shahabuddin drift, "
          "kept only when a pilot shows it lowers the variance (price only). "
          "Sobol runs on the GPU and under AAD too. model 'hull_white': the "
          "equity under stochastic Hull-White rates, hull_white = {mean_reversion, "
          "sigma, rho}, fitted to the discount curve (curve_times, curve_dfs) or "
          "to the flat `rate` when they are empty; df() reads the simulated curve. Its "
          "AAD risks: rate_vol (sigma, a held) and one per curve factor -- the pillar zero "
          "rates move by curve_factor_basis (pillars x factors, row-major) per unit of "
          "each factor named in curve_factor_labels; empty: one 'curve_parallel'. "
          "curve_factor_mean_reversion / curve_factor_sigma: each factor's move of a and sigma "
          "(a calibration followed: the risk to a swaption vol, or to a swap rate with a and sigma "
          "recalibrated); given, the risks add 'mean_reversion' (a itself), last. "
          "model 'bates': heston plus jumps = {jump_intensity (a year), jump_mean, jump_vol} (log-normal jumps, "
          "calibrate_jumps), or, with `spots`, one dict of both per underlying in asset_params, the spots' Brownians "
          "correlated by `correlation` and common_jump_share of the slowest one's jumps striking all at once; 'merton': the flat `vol` plus the same jumps; 'kou': `vol` plus jumps = "
          "{jump_intensity, jump_prob_up, jump_eta_up, jump_eta_down} (double exponential). On the CPU, without "
          "knockOut*() and lastStep*() conditioning. "
          "model 'heston_hull_white': Heston (heston = {v0, kappa, theta, xi, rho}, the variance by QE "
          "whatever variance_scheme) under the same Hull-White rates, hull_white = {mean_reversion, sigma, "
          "rho (equity-rates), rho_variance (variance-rates)}; prices on the CPU or the GPU, AAD risks (spot, "
          "div, v0, kappa, theta, xi, rho, rate_vol, rho_spot_rate, rho_variance_rate and the curve factors) on the CPU. "
          "forward_times / forwards / forward_dfs: the market's forward curve (blueprint/wp/32-forward-curve.md): "
          "black_scholes, local_vol, heston, slv, bates, merton, kou and rough_bergomi on one underlying step on its carry and "
          "discount on its DF(t) (forward_dfs empty: on the flat `rate`), and `rate` and `dividend` are then "
          "not read; the AAD risks add zero[t] and div_yield[t] per pillar (t its time in years), summing to `rate` and `div`. "
          "carry_times / carry_dfs (hull_white, heston_hull_white; issue 635): the equity's carry term structure "
          "C(t) = exp(-integral of q), log-linear between the pillars, the first pillar's carry rate before it and "
          "the last one's beyond, on top of `dividend` (its parallel shift): the forward is "
          "S e^{-dividend t} C(t) / P(0, t).");
    m.def(
        "recommend_script_model",
        [](const std::string &script, const std::string &valuation_date,
           const std::string &day_count, bool market_surface, bool stochastic,
           const FixingsByIso &historical_fixings)
        {
            using namespace quantModeling;
            const Date valuation = Date::from_iso(valuation_date);
            const ValuationContext ctx{valuation, &day_counter_by_name(day_count),
                                       &NullCalendar::instance()};
            const std::map<Date, std::vector<double>> fixings = fixings_by_date(historical_fixings);
            const scripting::ScriptAnalysis analysis = [&]
            {
                const py::gil_scoped_release release; // issue #967, as validate_script
                return ScriptedProduct<Real>(script, ctx, {}, fixings).analysis();
            }();
            return recommendation_to_py(
                scripting::recommend(analysis, scripting::ModelAvailability{market_surface, stochastic}));
        },
        py::arg("script"), py::arg("valuation_date"), py::arg("day_count") = "ACT/365F",
        py::arg("market_surface") = true, py::arg("stochastic") = true,
        py::arg("historical_fixings") = FixingsByIso{},
        "The simplest model that captures what the script's price depends on "
        "(scripting/model_advice.hpp recommend()), among those available: "
        "{model, code, reason}. Events on or before the valuation date take "
        "their spots from historical_fixings ({iso date: [spot per asset]}) "
        "and are left out of the analysis.");
    m.def("validate_script", &validate_script, py::arg("script"),
          py::arg("valuation_date"), py::arg("day_count") = "ACT/365F",
          py::arg("historical_fixings") = FixingsByIso{},
          py::arg("past_rights_unexercised") = false,
          "Parse a payoff script and resolve its timeline without pricing "
          "it. Raises the same way price_script does on a malformed script. "
          "Events on or before the valuation date take their spots from "
          "historical_fixings, as in price_script.");
    m.def("simulate_black_scholes_paths", &simulate_black_scholes_paths_impl,
          py::arg("spot"), py::arg("rate"), py::arg("dividend"), py::arg("vol"), py::arg("ttm"),
          py::arg("n_steps") = 100, py::arg("n_paths") = 30, py::arg("seed") = 1,
          "Simulate exact GBM paths under Black-Scholes -- for a display chart, not pricing "
          "(use price_vanilla_* for that).");

    m.def("simulate_sabr_paths", &simulate_sabr_paths_impl,
          py::arg("forward"), py::arg("alpha"), py::arg("beta"), py::arg("rho"), py::arg("nu"),
          py::arg("ttm"), py::arg("n_steps") = 100, py::arg("n_paths") = 30, py::arg("seed") = 1,
          "Simulate illustrative SABR paths via Euler discretisation -- for a display chart, "
          "not pricing (see engines/pde/sabr_pde.hpp for arbitrage-free pricing).");
}
