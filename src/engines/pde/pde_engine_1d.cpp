#include "quantModeling/engines/pde/pde_engine_1d.hpp"

#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include <string>

namespace quantModeling
{
    PDEEngine1D::PDEEngine1D(PricingContext ctx)
        : EngineBase(std::move(ctx))
    {
        if (ctx_.settings.pde_space_steps < 8)
            throw InvalidInput("PDE requires pde_space_steps >= 8");
        if (ctx_.settings.pde_time_steps < 2)
            throw InvalidInput("PDE requires pde_time_steps >= 2");
    }

    void PDEEngine1D::visit(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt, "The PDE engine prices European exercise only (American: WP 33, P1)");
        const auto &m = require_model<ILocalVolModel>("PDEEngine1D");

        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(m.spot0(), m.rate_r(), m.yield_q()),
                                            m.vol());

        pde::PdeProblem1D problem;
        problem.maturity = opt.exercise->dates().front();
        const auto payoff = opt.payoff;
        problem.payoff = [payoff](Real S)
        { return (*payoff)(S); };
        problem.kinks = {payoff->strike()};

        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(ctx_.settings.pde_space_steps);
        settings.time_steps = static_cast<std::size_t>(ctx_.settings.pde_time_steps);
        settings.march.scheme = ctx_.settings.pde_scheme;

        const pde::PdeSolution1D fine = pde::solve_pde_1d(problem, model, settings);

        pde::PdeSettings1D coarse_settings = settings;
        coarse_settings.space_intervals = settings.space_intervals / 2;
        coarse_settings.time_steps = settings.time_steps / 2;
        const pde::PdeSolution1D coarse = pde::solve_pde_1d(problem, model, coarse_settings);

        const Real N = opt.notional;
        PricingResult out;
        out.npv = N * fine.value;
        out.greeks.delta = N * fine.delta;
        out.greeks.gamma = N * fine.gamma;
        out.greeks.theta = N * fine.theta;
        out.discretisation_bias = N * (coarse.value - fine.value) / 3.0;
        out.diagnostics = std::string("PDE 1D ") +
                          (settings.march.scheme == PdeScheme::TrBdf2 ? "TR-BDF2" : "Crank-Nicolson + Rannacher") +
                          " (cells=" + std::to_string(settings.space_intervals) +
                          ", steps=" + std::to_string(settings.time_steps) + ")";
        res_ = out;
    }

} // namespace quantModeling
