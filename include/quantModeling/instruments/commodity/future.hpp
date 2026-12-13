#ifndef QM_INSTRUMENTS_COMMODITY_FUTURE_HPP
#define QM_INSTRUMENTS_COMMODITY_FUTURE_HPP

#include "quantModeling/instruments/base.hpp"

namespace quantModeling
{

    /**
     * @brief Commodity futures contract maturing at T, entered at the
     *        futures price `strike`.
     *
     * Marked to market daily, so a position's value is its variation margin
     * to date, undiscounted: notional x (F_{T,0} - strike). With strike = 0
     * the NPV is the futures price itself. (CommodityForward is the
     * discounted, settled-at-T contract.)
     */
    struct CommodityFuture final : Instrument
    {
        Time maturity;
        Real strike = 0.0;
        Real notional = 1.0;

        CommodityFuture(Time T, Real K = 0.0, Real N = 1.0)
            : maturity(T), strike(K), notional(N) {}

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

} // namespace quantModeling

#endif // QM_INSTRUMENTS_COMMODITY_FUTURE_HPP
