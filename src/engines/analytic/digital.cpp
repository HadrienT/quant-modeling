#include "quantModeling/engines/analytic/digital.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include "quantModeling/utils/stats.hpp"
#include <cmath>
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

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550; they were missing before #491).
        const bool cash = opt.payoff_type == DigitalPayoffType::CashOrNothing;
        PricingResult out;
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
