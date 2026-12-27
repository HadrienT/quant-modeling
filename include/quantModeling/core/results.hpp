#ifndef RESULTS_HPP
#define RESULTS_HPP

#include "quantModeling/core/types.hpp"
#include <optional>
#include <string>
#include <vector>

namespace quantModeling
{

    /// How a product's Greeks were obtained. `Bump` is the only method most
    /// of the catalogue supports; `AAD` is real today only for products on
    /// the timeline architecture (blueprint/wp/17-aad.md) -- currently
    /// BlackScholesSimModel and anything written in the scripting language.
    enum class GreeksMethod
    {
        None,
        Bump,
        AAD
    };

    /// Every model-parameter sensitivity from one adjoint run (blueprint
    /// §13.1), not just the five fixed slots Greeks has room for -- a local
    /// vol grid's sensitivities (lot 17e) will not fit in "vega". `labels`
    /// come straight from ISimulationModel<T>::parameter_labels(), in the
    /// same order as `values`/`std_errors`.
    struct RiskReport
    {
        std::vector<std::string> labels;
        std::vector<Real> values;
        std::vector<Real> std_errors;
    };

    struct Greeks
    {
        std::optional<Real> delta;
        std::optional<Real> gamma;
        std::optional<Real> vega;
        std::optional<Real> theta;
        std::optional<Real> rho;
        // Standard errors (Monte Carlo uncertainty) for each Greek
        std::optional<Real> delta_std_error;
        std::optional<Real> gamma_std_error;
        std::optional<Real> vega_std_error;
        std::optional<Real> theta_std_error;
        std::optional<Real> rho_std_error;
    };

    /// A bond's duration, convexity and DV01 at its own yield: the y,
    /// compounded coupon_frequency times a year (once for a zero coupon), that
    /// gives the price back, whatever curve or model gave that price
    /// (engines/analytic/bond_yield.hpp has the formulas). So
    /// y = frequency · (macaulay_duration / modified_duration - 1), and the
    /// DV01 is the money a long bond loses, a positive number, when that yield
    /// rises by one basis point: not the move of the whole curve by one. All
    /// four are empty when no single yield gives the price back; diagnostics
    /// then says why.
    struct BondAnalytics
    {
        std::optional<Real> macaulay_duration;
        std::optional<Real> modified_duration;
        std::optional<Real> convexity;
        std::optional<Real> dv01;
    };

    struct PricingResult
    {
        Real npv = 0.0;
        Greeks greeks;
        BondAnalytics bond_analytics;
        std::string diagnostics;
        Real mc_std_error = 0.0;
        // New field last, matching the project's convention for structs
        // that could be aggregate-initialized (see PricingSettings in
        // pricers/context.hpp) -- cheap insurance against a future
        // positional PricingResult{...} silently shifting every field after
        // an insertion point.
        std::optional<RiskReport> risks;
        /// Where the engine ran: "cpu" or "gpu" (blueprint/wp/19-gpu.md §8).
        /// With ComputeDevice::Auto, this is the answer to "which one?".
        std::string device = "cpu";
        /// GPUs the Monte-Carlo shared its logical blocks between (lot G4);
        /// 0 on the CPU.
        int gpus = 0;
        /// The estimated discretisation (time-step) bias of npv, in its
        /// units (WP 26 §9.4): what mc_std_error leaves out. 0 for a model
        /// simulated exactly between the product's dates; absent when not
        /// estimated (a model that cannot refine its grid, a non-Monte-Carlo
        /// engine).
        std::optional<Real> discretisation_bias;
        /// Its standard error, when measured (halved steps): a bias below
        /// about twice this is not resolved by the estimate.
        std::optional<Real> discretisation_bias_std_error;
        /// As SimulationMCResult::discretisation_bias_warning.
        std::string discretisation_bias_warning;
        /// Early exercise with PricingSettings::lsm_dual_paths (#488): the
        /// dual bound of the fitted rule (Andersen & Broadie 2004), an upper
        /// bound of the Bermudan the script writes for the holder's
        /// exercise(), a lower one for the issuer's call(); npv is the
        /// other side. Absent when not asked for.
        std::optional<Real> dual_bound;
        std::optional<Real> dual_bound_std_error;
    };
} // namespace quantModeling

#endif
