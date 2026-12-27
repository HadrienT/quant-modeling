#include "quantModeling/engines/tree/binomial.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include "node_greeks.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{
    namespace
    {
        struct Terms
        {
            Real S, K, T, r, q, sigma;
            bool call, american;
        };

        Real intrinsic(const Terms &t, Real S)
        {
            return t.call ? std::max(S - t.K, 0.0) : std::max(t.K - S, 0.0);
        }

        Real Phi(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        /// The European price over tau, for Broadie-Detemple's last step.
        Real black_scholes(const Terms &t, Real S, Real tau)
        {
            const Real sd = t.sigma * std::sqrt(tau);
            const Real d1 = (std::log(S / t.K) + (t.r - t.q) * tau) / sd + 0.5 * sd;
            const Real w = t.call ? 1.0 : -1.0;
            return w * (S * std::exp(-t.q * tau) * Phi(w * d1) - t.K * std::exp(-t.r * tau) * Phi(w * (d1 - sd)));
        }

        /// Peizer & Pratt's inversion of the binomial law, method 2 (Leisen
        /// & Reimer 1996, eq. 9), for n odd.
        Real peizer_pratt(Real z, int n)
        {
            const Real a = z / (n + 1.0 / 3.0 + 0.1 / (n + 1.0));
            return 0.5 + std::copysign(0.5, z) * std::sqrt(1.0 - std::exp(-a * a * (n + 1.0 / 6.0)));
        }

        /// The option's values at the nodes of the first two steps, from the
        /// lowest spot up; step i is unset when the tree has fewer steps.
        struct FirstNodes
        {
            Real u = 0.0;
            std::array<Real, 2> step1{}; // S / u, S u
            std::array<Real, 3> step2{}; // S / u^2, S, S u^2
        };

        /// The up and down moves of a tree of n steps, and the risk-neutral
        /// probability of the up move.
        struct Moves
        {
            Real u, d, p;

            Moves(const Terms &t, int n, bool leisen_reimer)
            {
                const Real dt = t.T / n;
                const Real growth = std::exp((t.r - t.q) * dt);
                if (leisen_reimer)
                {
                    const Real sd = t.sigma * std::sqrt(t.T);
                    const Real d1 = (std::log(t.S / t.K) + (t.r - t.q) * t.T) / sd + 0.5 * sd;
                    const Real pbar = peizer_pratt(d1, n);
                    p = peizer_pratt(d1 - sd, n);
                    u = growth * pbar / p;
                    d = (growth - p * u) / (1.0 - p);
                }
                else
                {
                    u = std::exp(t.sigma * std::sqrt(dt));
                    d = 1.0 / u;
                    p = (growth - d) / (u - d);
                }
            }

            bool valid() const { return p > 0.0 && p < 1.0 && d > 0.0; }
        };

        /// One backward induction on n steps. With bbs, the values one step
        /// before maturity are the Black-Scholes price over that step (with
        /// early exercise for an American), not the tree's.
        Real induce(const Terms &t, int n, bool leisen_reimer, bool bbs, FirstNodes *first = nullptr)
        {
            const Moves moves(t, n, leisen_reimer);
            if (!moves.valid())
                throw InvalidInput("Binomial tree: risk-neutral probability out of (0, 1); add steps");
            const auto [u, d, p] = moves;
            const Real dt = t.T / n;
            const Real df = std::exp(-t.r * dt);

            // The node j of step i is S u^j d^(i-j); ratio u / d from one
            // node to the next.
            const Real ratio = u / d;
            const int last = bbs ? n - 1 : n;
            std::vector<Real> v(last + 1);
            const auto keep_first = [&](int i)
            {
                if (!first)
                    return;
                if (i == 1)
                    std::copy_n(v.begin(), 2, first->step1.begin());
                else if (i == 2)
                    std::copy_n(v.begin(), 3, first->step2.begin());
            };
            if (first)
                first->u = u;
            Real S = t.S * std::pow(d, last);
            for (int j = 0; j <= last; ++j, S *= ratio)
            {
                if (bbs)
                {
                    const Real euro = black_scholes(t, S, dt);
                    v[j] = t.american ? std::max(euro, intrinsic(t, S)) : euro;
                }
                else
                    v[j] = intrinsic(t, S);
            }
            keep_first(last);
            for (int i = last - 1; i >= 0; --i)
            {
                S = t.S * std::pow(d, i);
                for (int j = 0; j <= i; ++j, S *= ratio)
                {
                    const Real continuation = df * (p * v[j + 1] + (1.0 - p) * v[j]);
                    v[j] = t.american ? std::max(continuation, intrinsic(t, S)) : continuation;
                }
                keep_first(i);
            }
            return v[0];
        }

        /// Leisen-Reimer's trees have an odd step count.
        int odd_steps(int n)
        {
            return n % 2 == 0 ? n + 1 : n;
        }

        /// BBSR's coarse tree.
        int half_steps(int n)
        {
            return std::max(1, n / 2);
        }

        /// The price with the method's own step rule: Leisen-Reimer on an
        /// odd count, BBSR's Richardson (n P_n - m P_m) / (n - m) with
        /// m = n / 2, that is 2 P_n - P_{n/2} for n even.
        Real tree_price(const Terms &t, int n, TreeMethod method)
        {
            switch (method)
            {
                case TreeMethod::CRR:
                    return induce(t, n, false, false);
                case TreeMethod::LeisenReimer:
                    return induce(t, odd_steps(n), true, false);
                case TreeMethod::BBSR:
                {
                    const int m = half_steps(n);
                    if (m == n)
                        return induce(t, n, false, true);
                    return (n * induce(t, n, false, true) - m * induce(t, m, false, true)) / (n - m);
                }
            }
            throw InvalidInput("Binomial tree: unknown method");
        }

        /// Whether every tree `tree_price` builds has probabilities.
        bool has_probabilities(const Terms &t, int n, TreeMethod method)
        {
            switch (method)
            {
                case TreeMethod::CRR:
                    return Moves(t, n, false).valid();
                case TreeMethod::LeisenReimer:
                    return Moves(t, odd_steps(n), true).valid();
                case TreeMethod::BBSR:
                    return Moves(t, n, false).valid() && Moves(t, half_steps(n), false).valid();
            }
            return false;
        }

        std::string method_label(TreeMethod method, int n)
        {
            switch (method)
            {
                case TreeMethod::CRR:
                    return "CRR, steps=" + std::to_string(n);
                case TreeMethod::LeisenReimer:
                    return "Leisen-Reimer, steps=" + std::to_string(odd_steps(n));
                case TreeMethod::BBSR:
                    return "BBSR (Black-Scholes last step, Richardson on " + std::to_string(n) + " and " +
                           std::to_string(half_steps(n)) + " steps)";
            }
            return "";
        }
    } // namespace

    BinomialVanillaEngine::BinomialVanillaEngine(PricingContext ctx)
        : EngineBase(std::move(ctx)), steps_(ctx_.settings.tree_steps)
    {
        if (steps_ < 1)
            throw InvalidInput("Binomial tree requires steps >= 1");
    }

    void BinomialVanillaEngine::visit(const VanillaOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BinomialVanillaEngine");
        const TreeMethod method = ctx_.settings.tree_method;

        Terms t;
        t.S = m.spot0();
        t.K = opt.payoff->strike();
        t.T = opt.exercise->dates().front();
        t.r = m.rate_r();
        t.q = m.yield_q();
        t.sigma = m.vol_sigma();
        t.call = opt.payoff->type() == OptionType::Call;
        t.american = opt.exercise->type() == ExerciseType::American;

        auto price_at = [&](const Terms &x)
        { return tree_price(x, steps_, method); };
        FirstNodes first;
        const bool crr = method == TreeMethod::CRR;
        const Real v0 = crr ? induce(t, steps_, false, false, &first) : price_at(t);

        PricingResult out;
        out.npv = opt.notional * v0;
        out.diagnostics = std::string("Binomial tree (") + method_label(method, steps_) + ") " +
                          (t.american ? "American" : "European") + " vanilla";

        // Greeks by central differences of the whole tree price, the tree
        // rebuilt at each bumped input: spot 1 %, vol 1 point, rate 10 bp,
        // maturity one day (or a tenth of it when shorter). CRR's price
        // oscillates with the position of the strike between nodes, so its
        // vega and theta carry that noise; Leisen-Reimer's are smooth.
        //
        // A bumped tree can have no probabilities where the pricing tree has
        // some, at a low vol or on few steps: the greek is then unset, and the
        // price is not refused for its sake (#837). No one-sided difference:
        // the bump can be far wider than the price's own scale there, and the
        // side that is left far off (rho under 4 for 49 in testTreeGreeks).
        const auto bumped = [&](Real Terms::*field, Real h) -> std::optional<std::pair<Real, Real>>
        {
            Terms up = t, down = t;
            up.*field += h;
            down.*field -= h;
            if (!has_probabilities(up, steps_, method) || !has_probabilities(down, steps_, method))
                return std::nullopt;
            return std::pair{price_at(up), price_at(down)};
        };
        const auto slope = [&](Real Terms::*field, Real h) -> std::optional<Real>
        {
            const auto v = bumped(field, h);
            if (!v)
                return std::nullopt;
            return opt.notional * (v->first - v->second) / (2.0 * h);
        };
        if (crr)
        {
            // Divided by a squared bump, that noise made gamma up to 3 times
            // too large at the money on 200 steps, so delta and gamma are read
            // from the nodes of steps 1 and 2 of the pricing tree (#832). On
            // one or two steps the nodes of step 2 are missing or hold the
            // payoff, whose kink is not the option's gamma: it is left unset.
            out.greeks.delta = opt.notional * tree::node_delta(t.S, first.u, first.step1[0], first.step1[1]);
            if (steps_ > 2)
                out.greeks.gamma = opt.notional * tree::node_gamma(t.S, first.u * first.u, first.step2[0],
                                                                   first.step2[1], first.step2[2]);
        }
        else
        {
            const Real hS = 0.01 * t.S;
            if (const auto v = bumped(&Terms::S, hS))
            {
                const auto [vu, vd] = *v;
                out.greeks.delta = opt.notional * (vu - vd) / (2.0 * hS);
                out.greeks.gamma = opt.notional * (vu - 2.0 * v0 + vd) / (hS * hS);
            }
        }
        out.greeks.vega = slope(&Terms::sigma, std::min(0.01, 0.5 * t.sigma));
        out.greeks.rho = slope(&Terms::r, 1e-3);
        out.greeks.theta = slope(&Terms::T, std::min(1.0 / 365.0, 0.1 * t.T));
        if (out.greeks.theta)
            out.greeks.theta = -*out.greeks.theta;

        res_ = out;
    }

    void BinomialVanillaEngine::visit(const AsianOption &)
    {
        throw UnsupportedInstrument("BinomialVanillaEngine does not support Asian options.");
    }

    void BinomialVanillaEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("BinomialVanillaEngine does not support equity futures.");
    }

    void BinomialVanillaEngine::visit(const ZeroCouponBond &)
    {
        throw UnsupportedInstrument("BinomialVanillaEngine does not support bonds.");
    }

    void BinomialVanillaEngine::visit(const FixedRateBond &)
    {
        throw UnsupportedInstrument("BinomialVanillaEngine does not support bonds.");
    }

    void BinomialVanillaEngine::visit(const BarrierOption &)
    {
        throw UnsupportedInstrument("BinomialVanillaEngine does not support barrier options.");
    }

    void BinomialVanillaEngine::visit(const DigitalOption &)
    {
        throw UnsupportedInstrument(
            "BinomialVanillaEngine does not support digital options. "
            "Use BSDigitalAnalyticEngine instead.");
    }

    void BinomialVanillaEngine::validate(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt);
    }
} // namespace quantModeling
