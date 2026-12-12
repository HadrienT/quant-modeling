#include "quantModeling/engines/analytic/fx.hpp"

#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// Garman-Kohlhagen, for any number type: double, or a Jet whose
        /// derivatives are the greeks.
        template <class T>
        T garman_kohlhagen_price(const T &S, const T &sigma, const T &r_d, const T &r_f, const T &tau, Real K,
                                 bool call)
        {
            using jet::normal_cdf;
            using std::exp, std::log, std::sqrt;
            const T sqrt_T = sqrt(tau);
            const T df_d = exp(-r_d * tau);
            const T df_f = exp(-r_f * tau);
            if (jet::value_of(sigma * sqrt_T) == 0.0) // sigma = 0 (#545): d1 is 0/0
                return closed_form::black_zero_vol_limit(call, df_d, S * df_f / df_d, K, sigma * sqrt_T);
            const T d1 = (log(S / K) + (r_d - r_f + 0.5 * sigma * sigma) * tau) / (sigma * sqrt_T);
            const T d2 = d1 - sigma * sqrt_T;
            return call ? S * df_f * normal_cdf(d1) - K * df_d * normal_cdf(d2)
                        : K * df_d * normal_cdf(-d2) - S * df_f * normal_cdf(-d1);
        }
    } // namespace

    // ─── FX Forward ──────────────────────────────────────────────────────────

    void FXAnalyticEngine::visit(const FXForward &fwd)
    {
        const auto &m = require_model<ILocalVolModel>("FXAnalyticEngine");

        if (fwd.maturity <= 0.0)
            throw InvalidInput("FXForward: maturity must be > 0");
        if (fwd.strike <= 0.0)
            throw InvalidInput("FXForward: strike must be > 0");

        const Real S0 = m.spot0();    // spot FX rate
        const Real r_d = m.rate_r();  // domestic rate
        const Real r_f = m.yield_q(); // foreign rate
        const Real T = fwd.maturity;

        // F(0,T) = S0 × exp((r_d − r_f) × T)
        const Real F0 = S0 * std::exp((r_d - r_f) * T);
        const Real df = m.discount_curve().discount(T);

        PricingResult out;
        out.npv = fwd.notional * (F0 - fwd.strike) * df;
        out.diagnostics = "FXAnalyticEngine:Forward (F0=" + std::to_string(F0) + ")";
        res_ = out;
    }

    // ─── FX Option (Garman-Kohlhagen) ────────────────────────────────────────

    void FXAnalyticEngine::visit(const FXOption &opt)
    {
        const auto &m = require_model<ILocalVolModel>("FXAnalyticEngine");

        if (opt.maturity <= 0.0)
            throw InvalidInput("FXOption: maturity must be > 0");
        if (opt.strike <= 0.0)
            throw InvalidInput("FXOption: strike must be > 0");

        const Real S0 = m.spot0();
        const Real r_d = m.rate_r();
        const Real r_f = m.yield_q();
        const Real sigma = m.vol_sigma();
        const Real T = opt.maturity;
        const Real K = opt.strike;

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550): the foreign rate takes
        // the yield's slot, rho is the domestic rate's.
        PricingResult out;
        const auto in = closed_form::seed(S0, sigma, r_d, r_f, T);
        closed_form::fill(out, garman_kohlhagen_price(in.S, in.sigma, in.r, in.q, in.T, K, opt.is_call),
                          opt.notional);

        if (sigma * std::sqrt(T) == 0.0)
        {
            // sigma = 0 (#545): the intrinsic value of the forward; at the
            // forward gamma is a Dirac, no number.
            if (closed_form::at_the_forward(S0 * std::exp((r_d - r_f) * T), K))
                out.greeks.gamma.reset();
            out.diagnostics = "FXAnalyticEngine:GarmanKohlhagen (sigma = 0: the intrinsic value of the forward)";
            res_ = out;
            return;
        }
        const Real d1 = (std::log(S0 / K) + (r_d - r_f + 0.5 * sigma * sigma) * T) / (sigma * std::sqrt(T));
        const Real d2 = d1 - sigma * std::sqrt(T);
        out.diagnostics = "FXAnalyticEngine:GarmanKohlhagen (d1=" +
                          std::to_string(d1) + ", d2=" + std::to_string(d2) + ")";
        res_ = out;
    }

} // namespace quantModeling
