#ifndef QM_RISK_LEVERAGE_HPP
#define QM_RISK_LEVERAGE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/regulatory/leverage_ratio.hpp"

#include <vector>

namespace quantModeling
{

    /**
     * @file leverage.hpp
     * @brief The Tier 1 capital a netting set ties up under the leverage ratio
     *        over its life, projected on the simulated paths, and its cost
     *        (#154 B6, blueprint/wp/23-xva.md §11.6).
     *
     * At each date the exposure measure of risk/regulatory/leverage_ratio.hpp
     * is computed path by path on the value of that path less the cash
     * variation margin **of the day**: a balance-sheet measure, not the
     * exposure of a default, so the margin period of risk does not enter. The
     * add-ons are those of the SA-CCR projection (risk/capital.hpp), the
     * trades aged and the options at each path's moneyness when it is given.
     *
     * A bank holds the larger of its risk-based and its leverage requirement,
     * **for the whole bank**: which one binds is not a property of a netting
     * set, and the two costs do not add. What is computed here is the cost
     * this netting set has for a bank bound by its leverage ratio, to be set
     * against tier1_share_of_total_capital of the KVA, its cost for a bank
     * bound by its risk-weighted assets.
     *
     * The variation margin of the CSA is **assumed to meet LEV30.24**: cash, in
     * a currency of the agreement, exchanged daily and not segregated. Csa
     * records none of it. Margin in securities takes nothing off the measure
     * (LEV30.22): for such an agreement, pass the netting set without its CSA.
     *
     * Left out: the initial margin posted, which stays an asset of the bank
     * and enters the measure as such; the notional of the protection sold by a
     * written credit derivative (LEV30.30 to 30.35); the netting of a
     * settlement-to-market contract.
     */

    struct LeverageTerms
    {
        /// Tier 1 per unit of exposure measure, buffers included.
        Real ratio = leverage::minimum_ratio;
    };

    struct LeverageProfile
    {
        std::vector<Time> times;
        /// The exposure measure and the Tier 1 it calls for, today.
        Real exposure_today = 0.0;
        Real tier1_today = 0.0;
        /// E[exposure measure at t] under the t-forward measure, like
        /// CapitalProfile::expected_ead, and its Monte-Carlo error.
        std::vector<Real> expected_exposure;
        std::vector<Real> expected_exposure_error;
        /// E[D(t) ratio × exposure measure].
        std::vector<Real> discounted_tier1;
        /// Σ_i w_i E[D(t_i) ratio × exposure measure] with the weights given:
        /// the cost of that Tier 1 (<= 0), and its error over the paths. Zero without.
        Estimate cost;
    };

    /**
     * @param netting_set one trade, the value of the netting set less the cash
     *        variation margin of the same date: collateralise() with a margin
     *        period of risk of zero and no independent amount
     *        (cash_margined()), or the netted trades without a CSA.
     * @param inputs its trades, margin agreement (whose maturity factor is
     *        used where it lowers the add-on: LEV30.16 allows it) and
     *        option_underlying; the credit data is not read, nor the initial
     *        margin. Needed whatever the exposure method: the measure has one
     *        method, SA-CCR's (LEV30.16).
     * @param cost_weights empty, or one per date: running_cost_weights()
     *        (risk/xva_report.hpp) at the cost of capital.
     * @throws InvalidInput on a cube with several trades or under the
     *         historical measure, no description of the trades, a ratio that
     *         is not in (0, 1), or weights that do not fit the dates.
     */
    LeverageProfile projected_leverage(const ExposurePaths &netting_set, const CapitalInputs &inputs,
                                       const LeverageTerms &terms = {}, const std::vector<Real> &cost_weights = {});

    /// V - C with C the cash variation margin called on the value of the same
    /// date: the CSA with neither a margin period nor its independent amount,
    /// which is not variation margin (LEV30.24).
    ExposurePaths cash_margined(const ExposurePaths &paths, const Csa &csa, const std::vector<std::size_t> &trades = {});

} // namespace quantModeling

#endif // QM_RISK_LEVERAGE_HPP
