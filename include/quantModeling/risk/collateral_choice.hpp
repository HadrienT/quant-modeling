#ifndef QM_RISK_COLLATERAL_CHOICE_HPP
#define QM_RISK_COLLATERAL_CHOICE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/risk/exposure_paths.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace quantModeling
{

    /**
     * @file collateral_choice.hpp
     * @brief The cheapest-to-deliver collateral (#154 B7;
     *        blueprint/wp/23-xva.md §9.4 and §14.29).
     *
     * A CSA that accepts several currencies lets the party that **posts**
     * choose. Collateral k earns its poster the rate r_k, brought to the
     * currency of the trades by the FX swap market (the overnight rate of k
     * plus the cross-currency basis); with s_k = r_k - r its spread over the
     * rate r the trades are discounted at, the poster delivers the one that
     * earns the most, max_k s_k(t). For one cash flow collateralised in full
     * the rate of discount is then r + max_k s_k (Fujii & Takahashi 2011,
     * "Derivative pricing under asymmetric and imperfect collateralization and
     * CVA", arXiv:1101.5849, eq. 4.5; Wolf, Grzelak & Deelstra 2021, arXiv:2103.06107, eqs. 1.2 and
     * 1.8).
     *
     * The spreads are Hull-White processes (Wolf et al., eq. 2.1), each
     * fitted to its forward curve:
     *
     *   s_k(t) = φ_k(t) + x_k(t),  dx_k = -κ_k x_k dt + ξ_k dW_k,  x_k(0) = 0,
     *   φ_k(t) = f_k(t) + ½ ξ_k² B_k(t)²,  B_k(t) = (1 - e^{-κ_k t}) / κ_k,
     *
     * so that E[exp(-∫_0^t s_k)] = exp(-∫_0^t f_k).
     *
     * **Assumed**: the spreads are independent of the rates and of the value
     * of the trades (their eq. 1.3, "a strong assumption" for a rates
     * product); the whole balance is exchanged at any time at no cost (full
     * substitution: the most the option can be worth).
     */

    /// One eligible collateral.
    struct CollateralAsset
    {
        /// The forward spread f_k, constant on (t_{i-1}, t_i], the last one
        /// held flat; one more value than there are `until`, or as many.
        /// Decimal: 0.0020 is 20 bp a year. All-in, per unit of value the
        /// CSA recognises: the haircut of a security belongs in it.
        std::vector<Time> until;
        std::vector<Real> forward_spreads{0.0};
        /// κ_k >= 0 (0: a Brownian spread) and ξ_k >= 0 (0: a known one).
        Real mean_reversion = 0.0;
        Real volatility = 0.0;

        /// f_k at t; at a date where it jumps, the value before.
        Real forward_spread(Time t) const;
        /// Its mean over (from, to], from < to.
        Real average_forward(Time from, Time to) const;
    };

    /// The forward spreads between `dates` that two discount curves imply:
    /// `collateral` discounts a flow of the trades' currency collateralised in
    /// k, `reference` one at the rate of the trades.
    /// @throws InvalidInput unless the dates are increasing and positive.
    CollateralAsset collateral_from_curves(const DiscountCurve &collateral, const DiscountCurve &reference,
                                           const std::vector<Time> &dates, Real mean_reversion = 0.0,
                                           Real volatility = 0.0);

    /// What the CSA lets each party deliver.
    struct CollateralChoice
    {
        std::vector<CollateralAsset> assets;
        /// Correlation of the dW_k, row by row (K × K); empty: independent.
        std::vector<Real> correlation;
        /// The assets each party may deliver, as indices; empty: all. A party
        /// that does not exercise its choice has a list of one.
        std::vector<std::size_t> from_counterparty;
        std::vector<std::size_t> from_bank;
        std::uint64_t seed = 20261228;

        /// @throws InvalidInput on no asset, a bad curve, a negative
        ///         volatility or mean reversion, an index out of range or
        ///         repeated, or a matrix that is not a correlation.
        void validate() const;
    };

    /// The choice as a discount curve, for the flows of a trade collateralised
    /// in full by a party that delivers from one list.
    struct CollateralChoiceCurve
    {
        std::vector<Time> times;
        /// E[max_k s_k(t)].
        std::vector<Estimate> expected_spread;
        /// E[exp(-∫_0^t max_k s_k)], to multiply the discount factors of the
        /// trades by.
        std::vector<Estimate> discount;
        /// exp(-∫_0^t max_k f_k): the same with known spreads, what a desk
        /// that ignores the volatility discounts at. Above `discount` for one
        /// collateral against cash; not a bound in general: when the best
        /// forward changes from one collateral to another far apart, each
        /// one's drift fits its own curve and not that of the switch.
        std::vector<Real> intrinsic_discount;
    };

    /**
     * @param eligible the assets that may be delivered; empty: all.
     * @param paths    antithetic pairs of paths. The integral is a trapezoid
     *                 on steps of a week at most.
     * @throws InvalidInput as CollateralChoice::validate(), on dates that do
     *         not increase from above zero, or on fewer than two pairs.
     */
    CollateralChoiceCurve collateral_choice_curve(const CollateralChoice &choice, const std::vector<Time> &times,
                                                  const std::vector<std::size_t> &eligible = {},
                                                  std::size_t paths = 20000);

    /// The ColVA of a netting set under the choice (risk/xva.hpp for signs).
    struct CollateralChoiceCost
    {
        Estimate colva;
        /// The same with known spreads, max_k f_k(t): the counterpart of
        /// CollateralChoiceCurve::intrinsic_discount.
        Estimate intrinsic;
        /// colva - intrinsic, on the same paths: < 0 where the bank holds the
        /// collateral (the counterparty has the option), > 0 where it posts.
        Estimate time_value;
    };

    /**
     * @brief ColVA = -∫ E[D S (C^+ m_C + C^- m_I) exp(-∫_0^t m)] dt,
     *        m_C = max_{k in from_counterparty} s_k,
     *        m_I = max_{k in from_bank} s_k,
     *
     * C the collateral colva() charges a constant spread on -- called on the
     * value at t - MPoR, > 0 held by the bank --, S the joint survival, m the
     * one of the two that the sign of C calls for,
     * zero without collateral. The last factor makes it
     * the change of rate from r to r + m: with collateral in full and one
     * list, the value of the trades at one rate less at the other. A
     * collateral whose curve is that of the trades then costs nothing,
     * however volatile; without it, as in colva(), it would cost its drift
     * φ - f. With two lists, a threshold or a margin period of risk it is an
     * approximation, of the second order in the spreads.
     *
     * By periods of the cube's dates, trapezoid, each period on the mean of
     * its forwards. Each path of the cube draws one path of the spreads,
     * whatever the lists, so that two choices on the same assets are compared
     * on the same scenarios.
     *
     * @throws InvalidInput as CollateralChoice::validate(), and on a cube
     *         that is not under the pricing measure.
     */
    CollateralChoiceCost cheapest_to_deliver_colva(const ExposurePaths &paths, const Csa &csa,
                                                   const std::vector<std::size_t> &trades,
                                                   const CreditCurve &counterparty, const CreditCurve &own,
                                                   const CollateralChoice &choice);

} // namespace quantModeling

#endif // QM_RISK_COLLATERAL_CHOICE_HPP
