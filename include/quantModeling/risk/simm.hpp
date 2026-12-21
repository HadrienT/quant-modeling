#ifndef QM_RISK_SIMM_HPP
#define QM_RISK_SIMM_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/simm_parameters.hpp"

#include <array>
#include <cstddef>

namespace quantModeling::simm
{

    /**
     * @file simm.hpp
     * @brief ISDA SIMM, the industry's standard initial margin model, for
     *        the **interest rate risk class of one currency** — what a
     *        netting set of swaps and swaptions in one currency needs
     *        (blueprint/wp/23-xva.md §5.3, lot X5b).
     *
     * The parameters are data (item S6 of blueprint/wp/23-xva.md §20): the
     * risk weights, correlations, concentration thresholds, VRW and HVR of
     * the ISDA SIMM Methodology live in
     * src/risk/simm_parameters/isda-simm-<version>.json, with the version,
     * its source and the paragraph of each table, and
     * scripts/gen_simm_parameters.py turns that file into the `constexpr`
     * tables of risk/simm_parameters.hpp (`simm::version` says which; today
     * 2.8+2512, calibrated to December 2025, effective 11 July 2026). ISDA
     * recalibrates them every year (Gregory, The xVA Challenge, §9.4.4): a
     * new version is a new data file and a regenerated header, not a change
     * of this code. Nothing is read from disk at run time.
     *
     * The margin is built from sensitivities, not from a simulation:
     *
     *   delta      WS_k = RW_k s_k CR,  K = sqrt(Σ_k Σ_l ρ_kl WS_k WS_l)     (§7)
     *   vega       VR_k = VRW (Σ σ ∂V/∂σ)_k VCR,  K likewise                 (§10)
     *   curvature  CVR_k = Σ SF(t) σ ∂V/∂σ,
     *              max(Σ CVR + λ sqrt(Σ Σ ρ² CVR CVR), 0) / HVR²             (§11)
     *
     * and the three add up. s_k is the PV01 at vertex k of the yield curve,
     * ρ the correlation between vertices, CR a concentration factor that is
     * 1 below a threshold.
     *
     * Covered: one currency, one sub-curve (the overnight curve). Not
     * covered: several currencies or sub-curves (§7c, §7d), inflation and
     * cross-currency basis, the other risk classes and the aggregation
     * across them (§6). Using SIMM commercially takes a licence from ISDA.
     */

    /// What depends on the currency: its risk weights (§33) and its
    /// concentration thresholds (§74, §81).
    struct CurrencyParameters
    {
        /// RW_k, per vertex: the move of the yield, in basis points, the
        /// margin covers.
        std::array<Real, vertices> risk_weight;
        /// T_b: net PV01 (currency per basis point) above which the delta
        /// is scaled up. The document gives it in USD millions per bp.
        Real delta_concentration_threshold;
        /// VT_b: net vega exposure (currency) above which the vega is
        /// scaled up.
        Real vega_concentration_threshold;
    };

    /// USD, EUR, GBP (Table 1; "regular volatility, well-traded").
    CurrencyParameters regular_well_traded();
    /// AUD, CAD, CHF, DKK, HKD, KRW, NOK, NZD, SEK, SGD, TWD (Table 1).
    CurrencyParameters regular_less_traded();
    /// JPY (Table 2).
    CurrencyParameters low_volatility();
    /// Every other currency (Table 3).
    CurrencyParameters high_volatility();

    /// The sensitivities of a netting set to one currency's curve, by vertex.
    struct Sensitivities
    {
        /// PV01 (§22): the change of value for a rise of one basis point of
        /// the yield at the vertex.
        std::array<Real, vertices> delta{};
        /// Σ σ ∂V/∂σ over the options expiring at the vertex (§10c): vega
        /// times the implied at-the-money volatility it is taken to.
        std::array<Real, vertices> vega{};
        /// Σ SF(expiry) σ ∂V/∂σ (§11a).
        std::array<Real, vertices> curvature{};

        /**
         * @brief Adds the sensitivity of a cash flow to its own zero rate:
         *        spread on the two vertices around its time by linear
         *        interpolation, all on the first or the last vertex beyond
         *        them.
         * @param pv01 change of value for +1 bp of the zero rate at `years`.
         */
        void add_delta(Time years, Real pv01);

        /// Adds an option's vega exposure σ ∂V/∂σ at its expiry, with the
        /// curvature that goes with it, interpolated like a delta.
        void add_vega(Time expiry_years, Real vega_times_vol);
    };

    struct Margin
    {
        Real delta = 0.0;
        Real vega = 0.0;
        Real curvature = 0.0;
        Real total() const { return delta + vega + curvature; }
    };

    /// SF(t) = 0.5 min(1, 14 days / t), the link between vega and gamma of
    /// a vanilla option (§11a); t in years of 365 days.
    Real scaling_function(Time expiry_years);

    /// The parameters of one currency as plain arrays, for the formulas of
    /// risk/simm_math.hpp: built once, read by the host and by a kernel.
    struct MarginTable
    {
        Time vertex_years[vertices];
        Real correlation[vertices][vertices];
        Real risk_weight[vertices];
        Real delta_concentration_threshold;
        Real vega_concentration_threshold;
        Real vega_risk_weight;
        /// Φ⁻¹(99.5 %)² - 1 (§11), and HVR².
        Real lambda_scale;
        Real squared_volatility_ratio;
    };

    MarginTable margin_table(const CurrencyParameters &currency = regular_well_traded());

    /// @throws InvalidInput on a non-finite sensitivity.
    Margin interest_rate_margin(const Sensitivities &s, const MarginTable &table);
    Margin interest_rate_margin(const Sensitivities &s,
                                const CurrencyParameters &currency = regular_well_traded());

} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_HPP
