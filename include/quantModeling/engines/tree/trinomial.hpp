#ifndef ENGINE_TREE_TRINOMIAL_HPP
#define ENGINE_TREE_TRINOMIAL_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include <cmath>
#include <vector>

namespace quantModeling
{
    /**
     * @brief Trinomial tree engine for vanilla options
     *
     * Boyle's trinomial tree, in log space (dx = sigma sqrt(3 dt)):
     * - N time steps (settings.tree_steps)
     * - constant volatility: reads the model's vol_sigma(), flat r and q
     * - European and American exercise
     * - delta and gamma from the nodes of the first step (Hull 11e, section
     *   21.1), gamma unset on a single step
     * - vega and rho by central bumps; one-sided when the drift per step
     *   leaves one of the two bumped trees without probabilities, unset when
     *   it leaves neither
     * - theta from the same tree one step shorter, unset on a single step
     * - an American that the tree exercises at once has a rho and a theta of
     *   0, also where the exact price is still a little above the intrinsic
     *   value: just inside the exercise boundary, on a coarse tree
     */
    class TrinomialVanillaEngine final : public EngineBase
    {
      public:
        explicit TrinomialVanillaEngine(PricingContext ctx);

        void visit(const VanillaOption &opt) override;
        void visit(const AsianOption &) override;
        void visit(const BarrierOption &) override;
        void visit(const DigitalOption &) override;
        void visit(const EquityFuture &) override;
        void visit(const ZeroCouponBond &) override;
        void visit(const FixedRateBond &) override;

      private:
        int steps_;
        static void validate(const VanillaOption &opt);
    };
} // namespace quantModeling

#endif
