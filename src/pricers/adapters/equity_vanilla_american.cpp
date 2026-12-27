#include "quantModeling/pricers/adapters/equity_vanilla_american.hpp"

#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/engines/tree/binomial.hpp"
#include "quantModeling/engines/tree/trinomial.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include <memory>

namespace quantModeling
{
    PricingResult price_equity_vanilla_american_bs(const AmericanVanillaBSInput &in, EngineKind engine)
    {
        // The Monte Carlo (Longstaff-Schwartz) is the library's american-call
        // and american-put scripts (WP 36 lot 6).
        auto payoff = std::make_shared<PlainVanillaPayoff>(
            in.is_call ? OptionType::Call : OptionType::Put,
            static_cast<Real>(in.strike));

        auto exercise = std::make_shared<AmericanExercise>(
            static_cast<Real>(in.maturity));

        VanillaOption opt(payoff, exercise, 1.0);

        auto model = std::make_shared<BlackScholesModel>(
            static_cast<Real>(in.spot),
            static_cast<Real>(in.rate),
            static_cast<Real>(in.dividend),
            static_cast<Real>(in.vol));

        MarketView market = {};
        PricingSettings settings;
        settings.tree_steps = in.tree_steps;
        settings.pde_space_steps = in.pde_space_steps;
        settings.pde_time_steps = in.pde_time_steps;
        settings.tree_method = in.tree_method;
        PricingContext ctx{market, settings, model};

        switch (engine)
        {
            case EngineKind::Analytic:
            {
                // Andersen-Lake-Offengenden (#486): the exercise boundary's
                // integral equation by spectral collocation, about 1e-10.
                BSAmericanAloEngine alo_engine(ctx);
                return price(opt, alo_engine);
            }
            case EngineKind::BinomialTree:
            {
                BinomialVanillaEngine binomial_engine(ctx);
                return price(opt, binomial_engine);
            }
            case EngineKind::TrinomialTree:
            {
                TrinomialVanillaEngine trinomial_engine(ctx);
                return price(opt, trinomial_engine);
            }
            case EngineKind::PDEFiniteDifference:
            {
                PDEEngine1D pde_engine(ctx);
                return price(opt, pde_engine);
            }
            default:
                throw InvalidInput("Unsupported engine for American vanilla options");
        }
    }
} // namespace quantModeling
