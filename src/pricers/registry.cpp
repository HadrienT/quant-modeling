#include "quantModeling/pricers/registry.hpp"

#include "quantModeling/pricers/adapters/bonds.hpp"
#include "quantModeling/pricers/adapters/equity_asian.hpp"
#include "quantModeling/pricers/adapters/equity_quanto.hpp"
#include "quantModeling/pricers/adapters/equity_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_digital.hpp"
#include "quantModeling/pricers/adapters/equity_future.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla_american.hpp"
#include "quantModeling/pricers/adapters/rates_short_rate.hpp"
#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"
#include "quantModeling/pricers/adapters/forward_sabr.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/adapters/commodity.hpp"
#include "quantModeling/pricers/adapters/commodity_schwartz_smith.hpp"

namespace quantModeling
{

    size_t RegistryKeyHash::operator()(const RegistryKey &key) const noexcept
    {
        const auto instrument = static_cast<size_t>(key.instrument);
        const auto model = static_cast<size_t>(key.model);
        const auto engine = static_cast<size_t>(key.engine);
        return (instrument << 16) ^ (model << 8) ^ engine;
    }

    void PricingRegistry::register_pricer(const RegistryKey &key, PricingFn fn)
    {
        registry_[key] = std::move(fn);
    }

    PricingResult PricingRegistry::price(const PricingRequest &request) const
    {
        RegistryKey key{request.instrument, request.model, request.engine};
        const auto it = registry_.find(key);
        if (it == registry_.end())
        {
            throw UnsupportedInstrument("No pricer registered for the requested instrument/model/engine.");
        }
        PricingResult result = it->second(request);
        // Sobol is the default sampler (WP 26 §5, P1c): the hand-written
        // Monte-Carlo engines that have no Sobol path run pseudo-random, and
        // say so -- the catalogue gets Sobol by becoming scripts (P3).
        if (request.engine == EngineKind::MonteCarlo && result.diagnostics.find("Sobol") == std::string::npos &&
            result.diagnostics.find("pseudo-random") == std::string::npos)
            result.diagnostics += (result.diagnostics.empty() ? "" : " | ") +
                                  std::string("pseudo-random: this engine has no Sobol path yet (Sobol is the "
                                              "default; the catalogue products get it as scripts)");
        return result;
    }

    const PricingRegistry &default_registry()
    {
        static PricingRegistry registry = []()
        {
            PricingRegistry r;

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VanillaBSInput>(request.input);
                    return price_equity_vanilla_bs(in, EngineKind::Analytic);
                });

            // ── Equity: Vanilla under the quanto model (paid in another currency) ─

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::QuantoBlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<QuantoBSInput>(request.input);
                    return price_quanto_vanilla_bs(in, EngineKind::Analytic);
                });

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::MonteCarlo},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VanillaBSInput>(request.input);
                    return price_equity_vanilla_bs(in, EngineKind::MonteCarlo);
                });

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VanillaBSInput>(request.input);
                    return price_equity_vanilla_bs(in, EngineKind::PDEFiniteDifference);
                });

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::BinomialTree},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VanillaBSInput>(request.input);
                    return price_equity_vanilla_bs(in, EngineKind::BinomialTree);
                });

            r.register_pricer(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::TrinomialTree},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VanillaBSInput>(request.input);
                    return price_equity_vanilla_bs(in, EngineKind::TrinomialTree);
                });

            r.register_pricer(
                {InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AmericanVanillaBSInput>(request.input);
                    return price_equity_vanilla_american_bs(in, EngineKind::Analytic);
                });

            r.register_pricer(
                {InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, EngineKind::BinomialTree},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AmericanVanillaBSInput>(request.input);
                    return price_equity_vanilla_american_bs(in, EngineKind::BinomialTree);
                });

            r.register_pricer(
                {InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, EngineKind::TrinomialTree},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AmericanVanillaBSInput>(request.input);
                    return price_equity_vanilla_american_bs(in, EngineKind::TrinomialTree);
                });

            r.register_pricer(
                {InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AmericanVanillaBSInput>(request.input);
                    return price_equity_vanilla_american_bs(in, EngineKind::PDEFiniteDifference);
                });

            r.register_pricer(
                {InstrumentKind::EquityAsianOption, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AsianBSInput>(request.input);
                    return price_equity_asian_bs(in, EngineKind::Analytic);
                });

            r.register_pricer(
                {InstrumentKind::EquityAsianOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<AsianBSInput>(request.input);
                    return price_equity_asian_bs(in, EngineKind::PDEFiniteDifference);
                });

            r.register_pricer(
                {InstrumentKind::EquityBarrierOption, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<BarrierBSInput>(request.input);
                    return price_equity_barrier_bs(in, EngineKind::Analytic);
                });

            r.register_pricer(
                {InstrumentKind::EquityBarrierOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<BarrierBSInput>(request.input);
                    return price_equity_barrier_bs(in, EngineKind::PDEFiniteDifference);
                });

            r.register_pricer(
                {InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<DigitalBSInput>(request.input);
                    return price_equity_digital_bs_analytic(in);
                });

            r.register_pricer(
                {InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<DigitalBSInput>(request.input);
                    return price_equity_digital_bs(in, EngineKind::PDEFiniteDifference);
                });

            r.register_pricer(
                {InstrumentKind::EquityFuture, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<EquityFutureInput>(request.input);
                    return price_equity_future_bs(in);
                });

            r.register_pricer(
                {InstrumentKind::ZeroCouponBond, ModelKind::FlatRate, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<ZeroCouponBondInput>(request.input);
                    return price_zero_coupon_bond_flat(in);
                });

            r.register_pricer(
                {InstrumentKind::FixedRateBond, ModelKind::FlatRate, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<FixedRateBondInput>(request.input);
                    return price_fixed_rate_bond_flat(in);
                });

            // ── Short-rate: ZCB ──────────────────────────────────────────────

            for (auto mk : {ModelKind::Vasicek, ModelKind::CIR, ModelKind::HullWhite})
            {
                r.register_pricer(
                    {InstrumentKind::ZeroCouponBond, mk, EngineKind::Analytic},
                    [](const PricingRequest &request)
                    {
                        const auto &in = std::get<ShortRateZCBInput>(request.input);
                        return price_zcb_short_rate(in);
                    });
            }

            // ── Short-rate: FixedRateBond ────────────────────────────────────

            for (auto mk : {ModelKind::Vasicek, ModelKind::CIR, ModelKind::HullWhite})
            {
                r.register_pricer(
                    {InstrumentKind::FixedRateBond, mk, EngineKind::Analytic},
                    [](const PricingRequest &request)
                    {
                        const auto &in = std::get<ShortRateBondInput>(request.input);
                        return price_fixed_bond_short_rate(in);
                    });
            }

            // ── Short-rate: BondOption — analytic ────────────────────────────

            for (auto mk : {ModelKind::Vasicek, ModelKind::CIR, ModelKind::HullWhite})
            {
                r.register_pricer(
                    {InstrumentKind::BondOption, mk, EngineKind::Analytic},
                    [](const PricingRequest &request)
                    {
                        const auto &in = std::get<ShortRateBondOptionInput>(request.input);
                        return price_bond_option_short_rate_analytic(in);
                    });
            }

            // ── Short-rate: CapFloor — analytic ──────────────────────────────

            for (auto mk : {ModelKind::Vasicek, ModelKind::CIR, ModelKind::HullWhite})
            {
                r.register_pricer(
                    {InstrumentKind::CapFloor, mk, EngineKind::Analytic},
                    [](const PricingRequest &request)
                    {
                        const auto &in = std::get<ShortRateCapFloorInput>(request.input);
                        return price_capfloor_short_rate_analytic(in);
                    });
            }

            // ── Short-rate: Caplet — analytic ────────────────────────────────

            for (auto mk : {ModelKind::Vasicek, ModelKind::CIR, ModelKind::HullWhite})
            {
                r.register_pricer(
                    {InstrumentKind::Caplet, mk, EngineKind::Analytic},
                    [](const PricingRequest &request)
                    {
                        const auto &in = std::get<ShortRateCapletInput>(request.input);
                        return price_caplet_short_rate_analytic(in);
                    });
            }

            // ── Volatility: Variance Swap — Analytic ─────────────────────────

            r.register_pricer(
                {InstrumentKind::VarianceSwap, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<VarianceSwapBSInput>(request.input);
                    return price_variance_swap_bs_analytic(in);
                });

            // ── Volatility: variance and volatility swaps under Heston, Bates
            //    and Merton, and the volatility swap under BS — Analytic (#506)

            r.register_pricer(
                {InstrumentKind::VolatilitySwap, ModelKind::BlackScholes, EngineKind::Analytic},
                [](const PricingRequest &request)
                { return price_volatility_swap_bs_analytic(std::get<VolatilitySwapBSInput>(request.input)); });

            const auto heston_input = [](const PricingRequest &request) -> const RealisedVarianceHestonInput &
            {
                const auto &in = std::get<RealisedVarianceHestonInput>(request.input);
                if (request.model == ModelKind::Heston && in.jump_intensity != 0.0)
                    throw InvalidInput("Heston has no jumps: a jump intensity asks for ModelKind::Bates");
                return in;
            };
            for (auto mk : {ModelKind::Heston, ModelKind::Bates})
            {
                r.register_pricer({InstrumentKind::VarianceSwap, mk, EngineKind::Analytic},
                                  [heston_input](const PricingRequest &request)
                                  { return price_variance_swap_heston_analytic(heston_input(request)); });
                r.register_pricer({InstrumentKind::VolatilitySwap, mk, EngineKind::Analytic},
                                  [heston_input](const PricingRequest &request)
                                  { return price_volatility_swap_heston_analytic(heston_input(request)); });
            }

            r.register_pricer(
                {InstrumentKind::VarianceSwap, ModelKind::MertonJumpDiffusion, EngineKind::Analytic},
                [](const PricingRequest &request)
                { return price_variance_swap_merton_analytic(std::get<RealisedVarianceMertonInput>(request.input)); });
            r.register_pricer(
                {InstrumentKind::VolatilitySwap, ModelKind::MertonJumpDiffusion, EngineKind::Analytic},
                [](const PricingRequest &request)
                { return price_volatility_swap_merton_analytic(std::get<RealisedVarianceMertonInput>(request.input)); });

            // ── Option on a forward under shifted SABR (issue #632) ─────────
            // Analytic: Hagan et al. 2002's expansion into Black-76. PDE: the
            // model's own 2D PDE, no expansion (issue #500), for long expiries
            // and large vol-of-vol, where the expansion drifts.

            r.register_pricer(
                {InstrumentKind::ForwardOption, ModelKind::SABR, EngineKind::Analytic},
                [](const PricingRequest &request)
                { return price_forward_option_sabr_analytic(std::get<ForwardOptionSABRInput>(request.input)); });
            r.register_pricer(
                {InstrumentKind::ForwardOption, ModelKind::SABR, EngineKind::PDEFiniteDifference},
                [](const PricingRequest &request)
                { return price_forward_option_sabr_pde(std::get<ForwardOptionSABRInput>(request.input)); });

            // ── FX: Forward — Analytic ───────────────────────────────────────

            r.register_pricer(
                {InstrumentKind::FXForward, ModelKind::GarmanKohlhagen, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<FXForwardInput>(request.input);
                    return price_fx_forward_analytic(in);
                });

            // ── FX: Option — Analytic (Garman-Kohlhagen) ─────────────────────

            r.register_pricer(
                {InstrumentKind::FXOption, ModelKind::GarmanKohlhagen, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<FXOptionInput>(request.input);
                    return price_fx_option_analytic(in);
                });

            // ── Commodity: Forward — Analytic ────────────────────────────────

            r.register_pricer(
                {InstrumentKind::CommodityForward, ModelKind::CommodityBlack, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<CommodityForwardInput>(request.input);
                    return price_commodity_forward_analytic(in);
                });

            // ── Commodity: Option — Analytic (Black '76) ────────────────────

            r.register_pricer(
                {InstrumentKind::CommodityOption, ModelKind::CommodityBlack, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    const auto &in = std::get<CommodityOptionInput>(request.input);
                    return price_commodity_option_analytic(in);
                });

            // ── Commodity: Schwartz-Smith futures and futures options (#525) ─

            r.register_pricer(
                {InstrumentKind::CommodityFuture, ModelKind::SchwartzSmith, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    return price_commodity_future_schwartz_smith_analytic(
                        std::get<SchwartzSmithFutureInput>(request.input));
                });
            r.register_pricer(
                {InstrumentKind::CommodityFutureOption, ModelKind::SchwartzSmith, EngineKind::Analytic},
                [](const PricingRequest &request)
                {
                    return price_commodity_future_option_schwartz_smith_analytic(
                        std::get<SchwartzSmithFutureOptionInput>(request.input));
                });
            r.register_pricer(
                {InstrumentKind::CommodityFutureOption, ModelKind::SchwartzSmith, EngineKind::MonteCarlo},
                [](const PricingRequest &request)
                {
                    return price_commodity_future_option_schwartz_smith_mc(
                        std::get<SchwartzSmithFutureOptionInput>(request.input));
                });

            return r;
        }();

        return registry;
    }

} // namespace quantModeling
