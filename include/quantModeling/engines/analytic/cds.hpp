#ifndef ENGINE_ANALYTIC_CDS_HPP
#define ENGINE_ANALYTIC_CDS_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/credit/cds.hpp"
#include "quantModeling/instruments/credit/standard_cds.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/discount_curve.hpp"

namespace quantModeling
{

    /// The two legs of a CDS per unit notional, before the buyer/seller sign.
    struct CdsLegs
    {
        /// Risky PV01: Σ α_i DF(t_i) S(t_i) + the accrued-on-default term,
        /// i.e. the premium leg's value per unit of spread.
        Real risky_annuity = 0.0;
        /// Of which: the accrued-on-default part.
        Real accrued_on_default = 0.0;
        /// (1 - R) ∫ DF(t) dP(default by t), from protection_start on.
        Real protection = 0.0;
        /// The premium already accrued at protection_start, per unit of
        /// spread: > 0 for a seasoned contract only. risky_annuity includes it
        /// (paid with the first coupon or at default, O'Kane 2008, section
        /// 6.5.1); this field is the undiscounted amount, for the clean value.
        Real accrued = 0.0;

        /// protection / risky_annuity: the coupon that zeroes the contract's
        /// full value. For a seasoned contract that is O'Kane's "replication
        /// spread" (206.3 bp in section 7.8), not the clean par spread of
        /// value_dated_cds().
        Real par_spread() const { return protection / risky_annuity; }
    };

    /**
     * @brief Value both legs of a CDS on a discount curve and a credit curve.
     *
     * The integrals are exact under the ISDA CDS Standard Model's
     * assumptions (O'Kane 2008, §6.6): the horizon is cut at every hazard
     * pillar, discount pillar and payment date, and on each piece both the
     * hazard rate λ and the forward rate f are constant, so
     *   ∫ λ e^{-(λ+f)s} ds = λ / (λ+f) · (1 - e^{-(λ+f)Δ})
     * and the accrued-on-default integral has the matching closed form (a
     * Taylor expansion takes over when λ+f is near zero). f on a piece is the
     * one implied by the discount factors at its ends — exact because
     * DiscountCurve interpolates log-linearly between its pillars.
     */
    CdsLegs cds_legs(const CreditDefaultSwap &cds, const DiscountCurve &discount,
                     const CreditCurve &credit, Real recovery);

    /// Value per the instrument's side: +(protection - spread·annuity)·notional
    /// for the buyer, the opposite for the seller.
    Real cds_npv(const CreditDefaultSwap &cds, const CdsLegs &legs);

    /**
     * @brief A dated CDS valued at its cash-settlement date, the quantities
     *        of the ISDA CDS Standard Model and its converter ("Standard CDS
     *        Examples", items 3-4; O'Kane 2008, sections 6.5.1 and 7.8).
     *
     * Money amounts are signed for the contract's side (positive = worth
     * that much to its holder) and scaled by the notional; points_upfront and
     * par_spread are per unit notional and side-free.
     */
    struct DatedCdsValue
    {
        /// The full value at the trade date's end: the protection leg less
        /// the premium leg, the first coupon in full ("full mark-to-market").
        Real full_value = 0.0;
        /// full_value in cash-settlement dollars, full_value / DF(settlement):
        /// the cash amount the buyer pays at settlement ("dirty").
        Real dirty = 0.0;
        /// The premium accrued to the step-in date, coupon × accrued_fraction
        /// × notional, unsigned: the seller rebates it at settlement.
        Real accrued = 0.0;
        /// dirty + accrued for the buyer (dirty - accrued for the seller): the
        /// value of the risky days alone. The accrued is taken in settlement
        /// dollars, the converter's simplification (item 4).
        Real clean = 0.0;
        /// The buyer's clean price per unit notional (0.02 = 2 points): the
        /// market's quote of a standard-coupon contract.
        Real points_upfront = 0.0;
        /// The coupon whose clean value is zero, the quoted par spread.
        Real par_spread = 0.0;
        /// Risky PV01 at the trade date per unit notional: the premium leg
        /// per unit coupon, the first coupon in full (O'Kane's 4.2082).
        Real risky_annuity = 0.0;
        CdsLegs legs; ///< per unit notional, at the trade date
    };

    /// Value a dated CDS on curves anchored at its trade date (Time =
    /// curve_basis from the trade date, ACT/365F by default).
    DatedCdsValue value_dated_cds(const DatedCds &cds, const DiscountCurve &discount,
                                  const CreditCurve &credit, Real recovery,
                                  const DayCounter &curve_basis = Actual365Fixed::instance());

    /**
     * @brief Prices a CreditDefaultSwap under an IIntensityModel. NPV only;
     *        the par spread and legs are in cds_legs().
     */
    class CdsAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;

        void visit(const CreditDefaultSwap &cds) override;
    };

} // namespace quantModeling

#endif
