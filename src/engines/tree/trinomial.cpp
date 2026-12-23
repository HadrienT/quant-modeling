#include "quantModeling/engines/tree/trinomial.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include "node_greeks.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace quantModeling
{
    namespace
    {
        // The branch probabilities of a trinomial lattice in x = ln S, step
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
        struct Branches
        {
            Real dx, pu, pm, pd;

            Branches(Real r, Real q, Real sigma, Real dt)
            {
                const Real nu = r - q - 0.5 * sigma * sigma;
                dx = sigma * std::sqrt(3.0 * dt);
                const Real second = (sigma * sigma * dt + nu * nu * dt * dt) / (dx * dx);
                pu = (std::expm1((r - q) * dt) - second * std::expm1(-dx)) / (2.0 * std::sinh(dx));
                pd = second - pu;
                pm = 1.0 - second;
            }

            bool valid() const { return pu >= 0.0 && pd >= 0.0 && pm >= 0.0; }
        };

        /// The option's value at the root, and at the three nodes of step 1
        /// from the lowest spot up: S e^{-dx}, S, S e^{dx}.
        struct RootValues
        {
            Real price, dx;
            std::array<Real, 3> step1;
        };

        // One backward induction on that lattice.
        //
        // Two buffers: node j at step i reads nodes j-1, j and j+1 of step i+1,
        // so an in-place sweep would read node j-1 already overwritten with
        // step i (issue #410: prices drifting away as steps grew, an American
        // call without dividends 20 % above Black-Scholes).
        RootValues trinomial_price(const VanillaOption &opt, Real S0, Real r, Real q, Real sigma, Real T, int steps,
                                   Real df, bool american)
        {
            const Branches b(r, q, sigma, T / steps);
            const Real dx = b.dx;
            if (!b.valid())
                throw InvalidInput(
                    "Risk-neutral probabilities out of bounds. Check model parameters or reduce time step.");

            const int width = 2 * steps + 1;
            std::vector<Real> next(width), current(width);
            for (int j = -steps; j <= steps; ++j)
                next[j + steps] = (*opt.payoff)(S0 * std::exp(j * dx));

            RootValues out{.price = 0.0, .dx = dx, .step1 = {}};
            for (int i = steps - 1; i >= 0; --i)
            {
                if (i == 0)
                    out.step1 = {next[steps - 1], next[steps], next[steps + 1]};
                for (int j = -i; j <= i; ++j)
                {
                    const int idx = j + steps;
                    const Real continuation = df * (b.pu * next[idx + 1] + b.pm * next[idx] + b.pd * next[idx - 1]);
                    current[idx] = american ? std::max(continuation, (*opt.payoff)(S0 * std::exp(j * dx)))
                                            : continuation;
                }
                std::swap(current, next);
            }
            out.price = next[steps];
            return out;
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

        const auto price = [&](Real rate, Real vol, Real maturity, int n)
        {
            // The rate bump is parallel: it moves the discount factor too.
            const Real step_df = rate == r ? df : df * std::exp((r - rate) * dt);
            return trinomial_price(opt, S0, rate, q, vol, maturity, n, step_df, is_american);
        };

        const RootValues root = price(r, sigma, T, steps_);
        const Real v0 = root.price;

        PricingResult out;
        out.npv = opt.notional * v0;
        const char *exercise_label = is_american ? "American" : "European";
        out.diagnostics = std::string("Trinomial tree (Boyle) ") + exercise_label +
                          " vanilla (steps=" + std::to_string(steps_) + ")";

        // Delta and gamma from the three nodes of step 1 of the pricing tree
        // (#832). Hull gives these differences for the binomial tree, gamma
        // on the three nodes of its step 2; the trinomial has three from step
        // 1. On a single step the nodes hold the payoff, whose kink is not
        // the option's gamma: gamma is left unset.
        const Real ratio = std::exp(root.dx);
        const auto &[f_down, f_mid, f_up] = root.step1;
        out.greeks.delta = opt.notional * tree::node_delta(S0, ratio, f_down, f_up);
        if (steps_ > 1)
            out.greeks.gamma = opt.notional * tree::node_gamma(S0, ratio, f_down, f_mid, f_up);

        // Vega and rho: central differences, each bump on its own tree, as on
        // the binomial tree (vol 1 point, rate 10 bp). The drift per step can
        // leave a bumped lattice without probabilities: the difference is
        // one-sided when that happens to one of the two, the greek unset when
        // it happens to both. The price is not refused for a greek's sake.
        const auto slope = [&](Real d_rate, Real d_vol) -> std::optional<Real>
        {
            const bool up = Branches(r + d_rate, q, sigma + d_vol, dt).valid();
            const bool down = Branches(r - d_rate, q, sigma - d_vol, dt).valid();
            if (!up && !down)
                return std::nullopt;
            const Real v_up = up ? price(r + d_rate, sigma + d_vol, T, steps_).price : v0;
            const Real v_down = down ? price(r - d_rate, sigma - d_vol, T, steps_).price : v0;
            return opt.notional * (v_up - v_down) / ((up && down ? 2.0 : 1.0) * (d_rate + d_vol));
        };
        out.greeks.vega = slope(0.0, std::min(0.01, 0.5 * sigma));
        out.greeks.rho = slope(1e-3, 0.0);

        // Theta: the same tree one step shorter (same dt).
        if (steps_ > 1)
            out.greeks.theta = -opt.notional * (v0 - price(r, sigma, T - dt, steps_ - 1).price) / dt;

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
