#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/forward_curve.hpp"

#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// The product of a PdeLocalVolInput as legs of PDE problems (a
        /// knock-in is two), whatever the model.
        struct PdeProduct
        {
            std::vector<pde::PdeLeg> legs;
            std::string label;
            /// Set when a barrier is already breached: the rebate.
            std::optional<PricingResult> knocked_out;
        };

        PdeProduct pde_product(const PdeLocalVolInput &in, const ForwardCurve &curve)
        {
            PdeProduct product;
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
            p.cash_dividend_times = in.cash_dividend_times;
            std::string &label = product.label;
            label = in.fixed_payout ? std::string("fixed payout")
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

            std::vector<pde::PdeLeg> &legs = product.legs;
            const bool has_barrier = in.lower_barrier > 0.0 || in.upper_barrier > 0.0;
            if (has_barrier)
            {
                if (!in.cash_dividend_times.empty())
                    throw InvalidInput("price_pde_local_vol: a barrier with cash dividends is not supported");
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
                        out.diagnostics = "PDE " + label + ": already knocked out, the rebate";
                        product.knocked_out = out;
                        return product;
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

            return product;
        }

        ForwardCurve curve_of(const PdeLocalVolInput &in)
        {
            if (!in.cash_dividend_times.empty())
            {
                if (!in.forward_times.empty())
                    throw InvalidInput("PDE pricing: cash dividends build their own curve from the flat rate and "
                                       "dividend yield; forward_times must be empty");
                return cash_dividend_forward_curve(in.spot, in.rate, in.dividend, in.cash_dividend_times,
                                                   in.cash_dividend_amounts, in.maturity);
            }
            return in.forward_times.empty() ? ForwardCurve::flat(in.spot, in.rate, in.dividend)
                                            : ForwardCurve::from_pillars(in.spot, in.forward_times, in.forwards,
                                                                         in.forward_dfs);
        }

        void check(const PdeLocalVolInput &in)
        {
            if (!(in.spot > 0.0))
                throw InvalidInput("PDE pricing: spot must be > 0");
            if (!(in.strike > 0.0))
                throw InvalidInput("PDE pricing: strike must be > 0");
            if (!(in.maturity > 0.0))
                throw InvalidInput("PDE pricing: maturity must be > 0");
            if (!(in.notional > 0.0))
                throw InvalidInput("PDE pricing: notional must be > 0");
            if (in.space_steps < 16 || in.time_steps < 4)
                throw InvalidInput("PDE pricing: needs space_steps >= 16 and time_steps >= 4");
        }
    } // namespace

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

        const ForwardCurve curve = curve_of(in);
        if (!in.cash_dividend_times.empty() && !in.surface.sigma_loc_flat.empty())
            throw InvalidInput("price_pde_local_vol: cash dividends take a flat vol (a local-vol surface needs "
                               "Buehler's pure process, not implemented)");
        std::unique_ptr<IVolatility> vol;
        if (in.surface.sigma_loc_flat.empty())
        {
            if (!(in.vol > 0.0))
                throw InvalidInput("price_pde_local_vol: vol must be > 0 without a surface");
            vol = std::make_unique<FlatVol>(in.vol);
        }
        else
            vol = std::make_unique<GridLocalVol>(in.surface.K_grid, in.surface.T_grid, in.surface.sigma_loc_flat);

        const PdeProduct product = pde_product(in, curve);
        if (product.knocked_out)
            return *product.knocked_out;
        const auto &legs = product.legs;
        const auto &label = product.label;

        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(in.space_steps);
        settings.time_steps = static_cast<std::size_t>(in.time_steps);
        settings.march.scheme = in.scheme;
        pde::PdeBumps bumps;
        bumps.vega = bumps.rho = in.compute_greeks;
        pde::PdeSensitivities1D sens;
        PricingResult out = pde::price_local_vol_pde(legs, curve, *vol, settings, in.notional, label, bumps,
                                                     in.risk_report ? &sens : nullptr);
        if (in.compute_greeks && in.risk_report)
        {
            RiskReport risks;
            risks.labels = {"rate", "div"};
            risks.values = {sens.rho(), sens.dividend_rho()};
            if (sens.vol_nodes.empty())
            {
                risks.labels.push_back("vol");
                risks.values.push_back(sens.vol_parallel);
            }
            else
            {
                const std::size_t nT = in.surface.T_grid.size();
                for (std::size_t k = 0; k < sens.vol_nodes.size(); ++k)
                {
                    risks.labels.push_back("lvol[" + std::to_string(k / nT) + "," + std::to_string(k % nT) + "]");
                    risks.values.push_back(sens.vol_nodes[k]);
                }
            }
            risks.std_errors.assign(risks.values.size(), 0.0);
            out.risks = risks;
        }
        return out;
    }

    PricingResult price_pde_stoch_vol(const PdeStochVolInput &sin)
    {
        const PdeLocalVolInput &in = sin.product;
        check(in);
        if (sin.x_steps < 16 || sin.v_steps < 16 || sin.t_steps < 4)
            throw InvalidInput("price_pde_stoch_vol: needs 16 cells in x and v and 4 steps");
        const ForwardCurve curve = curve_of(in);
        const PdeProduct product = pde_product(in, curve);
        if (product.knocked_out)
            return *product.knocked_out;

        pde::PdeModel2D model;
        model.curve = curve;
        model.heston = HestonParams{sin.v0, sin.kappa, sin.theta, sin.xi, sin.rho};
        const bool slv = !sin.leverage_flat.empty();
        if (slv)
        {
            if (sin.leverage_flat.size() != sin.lev_K_grid.size() * sin.lev_T_grid.size() ||
                sin.lev_K_grid.size() < 2 || sin.lev_T_grid.size() < 2)
                throw InvalidInput("price_pde_stoch_vol: leverage_flat must be lev_K_grid x lev_T_grid");
            pde::set_staircase_leverage(model, sin.lev_K_grid, sin.lev_T_grid, sin.leverage_flat);
        }

        // The adjoint's report (#614): one more backward sweep of the fine
        // solve, about two solves' cost.
        const bool report = in.compute_greeks && in.risk_report;
        pde::PdeSensitivities2D sens;
        const auto solve = [&](int f, pde::PdeSensitivities2D *out_sens)
        {
            pde::PdeSettings2D s;
            s.x_intervals = static_cast<std::size_t>(sin.x_steps / f);
            s.v_intervals = static_cast<std::size_t>(sin.v_steps / f);
            s.time_steps = static_cast<std::size_t>(std::max(1, sin.t_steps / f));
            pde::PdeSolution2D sum;
            for (const pde::PdeLeg &leg : product.legs)
            {
                pde::PdeSensitivities2D leg_sens;
                const pde::PdeSolution2D r =
                    pde::solve_pde_2d(leg.problem, model, s, out_sens != nullptr ? &leg_sens : nullptr);
                sum.value += leg.weight * r.value;
                sum.delta += leg.weight * r.delta;
                sum.gamma += leg.weight * r.gamma;
                sum.dv0 += leg.weight * r.dv0;
                if (out_sens != nullptr)
                    out_sens->add(leg_sens, leg.weight);
            }
            return sum;
        };
        const pde::PdeSolution2D fine = solve(1, report ? &sens : nullptr);
        const Real half = solve(2, nullptr).value;
        const Real N = in.notional;
        PricingResult out;
        out.npv = N * fine.value;
        out.greeks.delta = N * fine.delta;
        out.greeks.gamma = N * fine.gamma;
        out.discretisation_bias = N * (half - fine.value) / 3.0;
        out.diagnostics = std::string("PDE 2D ") + (slv ? "SLV " : "Heston ") + product.label +
                          ", modified Craig-Sneyd (x=" + std::to_string(sin.x_steps) +
                          ", v=" + std::to_string(sin.v_steps) + ", steps=" + std::to_string(sin.t_steps) +
                          "); dV/dv0 = " + std::to_string(N * fine.dv0);
        if (report)
        {
            RiskReport risks;
            risks.labels = {"v0", "kappa", "theta", "xi", "rho", "rate", "div"};
            risks.values = {sens.v0, sens.kappa, sens.theta, sens.xi, sens.rho, sens.rate_rho(), sens.dividend_rho()};
            const std::size_t nT = sin.lev_T_grid.size();
            if (slv)
                sens.leverage.resize(sin.leverage_flat.size(), 0.0);
            for (std::size_t k = 0; k < sens.leverage.size(); ++k)
            {
                risks.labels.push_back("lev[" + std::to_string(k / nT) + "," + std::to_string(k % nT) + "]");
                risks.values.push_back(sens.leverage[k]);
            }
            for (Real &v : risks.values)
                v *= N;
            risks.std_errors.assign(risks.values.size(), 0.0);
            out.risks = risks;
        }
        return out;
    }

} // namespace quantModeling
