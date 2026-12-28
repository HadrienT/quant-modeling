#include "quantModeling/engines/pde/pde_pricing.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        struct ShiftedVol final : public IVolatility
        {
            ShiftedVol(const IVolatility &base, Real shift)
                : base_(base), shift_(shift) {}
            Real value(Real S, Real t) const noexcept override
            {
                return std::max(base_.value(S, t) + shift_, Real(1e-6));
            }

          private:
            const IVolatility &base_;
            Real shift_;
        };

        /// The combination's solution: values and grid Greeks add up, and
        /// the adjoint's sensitivities when asked. `grids`: each leg's grid,
        /// kept when `keep` is set, imposed when `frozen` is.
        PdeSolution1D solve_legs(const std::vector<PdeLeg> &legs, const IPdeModel1D &model,
                                 const PdeSettings1D &settings, PdeSensitivities1D *sens = nullptr,
                                 std::vector<Grid1D> *keep = nullptr, const std::vector<Grid1D> *frozen = nullptr)
        {
            PdeSolution1D sum;
            bool first = true;
            for (std::size_t k = 0; k < legs.size(); ++k)
            {
                const PdeLeg &leg = legs[k];
                PdeSensitivities1D leg_sens;
                const PdeSolution1D s = solve_pde_1d(leg.problem, model, settings, sens != nullptr ? &leg_sens : nullptr,
                                                     frozen != nullptr ? &(*frozen)[k] : nullptr);
                if (sens != nullptr)
                    sens->add(leg_sens, leg.weight);
                if (keep != nullptr)
                    keep->push_back(s.grid);
                if (first)
                {
                    sum.scheme = s.scheme;
                    sum.spot_frame = s.spot_frame;
                    first = false;
                }
                sum.value += leg.weight * s.value;
                sum.delta += leg.weight * s.delta;
                sum.gamma += leg.weight * s.gamma;
                sum.theta += leg.weight * s.theta;
            }
            return sum;
        }
    } // namespace

    std::vector<PdeLeg> knock_in_legs(const PdeProblem1D &vanilla, const PdeKnockOut &barrier)
    {
        if (vanilla.exercise)
            throw std::invalid_argument("knock_in_legs: a knock-in with early exercise is not supported");
        if (!barrier.rebates.empty())
            throw std::invalid_argument("knock_in_legs: a knock-in has one rebate, at maturity");
        PdeLeg plain{1.0, vanilla};
        PdeLeg out{-1.0, vanilla};
        const auto g = vanilla.payoff;
        const Real R = barrier.rebate;
        out.problem.payoff = [g, R](Real S)
        { return g(S) - R; };
        out.problem.knock_out = barrier;
        out.problem.knock_out->rebate = 0.0;
        return {plain, out};
    }

    std::unique_ptr<IVolatility> shifted_vol(const IVolatility &vol, Real shift)
    {
        if (const auto *flat = dynamic_cast<const FlatVol *>(&vol))
            return std::make_unique<FlatVol>(std::max(flat->sigma() + shift, Real(1e-6)));
        if (const auto *grid = dynamic_cast<const GridLocalVol *>(&vol))
            return std::make_unique<GridLocalVol>(grid->shifted(shift));
        return std::make_unique<ShiftedVol>(vol, shift);
    }

    PricingResult price_local_vol_pde(const std::vector<PdeLeg> &legs, const ForwardCurve &curve,
                                      const IVolatility &vol, const PdeSettings1D &settings, Real notional,
                                      const std::string &label, const PdeBumps &bumps,
                                      PdeSensitivities1D *sensitivities)
    {
        if (legs.empty())
            throw std::invalid_argument("price_local_vol_pde: no problem to price");
        if (settings.space_intervals < 16)
            throw std::invalid_argument("PDE requires at least 16 cells");
        if (settings.time_steps < 4)
            throw std::invalid_argument("PDE requires at least 4 time steps");

        const LocalVolPdeModel1D model(curve, vol);
        const bool adjoint = (bumps.vega || bumps.rho) && !bumps.by_bumping;
        PdeSensitivities1D sens;
        std::vector<Grid1D> grids;
        const PdeSolution1D fine = solve_legs(legs, model, settings, adjoint ? &sens : nullptr, &grids);
        const auto coarser = [&](std::size_t f)
        {
            PdeSettings1D c = settings;
            c.space_intervals = settings.space_intervals / f;
            c.time_steps = settings.time_steps / f;
            // The floor scales with the rest: the three solves then measure
            // the time error of the dated intervals too.
            c.min_steps_per_event_interval = std::max<std::size_t>(1, settings.min_steps_per_event_interval / f);
            c.min_steps_per_exercise_interval = std::max<std::size_t>(1, settings.min_steps_per_exercise_interval / f);
            return solve_legs(legs, model, c).value;
        };
        const Real half = coarser(2);
        const Real quarter = coarser(4);

        // (half - fine) / (2^p - 1), the order p measured from the three
        // solves (2 when smooth, about 1.5 with early exercise, 1 with a
        // discretely monitored barrier), held in [1, 2]. A ratio that does
        // not show convergence takes p = 1, the larger estimate.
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

        if (adjoint)
        {
            if (bumps.vega)
                out.greeks.vega = N * sens.vol_parallel;
            if (bumps.rho)
                out.greeks.rho = N * sens.rho();
            if (sensitivities != nullptr)
            {
                *sensitivities = PdeSensitivities1D{};
                sensitivities->add(sens, N);
            }
        }
        else
        {
            // The oracle: central bumps repriced on the fine solve's grids.
            const auto reprice = [&](const ForwardCurve &c, const IVolatility &v)
            { return solve_legs(legs, LocalVolPdeModel1D(c, v), settings, nullptr, nullptr, &grids).value; };
            if (bumps.vega)
            {
                const Real dv = bumps.vol_bump;
                const auto up = shifted_vol(vol, dv), dn = shifted_vol(vol, -dv);
                out.greeks.vega = N * (reprice(curve, *up) - reprice(curve, *dn)) / (2.0 * dv);
            }
            if (bumps.rho)
            {
                const Real dr = bumps.rate_bump;
                out.greeks.rho = N * (reprice(curve.shifted_fixed_cash(dr, 0.0), vol) - reprice(curve.shifted_fixed_cash(-dr, 0.0), vol)) /
                                 (2.0 * dr);
            }
        }

        char order_text[16];
        std::snprintf(order_text, sizeof order_text, "%.2f", order);
        out.diagnostics = "PDE 1D " + label + ", " +
                          (fine.scheme == PdeScheme::TrBdf2 ? "TR-BDF2" : "Crank-Nicolson + Rannacher") +
                          " (cells=" + std::to_string(settings.space_intervals) +
                          ", steps=" + std::to_string(settings.time_steps) + ", measured order " + order_text + ")";
        return out;
    }

} // namespace quantModeling::pde
