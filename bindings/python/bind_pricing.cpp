// Python bindings, pricing (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/engines/analytic/multi_asset.hpp"
#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/pricers/adapters/equity_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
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

    /// The volatility swap under BS, and both swaps under Heston (Bates
    /// with a jump intensity) and Merton (#506).
    template <class Input>
    static PricingResult price_realised_variance_impl(InstrumentKind instrument, ModelKind model, const Input &in)
    {
        PricingRequest request{instrument, model, EngineKind::Analytic, PricingInput{in}};
        return default_registry().price(request);
    }

    static ModelKind heston_or_bates(const RealisedVarianceHestonInput &in)
    {
        return in.jump_intensity > 0.0 ? ModelKind::Bates : ModelKind::Heston;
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

static py::dict price_american_vanilla_bs_pde(const quantModeling::AmericanVanillaBSInput &in)
{
    auto res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::PDEFiniteDifference);
    return pricing_result_to_dict(res);
}

static py::dict price_american_vanilla_bs_analytic(const quantModeling::AmericanVanillaBSInput &in)
{
    auto res = quantModeling::price_american_vanilla_impl(in, quantModeling::EngineKind::Analytic);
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
    m.def("price_american_vanilla_bs_pde", &price_american_vanilla_bs_pde,
          "Price American vanilla option under Black-Scholes (PDE with early exercise, TR-BDF2 by default).");
    m.def("price_american_vanilla_bs_trinomial", &price_american_vanilla_bs_trinomial,
          "Price American vanilla option under Black-Scholes (Trinomial tree).");
    m.def("price_american_vanilla_bs_analytic", &price_american_vanilla_bs_analytic,
          "Price American vanilla option under Black-Scholes, continuous exercise (Andersen-Lake-Offengenden "
          "2016, src/engines/analytic/american_alo.cpp; #629).");
    m.def("price_asian_bs_analytic", &price_asian_bs_analytic,
          "Price Asian option under Black-Scholes (analytic): the geometric Asian's closed form; the arithmetic "
          "one is Turnbull-Wakeman's moment-matching approximation on the continuous average, up to 2.6 % high.");
    m.def("price_asian_bs_pde", &price_asian_bs_pde,
          "Price an arithmetic Asian option under Black-Scholes by Vecer's PDE, on the Monte Carlo's fixing dates "
          "(round(252 T)), exact to about 1e-9 relative.");
    m.def("price_future_bs_analytic", &price_future_bs_analytic,
          "Price equity future under Black-Scholes (analytic).");
    m.def("price_zero_coupon_bond_analytic", &price_zero_coupon_bond_analytic,
          "Price zero coupon bond at a flat rate or on a discount curve (analytic); bond_analytics is at the bond's own "
          "yield, compounded once a year (None, and diagnostics says why, when the price has no yield).");
    m.def("price_fixed_rate_bond_analytic", &price_fixed_rate_bond_analytic,
          "Price fixed-rate bond at a flat rate or on a discount curve (analytic); bond_analytics is at the bond's own "
          "yield, compounded coupon_frequency times a year (None, and diagnostics says why, when the price has no "
          "yield).");
    m.def("price_digital_bs_analytic", &price_digital_bs_analytic,
          "Price digital option under Black-Scholes (analytic, Cash-or-Nothing / Asset-or-Nothing).");
    m.def("price_digital_bs_pde", &price_digital_bs_pde,
          "Price digital option under Black-Scholes (PDE, Cash-or-Nothing / Asset-or-Nothing).");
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

    // ── Variance Swap ──────────────────────────────────────────────────────────────
    m.def("price_variance_swap_bs_analytic", [](const quantModeling::VarianceSwapBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_variance_swap_analytic_impl(in)); }, "Price a variance swap under Black-Scholes (analytic); seasoned with realised_sum_sq, last_fixing and annualisation.");
    m.def("price_volatility_swap_bs_analytic", [](const quantModeling::VolatilitySwapBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_realised_variance_impl(
                quantModeling::InstrumentKind::VolatilitySwap, quantModeling::ModelKind::BlackScholes, in)); }, "Price a volatility swap under Black-Scholes (analytic, Laplace transform).");
    m.def("price_variance_swap_heston_analytic", [](const quantModeling::RealisedVarianceHestonInput &in)
          { return pricing_result_to_dict(quantModeling::price_realised_variance_impl(
                quantModeling::InstrumentKind::VarianceSwap, quantModeling::heston_or_bates(in), in)); }, "Price a variance swap under Heston, or Bates with a jump intensity (analytic).");
    m.def("price_volatility_swap_heston_analytic", [](const quantModeling::RealisedVarianceHestonInput &in)
          { return pricing_result_to_dict(quantModeling::price_realised_variance_impl(
                quantModeling::InstrumentKind::VolatilitySwap, quantModeling::heston_or_bates(in), in)); }, "Price a continuously monitored volatility swap under Heston, or Bates (analytic, Laplace transform).");
    m.def("price_variance_swap_merton_analytic", [](const quantModeling::RealisedVarianceMertonInput &in)
          { return pricing_result_to_dict(quantModeling::price_realised_variance_impl(
                quantModeling::InstrumentKind::VarianceSwap, quantModeling::ModelKind::MertonJumpDiffusion, in)); }, "Price a variance swap under Merton's jump-diffusion (analytic).");
    m.def("price_volatility_swap_merton_analytic", [](const quantModeling::RealisedVarianceMertonInput &in)
          { return pricing_result_to_dict(quantModeling::price_realised_variance_impl(
                quantModeling::InstrumentKind::VolatilitySwap, quantModeling::ModelKind::MertonJumpDiffusion, in)); }, "Price a volatility swap under Merton's jump-diffusion (analytic, Laplace transform).");

    // ── FX Forward ─────────────────────────────────────────────────────────────────
    m.def("price_fx_forward_analytic", [](const quantModeling::FXForwardInput &in)
          { return pricing_result_to_dict(quantModeling::price_fx_forward_impl(in)); }, "Price an FX forward (analytic).");

    // ── FX Option ──────────────────────────────────────────────────────────────────
    m.def("price_quanto_bs_analytic", [](const quantModeling::QuantoBSInput &in)
          { return pricing_result_to_dict(quantModeling::price_quanto_impl(in, false)); }, "European quanto option, Black-Scholes with the quanto drift adjustment "
                                                                                           "(Reiner 1992), closed form. rho is the domestic-rate rho.");
    m.def("price_fx_option_analytic", [](const quantModeling::FXOptionInput &in)
          { return pricing_result_to_dict(quantModeling::price_fx_option_impl(in)); }, "Price a European FX option (Garman-Kohlhagen analytic).");

    // ── Commodity Forward ──────────────────────────────────────────────────────────
    m.def("price_commodity_forward_analytic", [](const quantModeling::CommodityForwardInput &in)
          { return pricing_result_to_dict(quantModeling::price_commodity_forward_impl(in)); }, "Price a commodity forward (analytic).");

    // ── Commodity Option ───────────────────────────────────────────────────────────
    m.def("price_commodity_option_analytic", [](const quantModeling::CommodityOptionInput &in)
          { return pricing_result_to_dict(quantModeling::price_commodity_option_impl(in)); }, "Price a European commodity option (Black 76 analytic).");

    // ── Commodity: Schwartz-Smith futures and futures options (#525) ───────────────
    m.def(
        "price_commodity_future_schwartz_smith", [](const quantModeling::SchwartzSmithFutureInput &in)
        {
            using namespace quantModeling;
            return pricing_result_to_dict(default_registry().price(
                PricingRequest{InstrumentKind::CommodityFuture, ModelKind::SchwartzSmith, EngineKind::Analytic, PricingInput{in}})); },
        "Commodity futures under Schwartz-Smith (2000), equation (9): notional x (F_T - strike), undiscounted.");
    m.def(
        "price_commodity_future_option_schwartz_smith",
        [](const quantModeling::SchwartzSmithFutureOptionInput &in, bool monte_carlo)
        {
            using namespace quantModeling;
            return pricing_result_to_dict(default_registry().price(PricingRequest{
                InstrumentKind::CommodityFutureOption, ModelKind::SchwartzSmith,
                monte_carlo ? EngineKind::MonteCarlo : EngineKind::Analytic, PricingInput{in}}));
        },
        py::arg("input"), py::arg("monte_carlo") = false,
        "European option on a commodity futures under Schwartz-Smith (2000): section 3.2's closed form, "
        "or exact simulation of (chi, xi) with monte_carlo=True.");

    // ── Multi-asset closed forms (#502, #606) ─────────────────────────────────────────
    // n lognormal assets at one maturity: forwards F_i, vols, an n x n
    // row-major correlation, prices discounted by `discount`.
    m.def(
        "price_multi_asset_linear_analytic",
        [](const std::vector<double> &forwards, const std::vector<double> &vols, const std::vector<double> &correlation,
           double maturity, double discount, const std::vector<double> &weights, double strike, bool call,
           double relative_tolerance)
        {
            using namespace quantModeling;
            const analytic::QuadraturePrice p = analytic::linear_option(
                analytic::LognormalAssets{forwards, vols, correlation, maturity, discount}, weights, strike, call,
                relative_tolerance);
            py::dict out;
            out["npv"] = p.value;
            out["error_estimate"] = p.error_estimate;
            out["evaluations"] = p.evaluations;
            return out;
        },
        py::arg("forwards"), py::arg("vols"), py::arg("correlation"), py::arg("maturity"), py::arg("discount"),
        py::arg("weights"), py::arg("strike"), py::arg("call") = true, py::arg("relative_tolerance") = 1e-9,
        "Discounted E[(sum w_i S_i(T) - K)^+] (call) or E[(K - sum w_i S_i(T))^+] (put) on correlated lognormal "
        "assets, any weights (baskets, spreads), after Choi 2018: exact in the forward-weighted factor, the "
        "residual factors by Gauss-Hermite refined until three levels agree. Returns npv, error_estimate, "
        "evaluations.");
    m.def("price_exchange_analytic", &quantModeling::analytic::exchange_option, py::arg("forward1"),
          py::arg("forward2"), py::arg("vol1"), py::arg("vol2"), py::arg("rho"), py::arg("maturity"),
          py::arg("discount"), "Margrabe 1978: discounted E[(S_1(T) - S_2(T))^+].");
    m.def(
        "price_min_max_analytic",
        [](const std::vector<double> &forwards, const std::vector<double> &vols, const std::vector<double> &correlation,
           double maturity, double discount, double strike, bool call, bool on_max)
        {
            using namespace quantModeling;
            return analytic::min_max_option(analytic::LognormalAssets{forwards, vols, correlation, maturity, discount},
                                            strike, call, on_max);
        },
        py::arg("forwards"), py::arg("vols"), py::arg("correlation"), py::arg("maturity"), py::arg("discount"),
        py::arg("strike"), py::arg("call") = true, py::arg("on_max") = true,
        "Calls and puts on the min or the max of 1 to 3 correlated lognormal assets: Stulz 1982 at two, Johnson "
        "1987 at three (trivariate normal CDF by Plackett's reduction, Genz 2004). Discounted.");
    m.def("trivariate_normal_cdf", &quantModeling::analytic::trivariate_normal_cdf, py::arg("h1"), py::arg("h2"),
          py::arg("h3"), py::arg("r12"), py::arg("r13"), py::arg("r23"),
          "P(X1 < h1, X2 < h2, X3 < h3), standard normals of a positive definite correlation.");

    // ── SABR calibration ──────────────────────────────────────────────────────────────
}
