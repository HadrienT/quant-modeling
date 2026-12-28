#ifndef QM_RISK_FUNDING_HPP
#define QM_RISK_FUNDING_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/risk/exposure_paths.hpp"

#include <vector>

namespace quantModeling
{

    /// The bank's funding spreads over the risk-free rate, to borrow and to
    /// lend.
    struct FundingSpreads
    {
        Real borrowing = 0.0;
        Real lending = 0.0;
    };

    /**
     * @brief The FVA when the bank funds the adjusted value (#154 B7).
     *
     * FCA + FBA (risk/xva.hpp) apply the spreads to U = V - C, the risk-free
     * value less the collateral. A desk that charged the FVA holds V + F, F
     * the FVA from that date on, and funds that: with S the joint survival,
     *
     *   F(t) = -E_t ∫_t^T D(t,u) S(t,u) [s_B (U + F)^+ + s_L (U + F)^-] du,
     *
     * an equation in F, non-linear as soon as s_B differs from s_L: the
     * recursion of blueprint/wp/23-xva.md §9.3. Close-out is at the
     * risk-free value, and funding stops at the first default; the other
     * adjustments are not in what is funded.
     *
     * Backward over the dates, by the trapezoid of running_cost_adjustment():
     * at date k the half-period ahead is implicit in X = U + F,
     *
     *   X (1 + ½ Δ_{k+1} s(X)) = U + E_k[later costs],
     *
     * solved exactly, s being constant on either side of zero. The
     * conditional expectation is fitted on the discount weight, U and
     * `value`; it enters the spreads' argument alone, the costs summed being
     * each path's own (Longstaff & Schwartz 2001), so its error moves the
     * result by the spread times the horizon, squared.
     *
     * @param funded V - C as one trade, on the dates the cost is counted.
     * @param value  V on the same paths and dates, one more regressor under a
     *               collateral agreement; empty for none.
     * @return the FVA today, and the dispersion of its cost path by path: the
     *         fits are taken as known.
     * @throws InvalidInput on a cube that is not one trade under the pricing
     *         measure, or on spreads so negative that no X solves a date.
     */
    Estimate recursive_fva(const ExposurePaths &funded, const std::vector<Real> &value,
                           const CreditCurve &counterparty, const CreditCurve &own, const FundingSpreads &spreads);

} // namespace quantModeling

#endif // QM_RISK_FUNDING_HPP
