#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/market/forward_curve.hpp"

#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>

namespace quantModeling
{
    PricingResult price_pde_local_vol(const PdeLocalVolInput &in)
    {
        if (!(in.spot > 0.0))
            throw InvalidInput("price_pde_local_vol: spot must be > 0");
        if (!(in.strike > 0.0))
            throw InvalidInput("price_pde_local_vol: strike must be > 0");
        if (!(in.maturity > 0.0))
            throw InvalidInput("price_pde_local_vol: maturity must be > 0");
        if (!(in.notional > 0.0))
            throw InvalidInput("price_pde_local_vol: notional must be > 0");
        if (in.space_steps < 16 || in.time_steps < 4)
            throw InvalidInput("price_pde_local_vol: needs space_steps >= 16 and time_steps >= 4");

        const ForwardCurve curve = in.forward_times.empty()
                                       ? ForwardCurve::flat(in.spot, in.rate, in.dividend)
                                       : ForwardCurve::from_pillars(in.spot, in.forward_times, in.forwards,
                                                                    in.forward_dfs);
        std::unique_ptr<IVolatility> vol;
        if (in.surface.sigma_loc_flat.empty())
        {
            if (!(in.vol > 0.0))
                throw InvalidInput("price_pde_local_vol: vol must be > 0 without a surface");
            vol = std::make_unique<FlatVol>(in.vol);
        }
        else
            vol = std::make_unique<GridLocalVol>(in.surface.K_grid, in.surface.T_grid, in.surface.sigma_loc_flat);

        pde::PdeProblem1D p;
        p.maturity = in.maturity;
        const bool call = in.is_call;
        const Real K = in.strike;
        if (in.fixed_payout)
        {
            const Real cash = in.cash;
            p.payoff = [cash](Real)
            { return cash; };
        }
        else if (in.digital)
        {
            const Real cash = in.cash;
            p.payoff = [=](Real S)
            { return (call ? S > K : S < K) ? cash : 0.0; };
        }
        else
            p.payoff = [=](Real S)
            { return std::max(call ? S - K : K - S, Real(0.0)); };
        if (!in.fixed_payout)
            p.kinks = {K};
        std::string label = in.fixed_payout ? std::string("fixed payout")
                                            : std::string(in.digital ? "digital " : "") + (call ? "call" : "put");

        if (in.exercise == "american" || in.exercise == "bermudan")
        {
            if (in.digital || in.fixed_payout)
                throw InvalidInput("price_pde_local_vol: early exercise is for vanillas only");
            const auto g = p.payoff;
            pde::PdeExercise ex;
            ex.value = g;
            ex.continuous = in.exercise == "american";
            if (!ex.continuous)
            {
                if (in.exercise_dates.empty())
                    throw InvalidInput("price_pde_local_vol: a Bermudan needs exercise dates");
                ex.dates = in.exercise_dates;
            }
            p.exercise = ex;
            label = in.exercise + " " + label;
        }
        else if (in.exercise != "european")
            throw InvalidInput("price_pde_local_vol: exercise is european, american or bermudan");

        std::vector<pde::PdeLeg> legs;
        const bool has_barrier = in.lower_barrier > 0.0 || in.upper_barrier > 0.0;
        if (has_barrier)
        {
            if (p.exercise)
                throw InvalidInput("price_pde_local_vol: a barrier with early exercise is not supported");
            pde::PdeKnockOut ko;
            if (in.lower_barrier > 0.0)
                ko.lower = in.lower_barrier;
            if (in.upper_barrier > 0.0)
                ko.upper = in.upper_barrier;
            ko.rebate = in.rebate;
            ko.continuous = in.monitoring_dates.empty();
            ko.dates = in.monitoring_dates;
            if (in.knock_in && ko.has_lower() && ko.has_upper())
                throw InvalidInput("price_pde_local_vol: a knock-in takes one barrier");

            // Through a barrier today: knocked in or out already (a
            // monitoring date today is the only way a discrete barrier sees
            // it, but a spot already beyond one is taken as knocked either way).
            const bool breached = (ko.has_lower() && in.spot <= ko.lower) || (ko.has_upper() && in.spot >= ko.upper);
            label += std::string(in.knock_in ? " knock-in" : " knock-out") +
                     (ko.continuous ? ", continuous" : ", " + std::to_string(ko.dates.size()) + " dates");
            if (breached)
            {
                if (!in.knock_in)
                {
                    PricingResult out;
                    out.npv = in.notional * in.rebate * curve.discount(in.maturity);
                    out.greeks.delta = out.greeks.gamma = out.greeks.theta = 0.0;
                    out.diagnostics = "PDE 1D " + label + ": already knocked out, the rebate";
                    return out;
                }
                label += " (already knocked in)";
                legs.push_back({1.0, p});
            }
            else if (in.knock_in)
                legs = pde::knock_in_legs(p, ko);
            else
            {
                p.knock_out = ko;
                legs.push_back({1.0, p});
            }
        }
        else
            legs.push_back({1.0, p});

        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(in.space_steps);
        settings.time_steps = static_cast<std::size_t>(in.time_steps);
        settings.march.scheme = in.scheme;
        pde::PdeBumps bumps;
        bumps.vega = bumps.rho = in.compute_greeks;
        return pde::price_local_vol_pde(legs, curve, *vol, settings, in.notional, label, bumps);
    }

} // namespace quantModeling
