#include "quantModeling/engines/pde/pde_engine_1d.hpp"

#include "quantModeling/engines/pde/pde_model_1d.hpp"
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
        const auto &m = require_model<ILocalVolModel>("PDEEngine1D");
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(m.spot0(), m.rate_r(), m.yield_q()), m.vol());

        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(ctx_.settings.pde_space_steps);
        settings.time_steps = static_cast<std::size_t>(ctx_.settings.pde_time_steps);
        settings.march.scheme = ctx_.settings.pde_scheme;

        const pde::PdeSolution1D fine = pde::solve_pde_1d(problem, model, settings);
        const auto coarser = [&](std::size_t f)
        {
            pde::PdeSettings1D c = settings;
            c.space_intervals = settings.space_intervals / f;
            c.time_steps = settings.time_steps / f;
            return pde::solve_pde_1d(problem, model, c).value;
        };
        const Real half = coarser(2);
        const Real quarter = coarser(4);

        // The discretisation bias of `fine`, Richardson-style: (half - fine)
        // / (2^p - 1), with the order p measured from the three solves
        // (2 for a smooth problem, about 1.5 with early exercise), held in
        // [1, 2]. A ratio that does not show convergence takes p = 1, the
        // larger estimate.
        const Real d1 = half - fine.value, d2 = quarter - half;
        Real order = 1.0;
        if (d1 != 0.0 && d2 / d1 > 1.0)
            order = std::clamp(std::log2(d2 / d1), Real(1.0), Real(2.0));
        const Real bias = d1 / (std::exp2(order) - 1.0);

        const Real N = notional;
        PricingResult out;
        out.npv = N * fine.value;
        out.greeks.delta = N * fine.delta;
        out.greeks.gamma = N * fine.gamma;
        out.greeks.theta = N * fine.theta;
        out.discretisation_bias = N * bias;
        char order_text[16];
        std::snprintf(order_text, sizeof order_text, "%.2f", order);
        out.diagnostics = "PDE 1D " + label + ", " +
                          (fine.scheme == PdeScheme::TrBdf2 ? "TR-BDF2" : "Crank-Nicolson + Rannacher") +
                          " (cells=" + std::to_string(settings.space_intervals) +
                          ", steps=" + std::to_string(settings.time_steps) + ", measured order " + order_text + ")";
        res_ = out;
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

} // namespace quantModeling
