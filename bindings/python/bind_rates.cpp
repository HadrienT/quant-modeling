// Python bindings, rates (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/engines/analytic/cds.hpp"
#include "quantModeling/instruments/credit/standard_cds.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/hull_white_calibration.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/models/credit/merton_structural.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <array>
#include <map>
#include <tuple>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;

// ── Discount-curve bootstrap (market/curve_bootstrap.hpp) ─────────────────────
//
// For the rates page: a government par-yield curve (Treasury CMT, JGB) becomes a
// discount curve with the desk algorithm already in the library, rather than a
// second implementation in Python. Rates are decimals (0.0397), times in years.
// Returns the pillar times and their discount factors; discount_factors() then
// queries that curve with DiscountCurve's own interpolation (log-linear in the
// discount factor), so derived zero and forward rates use the exact rule the
// bootstrap solved under.

static py::dict bootstrap_discount_curve_impl(
    const std::vector<std::pair<quantModeling::Time, quantModeling::Real>> &deposits,
    const std::vector<std::pair<quantModeling::Time, quantModeling::Real>> &semiannual_par)
{
    std::vector<quantModeling::DepositQuote> dep;
    std::vector<quantModeling::ParRateQuote> par;
    std::vector<quantModeling::Time> pillars;
    for (const auto &[t, r] : deposits)
    {
        dep.push_back({t, r});
        pillars.push_back(t);
    }
    for (const auto &[t, y] : semiannual_par)
    {
        par.push_back(quantModeling::make_semiannual_bond_quote(t, y));
        pillars.push_back(t);
    }
    const quantModeling::DiscountCurve curve = quantModeling::bootstrap_curve(dep, par);
    std::sort(pillars.begin(), pillars.end());
    std::vector<quantModeling::Real> dfs;
    dfs.reserve(pillars.size());
    for (const quantModeling::Time t : pillars)
        dfs.push_back(curve.discount(t));
    py::dict out;
    out["times"] = pillars;
    out["discount_factors"] = dfs;
    return out;
}

static std::vector<quantModeling::Real> discount_factors_impl(
    std::vector<quantModeling::Time> times, std::vector<quantModeling::Real> dfs,
    const std::vector<quantModeling::Time> &query_times)
{
    const quantModeling::DiscountCurve curve = rate_curve(std::move(times), std::move(dfs));
    std::vector<quantModeling::Real> out;
    out.reserve(query_times.size());
    for (const quantModeling::Time t : query_times)
        out.push_back(curve.discount(t));
    return out;
}

// ── Credit (market/credit_curve.hpp, credit_bootstrap.hpp, engines/analytic/cds.hpp,
//    models/credit/merton_structural.hpp) ─────────────────────────────────────
//
// For the credit page. A discount curve crosses the boundary as its pillars
// (times, discount factors) — what bootstrap_discount_curve returns — and a
// credit curve as (times, hazards). Spreads and rates are decimals.

namespace
{
    quantModeling::DiscountCurve discount_from(std::vector<quantModeling::Time> times,
                                               std::vector<quantModeling::Real> dfs)
    {
        if (times.empty())
            return quantModeling::DiscountCurve(0.0);
        return rate_curve(std::move(times), std::move(dfs));
    }
} // namespace

static py::dict bootstrap_credit_curve_impl(
    const std::vector<std::pair<quantModeling::Time, quantModeling::Real>> &spreads,
    std::vector<quantModeling::Time> discount_times, std::vector<quantModeling::Real> discount_dfs,
    quantModeling::Real recovery, int frequency)
{
    std::vector<quantModeling::CdsQuote> quotes;
    for (const auto &[t, s] : spreads)
        quotes.push_back({t, s});
    const auto curve = quantModeling::bootstrap_credit_curve(
        quotes, discount_from(std::move(discount_times), std::move(discount_dfs)), recovery,
        frequency);
    py::dict out;
    out["times"] = curve.times();
    out["hazards"] = curve.hazards();
    return out;
}

static std::vector<quantModeling::Real> survival_probabilities_impl(
    std::vector<quantModeling::Time> times, std::vector<quantModeling::Real> hazards,
    const std::vector<quantModeling::Time> &query_times)
{
    const quantModeling::CreditCurve curve(std::move(times), std::move(hazards));
    std::vector<quantModeling::Real> out;
    out.reserve(query_times.size());
    for (const quantModeling::Time t : query_times)
        out.push_back(curve.survival(t));
    return out;
}

static py::dict cds_legs_impl(quantModeling::Time maturity, quantModeling::Real spread,
                              std::vector<quantModeling::Time> hazard_times,
                              std::vector<quantModeling::Real> hazards,
                              std::vector<quantModeling::Time> discount_times,
                              std::vector<quantModeling::Real> discount_dfs,
                              quantModeling::Real recovery, int frequency)
{
    const auto cds = quantModeling::make_cds(maturity, spread, frequency);
    const auto legs = quantModeling::cds_legs(
        cds, discount_from(std::move(discount_times), std::move(discount_dfs)),
        quantModeling::CreditCurve(std::move(hazard_times), std::move(hazards)), recovery);
    py::dict out;
    out["risky_annuity"] = legs.risky_annuity;
    out["accrued_on_default"] = legs.accrued_on_default;
    out["protection"] = legs.protection;
    out["par_spread"] = legs.par_spread();
    out["npv"] = quantModeling::cds_npv(cds, legs);
    return out;
}

// ── Dated CDS: the ISDA standard contract (instruments/credit/standard_cds.hpp) ──
//
// For the issuer curves read off traded CDS (api/app/issuer_credit.py). Dates
// are ISO strings, times are ACT/365F from the trade date, and points upfront
// are the buyer's clean price per unit notional (no accrued premium).

namespace
{
    /// The payment calendar of the standard contracts in a currency. Another
    /// currency is refused: its contracts have conventions not written here.
    const quantModeling::Calendar &cds_calendar(const std::string &currency)
    {
        using namespace quantModeling;
        static const JointCalendar usd({&UnitedStates::instance(), &UnitedKingdom::instance()});
        static const JointCalendar eur({&TARGET::instance(), &UnitedKingdom::instance()});
        if (currency == "USD")
            return usd;
        if (currency == "EUR")
            return eur;
        throw InvalidInput("no standard CDS calendar for the currency '" + currency + "' (USD or EUR)");
    }

    quantModeling::DatedCds standard_cds(const std::string &trade, const std::string &maturity,
                                         quantModeling::Real coupon, const std::string &currency)
    {
        return quantModeling::make_standard_cds(quantModeling::Date::from_iso(trade),
                                                quantModeling::Date::from_iso(maturity), coupon,
                                                cds_calendar(currency));
    }
} // namespace

static py::dict bootstrap_standard_cds_curve_impl(
    const std::string &trade_date,
    const std::vector<std::tuple<std::string, quantModeling::Real, quantModeling::Real>> &quotes,
    std::vector<quantModeling::Time> discount_times, std::vector<quantModeling::Real> discount_dfs,
    quantModeling::Real recovery, const std::string &currency)
{
    std::vector<quantModeling::DatedCdsQuote> dated;
    for (const auto &[maturity, coupon, points] : quotes)
        dated.push_back({standard_cds(trade_date, maturity, coupon, currency), points});
    const auto curve = quantModeling::bootstrap_dated_credit_curve(
        std::move(dated), discount_from(std::move(discount_times), std::move(discount_dfs)), recovery);
    py::dict out;
    out["times"] = curve.times();
    out["hazards"] = curve.hazards();
    return out;
}

static py::dict value_standard_cds_impl(const std::string &trade_date, const std::string &maturity,
                                        quantModeling::Real coupon,
                                        std::vector<quantModeling::Time> hazard_times,
                                        std::vector<quantModeling::Real> hazards,
                                        std::vector<quantModeling::Time> discount_times,
                                        std::vector<quantModeling::Real> discount_dfs,
                                        quantModeling::Real recovery, const std::string &currency)
{
    const auto v = quantModeling::value_dated_cds(
        standard_cds(trade_date, maturity, coupon, currency),
        discount_from(std::move(discount_times), std::move(discount_dfs)),
        quantModeling::CreditCurve(std::move(hazard_times), std::move(hazards)), recovery);
    py::dict out;
    out["points_upfront"] = v.points_upfront;
    out["accrued"] = v.accrued;
    out["cash"] = v.dirty;
    out["par_spread"] = v.par_spread;
    out["risky_annuity"] = v.risky_annuity;
    return out;
}

static quantModeling::Real standard_cds_quoted_spread_impl(const std::string &trade_date, const std::string &maturity,
                                                           quantModeling::Real coupon, quantModeling::Real points_upfront,
                                                           std::vector<quantModeling::Time> discount_times,
                                                           std::vector<quantModeling::Real> discount_dfs,
                                                           quantModeling::Real recovery, const std::string &currency)
{
    return quantModeling::quoted_spread_from_points_upfront(
        standard_cds(trade_date, maturity, coupon, currency), points_upfront,
        discount_from(std::move(discount_times), std::move(discount_dfs)), recovery);
}

static quantModeling::Real standard_cds_points_upfront_impl(const std::string &trade_date, const std::string &maturity,
                                                            quantModeling::Real coupon, quantModeling::Real quoted_spread,
                                                            std::vector<quantModeling::Time> discount_times,
                                                            std::vector<quantModeling::Real> discount_dfs,
                                                            quantModeling::Real recovery, const std::string &currency)
{
    return quantModeling::points_upfront_from_quoted_spread(
        standard_cds(trade_date, maturity, coupon, currency), quoted_spread,
        discount_from(std::move(discount_times), std::move(discount_dfs)), recovery);
}

static py::dict merton_calibrate_impl(quantModeling::Real equity_value,
                                      quantModeling::Real equity_vol,
                                      quantModeling::Real debt_face, quantModeling::Real rate,
                                      quantModeling::Time horizon)
{
    const auto c =
        quantModeling::calibrate_merton(equity_value, equity_vol, debt_face, rate, horizon);
    py::dict out;
    out["asset_value"] = c.firm.asset_value;
    out["asset_vol"] = c.firm.asset_vol;
    out["iterations"] = c.iterations;
    out["converged"] = c.converged;
    out["relative_residual"] = c.relative_residual;
    return out;
}

static py::dict merton_term_structure_impl(quantModeling::Real asset_value,
                                           quantModeling::Real asset_vol,
                                           quantModeling::Real debt_face, quantModeling::Real rate,
                                           const std::vector<quantModeling::Time> &maturities)
{
    const quantModeling::MertonFirm firm{asset_value, asset_vol, debt_face, rate};
    std::vector<quantModeling::Real> spread, pd, dd, recovery;
    for (const quantModeling::Time T : maturities)
    {
        spread.push_back(firm.credit_spread(T));
        pd.push_back(firm.default_probability(T));
        dd.push_back(firm.distance_to_default(T));
        recovery.push_back(firm.expected_recovery(T));
    }
    py::dict out;
    out["maturities"] = maturities;
    out["credit_spread"] = spread;
    out["default_probability"] = pd;
    out["distance_to_default"] = dd;
    out["expected_recovery"] = recovery;
    return out;
}

static py::dict black_cox_calibrate_impl(quantModeling::Real equity_value,
                                         quantModeling::Real equity_vol,
                                         quantModeling::Real debt_face, quantModeling::Real rate,
                                         quantModeling::Real covenant_ratio,
                                         quantModeling::Time horizon)
{
    // Black-Cox section III's covenant (C = ratio x D, gamma = r): the same
    // boundary at every maturity of the term structure below.
    const auto c = quantModeling::calibrate_black_cox(
        equity_value, equity_vol, debt_face, rate, covenant_ratio * debt_face, rate, horizon);
    py::dict out;
    out["asset_value"] = c.firm.asset_value;
    out["asset_vol"] = c.firm.asset_vol;
    out["iterations"] = c.iterations;
    out["converged"] = c.converged;
    out["relative_residual"] = c.relative_residual;
    return out;
}

static py::dict black_cox_term_structure_impl(quantModeling::Real asset_value,
                                              quantModeling::Real asset_vol,
                                              quantModeling::Real debt_face,
                                              quantModeling::Real rate,
                                              quantModeling::Real covenant_ratio,
                                              const std::vector<quantModeling::Time> &maturities)
{
    const quantModeling::BlackCoxFirm firm =
        quantModeling::black_cox_covenant(asset_value, asset_vol, debt_face, rate, covenant_ratio);
    std::vector<quantModeling::Real> spread, pd, survival;
    for (const quantModeling::Time T : maturities)
    {
        spread.push_back(firm.credit_spread(T));
        pd.push_back(firm.default_probability(T));
        survival.push_back(firm.survival_probability(T));
    }
    py::dict out;
    out["maturities"] = maturities;
    out["credit_spread"] = spread;
    out["default_probability"] = pd;
    out["covenant_survival"] = survival;
    return out;
}

// ── Rates (market/multi_curve_bootstrap.hpp, engines/analytic/swap.hpp,
//    hull_white_swaption.hpp, market/hull_white_calibration.hpp) ──────────────
//
// For the rates page (blueprint/wp/21-rates.md). Curves cross the boundary as
// their pillars (times, discount factors) and are rebuilt here with a flat
// forward outside them (CurveExtrapolation::FlatForward); inside, the
// interpolation is the bootstrap's own. Rates and vols are decimals.

namespace
{
    namespace qm_ = quantModeling;

    py::dict curve_dict(const qm_::DiscountCurve &c)
    {
        py::dict out;
        out["times"] = c.pillar_times();
        out["discount_factors"] = c.pillar_discount_factors();
        return out;
    }
} // namespace

static py::dict bootstrap_ois_curve_impl(const std::vector<std::pair<qm_::Time, qm_::Real>> &deposits,
                                         const std::vector<std::pair<qm_::Time, qm_::Real>> &ois)
{
    std::vector<qm_::DepositQuote> dep;
    std::vector<qm_::ParRateQuote> par;
    for (const auto &[t, r] : deposits)
        dep.push_back({t, r});
    for (const auto &[t, r] : ois)
        par.push_back(qm_::make_ois_quote(t, r));
    return curve_dict(qm_::bootstrap_curve(dep, par));
}

static py::dict bootstrap_projection_curve_impl(
    std::vector<qm_::Time> discount_times, std::vector<qm_::Real> discount_dfs,
    const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &fras,
    const std::vector<std::pair<qm_::Time, qm_::Real>> &swaps, int fixed_frequency, int float_frequency)
{
    const qm_::DiscountCurve disc = rate_curve(std::move(discount_times), std::move(discount_dfs));
    std::vector<qm_::FraQuote> f;
    for (const auto &[s, e, r] : fras)
        f.push_back({s, e, r, e - s});
    std::vector<qm_::ProjectionSwapQuote> q;
    for (const auto &[t, r] : swaps)
        q.push_back(qm_::make_projection_swap_quote(t, r, fixed_frequency, float_frequency));
    return curve_dict(qm_::bootstrap_projection_curve(disc, f, q));
}

static std::vector<qm_::Real> rate_curve_discount_factors_impl(std::vector<qm_::Time> times,
                                                               std::vector<qm_::Real> dfs,
                                                               const std::vector<qm_::Time> &query_times)
{
    const qm_::DiscountCurve c = rate_curve(std::move(times), std::move(dfs));
    std::vector<qm_::Real> out;
    for (const qm_::Time t : query_times)
        out.push_back(c.discount(t));
    return out;
}

static py::dict price_swap_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd, std::vector<qm_::Time> pt,
                                std::vector<qm_::Real> pd, qm_::Time start, qm_::Time tenor, qm_::Real fixed_rate,
                                int fixed_frequency, int float_frequency, qm_::Real notional, bool payer,
                                qm_::Real spread)
{
    const qm_::DiscountCurve disc = rate_curve(std::move(dt), std::move(dd));
    const qm_::DiscountCurve proj = rate_curve(std::move(pt), std::move(pd));
    const auto swap =
        qm_::make_swap(start, tenor, fixed_rate, fixed_frequency, float_frequency, notional, payer, spread);
    const auto v = qm_::value_swap(swap, qm_::MultiCurve{disc, proj});
    py::dict out;
    out["npv"] = v.npv;
    out["fixed_leg"] = v.fixed_leg;
    out["floating_leg"] = v.floating_leg;
    out["annuity"] = v.annuity;
    out["par_rate"] = v.par_rate;
    // PV01: the value of 1bp on the fixed rate, per the notional.
    out["pv01"] = v.annuity * notional * 1e-4;
    py::list fixed, floating;
    for (const auto &c : swap.fixed_leg)
        fixed.append(py::make_tuple(c.start, c.end, c.payment, c.accrual, disc.discount(c.payment)));
    for (const auto &c : swap.floating_leg)
        floating.append(py::make_tuple(c.start, c.end, c.payment, c.accrual, disc.discount(c.payment),
                                       qm_::forward_rate(proj, c.start, c.end, c.accrual)));
    out["fixed_periods"] = fixed;
    out["floating_periods"] = floating;
    return out;
}

static py::dict price_swaption_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd, std::vector<qm_::Time> pt,
                                    std::vector<qm_::Real> pd, qm_::Time expiry, qm_::Time tenor,
                                    std::optional<qm_::Real> strike, bool payer, int fixed_frequency,
                                    int float_frequency, qm_::Real notional, std::optional<qm_::Real> normal_vol,
                                    std::optional<qm_::Real> lognormal_vol, qm_::Real shift,
                                    std::optional<std::tuple<qm_::Real, qm_::Real, qm_::Real, qm_::Real>> sabr,
                                    std::optional<std::pair<qm_::Real, qm_::Real>> hull_white,
                                    const std::vector<qm_::Time> &bermudan_exercises, bool sabr_pde)
{
    const qm_::DiscountCurve disc = rate_curve(std::move(dt), std::move(dd));
    const qm_::DiscountCurve proj = rate_curve(std::move(pt), std::move(pd));
    qm_::Swaption swpt(qm_::make_swap(expiry, tenor, 0.0, fixed_frequency, float_frequency, notional, payer), expiry);
    const auto f = qm_::swaption_forward(swpt, qm_::MultiCurve{disc, proj});
    const qm_::Real K = strike.value_or(f.forward);
    swpt.swap.fixed_rate = K;
    const qm_::Real A = f.annuity * notional;
    py::dict out;
    out["forward"] = f.forward;
    out["annuity"] = f.annuity;
    out["strike"] = K;
    if (normal_vol)
        out["bachelier"] = qm_::bachelier_swaption(payer, f.forward, K, expiry, *normal_vol, A);
    if (lognormal_vol)
        out["black"] = qm_::black_swaption(payer, f.forward, K, expiry, *lognormal_vol, A, shift);
    if (sabr)
    {
        const auto &[alpha, beta, rho, nu] = *sabr;
        const qm_::SABRParams p{alpha, beta, rho, nu};
        out["sabr"] = qm_::sabr_swaption(payer, f.forward, K, expiry, p, A, shift);
        out["sabr_lognormal_vol"] = qm_::sabr_implied_vol(f.forward + shift, K + shift, expiry, p);
        if (sabr_pde)
        {
            // The same SABR without Hagan's expansion: the model's 2D PDE
            // through the registry (issue #632), a payer being a call on the
            // swap rate under the annuity measure.
            qm_::ForwardOptionSABRInput in{};
            in.forward = f.forward;
            in.strike = K;
            in.expiry = expiry;
            in.sabr = p;
            in.is_call = payer;
            in.numeraire = A;
            in.shift = shift;
            const auto res = qm_::default_registry().price(
                {qm_::InstrumentKind::ForwardOption, qm_::ModelKind::SABR, qm_::EngineKind::PDEFiniteDifference, in});
            const qm_::Real call = res.npv / A + (payer ? 0.0 : f.forward - K);
            out["sabr_pde"] = res.npv;
            out["sabr_pde_lognormal_vol"] = qm_::black76_implied_vol(call, f.forward + shift, K + shift, expiry, 1.0);
            out["sabr_pde_grid"] = py::make_tuple(in.pde.x_intervals, in.pde.y_intervals, in.pde.time_steps);
        }
    }
    if (hull_white)
    {
        const qm_::HullWhiteCurveModel m(hull_white->first, hull_white->second, disc, proj);
        const qm_::Real price = qm_::hull_white_european_swaption(swpt, m);
        out["hull_white"] = price;
        out["hull_white_normal_vol"] = qm_::bachelier_implied_vol(payer, price, f.forward, K, expiry, A);
        if (!bermudan_exercises.empty())
            out["hull_white_bermudan"] =
                qm_::hull_white_bermudan_swaption(qm_::BermudanSwaption(swpt.swap, bermudan_exercises), m);
    }
    return out;
}

static py::dict calibrate_hull_white_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd,
                                          std::vector<qm_::Time> pt, std::vector<qm_::Real> pd,
                                          const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &quotes,
                                          int fixed_frequency, int float_frequency,
                                          std::optional<qm_::Real> fixed_mean_reversion, const py::object &cancel)
{
    const qm_::calibration::StopTest stop = stop_test(cancel);
    const qm_::DiscountCurve disc = rate_curve(std::move(dt), std::move(dd));
    const qm_::DiscountCurve proj = rate_curve(std::move(pt), std::move(pd));
    std::vector<qm_::SwaptionVolQuote> q;
    for (const auto &[e, t, v] : quotes)
        q.push_back({e, t, v});
    qm_::HullWhiteCalibration c;
    {
        py::gil_scoped_release release;
        c = qm_::calibrate_hull_white(disc, proj, q, fixed_frequency, float_frequency, fixed_mean_reversion, stop);
    }
    py::dict out;
    out["mean_reversion"] = c.mean_reversion;
    out["sigma"] = c.sigma;
    out["mean_reversion_free"] = c.mean_reversion_free;
    out["rmse_bp"] = c.report.rmse;
    out["worst_bp"] = c.report.worst_residual;
    out["iterations"] = c.report.iterations;
    out["converged"] = c.report.converged;
    out["seconds"] = c.report.wall_time_seconds;
    out["strikes"] = c.strikes;
    out["market_vols"] = c.market_vols;
    out["model_vols"] = c.model_vols;
    return out;
}

// The ATM normal vols of given Hull-White (a, sigma) on the swaption quotes
// calibrate_hull_white fits (issue #402, a model scenario), and their errors
// in bp of normal vol: the calibrated parameters give its residuals.
static py::dict hull_white_vol_errors_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd,
                                           std::vector<qm_::Time> pt, std::vector<qm_::Real> pd,
                                           const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &quotes,
                                           qm_::Real mean_reversion, qm_::Real sigma, int fixed_frequency,
                                           int float_frequency)
{
    if (quotes.empty())
        throw std::invalid_argument("hull_white_vol_errors: no quote");
    const qm_::DiscountCurve disc = rate_curve(std::move(dt), std::move(dd));
    const qm_::DiscountCurve proj = rate_curve(std::move(pt), std::move(pd));
    const qm_::HullWhiteCurveModel model(mean_reversion, sigma, disc, proj);
    std::vector<double> model_vols, errors_bp;
    double sum2 = 0.0, worst = 0.0;
    int n = 0;
    for (const auto &[e, t, v] : quotes)
    {
        const double mv = qm_::hull_white_atm_normal_vol(model, e, t, fixed_frequency, float_frequency);
        const double err = std::isfinite(mv) ? (mv - v) * 1e4 : std::numeric_limits<double>::quiet_NaN();
        model_vols.push_back(mv);
        errors_bp.push_back(err);
        if (std::isfinite(err))
        {
            sum2 += err * err;
            worst = std::max(worst, std::abs(err));
            ++n;
        }
    }
    py::dict out;
    out["rmse_bp"] = n > 0 ? std::sqrt(sum2 / n) : std::numeric_limits<double>::quiet_NaN();
    out["worst_bp"] = worst;
    out["n_quotes"] = n;
    out["model_vols"] = model_vols;
    out["errors_bp"] = errors_bp;
    return out;
}

// How Hull-White (a, sigma) calibrated to ATM swaption vols on one curve move
// with the vols and the curve's zero rates (implicit function theorem at the
// optimum, market/hull_white_calibration.hpp; issue #320): what turns the
// risks to a and sigma into vegas to the quoted vols, and a DV01 into one
// that follows the recalibration.
static py::dict hull_white_calibration_sensitivity_impl(
    std::vector<qm_::Time> times, std::vector<qm_::Real> dfs, qm_::Real mean_reversion, qm_::Real sigma,
    const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &quotes, int fixed_frequency,
    int float_frequency, bool mean_reversion_fixed)
{
    const qm_::DiscountCurve curve = rate_curve(std::move(times), std::move(dfs));
    const qm_::HullWhiteCurveModel model(mean_reversion, sigma, curve);
    std::vector<qm_::SwaptionVolQuote> q;
    for (const auto &[e, t, v] : quotes)
        q.push_back({e, t, v});
    const auto s = qm_::hull_white_calibration_sensitivity(model, q, fixed_frequency, float_frequency,
                                                           mean_reversion_fixed);
    const auto rows = [](const std::vector<std::array<qm_::Real, 2>> &x)
    {
        std::vector<std::pair<qm_::Real, qm_::Real>> out;
        for (const auto &r : x)
            out.emplace_back(r[0], r[1]);
        return out;
    };
    py::dict out;
    out["mean_reversion_free"] = s.mean_reversion_free;
    out["to_vols"] = rows(s.to_vols);
    out["to_zero_rates"] = rows(s.to_zero_rates);
    return out;
}

// A swap and its swaptions on explicit dates (the script's own, issue 313
// lot b2b): the single-curve Hull-White model the script simulates
// (HullWhiteCurveModel on one curve, which both discounts and projects), so
// that the closed form and the lattice are the oracles of the script.
static py::dict hull_white_swap_on_dates_impl(std::vector<qm_::Time> times, std::vector<qm_::Real> dfs,
                                              qm_::Real mean_reversion, qm_::Real sigma,
                                              const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &periods,
                                              qm_::Real strike, bool payer, qm_::Real notional,
                                              const std::vector<qm_::Time> &exercises)
{
    if (periods.empty())
        throw std::invalid_argument("hull_white_swap_on_dates: no period");
    const qm_::DiscountCurve curve = rate_curve(std::move(times), std::move(dfs));
    qm_::InterestRateSwap swap;
    swap.fixed_rate = strike;
    swap.notional = notional;
    swap.payer = payer;
    qm_::Real annuity = 0.0;
    for (const auto &[s, e, accrual] : periods)
    {
        swap.fixed_leg.push_back({s, e, e, accrual});
        swap.floating_leg.push_back({s, e, e, e - s});
        annuity += accrual * curve.discount(e);
    }
    const qm_::Time start = std::get<0>(periods.front()), end = std::get<1>(periods.back());
    // One curve: the floating leg is worth P(0, start) - P(0, end).
    const qm_::Real floating = curve.discount(start) - curve.discount(end);
    py::dict out;
    out["annuity"] = annuity;
    out["forward"] = floating / annuity;
    out["swap"] = (payer ? 1.0 : -1.0) * notional * (floating - strike * annuity);
    if (!exercises.empty())
    {
        const qm_::HullWhiteCurveModel model(mean_reversion, sigma, curve);
        // The European on the first exercise date, into the periods after it.
        out["european"] = qm_::hull_white_european_swaption(
            qm_::Swaption(swap.tail_from(exercises.front()), exercises.front()), model);
        if (exercises.size() > 1)
            out["bermudan"] = qm_::hull_white_bermudan_swaption(qm_::BermudanSwaption(swap, exercises), model);
    }
    return out;
}

void register_rates(py::module_ &m)
{
    m.def("hull_white_calibration_sensitivity", &hull_white_calibration_sensitivity_impl, py::arg("times"),
          py::arg("discount_factors"), py::arg("mean_reversion"), py::arg("sigma"), py::arg("quotes"),
          py::arg("fixed_frequency") = 1, py::arg("float_frequency") = 1, py::arg("mean_reversion_fixed") = false,
          "How Hull-White (a, sigma), calibrated by calibrate_hull_white to the ATM normal vols "
          "quotes [(expiry, tenor, vol)] on one curve (it discounts and projects), move at the "
          "optimum: 'to_vols' [(da, dsigma) / d vol] per quote, 'to_zero_rates' [(da, dsigma) / d "
          "zero rate] per curve pillar, 'mean_reversion_free' (False: a fixed or at a bound, da = 0); "
          "~1e-5 relative against a recalibration.");
    m.def("hull_white_swap_on_dates", &hull_white_swap_on_dates_impl, py::arg("times"),
          py::arg("discount_factors"), py::arg("mean_reversion"), py::arg("sigma"), py::arg("periods"),
          py::arg("strike"), py::arg("payer") = true, py::arg("notional") = 1.0,
          py::arg("exercises") = std::vector<qm_::Time>{},
          "A swap on explicit periods [(start, end, fixed accrual)] on one curve (it discounts and "
          "projects): its value 'swap' (payer: floating minus fixed), 'forward' and 'annuity'; with "
          "exercise times, the Hull-White (a, sigma) 'european' swaption on the first and, with "
          "several, the 'bermudan' by the lattice.");
    m.def("bootstrap_discount_curve", &bootstrap_discount_curve_impl,
          py::arg("deposits"), py::arg("semiannual_par"),
          "Bootstrap a discount curve from money-market deposits [(maturity, simple rate)] "
          "and semi-annual par yields [(maturity, par yield)] (rates as decimals, times in "
          "years; par maturities whole half-years). Returns {'times', 'discount_factors'} at "
          "every pillar. Raises RuntimeError (InvalidInput) on duplicate maturities or an "
          "unbracketable quote.");
    m.def("discount_factors", &discount_factors_impl, py::arg("times"),
          py::arg("discount_factors"), py::arg("query_times"),
          "Discount factors at query_times on the curve (times, discount_factors), with "
          "DiscountCurve's log-linear interpolation and the forward rate held flat outside "
          "the pillars (from (0, 1) to the first, the last segment's past the last): the "
          "rule bootstrap_discount_curve solves under and the engines' curves use.");
    m.def("bootstrap_credit_curve", &bootstrap_credit_curve_impl, py::arg("spreads"),
          py::arg("discount_times"), py::arg("discount_factors"), py::arg("recovery") = 0.4,
          py::arg("frequency") = 4,
          "Bootstrap a piecewise-constant hazard curve from par CDS spreads [(maturity, spread)] "
          "on the discount curve (discount_times, discount_factors) — empty lists mean a zero "
          "rate. Returns {'times', 'hazards'}. Raises RuntimeError (InvalidInput) when a spread "
          "curve falls too steeply to be reached by a non-negative hazard.");
    m.def("survival_probabilities", &survival_probabilities_impl, py::arg("times"),
          py::arg("hazards"), py::arg("query_times"),
          "Survival probabilities at query_times on the piecewise-constant hazard curve "
          "(times, hazards).");
    m.def("cds_legs", &cds_legs_impl, py::arg("maturity"), py::arg("spread"),
          py::arg("hazard_times"), py::arg("hazards"), py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("recovery") = 0.4, py::arg("frequency") = 4,
          "Both legs of a protection buyer's CDS per unit notional: risky_annuity (incl. "
          "accrued_on_default), protection, par_spread and npv.");
    m.def("bootstrap_standard_cds_curve", &bootstrap_standard_cds_curve_impl, py::arg("trade_date"),
          py::arg("quotes"), py::arg("discount_times"), py::arg("discount_factors"),
          py::arg("recovery") = 0.4, py::arg("currency") = "USD",
          "Bootstrap a piecewise-constant hazard curve from ISDA standard contracts traded on "
          "trade_date, quotes = [(maturity, coupon, points_upfront)]: ISO dates, the buyer's clean "
          "price per unit notional. Times are ACT/365F from trade_date. Returns {'times', "
          "'hazards'}. Raises RuntimeError (InvalidInput) when no non-negative hazard reaches a "
          "quote, or for a currency other than USD and EUR.");
    m.def("value_standard_cds", &value_standard_cds_impl, py::arg("trade_date"), py::arg("maturity"),
          py::arg("coupon"), py::arg("hazard_times"), py::arg("hazards"), py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("recovery") = 0.4, py::arg("currency") = "USD",
          "The ISDA standard contract on a hazard curve, for the buyer and per unit notional: "
          "points_upfront (clean), accrued, cash (what the buyer pays at settlement, points_upfront "
          "- accrued), par_spread and risky_annuity.");
    m.def("standard_cds_quoted_spread", &standard_cds_quoted_spread_impl, py::arg("trade_date"),
          py::arg("maturity"), py::arg("coupon"), py::arg("points_upfront"), py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("recovery") = 0.4, py::arg("currency") = "USD",
          "The ISDA converter, points upfront to quoted spread, on a flat hazard rate.");
    m.def("standard_cds_points_upfront", &standard_cds_points_upfront_impl, py::arg("trade_date"),
          py::arg("maturity"), py::arg("coupon"), py::arg("quoted_spread"), py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("recovery") = 0.4, py::arg("currency") = "USD",
          "The ISDA converter, quoted spread to points upfront, on a flat hazard rate.");
    m.def("merton_calibrate", &merton_calibrate_impl, py::arg("equity_value"),
          py::arg("equity_vol"), py::arg("debt_face"), py::arg("rate"),
          py::arg("horizon") = 1.0,
          "Merton (1974) structural model: the asset value and asset volatility that reproduce "
          "the observed equity value and equity volatility for a zero-coupon debt of face "
          "debt_face at `horizon`.");
    m.def("merton_term_structure", &merton_term_structure_impl, py::arg("asset_value"),
          py::arg("asset_vol"), py::arg("debt_face"), py::arg("rate"), py::arg("maturities"),
          "Risk-neutral Merton credit spread, default probability, distance to default and "
          "expected recovery at each maturity.");
    m.def("black_cox_calibrate", &black_cox_calibrate_impl, py::arg("equity_value"),
          py::arg("equity_vol"), py::arg("debt_face"), py::arg("rate"),
          py::arg("covenant_ratio"), py::arg("horizon") = 1.0,
          "Black-Cox (1976) first-passage model with the covenant covenant_ratio x debt_face x "
          "e^{-rate (T - t)}: the asset value and asset volatility that reproduce the observed "
          "equity value and equity volatility for a zero-coupon debt of face debt_face at "
          "`horizon`.");
    m.def("black_cox_term_structure", &black_cox_term_structure_impl, py::arg("asset_value"),
          py::arg("asset_vol"), py::arg("debt_face"), py::arg("rate"), py::arg("covenant_ratio"),
          py::arg("maturities"),
          "Risk-neutral Black-Cox credit spread, default probability (by the covenant or at "
          "maturity) and covenant survival at each maturity, the covenant at covenant_ratio of "
          "the debt's riskless value.");
    m.def("bootstrap_ois_curve", &bootstrap_ois_curve_impl, py::arg("deposits"), py::arg("ois"),
          "Bootstrap the OIS discount curve from deposits [(maturity, simple rate)] and par OIS "
          "swaps [(maturity, rate)] (annual coupons). Returns {'times', 'discount_factors'}.");
    m.def("bootstrap_projection_curve", &bootstrap_projection_curve_impl, py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("fras"), py::arg("swaps"), py::arg("fixed_frequency") = 1,
          py::arg("float_frequency") = 4,
          "Bootstrap a floating index's projection curve from FRAs [(start, end, rate)] and par swaps "
          "[(tenor, rate)] discounted on the given OIS curve (multi-curve). Returns {'times', "
          "'discount_factors'} of the pseudo-discount curve.");
    m.def("rate_curve_discount_factors", &rate_curve_discount_factors_impl, py::arg("times"),
          py::arg("discount_factors"), py::arg("query_times"),
          "Discount factors on a rates curve: log-linear between pillars, flat forward outside.");
    m.def("price_swap", &price_swap_impl, py::arg("discount_times"), py::arg("discount_factors"),
          py::arg("projection_times"), py::arg("projection_factors"), py::arg("start"), py::arg("tenor"),
          py::arg("fixed_rate"), py::arg("fixed_frequency") = 1, py::arg("float_frequency") = 4,
          py::arg("notional") = 1.0, py::arg("payer") = true, py::arg("spread") = 0.0,
          "Multi-curve value of a vanilla swap: npv, legs, annuity, par rate, PV01 and the periods.");
    m.def("price_swaption", &price_swaption_impl, py::arg("discount_times"), py::arg("discount_factors"),
          py::arg("projection_times"), py::arg("projection_factors"), py::arg("expiry"), py::arg("tenor"),
          py::arg("strike") = py::none(), py::arg("payer") = true, py::arg("fixed_frequency") = 1,
          py::arg("float_frequency") = 4, py::arg("notional") = 1.0, py::arg("normal_vol") = py::none(),
          py::arg("lognormal_vol") = py::none(), py::arg("shift") = 0.0, py::arg("sabr") = py::none(),
          py::arg("hull_white") = py::none(), py::arg("bermudan_exercises") = std::vector<qm_::Time>{},
          py::arg("sabr_pde") = false,
          "A European swaption on the multi-curve forward (strike None = ATM): Bachelier, (shifted) "
          "Black, shifted SABR (alpha, beta, rho, nu) and Hull-White (a, sigma) prices, whichever are "
          "given; with Hull-White and bermudan_exercises, also the Bermudan on the same swap. With SABR "
          "and sabr_pde, also SABR by its 2D PDE (no Hagan expansion): sabr_pde, sabr_pde_lognormal_vol "
          "and sabr_pde_grid (x, y, time steps).");
    m.def("hull_white_vol_errors", &hull_white_vol_errors_impl, py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("projection_times"), py::arg("projection_factors"),
          py::arg("quotes"), py::arg("mean_reversion"), py::arg("sigma"), py::arg("fixed_frequency") = 1,
          py::arg("float_frequency") = 4,
          "ATM normal vols of given Hull-White (a, sigma) on swaption quotes [(expiry, tenor, vol)] and "
          "their errors in bp: rmse_bp, worst_bp, n_quotes, model_vols, errors_bp.");
    m.def("calibrate_hull_white", &calibrate_hull_white_impl, py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("projection_times"), py::arg("projection_factors"),
          py::arg("quotes"), py::arg("fixed_frequency") = 1, py::arg("float_frequency") = 4,
          py::arg("fixed_mean_reversion") = py::none(), py::arg("cancel") = py::none(),
          "Calibrate Hull-White (a, sigma) to ATM swaption normal vols [(expiry, tenor, vol)]; the "
          "report reads in bp of normal vol. cancel: as calibrate_heston's.");
}
