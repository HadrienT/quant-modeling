#include "quantModeling/engines/analytic/black_scholes.hpp"

#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/utils/stats.hpp"
#include <cmath>
#include <limits>

namespace quantModeling
{
    namespace
    {
        /// Black-Scholes with continuous carry, for any number type: double, or
        /// a Jet whose derivatives are the greeks.
        template <class T>
        T black_scholes_price(const T &S, const T &sigma, const T &r, const T &q, const T &tau, Real K, bool call)
        {
            using jet::normal_cdf;
            using std::exp, std::log, std::sqrt;
            const T df_r = exp(-r * tau);
            const T df_q = exp(-q * tau);
            const T F = S * df_q / df_r;
            const T stddev = sigma * sqrt(tau);
            const T d1 = (log(F / K) + 0.5 * stddev * stddev) / stddev;
            const T d2 = d1 - stddev;
            return call ? df_r * (F * normal_cdf(d1) - K * normal_cdf(d2))
                        : df_r * (K * normal_cdf(-d2) - F * normal_cdf(-d1));
        }
    } // namespace

    void BSEuroVanillaAnalyticEngine::visit(const VanillaOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BSEuroVanillaAnalyticEngine");
        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real v = m.vol_sigma();

        const Real T = opt.exercise->dates().front();
        const auto &payoff = *opt.payoff;
        const OptionType type = payoff.type();
        const Real K = payoff.strike();

        // Forward and discount factors
        const Real df_r = m.discount_curve().discount(T);
        const Real df_q = std::exp(-q * T);
        const Real F = S0 * df_q / df_r; // forward under continuous carry

        const Real stddev = v * std::sqrt(T);

        PricingResult out;
        out.diagnostics = "BS analytic European vanilla (flat r,q,sigma)";

        if (stddev == 0.0)
        {
            // sigma = 0, the limit of the formula: the payoff is known, N(d1)
            // and N(d2) tend to 1{F > K} (1/2 at the money). Vega keeps a
            // finite limit at the money, S e^{-qT} sqrt(T) / sqrt(2 pi); gamma
            // has none there (a Dirac in the strike) and is left out.
            const bool call = type == OptionType::Call;
            // At the money to a few ulps: F carries the rounding of S e^{-qT} / DF.
            const bool atm = std::abs(F - K) <= 8.0 * std::numeric_limits<Real>::epsilon() * K;
            const Real in_the_money = atm ? 0.5 : (F > K ? 1.0 : 0.0); // lim N(d1) = lim N(d2)
            const Real sign = call ? 1.0 : -1.0;
            const Real n = call ? in_the_money : 1.0 - in_the_money; // lim N(+-d1) = lim N(+-d2)
            out.npv = opt.notional * df_r * std::max(sign * (F - K), 0.0);
            out.greeks.delta = opt.notional * sign * df_q * n;
            if (!atm)
                out.greeks.gamma = 0.0;
            out.greeks.vega = opt.notional * (atm ? S0 * df_q * std::sqrt(T) * norm_pdf(0.0) : 0.0);
            out.greeks.rho = opt.notional * sign * T * K * df_r * n;
            out.greeks.theta = opt.notional * sign * (-r * K * df_r + q * S0 * df_q) * n;
            out.diagnostics += "; sigma = 0: the intrinsic value of the forward";
            res_ = out;
            return;
        }

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550).
        const auto in = closed_form::seed(S0, v, r, q, T);
        closed_form::fill(out, black_scholes_price(in.S, in.sigma, in.r, in.q, in.T, K, type == OptionType::Call),
                          opt.notional);

        res_ = out;
    }

    void BSEuroVanillaAnalyticEngine::visit(const AsianOption &)
    {
        throw UnsupportedInstrument("BSEuroVanillaAnalyticEngine does not support Asian options. "
                                    "Use BSEuroArithmeticAsianAnalyticEngine or BSEuroGeometricAsianAnalyticEngine instead.");
    }

    void BSEuroVanillaAnalyticEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("BSEuroVanillaAnalyticEngine does not support equity futures.");
    }

    void BSEuroVanillaAnalyticEngine::visit(const ZeroCouponBond &)
    {
        throw UnsupportedInstrument("BSEuroVanillaAnalyticEngine does not support bonds.");
    }

    void BSEuroVanillaAnalyticEngine::visit(const FixedRateBond &)
    {
        throw UnsupportedInstrument("BSEuroVanillaAnalyticEngine does not support bonds.");
    }

    void BSEuroVanillaAnalyticEngine::visit(const BarrierOption &)
    {
        throw UnsupportedInstrument(
            "BSEuroVanillaAnalyticEngine does not support barrier options. "
            "They are priced as scripts (WP 26 P3).");
    }

    void BSEuroVanillaAnalyticEngine::visit(const DigitalOption &)
    {
        throw UnsupportedInstrument(
            "BSEuroVanillaAnalyticEngine does not support digital options. "
            "Use BSDigitalAnalyticEngine instead.");
    }

    void BSEuroVanillaAnalyticEngine::validate(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt, "Non-European exercise is not supported by this engine");
    }
} // namespace quantModeling
