#include "quantModeling/engines/analytic/digital.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include "quantModeling/utils/stats.hpp"
#include <cmath>
#include <limits>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// Cash- or asset-or-nothing under Black-Scholes, for any number type:
        /// double, or a Jet whose derivatives are the greeks.
        template <class T>
        T digital_price(const T &S, const T &sigma, const T &r, const T &q, const T &tau, Real K, bool call,
                        bool cash, Real cash_amount)
        {
            using jet::normal_cdf;
            using std::exp, std::log, std::sqrt;
            const T stddev = sigma * sqrt(tau);
            const T d1 = (log(S / K) + (r - q + 0.5 * sigma * sigma) * tau) / stddev;
            const T d2 = d1 - stddev;
            if (cash) // c e^{-rT} N(+-d2)
                return cash_amount * exp(-r * tau) * (call ? normal_cdf(d2) : normal_cdf(-d2));
            return S * exp(-q * tau) * (call ? normal_cdf(d1) : normal_cdf(-d1)); // S e^{-qT} N(+-d1)
        }
    } // namespace

    void BSDigitalAnalyticEngine::validate(const DigitalOption &opt)
    {
        if (!opt.payoff)
            throw InvalidInput("DigitalOption: payoff is null");
        if (!opt.exercise || opt.exercise->dates().empty())
            throw InvalidInput("DigitalOption: exercise is null or has no dates");
        if (opt.notional == 0.0)
            throw InvalidInput("DigitalOption: notional must be non-zero");
        if (opt.payoff_type == DigitalPayoffType::CashOrNothing && opt.cash_amount < 0.0)
            throw InvalidInput("DigitalOption: cash_amount must be >= 0");
    }

    void BSDigitalAnalyticEngine::visit(const DigitalOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BSDigitalAnalyticEngine");

        const Real S = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real v = m.vol_sigma();
        const Real T = opt.exercise->dates().front();
        const Real K = opt.payoff->strike();
        const bool is_call = (opt.payoff->type() == OptionType::Call);

        const bool cash = opt.payoff_type == DigitalPayoffType::CashOrNothing;
        PricingResult out;
        if (v * std::sqrt(T) == 0.0)
        {
            // sigma = 0 or T = 0 (#561): d1 and d2 divide by zero, the derivatives
            // of N(+-inf) come out as inf * 0 = NaN, and at the money log(S/K) / 0
            // is 0/0. The limit of the formula instead: the payoff of the forward
            // is known, N(+-d1) and N(+-d2) tend to 1{F > K} (or 1{F < K}), 1/2 at
            // the forward, as the vanilla does (#545).
            const Real df_r = std::exp(-r * T);
            const Real df_q = std::exp(-q * T);
            const Real F = S * df_q / df_r;
            // At the forward to a few ulps: F carries the rounding of S e^{-qT} / e^{-rT}.
            const bool atm = std::abs(F - K) <= 8.0 * std::numeric_limits<Real>::epsilon() * K;
            const Real call_in = atm ? 0.5 : (F > K ? 1.0 : 0.0);
            const Real n = is_call ? call_in : 1.0 - call_in;
            const Real unit = cash ? opt.cash_amount * df_r : S * df_q; // the paying leg, discounted
            const Real value = unit * n;
            out.npv = opt.notional * value;
            if (atm)
            {
                // At the forward delta, gamma, rho and theta grow like 1 / sigma
                // (a Dirac in the spot): no finite limit, left out. Vega keeps one,
                // from d(+-d2)/dsigma = -+sqrt(T)/2 and d(+-d1)/dsigma = +-sqrt(T)/2
                // at F = K.
                const Real sign = (is_call ? 1.0 : -1.0) * (cash ? -1.0 : 1.0);
                out.greeks.vega = opt.notional * sign * unit * norm_pdf(0.0) * 0.5 * std::sqrt(T);
            }
            else
            {
                // A deterministic value, locally constant in the indicator:
                // c e^{-rT} n or S e^{-qT} n.
                out.greeks.delta = opt.notional * (cash ? 0.0 : df_q * n);
                out.greeks.gamma = 0.0;
                out.greeks.vega = 0.0;
                out.greeks.rho = opt.notional * (cash ? -T * value : 0.0);
                out.greeks.theta = opt.notional * (cash ? r : q) * value; // -dV/dT
            }
            out.diagnostics = std::string("Digital ") + (cash ? "cash-or-nothing " : "asset-or-nothing ") +
                              (is_call ? "call" : "put") + " (BS analytic): K=" + std::to_string(K) +
                              ", T=" + std::to_string(T) + "; sigma sqrt(T) = 0: the payoff of the forward";
            res_ = out;
            return;
        }

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550; they were missing before #491).
        const auto in = closed_form::seed(S, v, r, q, T);
        closed_form::fill(out, digital_price(in.S, in.sigma, in.r, in.q, in.T, K, is_call, cash, opt.cash_amount),
                          opt.notional);
        out.diagnostics = std::string("Digital ") + (cash ? "cash-or-nothing " : "asset-or-nothing ") +
                          (is_call ? "call" : "put") + " (BS analytic): " +
                          (cash ? "cash=" + std::to_string(opt.cash_amount) + ", " : std::string()) +
                          "K=" + std::to_string(K) + ", T=" + std::to_string(T);
        res_ = out;
    }

} // namespace quantModeling
