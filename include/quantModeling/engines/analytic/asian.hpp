#ifndef ENGINE_ANALYTIC_ASIAN_HPP
#define ENGINE_ANALYTIC_ASIAN_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/asian.hpp"
#include "quantModeling/instruments/equity/barrier.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/future.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/fixed_rate_bond.hpp"
#include "quantModeling/instruments/rates/zero_coupon_bond.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>

namespace quantModeling
{
    /**
     * Turnbull-Wakeman's approximation of the arithmetic Asian under
     * Black-Scholes: a lognormal with the first two moments of the
     * continuous average. An approximation, kept as such: it is always high,
     * from +0.12 % to +2.6 % on Linetsky's (2004) cases as sigma^2 T grows
     * (#493). The exact engine is BSArithmeticAsianPdeEngine
     * (engines/pde/asian_vecer.hpp), the API's default.
     */
    class BSEuroArithmeticAsianAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;

        void visit(const AsianOption &) override;
        void visit(const VanillaOption &) override
        {
            throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support Vanilla options");
        }
        void visit(const EquityFuture &) override;
        void visit(const ZeroCouponBond &) override
        {
            throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support bonds.");
        }
        void visit(const FixedRateBond &) override
        {
            throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support bonds.");
        }
        void visit(const BarrierOption &) override
        {
            throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support barrier options.");
        }
        void visit(const DigitalOption &) override
        {
            throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support digital options.");
        }

      private:
        static void validate(const AsianOption &);
    };

    /**
     * Analytic pricing engine for European-style geometric Asian options.
     *
     * Geometric Asian options have a closed-form solution under Black-Scholes
     * assumptions. The effective volatility and drift are adjusted to match
     * the properties of the geometric average.
     */
    class BSEuroGeometricAsianAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;

        void visit(const AsianOption &opt) override;
        void visit(const VanillaOption &) override
        {
            throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support Vanilla options");
        }
        void visit(const EquityFuture &) override;
        void visit(const ZeroCouponBond &) override
        {
            throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support bonds.");
        }
        void visit(const FixedRateBond &) override
        {
            throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support bonds.");
        }
        void visit(const BarrierOption &) override
        {
            throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support barrier options.");
        }
        void visit(const DigitalOption &) override
        {
            throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support digital options.");
        }

      private:
        static void validate(const AsianOption &opt);
    };

} // namespace quantModeling

#endif
