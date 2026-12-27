#ifndef PRICERS_REGISTRY_HPP
#define PRICERS_REGISTRY_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/pricers/inputs.hpp"

#include <functional>
#include <unordered_map>
#include <variant>

namespace quantModeling
{

    enum class InstrumentKind
    {
        EquityVanillaOption,
        EquityAmericanVanillaOption,
        EquityAsianOption,
        EquityBarrierOption,
        EquityDigitalOption,
        EquityFuture,
        ZeroCouponBond,
        FixedRateBond,
        BondOption,
        CapFloor,
        Caplet,
        VarianceSwap,
        FXForward,
        FXOption,
        CommodityForward,
        CommodityOption,
        CommodityFuture,
        CommodityFutureOption,
        VolatilitySwap,
        /// A European option on a forward (swap rate, futures price).
        ForwardOption
    };

    enum class ModelKind
    {
        BlackScholes,
        FlatRate,
        DupireLocalVol,
        Vasicek,
        CIR,
        HullWhite,
        GarmanKohlhagen,
        CommodityBlack,
        QuantoBlackScholes,
        SchwartzSmith,
        Heston,
        Bates,
        MertonJumpDiffusion,
        /// Shifted SABR on a forward (Hagan et al. 2002).
        SABR
    };

    enum class EngineKind
    {
        Analytic,
        MonteCarlo,
        BinomialTree,
        TrinomialTree,
        PDEFiniteDifference
    };

    using PricingInput = std::variant<
        VanillaBSInput,
        QuantoBSInput,
        AmericanVanillaBSInput,
        AsianBSInput,
        BarrierBSInput,
        DigitalBSInput,
        EquityFutureInput,
        ZeroCouponBondInput,
        FixedRateBondInput,
        ShortRateZCBInput,
        ShortRateBondInput,
        ShortRateBondOptionInput,
        ShortRateCapFloorInput,
        ShortRateCapletInput,
        VarianceSwapBSInput,
        FXForwardInput,
        FXOptionInput,
        CommodityForwardInput,
        CommodityOptionInput,
        SchwartzSmithFutureInput,
        SchwartzSmithFutureOptionInput,
        VolatilitySwapBSInput,
        RealisedVarianceHestonInput,
        RealisedVarianceMertonInput,
        ForwardOptionSABRInput>;

    struct PricingRequest
    {
        InstrumentKind instrument;
        ModelKind model;
        EngineKind engine;
        PricingInput input;
    };

    struct RegistryKey
    {
        InstrumentKind instrument;
        ModelKind model;
        EngineKind engine;

        bool operator==(const RegistryKey &other) const = default;
    };

    struct RegistryKeyHash
    {
        size_t operator()(const RegistryKey &key) const noexcept;
    };

    using PricingFn = std::function<PricingResult(const PricingRequest &)>;

    class PricingRegistry
    {
      public:
        void register_pricer(const RegistryKey &key, PricingFn fn);
        PricingResult price(const PricingRequest &request) const;

      private:
        std::unordered_map<RegistryKey, PricingFn, RegistryKeyHash> registry_;
    };

    const PricingRegistry &default_registry();

} // namespace quantModeling

#endif
