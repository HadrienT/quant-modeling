#include "quantModeling/engines/tree/trinomial.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include <algorithm>
#include <cmath>
#include <vector>
#include <utility>

namespace quantModeling
{
    namespace
    {
        // One backward induction on a trinomial lattice in x = ln S, step
        // dx = sigma sqrt(3 dt) (Boyle 1986 in the log-space form of Hull &
        // White 1988 / Clewlow & Strickland 1998 §3.2). The three branches
        // sum to one, match the second moment sigma^2 dt + nu^2 dt^2 of a log
        // step, and match the forward exactly (#484):
        //   pu e^{dx} + pm + pd e^{-dx} = e^{(r - q) dt},
        // so the discounted spot is a martingale on the lattice and European
        // put-call parity holds to rounding, as on the CRR tree. Matching the
        // log mean nu dt instead, as before, left E[S] off by O(dt^2) a step
        // (parity off by 3.6e-8 at 400 steps). With pu + pd = m2 / dx^2:
        //   pu = (expm1((r - q) dt) - (m2 / dx^2) expm1(-dx)) / (2 sinh dx).
        //
        // Two buffers: node j at step i reads nodes j-1, j and j+1 of step i+1,
        // so an in-place sweep would read node j-1 already overwritten with
        // step i (issue #410: prices drifting away as steps grew, an American
        // call without dividends 20 % above Black-Scholes).
        Real trinomial_price(const VanillaOption &opt, Real S0, Real r, Real q, Real sigma, Real T, int steps,
                             Real df, bool american)
        {
            const Real dt = T / steps;
            const Real nu = r - q - 0.5 * sigma * sigma;
            const Real dx = sigma * std::sqrt(3.0 * dt);
            const Real second = (sigma * sigma * dt + nu * nu * dt * dt) / (dx * dx);
            const Real pu = (std::expm1((r - q) * dt) - second * std::expm1(-dx)) / (2.0 * std::sinh(dx));
            const Real pd = second - pu;
            const Real pm = 1.0 - second;
            if (!(pu >= 0.0 && pd >= 0.0 && pm >= 0.0))
                throw InvalidInput(
                    "Risk-neutral probabilities out of bounds. Check model parameters or reduce time step.");

            const int width = 2 * steps + 1;
            std::vector<Real> next(width), current(width);
            for (int j = -steps; j <= steps; ++j)
                next[j + steps] = (*opt.payoff)(S0 * std::exp(j * dx));

            for (int i = steps - 1; i >= 0; --i)
            {
                for (int j = -i; j <= i; ++j)
                {
                    const int idx = j + steps;
                    const Real continuation = df * (pu * next[idx + 1] + pm * next[idx] + pd * next[idx - 1]);
                    current[idx] = american ? std::max(continuation, (*opt.payoff)(S0 * std::exp(j * dx)))
                                            : continuation;
                }
                std::swap(current, next);
            }
            return next[steps];
        }
    } // namespace

    TrinomialVanillaEngine::TrinomialVanillaEngine(PricingContext ctx)
        : EngineBase(std::move(ctx)), steps_(ctx_.settings.tree_steps)
    {
        if (steps_ < 1)
            throw InvalidInput("Trinomial tree requires steps >= 1");
    }

    void TrinomialVanillaEngine::visit(const VanillaOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("TrinomialVanillaEngine");

        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real sigma = m.vol_sigma();
        const Real T = opt.exercise->dates().front();
        const bool is_american = opt.exercise->type() == ExerciseType::American;
        const Real dt = T / steps_;
        const Real df = m.discount_curve().discount(dt);

        const auto price = [&](Real spot, Real vol, Real maturity, int n)
        { return trinomial_price(opt, spot, r, q, vol, maturity, n, df, is_american); };

        const Real v0 = price(S0, sigma, T, steps_);

        PricingResult out;
        out.npv = opt.notional * v0;
        const char *exercise_label = is_american ? "American" : "European";
        out.diagnostics = std::string("Trinomial tree (Boyle) ") + exercise_label +
                          " vanilla (steps=" + std::to_string(steps_) + ")";

        // Greeks by bumping, each on its own tree.
        const Real dS = S0 * 0.01;
        const Real v_up = price(S0 + dS, sigma, T, steps_);
        const Real v_down = price(S0 - dS, sigma, T, steps_);
        out.greeks.delta = opt.notional * (v_up - v_down) / (2.0 * dS);
        out.greeks.gamma = opt.notional * (v_up - 2.0 * v0 + v_down) / (dS * dS);

        const Real dsigma = 0.01;
        out.greeks.vega = opt.notional * (price(S0, sigma + dsigma, T, steps_) - v0) / dsigma;

        // Theta: the same tree one step shorter (same dt).
        if (steps_ > 1)
            out.greeks.theta = -opt.notional * (v0 - price(S0, sigma, T - dt, steps_ - 1)) / dt;

        res_ = out;
    }

    void TrinomialVanillaEngine::visit(const AsianOption &)
    {
        throw UnsupportedInstrument("TrinomialVanillaEngine does not support Asian options.");
    }

    void TrinomialVanillaEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("TrinomialVanillaEngine does not support equity futures.");
    }

    void TrinomialVanillaEngine::visit(const ZeroCouponBond &)
    {
        throw UnsupportedInstrument("TrinomialVanillaEngine does not support bonds.");
    }

    void TrinomialVanillaEngine::visit(const FixedRateBond &)
    {
        throw UnsupportedInstrument("TrinomialVanillaEngine does not support bonds.");
    }

    void TrinomialVanillaEngine::visit(const BarrierOption &)
    {
        throw UnsupportedInstrument("TrinomialVanillaEngine does not support barrier options.");
    }

    void TrinomialVanillaEngine::visit(const DigitalOption &)
    {
        throw UnsupportedInstrument(
            "TrinomialVanillaEngine does not support digital options. "
            "Use BSDigitalAnalyticEngine instead.");
    }

    void TrinomialVanillaEngine::validate(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt);
    }
} // namespace quantModeling
