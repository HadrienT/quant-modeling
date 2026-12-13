#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"

#include "quantModeling/engines/analytic/variance_swap.hpp"
#include "quantModeling/instruments/equity/variance_swap.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/equity/jump_diffusion.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include <memory>

namespace quantModeling
{
    namespace
    {
        /// The seasoned part of an input (issue 573) on the instrument.
        template <class Swap, class Input>
        Swap seasoned(Swap swap, const Input &in)
        {
            swap.realised_sum_sq = in.realised_sum_sq;
            swap.last_fixing = in.last_fixing;
            swap.annualisation = in.annualisation;
            return swap;
        }

        template <class Engine, class Swap>
        PricingResult run(const Swap &swap, std::shared_ptr<const IModel> model)
        {
            PricingContext ctx{MarketView{}, PricingSettings{}, std::move(model)};
            Engine engine(ctx);
            return price(swap, engine);
        }

        std::shared_ptr<const IModel> bates(const RealisedVarianceHestonInput &in)
        {
            return std::make_shared<BatesModel>(in.spot, in.rate, in.dividend, in.heston,
                                                LogNormalJumps{in.jump_intensity, in.jump_mean, in.jump_vol});
        }

        std::shared_ptr<const IModel> merton(const RealisedVarianceMertonInput &in)
        {
            return std::make_shared<MertonJumpDiffusionModel>(
                in.spot, in.rate, in.dividend, in.vol, LogNormalJumps{in.jump_intensity, in.jump_mean, in.jump_vol});
        }
    } // namespace

    PricingResult price_variance_swap_bs_analytic(const VarianceSwapBSInput &in)
    {
        auto model = std::make_shared<BlackScholesModel>(in.spot, in.rate, in.dividend, in.vol);
        return run<VarianceSwapAnalyticEngine>(
            seasoned(VarianceSwap(in.maturity, in.strike_var, in.notional, in.observation_dates), in), model);
    }

    PricingResult price_volatility_swap_bs_analytic(const VolatilitySwapBSInput &in)
    {
        auto model = std::make_shared<BlackScholesModel>(in.spot, in.rate, in.dividend, in.vol);
        return run<VarianceSwapAnalyticEngine>(
            seasoned(VolatilitySwap(in.maturity, in.strike_vol, in.notional, in.observation_dates), in), model);
    }

    PricingResult price_variance_swap_heston_analytic(const RealisedVarianceHestonInput &in)
    {
        return run<HestonVarianceSwapAnalyticEngine>(
            seasoned(VarianceSwap(in.maturity, in.strike, in.notional, in.observation_dates), in), bates(in));
    }

    PricingResult price_volatility_swap_heston_analytic(const RealisedVarianceHestonInput &in)
    {
        return run<HestonVarianceSwapAnalyticEngine>(
            seasoned(VolatilitySwap(in.maturity, in.strike, in.notional, in.observation_dates), in), bates(in));
    }

    PricingResult price_variance_swap_merton_analytic(const RealisedVarianceMertonInput &in)
    {
        return run<MertonVarianceSwapAnalyticEngine>(
            seasoned(VarianceSwap(in.maturity, in.strike, in.notional, in.observation_dates), in), merton(in));
    }

    PricingResult price_volatility_swap_merton_analytic(const RealisedVarianceMertonInput &in)
    {
        return run<MertonVarianceSwapAnalyticEngine>(
            seasoned(VolatilitySwap(in.maturity, in.strike, in.notional, in.observation_dates), in), merton(in));
    }

} // namespace quantModeling
