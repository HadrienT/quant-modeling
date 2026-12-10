#include "quantModeling/engines/analytic/digital.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include "quantModeling/utils/stats.hpp"
#include <cmath>
#include <string>

namespace quantModeling
{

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

        // ── Black-Scholes d1, d2 ───────────────────────────────────────────────
        const Real sqrtT = std::sqrt(T);
        const Real stddev = v * sqrtT;
        const Real d1 = (std::log(S / K) + (r - q + 0.5 * v * v) * T) / stddev;
        const Real d2 = d1 - stddev;

        // ── Discount factors ──────────────────────────────────────────────────
        const Real df_r = m.discount_curve().discount(T);
        const Real df_q = std::exp(-q * T);

        // ── Price ─────────────────────────────────────────────────────────────
        Real npv = 0.0;
        std::string diag;

        if (opt.payoff_type == DigitalPayoffType::CashOrNothing)
        {
            // Call: cash * e^(-rT) * N(d2)
            // Put:  cash * e^(-rT) * N(-d2)
            const Real nd = is_call ? norm_cdf(d2) : norm_cdf(-d2);
            npv = opt.notional * opt.cash_amount * df_r * nd;
            diag = std::string("Digital cash-or-nothing ") + (is_call ? "call" : "put") +
                   " (BS analytic): cash=" + std::to_string(opt.cash_amount) +
                   ", K=" + std::to_string(K) + ", T=" + std::to_string(T);
        }
        else // AssetOrNothing
        {
            // Call: S * e^(-qT) * N(d1)
            // Put:  S * e^(-qT) * N(-d1)
            const Real nd = is_call ? norm_cdf(d1) : norm_cdf(-d1);
            npv = opt.notional * S * df_q * nd;
            diag = std::string("Digital asset-or-nothing ") + (is_call ? "call" : "put") +
                   " (BS analytic): K=" + std::to_string(K) + ", T=" + std::to_string(T);
        }

        PricingResult out;
        out.npv = npv;
        out.diagnostics = diag;

        // ── Greeks ────────────────────────────────────────────────────────────
        // Before maturity the price is smooth in every input (#491). With
        // s = sigma sqrt(T): dd/dS = 1/(S s), dd1/dsigma = -d2/sigma,
        // dd2/dsigma = -d1/sigma, dd/dr = T/s, dd_i/dT = (mu_i T - ln(S/K)) / (2 T s)
        // with mu_1,2 = r - q +- sigma^2/2. Rho moves the drift and the discount
        // factor; theta is -dV/dT, per year. Calls first, puts by parity:
        // cash call + put = c e^{-rT}, asset call + put = S e^{-qT}.
        const Real lnSK = std::log(S / K);
        const Real dd1_dT = ((r - q + 0.5 * v * v) * T - lnSK) / (2.0 * T * stddev);
        const Real dd2_dT = ((r - q - 0.5 * v * v) * T - lnSK) / (2.0 * T * stddev);
        Real delta, gamma, vega, rho, theta;
        if (opt.payoff_type == DigitalPayoffType::CashOrNothing)
        {
            const Real c = opt.cash_amount, n2 = norm_pdf(d2), N2 = norm_cdf(d2);
            delta = c * df_r * n2 / (S * stddev);
            gamma = -c * df_r * n2 * d1 / (S * S * stddev * stddev);
            vega = -c * df_r * n2 * d1 / v;
            rho = c * df_r * (-T * N2 + n2 * T / stddev);
            theta = c * df_r * (r * N2 - n2 * dd2_dT);
            if (!is_call)
            {
                delta = -delta;
                gamma = -gamma;
                vega = -vega;
                rho = -T * c * df_r - rho;
                theta = r * c * df_r - theta;
            }
        }
        else
        {
            const Real n1 = norm_pdf(d1), N1 = norm_cdf(d1);
            delta = df_q * (N1 + n1 / stddev);
            gamma = -df_q * n1 * d2 / (S * stddev * stddev);
            vega = -S * df_q * n1 * d2 / v;
            rho = S * df_q * n1 * T / stddev;
            theta = S * df_q * (q * N1 - n1 * dd1_dT);
            if (!is_call)
            {
                delta = df_q - delta;
                gamma = -gamma;
                vega = -vega;
                rho = -rho;
                theta = q * S * df_q - theta;
            }
        }
        out.greeks.delta = opt.notional * delta;
        out.greeks.gamma = opt.notional * gamma;
        out.greeks.vega = opt.notional * vega;
        out.greeks.rho = opt.notional * rho;
        out.greeks.theta = opt.notional * theta;
        res_ = out;
    }

} // namespace quantModeling
