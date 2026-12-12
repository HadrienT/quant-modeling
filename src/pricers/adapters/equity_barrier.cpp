#include "quantModeling/pricers/adapters/equity_barrier.hpp"

#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/engines/analytic/discrete_barrier.hpp"
#include "quantModeling/engines/pde/pde_engine_1d.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    PricingResult price_equity_barrier_bs(const BarrierBSInput &in, EngineKind engine)
    {
        const int dates = in.n_steps > 0 ? in.n_steps : std::max(1, static_cast<int>(std::lround(52.0 * in.maturity)));
        if (engine == EngineKind::Analytic)
        {
            BarrierClosedFormTerms t;
            t.type = in.barrier_type;
            t.is_call = in.is_call;
            t.spot = in.spot;
            t.strike = in.strike;
            t.barrier = in.barrier_level;
            t.rebate = in.rebate;
            t.maturity = in.maturity;
            t.rate = in.rate;
            t.dividend = in.dividend;
            t.vol = in.vol;
            if (!in.brownian_bridge)
                return discrete_barrier_quadrature(t, dates, in.compute_greeks); // exact on the dates (#490)
            PricingResult out = barrier_closed_form(t, 0);
            out.diagnostics = "Reiner-Rubinstein closed form, continuous monitoring";
            return out;
        }
        if (engine != EngineKind::PDEFiniteDifference)
            throw UnsupportedInstrument("price_equity_barrier_bs: Analytic or PDEFiniteDifference");
        auto payoff = std::make_shared<PlainVanillaPayoff>(in.is_call ? OptionType::Call : OptionType::Put, in.strike);
        auto exercise = std::make_shared<EuropeanExercise>(in.maturity);
        BarrierOption opt(payoff, exercise, in.barrier_type, in.barrier_level, in.rebate, 1.0);
        opt.n_steps = dates;
        opt.brownian_bridge = in.brownian_bridge;
        PricingSettings settings;
        settings.pde_space_steps = in.pde_space_steps;
        settings.pde_time_steps = in.pde_time_steps;
        auto model = std::make_shared<BlackScholesModel>(in.spot, in.rate, in.dividend, in.vol);
        PricingContext ctx{MarketView{}, settings, model};
        PDEEngine1D pde_engine(ctx);
        return price(opt, pde_engine);
    }

} // namespace quantModeling
