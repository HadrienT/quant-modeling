#ifndef QM_RISK_REGULATORY_LEVERAGE_RATIO_HPP
#define QM_RISK_REGULATORY_LEVERAGE_RATIO_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/regulatory/sa_ccr_path.hpp"

/**
 * @file leverage_ratio.hpp
 * @brief The leverage ratio for a netting set of derivatives (Basel framework,
 *        LEV20 and LEV30.13 to 30.25; #154 B6, blueprint/wp/23-xva.md §11.6).
 *
 * Tier 1 capital must be at least 3 % of an exposure measure that no risk
 * weight touches (LEV20.7), whatever the risk-based requirement says. A
 * netting set brings to that measure (LEV30.14 to 30.16)
 *
 *   alpha (RC + PFE),   RC = max(V - CVM_r + CVM_p, 0),   alpha = 1.4,
 *
 * CVM being the **cash variation margin** received and posted that meets
 * LEV30.24, and PFE the aggregate add-on of SA-CCR **with a multiplier of
 * one**. No other collateral counts: initial margin lowers neither term
 * (LEV30.22), and an exposure out of the money keeps its full add-on. The
 * maturity factor of a margined trade may be used (LEV30.16).
 *
 * The formula of LEV30.15 and that of RC are images in the text read; they are
 * written here from its prose, term by term.
 */

namespace quantModeling::leverage
{

    /// LEV30.14.
    inline constexpr Real alpha = sa_ccr::alpha;
    /// The minimum Tier 1 leverage ratio (LEV20.7).
    inline constexpr Real minimum_ratio = 0.03;
    /// The buffer of a globally systemic bank, as a share of its risk-weighted
    /// higher loss-absorbency requirement (LEV40.2).
    inline constexpr Real systemic_buffer_share = 0.5;
    /**
     * @brief Tier 1 in the total capital that the risk-based requirement asks
     *        for: 6 % of the risk-weighted assets out of 8 % (RBC20.1). A
     *        projected K(t) times this is what a leverage requirement is
     *        compared with. Before any buffer on either side.
     */
    inline constexpr Real tier1_share_of_total_capital = 6.0 / 8.0;

    /// The exposure measure of a netting set worth `value`, `cash_margin` of
    /// variation margin held (< 0: posted).
    QM_HOST_DEVICE inline Real derivative_exposure(Real value, Real cash_margin, Real add_on)
    {
        const Real rc = value - cash_margin;
        return alpha * ((rc > 0.0 ? rc : 0.0) + add_on);
    }

} // namespace quantModeling::leverage

#endif // QM_RISK_REGULATORY_LEVERAGE_RATIO_HPP
