// Python bindings, pricing (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/pricers/adapters/equity_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla_lv.hpp"
#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/scripting/model_advice.hpp"

#include <algorithm>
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

namespace py = pybind11;

namespace quantModeling
{

    static PricingResult price_vanilla_impl(const VanillaBSInput &in, bool use_mc)
    {
        const EngineKind engine = use_mc ? EngineKind::MonteCarlo : EngineKind::Analytic;
        PricingRequest request{
            InstrumentKind::EquityVanillaOption,
            ModelKind::BlackScholes,
            engine,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_quanto_impl(const QuantoBSInput &in, bool use_mc)
    {
        PricingRequest request{InstrumentKind::EquityVanillaOption,
                               ModelKind::QuantoBlackScholes,
                               use_mc ? EngineKind::MonteCarlo : EngineKind::Analytic,
                               PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_asian_impl(const AsianBSInput &in, EngineKind engine)
    {
        PricingRequest request{
            InstrumentKind::EquityAsianOption,
            ModelKind::BlackScholes,
            engine,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_zero_coupon_impl(const ZeroCouponBondInput &in)
    {
        PricingRequest request{
            InstrumentKind::ZeroCouponBond,
            ModelKind::FlatRate,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_fixed_rate_impl(const FixedRateBondInput &in)
    {
        PricingRequest request{
            InstrumentKind::FixedRateBond,
            ModelKind::FlatRate,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_american_vanilla_impl(const AmericanVanillaBSInput &in, EngineKind engine)
    {
        PricingRequest request{
            InstrumentKind::EquityAmericanVanillaOption,
            ModelKind::BlackScholes,
            engine,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_vanilla_pde_impl(const VanillaBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityVanillaOption,
            ModelKind::BlackScholes,
            EngineKind::PDEFiniteDifference,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_barrier_impl(const BarrierBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityBarrierOption,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_digital_impl(const DigitalBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityDigitalOption,
            ModelKind::BlackScholes,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_lookback_impl(const LookbackBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityLookbackOption,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_basket_impl(const BasketBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityBasketOption,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_barrier_lv_impl(const BarrierLocalVolInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityBarrierOption,
            ModelKind::DupireLocalVol,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_lookback_lv_impl(const LookbackLocalVolInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityLookbackOption,
            ModelKind::DupireLocalVol,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_asian_lv_impl(const AsianLocalVolInput &in)
    {
        PricingRequest request{
            InstrumentKind::EquityAsianOption,
            ModelKind::DupireLocalVol,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Autocall ────────────────────────────────────────────────────────

    static PricingResult price_autocall_impl(const AutocallBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::Autocall,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Mountain (Himalaya) ─────────────────────────────────────────────

    static PricingResult price_mountain_impl(const MountainBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::Mountain,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Variance Swap ───────────────────────────────────────────────────

    static PricingResult price_variance_swap_analytic_impl(const VarianceSwapBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::VarianceSwap,
            ModelKind::BlackScholes,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    static PricingResult price_variance_swap_mc_impl(const VarianceSwapBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::VarianceSwap,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Volatility Swap ─────────────────────────────────────────────────

    static PricingResult price_volatility_swap_mc_impl(const VolatilitySwapBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::VolatilitySwap,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Dispersion Swap ─────────────────────────────────────────────────

    static PricingResult price_dispersion_mc_impl(const DispersionBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::DispersionSwap,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── FX Forward ──────────────────────────────────────────────────────

    static PricingResult price_fx_forward_impl(const FXForwardInput &in)
    {
        PricingRequest request{
            InstrumentKind::FXForward,
            ModelKind::GarmanKohlhagen,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── FX Option ───────────────────────────────────────────────────────

    static PricingResult price_fx_option_impl(const FXOptionInput &in)
    {
        PricingRequest request{
            InstrumentKind::FXOption,
            ModelKind::GarmanKohlhagen,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Commodity Forward ───────────────────────────────────────────────

    static PricingResult price_commodity_forward_impl(const CommodityForwardInput &in)
    {
        PricingRequest request{
            InstrumentKind::CommodityForward,
            ModelKind::CommodityBlack,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Commodity Option ────────────────────────────────────────────────

    static PricingResult price_commodity_option_impl(const CommodityOptionInput &in)
    {
        PricingRequest request{
            InstrumentKind::CommodityOption,
            ModelKind::CommodityBlack,
            EngineKind::Analytic,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Worst-of Option ─────────────────────────────────────────────────

    static PricingResult price_worst_of_impl(const RainbowBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::WorstOfOption,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

    // ── Best-of Option ──────────────────────────────────────────────────

    static PricingResult price_best_of_impl(const RainbowBSInput &in)
    {
        PricingRequest request{
            InstrumentKind::BestOfOption,
            ModelKind::BlackScholes,
            EngineKind::MonteCarlo,
            PricingInput{in}};
        return default_registry().price(request);
    }

} // namespace quantModeling

static py::dict price_vanilla_bs_analytic(const quantModeling::VanillaBSInput &in)
{
    auto res = quantModeling::price_vanilla_impl(in, false);
    return pricing_result_to_dict(res);
}

static py::dict price_vanilla_bs_mc(const quantModeling::VanillaBSInput &in)
{
    auto res = quantModeling::price_vanilla_impl(in, true);
    return pricing_result_to_dict(res);
}

static py::dict price_vanilla_bs_pde(const quantModeling::VanillaBSInput &in)
{
    auto res = quantModeling::price_vanilla_pde_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_vanilla_bs_binomial(const quantModeling::VanillaBSInput &in)
{
    quantModeling::PricingRequest request{
        quantModeling::InstrumentKind::EquityVanillaOption,
        quantModeling::ModelKind::BlackScholes,
        quantModeling::EngineKind::BinomialTree,
        quantModeling::PricingInput{in}};
    auto res = quantModeling::default_registry().price(request);
    return pricing_result_to_dict(res);
}

static py::dict price_vanilla_bs_trinomial(const quantModeling::VanillaBSInput &in)
{
    quantModeling::PricingRequest request{
        quantModeling::InstrumentKind::EquityVanillaOption,
        quantModeling::ModelKind::BlackScholes,
        quantModeling::EngineKind::TrinomialTree,
        quantModeling::PricingInput{in}};
    auto res = quantModeling::default_registry().price(request);
    return pricing_result_to_dict(res);
}

static py::dict price_american_vanilla_bs_binomial(const quantModeling::AmericanVanillaBSInput &in)
{
    auto res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::BinomialTree);
    return pricing_result_to_dict(res);
}

static py::dict price_american_vanilla_bs_mc(const quantModeling::AmericanVanillaBSInput &in)
{
    quantModeling::PricingResult res;
    {
        py::gil_scoped_release release;
        res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::MonteCarlo);
    }
    return pricing_result_to_dict(res);
}

static py::dict price_american_vanilla_bs_pde(const quantModeling::AmericanVanillaBSInput &in)
{
    auto res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::PDEFiniteDifference);
    return pricing_result_to_dict(res);
}

static py::dict price_american_vanilla_bs_trinomial(const quantModeling::AmericanVanillaBSInput &in)
{
    auto res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::TrinomialTree);
    return pricing_result_to_dict(res);
}

static py::dict price_asian_bs_analytic(const quantModeling::AsianBSInput &in)
{
    auto res = quantModeling::price_asian_impl(in, quantModeling::EngineKind::Analytic);
    return pricing_result_to_dict(res);
}

static py::dict price_asian_bs_mc(const quantModeling::AsianBSInput &in)
{
    auto res = quantModeling::price_asian_impl(in, quantModeling::EngineKind::MonteCarlo);
    return pricing_result_to_dict(res);
}

static py::dict price_asian_bs_pde(const quantModeling::AsianBSInput &in)
{
    auto res = quantModeling::price_asian_impl(in, quantModeling::EngineKind::PDEFiniteDifference);
    return pricing_result_to_dict(res);
}

static py::dict price_future_bs_analytic(const quantModeling::EquityFutureInput &in)
{
    quantModeling::PricingRequest request{
        quantModeling::InstrumentKind::EquityFuture,
        quantModeling::ModelKind::BlackScholes,
        quantModeling::EngineKind::Analytic,
        quantModeling::PricingInput{in}};
    auto res = quantModeling::default_registry().price(request);
    return pricing_result_to_dict(res);
}

static py::dict price_zero_coupon_bond_analytic(const quantModeling::ZeroCouponBondInput &in)
{
    auto res = quantModeling::price_zero_coupon_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_fixed_rate_bond_analytic(const quantModeling::FixedRateBondInput &in)
{
    auto res = quantModeling::price_fixed_rate_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_barrier_bs_mc(const quantModeling::BarrierBSInput &in)
{
    auto res = quantModeling::price_barrier_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_digital_bs_analytic(const quantModeling::DigitalBSInput &in)
{
    auto res = quantModeling::price_digital_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_digital_bs_pde(const quantModeling::DigitalBSInput &in)
{
    quantModeling::PricingRequest request{
        quantModeling::InstrumentKind::EquityDigitalOption,
        quantModeling::ModelKind::BlackScholes,
        quantModeling::EngineKind::PDEFiniteDifference,
        quantModeling::PricingInput{in}};
    auto res = quantModeling::default_registry().price(request);
    return pricing_result_to_dict(res);
}

static py::dict price_lookback_bs_mc(const quantModeling::LookbackBSInput &in)
{
    auto res = quantModeling::price_lookback_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_basket_bs_mc(const quantModeling::BasketBSInput &in)
{
    auto res = quantModeling::price_basket_impl(in);
    return pricing_result_to_dict(res);
}

static py::dict price_local_vol_mc_impl(const quantModeling::LocalVolInput &in)
{
    auto res = quantModeling::price_local_vol_mc(in);
    return pricing_result_to_dict(res);
}

void register_pricing(py::module_ &m)
{
    m.def("price_vanilla_bs_analytic", &price_vanilla_bs_analytic,
          "Price vanilla option under Black-Scholes (analytic).");
    m.def("price_vanilla_bs_mc", &price_vanilla_bs_mc,
          "Price vanilla option under Black-Scholes (Monte Carlo).");
    m.def("price_vanilla_bs_pde", &price_vanilla_bs_pde,
          "Price European vanilla option under Black-Scholes (PDE, blueprint/wp/33-pde.md).");
    m.def("price_vanilla_bs_binomial", &price_vanilla_bs_binomial,
          "Price European vanilla option under Black-Scholes (Binomial tree).");
    m.def("price_vanilla_bs_trinomial", &price_vanilla_bs_trinomial,
          "Price European vanilla option under Black-Scholes (Trinomial tree).");
    m.def("price_american_vanilla_bs_binomial", &price_american_vanilla_bs_binomial,
          "Price American vanilla option under Black-Scholes (Binomial tree).");
    m.def("price_american_vanilla_bs_mc", &price_american_vanilla_bs_mc,
          "Price American vanilla option under Black-Scholes (Monte-Carlo, Longstaff-Schwartz on a script).");
    m.def("price_american_vanilla_bs_pde", &price_american_vanilla_bs_pde,
          "Price American vanilla option under Black-Scholes (PDE with early exercise, TR-BDF2 by default).");
    m.def("price_american_vanilla_bs_trinomial", &price_american_vanilla_bs_trinomial,
          "Price American vanilla option under Black-Scholes (Trinomial tree).");
    m.def("price_asian_bs_analytic", &price_asian_bs_analytic,
          "Price Asian option under Black-Scholes (analytic): the geometric Asian's closed form; the arithmetic "
          "one is Turnbull-Wakeman's moment-matching approximation on the continuous average, up to 2.6 % high.");
    m.def("price_asian_bs_pde", &price_asian_bs_pde,
          "Price an arithmetic Asian option under Black-Scholes by Vecer's PDE, on the Monte Carlo's fixing dates "
          "(round(252 T)), exact to about 1e-9 relative.");
    m.def("price_asian_bs_mc", &price_asian_bs_mc,
          "Price Asian option under Black-Scholes (Monte Carlo).");
    m.def("price_future_bs_analytic", &price_future_bs_analytic,
          "Price equity future under Black-Scholes (analytic).");
    m.def("price_zero_coupon_bond_analytic", &price_zero_coupon_bond_analytic,
          "Price zero coupon bond under flat-rate discounting (analytic).");
    m.def("price_fixed_rate_bond_analytic", &price_fixed_rate_bond_analytic,
          "Price fixed-rate bond under flat-rate discounting (analytic).");
    m.def("price_barrier_bs_mc", &price_barrier_bs_mc,
          "Price barrier option under Black-Scholes (Monte Carlo, all four barrier types).");
    m.def("price_digital_bs_analytic", &price_digital_bs_analytic,
          "Price digital option under Black-Scholes (analytic, Cash-or-Nothing / Asset-or-Nothing).");
    m.def("price_digital_bs_pde", &price_digital_bs_pde,
          "Price digital option under Black-Scholes (PDE, Cash-or-Nothing / Asset-or-Nothing).");
    m.def("price_lookback_bs_mc", &price_lookback_bs_mc,
          "Price lookback option under Black-Scholes (Monte Carlo).");
    m.def("price_basket_bs_mc", &price_basket_bs_mc,
          "Price basket option under correlated multi-asset Black-Scholes (Monte Carlo).");

    m.def("price_pde_local_vol", [](const quantModeling::PdeLocalVolInput &in)
          { return pricing_result_to_dict(quantModeling::price_pde_local_vol(in)); }, "Price a vanilla, digital, American, Bermudan or barrier option with the 1D PDE under local vol on a "
                                                                                      "forward curve (blueprint/wp/33-pde.md P1).");
    m.def("price_pde_stoch_vol", [](const quantModeling::PdeStochVolInput &in)
          { return pricing_result_to_dict(quantModeling::price_pde_stoch_vol(in)); }, "The same products as price_pde_local_vol under Heston, or SLV with a leverage grid: the 2D ADI PDE "
                                                                                      "(blueprint/wp/33-pde.md P3, P4).");
    m.def("price_barrier_bs_analytic", [](const quantModeling::BarrierBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_equity_barrier_bs(in, quantModeling::EngineKind::Analytic)); }, "Barrier option under Black-Scholes: Reiner-Rubinstein (continuous) or the exact quadrature on n_steps dates.");
    m.def("price_barrier_bs_pde", [](const quantModeling::BarrierBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_equity_barrier_bs(in, quantModeling::EngineKind::PDEFiniteDifference)); }, "Barrier option under Black-Scholes, 1D PDE (continuous or on n_steps dates).");

    m.def(
        "pde_local_vol_calls",
        [](double spot, double rate, double dividend, const std::vector<double> &K_grid,
           const std::vector<double> &T_grid, const std::vector<double> &sigma_loc_flat,
           const std::vector<double> &maturities, const std::vector<double> &strikes,
           const std::vector<double> &forward_times, const std::vector<double> &forwards,
           const std::vector<double> &forward_dfs, std::size_t space_steps, std::size_t time_steps)
        {
            using namespace quantModeling;
            const ForwardCurve curve = forward_times.empty()
                                           ? ForwardCurve::flat(spot, rate, dividend)
                                           : ForwardCurve::from_pillars(spot, forward_times, forwards, forward_dfs);
            const GridLocalVol vol(K_grid, T_grid, sigma_loc_flat);
            const pde::LocalVolPdeModel1D model(curve, vol);
            pde::PdeForwardSettings s;
            s.space_intervals = space_steps;
            s.time_steps = time_steps;
            const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, maturities, s);
            py::list calls, mass, fwd;
            for (std::size_t k = 0; k < sol.maturities.size(); ++k)
            {
                calls.append(pde::forward_calls(sol, model, k, strikes));
                mass.append(sol.mass(k));
                fwd.append(sol.forward_ratio(k) * curve.forward(sol.maturities[k]));
            }
            py::dict out;
            out["maturities"] = sol.maturities;
            out["strikes"] = strikes;
            out["calls"] = calls; // undiscounted E[(S_T - K)^+], one list per maturity
            out["mass"] = mass;
            out["forwards"] = fwd;
            return out;
        },
        py::arg("spot"), py::arg("rate"), py::arg("dividend"), py::arg("K_grid"), py::arg("T_grid"),
        py::arg("sigma_loc_flat"), py::arg("maturities"), py::arg("strikes"),
        py::arg("forward_times") = std::vector<double>{}, py::arg("forwards") = std::vector<double>{},
        py::arg("forward_dfs") = std::vector<double>{}, py::arg("space_steps") = 800,
        py::arg("time_steps") = 400,
        "Every call C(K, T) of a local-vol surface from one forward PDE solve (WP 33 P2): undiscounted, "
        "with each maturity's mass and E[S_T] (the forward, to rounding).");

    m.def("price_local_vol_mc", &price_local_vol_mc_impl,
          "Price a European vanilla option under a Dupire local-vol surface (C++ Euler-Maruyama MC).");

    // ── Vol surface calibration ──────────────────────────────────────────────────────
    m.def("price_barrier_lv_mc", [](const quantModeling::BarrierLocalVolInput &in)
          { return pricing_result_to_dict(quantModeling::price_barrier_lv_impl(in)); }, "Price a barrier option under a Dupire local-vol surface (Monte Carlo).");

    // ── LookbackLocalVolInput ────────────────────────────────────────────────────────────
    m.def("price_lookback_lv_mc", [](const quantModeling::LookbackLocalVolInput &in)
          { return pricing_result_to_dict(quantModeling::price_lookback_lv_impl(in)); }, "Price a lookback option under a Dupire local-vol surface (Monte Carlo).");

    // ── AsianLocalVolInput ─────────────────────────────────────────────────────────────────
    m.def("price_asian_lv_mc", [](const quantModeling::AsianLocalVolInput &in)
          { return pricing_result_to_dict(quantModeling::price_asian_lv_impl(in)); }, "Price an Asian option under a Dupire local-vol surface (Monte Carlo).");

    // ── Autocall ───────────────────────────────────────────────────────────────────
    m.def("price_autocall_bs_mc", [](const quantModeling::AutocallBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_autocall_impl(in)); }, "Price an autocallable note under Black-Scholes (Monte Carlo).");

    // ── Mountain (Himalaya) ────────────────────────────────────────────────────────
    m.def("price_mountain_bs_mc", [](const quantModeling::MountainBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_mountain_impl(in)); }, "Price a Himalaya (Mountain) option under multi-asset BS (Monte Carlo).");

    // ── Variance Swap ──────────────────────────────────────────────────────────────
    m.def("price_variance_swap_bs_analytic", [](const quantModeling::VarianceSwapBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_variance_swap_analytic_impl(in)); }, "Price a variance swap under Black-Scholes (analytic).");

    m.def("price_variance_swap_bs_mc", [](const quantModeling::VarianceSwapBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_variance_swap_mc_impl(in)); }, "Price a variance swap under Black-Scholes (Monte Carlo).");

    // ── Volatility Swap ────────────────────────────────────────────────────────────
    m.def("price_volatility_swap_bs_mc", [](const quantModeling::VolatilitySwapBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_volatility_swap_mc_impl(in)); }, "Price a volatility swap under Black-Scholes (Monte Carlo).");

    // ── Dispersion Swap ────────────────────────────────────────────────────────────
    m.def("price_dispersion_bs_mc", [](const quantModeling::DispersionBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_dispersion_mc_impl(in)); }, "Price a dispersion swap under multi-asset BS (Monte Carlo).");

    // ── FX Forward ─────────────────────────────────────────────────────────────────
    m.def("price_fx_forward_analytic", [](const quantModeling::FXForwardInput &in)
          { return pricing_result_to_dict(quantModeling::price_fx_forward_impl(in)); }, "Price an FX forward (analytic).");

    // ── FX Option ──────────────────────────────────────────────────────────────────
    m.def("price_quanto_bs_analytic", [](const quantModeling::QuantoBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_quanto_impl(in, false)); }, "European quanto option, Black-Scholes with the quanto drift adjustment "
                                                                                           "(Reiner 1992), closed form. rho is the domestic-rate rho.");
    m.def("price_quanto_bs_mc", [](const quantModeling::QuantoBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_quanto_impl(in, true)); }, "European quanto option, Black-Scholes with the quanto drift adjustment, "
                                                                                          "Monte Carlo.");

    m.def("price_fx_option_analytic", [](const quantModeling::FXOptionInput &in)
          { return pricing_result_to_dict(quantModeling::price_fx_option_impl(in)); }, "Price a European FX option (Garman-Kohlhagen analytic).");

    // ── Commodity Forward ──────────────────────────────────────────────────────────
    m.def("price_commodity_forward_analytic", [](const quantModeling::CommodityForwardInput &in)
          { return pricing_result_to_dict(quantModeling::price_commodity_forward_impl(in)); }, "Price a commodity forward (analytic).");

    // ── Commodity Option ───────────────────────────────────────────────────────────
    m.def("price_commodity_option_analytic", [](const quantModeling::CommodityOptionInput &in)
          { return pricing_result_to_dict(quantModeling::price_commodity_option_impl(in)); }, "Price a European commodity option (Black 76 analytic).");

    // ── Worst-of Option ────────────────────────────────────────────────────────────
    m.def("price_worst_of_bs_mc", [](const quantModeling::RainbowBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_worst_of_impl(in)); }, "Price a worst-of option under multi-asset BS (Monte Carlo).");

    m.def("price_best_of_bs_mc", [](const quantModeling::RainbowBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_best_of_impl(in)); }, "Price a best-of option under multi-asset BS (Monte Carlo).");

    // ── SABR calibration ──────────────────────────────────────────────────────────────
}
