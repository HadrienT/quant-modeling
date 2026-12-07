
#ifndef INSTRUMENT_BASE_HPP
#define INSTRUMENT_BASE_HPP
#include <quantModeling/core/types.hpp>

#include <algorithm>

#include <vector>
namespace quantModeling
{
    struct VanillaOption; // fwd
    struct AsianOption;
    struct BarrierOption;
    struct DigitalOption;
    struct LookbackOption;
    struct BasketOption;
    struct EquityFuture;
    struct ZeroCouponBond;
    struct FixedRateBond;
    struct BondOption;
    struct CapFloor;
    struct AutocallNote;
    struct MountainOption;
    struct Caplet;
    struct VarianceSwap;
    struct VolatilitySwap;
    struct DispersionSwap;
    struct FXForward;
    struct FXOption;
    struct CrossCurrencySwap;
    struct CommodityForward;
    struct CommodityOption;
    struct WorstOfOption;
    struct BestOfOption;
    struct CreditDefaultSwap;
    struct InterestRateSwap;
    struct Swaption;
    struct BermudanSwaption;

    enum class ExerciseType
    {
        European,
        American,
        Bermudan
    };

    struct IExercise
    {
        virtual ~IExercise() = default;
        virtual ExerciseType type() const = 0;
        virtual const std::vector<Time> &dates() const = 0; // year-fractions
    };

    struct EuropeanExercise final : IExercise
    {
        std::vector<Time> d_;
        explicit EuropeanExercise(Time maturity)
            : d_{maturity} {}

        ExerciseType type() const override { return ExerciseType::European; }
        const std::vector<Time> &dates() const override { return d_; }
    };

    struct AmericanExercise final : IExercise
    {
        std::vector<Time> d_;
        explicit AmericanExercise(Time maturity)
            : d_{maturity} {}

        ExerciseType type() const override { return ExerciseType::American; }
        const std::vector<Time> &dates() const override { return d_; }
    };

    /// Exercise on given dates only, the last one being the maturity.
    struct BermudanExercise final : IExercise
    {
        std::vector<Time> d_;
        /// `dates` in year fractions, sorted here; the last is the maturity.
        explicit BermudanExercise(std::vector<Time> dates)
            : d_(std::move(dates))
        {
            std::sort(d_.begin(), d_.end());
        }

        ExerciseType type() const override { return ExerciseType::Bermudan; }
        const std::vector<Time> &dates() const override { return d_; }
    };

    /// Every product defaults to UnsupportedInstrument: an engine overrides
    /// only the products it prices.
    struct IInstrumentVisitor
    {
        virtual ~IInstrumentVisitor() = default;
        virtual void visit(const VanillaOption &) { throw UnsupportedInstrument("Vanilla option is not supported by this engine."); }
        virtual void visit(const AsianOption &) { throw UnsupportedInstrument("Asian option is not supported by this engine."); }
        virtual void visit(const BarrierOption &) { throw UnsupportedInstrument("Barrier option is not supported by this engine."); }
        virtual void visit(const DigitalOption &) { throw UnsupportedInstrument("Digital option is not supported by this engine."); }
        virtual void visit(const LookbackOption &) { throw UnsupportedInstrument("Lookback option is not supported by this engine."); }
        virtual void visit(const BasketOption &) { throw UnsupportedInstrument("Basket option is not supported by this engine."); }
        virtual void visit(const BondOption &) { throw UnsupportedInstrument("Bond option is not supported by this engine."); }
        virtual void visit(const CapFloor &) { throw UnsupportedInstrument("Cap/floor is not supported by this engine."); }
        virtual void visit(const AutocallNote &) { throw UnsupportedInstrument("Autocall note is not supported by this engine."); }
        virtual void visit(const MountainOption &) { throw UnsupportedInstrument("Mountain option is not supported by this engine."); }
        virtual void visit(const Caplet &) { throw UnsupportedInstrument("Caplet is not supported by this engine."); }
        virtual void visit(const VarianceSwap &) { throw UnsupportedInstrument("Variance swap is not supported by this engine."); }
        virtual void visit(const VolatilitySwap &) { throw UnsupportedInstrument("Volatility swap is not supported by this engine."); }
        virtual void visit(const DispersionSwap &) { throw UnsupportedInstrument("Dispersion swap is not supported by this engine."); }
        virtual void visit(const FXForward &) { throw UnsupportedInstrument("FX forward is not supported by this engine."); }
        virtual void visit(const FXOption &) { throw UnsupportedInstrument("FX option is not supported by this engine."); }
        virtual void visit(const CrossCurrencySwap &) { throw UnsupportedInstrument("Cross-currency swap is not supported by this engine."); }
        virtual void visit(const CommodityForward &) { throw UnsupportedInstrument("Commodity forward is not supported by this engine."); }
        virtual void visit(const CommodityOption &) { throw UnsupportedInstrument("Commodity option is not supported by this engine."); }
        virtual void visit(const WorstOfOption &) { throw UnsupportedInstrument("Worst-of option is not supported by this engine."); }
        virtual void visit(const BestOfOption &) { throw UnsupportedInstrument("Best-of option is not supported by this engine."); }
        virtual void visit(const CreditDefaultSwap &) { throw UnsupportedInstrument("Credit default swap is not supported by this engine."); }
        virtual void visit(const InterestRateSwap &) { throw UnsupportedInstrument("Interest-rate swap is not supported by this engine."); }
        virtual void visit(const Swaption &) { throw UnsupportedInstrument("Swaption is not supported by this engine."); }
        virtual void visit(const BermudanSwaption &) { throw UnsupportedInstrument("Bermudan swaption is not supported by this engine."); }
        virtual void visit(const EquityFuture &) { throw UnsupportedInstrument("Equity future is not supported by this engine."); }
        virtual void visit(const ZeroCouponBond &) { throw UnsupportedInstrument("Zero-coupon bond is not supported by this engine."); }
        virtual void visit(const FixedRateBond &) { throw UnsupportedInstrument("Fixed-rate bond is not supported by this engine."); }
    };

    struct Instrument
    {
        virtual ~Instrument() = default;
        virtual void accept(IInstrumentVisitor &v) const = 0;
    };

    enum class OptionType
    {
        Call,
        Put
    };

    struct IPayoff
    {
        virtual ~IPayoff() = default;
        virtual OptionType type() const = 0;
        virtual Real strike() const = 0;
        virtual Real operator()(Real spot) const = 0;
    };

} // namespace quantModeling
#endif
