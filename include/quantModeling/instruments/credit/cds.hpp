#ifndef INSTRUMENT_CREDIT_CDS_HPP
#define INSTRUMENT_CREDIT_CDS_HPP

#include "quantModeling/instruments/base.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling
{

    /**
     * @brief A single-name credit default swap, seen from the protection
     *        buyer (O'Kane 2008, ch. 5 and 6), on the Time axis of the curves.
     *
     * Premium leg: the buyer pays `spread · accruals[i] · notional` at each
     * `payment_times[i]` if the reference entity survives to the end of
     * period i, plus, on a default inside period i, the premium accrued since
     * the start of that period. Protection leg: on a default after
     * `protection_start` the seller pays `(1 - R) · notional`. The recovery
     * rate R is a market assumption and lives with the credit curve
     * (IIntensityModel), not here: the contract does not fix it.
     *
     * Periods tile [accrual_start, maturity()]: period i runs from the end of
     * period i - 1 (accrual_start for the first) to `period_end(i)`. A
     * seasoned contract, valued between two coupon dates, has
     * accrual_start < protection_start: its first coupon is paid in full, and
     * on a default before it the premium accrued since accrual_start is due
     * (O'Kane 2008, section 6.5.1). The default members (accrual_start =
     * protection_start = 0, period ends = payment times) are a new contract
     * starting today, which is what make_cds() builds; make_standard_cds()
     * (instruments/credit/standard_cds.hpp) builds the dated ISDA contract.
     */
    struct CreditDefaultSwap final : Instrument
    {
        Real spread;                     ///< running coupon, decimal (0.01 = 100bp)
        std::vector<Time> payment_times; ///< strictly increasing; the coupons are discounted there
        std::vector<Real> accruals;      ///< day-count fraction of each period
        Real notional = 1.0;
        bool protection_buyer = true;
        /// End of each period's risk interval: survival to it earns the coupon,
        /// a default before it pays the accrued. Empty: the payment times
        /// (ISDA pays on the business-day-adjusted date, a day or more after
        /// the period's end).
        std::vector<Time> period_ends;
        /// Start of the first period; < protection_start for a seasoned contract.
        Time accrual_start = 0.0;
        /// Step-in: defaults from here on are covered, >= 0 (the curves' origin).
        Time protection_start = 0.0;

        Time period_end(std::size_t i) const { return period_ends.empty() ? payment_times[i] : period_ends[i]; }
        /// End of protection, the last period's end.
        Time maturity() const { return period_ends.empty() ? payment_times.back() : period_ends.back(); }

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

    /// A CDS paying `frequency` times a year, with a short first period when
    /// the maturity is not a whole number of periods (accruals = period
    /// lengths in years, i.e. an ACT/ACT-like basis on the Time axis). For the
    /// dated ISDA standard contract (ACT/360, IMM dates), make_standard_cds().
    CreditDefaultSwap make_cds(Time maturity, Real spread, int frequency = 4,
                               Real notional = 1.0, bool protection_buyer = true);

} // namespace quantModeling

#endif
