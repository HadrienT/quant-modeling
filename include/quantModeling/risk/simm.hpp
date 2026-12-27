#ifndef QM_RISK_SIMM_HPP
#define QM_RISK_SIMM_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/simm_parameters.hpp"

#include <array>
#include <cstddef>
#include <string>

namespace quantModeling::simm
{

    /**
     * @file simm.hpp
     * @brief ISDA SIMM, the industry's standard initial margin model, for
     *        the **interest rate risk class of one currency** — what a
     *        netting set of swaps and swaptions in one currency needs
     *        (blueprint/wp/23-xva.md §5.3, lot X5b).
     *
     * The parameters are data, one set per version of the methodology
     * (risk/simm_parameters.hpp): a margin names the version it is computed
     * under, `simm::default_version` otherwise. A new version is a new data
     * file, not a change of this code.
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
     * Covered here: one currency, one sub-curve (the overnight curve), which
     * is what a kernel computes on every path. The whole methodology --
     * several currencies and sub-curves, inflation, cross-currency basis, the
     * other risk classes, the product classes -- is in
     * risk/simm_portfolio.hpp, which gives the same figure on such a book.
     * Using SIMM commercially takes a licence from ISDA.
     */

    /// The sensitivities of a netting set to one currency's curve, by vertex.
    struct Sensitivities
    {
        /// PV01 (§22): the change of value for a rise of one basis point of
        /// the yield at the vertex.
        std::array<Real, vertices> delta{};
        /// Σ σ ∂V/∂σ over the options expiring at the vertex (§10c): vega
        /// times the implied at-the-money volatility it is taken to.
        std::array<Real, vertices> vega{};
        /// SF(t_k) times the vega above, t_k the vertex (§11a).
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
        /// curvature that goes with it: spread like a delta, then scaled by
        /// SF at each vertex (#825).
        void add_vega(Time expiry_years, Real vega_times_vol);
    };

    struct Margin
    {
        Real delta = 0.0;
        Real vega = 0.0;
        Real curvature = 0.0;
        Real total() const { return delta + vega + curvature; }
    };

    /**
     * @brief The margins of one netting set seen from both sides (#824).
     *
     * The sensitivities are ours. As they stand they give the margin we
     * **receive**, which covers what the netting set would gain in value
     * before a defaulted counterparty is closed out; the margin we **post**
     * covers the counterparty's gain, so it is the SIMM of the opposite
     * sensitivities -- its own calculation. Delta and vega are even in the
     * sensitivities; curvature is not: long options (Σ CVR > 0) are received
     * on more than they are posted on. Without options the two are equal.
     */
    struct TwoSidedMargin
    {
        Margin received;
        Margin posted;
    };

    /// SF(t) = 0.5 min(1, 14 days / t), the link between vega and gamma of
    /// a vanilla option (§11a); t in years of 365 days.
    Real scaling_function(Time expiry_years);

    /// The parameters of one currency as plain arrays, for the formulas of
    /// risk/simm_math.hpp: built once, read by the host and by a kernel.
    struct MarginTable
    {
        Time vertex_years[vertices];
        /// SF at each vertex, the standard expiry of the vega put there.
        Real vertex_scale[vertices];
        Real correlation[vertices][vertices];
        Real risk_weight[vertices];
        Real delta_concentration_threshold;
        Real vega_concentration_threshold;
        Real vega_risk_weight;
        /// Φ⁻¹(99.5 %)² - 1 (§11), and HVR².
        Real lambda_scale;
        Real squared_volatility_ratio;
    };

    /// @throws InvalidInput on an unknown version.
    MarginTable margin_table(CurrencyGroup group = CurrencyGroup::RegularWellTraded,
                             const std::string &version = default_version);

    /// The margin received on these sensitivities (TwoSidedMargin).
    /// @throws InvalidInput on a non-finite sensitivity.
    Margin interest_rate_margin(const Sensitivities &s, const MarginTable &table);
    /// The margins received and posted, from one set of sensitivities.
    /// @throws InvalidInput on a non-finite sensitivity.
    TwoSidedMargin two_sided_interest_rate_margin(const Sensitivities &s, const MarginTable &table);
    /// Under the default version.
    Margin interest_rate_margin(const Sensitivities &s,
                                CurrencyGroup group = CurrencyGroup::RegularWellTraded);

} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_HPP
