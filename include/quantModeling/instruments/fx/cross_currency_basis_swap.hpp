#ifndef INSTRUMENT_FX_CROSS_CURRENCY_BASIS_SWAP_HPP
#define INSTRUMENT_FX_CROSS_CURRENCY_BASIS_SWAP_HPP

#include "quantModeling/instruments/base.hpp"

#include <optional>

namespace quantModeling
{

    /// Which curve of its currency a floating leg's index is read on, when
    /// the currency has two (HullWhiteCurveModel).
    enum class FloatingIndex
    {
        Projection, ///< the projection curve: Euribor
        Discount,   ///< the discount curve: the overnight rate itself, €STR
    };

    /**
     * @brief Float-for-float cross-currency swap: the two parties exchange
     *        notionals, pay each other a floating rate in the currency they
     *        received, and exchange the notionals back at maturity.
     *
     * Over a period [s, e] of length τ a leg pays N τ (L(s) + spread) at e,
     * L(s) the simple rate of its index set at s. An overnight index is
     * compounded over the period and known at e only: it is read here as the
     * rate of the period seen from its start, which has the same value at
     * every date up to s, and differs from it inside the period alone.
     *
     * The quoted basis is the spread on the foreign leg (EUR/USD: €STR + b
     * against SOFR flat).
     *
     * **Notional reset** (`resets`), the interbank standard for EUR/USD: at
     * the start of each period the domestic notional becomes the foreign one
     * at the spot of that day, and the difference with the previous one is
     * paid. The exchange rate then moves the value over one period only,
     * instead of over the whole life of the swap. It is the domestic leg that
     * resets, the dollar one.
     */
    struct CrossCurrencyBasisSwap final : Instrument
    {
        /// Final exchange of notionals. The periods are counted back from it:
        /// a maturity that is not a whole number of periods is a swap already
        /// running.
        Time maturity;
        Real foreign_notional;
        /// The domestic notional of the first period; of all of them without
        /// resets.
        Real domestic_notional;
        Real foreign_spread = 0.0; ///< the basis, over the foreign index
        Real domestic_spread = 0.0;
        int frequency = 4; ///< periods per year, both legs
        /// true: the bank receives the foreign leg and pays the domestic one.
        bool receive_foreign = true;
        bool resets = false;
        FloatingIndex foreign_index = FloatingIndex::Projection;
        FloatingIndex domestic_index = FloatingIndex::Projection;
        /// The two rates, without their spreads, set at the start of the
        /// period in progress. Needed by a swap already running, and by no
        /// other: a period that begins today is set on today's curves.
        std::optional<Real> foreign_fixing, domestic_fixing;

        CrossCurrencyBasisSwap(Time T, Real foreign_notional_, Real domestic_notional_)
            : maturity(T), foreign_notional(foreign_notional_), domestic_notional(domestic_notional_)
        {
        }

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

} // namespace quantModeling

#endif
