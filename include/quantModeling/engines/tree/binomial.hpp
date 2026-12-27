#ifndef ENGINE_TREE_BINOMIAL_HPP
#define ENGINE_TREE_BINOMIAL_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include <cmath>
#include <vector>

namespace quantModeling
{
    /**
     * @brief Binomial tree engine for vanilla options
     *
     * The lattice is PricingSettings::tree_method (#487): Cox-Ross-Rubinstein,
     * Leisen-Reimer, or Broadie-Detemple's BBSR. It uses the model's spot,
     * rate, yield and a single volatility, on PricingSettings::tree_steps
     * steps, for European and American exercise. Greeks are central
     * differences of the tree price, with the tree rebuilt at each bump,
     * except CRR's delta and gamma: read from the nodes of the first two
     * steps (Hull 11e, section 21.1), gamma unset on fewer than 3 steps.
     * A greek whose bumped trees do not both have probabilities in (0, 1) is
     * unset; the price needs its own tree only (#837).
     */
    class BinomialVanillaEngine final : public EngineBase
    {
      public:
        explicit BinomialVanillaEngine(PricingContext ctx);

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
