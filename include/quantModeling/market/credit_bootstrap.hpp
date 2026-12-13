#ifndef QM_MARKET_CREDIT_BOOTSTRAP_HPP
#define QM_MARKET_CREDIT_BOOTSTRAP_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/credit/standard_cds.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/market/discount_curve.hpp"

#include <vector>

namespace quantModeling
{

    /// A par CDS spread for one maturity (decimal: 0.01 = 100bp).
    struct CdsQuote
    {
        Time maturity;
        Real spread;
    };

    /**
     * @brief Bootstrap a piecewise-constant hazard curve from par CDS spreads
     *        (blueprint: etc/roadmap.md, chantier 4b; O'Kane 2008, §7.3).
     *
     * Quotes are sorted by maturity; the hazard rate on (T_{i-1}, T_i] is
     * the one that makes a CDS of maturity T_i, paying `frequency` times a
     * year (make_cds), worth zero at its quoted spread — solved by bisection
     * with every earlier segment held fixed. The par spread increases with
     * the hazard on the new segment, so a root is unique when it exists.
     *
     * @throws InvalidInput on no quote, a non-positive maturity or spread, a
     *         duplicate maturity, or a quote no non-negative hazard reaches:
     *         a spread curve that falls too steeply implies a survival
     *         probability that rises, which is an arbitrage — reported, not
     *         floored away.
     */
    CreditCurve bootstrap_credit_curve(std::vector<CdsQuote> quotes, const DiscountCurve &discount,
                                       Real recovery, int frequency = 4);

    /// The flat hazard that reprices a single par spread; ≈ spread / (1 - R),
    /// the "credit triangle", which it tends to as payments become continuous.
    Real flat_hazard_from_spread(Time maturity, Real spread, const DiscountCurve &discount,
                                 Real recovery, int frequency = 4);

    // ── Dated contracts: the ISDA CDS Standard Model ─────────────────────────

    /// A quote on a dated contract: a par spread (contract.coupon = the
    /// spread, points_upfront = 0: the clean value is zero), or the points
    /// upfront of a contract at a standard coupon (100bp / 500bp), the clean
    /// price the buyer pays per unit notional.
    struct DatedCdsQuote
    {
        DatedCds contract;
        Real points_upfront = 0.0;
    };

    /**
     * @brief Bootstrap a piecewise-constant hazard curve from quotes on
     *        dated contracts (O'Kane 2008, sections 7.3 and 7.8).
     *
     * The hazard pillars are the contracts' protection ends: the IMM
     * maturities of the standard contracts (on 18 January 2008 the 5Y quote
     * matures on 20 March 2013, so the steps sit near 0.67, 1.17, 2.17 years
     * rather than at 0.5, 1, 2). Each contract is valued by
     * value_dated_cds(): ACT/360 coupons, step-in, the seasoned first coupon
     * and the clean value at cash settlement. Every contract must trade on
     * the same date, the curves' Time origin (`curve_basis` from it).
     *
     * @throws InvalidInput as the year-fraction bootstrap, or when two
     *         contracts trade on different dates.
     */
    CreditCurve bootstrap_dated_credit_curve(std::vector<DatedCdsQuote> quotes, const DiscountCurve &discount,
                                             Real recovery,
                                             const DayCounter &curve_basis = Actual365Fixed::instance());

    /// A par spread for the standard contract of a tenor.
    struct CdsTenorQuote
    {
        Period tenor;
        Real spread;
    };

    /// The bootstrap of par spreads on the standard contracts of their
    /// tenors traded on `trade` (make_standard_cds at standard_cds_maturity).
    CreditCurve bootstrap_standard_cds_curve(const Date &trade, const std::vector<CdsTenorQuote> &quotes,
                                             const DiscountCurve &discount, Real recovery,
                                             const Calendar &calendar = NullCalendar::instance(),
                                             CdsRollRule rule = CdsRollRule::Quarterly,
                                             const DayCounter &curve_basis = Actual365Fixed::instance());

    /// The flat hazard at which `contract` with coupon `quoted_spread` is
    /// worth `points_upfront` clean: the ISDA converter's single flat hazard
    /// ("Standard CDS Examples", converter assumption 1).
    Real flat_hazard_from_quote(const DatedCds &contract, Real quoted_spread, Real points_upfront,
                                const DiscountCurve &discount, Real recovery,
                                const DayCounter &curve_basis = Actual365Fixed::instance());

    /// The ISDA converter, quoted spread → points upfront: `contract` (its
    /// standard coupon) valued clean on the flat hazard that prices the same
    /// dates at par at `quoted_spread`.
    Real points_upfront_from_quoted_spread(const DatedCds &contract, Real quoted_spread,
                                           const DiscountCurve &discount, Real recovery,
                                           const DayCounter &curve_basis = Actual365Fixed::instance());

    /// The ISDA converter, points upfront → quoted spread: the clean par
    /// spread on the flat hazard at which `contract` is worth `points_upfront`.
    Real quoted_spread_from_points_upfront(const DatedCds &contract, Real points_upfront,
                                           const DiscountCurve &discount, Real recovery,
                                           const DayCounter &curve_basis = Actual365Fixed::instance());

} // namespace quantModeling

#endif // QM_MARKET_CREDIT_BOOTSTRAP_HPP
