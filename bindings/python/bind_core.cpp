// Python bindings, core (split from src/module.cpp: one translation unit per
// domain, so that a header change recompiles only the bindings that use it).

#include "common.hpp"

#include "quantModeling/market/raw_vol_surface.hpp"

#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/market/sabr_calibration.hpp"
#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/kernel_log.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/gpu/vanilla_bs.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/market/historical_rate_dynamics.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"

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

#ifndef QM_BUILD_SHA
#define QM_BUILD_SHA "unknown"
#endif

void register_core(py::module_ &m)
{
    m.doc() = "quantModeling C++ bindings (pybind11)";

    m.def(
        "build_sha", []()
        { return std::string(QM_BUILD_SHA); },
        "Git short SHA the native module was built from (blueprint WP 18a "
        "section 5.1) -- read by the API's audit trail so a valuation can be "
        "traced to the exact lib_build that produced it.");

    // The library refuses the inputs themselves: the same call would be refused
    // again. Any other RuntimeError may be a passing fault (a thread or memory
    // the machine could not give), so only this one may be remembered (#846).
    // Registered before the GPU's: the last translator registered runs first.
    py::register_exception<quantModeling::InvalidInput>(m, "InvalidInput", PyExc_RuntimeError);
    // Issue #846: a calibration stopped by its `cancel` argument. Not a
    // RuntimeError: a stop is not a refusal of the surface.
    py::register_exception<quantModeling::calibration::CalibrationStopped>(m, "CalibrationStopped", PyExc_Exception);
    // Issue #981: the same for a script's simulation.
    py::register_exception<quantModeling::SimulationStopped>(m, "SimulationStopped", PyExc_Exception);

    // Issue #747: price_script(preintegration=True) on what it does not cover;
    // the caller then smooths the thresholds.
    py::register_exception<quantModeling::PreintegrationRefused>(m, "PreintegrationRefused", PyExc_RuntimeError);

    // ── GPU backend (blueprint/wp/19-gpu.md §8) ──
    const auto gpu_unavailable =
        py::register_exception<quantModeling::gpu::GpuUnavailable>(m, "GpuUnavailable", PyExc_RuntimeError);
    // Issue #626: a GPU script run of a compile request, its kernel compiled
    // and nothing launched (a GpuUnavailable: the CPU took that run).
    py::register_exception<quantModeling::gpu::KernelCompiledForRequest>(m, "KernelCompiledForRequest",
                                                                         gpu_unavailable.ptr());
    // Issue #560: a GPU script run of a compile-only process, its kernels
    // compiled into the kernel cache and nothing launched.
    py::register_exception<quantModeling::gpu::KernelsCompiledOnly>(m, "KernelsCompiledOnly", PyExc_RuntimeError);
    m.def("gpu_compile_only_arch", &quantModeling::gpu::compile_only_arch,
          "The architecture this process compiles GPU script kernels for without running them "
          "(QM_KERNEL_COMPILE_ONLY, e.g. 70); 0 when it runs them.");
    // Issue #626: the kernels a pricing compiled, read or found, by thread.
    m.def("begin_kernel_log", &quantModeling::gpu::begin_kernel_log, py::arg("compile_only") = false,
          "Opens a kernel log on the calling thread: the GPU script kernels the next calls compile, read "
          "from the disk cache or find loaded are recorded until end_kernel_log(). compile_only=True: the "
          "GPU script runs compile their kernels and launch nothing (KernelCompiledForRequest, which "
          "device 'auto' takes for a reason to run that part on the CPU).");
    m.def(
        "end_kernel_log",
        []()
        {
            using quantModeling::gpu::KernelKind;
            using quantModeling::gpu::KernelOutcome;
            py::list out;
            for (const auto &e : quantModeling::gpu::end_kernel_log())
            {
                py::dict d;
                d["kind"] = e.kind == KernelKind::Tangent   ? "tangent"
                            : e.kind == KernelKind::Adjoint ? "adjoint"
                            : e.kind == KernelKind::Vibrato ? "vibrato"
                                                            : "price";
                d["outcome"] = e.outcome == KernelOutcome::Compiled        ? "compiled"
                               : e.outcome == KernelOutcome::ReadFromCache ? "read_from_cache"
                               : e.outcome == KernelOutcome::InMemory      ? "in_memory"
                                                                           : "interpreted";
                d["ms"] = e.ms;
                d["why"] = e.why;
                out.append(d);
            }
            return out;
        },
        "Closes the calling thread's kernel log: a list of {kind, outcome, ms, why}, in the order the runs "
        "asked for them.");

    py::enum_<quantModeling::ComputeDevice>(m, "ComputeDevice")
        .value("Cpu", quantModeling::ComputeDevice::Cpu)
        .value("Gpu", quantModeling::ComputeDevice::Gpu)
        .value("Auto", quantModeling::ComputeDevice::Auto);

    py::enum_<quantModeling::TreeMethod>(m, "TreeMethod")
        .value("CRR", quantModeling::TreeMethod::CRR)
        .value("LeisenReimer", quantModeling::TreeMethod::LeisenReimer)
        .value("BBSR", quantModeling::TreeMethod::BBSR);

    py::enum_<quantModeling::RngKind>(m, "RngKind")
        .value("Pcg32", quantModeling::RngKind::Pcg32)
        .value("Philox", quantModeling::RngKind::Philox);

    m.def("gpu_compiled", &quantModeling::gpu::compiled_with_cuda,
          "True when the native module was built with the CUDA backend.");
    m.def(
        "gpu_devices", []()
        {
            std::vector<std::string> names;
            for (int d = 0; d < quantModeling::gpu::device_count(); ++d)
                names.push_back(quantModeling::gpu::device_name(d));
            return names; },
        "Names of the usable CUDA devices (empty on a CPU-only build or host).");
    m.def("gpu_trim_idle_pools", &quantModeling::gpu::trim_idle_pools, py::arg("keep_bytes"),
          py::call_guard<py::gil_scoped_release>(),
          "Release what the GPU memory pools hold beyond keep_bytes and no "
          "allocation uses; returns the bytes released (0 without a GPU).");
    m.def("gpu_warm_up", &quantModeling::gpu::warm_up, py::arg("device") = 0,
          py::call_guard<py::gil_scoped_release>(),
          "Create the CUDA context and load the kernels, so that the first "
          "priced request is not charged for them.");

    m.def(
        "rebuild_script_kernels",
        [](int device, int max_age_days)
        {
            quantModeling::gpu::ScriptKernelsRebuilt r;
            {
                py::gil_scoped_release release;
                r = quantModeling::gpu::rebuild_script_kernels(device, max_age_days);
            }
            py::dict d;
            d["current"] = r.current;
            d["rebuilt"] = r.rebuilt;
            d["failed"] = r.failed;
            d["dropped"] = r.dropped;
            d["directory"] = quantModeling::gpu::script_kernel_cache_dir();
            return d;
        },
        py::arg("device") = 0, py::arg("max_age_days") = -1,
        "Compile again, for this build, the script kernels the cache on disk holds from an older "
        "build (QM_KERNEL_CACHE_DIR), last used first; those unused for max_age_days are removed "
        "instead (negative: no limit): {current, rebuilt, failed, dropped, directory}.");

    py::enum_<quantModeling::AsianAverageType>(m, "AsianAverageType")
        .value("Arithmetic", quantModeling::AsianAverageType::Arithmetic)
        .value("Geometric", quantModeling::AsianAverageType::Geometric);

    py::enum_<quantModeling::BarrierType>(m, "BarrierType")
        .value("UpAndIn", quantModeling::BarrierType::UpAndIn)
        .value("UpAndOut", quantModeling::BarrierType::UpAndOut)
        .value("DownAndIn", quantModeling::BarrierType::DownAndIn)
        .value("DownAndOut", quantModeling::BarrierType::DownAndOut);

    py::enum_<quantModeling::DigitalPayoffType>(m, "DigitalPayoffType")
        .value("CashOrNothing", quantModeling::DigitalPayoffType::CashOrNothing)
        .value("AssetOrNothing", quantModeling::DigitalPayoffType::AssetOrNothing);

    py::class_<quantModeling::VanillaBSInput>(m, "VanillaBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::VanillaBSInput::spot)
        .def_readwrite("strike", &quantModeling::VanillaBSInput::strike)
        .def_readwrite("maturity", &quantModeling::VanillaBSInput::maturity)
        .def_readwrite("rate", &quantModeling::VanillaBSInput::rate)
        .def_readwrite("dividend", &quantModeling::VanillaBSInput::dividend)
        .def_readwrite("vol", &quantModeling::VanillaBSInput::vol)
        .def_readwrite("is_call", &quantModeling::VanillaBSInput::is_call)
        .def_readwrite("n_paths", &quantModeling::VanillaBSInput::n_paths)
        .def_readwrite("seed", &quantModeling::VanillaBSInput::seed)
        .def_readwrite("mc_epsilon", &quantModeling::VanillaBSInput::mc_epsilon)
        .def_readwrite("tree_steps", &quantModeling::VanillaBSInput::tree_steps)
        .def_readwrite("tree_method", &quantModeling::VanillaBSInput::tree_method)
        .def_readwrite("pde_space_steps", &quantModeling::VanillaBSInput::pde_space_steps)
        .def_readwrite("pde_time_steps", &quantModeling::VanillaBSInput::pde_time_steps)
        .def_readwrite("device", &quantModeling::VanillaBSInput::device)
        .def_readwrite("rng", &quantModeling::VanillaBSInput::rng);

    py::class_<quantModeling::AmericanVanillaBSInput>(m, "AmericanVanillaBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::AmericanVanillaBSInput::spot)
        .def_readwrite("strike", &quantModeling::AmericanVanillaBSInput::strike)
        .def_readwrite("maturity", &quantModeling::AmericanVanillaBSInput::maturity)
        .def_readwrite("rate", &quantModeling::AmericanVanillaBSInput::rate)
        .def_readwrite("dividend", &quantModeling::AmericanVanillaBSInput::dividend)
        .def_readwrite("vol", &quantModeling::AmericanVanillaBSInput::vol)
        .def_readwrite("is_call", &quantModeling::AmericanVanillaBSInput::is_call)
        .def_readwrite("tree_steps", &quantModeling::AmericanVanillaBSInput::tree_steps)
        .def_readwrite("tree_method", &quantModeling::AmericanVanillaBSInput::tree_method)
        .def_readwrite("pde_space_steps", &quantModeling::AmericanVanillaBSInput::pde_space_steps)
        .def_readwrite("pde_time_steps", &quantModeling::AmericanVanillaBSInput::pde_time_steps);

    py::class_<quantModeling::AsianBSInput>(m, "AsianBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::AsianBSInput::spot)
        .def_readwrite("strike", &quantModeling::AsianBSInput::strike)
        .def_readwrite("maturity", &quantModeling::AsianBSInput::maturity)
        .def_readwrite("rate", &quantModeling::AsianBSInput::rate)
        .def_readwrite("dividend", &quantModeling::AsianBSInput::dividend)
        .def_readwrite("vol", &quantModeling::AsianBSInput::vol)
        .def_readwrite("is_call", &quantModeling::AsianBSInput::is_call)
        .def_readwrite("average_type", &quantModeling::AsianBSInput::average_type)
        .def_readwrite("compute_greeks", &quantModeling::AsianBSInput::compute_greeks);

    py::class_<quantModeling::BarrierBSInput>(m, "BarrierBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::BarrierBSInput::spot)
        .def_readwrite("strike", &quantModeling::BarrierBSInput::strike)
        .def_readwrite("maturity", &quantModeling::BarrierBSInput::maturity)
        .def_readwrite("rate", &quantModeling::BarrierBSInput::rate)
        .def_readwrite("dividend", &quantModeling::BarrierBSInput::dividend)
        .def_readwrite("vol", &quantModeling::BarrierBSInput::vol)
        .def_readwrite("is_call", &quantModeling::BarrierBSInput::is_call)
        .def_readwrite("barrier_type", &quantModeling::BarrierBSInput::barrier_type)
        .def_readwrite("barrier_level", &quantModeling::BarrierBSInput::barrier_level)
        .def_readwrite("rebate", &quantModeling::BarrierBSInput::rebate)
        .def_readwrite("n_steps", &quantModeling::BarrierBSInput::n_steps)
        .def_readwrite("brownian_bridge", &quantModeling::BarrierBSInput::brownian_bridge)
        .def_readwrite("compute_greeks", &quantModeling::BarrierBSInput::compute_greeks)
        .def_readwrite("pde_space_steps", &quantModeling::BarrierBSInput::pde_space_steps)
        .def_readwrite("pde_time_steps", &quantModeling::BarrierBSInput::pde_time_steps);

    py::class_<quantModeling::DigitalBSInput>(m, "DigitalBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::DigitalBSInput::spot)
        .def_readwrite("strike", &quantModeling::DigitalBSInput::strike)
        .def_readwrite("maturity", &quantModeling::DigitalBSInput::maturity)
        .def_readwrite("rate", &quantModeling::DigitalBSInput::rate)
        .def_readwrite("dividend", &quantModeling::DigitalBSInput::dividend)
        .def_readwrite("vol", &quantModeling::DigitalBSInput::vol)
        .def_readwrite("is_call", &quantModeling::DigitalBSInput::is_call)
        .def_readwrite("payoff_type", &quantModeling::DigitalBSInput::payoff_type)
        .def_readwrite("cash_amount", &quantModeling::DigitalBSInput::cash_amount)
        .def_readwrite("pde_space_steps", &quantModeling::DigitalBSInput::pde_space_steps)
        .def_readwrite("pde_time_steps", &quantModeling::DigitalBSInput::pde_time_steps);
    py::class_<quantModeling::EquityFutureInput>(m, "EquityFutureInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::EquityFutureInput::spot)
        .def_readwrite("strike", &quantModeling::EquityFutureInput::strike)
        .def_readwrite("maturity", &quantModeling::EquityFutureInput::maturity)
        .def_readwrite("rate", &quantModeling::EquityFutureInput::rate)
        .def_readwrite("dividend", &quantModeling::EquityFutureInput::dividend)
        .def_readwrite("notional", &quantModeling::EquityFutureInput::notional);

    py::class_<quantModeling::ZeroCouponBondInput>(m, "ZeroCouponBondInput")
        .def(py::init<>())
        .def_readwrite("maturity", &quantModeling::ZeroCouponBondInput::maturity)
        .def_readwrite("rate", &quantModeling::ZeroCouponBondInput::rate)
        .def_readwrite("notional", &quantModeling::ZeroCouponBondInput::notional)
        .def_readwrite("discount_times", &quantModeling::ZeroCouponBondInput::discount_times)
        .def_readwrite("discount_factors", &quantModeling::ZeroCouponBondInput::discount_factors);

    py::class_<quantModeling::FixedRateBondInput>(m, "FixedRateBondInput")
        .def(py::init<>())
        .def_readwrite("maturity", &quantModeling::FixedRateBondInput::maturity)
        .def_readwrite("rate", &quantModeling::FixedRateBondInput::rate)
        .def_readwrite("coupon_rate", &quantModeling::FixedRateBondInput::coupon_rate)
        .def_readwrite("coupon_frequency", &quantModeling::FixedRateBondInput::coupon_frequency)
        .def_readwrite("notional", &quantModeling::FixedRateBondInput::notional)
        .def_readwrite("discount_times", &quantModeling::FixedRateBondInput::discount_times)
        .def_readwrite("discount_factors", &quantModeling::FixedRateBondInput::discount_factors);
    // The 1D PDE under local vol on a forward curve (WP 33 P1). The surface's
    // grid is flattened as LocalVolInput's; scheme is "auto", "cn" or "trbdf2".
    using quantModeling::PdeLocalVolInput;
    py::class_<PdeLocalVolInput>(m, "PdeLocalVolInput")
        .def(py::init<>())
        .def_readwrite("spot", &PdeLocalVolInput::spot)
        .def_readwrite("rate", &PdeLocalVolInput::rate)
        .def_readwrite("dividend", &PdeLocalVolInput::dividend)
        .def_readwrite("forward_times", &PdeLocalVolInput::forward_times)
        .def_readwrite("forwards", &PdeLocalVolInput::forwards)
        .def_readwrite("forward_dfs", &PdeLocalVolInput::forward_dfs)
        .def_property(
            "K_grid", [](const PdeLocalVolInput &in)
            { return in.surface.K_grid; },
            [](PdeLocalVolInput &in, std::vector<double> v)
            { in.surface.K_grid = std::move(v); })
        .def_property(
            "T_grid", [](const PdeLocalVolInput &in)
            { return in.surface.T_grid; },
            [](PdeLocalVolInput &in, std::vector<double> v)
            { in.surface.T_grid = std::move(v); })
        .def_property(
            "sigma_loc_flat", [](const PdeLocalVolInput &in)
            { return in.surface.sigma_loc_flat; },
            [](PdeLocalVolInput &in, std::vector<double> v)
            { in.surface.sigma_loc_flat = std::move(v); })
        .def_readwrite("vol", &PdeLocalVolInput::vol)
        .def_readwrite("is_call", &PdeLocalVolInput::is_call)
        .def_readwrite("strike", &PdeLocalVolInput::strike)
        .def_readwrite("maturity", &PdeLocalVolInput::maturity)
        .def_readwrite("digital", &PdeLocalVolInput::digital)
        .def_readwrite("fixed_payout", &PdeLocalVolInput::fixed_payout)
        .def_readwrite("cash", &PdeLocalVolInput::cash)
        .def_readwrite("notional", &PdeLocalVolInput::notional)
        .def_readwrite("exercise", &PdeLocalVolInput::exercise)
        .def_readwrite("exercise_dates", &PdeLocalVolInput::exercise_dates)
        .def_readwrite("lower_barrier", &PdeLocalVolInput::lower_barrier)
        .def_readwrite("upper_barrier", &PdeLocalVolInput::upper_barrier)
        .def_readwrite("rebate", &PdeLocalVolInput::rebate)
        .def_readwrite("knock_in", &PdeLocalVolInput::knock_in)
        .def_readwrite("monitoring_dates", &PdeLocalVolInput::monitoring_dates)
        .def_readwrite("space_steps", &PdeLocalVolInput::space_steps)
        .def_readwrite("time_steps", &PdeLocalVolInput::time_steps)
        .def_property(
            "scheme",
            [](const PdeLocalVolInput &in)
            {
                return std::string(in.scheme == quantModeling::PdeScheme::TrBdf2                   ? "trbdf2"
                                   : in.scheme == quantModeling::PdeScheme::CrankNicolsonRannacher ? "cn"
                                                                                                   : "auto");
            },
            [](PdeLocalVolInput &in, const std::string &s)
            {
                if (s == "auto")
                    in.scheme = quantModeling::PdeScheme::Auto;
                else if (s == "cn")
                    in.scheme = quantModeling::PdeScheme::CrankNicolsonRannacher;
                else if (s == "trbdf2")
                    in.scheme = quantModeling::PdeScheme::TrBdf2;
                else
                    throw std::invalid_argument("scheme is 'auto', 'cn' or 'trbdf2'");
            })
        .def_readwrite("compute_greeks", &PdeLocalVolInput::compute_greeks)
        .def_readwrite("risk_report", &PdeLocalVolInput::risk_report)
        .def_readwrite("cash_dividend_times", &PdeLocalVolInput::cash_dividend_times)
        .def_readwrite("cash_dividend_amounts", &PdeLocalVolInput::cash_dividend_amounts);

    // The same product under Heston or SLV, for the 2D PDE (WP 33 P3, P4).
    using quantModeling::PdeStochVolInput;
    py::class_<PdeStochVolInput>(m, "PdeStochVolInput")
        .def(py::init<>())
        .def_readwrite("product", &PdeStochVolInput::product)
        .def_readwrite("v0", &PdeStochVolInput::v0)
        .def_readwrite("kappa", &PdeStochVolInput::kappa)
        .def_readwrite("theta", &PdeStochVolInput::theta)
        .def_readwrite("xi", &PdeStochVolInput::xi)
        .def_readwrite("rho", &PdeStochVolInput::rho)
        .def_readwrite("lev_K_grid", &PdeStochVolInput::lev_K_grid)
        .def_readwrite("lev_T_grid", &PdeStochVolInput::lev_T_grid)
        .def_readwrite("leverage_flat", &PdeStochVolInput::leverage_flat)
        .def_readwrite("x_steps", &PdeStochVolInput::x_steps)
        .def_readwrite("v_steps", &PdeStochVolInput::v_steps)
        .def_readwrite("t_steps", &PdeStochVolInput::t_steps);

    py::class_<quantModeling::RawOptionQuote>(m, "RawOptionQuote")
        .def(py::init<>())
        .def_readwrite("strike", &quantModeling::RawOptionQuote::strike)
        .def_readwrite("ttm", &quantModeling::RawOptionQuote::ttm)
        .def_readwrite("is_call", &quantModeling::RawOptionQuote::is_call)
        .def_readwrite("bid", &quantModeling::RawOptionQuote::bid)
        .def_readwrite("ask", &quantModeling::RawOptionQuote::ask)
        .def_readwrite("last", &quantModeling::RawOptionQuote::last)
        .def_readwrite("volume", &quantModeling::RawOptionQuote::volume)
        .def_readwrite("open_interest", &quantModeling::RawOptionQuote::open_interest)
        .def_readwrite("implied_vol", &quantModeling::RawOptionQuote::implied_vol)
        .def_readwrite("has_iv", &quantModeling::RawOptionQuote::has_iv)
        .def_readwrite("forward", &quantModeling::RawOptionQuote::forward)
        .def_readwrite("discount", &quantModeling::RawOptionQuote::discount);

    py::class_<quantModeling::CleaningParams>(m, "CleaningParams")
        .def(py::init<>())
        .def_readwrite("min_open_interest", &quantModeling::CleaningParams::min_open_interest)
        .def_readwrite("min_bid", &quantModeling::CleaningParams::min_bid)
        .def_readwrite("max_spread_ratio", &quantModeling::CleaningParams::max_spread_ratio)
        .def_readwrite("min_moneyness", &quantModeling::CleaningParams::min_moneyness)
        .def_readwrite("max_moneyness", &quantModeling::CleaningParams::max_moneyness)
        .def_readwrite("oi_coverage_threshold", &quantModeling::CleaningParams::oi_coverage_threshold)
        .def_readwrite("min_plausible_iv", &quantModeling::CleaningParams::min_plausible_iv)
        .def_readwrite("max_plausible_iv", &quantModeling::CleaningParams::max_plausible_iv)
        .def_readwrite("ingestion_cleaned", &quantModeling::CleaningParams::ingestion_cleaned)
        .def_readwrite("max_abs_log_moneyness", &quantModeling::CleaningParams::max_abs_log_moneyness);

    m.def("bachelier_implied_vol", &quantModeling::bachelier_implied_vol, py::arg("payer"), py::arg("price"),
          py::arg("forward"), py::arg("strike"), py::arg("expiry"), py::arg("annuity"),
          "Normal (Bachelier) implied vol of a swaption price on (forward, annuity); NaN when "
          "the price is at or below intrinsic.");
    m.def("estimate_historical_volatility", &quantModeling::estimate_historical_volatility, py::arg("rates"),
          py::arg("dt"), "Absolute volatility of a rate series, sd of its changes per sqrt(year).");
    py::class_<quantModeling::LocalVolSurface>(m, "LocalVolSurface")
        .def(py::init<>())
        .def_readwrite("K_grid", &quantModeling::LocalVolSurface::K_grid)
        .def_readwrite("T_grid", &quantModeling::LocalVolSurface::T_grid)
        .def_readwrite("sigma_loc_flat", &quantModeling::LocalVolSurface::sigma_loc_flat);
    py::class_<quantModeling::VarianceSwapBSInput>(m, "VarianceSwapBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::VarianceSwapBSInput::spot)
        .def_readwrite("rate", &quantModeling::VarianceSwapBSInput::rate)
        .def_readwrite("dividend", &quantModeling::VarianceSwapBSInput::dividend)
        .def_readwrite("vol", &quantModeling::VarianceSwapBSInput::vol)
        .def_readwrite("maturity", &quantModeling::VarianceSwapBSInput::maturity)
        .def_readwrite("strike_var", &quantModeling::VarianceSwapBSInput::strike_var)
        .def_readwrite("notional", &quantModeling::VarianceSwapBSInput::notional)
        .def_readwrite("observation_dates", &quantModeling::VarianceSwapBSInput::observation_dates)
        .def_readwrite("realised_sum_sq", &quantModeling::VarianceSwapBSInput::realised_sum_sq)
        .def_readwrite("last_fixing", &quantModeling::VarianceSwapBSInput::last_fixing)
        .def_readwrite("annualisation", &quantModeling::VarianceSwapBSInput::annualisation);
    py::class_<quantModeling::VolatilitySwapBSInput>(m, "VolatilitySwapBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::VolatilitySwapBSInput::spot)
        .def_readwrite("rate", &quantModeling::VolatilitySwapBSInput::rate)
        .def_readwrite("dividend", &quantModeling::VolatilitySwapBSInput::dividend)
        .def_readwrite("vol", &quantModeling::VolatilitySwapBSInput::vol)
        .def_readwrite("maturity", &quantModeling::VolatilitySwapBSInput::maturity)
        .def_readwrite("strike_vol", &quantModeling::VolatilitySwapBSInput::strike_vol)
        .def_readwrite("notional", &quantModeling::VolatilitySwapBSInput::notional)
        .def_readwrite("observation_dates", &quantModeling::VolatilitySwapBSInput::observation_dates)
        .def_readwrite("realised_sum_sq", &quantModeling::VolatilitySwapBSInput::realised_sum_sq)
        .def_readwrite("last_fixing", &quantModeling::VolatilitySwapBSInput::last_fixing)
        .def_readwrite("annualisation", &quantModeling::VolatilitySwapBSInput::annualisation);
    // Heston's five parameters as attributes of the input (HestonParams has
    // no Python class of its own).
    using RVHeston = quantModeling::RealisedVarianceHestonInput;
    py::class_<RVHeston>(m, "RealisedVarianceHestonInput")
        .def(py::init<>())
        .def_readwrite("spot", &RVHeston::spot)
        .def_readwrite("rate", &RVHeston::rate)
        .def_readwrite("dividend", &RVHeston::dividend)
        .def_property(
            "v0", [](const RVHeston &in)
            { return in.heston.v0; }, [](RVHeston &in, double v)
            { in.heston.v0 = v; })
        .def_property(
            "kappa", [](const RVHeston &in)
            { return in.heston.kappa; },
            [](RVHeston &in, double v)
            { in.heston.kappa = v; })
        .def_property(
            "theta", [](const RVHeston &in)
            { return in.heston.theta; },
            [](RVHeston &in, double v)
            { in.heston.theta = v; })
        .def_property(
            "xi", [](const RVHeston &in)
            { return in.heston.xi; }, [](RVHeston &in, double v)
            { in.heston.xi = v; })
        .def_property(
            "rho", [](const RVHeston &in)
            { return in.heston.rho; }, [](RVHeston &in, double v)
            { in.heston.rho = v; })
        .def_readwrite("jump_intensity", &RVHeston::jump_intensity)
        .def_readwrite("jump_mean", &RVHeston::jump_mean)
        .def_readwrite("jump_vol", &RVHeston::jump_vol)
        .def_readwrite("maturity", &RVHeston::maturity)
        .def_readwrite("strike", &RVHeston::strike)
        .def_readwrite("notional", &RVHeston::notional)
        .def_readwrite("observation_dates", &RVHeston::observation_dates)
        .def_readwrite("realised_sum_sq", &RVHeston::realised_sum_sq)
        .def_readwrite("last_fixing", &RVHeston::last_fixing)
        .def_readwrite("annualisation", &RVHeston::annualisation);
    using RVMerton = quantModeling::RealisedVarianceMertonInput;
    py::class_<RVMerton>(m, "RealisedVarianceMertonInput")
        .def(py::init<>())
        .def_readwrite("spot", &RVMerton::spot)
        .def_readwrite("rate", &RVMerton::rate)
        .def_readwrite("dividend", &RVMerton::dividend)
        .def_readwrite("vol", &RVMerton::vol)
        .def_readwrite("jump_intensity", &RVMerton::jump_intensity)
        .def_readwrite("jump_mean", &RVMerton::jump_mean)
        .def_readwrite("jump_vol", &RVMerton::jump_vol)
        .def_readwrite("maturity", &RVMerton::maturity)
        .def_readwrite("strike", &RVMerton::strike)
        .def_readwrite("notional", &RVMerton::notional)
        .def_readwrite("observation_dates", &RVMerton::observation_dates)
        .def_readwrite("realised_sum_sq", &RVMerton::realised_sum_sq)
        .def_readwrite("last_fixing", &RVMerton::last_fixing)
        .def_readwrite("annualisation", &RVMerton::annualisation);
    py::class_<quantModeling::FXForwardInput>(m, "FXForwardInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::FXForwardInput::spot)
        .def_readwrite("rate_domestic", &quantModeling::FXForwardInput::rate_domestic)
        .def_readwrite("rate_foreign", &quantModeling::FXForwardInput::rate_foreign)
        .def_readwrite("vol", &quantModeling::FXForwardInput::vol)
        .def_readwrite("strike", &quantModeling::FXForwardInput::strike)
        .def_readwrite("maturity", &quantModeling::FXForwardInput::maturity)
        .def_readwrite("notional", &quantModeling::FXForwardInput::notional);

    py::class_<quantModeling::QuantoBSInput>(m, "QuantoBSInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::QuantoBSInput::spot)
        .def_readwrite("strike", &quantModeling::QuantoBSInput::strike)
        .def_readwrite("maturity", &quantModeling::QuantoBSInput::maturity)
        .def_readwrite("rate_domestic", &quantModeling::QuantoBSInput::rate_domestic)
        .def_readwrite("rate_foreign", &quantModeling::QuantoBSInput::rate_foreign)
        .def_readwrite("dividend", &quantModeling::QuantoBSInput::dividend)
        .def_readwrite("vol", &quantModeling::QuantoBSInput::vol)
        .def_readwrite("fx_vol", &quantModeling::QuantoBSInput::fx_vol)
        .def_readwrite("correlation", &quantModeling::QuantoBSInput::correlation)
        .def_readwrite("fx_rate", &quantModeling::QuantoBSInput::fx_rate)
        .def_readwrite("is_call", &quantModeling::QuantoBSInput::is_call);

    py::class_<quantModeling::FXOptionInput>(m, "FXOptionInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::FXOptionInput::spot)
        .def_readwrite("rate_domestic", &quantModeling::FXOptionInput::rate_domestic)
        .def_readwrite("rate_foreign", &quantModeling::FXOptionInput::rate_foreign)
        .def_readwrite("vol", &quantModeling::FXOptionInput::vol)
        .def_readwrite("strike", &quantModeling::FXOptionInput::strike)
        .def_readwrite("maturity", &quantModeling::FXOptionInput::maturity)
        .def_readwrite("is_call", &quantModeling::FXOptionInput::is_call)
        .def_readwrite("notional", &quantModeling::FXOptionInput::notional);

    py::class_<quantModeling::CommodityForwardInput>(m, "CommodityForwardInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::CommodityForwardInput::spot)
        .def_readwrite("rate", &quantModeling::CommodityForwardInput::rate)
        .def_readwrite("storage_cost", &quantModeling::CommodityForwardInput::storage_cost)
        .def_readwrite("convenience_yield", &quantModeling::CommodityForwardInput::convenience_yield)
        .def_readwrite("vol", &quantModeling::CommodityForwardInput::vol)
        .def_readwrite("strike", &quantModeling::CommodityForwardInput::strike)
        .def_readwrite("maturity", &quantModeling::CommodityForwardInput::maturity)
        .def_readwrite("notional", &quantModeling::CommodityForwardInput::notional);

    py::class_<quantModeling::CommodityOptionInput>(m, "CommodityOptionInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::CommodityOptionInput::spot)
        .def_readwrite("rate", &quantModeling::CommodityOptionInput::rate)
        .def_readwrite("storage_cost", &quantModeling::CommodityOptionInput::storage_cost)
        .def_readwrite("convenience_yield", &quantModeling::CommodityOptionInput::convenience_yield)
        .def_readwrite("vol", &quantModeling::CommodityOptionInput::vol)
        .def_readwrite("strike", &quantModeling::CommodityOptionInput::strike)
        .def_readwrite("maturity", &quantModeling::CommodityOptionInput::maturity)
        .def_readwrite("is_call", &quantModeling::CommodityOptionInput::is_call)
        .def_readwrite("notional", &quantModeling::CommodityOptionInput::notional);
    py::class_<quantModeling::SchwartzSmithModelInput>(m, "SchwartzSmithModelInput")
        .def(py::init<>())
        .def_readwrite("spot", &quantModeling::SchwartzSmithModelInput::spot)
        .def_readwrite("rate", &quantModeling::SchwartzSmithModelInput::rate)
        .def_readwrite("chi0", &quantModeling::SchwartzSmithModelInput::chi0)
        .def_readwrite("kappa", &quantModeling::SchwartzSmithModelInput::kappa)
        .def_readwrite("sigma_chi", &quantModeling::SchwartzSmithModelInput::sigma_chi)
        .def_readwrite("mu_xi", &quantModeling::SchwartzSmithModelInput::mu_xi)
        .def_readwrite("sigma_xi", &quantModeling::SchwartzSmithModelInput::sigma_xi)
        .def_readwrite("rho", &quantModeling::SchwartzSmithModelInput::rho)
        .def_readwrite("lambda_chi", &quantModeling::SchwartzSmithModelInput::lambda_chi);

    py::class_<quantModeling::SchwartzSmithFutureInput, quantModeling::SchwartzSmithModelInput>(m, "SchwartzSmithFutureInput")
        .def(py::init<>())
        .def_readwrite("maturity", &quantModeling::SchwartzSmithFutureInput::maturity)
        .def_readwrite("strike", &quantModeling::SchwartzSmithFutureInput::strike)
        .def_readwrite("notional", &quantModeling::SchwartzSmithFutureInput::notional);

    py::class_<quantModeling::SchwartzSmithFutureOptionInput, quantModeling::SchwartzSmithModelInput>(
        m, "SchwartzSmithFutureOptionInput")
        .def(py::init<>())
        .def_readwrite("strike", &quantModeling::SchwartzSmithFutureOptionInput::strike)
        .def_readwrite("expiry", &quantModeling::SchwartzSmithFutureOptionInput::expiry)
        .def_readwrite("futures_maturity", &quantModeling::SchwartzSmithFutureOptionInput::futures_maturity)
        .def_readwrite("is_call", &quantModeling::SchwartzSmithFutureOptionInput::is_call)
        .def_readwrite("notional", &quantModeling::SchwartzSmithFutureOptionInput::notional)
        .def_readwrite("n_paths", &quantModeling::SchwartzSmithFutureOptionInput::n_paths)
        .def_readwrite("seed", &quantModeling::SchwartzSmithFutureOptionInput::seed);

    py::class_<quantModeling::SABRSliceQuote>(m, "SABRSliceQuote")
        .def(py::init<>())
        .def_readwrite("strike", &quantModeling::SABRSliceQuote::strike)
        .def_readwrite("market_iv", &quantModeling::SABRSliceQuote::market_iv)
        .def_readwrite("weight", &quantModeling::SABRSliceQuote::weight);
}
