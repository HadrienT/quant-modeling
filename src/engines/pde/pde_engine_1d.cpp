#include "quantModeling/engines/pde/pde_engine_1d.hpp"

#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace quantModeling
{
    PDEEngine1D::PDEEngine1D(PricingContext ctx)
        : EngineBase(std::move(ctx))
    {
        // The error estimate solves again at a quarter of the cells and
        // steps, which needs 4 cells and 1 step at least.
        if (ctx_.settings.pde_space_steps < 16)
            throw InvalidInput("PDE requires pde_space_steps >= 16");
        if (ctx_.settings.pde_time_steps < 4)
            throw InvalidInput("PDE requires pde_time_steps >= 4");
    }

    void PDEEngine1D::solve(const pde::PdeProblem1D &problem, Real notional, const std::string &label)
    {
        solve_legs({pde::PdeLeg{1.0, problem}}, notional, label);
    }

    void PDEEngine1D::solve_legs(const std::vector<pde::PdeLeg> &legs, Real notional, const std::string &label)
    {
        const auto &m = require_model<ILocalVolModel>("PDEEngine1D");
        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(ctx_.settings.pde_space_steps);
        settings.time_steps = static_cast<std::size_t>(ctx_.settings.pde_time_steps);
        settings.march.scheme = ctx_.settings.pde_scheme;
        res_ = pde::price_local_vol_pde(legs, ForwardCurve::flat(m.spot0(), m.rate_r(), m.yield_q()), m.vol(),
                                        settings, notional, label);
    }

    void PDEEngine1D::visit(const VanillaOption &opt)
    {
        if (!opt.payoff)
            throw InvalidInput("VanillaOption.payoff is null");
        if (!opt.exercise)
            throw InvalidInput("VanillaOption.exercise is null");
        const ExerciseType type = opt.exercise->type();
        if (type != ExerciseType::Bermudan)
            validate_single_maturity_vanilla(opt);
        else
        {
            if (opt.exercise->dates().empty())
                throw InvalidInput("BermudanExercise needs at least one date");
            if (!(opt.notional > 0.0))
                throw InvalidInput("Notional must be > 0");
            if (!(opt.payoff->strike() > 0.0))
                throw InvalidInput("Strike K must be > 0");
        }

        pde::PdeProblem1D p;
        const auto &dates = opt.exercise->dates();
        p.maturity = dates.back();
        if (!(p.maturity > 0.0))
            throw InvalidInput("Maturity T must be > 0");
        const auto payoff = opt.payoff;
        const auto value = [payoff](Real S)
        { return (*payoff)(S); };
        p.payoff = value;
        p.kinks = {payoff->strike()};
        std::string label = payoff->type() == OptionType::Call ? "call" : "put";
        if (type == ExerciseType::American)
        {
            p.exercise = pde::PdeExercise{value, true, {}};
            label = "American " + label;
        }
        else if (type == ExerciseType::Bermudan)
        {
            p.exercise = pde::PdeExercise{value, false, {dates.begin(), dates.end() - 1}};
            label = "Bermudan " + label + " (" + std::to_string(dates.size()) + " dates)";
        }
        else
            label = "European " + label;
        solve(p, opt.notional, label);
    }

    void PDEEngine1D::visit(const DigitalOption &opt)
    {
        if (!opt.payoff || !opt.exercise)
            throw InvalidInput("DigitalOption needs a payoff and an exercise");
        if (opt.exercise->type() != ExerciseType::European || opt.exercise->dates().size() != 1)
            throw UnsupportedInstrument("The PDE engine prices European digitals only");
        const Real K = opt.payoff->strike();
        if (!(K > 0.0))
            throw InvalidInput("Strike K must be > 0");
        if (opt.payoff_type == DigitalPayoffType::CashOrNothing && opt.cash_amount < 0.0)
            throw InvalidInput("cash_amount must be >= 0");

        pde::PdeProblem1D p;
        p.maturity = opt.exercise->dates().front();
        if (!(p.maturity > 0.0))
            throw InvalidInput("Maturity T must be > 0");
        const bool call = opt.payoff->type() == OptionType::Call;
        const bool cash = opt.payoff_type == DigitalPayoffType::CashOrNothing;
        const Real amount = opt.cash_amount;
        // The jump at K is resolved by the cell average around it (Pooley,
        // Vetzal & Forsyth 2003); the value at K itself does not matter.
        p.payoff = [=](Real S)
        {
            const bool in = call ? S > K : S < K;
            return in ? (cash ? amount : S) : 0.0;
        };
        p.kinks = {K};
        solve(p, opt.notional,
              std::string("digital ") + (cash ? "cash-or-nothing " : "asset-or-nothing ") + (call ? "call" : "put"));
    }

    void PDEEngine1D::visit(const BarrierOption &opt)
    {
        if (!opt.payoff || !opt.exercise)
            throw InvalidInput("BarrierOption needs a payoff and an exercise");
        if (opt.exercise->type() != ExerciseType::European || opt.exercise->dates().size() != 1)
            throw UnsupportedInstrument("The PDE engine prices European barriers only");
        const Real K = opt.payoff->strike();
        if (!(K > 0.0))
            throw InvalidInput("Strike K must be > 0");
        if (!(opt.barrier > 0.0))
            throw InvalidInput("Barrier level must be > 0");
        if (!(opt.notional > 0.0))
            throw InvalidInput("Notional must be > 0");
        const Time T = opt.exercise->dates().front();
        if (!(T > 0.0))
            throw InvalidInput("Maturity T must be > 0");

        pde::PdeProblem1D vanilla;
        vanilla.maturity = T;
        const auto payoff = opt.payoff;
        vanilla.payoff = [payoff](Real S)
        { return (*payoff)(S); };
        vanilla.kinks = {K};

        const bool up = opt.barrier_type == BarrierType::UpAndIn || opt.barrier_type == BarrierType::UpAndOut;
        const bool in = opt.barrier_type == BarrierType::UpAndIn || opt.barrier_type == BarrierType::DownAndIn;
        pde::PdeKnockOut ko;
        if (up)
            ko.upper = opt.barrier;
        else
            ko.lower = opt.barrier;
        ko.rebate = opt.rebate;
        // The Brownian bridge stands for continuous monitoring; without it,
        // the barrier is read on n_steps equally spaced dates (weekly, 52 a
        // year, when n_steps is 0), as the Monte Carlo route reads it.
        ko.continuous = opt.brownian_bridge;
        if (!ko.continuous)
        {
            const int n = opt.n_steps > 0 ? opt.n_steps : std::max(1, static_cast<int>(std::lround(52.0 * T)));
            for (int i = 1; i <= n; ++i)
                ko.dates.push_back(T * static_cast<Real>(i) / static_cast<Real>(n));
        }

        const char *kind = up ? (in ? "up-and-in" : "up-and-out") : (in ? "down-and-in" : "down-and-out");
        const std::string label = std::string(kind) + (payoff->type() == OptionType::Call ? " call" : " put") +
                                  (ko.continuous ? ", continuous" : ", " + std::to_string(ko.dates.size()) + " dates");

        // Already through a continuous barrier: knocked (in or out) today.
        const auto &m = require_model<ILocalVolModel>("PDEEngine1D");
        const Real S0 = m.spot0();
        const bool breached = up ? S0 >= opt.barrier : S0 <= opt.barrier;
        if (breached && ko.continuous)
        {
            if (in)
                solve(vanilla, opt.notional, label + " (already knocked in)");
            else
            {
                PricingResult out;
                out.npv = opt.notional * opt.rebate * std::exp(-m.rate_r() * T);
                out.greeks.delta = out.greeks.gamma = 0.0;
                out.diagnostics = "PDE 1D " + label + ": already knocked out, the rebate";
                res_ = out;
            }
            return;
        }
        if (in)
        {
            solve_legs(pde::knock_in_legs(vanilla, ko), opt.notional, label);
            return;
        }
        pde::PdeProblem1D p = vanilla;
        p.knock_out = ko;
        solve(p, opt.notional, label);
    }

} // namespace quantModeling
