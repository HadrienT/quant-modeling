#ifndef QM_ENGINES_ANALYTIC_SCHWARTZ_SMITH_HPP
#define QM_ENGINES_ANALYTIC_SCHWARTZ_SMITH_HPP

#include "quantModeling/engines/base.hpp"

namespace quantModeling
{

    /**
     * @brief Closed forms of the Schwartz-Smith (2000) model
     *        (SchwartzSmithModel, issue #525).
     *
     * - CommodityFuture: notional x (F_{T,0} - K), undiscounted (daily
     *   settlement), F_{T,0} by equation (9);
     * - CommodityForward: notional x (F_{T,0} - K) e^{-r T} (deterministic
     *   rates: the forward price is the futures price);
     * - CommodityFutureOption: Black on F_{T,0} with section 3.2's variance
     *   sigma_X^2(t, T), discounted over the expiry t;
     * - CommodityOption: the European option on the spot at T, the futures
     *   option with t = T.
     *
     * Price only: no Greeks.
     */
    class SchwartzSmithAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;
        void visit(const CommodityFuture &fut) override;
        void visit(const CommodityForward &fwd) override;
        void visit(const CommodityFutureOption &opt) override;
        void visit(const CommodityOption &opt) override;
    };

} // namespace quantModeling

#endif // QM_ENGINES_ANALYTIC_SCHWARTZ_SMITH_HPP
