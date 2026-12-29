// Python bindings, xva (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/hull_white_calibration.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/engines/xva/xva_market_risks.hpp"
#include "quantModeling/market/historical_rate_dynamics.hpp"
#include "quantModeling/engines/xva/script_future_value.hpp"
#include "quantModeling/engines/xva/spot_script_future_value.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_basis_swap.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/risk/cva_hedges.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <pybind11/functional.h>
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <tuple>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;

// ── xVA: exposure, collateral, CVA / DVA of a netting set (blueprint/wp/23-xva.md) ──
//
// One call runs the whole chain on common paths: Hull-White exposure cube,
// collateral, exposure statistics, adjustments and each trade's share; and,
// when historical dynamics are given, a second cube for the risk measures.

namespace
{
    template <class T>
    T item_or(const py::dict &d, const char *key, T fallback)
    {
        return d.contains(key) && !d[key].is_none() ? d[key].cast<T>() : fallback;
    }

    qm_::CreditCurve credit_curve(const std::pair<std::vector<qm_::Time>, std::vector<qm_::Real>> &pillars)
    {
        return qm_::CreditCurve(pillars.first, pillars.second);
    }

    /// The terms of a CSA from its dict; an absent key keeps Csa's default.
    qm_::Csa csa_terms(const py::dict &c)
    {
        qm_::Csa terms;
        terms.threshold_counterparty = item_or<qm_::Real>(c, "threshold_counterparty", terms.threshold_counterparty);
        terms.threshold_bank = item_or<qm_::Real>(c, "threshold_bank", terms.threshold_bank);
        terms.minimum_transfer_amount =
            item_or<qm_::Real>(c, "minimum_transfer_amount", terms.minimum_transfer_amount);
        terms.rounding = item_or<qm_::Real>(c, "rounding", terms.rounding);
        terms.independent_amount = item_or<qm_::Real>(c, "independent_amount", terms.independent_amount);
        terms.margin_period_of_risk = item_or<qm_::Time>(c, "margin_period_of_risk", terms.margin_period_of_risk);
        return terms;
    }

    /// The treatment of the trade flows during the margin period of risk, from
    /// the CSA dict's "cashflows" (paid, withheld, only_bank_pays).
    qm_::MarginPeriodCashflows margin_period_cashflows(const py::dict &c)
    {
        const auto flows = item_or<std::string>(c, "cashflows", "paid");
        if (flows == "withheld")
            return qm_::MarginPeriodCashflows::Withheld;
        if (flows == "only_bank_pays")
            return qm_::MarginPeriodCashflows::OnlyBankPays;
        if (flows != "paid")
            throw qm_::InvalidInput("xva: unknown cash-flow treatment '" + flows + "'");
        return qm_::MarginPeriodCashflows::Paid;
    }

    py::dict exposure_dict(const qm_::ExposureStatistics &s)
    {
        py::dict out;
        out["times"] = s.times;
        out["ee"] = s.ee;
        out["ene"] = s.ene;
        out["efv"] = s.efv;
        out["pfe"] = s.pfe;
        out["pfe_confidence"] = s.pfe_confidence;
        out["quantile_levels"] = s.quantile_levels;
        out["value_quantiles"] = s.value_quantiles;
        out["discounted_ee"] = s.discounted_ee;
        out["discounted_ene"] = s.discounted_ene;
        out["discounted_ee_error"] = s.discounted_ee_error;
        out["discounted_ene_error"] = s.discounted_ene_error;
        out["epe"] = s.epe;
        out["eepe"] = s.eepe;
        out["epe_error"] = s.epe_error;
        out["eepe_error"] = s.eepe_error;
        out["pfe_error"] = s.pfe_error;
        out["value_today"] = s.value_today;
        return out;
    }

    py::dict estimate_dict(const qm_::Estimate &e)
    {
        py::dict out;
        out["value"] = e.value;
        out["error"] = e.error;
        return out;
    }

    py::dict capital_dict(const qm_::CapitalProfile &k)
    {
        py::dict capital;
        capital["times"] = k.times;
        capital["ead_today"] = k.ead_today;
        capital["default_capital_today"] = k.default_capital_today;
        capital["cva_capital_today"] = k.cva_capital_today;
        capital["expected_ead"] = k.expected_ead;
        capital["expected_ead_error"] = k.expected_ead_error;
        capital["discounted_capital"] = k.discounted_capital;
        capital["discounted_default_capital"] = k.discounted_default_capital;
        capital["discounted_cva_capital"] = k.discounted_cva_capital;
        // Which calibration each figure is from; empty without a stressed one.
        capital["stressed_today"] = k.stressed_today;
        capital["stressed"] = k.stressed;
        return capital;
    }

    py::dict report_dict(const qm_::XvaReport &r)
    {
        py::dict out;
        out["exposure"] = exposure_dict(r.exposure);
        // Given the counterparty's default, when it makes a spot jump.
        out["exposure_at_default"] = r.exposure_at_default ? py::object(exposure_dict(*r.exposure_at_default))
                                                           : py::object(py::none());
        out["cva"] = estimate_dict(r.cva);
        out["dva"] = estimate_dict(r.dva);
        // Equal to cva / dva unless a wrong-way hazard or a jump at default
        // was asked for.
        out["cva_independent"] = estimate_dict(r.cva_independent);
        out["dva_independent"] = estimate_dict(r.dva_independent);
        // Every adjustment under the scenario of wrong-way risk, when asked
        // for (#154 C5).
        out["wrong_way"] = py::none();
        if (r.wrong_way)
        {
            py::dict everywhere;
            const qm_::WrongWayAdjustments &w = *r.wrong_way;
            for (const auto &[name, value] :
                 {std::pair{"cva", w.cva}, std::pair{"dva", w.dva}, std::pair{"cva_unilateral", w.cva_unilateral},
                  std::pair{"fca", w.fca}, std::pair{"fba", w.fba}, std::pair{"fva", w.fva},
                  std::pair{"colva", w.colva}, std::pair{"mva", w.mva}, std::pair{"kva", w.kva}})
                everywhere[name] = estimate_dict(value);
            out["wrong_way"] = everywhere;
        }
        // The funding on the collateral of the day, and the recursive FVA.
        out["funding"] = py::none();
        if (r.funding)
        {
            py::dict funding;
            funding["fca"] = estimate_dict(r.funding->fca);
            funding["fba"] = estimate_dict(r.funding->fba);
            funding["fva"] = estimate_dict(r.funding->fva);
            funding["fva_recursive"] = estimate_dict(r.funding->fva_recursive);
            out["funding"] = funding;
        }
        out["cva_unilateral"] = r.cva_unilateral;
        out["cva_unilateral_error"] = r.cva_unilateral_error;
        out["fca"] = r.fca;
        out["fba"] = r.fba;
        out["cva_rule_of_thumb"] = r.cva_rule_of_thumb;
        out["colva"] = r.colva;
        out["mva"] = r.mva;
        out["kva"] = r.kva;
        // Monte-Carlo standard errors (risk/xva_report.hpp).
        out["fca_error"] = r.fca_error;
        out["fba_error"] = r.fba_error;
        out["fva_error"] = r.fva_error;
        out["colva_error"] = r.colva_error;
        out["mva_error"] = r.mva_error;
        out["kva_error"] = r.kva_error;
        if (r.expected_initial_margin.empty())
            out["initial_margin"] = py::none();
        else
        {
            py::dict margin;
            margin["today"] = r.initial_margin_today;
            margin["expected"] = r.expected_initial_margin;
            margin["expected_error"] = r.expected_initial_margin_error;
            // The margin received above, the margin posted here (#824).
            margin["posted_today"] = r.initial_margin_posted_today;
            margin["expected_posted"] = r.expected_initial_margin_posted;
            margin["expected_posted_error"] = r.expected_initial_margin_posted_error;
            out["initial_margin"] = margin;
        }
        if (!r.capital)
            out["capital"] = py::none();
        else
        {
            out["capital"] = capital_dict(*r.capital);
        }
        // What the capital was chosen among (#154 K1, K2), or None.
        out["capital_comparison"] = py::none();
        if (r.capital_comparison)
        {
            const qm_::CapitalComparison &c = *r.capital_comparison;
            const auto estimate = [](const std::optional<qm_::Estimate> &e)
            { return e ? py::object(estimate_dict(*e)) : py::object(py::none()); };
            const auto profile = [](const std::optional<qm_::CapitalProfile> &k)
            { return k ? py::object(capital_dict(*k)) : py::object(py::none()); };
            py::dict comparison;
            comparison["current"] = profile(c.current);
            comparison["stressed"] = profile(c.stressed);
            comparison["kva_current"] = estimate(c.kva_current);
            comparison["kva_stressed"] = estimate(c.kva_stressed);
            comparison["kva_expected_profile"] = estimate(c.kva_expected_profile);
            comparison["kva_dispersion"] = estimate(c.kva_dispersion);
            out["capital_comparison"] = comparison;
        }
        // The leverage ratio, when it was asked for (#154 B6), or None.
        out["leverage"] = py::none();
        if (r.leverage)
        {
            py::dict leverage;
            leverage["exposure_today"] = r.leverage->exposure_today;
            leverage["tier1_today"] = r.leverage->tier1_today;
            leverage["times"] = r.leverage->times;
            leverage["expected_exposure"] = r.leverage->expected_exposure;
            leverage["expected_exposure_error"] = r.leverage->expected_exposure_error;
            leverage["cost"] = estimate_dict(r.leverage->cost);
            leverage["tier1_share"] = qm_::leverage::tier1_share_of_total_capital;
            out["leverage"] = leverage;
        }
        py::list contributions;
        for (const qm_::TradeContribution &c : r.contributions)
        {
            py::dict row;
            row["trade"] = c.trade;
            row["standalone_cva"] = c.standalone_cva;
            row["incremental_cva"] = c.incremental_cva;
            // NaN under a CSA: no exact allocation exists.
            row["marginal_cva"] = std::isnan(c.marginal_cva) ? py::object(py::none()) : py::cast(c.marginal_cva);
            // Monte-Carlo standard errors, from the CVA of each path.
            row["standalone_cva_error"] = c.standalone_cva_error;
            row["incremental_cva_error"] = c.incremental_cva_error;
            row["marginal_cva_error"] =
                std::isnan(c.marginal_cva_error) ? py::object(py::none()) : py::cast(c.marginal_cva_error);
            contributions.append(row);
        }
        out["contributions"] = contributions;
        return out;
    }
} // namespace

namespace
{
    qm_::ba_cva::Sector ba_cva_sector(const std::string &name)
    {
        using S = qm_::ba_cva::Sector;
        static const std::map<std::string, S> sectors = {
            {"sovereign", S::Sovereign},
            {"local_government", S::LocalGovernment},
            {"financial", S::Financial},
            {"basic_materials_energy_industrials", S::BasicMaterialsEnergyIndustrials},
            {"consumer_transport_administrative", S::ConsumerTransportAdministrative},
            {"technology_telecommunications", S::TechnologyTelecommunications},
            {"health_care_utilities_professional", S::HealthCareUtilitiesProfessional},
            {"other", S::Other},
        };
        const auto it = sectors.find(name);
        if (it == sectors.end())
            throw qm_::InvalidInput("xva: unknown BA-CVA sector '" + name + "'");
        return it->second;
    }

    /// One trade of the netting set as SA-CCR describes it (CRE52.32, Table 1):
    /// a swap by its start and end; a swaption by its underlying swap, with
    /// the option's terms; a Bermudan with S its first exercise date and T
    /// its last (CRE52.42).
    qm_::sa_ccr::Trade sa_ccr_trade(const std::string &kind, const qm_::InterestRateSwap &swap,
                                    qm_::Time expiry, qm_::Time last_exercise, qm_::Real quantity,
                                    const qm_::DiscountCurve &curve)
    {
        qm_::sa_ccr::Trade t;
        t.subclass = qm_::sa_ccr::SubClass::InterestRate;
        t.hedging_set = "USD";
        t.notional = swap.notional * std::abs(quantity);
        t.maturity = swap.maturity();
        t.start = swap.start();
        t.end = swap.maturity();
        // A payer swap gains when rates rise; a negative quantity is the
        // other side.
        const bool long_rates = swap.payer == (quantity > 0.0);
        if (kind == "swap")
        {
            t.long_primary_risk_factor = long_rates;
            return t;
        }
        qm_::sa_ccr::OptionTerms option;
        // A payer swaption is a call on the swap rate, a receiver a put.
        option.type = swap.payer ? qm_::sa_ccr::OptionType::Call : qm_::sa_ccr::OptionType::Put;
        option.side = quantity > 0.0 ? qm_::sa_ccr::OptionSide::Bought : qm_::sa_ccr::OptionSide::Sold;
        option.underlying_price = qm_::value_swap(swap, qm_::MultiCurve{curve, curve}).par_rate;
        option.strike = swap.fixed_rate;
        option.exercise = kind == "bermudan" ? last_exercise : expiry;
        t.option = option;
        return t;
    }
} // namespace

namespace
{
    /// The supervisory description of an amount already fixed: the coupon in
    /// progress of a swap of `notional` that ends at `swap_end`. The swap is
    /// one interest rate trade from today to its end (CRE52.34), and the
    /// engine holds it as two: this coupon, and the swap that starts on the
    /// coupon's date. The two descriptions must add up to the swap's — its
    /// supervisory duration, in its own maturity bucket. The part after the
    /// coupon has the duration of (time, end); this one is given the end of
    /// the swap too, and the start S that leaves it the duration of
    /// (0, time): e^{-0.05 S} = e^{-0.05 end} + 1 - e^{-0.05 time}.
    qm_::sa_ccr::Trade cash_flow_regulatory(const py::dict &t, qm_::Time time, qm_::Real quantity,
                                            const std::string &hedging_set, qm_::Real to_domestic)
    {
        qm_::sa_ccr::Trade r;
        r.subclass = qm_::sa_ccr::SubClass::InterestRate;
        r.hedging_set = hedging_set;
        r.notional = item_or<qm_::Real>(t, "notional", std::abs(t["amount"].cast<qm_::Real>())) *
                     std::abs(quantity) * to_domestic;
        const qm_::Time end = std::max(item_or<qm_::Time>(t, "swap_end", time), time);
        r.end = end;
        r.maturity = end;
        r.start = -std::log(std::exp(-0.05 * end) + 1.0 - std::exp(-0.05 * time)) / 0.05;
        r.long_primary_risk_factor = item_or<bool>(t, "payer", true) == (quantity > 0.0);
        return r;
    }

    /// Adds the trades of a request to the engine (parsed while the GIL is
    /// held; the engine copies them), with the SA-CCR description of each.
    /// `scripts_have_capital`: a script has no such description, and is only
    /// accepted when no capital is asked for or the method needs none.
    /// `engine_index`, when given, receives the engine's index of each
    /// regulatory trade (#154 B5: where its option's underlying is).
    /// `differentiated`: for xva_risks(), which goes through the regression of
    /// a Bermudan, not through its nodes.
    void add_xva_trades(qm_::HullWhiteExposureEngine &engine, const py::list &trades,
                        const qm_::HullWhiteCurveModel &model, const qm_::DiscountCurve &curve,
                        bool scripts_have_capital, std::vector<qm_::sa_ccr::Trade> &regulatory_trades,
                        std::vector<std::size_t> *engine_index = nullptr, bool differentiated = false)
    {
        const auto keep_index = [&](std::size_t k)
        {
            if (engine_index != nullptr)
                engine_index->push_back(k);
        };
        for (const py::handle &h : trades)
        {
            const py::dict t = h.cast<py::dict>();
            const auto kind = t["kind"].cast<std::string>();
            const qm_::Real quantity = item_or<qm_::Real>(t, "quantity", 1.0);
            const qm_::Time expiry = item_or<qm_::Time>(t, "expiry", 0.0);
            if (kind == "cashflow")
            {
                // An amount already fixed: the coupon in progress of a swap
                // that has started.
                const qm_::Time time = t["time"].cast<qm_::Time>();
                keep_index(engine.add(
                    qm_::make_cash_flow_future_value(time, t["amount"].cast<qm_::Real>(), model), quantity));
                regulatory_trades.push_back(cash_flow_regulatory(t, time, quantity, "USD", 1.0));
                continue;
            }
            if (kind == "script")
            {
                // A trade written in the payoff language, on rates only: its
                // exposure by regression of what it pays (lot X4b). SA-CCR has
                // no description of an arbitrary script.
                if (!scripts_have_capital)
                    throw qm_::InvalidInput(
                        "xva: the standardised approach has no SA-CCR description of a scripted trade; "
                        "ask for the capital by the internal models method (capital method "
                        "'internal_model'), which reads the exposure off the simulation");
                const qm_::ValuationContext ctx{
                    qm_::Date::from_iso(t["valuation_date"].cast<std::string>())};
                const auto script = t["script"].cast<std::string>();
                // Built without the GIL (issue #967): a script long to
                // analyse holds its own thread, not every request of the API.
                auto value = [&]
                {
                    const py::gil_scoped_release release;
                    return qm_::make_script_future_value(script, ctx, model);
                }();
                engine.add(std::move(value), quantity);
                continue;
            }
            const bool is_swap = kind == "swap";
            if (!is_swap && kind != "swaption" && kind != "bermudan")
                throw qm_::InvalidInput("xva: unknown trade kind '" + kind +
                                        "' (swap, swaption, bermudan, script)");
            const qm_::Time tenor = t["tenor"].cast<qm_::Time>();
            const qm_::InterestRateSwap swap = qm_::make_swap(
                is_swap ? item_or<qm_::Time>(t, "start", 0.0) : expiry, tenor, t["fixed_rate"].cast<qm_::Real>(),
                item_or<int>(t, "fixed_frequency", 1), item_or<int>(t, "float_frequency", 1),
                item_or<qm_::Real>(t, "notional", 1.0), item_or<bool>(t, "payer", true));
            qm_::Time last_exercise = expiry;
            if (is_swap)
                keep_index(engine.add(swap, quantity));
            else if (kind == "swaption")
                keep_index(engine.add(qm_::Swaption(swap, expiry), quantity));
            else
            {
                // Exercisable on `expiry` and on each anniversary while a full
                // year of the swap is left.
                std::vector<qm_::Time> exercise;
                for (qm_::Time e = expiry; e < expiry + tenor - 1e-9; e += 1.0)
                    exercise.push_back(e);
                last_exercise = exercise.back();
                // Physically settled unless `cash_settled`: then the swap's
                // value is paid on the exercise date (lot A4).
                const qm_::BermudanSwaption bermudan(swap, exercise, item_or<bool>(t, "cash_settled", false));
                keep_index(engine.add(differentiated
                                          ? qm_::make_future_value(bermudan, model, qm_::AmcSettings{})
                                          : qm_::make_future_value(bermudan, model),
                                      quantity));
            }
            regulatory_trades.push_back(sa_ccr_trade(kind, swap, expiry, last_exercise, quantity, curve));
        }
    }

    /// One of the assets a netting set holds options on.
    struct NettingSetAsset
    {
        std::string name;
        bool index;
        qm_::Real spot;
        /// Its bucket of Table 11 (MAR50.70), for SA-CVA. Left out, the other
        /// sector: that of an issuer the bank cannot assign (MAR50.70(4)).
        int sa_cva_bucket = 11;
        /// The smile of its options, one per expiry that has one.
        std::vector<std::pair<qm_::Time, std::vector<qm_::SmileQuote>>> smiles = {};
    };

    /// The smiles of an asset, `smiles` [(expiry, [(strike, volatility,
    /// skew)])], as xva_share_smile gives their quotes.
    std::vector<std::pair<qm_::Time, std::vector<qm_::SmileQuote>>> asset_smiles(const py::dict &asset)
    {
        using Rows = std::vector<std::tuple<qm_::Real, qm_::Real, qm_::Real>>;
        std::vector<std::pair<qm_::Time, std::vector<qm_::SmileQuote>>> out;
        for (const auto &[expiry, rows] : item_or<std::vector<std::pair<qm_::Time, Rows>>>(asset, "smiles", {}))
        {
            std::vector<qm_::SmileQuote> quotes;
            for (const auto &[strike, volatility, skew] : rows)
                quotes.push_back({strike, volatility, skew});
            out.emplace_back(expiry, std::move(quotes));
        }
        return out;
    }

    /// A spot's volatility in the model: a number, or the list of its periods
    /// [(end, volatility)], the last one holding beyond its end.
    qm_::SpotVolatility spot_volatility(const py::handle &given)
    {
        if (!py::isinstance<py::sequence>(given))
            return given.cast<qm_::Real>();
        std::vector<qm_::Time> ends;
        std::vector<qm_::Real> values;
        for (const auto &[end, value] : given.cast<std::vector<std::pair<qm_::Time, qm_::Real>>>())
        {
            ends.push_back(end);
            values.push_back(value);
        }
        return {std::move(ends), std::move(values)};
    }

    std::vector<qm_::SpotVolatilityQuote>
    volatility_quotes(const std::vector<std::pair<qm_::Time, qm_::Real>> &pairs)
    {
        std::vector<qm_::SpotVolatilityQuote> quotes;
        for (const auto &[expiry, volatility] : pairs)
            quotes.push_back({expiry, volatility});
        return quotes;
    }

    /// The options a spot's volatility is calibrated on: `market_volatility`
    /// at `volatility_expiry`, or `market_volatilities` [(expiry, volatility)].
    std::vector<qm_::SpotVolatilityQuote> volatility_quotes(const py::dict &d)
    {
        const bool several = d.contains("market_volatilities");
        if (several && (d.contains("market_volatility") || d.contains("volatility_expiry")))
            throw qm_::InvalidInput("xva: give market_volatility at volatility_expiry, or market_volatilities, "
                                    "not both");
        if (several)
            return volatility_quotes(
                d["market_volatilities"].cast<std::vector<std::pair<qm_::Time, qm_::Real>>>());
        return {{d["volatility_expiry"].cast<qm_::Time>(), d["market_volatility"].cast<qm_::Real>()}};
    }

    /// `foreign["assets"]` and `foreign["correlations"]` as the model of the
    /// assets under `domestic`. An asset gives its volatility in the model,
    /// `volatility`, or, for a run at fixed market volatilities, the options
    /// it is calibrated on (volatility_quotes).
    ///
    /// With `currencies`, the model of the second currency, the assets stand
    /// next to it: each gives its correlations with the foreign rate and with
    /// the exchange rate, and the matrix between them is
    /// `foreign["asset_correlations"]`, `correlations` being the currency's.
    qm_::MultiAssetHullWhiteModel multi_asset_model(const py::dict &foreign,
                                                    const qm_::HullWhiteCurveModel &domestic,
                                                    std::vector<NettingSetAsset> &names,
                                                    const qm_::CrossCurrencyHullWhiteModel *currencies = nullptr)
    {
        std::vector<qm_::Real> with_foreign_rate, with_fx;
        std::vector<qm_::MultiAssetHullWhiteModel::Asset> assets;
        for (const py::handle &h : foreign["assets"].cast<py::list>())
        {
            const py::dict a = h.cast<py::dict>();
            const auto yield = a["dividend_yield"].cast<qm_::Real>();
            const auto rate_correlation = item_or<qm_::Real>(a, "rate_correlation", 0.0);
            const auto volatility = [&]() -> qm_::SpotVolatility
            {
                if (!a.contains("market_volatility") && !a.contains("market_volatilities"))
                    return spot_volatility(a["volatility"]);
                const qm_::HullWhiteCurveModel still(domestic.mean_reversion(),
                                                     qm_::kDeterministicRateVolatility, qm_::DiscountCurve(yield));
                return qm_::calibrated_spot_volatility(domestic, still, {0.0, rate_correlation, 0.0},
                                                       volatility_quotes(a));
            };
            const qm_::MultiAssetHullWhiteModel::Asset asset{a["spot"].cast<qm_::Real>(), yield, volatility(),
                                                             rate_correlation};
            const auto name = a["name"].cast<std::string>();
            for (const NettingSetAsset &other : names)
                if (other.name == name)
                    throw qm_::InvalidInput("xva: the asset '" + name + "' is given twice");
            const int bucket = item_or<int>(a, "sa_cva_bucket", 11);
            if (bucket < 1 || bucket > qm_::sa_cva::equity_bucket_count)
                throw qm_::InvalidInput("xva: sa_cva_bucket is between 1 and 13");
            names.push_back({name, item_or<bool>(a, "index", false), asset.spot, bucket, asset_smiles(a)});
            assets.push_back(asset);
            if (currencies != nullptr)
            {
                if (!a.contains("foreign_rate_correlation") || !a.contains("fx_correlation"))
                    throw qm_::InvalidInput("xva: next to a second currency the asset '" + name +
                                            "' needs foreign_rate_correlation and fx_correlation");
                with_foreign_rate.push_back(a["foreign_rate_correlation"].cast<qm_::Real>());
                with_fx.push_back(a["fx_correlation"].cast<qm_::Real>());
            }
        }
        // One row per asset; may be left out with a single one.
        const char *matrix = currencies != nullptr ? "asset_correlations" : "correlations";
        std::vector<qm_::Real> correlations;
        if (foreign.contains(matrix))
        {
            for (const auto &row : foreign[matrix].cast<std::vector<std::vector<qm_::Real>>>())
            {
                if (row.size() != assets.size())
                    throw qm_::InvalidInput(std::string("xva: foreign.") + matrix +
                                            " has one row and one column per asset");
                correlations.insert(correlations.end(), row.begin(), row.end());
            }
        }
        else if (assets.size() == 1)
            correlations = {1.0};
        if (currencies != nullptr)
        {
            const std::size_t K = assets.size();
            if (correlations.size() != K * K)
                throw qm_::InvalidInput("xva: foreign.asset_correlations has one row and one column per asset");
            // The exchange rate first, then the assets.
            std::vector<qm_::Real> all((K + 1) * (K + 1), 1.0);
            for (std::size_t j = 0; j < K; ++j)
            {
                all[j + 1] = all[(j + 1) * (K + 1)] = with_fx[j];
                for (std::size_t k = 0; k < K; ++k)
                    all[(j + 1) * (K + 1) + k + 1] = correlations[j * K + k];
            }
            return qm_::MultiAssetHullWhiteModel(*currencies, assets, std::move(with_foreign_rate), std::move(all));
        }
        return qm_::MultiAssetHullWhiteModel(domestic, assets, std::move(correlations));
    }

    /// Whether `foreign` describes a second currency: with `assets` alone it
    /// does not.
    bool has_second_currency(const py::dict &foreign)
    {
        return !foreign.contains("assets") || foreign.contains("discount_times");
    }

    /// How an 'asset_option' can be exercised: 'european' (the default) at
    /// `expiry`, 'american' on every date of the exposure grid up to it,
    /// 'bermudan' on `exercise_times`, the last of which is `expiry`.
    std::shared_ptr<const qm_::IExercise> option_exercise(const py::dict &t, qm_::Time expiry)
    {
        const auto style = item_or<std::string>(t, "exercise", "european");
        const bool has_dates = t.contains("exercise_times") && !t["exercise_times"].is_none();
        if (has_dates != (style == "bermudan"))
            throw qm_::InvalidInput("xva: exercise_times go with the exercise 'bermudan', and only with it");
        if (style == "european")
            return std::make_shared<qm_::EuropeanExercise>(expiry);
        if (style == "american")
            return std::make_shared<qm_::AmericanExercise>(expiry);
        if (style != "bermudan")
            throw qm_::InvalidInput("xva: unknown exercise '" + style + "' (european, american, bermudan)");
        auto dates = t["exercise_times"].cast<std::vector<qm_::Time>>();
        if (dates.empty() || *std::max_element(dates.begin(), dates.end()) != expiry)
            throw qm_::InvalidInput("xva: the last of exercise_times must be the option's expiry");
        return std::make_shared<qm_::BermudanExercise>(std::move(dates));
    }

    /// The asset a trade names, among those of the netting set.
    std::size_t asset_of(const py::dict &t, const std::string &kind, const std::vector<NettingSetAsset> &assets)
    {
        if (assets.empty())
            throw qm_::InvalidInput("xva: an " + kind + " needs the asset of the netting set (foreign.assets)");
        const auto name = t["asset"].cast<std::string>();
        const auto on = std::find_if(assets.begin(), assets.end(),
                                     [&](const NettingSetAsset &a)
                                     { return a.name == name; });
        if (on == assets.end())
            throw qm_::InvalidInput("xva: an option on '" + name + "', which is not one of foreign.assets");
        return static_cast<std::size_t>(on - assets.begin());
    }

    /// An option on an asset as SA-CCR describes it: an equity trade, by the
    /// price of the units it is on (CRE52.36), with its latest exercise date
    /// for T (CRE52.42) and `underlying` for P.
    qm_::sa_ccr::Trade equity_option_regulatory(const NettingSetAsset &on, bool call, qm_::Real strike,
                                                qm_::Time expiry, qm_::Real units, qm_::Real quantity,
                                                qm_::Real underlying)
    {
        qm_::sa_ccr::Trade r;
        r.subclass = on.index ? qm_::sa_ccr::SubClass::EquityIndex : qm_::sa_ccr::SubClass::EquitySingleName;
        r.reference = on.name;
        r.notional = units * std::abs(quantity) * on.spot;
        r.maturity = expiry;
        qm_::sa_ccr::OptionTerms option;
        option.type = call ? qm_::sa_ccr::OptionType::Call : qm_::sa_ccr::OptionType::Put;
        option.side = quantity > 0.0 ? qm_::sa_ccr::OptionSide::Bought : qm_::sa_ccr::OptionSide::Sold;
        option.underlying_price = underlying;
        option.strike = strike;
        option.exercise = expiry;
        r.option = option;
        return r;
    }

    /// The smile of the options of one expiry on a share, read as the engine
    /// needs it (sample_smile), and what the engine makes of it: raises when it
    /// refuses it, under the very model the netting set simulates.
    py::dict xva_share_smile_impl(const std::function<qm_::Real(qm_::Real)> &volatility,
                                  const std::vector<qm_::Time> &discount_times,
                                  const std::vector<qm_::Real> &discount_factors,
                                  const std::pair<qm_::Real, qm_::Real> &hull_white, const py::dict &asset,
                                  qm_::Time expiry)
    {
        const auto model = qm_::make_asset_model(
            qm_::HullWhiteCurveModel(hull_white.first, hull_white.second, rate_curve(discount_times, discount_factors)),
            asset["spot"].cast<qm_::Real>(), asset["dividend_yield"].cast<qm_::Real>(),
            spot_volatility(asset["volatility"]), item_or<qm_::Real>(asset, "rate_correlation", 0.0));
        const qm_::Real forward = model.forward_fx(expiry);
        const std::vector<qm_::SmileQuote> quotes = qm_::sample_smile(volatility, forward, expiry);
        const qm_::SmileMap::Range range = qm_::make_smile_map(quotes, expiry, model)->range();
        py::list rows;
        for (const qm_::SmileQuote &q : quotes)
            rows.append(py::make_tuple(q.strike, q.volatility, q.skew));
        py::dict out;
        out["quotes"] = rows;
        out["forward"] = forward;
        out["low"] = range.low * forward;
        out["high"] = range.high * forward;
        out["cut_low"] = range.cut_low;
        out["cut_high"] = range.cut_high;
        return out;
    }

    std::map<qm_::Date, std::vector<double>> fixings_of(const std::map<std::string, std::vector<double>> &by_iso)
    {
        std::map<qm_::Date, std::vector<double>> out;
        for (const auto &[iso, spots] : by_iso)
            out.emplace(qm_::Date::from_iso(iso), spots);
        return out;
    }

    /// Whether an 'asset_script' can join a netting set: the trade is built,
    /// on a share of no consequence, and not valued.
    py::dict xva_spot_script_impl(const std::string &script, const std::string &valuation_date,
                                  const std::map<std::string, std::vector<double>> &fixings)
    {
        const auto model = qm_::make_asset_model(qm_::HullWhiteCurveModel(0.05, 0.01, qm_::DiscountCurve(0.03)),
                                                 100.0, 0.0, 0.2, 0.0);
        const qm_::ValuationContext ctx{qm_::Date::from_iso(valuation_date)};
        const std::map<qm_::Date, std::vector<double>> past = fixings_of(fixings);
        std::size_t variables = 0;
        auto trade = [&]
        {
            const py::gil_scoped_release release; // issue #967
            variables = qm_::ScriptedProduct<qm_::Real>(script, ctx, {}, past).variable_names().size();
            return qm_::make_spot_script_future_value(script, ctx, past, model);
        }();
        py::dict out;
        out["maturity"] = trade->maturity();
        out["payments"] = trade->event_times();
        out["events"] = trade->monitoring_times();
        // What a script remembers at a date is a number of its own or one of a
        // few states, which only its paths tell: a script with many variables
        // is fitted once on a few of them, to hear now what the engine would
        // say of it (`remembers N numbers`).
        if (variables + 2 > qm_::kMaxRegressors)
        {
            qm_::CrossCurrencyExposureEngine engine(model);
            engine.add(std::move(trade));
            qm_::ExposureSimulationSettings few;
            few.paths = 16;
            few.pilot_paths = 1000;
            const py::gil_scoped_release release;
            engine.simulate(few);
        }
        return out;
    }

    /// A cross-currency basis swap, floating for floating (#154 M4), read from
    /// its dict. The spread and the choice of index are the foreign leg's.
    qm_::CrossCurrencyBasisSwap cross_currency_basis_swap(const py::dict &t)
    {
        qm_::CrossCurrencyBasisSwap swap(t["maturity"].cast<qm_::Time>(), t["foreign_notional"].cast<qm_::Real>(),
                                         t["domestic_notional"].cast<qm_::Real>());
        swap.foreign_spread = item_or<qm_::Real>(t, "foreign_spread", 0.0);
        swap.frequency = item_or<int>(t, "frequency", 4);
        swap.receive_foreign = item_or<bool>(t, "receive_foreign", true);
        swap.resets = item_or<bool>(t, "resets", false);
        const auto index = item_or<std::string>(t, "foreign_index", "projection");
        if (index != "projection" && index != "discount")
            throw qm_::InvalidInput("xva: a foreign_index is 'projection' or 'discount', not '" + index + "'");
        if (index == "discount")
            swap.foreign_index = qm_::FloatingIndex::Discount;
        return swap;
    }

    /// The trades of a two-currency netting set (lot X10): rate trades of
    /// either currency, FX forwards and cross-currency swaps, each with its
    /// SA-CCR description. An FX trade's adjusted notional is that of its
    /// foreign leg in domestic currency (CRE52.34), its hedging set the pair.
    ///
    /// With `assets` (lot X14, §14.19), in place of the second currency or, when
    /// `with_currency`, next to it, the trades on them are options, each on the
    /// asset it names: 'asset_option', 'asset_digital' and 'asset_script'
    /// (equity_option_regulatory). Two assets are two entities of the same
    /// hedging set (CRE52.66). `scripts_have_capital`: as in add_xva_trades.
    void add_two_currency_trades(qm_::CrossCurrencyExposureEngine &engine, const py::list &trades,
                                 const qm_::CrossCurrencyHullWhiteModel &model, const std::string &pair,
                                 const std::string &foreign_currency,
                                 std::vector<qm_::sa_ccr::Trade> &regulatory_trades,
                                 const std::vector<NettingSetAsset> &assets = {}, bool with_currency = true,
                                 std::vector<std::size_t> *engine_index = nullptr, bool scripts_have_capital = true)
    {
        const bool asset = !assets.empty();
        // The exchange rate is the engine's asset 0.
        const std::size_t first_asset = with_currency ? 1 : 0;
        const auto keep_index = [&](std::size_t k)
        {
            if (engine_index != nullptr)
                engine_index->push_back(k);
        };
        // An option whose expiry has a smile is worth its own volatility on it;
        // the options of one expiry share the map.
        std::map<std::pair<std::size_t, qm_::Time>, std::shared_ptr<const qm_::SmileMap>> maps;
        const auto add_option = [&](std::size_t k, const qm_::Instrument &option, qm_::Time expiry, qm_::Real quantity)
        {
            const std::size_t on = first_asset + k;
            const auto smile = std::find_if(assets[k].smiles.begin(), assets[k].smiles.end(),
                                            [&](const auto &s)
                                            { return std::abs(s.first - expiry) < 1e-9; });
            if (smile == assets[k].smiles.end())
            {
                keep_index(engine.add_on_asset(on, option, quantity));
                return;
            }
            std::shared_ptr<const qm_::SmileMap> &map = maps[{k, smile->first}];
            if (!map)
                map = qm_::make_smile_map(smile->second, expiry, engine.asset_model(on));
            keep_index(engine.add_on_asset(on, qm_::make_smile_option(option, engine.asset_model(on), map), quantity));
        };
        const auto fx_trade = [&](qm_::Real foreign_notional, bool long_foreign, qm_::Time maturity)
        {
            qm_::sa_ccr::Trade t;
            t.subclass = qm_::sa_ccr::SubClass::ForeignExchange;
            t.hedging_set = pair;
            t.notional = foreign_notional * model.spot();
            t.long_primary_risk_factor = long_foreign;
            t.maturity = maturity;
            return t;
        };
        for (const py::handle &h : trades)
        {
            const py::dict t = h.cast<py::dict>();
            const auto kind = t["kind"].cast<std::string>();
            const qm_::Real quantity = item_or<qm_::Real>(t, "quantity", 1.0);
            if (kind == "asset_option")
            {
                const std::size_t k = asset_of(t, kind, assets);
                const qm_::Time expiry = t["expiry"].cast<qm_::Time>();
                const qm_::Real strike = t["strike"].cast<qm_::Real>();
                const qm_::Real units = item_or<qm_::Real>(t, "notional", 1.0);
                const bool call = item_or<bool>(t, "is_call", true);
                add_option(k,
                           qm_::VanillaOption(std::make_shared<qm_::PlainVanillaPayoff>(
                                                  call ? qm_::OptionType::Call : qm_::OptionType::Put, strike),
                                              option_exercise(t, expiry), units),
                           expiry, quantity);
                regulatory_trades.push_back(
                    equity_option_regulatory(assets[k], call, strike, expiry, units, quantity, assets[k].spot));
                continue;
            }
            if (kind == "asset_digital")
            {
                // Pays `cash` where the share ends beyond the strike. SA-CCR
                // takes the collar of CRE52.42 for it.
                const std::size_t k = asset_of(t, kind, assets);
                const qm_::Time expiry = t["expiry"].cast<qm_::Time>();
                const qm_::Real strike = t["strike"].cast<qm_::Real>();
                const qm_::Real cash = t["cash"].cast<qm_::Real>();
                const bool call = item_or<bool>(t, "is_call", true);
                if (!(cash > 0.0))
                    throw qm_::InvalidInput("xva: the cash of an asset_digital must be > 0; a sold one has a "
                                            "negative quantity");
                add_option(k,
                           qm_::DigitalOption(std::make_shared<qm_::PlainVanillaPayoff>(
                                                  call ? qm_::OptionType::Call : qm_::OptionType::Put, strike),
                                              std::make_shared<qm_::EuropeanExercise>(expiry),
                                              qm_::DigitalPayoffType::CashOrNothing, cash),
                           expiry, quantity);
                qm_::sa_ccr::Trade r =
                    equity_option_regulatory(assets[k], call, strike, expiry, qm_::sa_ccr::digital_units(cash, strike),
                                             quantity, assets[k].spot);
                r.option->digital_payoff = cash * std::abs(quantity);
                regulatory_trades.push_back(r);
                continue;
            }
            if (kind == "asset_script")
            {
                // A payoff script on one share, by regression. SA-CCR
                // describes it when it is an option on an average, whose
                // variables `average` names (CRE52.42).
                const std::size_t k = asset_of(t, kind, assets);
                const qm_::ValuationContext ctx{qm_::Date::from_iso(t["valuation_date"].cast<std::string>())};
                const auto fixings = fixings_of(item_or<std::map<std::string, std::vector<double>>>(t, "fixings", {}));
                qm_::SpotScriptSettings script_settings;
                const bool average = t.contains("average") && !t["average"].is_none();
                if (!average && !scripts_have_capital)
                    throw qm_::InvalidInput(
                        "xva: the standardised approach has no SA-CCR description of a scripted trade; "
                        "ask for the capital by the internal models method (capital method "
                        "'internal_model'), which reads the exposure off the simulation");
                if (average)
                {
                    const py::dict a = t["average"].cast<py::dict>();
                    script_settings.average_sum = a["sum"].cast<std::string>();
                    script_settings.average_count = a["count"].cast<std::string>();
                }
                const auto script = t["script"].cast<std::string>();
                auto value = [&]
                {
                    const py::gil_scoped_release release; // issue #967, as above
                    return qm_::make_spot_script_future_value(script, ctx, fixings, engine.asset_model(first_asset + k),
                                                              script_settings);
                }();
                if (average)
                {
                    const py::dict a = t["average"].cast<py::dict>();
                    regulatory_trades.push_back(equity_option_regulatory(
                        assets[k], item_or<bool>(a, "is_call", true), a["strike"].cast<qm_::Real>(), value->maturity(),
                        item_or<qm_::Real>(a, "units", 1.0), quantity, value->underlying_price_today()));
                    keep_index(engine.add_on_asset(first_asset + k, std::move(value), quantity));
                }
                else
                    engine.add_on_asset(first_asset + k, std::move(value), quantity);
                continue;
            }
            if (kind == "cashflow")
            {
                const bool in_foreign = item_or<std::string>(t, "currency", "domestic") == "foreign";
                const qm_::Time time = t["time"].cast<qm_::Time>();
                const qm_::Real amount = t["amount"].cast<qm_::Real>();
                if (in_foreign)
                    keep_index(engine.add(qm_::in_foreign_currency(
                                              qm_::make_cash_flow_future_value(time, amount, model.foreign()),
                                              model.spot()),
                                          quantity));
                else
                    keep_index(engine.add(qm_::in_domestic_currency(
                                              qm_::make_cash_flow_future_value(time, amount, model.domestic())),
                                          quantity));
                regulatory_trades.push_back(cash_flow_regulatory(
                    t, time, quantity, in_foreign ? foreign_currency : std::string("USD"),
                    in_foreign ? model.spot() : 1.0));
                continue;
            }
            if (!with_currency && (kind == "fx_forward" || kind == "cross_currency_swap" ||
                                   kind == "cross_currency_basis_swap" ||
                                   item_or<std::string>(t, "currency", "domestic") == "foreign"))
                throw qm_::InvalidInput("xva: with an asset in the netting set and no second currency the other "
                                        "trades are rate trades in the domestic currency");
            if (kind == "fx_forward")
            {
                const qm_::Time maturity = t["maturity"].cast<qm_::Time>();
                const qm_::Real notional = item_or<qm_::Real>(t, "notional", 1.0);
                keep_index(engine.add(qm_::FXForward(t["strike"].cast<qm_::Real>(), maturity, notional), quantity));
                regulatory_trades.push_back(fx_trade(notional * std::abs(quantity), quantity > 0.0, maturity));
                continue;
            }
            if (kind == "cross_currency_swap")
            {
                const qm_::Time maturity = t["maturity"].cast<qm_::Time>();
                const qm_::Real foreign_notional = t["foreign_notional"].cast<qm_::Real>();
                const bool receive_foreign = item_or<bool>(t, "receive_foreign", true);
                keep_index(engine.add(qm_::CrossCurrencySwap(maturity, foreign_notional,
                                                             t["domestic_notional"].cast<qm_::Real>(),
                                                             t["foreign_rate"].cast<qm_::Real>(),
                                                             t["domestic_rate"].cast<qm_::Real>(),
                                                             item_or<int>(t, "frequency", 1), receive_foreign),
                                      quantity));
                regulatory_trades.push_back(fx_trade(foreign_notional * std::abs(quantity),
                                                     receive_foreign == (quantity > 0.0), maturity));
                continue;
            }
            if (kind == "cross_currency_basis_swap")
            {
                const qm_::CrossCurrencyBasisSwap swap = cross_currency_basis_swap(t);
                keep_index(engine.add(swap, quantity));
                // An FX trade up to its final exchange. A reset does not shorten
                // it: that would lower its add-on under a year.
                regulatory_trades.push_back(fx_trade(swap.foreign_notional * std::abs(quantity),
                                                     swap.receive_foreign == (quantity > 0.0), swap.maturity));
                continue;
            }
            if (kind != "swap" && kind != "swaption")
                throw qm_::InvalidInput("xva: with two currencies a trade is a swap, a swaption, an "
                                        "fx_forward, a cross_currency_swap or a cross_currency_basis_swap, not '" +
                                        kind + "'");
            const auto currency = item_or<std::string>(t, "currency", "domestic");
            if (currency != "domestic" && currency != "foreign")
                throw qm_::InvalidInput("xva: a trade's currency is 'domestic' or 'foreign'");
            const bool foreign = currency == "foreign";
            const qm_::Time expiry = item_or<qm_::Time>(t, "expiry", 0.0);
            const bool is_swap = kind == "swap";
            const qm_::InterestRateSwap swap = qm_::make_swap(
                is_swap ? item_or<qm_::Time>(t, "start", 0.0) : expiry, t["tenor"].cast<qm_::Time>(),
                t["fixed_rate"].cast<qm_::Real>(), item_or<int>(t, "fixed_frequency", 1),
                item_or<int>(t, "float_frequency", 1), item_or<qm_::Real>(t, "notional", 1.0),
                item_or<bool>(t, "payer", true));
            if (is_swap)
                keep_index(foreign ? engine.add_foreign(swap, quantity) : engine.add_domestic(swap, quantity));
            else
                keep_index(foreign ? engine.add_foreign(qm_::Swaption(swap, expiry), quantity)
                                   : engine.add_domestic(qm_::Swaption(swap, expiry), quantity));
            const qm_::HullWhiteCurveModel &rates = foreign ? model.foreign() : model.domestic();
            qm_::sa_ccr::Trade regulatory =
                sa_ccr_trade(kind, swap, expiry, expiry, quantity, rates.discount());
            if (foreign)
            {
                // Its own hedging set, its notional in domestic currency.
                regulatory.hedging_set = foreign_currency;
                regulatory.notional *= model.spot();
            }
            regulatory_trades.push_back(regulatory);
        }
    }
} // namespace

namespace
{
    /// The path of each option's underlying price for its supervisory delta
    /// (CapitalInputs::option_underlying, #154 B5), from the engine's cube;
    /// empty for a linear trade, and for a Bermudan (its trade in the engine
    /// keeps no underlying), which keeps today's moneyness. A European
    /// option ends exercised exactly where it ends in the money. Taken out of
    /// the cube, which nothing else reads them from: a large book of options
    /// holds as many numbers in them as in its values.
    std::vector<std::optional<qm_::OptionUnderlyingPaths>>
    option_underlying_paths(const std::vector<qm_::sa_ccr::Trade> &trades,
                            const std::vector<std::size_t> &engine_index, qm_::ExposurePaths &cube)
    {
        std::vector<std::optional<qm_::OptionUnderlyingPaths>> out(trades.size());
        if (engine_index.size() != trades.size())
            return out;
        for (std::size_t j = 0; j < trades.size(); ++j)
        {
            const std::size_t k = engine_index[j];
            if (!trades[j].option || k >= cube.option_underlying.size() || cube.option_underlying[k].empty())
                continue;
            qm_::OptionUnderlyingPaths u;
            u.values = std::move(cube.option_underlying[k]);
            u.exercise_by_moneyness = true;
            if (k < cube.option_exercised_at.size())
                u.exercised_at = cube.option_exercised_at[k];
            out[j] = std::move(u);
        }
        return out;
    }
} // namespace

/// The spot volatility of the two-currency model that reprices an FX option
/// of this expiry, and the Black volatilities the model then gives at the
/// other expiries (models/rates/cross_currency_hull_white.hpp).
static py::dict cross_currency_fx_volatility_impl(std::pair<qm_::Real, qm_::Real> domestic_hull_white,
                                                  std::pair<qm_::Real, qm_::Real> foreign_hull_white,
                                                  std::tuple<qm_::Real, qm_::Real, qm_::Real> correlations,
                                                  qm_::Time expiry, qm_::Real market_volatility,
                                                  const std::vector<qm_::Time> &expiries)
{
    // The curves play no part in a volatility.
    const qm_::HullWhiteCurveModel domestic(domestic_hull_white.first, domestic_hull_white.second,
                                            qm_::DiscountCurve(0.0));
    const qm_::HullWhiteCurveModel foreign(foreign_hull_white.first, foreign_hull_white.second,
                                           qm_::DiscountCurve(0.0));
    const qm_::CrossCurrencyHullWhiteModel::Correlations rho{std::get<0>(correlations),
                                                             std::get<1>(correlations),
                                                             std::get<2>(correlations)};
    const qm_::Real spot_volatility =
        qm_::calibrated_fx_volatility(domestic, foreign, rho, expiry, market_volatility);
    const qm_::CrossCurrencyHullWhiteModel model(domestic, foreign, 1.0, spot_volatility, rho);
    std::vector<qm_::Real> implied;
    for (const qm_::Time t : expiries)
        implied.push_back(model.fx_implied_volatility(t));
    py::dict out;
    out["spot_volatility"] = spot_volatility;
    out["implied_volatilities"] = implied;
    return out;
}

/// The same with one volatility per period, fitted expiry by expiry.
static py::dict cross_currency_fx_volatility_curve_impl(
    std::pair<qm_::Real, qm_::Real> domestic_hull_white, std::pair<qm_::Real, qm_::Real> foreign_hull_white,
    std::tuple<qm_::Real, qm_::Real, qm_::Real> correlations,
    const std::vector<std::pair<qm_::Time, qm_::Real>> &market_volatilities, const std::vector<qm_::Time> &expiries)
{
    const qm_::HullWhiteCurveModel domestic(domestic_hull_white.first, domestic_hull_white.second,
                                            qm_::DiscountCurve(0.0));
    const qm_::HullWhiteCurveModel foreign(foreign_hull_white.first, foreign_hull_white.second,
                                           qm_::DiscountCurve(0.0));
    const qm_::CrossCurrencyHullWhiteModel::Correlations rho{
        std::get<0>(correlations), std::get<1>(correlations), std::get<2>(correlations)};
    const qm_::SpotVolatilityFit fit =
        qm_::fit_spot_volatility(domestic, foreign, rho, volatility_quotes(market_volatilities));
    const qm_::CrossCurrencyHullWhiteModel model(domestic, foreign, 1.0, fit.volatility, rho);
    std::vector<qm_::Real> implied;
    for (const qm_::Time t : expiries)
        implied.push_back(model.fx_implied_volatility(t));
    std::vector<std::pair<qm_::Time, qm_::Real>> periods, fitted;
    for (std::size_t k = 0; k < fit.fitted.size(); ++k)
    {
        periods.emplace_back(fit.volatility.ends()[k], fit.volatility.values()[k]);
        fitted.emplace_back(fit.fitted[k].expiry, fit.fitted[k].volatility);
    }
    std::vector<std::tuple<qm_::Time, qm_::Real, qm_::Real>> left_out;
    for (const auto &[quote, lowest] : fit.left_out)
        left_out.emplace_back(quote.expiry, quote.volatility, lowest);
    py::dict out;
    out["spot_volatility"] = periods;
    out["fitted"] = fitted;
    out["left_out"] = left_out;
    out["implied_volatilities"] = implied;
    return out;
}

/// `jump_at_default` as the engine reads it: {name: J}, a name that of a share
/// or of the foreign currency; the ones left out do not jump.
static std::vector<qm_::Real> jump_sizes(const py::dict &jumps, const std::vector<std::string> &names)
{
    std::vector<qm_::Real> sizes(names.size(), 0.0);
    for (const auto &[key, size] : jumps)
    {
        const auto name = key.cast<std::string>();
        const auto at = std::find(names.begin(), names.end(), name);
        if (at == names.end())
            throw qm_::InvalidInput("xva: a jump at default of '" + name + "', which this netting set does not hold");
        sizes[static_cast<std::size_t>(at - names.begin())] = size.cast<qm_::Real>();
    }
    return sizes;
}

namespace
{
    /// The regression margin a request describes: its confidence and the
    /// amount computed today, if given.
    qm_::DimSettings margin_settings(const py::dict &m)
    {
        qm_::DimSettings dim;
        dim.confidence = item_or<qm_::Real>(m, "confidence", 0.99);
        if (m.contains("im_today") && !m["im_today"].is_none())
            dim.im_today = m["im_today"].cast<qm_::Real>();
        return dim;
    }

    /// Whether the exposure at default is the internal model's; SA-CCR's when
    /// `capital` does not say.
    bool is_internal_model(const py::object &capital)
    {
        if (capital.is_none())
            return false;
        const auto method = item_or<std::string>(capital.cast<py::dict>(), "method", "sa_ccr");
        if (method != "sa_ccr" && method != "internal_model")
            throw qm_::InvalidInput("xva: unknown capital method '" + method + "' (sa_ccr, internal_model)");
        return method == "internal_model";
    }

    /// The `capital` of a request as the library's inputs, but for the
    /// stressed calibration, which is another simulation.
    qm_::CapitalInputs capital_inputs(const py::dict &k, bool internal_model,
                                      const std::vector<qm_::sa_ccr::Trade> &regulatory_trades,
                                      const std::optional<qm_::Csa> &csa)
    {
        qm_::CapitalInputs c;
        c.method = internal_model ? qm_::ExposureMethod::InternalModel : qm_::ExposureMethod::SaCcr;
        const auto future_ead = item_or<std::string>(k, "future_ead", "expected_profile");
        if (future_ead == "path_by_path")
            c.future_exposure = qm_::FutureExposure::PathByPath;
        else if (future_ead != "expected_profile")
            throw qm_::InvalidInput("xva: unknown future_ead '" + future_ead +
                                    "' (expected_profile, path_by_path)");
        if (future_ead == "path_by_path" && !internal_model)
            throw qm_::InvalidInput("xva: the exposure at default of SA-CCR is path by path already; "
                                    "future_ead is a choice of the internal models method");
        c.trades = regulatory_trades;
        c.pd = k["pd"].cast<qm_::Real>();
        c.lgd = item_or<qm_::Real>(k, "lgd", 0.40);
        c.large_financial = item_or<bool>(k, "large_financial", false);
        c.sector = ba_cva_sector(item_or<std::string>(k, "sector", "other"));
        c.quality = item_or<bool>(k, "investment_grade", false)
                        ? qm_::ba_cva::CreditQuality::InvestmentGrade
                        : qm_::ba_cva::CreditQuality::HighYieldOrNotRated;
        // SA-CCR is margined when the counterparty posts variation margin
        // (CRE52.2): a finite threshold on its side.
        if (csa && std::isfinite(csa->threshold_counterparty))
        {
            qm_::sa_ccr::MarginAgreement agreement;
            agreement.threshold = csa->threshold_counterparty;
            agreement.minimum_transfer_amount = csa->minimum_transfer_amount;
            agreement.nica = csa->independent_amount;
            agreement.margin_period_of_risk = csa->margin_period_of_risk;
            c.margin = agreement;
        }
        return c;
    }
} // namespace

/// The two-currency model of a `foreign` argument, on the domestic one.
static qm_::CrossCurrencyHullWhiteModel second_currency_model(const py::dict &f, const qm_::HullWhiteCurveModel &model)
{
    const auto hw = f["hull_white"].cast<std::pair<qm_::Real, qm_::Real>>();
    const auto rho = f["correlations"].cast<std::tuple<qm_::Real, qm_::Real, qm_::Real>>();
    const qm_::DiscountCurve discount = rate_curve(f["discount_times"].cast<std::vector<qm_::Time>>(),
                                                   f["discount_factors"].cast<std::vector<qm_::Real>>());
    if (f.contains("projection_times") != f.contains("projection_factors"))
        throw qm_::InvalidInput("xva: the foreign projection curve needs its times and its factors");
    // The index's own curve, when it is not the discount curve (#154 M6).
    const qm_::DiscountCurve projection = f.contains("projection_times")
                                              ? rate_curve(f["projection_times"].cast<std::vector<qm_::Time>>(),
                                                           f["projection_factors"].cast<std::vector<qm_::Real>>())
                                              : discount;
    return qm_::CrossCurrencyHullWhiteModel(
        model, qm_::HullWhiteCurveModel(hw.first, hw.second, discount, projection), f["spot"].cast<qm_::Real>(),
        spot_volatility(f["fx_volatility"]),
        qm_::CrossCurrencyHullWhiteModel::Correlations{std::get<0>(rho), std::get<1>(rho), std::get<2>(rho)});
}

/// The spread on the foreign leg at which a cross-currency basis swap is worth
/// nothing today.
static qm_::Real cross_currency_par_basis_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd,
                                               std::pair<qm_::Real, qm_::Real> hull_white, const py::dict &foreign,
                                               const py::dict &trade)
{
    const qm_::HullWhiteCurveModel model(hull_white.first, hull_white.second,
                                         rate_curve(std::move(dt), std::move(dd)));
    return qm_::par_cross_currency_basis(cross_currency_basis_swap(trade), second_currency_model(foreign, model));
}

/// {domestic: (a, theta, sigma), foreign: the same, spot_drift,
/// spot_volatility, correlations: (domestic-foreign, domestic-spot,
/// foreign-spot)}.
static qm_::HistoricalCurrencyDynamics currency_dynamics(const py::dict &d)
{
    using Three = std::tuple<qm_::Real, qm_::Real, qm_::Real>;
    const auto rate = [&d](const char *name)
    {
        const auto [a, theta, sigma] = d[name].cast<Three>();
        return qm_::HistoricalRateDynamics{a, theta, sigma};
    };
    const auto [rates, domestic, foreign] = d["correlations"].cast<Three>();
    return {rate("domestic"), rate("foreign"), d["spot_drift"].cast<qm_::Real>(), d["spot_volatility"].cast<qm_::Real>(),
            rates, domestic, foreign};
}

static py::dict xva_netting_set_impl(std::vector<qm_::Time> dt, std::vector<qm_::Real> dd,
                                     std::pair<qm_::Real, qm_::Real> hull_white, const py::list &trades,
                                     const std::pair<std::vector<qm_::Time>, std::vector<qm_::Real>> &counterparty_hazard,
                                     const std::pair<std::vector<qm_::Time>, std::vector<qm_::Real>> &own_hazard,
                                     qm_::Real lgd_counterparty, qm_::Real lgd_own, const py::object &csa,
                                     qm_::Real borrowing_spread, qm_::Real lending_spread,
                                     std::optional<std::tuple<qm_::Real, qm_::Real, qm_::Real>> historical,
                                     std::size_t paths, std::uint64_t seed, qm_::Real pfe_confidence,
                                     std::size_t threads, const py::object &initial_margin,
                                     qm_::Real collateral_spread, const py::object &capital,
                                     qm_::Real wrong_way_b, const std::string &device,
                                     const py::object &foreign, const py::dict &jump_at_default,
                                     bool compensate_jump, bool wrong_way_everywhere, qm_::Real own_wrong_way_b,
                                     bool funding_detail, qm_::Real wrong_way_rates, qm_::Time rate_level_tenor,
                                     const py::object &historical_currencies)
{
    const qm_::DiscountCurve curve = rate_curve(std::move(dt), std::move(dd));
    const qm_::HullWhiteCurveModel model(hull_white.first, hull_white.second, curve);

    // How the exposure at default is measured (risk/capital.hpp): from a
    // supervisory description of each trade, or off the simulation itself.
    const bool internal_model = is_internal_model(capital);

    // Instruments are parsed while the GIL is held; the engine copies them.
    qm_::HullWhiteExposureEngine engine(model);
    std::vector<qm_::sa_ccr::Trade> regulatory_trades;
    // The engine's index of each regulatory trade (#154 B5).
    std::vector<std::size_t> regulatory_index;
    // A second currency (lot X10): its own Hull-White rate and the exchange
    // rate, and the engine that simulates the three.
    std::optional<qm_::CrossCurrencyHullWhiteModel> two_currencies;
    std::optional<qm_::MultiAssetHullWhiteModel> asset_model;
    std::optional<qm_::CrossCurrencyExposureEngine> two_currency_engine;
    std::vector<qm_::Real> jumps;
    if (foreign.is_none() && !jump_at_default.empty())
        throw qm_::InvalidInput("xva: a jump at default moves an exchange rate or a share, and this netting set "
                                "holds neither");
    if (foreign.is_none())
        add_xva_trades(engine, trades, model, curve, capital.is_none() || internal_model, regulatory_trades,
                       &regulatory_index);
    else
    {
        if (historical)
            throw qm_::InvalidInput("xva: the historical measure of one rate does not cover a second currency or a "
                                    "share: give historical_currencies");
        const py::dict f = foreign.cast<py::dict>();
        // Assets with a known yield, in place of the second currency (lot
        // X14) or next to it: each one's price is an "exchange rate".
        std::vector<NettingSetAsset> assets;
        const bool with_currency = has_second_currency(f);
        if (with_currency)
        {
            two_currencies.emplace(second_currency_model(f, model));
        }
        if (f.contains("assets"))
        {
            asset_model.emplace(multi_asset_model(f, model, assets, with_currency ? &*two_currencies : nullptr));
            two_currency_engine.emplace(*asset_model);
        }
        else
            two_currency_engine.emplace(*two_currencies);
        const auto currency = item_or<std::string>(f, "currency", "EUR");
        add_two_currency_trades(*two_currency_engine, trades, asset_model ? asset_model->asset(0) : *two_currencies,
                                currency + "/" + item_or<std::string>(f, "domestic_currency", "USD"),
                                currency, regulatory_trades, assets, with_currency, &regulatory_index,
                                capital.is_none() || internal_model);
        if (!jump_at_default.empty())
        {
            // In the order of the engine's assets.
            std::vector<std::string> names;
            if (with_currency)
                names.push_back(currency);
            for (const NettingSetAsset &a : assets)
                names.push_back(a.name);
            jumps = jump_sizes(jump_at_default, names);
        }
    }

    // The exposure model under its stressed calibration (CRE53.7, #154 K1):
    // the same trades and curve, another (a, sigma).
    std::optional<qm_::HullWhiteCurveModel> stressed_model; // the engine refers to it
    std::optional<qm_::HullWhiteExposureEngine> stressed_engine;
    if (!capital.is_none())
        if (const py::dict k = capital.cast<py::dict>();
            k.contains("stressed_hull_white") && !k["stressed_hull_white"].is_none())
        {
            if (!internal_model)
                throw qm_::InvalidInput("xva: the stressed calibration is that of the internal models method");
            if (!foreign.is_none())
                throw qm_::InvalidInput("xva: the stressed calibration covers the interest rate of one currency, "
                                        "not a second currency nor a share");
            const auto hw = k["stressed_hull_white"].cast<std::pair<qm_::Real, qm_::Real>>();
            stressed_model.emplace(hw.first, hw.second, curve);
            std::vector<qm_::sa_ccr::Trade> unused;
            stressed_engine.emplace(*stressed_model);
            add_xva_trades(*stressed_engine, trades, *stressed_model, curve, true, unused);
        }

    // The real-world dynamics of the risk measures, of one rate or of two and
    // the exchange rate (#154 M2).
    std::optional<qm_::HistoricalCurrencyDynamics> real_world_currencies;
    if (!historical_currencies.is_none())
    {
        if (!two_currencies || asset_model)
            throw qm_::InvalidInput("xva: historical_currencies is for a netting set in two currencies without a share");
        real_world_currencies = currency_dynamics(historical_currencies.cast<py::dict>());
    }
    const bool risk_measures = historical || real_world_currencies;

    qm_::XvaInputs inputs;
    inputs.counterparty = credit_curve(counterparty_hazard);
    inputs.own = credit_curve(own_hazard);
    inputs.lgd_counterparty = lgd_counterparty;
    inputs.lgd_own = lgd_own;
    inputs.borrowing_spread = borrowing_spread;
    inputs.lending_spread = lending_spread;
    inputs.pfe_confidence = pfe_confidence;
    // The distribution of the value, for the envelope and the surface of the
    // page: fifteen quantiles from the sort the PFE already does.
    inputs.quantile_levels = {0.01, 0.025, 0.05, 0.10, 0.20, 0.30, 0.40, 0.50,
                              0.60, 0.70, 0.80, 0.90, 0.95, 0.975, 0.99};

    qm_::ExposureSimulationSettings settings;
    settings.paths = paths;
    // A netting set of many shares keeps one matrix or more per option: 1 GiB
    // and the copies the capital makes fit the production container's 2 GB.
    if (foreign)
        settings.memory_limit_bytes = std::size_t{1} << 30;
    // Two cubes at once: the current calibration and the stressed one.
    if (stressed_engine)
        settings.memory_limit_bytes = std::size_t{1} << 29;
    settings.seed = seed;
    if (!jumps.empty())
        settings.jump_at_default = qm_::JumpAtDefault{jumps, inputs.counterparty, compensate_jump};
    // blueprint/wp/23-xva.md §14.11: CPU, GPU, or GPU when the trades allow it.
    if (device == "gpu")
        settings.device = qm_::ComputeDevice::Gpu;
    else if (device == "auto")
        settings.device = qm_::ComputeDevice::Auto;
    else if (device != "cpu")
        throw qm_::InvalidInput("xva: unknown device '" + device + "' (cpu, gpu, auto)");
    if (!csa.is_none())
    {
        const py::dict c = csa.cast<py::dict>();
        const qm_::Csa terms = csa_terms(c);
        inputs.collateral.cashflows = margin_period_cashflows(c);
        inputs.csa = terms;
        settings.grid.margin_period_of_risk = terms.margin_period_of_risk;
        settings.keep_cashflows = inputs.collateral.cashflows != qm_::MarginPeriodCashflows::Paid;
    }

    inputs.collateral_spread = collateral_spread;
    inputs.wrong_way_b = wrong_way_b;
    inputs.wrong_way_rates = wrong_way_rates;
    if (wrong_way_rates != 0.0)
        settings.rate_level_tenor = rate_level_tenor;
    inputs.wrong_way_everywhere = wrong_way_everywhere;
    inputs.own_wrong_way_b = own_wrong_way_b;
    inputs.funding_detail = funding_detail;
    if (!initial_margin.is_none())
    {
        // Initial margin both ways, projected by regression; the clean move
        // of the value needs the trades' cash flows.
        const py::dict m = initial_margin.cast<py::dict>();
        inputs.initial_margin = margin_settings(m);
        inputs.initial_margin_spread = item_or<qm_::Real>(m, "spread", borrowing_spread);
        settings.keep_cashflows = true;
        // Where the margin comes from: the regression's own figure, the
        // regression started from today's SIMM, or SIMM on every path.
        const auto margin_model = item_or<std::string>(m, "model", "regression");
        if (margin_model == "simm")
            inputs.margin_model = qm_::XvaInputs::MarginModel::SimmPerPath;
        else if (margin_model == "regression_on_simm")
            inputs.margin_model = qm_::XvaInputs::MarginModel::RegressionOnSimm;
        else if (margin_model != "regression")
            throw qm_::InvalidInput("xva: unknown initial margin model '" + margin_model +
                                    "' (regression, regression_on_simm, simm)");
        settings.simm = inputs.margin_model != qm_::XvaInputs::MarginModel::Regression;
        settings.simm_version = item_or<std::string>(m, "simm_version", qm_::simm::default_version);
        // What its delta is a sensitivity to (blueprint/wp/23-xva.md § #154 S2).
        const auto simm_rates = item_or<std::string>(m, "simm_rates", "zero");
        if (simm_rates == "market")
            settings.simm_rates = qm_::SimmRates::Market;
        else if (simm_rates != "zero")
            throw qm_::InvalidInput("xva: unknown simm_rates '" + simm_rates + "' (zero, market)");
    }
    if (!capital.is_none())
    {
        const py::dict k = capital.cast<py::dict>();
        inputs.capital = capital_inputs(k, internal_model, regulatory_trades, inputs.csa);
        // SA-CCR's supervisory delta at each path's moneyness (#154 B5):
        // the engine keeps the underlying price of each European option.
        settings.option_underlying = !internal_model;
        inputs.cost_of_capital = item_or<qm_::Real>(k, "cost_of_capital", 0.10);
        if (k.contains("leverage_ratio") && !k["leverage_ratio"].is_none())
        {
            if (internal_model)
                throw qm_::InvalidInput("xva: the leverage exposure needs the SA-CCR description of the trades, which "
                                        "the internal models method goes without");
            inputs.leverage = qm_::LeverageTerms{k["leverage_ratio"].cast<qm_::Real>()};
        }
    }

    std::optional<qm_::XvaReport> report, uncollateralised;
    std::optional<qm_::ExposureStatistics> risk;
    std::string risk_note; // why it is missing though it was asked for
    std::vector<qm_::Real> values_today, values_today_error;
    std::size_t pilot_paths = 0;
    std::optional<qm_::simm::TwoSidedMargin> simm_today;
    std::string simm_version;
    std::string ran_on, device_note;
    // How the figures were read off the paths, and why not on the card.
    std::string evaluation = "cube", evaluation_note;
    int gpus = 0;
    {
        py::gil_scoped_release release;
        // The cube is shared and each path writes its own row: the worker
        // count changes the wall time, never the numbers.
        qm_::ThreadPool pool;
        const std::size_t workers =
            threads > 0 ? threads - 1 : std::min<std::size_t>(qm_::available_cpus(), 16) - 1;
        if (workers > 0)
            pool.start(workers);
        // The same paths without the CSA: what the collateral is worth.
        std::optional<qm_::XvaInputs> open;
        if (inputs.csa)
        {
            open = inputs;
            open->csa.reset();
            open->initial_margin.reset();
            if (open->capital)
                open->capital->margin.reset();
        }
        const auto real_world_settings = [&]
        {
            // The risk measures do not need the margin of every scenario.
            qm_::ExposureSimulationSettings s = settings;
            s.simm = false;
            s.option_underlying = false;
            // The scenario of a jump is one of the adjustments.
            s.jump_at_default.reset();
            if (real_world_currencies)
                s.historical_currencies = real_world_currencies;
            else
                s.historical = qm_::HistoricalRateDynamics{std::get<0>(*historical), std::get<1>(*historical),
                                                           std::get<2>(*historical)};
            return s;
        };
        // On the card when everything asked for is reduced there (#281 step
        // 7): the paths never come back, and the figures are those of the
        // cube's report. All of it or none: a request is one route.
        const auto on_the_card = [&]
        {
            if (settings.device == qm_::ComputeDevice::Cpu)
            {
                evaluation_note = "the CPU was requested";
                return false;
            }
            if (two_currency_engine)
            {
                evaluation_note = "a second currency or a share is simulated on the CPU";
                return false;
            }
            if (stressed_engine)
            {
                evaluation_note = "the capital is the larger of two calibrations, compared on the values of every "
                                  "path of both";
                return false;
            }
            qm_::ReducedXvaReport netted = qm_::reduced_xva_report(engine, settings, inputs);
            evaluation_note = netted.reason;
            if (!netted.report)
                return false;
            if (open)
            {
                qm_::ReducedXvaReport without = qm_::reduced_xva_report(engine, settings, *open);
                evaluation_note = without.reason;
                if (!without.report)
                    return false;
                uncollateralised = std::move(without.report);
            }
            if (historical)
            {
                qm_::NettingSetRequest scenarios;
                scenarios.csa = inputs.csa;
                scenarios.collateral = inputs.collateral;
                scenarios.pfe_confidence = inputs.pfe_confidence;
                scenarios.quantile_levels = inputs.quantile_levels;
                scenarios.device_only = true;
                // The margin fitted on the pricing paths, read on these.
                if (inputs.initial_margin)
                    scenarios.margin_table = netted.margin_table;
                try
                {
                    risk = engine.simulate_netting_set(real_world_settings(), scenarios).statistics;
                }
                catch (const qm_::gpu::GpuUnavailable &e)
                {
                    evaluation_note = e.what();
                    return false;
                }
            }
            report = std::move(netted.report);
            values_today = std::move(netted.trade_values_today);
            values_today_error = std::move(netted.trade_values_today_error);
            ran_on = "gpu";
            pilot_paths = netted.pilot_paths;
            simm_today = netted.simm_today;
            simm_version = netted.simm_version;
            gpus = netted.gpus;
            evaluation = "reduction";
            return true;
        };
        const auto on_the_cube = [&]
        {
            qm_::ExposurePaths cube =
                two_currency_engine ? two_currency_engine->simulate(settings, workers > 0 ? &pool : nullptr)
                                    : engine.simulate(settings, workers > 0 ? &pool : nullptr);
            values_today = cube.trade_values_today;
            values_today_error = cube.trade_values_today_error;
            pilot_paths = cube.pilot_paths;
            ran_on = cube.device;
            gpus = cube.gpus;
            device_note = cube.device_note;
            if (settings.simm)
            {
                simm_today = qm_::simm::TwoSidedMargin{cube.simm_today, cube.simm_today_posted};
                simm_version = cube.simm_version;
            }
            if (inputs.capital && !cube.option_underlying.empty())
                inputs.capital->option_underlying =
                    option_underlying_paths(inputs.capital->trades, regulatory_index, cube);
            std::optional<qm_::ExposurePaths> stressed;
            if (stressed_engine)
                stressed = stressed_engine->simulate(settings, workers > 0 ? &pool : nullptr);
            const qm_::ExposurePaths *under_stress = stressed ? &*stressed : nullptr;
            report = qm_::xva_report(cube, inputs, workers > 0 ? &pool : nullptr, under_stress);
            if (open)
            {
                if (open->capital)
                    open->capital->option_underlying = std::move(inputs.capital->option_underlying);
                uncollateralised = qm_::xva_report(cube, *open, workers > 0 ? &pool : nullptr, under_stress);
            }
            stressed.reset(); // before the next cube
            if (!risk_measures)
                return;
            // Two cubes would not fit the production container: what the
            // historical exposure does not read of the first goes before the
            // second is drawn. It reads the values when there is an initial
            // margin, whose model is fitted on them, and else the grid alone.
            const auto free_matrix = [](std::vector<qm_::Real> &matrix)
            { std::vector<qm_::Real>().swap(matrix); };
            cube.jump.reset();
            cube.option_underlying.clear();
            cube.option_exercised_at.clear();
            open.reset();
            if (inputs.capital)
                inputs.capital->option_underlying = {};
            std::size_t kept = 0;
            for (std::vector<std::vector<qm_::Real>> *per_trade : {&cube.trade_values, &cube.trade_cashflows})
                for (std::vector<qm_::Real> &matrix : *per_trade)
                    if (inputs.initial_margin)
                        kept += matrix.size() * sizeof(qm_::Real);
                    else
                        free_matrix(matrix);
            const auto real_world_exposure = [&](const auto &simulate)
            {
                const qm_::ExposurePaths real_world = simulate(real_world_settings());
                // Under the same CSA and initial margin as the report (#154 B3).
                risk = qm_::historical_exposure(cube, real_world, inputs, workers > 0 ? &pool : nullptr);
            };
            if (!two_currency_engine)
            {
                real_world_exposure([&](const qm_::ExposureSimulationSettings &s)
                                    { return engine.simulate(s, workers > 0 ? &pool : nullptr); });
                return;
            }
            if (2 * kept > settings.memory_limit_bytes)
            {
                risk_note = "with initial margin its scenarios and those of the prices are held together, more than "
                            "the memory of one computation: ask for fewer paths";
                return;
            }
            // The prices are there: a risk measure that fails does not take
            // them away.
            try
            {
                real_world_exposure([&](const qm_::ExposureSimulationSettings &s)
                                    { return two_currency_engine->simulate(s, workers > 0 ? &pool : nullptr); });
            }
            catch (const qm_::InvalidInput &e)
            {
                risk_note = e.what();
            }
        };
        if (!on_the_card())
            on_the_cube();
    }

    py::dict out = report_dict(*report);
    out["trade_values_today"] = values_today;
    // 0 for a closed form or a lattice; a script's value is simulated.
    out["trade_values_today_error"] = values_today_error;
    // Paths of the pilot that fitted the trades valued by regression (0: none).
    out["pilot_paths"] = pilot_paths;
    // Where the paths were valued, on how many cards, and why the CPU when
    // the GPU was allowed.
    out["device"] = ran_on;
    out["gpus"] = gpus;
    out["device_note"] = device_note;
    // "reduction": every figure reduced on the card that drew the paths;
    // "cube": read off the matrix of the trades' values on the host, and why.
    out["evaluation"] = evaluation;
    out["evaluation_note"] = evaluation_note;
    // Today's SIMM and its three parts, when the margin comes from it: that
    // received, and what changes in the one posted.
    if (simm_today)
    {
        py::dict margin;
        margin["delta"] = simm_today->received.delta;
        margin["vega"] = simm_today->received.vega;
        margin["curvature"] = simm_today->received.curvature;
        margin["total"] = simm_today->received.total();
        margin["curvature_posted"] = simm_today->posted.curvature;
        margin["total_posted"] = simm_today->posted.total();
        margin["version"] = simm_version;
        margin["rates"] = settings.simm_rates == qm_::SimmRates::Market ? "market" : "zero";
        out["simm_today"] = margin;
    }
    else
        out["simm_today"] = py::none();
    out["uncollateralised"] = uncollateralised ? py::object(report_dict(*uncollateralised)) : py::object(py::none());
    out["risk"] = risk ? py::object(exposure_dict(*risk)) : py::object(py::none());
    out["risk_note"] = risk_note;
    return out;
}

namespace
{
    const char *const kXvaOutputNames[qm_::kXvaOutputs] = {"cva", "dva", "fca", "fba", "cva_unilateral", "mva", "kva"};

    /// The adjustments a run computed: the MVA with an initial margin, the KVA
    /// with a capital.
    std::vector<std::size_t> outputs_given(const qm_::XvaRiskInputs &inputs)
    {
        std::vector<std::size_t> given;
        for (std::size_t o = 0; o < qm_::kXvaOutputs; ++o)
            if ((inputs.initial_margin || o != static_cast<std::size_t>(qm_::XvaOutput::Mva)) &&
                (inputs.capital || o != static_cast<std::size_t>(qm_::XvaOutput::Kva)))
                given.push_back(o);
        return given;
    }

    py::list quote_risks(const std::vector<qm_::XvaQuoteRisk> &risks, const std::vector<std::size_t> &given)
    {
        py::list out;
        for (const qm_::XvaQuoteRisk &q : risks)
        {
            py::dict d;
            d["label"] = q.label;
            d["expiry"] = q.expiry;
            d["tenor"] = q.tenor;
            d["level"] = q.level;
            for (const std::size_t o : given)
                d[kXvaOutputNames[o]] = estimate_dict(q.risk[o]);
            out.append(d);
        }
        return out;
    }

    /// The capital with hedges that offset a share of each sensitivity
    /// (#154 B6): where they are eligible, and where they are not.
    py::dict hedged_dict(const qm_::sa_cva::Sensitivities &sensitivities, const py::dict &hedges)
    {
        qm_::CvaHedgeRatios ratios;
        const std::map<std::string, qm_::Real *> known{{"interest_rate_delta", &ratios.interest_rate_delta},
                                                       {"interest_rate_vega", &ratios.interest_rate_vega},
                                                       {"credit_spread", &ratios.credit_spread},
                                                       {"fx_delta", &ratios.fx_delta},
                                                       {"fx_vega", &ratios.fx_vega},
                                                       {"equity_delta", &ratios.equity_delta},
                                                       {"equity_vega", &ratios.equity_vega}};
        for (const auto &[key, value] : hedges)
        {
            const auto at = known.find(key.cast<std::string>());
            if (at == known.end())
                throw qm_::InvalidInput("xva: unknown CVA hedge '" + key.cast<std::string>() + "'");
            *at->second = value.cast<qm_::Real>();
        }
        const qm_::sa_cva::Sensitivities hedged = qm_::with_hedges(sensitivities, ratios);
        const qm_::sa_cva::Capital k = qm_::sa_cva::capital(hedged);
        qm_::IneligibleHedges ineligible;
        ineligible.sensitivities = qm_::trading_book_sensitivities(hedged, "USD");
        const qm_::HedgedCvaCapital alone =
            qm_::basic_cva_capital({}, {}, ineligible, qm_::frtb::basel_mar21(), "USD");
        py::dict out;
        out["capital_interest_rate_delta"] = k.interest_rate_delta;
        out["capital_interest_rate_vega"] = k.interest_rate_vega;
        out["capital_credit_spread_delta"] = k.credit_spread_delta;
        out["capital_fx_delta"] = k.fx_delta;
        out["capital_fx_vega"] = k.fx_vega;
        out["capital_equity_delta"] = k.equity_delta;
        out["capital_equity_vega"] = k.equity_vega;
        out["capital"] = k.total();
        out["market_risk_if_ineligible"] = alone.market_risk;
        return out;
    }

    /// The SA-CVA capital of a run and what it was computed from. A second
    /// currency gives `foreign_market`, shares give `assets`.
    py::dict sa_cva_dict(const qm_::XvaRisks &risks, const qm_::XvaMarketRisks &market, qm_::ba_cva::Sector sector,
                         qm_::ba_cva::CreditQuality quality, const qm_::XvaMarketRisks *foreign_market,
                         const std::string &foreign_currency, const std::vector<NettingSetAsset> &assets,
                         const py::dict &hedges)
    {
        qm_::sa_cva::Sensitivities sensitivities = qm_::sa_cva_sensitivities(market, sector, quality);
        if (foreign_market)
        {
            sensitivities.foreign_interest_rate.push_back(
                qm_::sa_cva_foreign_rate_sensitivity(*foreign_market, foreign_currency));
            sensitivities.fx.push_back(qm_::sa_cva_fx_sensitivity(risks, foreign_currency));
        }
        if (!assets.empty())
        {
            std::vector<int> buckets;
            for (const NettingSetAsset &a : assets)
                buckets.push_back(a.sa_cva_bucket);
            sensitivities.equity = qm_::sa_cva_equity_sensitivities(risks, buckets);
        }
        const qm_::sa_cva::Capital k = qm_::sa_cva::capital(sensitivities);
        py::dict sa;
        sa["interest_rate_tenors"] =
            std::vector<qm_::Time>(qm_::sa_cva::interest_rate_tenors.begin(), qm_::sa_cva::interest_rate_tenors.end());
        sa["interest_rate_delta"] =
            std::vector<qm_::Real>(sensitivities.interest_rate_delta.begin(), sensitivities.interest_rate_delta.end());
        sa["interest_rate_risk_weights"] = std::vector<qm_::Real>(qm_::sa_cva::interest_rate_risk_weights.begin(),
                                                                  qm_::sa_cva::interest_rate_risk_weights.end());
        sa["interest_rate_vega"] = sensitivities.interest_rate_vega;
        sa["credit_spread_tenors"] =
            std::vector<qm_::Time>(qm_::sa_cva::credit_spread_tenors.begin(), qm_::sa_cva::credit_spread_tenors.end());
        sa["credit_spread_delta"] =
            std::vector<qm_::Real>(sensitivities.credit_spread_delta.begin(), sensitivities.credit_spread_delta.end());
        sa["credit_spread_risk_weight"] = qm_::sa_cva::credit_spread_risk_weight(sector, quality);
        sa["capital_interest_rate_delta"] = k.interest_rate_delta;
        sa["capital_interest_rate_vega"] = k.interest_rate_vega;
        sa["capital_credit_spread_delta"] = k.credit_spread_delta;

        // A second currency: its bucket of the interest-rate class and that of the
        // FX class.
        py::list currencies;
        if (foreign_market)
        {
            const qm_::sa_cva::InterestRateSensitivity &rates = sensitivities.foreign_interest_rate.front();
            const qm_::sa_cva::FxSensitivity &fx = sensitivities.fx.front();
            py::dict d;
            d["currency"] = foreign_currency;
            d["interest_rate_delta"] = std::vector<qm_::Real>(rates.delta.begin(), rates.delta.end());
            d["interest_rate_vega"] = rates.vega;
            d["fx_delta"] = fx.delta;
            d["fx_vega"] = fx.vega;
            d["fx_delta_risk_weight"] = qm_::sa_cva::fx_delta_risk_weight;
            d["fx_vega_risk_weight"] = qm_::sa_cva::fx_vega_risk_weight;
            currencies.append(d);
        }
        sa["currencies"] = currencies;
        // Each share and its bucket; the capital moves a bucket's names together.
        py::list equities;
        for (std::size_t j = 0; j < assets.size(); ++j)
        {
            const qm_::sa_cva::EquitySensitivity &e = sensitivities.equity[j];
            py::dict d;
            d["name"] = assets[j].name;
            d["bucket"] = e.bucket;
            d["delta"] = e.delta;
            d["vega"] = e.vega;
            d["delta_risk_weight"] = qm_::sa_cva::equity_delta_risk_weights[static_cast<std::size_t>(e.bucket - 1)];
            d["vega_risk_weight"] = qm_::sa_cva::equity_vega_risk_weight(e.bucket);
            equities.append(d);
        }
        sa["equities"] = equities;
        sa["capital_fx_delta"] = k.fx_delta;
        sa["capital_fx_vega"] = k.fx_vega;
        sa["capital_equity_delta"] = k.equity_delta;
        sa["capital_equity_vega"] = k.equity_vega;
        sa["capital"] = k.total();
        sa["hedged"] = hedges.empty() ? py::object(py::none()) : py::object(hedged_dict(sensitivities, hedges));
        return sa;
    }
} // namespace

static py::dict xva_sensitivities_impl(const std::vector<std::pair<qm_::Time, qm_::Real>> &swap_rates,
                                       const std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>> &swaption_vols,
                                       const py::list &trades,
                                       const std::vector<std::pair<qm_::Time, qm_::Real>> &counterparty_spreads,
                                       const std::pair<std::vector<qm_::Time>, std::vector<qm_::Real>> &own_hazard,
                                       qm_::Real recovery, qm_::Real lgd_counterparty, qm_::Real lgd_own,
                                       const py::object &csa, qm_::Real borrowing_spread, qm_::Real lending_spread,
                                       std::size_t paths, std::uint64_t seed, std::size_t threads,
                                       const std::string &sector, bool investment_grade,
                                       qm_::Real exercise_smoothing, const py::object &foreign,
                                       const py::dict &cva_hedges,
                                       const py::object &initial_margin, const py::object &capital,
                                       qm_::Real wrong_way_b, bool wrong_way_everywhere, qm_::Real own_wrong_way_b)
{
    // The market, rebuilt here from its quotes: the curve is their bootstrap,
    // a and σ the fit to the swaption vols, the counterparty's hazard rates
    // the bootstrap of its credit spreads.
    std::vector<qm_::ParRateQuote> par;
    for (const auto &[tenor, rate] : swap_rates)
        par.push_back(qm_::make_ois_quote(tenor, rate));
    const qm_::DiscountCurve curve = qm_::bootstrap_curve({}, par);
    qm_::XvaMarketQuotes quotes;
    quotes.swap_rates = swap_rates;
    for (const auto &[expiry, tenor, vol] : swaption_vols)
        quotes.swaption_vols.push_back({expiry, tenor, vol});
    quotes.recovery = recovery;
    const qm_::HullWhiteCalibration calibration = qm_::calibrate_hull_white(curve, curve, quotes.swaption_vols, 1, 1);
    const qm_::HullWhiteCurveModel model(calibration.mean_reversion, calibration.sigma, curve);

    std::vector<qm_::CdsQuote> cds;
    for (const auto &[tenor, spread] : counterparty_spreads)
    {
        cds.push_back({tenor, spread});
        quotes.counterparty_spread_tenors.push_back(tenor);
    }

    qm_::HullWhiteExposureEngine engine(model);
    std::vector<qm_::sa_ccr::Trade> regulatory_trades;
    // A second factor (blueprint/wp/23-xva.md §14.17): a second currency or
    // an asset, and the engine that simulates it with the rate. Its spot
    // volatility is the calibration to the market volatility of one option, or
    // of one per expiry.
    std::optional<qm_::CrossCurrencyHullWhiteModel> two_factors;
    std::optional<qm_::MultiAssetHullWhiteModel> asset_model;
    std::optional<qm_::CrossCurrencyExposureEngine> two_factor_engine;
    // The options each spot volatility is calibrated on, one list per asset,
    // or that of the exchange rate.
    std::vector<std::vector<qm_::SpotVolatilityQuote>> vol_quotes;
    std::vector<NettingSetAsset> assets;
    std::vector<std::string> asset_names; // of the engine's assets, with shares
    // What the foreign curve and rate model were built from, when given: the
    // foreign side's risks are then to these quotes (issue #173).
    std::optional<qm_::XvaMarketQuotes> foreign_quotes;
    std::string foreign_currency;
    if (foreign.is_none())
        add_xva_trades(engine, trades, model, curve, true, regulatory_trades, nullptr, true);
    else
    {
        const py::dict f = foreign.cast<py::dict>();
        const bool with_currency = has_second_currency(f);
        if (with_currency)
        {
            vol_quotes.push_back(volatility_quotes(f));
            if (f.contains("projection_times"))
                throw qm_::InvalidInput("xva: the sensitivities are computed under one curve per currency");
            const qm_::Real spot = f["spot"].cast<qm_::Real>();
            const auto hw = f["hull_white"].cast<std::pair<qm_::Real, qm_::Real>>();
            const auto rho = f["correlations"].cast<std::tuple<qm_::Real, qm_::Real, qm_::Real>>();
            const qm_::HullWhiteCurveModel other(
                hw.first, hw.second,
                rate_curve(f["discount_times"].cast<std::vector<qm_::Time>>(),
                           f["discount_factors"].cast<std::vector<qm_::Real>>()));
            const qm_::CrossCurrencyHullWhiteModel::Correlations correlations{std::get<0>(rho), std::get<1>(rho),
                                                                              std::get<2>(rho)};
            const qm_::SpotVolatility sigma_s =
                qm_::calibrated_spot_volatility(model, other, correlations, vol_quotes.front());
            two_factors.emplace(model, other, spot, sigma_s, correlations);
            if (f.contains("swap_rates") || f.contains("swaption_vols"))
            {
                if (!f.contains("swap_rates") || !f.contains("swaption_vols"))
                    throw qm_::InvalidInput("xva: give both swap_rates and swaption_vols of the foreign "
                                            "currency, or neither");
                foreign_quotes.emplace();
                foreign_quotes->swap_rates =
                    f["swap_rates"].cast<std::vector<std::pair<qm_::Time, qm_::Real>>>();
                for (const auto &[expiry, tenor, vol] :
                     f["swaption_vols"].cast<std::vector<std::tuple<qm_::Time, qm_::Time, qm_::Real>>>())
                    foreign_quotes->swaption_vols.push_back({expiry, tenor, vol});
            }
        }
        if (f.contains("assets"))
        {
            for (const py::handle &h : f["assets"].cast<py::list>())
                vol_quotes.push_back(volatility_quotes(h.cast<py::dict>()));
            asset_model.emplace(multi_asset_model(f, model, assets, with_currency ? &*two_factors : nullptr));
            two_factor_engine.emplace(*asset_model);
        }
        else
            two_factor_engine.emplace(*two_factors);
        foreign_currency = item_or<std::string>(f, "currency", "EUR");
        const std::string pair = foreign_currency + "/" + item_or<std::string>(f, "domestic_currency", "USD");
        add_two_currency_trades(*two_factor_engine, trades, asset_model ? asset_model->asset(0) : *two_factors, pair,
                                foreign_currency, regulatory_trades, assets, with_currency);
        // What a row of the second factor is about: next to shares the
        // exchange rate is named too.
        if (asset_model && with_currency)
            asset_names.push_back(pair);
        for (const NettingSetAsset &a : assets)
            asset_names.push_back(a.name);
    }

    qm_::XvaRiskInputs inputs;
    inputs.counterparty = qm_::bootstrap_credit_curve(cds, curve, recovery);
    inputs.own = credit_curve(own_hazard);
    inputs.lgd_counterparty = lgd_counterparty;
    inputs.lgd_own = lgd_own;
    inputs.borrowing_spread = borrowing_spread;
    inputs.lending_spread = lending_spread;
    inputs.exercise_smoothing = exercise_smoothing;
    if (!csa.is_none())
    {
        const py::dict c = csa.cast<py::dict>();
        inputs.csa = csa_terms(c);
        inputs.cashflows = margin_period_cashflows(c);
    }
    if (!initial_margin.is_none())
    {
        const py::dict m = initial_margin.cast<py::dict>();
        if (const auto name = item_or<std::string>(m, "model", "regression"); name != "regression")
            throw qm_::InvalidInput("xva: the sensitivities cover the initial margin by regression, not '" + name + "'");
        inputs.initial_margin = margin_settings(m);
        inputs.initial_margin_spread = item_or<qm_::Real>(m, "spread", borrowing_spread);
    }
    if (!capital.is_none())
    {
        const py::dict k = capital.cast<py::dict>();
        if (k.contains("stressed_hull_white") && !k["stressed_hull_white"].is_none())
            throw qm_::InvalidInput("xva: the sensitivities are those of the capital under the current calibration, "
                                    "not of the larger of two");
        inputs.capital = capital_inputs(k, is_internal_model(capital), regulatory_trades, inputs.csa);
        // Those add_two_currency_trades() converts at the exchange rate.
        for (const qm_::sa_ccr::Trade &t : regulatory_trades)
            inputs.capital_follows_spot.push_back(
                t.subclass == qm_::sa_ccr::SubClass::ForeignExchange ||
                (t.subclass == qm_::sa_ccr::SubClass::InterestRate && two_factors && t.hedging_set == foreign_currency));
        inputs.cost_of_capital = item_or<qm_::Real>(k, "cost_of_capital", 0.10);
    }
    inputs.wrong_way_b = wrong_way_b;
    inputs.wrong_way_everywhere = wrong_way_everywhere;
    inputs.own_wrong_way_b = own_wrong_way_b;
    const std::vector<std::size_t> given = outputs_given(inputs);
    qm_::ExposureSimulationSettings settings;
    settings.paths = paths;
    settings.seed = seed;
    // The pilot of the trades valued by regression is the only cube here.
    settings.memory_limit_bytes = std::size_t{1} << 30;
    const qm_::ba_cva::Sector bucket = ba_cva_sector(sector);
    const qm_::ba_cva::CreditQuality quality = investment_grade
                                                   ? qm_::ba_cva::CreditQuality::InvestmentGrade
                                                   : qm_::ba_cva::CreditQuality::HighYieldOrNotRated;

    std::optional<qm_::XvaRisks> risks;
    std::optional<qm_::XvaValues> values;
    std::optional<qm_::XvaMarketRisks> market, foreign_market;
    std::size_t workers = 0;
    {
        py::gil_scoped_release release;
        // A path's tape is a couple of megabytes: past eight threads they no
        // longer fit the cache together and more threads are slower
        // (blueprint/wp/23-xva.md §14.13).
        qm_::ThreadPool pool;
        workers = (threads > 0 ? threads : std::min<std::size_t>(qm_::available_cpus(), 8)) - 1;
        if (workers > 0)
            pool.start(workers);
        qm_::ThreadPool *p = workers > 0 ? &pool : nullptr;
        risks = two_factor_engine ? two_factor_engine->xva_risks(settings, inputs, p)
                                  : engine.xva_risks(settings, inputs, p);
        // The same estimator without its sensitivities: what the adjoint
        // costs is measured against it.
        qm_::XvaRiskInputs same = inputs;
        same.smoothing_widths = risks->smoothing_widths;
        values = two_factor_engine ? two_factor_engine->xva_values(settings, same, p)
                                   : engine.xva_values(settings, same, p);
        // At a fixed market volatility of the spot, a and σ of the rates
        // move its volatility in the model with them: folded in before the
        // rate model's own inputs are mapped to their quotes.
        for (std::size_t k = 0; k < vol_quotes.size(); ++k)
            qm_::fold_spot_volatility_calibration(*risks, asset_model ? asset_model->asset(k) : *two_factors,
                                                  vol_quotes[k], k);
        market = qm_::xva_market_risks(*risks, model, inputs.counterparty, inputs.own, quotes);
        if (foreign_quotes)
            foreign_market = qm_::xva_foreign_market_risks(*risks, *two_factors, *foreign_quotes);
    }

    py::dict out;
    py::dict adjustments;
    for (const std::size_t o : given)
        adjustments[kXvaOutputNames[o]] = estimate_dict(risks->values[o]);
    out["adjustments"] = adjustments;
    py::dict hw;
    hw["mean_reversion"] = calibration.mean_reversion;
    hw["sigma"] = calibration.sigma;
    out["hull_white"] = hw;

    py::list model_risks;
    for (std::size_t j = 0; j < risks->factors.size(); ++j)
    {
        py::dict d;
        d["label"] = risks->labels[j];
        d["tenor"] = risks->tenors[j];
        d["level"] = risks->levels[j];
        for (const std::size_t o : given)
            d[kXvaOutputNames[o]] = estimate_dict(risks->risk(static_cast<qm_::XvaOutput>(o), j));
        model_risks.append(d);
    }
    out["model_risks"] = model_risks;
    out["swap_rates"] = quote_risks(market->swap_rates, given);
    out["swaption_vols"] = quote_risks(market->swaption_vols, given);
    out["counterparty_spreads"] = quote_risks(market->counterparty_spreads, given);
    out["own_credit"] = quote_risks(market->own_spreads, given);
    out["others"] = quote_risks(market->others, given);
    out["foreign_swap_rates"] = foreign_market ? quote_risks(foreign_market->swap_rates, given) : py::list();
    out["foreign_swaption_vols"] = foreign_market ? quote_risks(foreign_market->swaption_vols, given) : py::list();

    // What the second factor is read on, or estimated: its spot, its market
    // volatility, its curve (a dividend yield, or the foreign zero rates),
    // the foreign rate model and the correlations. Reported as they are,
    // except a foreign curve and rate model whose quotes were given: their
    // risks are to those quotes, above.
    py::list second_factor;
    if (two_factor_engine)
    {
        std::vector<qm_::XvaQuoteRisk> second;
        // The asset each row is about, or the two of a correlation.
        std::vector<std::vector<std::string>> about;
        for (std::size_t j = 0; j < risks->factors.size(); ++j)
        {
            const qm_::XvaRiskFactor factor = risks->factors[j];
            // (A share's yield is not of the foreign curve.)
            if (foreign_market && risks->assets[j][0] == 0 &&
                (factor == qm_::XvaRiskFactor::ForeignZeroRate ||
                 factor == qm_::XvaRiskFactor::ForeignMeanReversion || factor == qm_::XvaRiskFactor::ForeignSigma))
                continue;
            const bool of_the_asset = factor == qm_::XvaRiskFactor::Spot ||
                                      factor == qm_::XvaRiskFactor::SpotVolatility ||
                                      factor == qm_::XvaRiskFactor::ForeignZeroRate ||
                                      factor == qm_::XvaRiskFactor::CorrelationDomesticSpot ||
                                      factor == qm_::XvaRiskFactor::CorrelationOfAssets;
            const bool of_the_currency = factor == qm_::XvaRiskFactor::ForeignMeanReversion ||
                                         factor == qm_::XvaRiskFactor::ForeignSigma ||
                                         factor == qm_::XvaRiskFactor::CorrelationDomesticForeign ||
                                         factor == qm_::XvaRiskFactor::CorrelationForeignSpot;
            // A yield that does not move has no rate model of its own.
            if (!of_the_asset && (!of_the_currency || !two_factors))
                continue;
            second.push_back(qm_::factor_risk(*risks, j));
            about.emplace_back();
            if (asset_model)
                for (const std::size_t k : risks->assets[j])
                    if (about.back().empty() || about.back().back() != asset_names[k])
                        about.back().push_back(asset_names[k]);
        }
        py::list rows = quote_risks(second, given);
        for (std::size_t j = 0; j < about.size(); ++j)
            rows[j]["assets"] = about[j];
        second_factor = rows;
    }
    out["second_factor"] = second_factor;

    out["sa_cva"] = two_factors && !foreign_market
                        ? py::object(py::none())
                        : py::object(sa_cva_dict(*risks, *market, bucket, quality,
                                                 foreign_market ? &*foreign_market : nullptr, foreign_currency, assets,
                                                 cva_hedges));

    out["paths"] = risks->paths;
    out["threads"] = workers + 1;
    out["factors"] = risks->factors.size();
    out["seconds_adjoint"] = risks->seconds + risks->fit_seconds + risks->replay_seconds;
    // The fit once: the second run may find it in the engine.
    out["seconds_valuation"] = values->seconds + risks->fit_seconds;
    out["smoothing_widths"] = risks->smoothing_widths;
    return out;
}

static py::dict estimate_historical_currency_dynamics_impl(const std::vector<qm_::Real> &domestic,
                                                           const std::vector<qm_::Real> &foreign,
                                                           const std::vector<qm_::Real> &spot, qm_::Time dt)
{
    const qm_::HistoricalCurrencyEstimate e = qm_::estimate_historical_currency_dynamics(domestic, foreign, spot, dt);
    const auto rate = [](const qm_::HistoricalRateDynamics &d, bool reverts, qm_::Real a, qm_::Real theta,
                         qm_::Real sigma)
    {
        py::dict out;
        out["mean_reverting"] = reverts;
        out["mean_reversion"] = d.mean_reversion;
        out["long_run_rate"] = d.long_run_rate;
        out["sigma"] = d.sigma;
        out["mean_reversion_std_error"] = a;
        out["long_run_rate_std_error"] = theta;
        out["sigma_std_error"] = sigma;
        return out;
    };
    py::dict out;
    out["domestic"] = rate(e.dynamics.domestic, e.domestic_reverts, e.domestic_mean_reversion_error,
                           e.domestic_long_run_rate_error, e.domestic_sigma_error);
    out["foreign"] = rate(e.dynamics.foreign, e.foreign_reverts, e.foreign_mean_reversion_error,
                          e.foreign_long_run_rate_error, e.foreign_sigma_error);
    out["spot_drift"] = e.dynamics.spot_drift;
    out["spot_drift_std_error"] = e.spot_drift_error;
    out["spot_volatility"] = e.dynamics.spot_volatility;
    out["spot_volatility_std_error"] = e.spot_volatility_error;
    out["correlations"] =
        py::make_tuple(e.dynamics.domestic_foreign, e.dynamics.domestic_spot, e.dynamics.foreign_spot);
    out["observations"] = e.observations;
    return out;
}

static py::dict estimate_historical_rate_dynamics_impl(const std::vector<qm_::Real> &rates, qm_::Time dt)
{
    const qm_::HistoricalRateEstimate e = qm_::estimate_historical_rate_dynamics(rates, dt);
    py::dict out;
    out["mean_reversion"] = e.dynamics.mean_reversion;
    out["long_run_rate"] = e.dynamics.long_run_rate;
    out["sigma"] = e.dynamics.sigma;
    out["half_life"] = e.dynamics.half_life();
    out["mean_reversion_std_error"] = e.mean_reversion_std_error;
    out["long_run_rate_std_error"] = e.long_run_rate_std_error;
    out["sigma_std_error"] = e.sigma_std_error;
    out["observations"] = e.observations;
    return out;
}

void register_xva(py::module_ &m)
{
    m.def("cross_currency_fx_volatility", &cross_currency_fx_volatility_impl,
          py::arg("domestic_hull_white"), py::arg("foreign_hull_white"), py::arg("correlations"),
          py::arg("expiry"), py::arg("market_volatility"), py::arg("expiries") = std::vector<qm_::Time>{},
          "Spot volatility of the two-currency Hull-White model (rates (a, sigma) in each currency, "
          "correlations (domestic-foreign, domestic-fx, foreign-fx)) that gives an FX option of this "
          "expiry its market Black volatility, and the model's Black volatilities at `expiries`.");
    m.def("cross_currency_fx_volatility_curve", &cross_currency_fx_volatility_curve_impl,
          py::arg("domestic_hull_white"), py::arg("foreign_hull_white"), py::arg("correlations"),
          py::arg("market_volatilities"), py::arg("expiries") = std::vector<qm_::Time>{},
          "The same with a volatility constant by period, fitted expiry by expiry to market_volatilities "
          "[(expiry, Black volatility)], by increasing expiry: spot_volatility [(end, volatility)], which "
          "xva_netting_set takes; the quotes fitted, each repriced exactly; left_out [(expiry, volatility, "
          "lowest)], the quotes that would need a negative variance after the expiry before them, with the "
          "lowest volatility each could have had; and the model's Black volatilities at `expiries`. Raises "
          "when no quote can be fitted.");
    m.def("cross_currency_par_basis", &cross_currency_par_basis_impl, py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("hull_white"), py::arg("foreign"), py::arg("trade"),
          "The spread on the foreign leg at which a 'cross_currency_basis_swap' is worth nothing today: "
          "`foreign` and `trade` as xva_netting_set takes them, the trade's foreign_spread being ignored.");
    m.def("xva_netting_set", &xva_netting_set_impl, py::arg("discount_times"), py::arg("discount_factors"),
          py::arg("hull_white"), py::arg("trades"), py::arg("counterparty_hazard"), py::arg("own_hazard"),
          py::arg("lgd_counterparty") = 0.6, py::arg("lgd_own") = 0.6, py::arg("csa") = py::none(),
          py::arg("borrowing_spread") = 0.0, py::arg("lending_spread") = 0.0,
          py::arg("historical") = py::none(), py::arg("paths") = 10000, py::arg("seed") = 42,
          py::arg("pfe_confidence") = 0.95, py::arg("threads") = 0,
          py::arg("initial_margin") = py::none(), py::arg("collateral_spread") = 0.0,
          py::arg("capital") = py::none(), py::arg("wrong_way_b") = 0.0, py::arg("device") = "cpu",
          py::arg("foreign") = py::none(), py::arg("jump_at_default") = py::dict(), py::arg("compensate_jump") = true,
          py::arg("wrong_way_everywhere") = false, py::arg("own_wrong_way_b") = 0.0,
          py::arg("funding_detail") = false, py::arg("wrong_way_rates") = 0.0, py::arg("rate_level_tenor") = 5.0,
          py::arg("historical_currencies") = py::none(),
          "Exposure and CVA / DVA of a netting set of swaps, European and Bermudan swaptions under "
          "Hull-White (a, sigma): trades are dicts (kind 'swap' | 'swaption' | 'bermudan', tenor, "
          "fixed_rate, notional, payer, "
          "quantity, start | expiry, frequencies, cash_settled for a bermudan; or kind 'script' with script, valuation_date, "
          "quantity: a rates-only payoff script); hazard curves are (times, hazards); csa a dict of its "
          "terms or None; historical (a, theta, sigma) adds the risk-measure profiles. initial_margin "
          "(a dict: confidence, im_today, spread, model 'regression' | 'regression_on_simm' | 'simm', "
          "simm_version, one of simm_versions(); simm_rates 'zero' | 'market', what SIMM's delta is a "
          "sensitivity to) "
          "projects the margin both parties post and gives the MVA — by regression, or as ISDA SIMM "
          "from the sensitivities of each path (swaps, European and Bermudan swaptions, scripts; Bermudans, scripts and simm_rates 'market' on the CPU); "
          "collateral_spread (what the CSA pays over the discount rate) the ColVA; capital (a dict: pd, lgd, "
          "sector, investment_grade, large_financial, cost_of_capital, method 'sa_ccr' | "
          "'internal_model') the IRB and BA-CVA capital and the KVA, on an exposure at default "
          "that is SA-CCR's or, with 'internal_model', 1.4 x the Effective EPE of the simulation "
          "(CRE53), the only one a scripted trade has; with it, stressed_hull_white (a, sigma) makes the "
          "capital the larger of the one under the current and the one under this stressed calibration "
          "(CRE53.7), both in capital_comparison, and future_ead 'path_by_path' takes the EAD of a future "
          "date from the state of each path instead of the profile expected today ('expected_profile'). wrong_way_b makes the counterparty's hazard exp(a(t) + b V(t)) "
          "(Hull & White 2012), per unit of currency; cva_independent is then the CVA without it. "
          "wrong_way_rates (c) adds c R(t) to that exponent, R the zero-coupon rate of rate_level_tenor years in the "
          "scenario (the domestic one), per unit of rate: 100 bp more multiply the hazard by exp(0.01 c). "
          "device 'cpu' | 'gpu' | 'auto' is where the paths are valued: the GPU takes swaps, "
          "European and Bermudan swaptions, not scripts; 'auto' falls back to the CPU and says why in "
          "device_note. foreign (a dict: discount_times, discount_factors, hull_white (a, sigma), spot in "
          "domestic units per foreign unit, fx_volatility, correlations (domestic-foreign, domestic-fx, "
          "foreign-fx), currency, domestic_currency; fx_volatility a number, or [(end, volatility)], constant "
          "by period, as a share's volatility below) adds a second currency: trades are then swaps "
          "and swaptions with currency 'domestic' | 'foreign', kind 'fx_forward' (strike, maturity, "
          "notional in foreign currency) and kind 'cross_currency_swap' (maturity, foreign_notional, "
          "domestic_notional, foreign_rate, domestic_rate, frequency, receive_foreign) and kind "
          "'cross_currency_basis_swap', floating for floating (maturity, foreign_notional, domestic_notional, "
          "foreign_spread, frequency, receive_foreign, resets: the domestic notional back at the spot at "
          "each period, foreign_index 'projection' | 'discount'); projection_times and projection_factors: "
          "the curve the foreign index is read on, when it is not the discount curve; everything is "
          "in domestic currency, on the CPU, without SIMM; historical_currencies (a dict: domestic and foreign "
          "(a, theta, sigma), a = 0 for a random walk, spot_drift, spot_volatility, correlations as above) adds the "
          "risk-measure profiles, without a share; risk_note says why they are missing if they could not be computed. "
          "foreign with assets (a list of dicts: name, spot, dividend_yield, volatility, rate_correlation, "
          "index) holds shares instead, each with a known yield and lognormal under the Hull-White rate; "
          "correlations is then the matrix between them (left out with one share). The trades on them are "
          "kind 'asset_option' (asset = the name, strike, expiry, is_call, notional in units, exercise "
          "'european' | 'american' (on the dates of the exposure grid) | 'bermudan' (on exercise_times, "
          "the last one the expiry); the last two valued by regression), 'asset_digital' (asset, strike, "
          "expiry, is_call, cash) and 'asset_script' (asset, script on spot() alone, valuation_date, fixings "
          "{ISO date: [close]} of its past events, and for an option on an average, whose capital SA-CCR then "
          "describes, average {sum, count: the script's variables, strike, is_call, units}), valued by "
          "regression on what the script remembers and read on its own dates; all cash-settled, next to "
          "domestic rate trades. With both the second currency's entries and assets, the netting set holds the trades of "
          "both: correlations is then the currency's, asset_correlations the matrix between the shares, and each "
          "share gives foreign_rate_correlation and fx_correlation. "
          "jump_at_default ({currency or share name: J > -1}) multiplies that spot by 1 + J when the counterparty "
          "defaults, after the last margin call: cva, the trades' shares and exposure_at_default are then with it, "
          "cva_independent and every other figure without; dva is read where the counterparty is alive. The drift "
          "before the default is compensated by -J times the hazard; compensate_jump = False leaves it as it is, "
          "to measure what that is worth. It needs foreign, and wrong_way_b = wrong_way_rates = 0. "
          "wrong_way_everywhere adds wrong_way: every adjustment under that hazard or that jump (the path's own "
          "survival weighs the funding, margin and capital costs; under the jump they are read while the counterparty "
          "is alive); the other figures do not move. own_wrong_way_b, read there alone, makes the bank's own hazard "
          "exp(a - b V). funding_detail adds funding: fca, fba and fva on the collateral called on the day's value, "
          "without the lag of the margin period, and fva_recursive, the FVA of a desk that funds it too. "
          "A cost is negative.");
    m.def("xva_spot_script", &xva_spot_script_impl, py::arg("script"), py::arg("valuation_date"),
          py::arg("fixings") = std::map<std::string, std::vector<double>>{},
          "Whether a payoff script on one share can join xva_netting_set as an 'asset_script': raises with the "
          "reason when it cannot (several underlyings, exercise(), vol(), a past event without a fixing, nothing "
          "left to pay). Returns maturity, payments (the dates it can pay on, simulated and kept) and events "
          "(all its dates to come, those the paths are read on), in years ACT/365F.");
    m.def("xva_share_smile", &xva_share_smile_impl, py::arg("volatility"), py::arg("discount_times"),
          py::arg("discount_factors"), py::arg("hull_white"), py::arg("asset"), py::arg("expiry"),
          "The smile of a share's options of one expiry, as xva_netting_set and xva_sensitivities take it: "
          "`asset` as one of their foreign['assets'], with its volatility in the model, and `volatility` the "
          "market's Black volatility at a strike. Returns quotes [(strike, volatility, skew)], which go to the "
          "asset's `smiles` [(expiry, quotes)], the model's forward, and the strikes low and high between which "
          "they are followed; cut_low and cut_high say that an arbitrage in the quotes stopped them there. Raises "
          "when the quotes are not a smile without arbitrage within two standard deviations.");
    m.def("xva_sensitivities", &xva_sensitivities_impl, py::arg("swap_rates"), py::arg("swaption_vols"),
          py::arg("trades"), py::arg("counterparty_spreads"), py::arg("own_hazard"), py::arg("recovery") = 0.4,
          py::arg("lgd_counterparty") = 0.6, py::arg("lgd_own") = 0.6, py::arg("csa") = py::none(),
          py::arg("borrowing_spread") = 0.0, py::arg("lending_spread") = 0.0, py::arg("paths") = 5000,
          py::arg("seed") = 42, py::arg("threads") = 0, py::arg("sector") = "other",
          py::arg("investment_grade") = false, py::arg("exercise_smoothing") = 0.05,
          py::arg("foreign") = py::none(), py::arg("cva_hedges") = py::dict(),
          py::arg("initial_margin") = py::none(), py::arg("capital") = py::none(),
          py::arg("wrong_way_b") = 0.0, py::arg("wrong_way_everywhere") = false, py::arg("own_wrong_way_b") = 0.0,
          "Sensitivities of CVA, DVA, FCA and FBA of a netting set of swaps, European and Bermudan swaptions "
          "(the last by a regression, which is differentiated) and options on shares to every "
          "market quote, by adjoint differentiation (blueprint/wp/23-xva.md, lot X8). The market is rebuilt "
          "from its quotes: swap_rates [(tenor, par rate)] are bootstrapped into the curve, swaption_vols "
          "[(expiry, tenor, normal vol)] calibrate Hull-White, counterparty_spreads [(tenor, spread)] "
          "bootstrap the counterparty's hazard rates. Returns the adjustments, the risks to the model's "
          "inputs and to each quote with their Monte-Carlo errors, the SA-CVA capital (MAR50) from the "
          "sensitivities of the unilateral CVA, and the time of the adjoint run against one valuation. "
          "foreign (as in xva_netting_set, with market_volatility and volatility_expiry, or "
          "market_volatilities [(expiry, volatility)], instead of the spot's own volatility, which is "
          "calibrated to them, period by period with several) adds a second currency or shares: the "
          "risks of the rate model's inputs are then at a fixed market volatility, second_factor holds "
          "those of the spot, its market volatility, its curve, the foreign rate model and the "
          "correlations (each row names in assets the share or the two shares it is about; next to shares the "
          "exchange rate is one of these names, as 'EUR/USD'). sa_cva then "
          "counts the FX class and the second currency's rates (its currencies), the equity class (its "
          "equities), each asset in the bucket of MAR50.70 it gives as sa_cva_bucket, 1 to 13, 11 (other "
          "sector) by default; dividend yields and correlations have no risk factor in the text. It is "
          "None for a second currency whose quotes are not given. With "
          "swap_rates [(tenor, rate)] and swaption_vols [(expiry, tenor, normal vol)] in foreign, the "
          "quotes its curve and its Hull-White model were built from, foreign_swap_rates and "
          "foreign_swaption_vols replace the foreign zero rates and the foreign rate model's "
          "parameters in second_factor. initial_margin, capital, wrong_way_b, wrong_way_everywhere and "
          "own_wrong_way_b, as in xva_netting_set, add the MVA and the KVA to every row and change the other "
          "adjustments as they do there; others then holds the margin spread, the cost of capital and the "
          "wrong-way parameters. The margin is the regression's alone, the capital has no stressed calibration "
          "and no exposure at default path by path, and SA-CCR takes no Bermudan and no option beside a second "
          "factor.");
    m.def("estimate_historical_currency_dynamics", &estimate_historical_currency_dynamics_impl, py::arg("domestic"),
          py::arg("foreign"), py::arg("spot"), py::arg("dt"),
          "The historical dynamics of two short rates and of the exchange rate (domestic units per foreign unit), "
          "estimated together by maximum likelihood on observations of the same dates every dt years: for each rate "
          "a, theta, sigma with their standard errors, or mean_reverting False (a random walk, a = 0) when the sample "
          "does not measure a reversion; the drift and volatility of the spot; the three correlations.");
    m.def("estimate_historical_rate_dynamics", &estimate_historical_rate_dynamics_impl, py::arg("rates"),
          py::arg("dt"),
          "Maximum-likelihood (a, theta, sigma) of a mean-reverting Gaussian short rate from a series "
          "observed every dt years, with standard errors. Raises when no mean reversion is measurable.");
}
