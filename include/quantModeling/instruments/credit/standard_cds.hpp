#ifndef INSTRUMENT_CREDIT_STANDARD_CDS_HPP
#define INSTRUMENT_CREDIT_STANDARD_CDS_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/core/period.hpp"
#include "quantModeling/instruments/credit/cds.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/conventions.hpp"

#include <vector>

namespace quantModeling
{

    /**
     * @file
     * @brief The dated CDS contract and the ISDA CDS Standard Model's
     *        conventions ("Standard CDS Examples", ISDA / Markit 2009; O'Kane
     *        2008, sections 5.4, 6.5.1 and 7.8).
     *
     * A DatedCds holds the contract's dates; to_time_axis() turns it into the
     * CreditDefaultSwap the analytic engine values on curves whose Time
     * origin is the trade date (ACT/365F by default). value_dated_cds()
     * (engines/analytic/cds.hpp) adds the settlement-date quantities: dirty
     * and clean values, accrued, points upfront.
     */

    /// One premium period. Accrual runs over [accrual_start, accrual_end):
    /// the end date is excluded, so the day count is accrual_end - accrual_start.
    struct CdsPeriod
    {
        Date accrual_start;
        Date accrual_end;
        Date payment;
    };

    /// How the standard maturity of a quoted tenor rolls.
    enum class CdsRollRule
    {
        /// Quarterly roll on every 20 Mar/Jun/Sep/Dec (the market until 2015,
        /// the rule of O'Kane 2008 and of "Standard CDS Examples").
        Quarterly,
        /// From 21 December 2015: maturities on 20 Jun and 20 Dec only,
        /// rolling on 20 Mar and 20 Sep.
        SemiAnnual2015,
    };

    /**
     * @brief The standard maturity of a CDS of `tenor` traded on `trade`:
     *        the unadjusted 20 Mar/Jun/Sep/Dec date `tenor` after the latest
     *        of these dates on or before the trade date, plus one quarter.
     *
     * O'Kane 2008, section 7.8: on 18 January 2008 the 5Y quote matures on
     * 20 March 2013; "Standard CDS Examples", item 1: in February 2009 the 1Y
     * matures on 20 March 2010. Under SemiAnnual2015 an anchor on 20 Jun or
     * 20 Dec steps back one quarter, so maturities stay on Jun/Dec.
     */
    Date standard_cds_maturity(const Date &trade, const Period &tenor,
                               CdsRollRule rule = CdsRollRule::Quarterly);

    /**
     * @brief The ISDA standard coupon schedule ("Standard CDS Examples",
     *        items 1-3 and 5).
     *
     * Payment dates are the 20 Mar/Jun/Sep/Dec, adjusted Following on
     * `calendar`; each period accrues from the previous payment date through
     * the payment date - 1, the last one through the unadjusted `maturity`
     * included (its accrual_end is maturity + 1); the first payment date is
     * the first one after T+1, so the first period starts on or before the
     * trade date and its coupon is paid in full.
     *
     * @throws InvalidInput if `maturity` is not a 20 Mar/Jun/Sep/Dec or if no
     *         payment date falls after T+1.
     */
    std::vector<CdsPeriod> standard_cds_schedule(const Date &trade, const Date &maturity,
                                                 const Calendar &calendar = NullCalendar::instance());

    /**
     * @brief A CDS contract on dates.
     *
     * The curves' Time origin is `trade_date`, the valuation date T. Values
     * are taken at the end of T: defaults from the start of `step_in` on are
     * covered. `observe_start_of_day` is the ISDA Standard Model's convention
     * that a risk boundary on date d is the end of day d - 1 (its
     * obsStartOfDay): a period's coupon needs survival through the last day
     * it accrues, the accrued at default counts every day up to the default,
     * and with step-in T+1 the risk starts at the end of T, the converter's
     * "credit risk begins at the end of the trade date" ("Standard CDS
     * Examples", converter assumption 2). Without it, dates are risk
     * boundaries as they are (O'Kane 2008's own examples).
     */
    struct DatedCds
    {
        std::vector<CdsPeriod> periods;
        Real coupon = 0.0; ///< running coupon, decimal (100bp = 0.01)
        Real notional = 1.0;
        bool protection_buyer = true;
        Date trade_date;      ///< T, the valuation date and the curves' origin
        Date step_in;         ///< protection effective from this date (T+1)
        Date cash_settlement; ///< the upfront is paid on this date (T+3 business days)
        const DayCounter *accrual_basis = &Actual360::instance();
        bool observe_start_of_day = true;

        /// The premium accrued from the first period's start to the step-in
        /// date, per unit notional and unit coupon (61/360 in "Standard CDS
        /// Examples" item 3, 64/360 in O'Kane 2008 section 7.8): paid by the
        /// buyer with the first coupon, or at default, and rebated by the
        /// seller at settlement, which makes the clean value.
        Real accrued_fraction() const;
    };

    /**
     * @brief The ISDA standard contract traded on `trade`: the standard
     *        schedule, step-in T+1, cash settlement T+3 business days on
     *        `calendar`, ACT/360 accruals, start-of-day observation.
     *
     * `coupon` is one of the standard 100bp / 500bp (any value is accepted:
     * legacy and non-US contracts use others).
     */
    DatedCds make_standard_cds(const Date &trade, const Date &maturity, Real coupon,
                               const Calendar &calendar = NullCalendar::instance(),
                               Real notional = 1.0, bool protection_buyer = true);

    /// The standard contract of a quoted tenor: make_standard_cds at
    /// standard_cds_maturity(trade, tenor, rule).
    DatedCds make_standard_cds(const Date &trade, const Period &tenor, Real coupon,
                               const Calendar &calendar = NullCalendar::instance(),
                               CdsRollRule rule = CdsRollRule::Quarterly, Real notional = 1.0,
                               bool protection_buyer = true);

    /// Business day `n` business days after d on `calendar` (n >= 0).
    Date add_business_days(const Date &d, int n, const Calendar &calendar);

    /**
     * @brief The contract on the Time axis of curves anchored at its trade
     *        date: t(d) = curve_basis(trade_date, d).
     *
     * Coupons are discounted at the payment dates; with
     * observe_start_of_day, the risk boundaries (period ends, first accrual
     * start, step-in) are the dates minus one day. Accruals are
     * accrual_basis(accrual_start, accrual_end) of each period.
     *
     * @throws InvalidInput on an empty or non-contiguous schedule, a period
     *         ending on or before the step-in, a step-in before the trade
     *         date's end, or a first period starting after the step-in.
     */
    CreditDefaultSwap to_time_axis(const DatedCds &cds,
                                   const DayCounter &curve_basis = Actual365Fixed::instance());

} // namespace quantModeling

#endif
