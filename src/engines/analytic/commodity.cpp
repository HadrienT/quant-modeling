#include "quantModeling/engines/analytic/commodity.hpp"

#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/models/commodity/commodity_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// Black '76 on the cost-of-carry forward F = S e^{(r + u - y) T}, for
        /// any number type: double, or a Jet whose derivatives are the greeks.
        template <class T>
        T black76_spot_price(const T &S, const T &sigma, const T &r, Real u, const T &y, const T &tau, Real K,
                             bool call)
        {
            using jet::normal_cdf;
            using std::exp, std::log, std::sqrt;
            const T F = S * exp((r + u - y) * tau);
            const T df = exp(-r * tau);
            const T sqrt_T = sqrt(tau);
            if (jet::value_of(sigma * sqrt_T) == 0.0) // sigma = 0 (#545): d1 is 0/0
                return closed_form::black_zero_vol_limit(call, df, F, K, sigma * sqrt_T);
            const T d1 = (log(F / K) + 0.5 * sigma * sigma * tau) / (sigma * sqrt_T);
            const T d2 = d1 - sigma * sqrt_T;
            return call ? df * (F * normal_cdf(d1) - K * normal_cdf(d2)) : df * (K * normal_cdf(-d2) - F * normal_cdf(-d1));
        }
    } // namespace

    // ─── Commodity Forward ───────────────────────────────────────────────────

    void CommodityAnalyticEngine::visit(const CommodityForward &fwd)
    {
        const auto &m = require_model<ICommodityModel>("CommodityAnalyticEngine");

        if (fwd.maturity <= 0.0)
            throw InvalidInput("CommodityForward: maturity must be > 0");
        if (fwd.strike <= 0.0)
            throw InvalidInput("CommodityForward: strike must be > 0");

        const Real T = fwd.maturity;
        const Real F = m.forward(T);
        const Real df = m.discount_curve().discount(T);

        PricingResult out;
        out.npv = fwd.notional * (F - fwd.strike) * df;
        out.diagnostics = "CommodityAnalyticEngine:Forward (F=" +
                          std::to_string(F) + ")";
        res_ = out;
    }

    // ─── Commodity Option (Black '76) ────────────────────────────────────────

    void CommodityAnalyticEngine::visit(const CommodityOption &opt)
    {
        const auto &m = require_model<ICommodityModel>("CommodityAnalyticEngine");

        if (opt.maturity <= 0.0)
            throw InvalidInput("CommodityOption: maturity must be > 0");
        if (opt.strike <= 0.0)
            throw InvalidInput("CommodityOption: strike must be > 0");

        const Real T = opt.maturity;
        const Real K = opt.strike;
        const Real sigma = m.vol_sigma();

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550), with the spot held fixed:
        // F = S e^{(r + u - y) T} moves with S, r and T (#523). The convenience
        // yield takes the yield's slot; the storage cost is a constant.
        PricingResult out;
        const auto in = closed_form::seed(m.spot(), sigma, m.rate(), m.convenience_yield(), T);
        closed_form::fill(out,
                          black76_spot_price(in.S, in.sigma, in.r, m.storage_cost(), in.q, in.T, K, opt.is_call),
                          opt.notional);

        const Real F = m.forward(T);
        if (sigma * std::sqrt(T) == 0.0)
        {
            // sigma = 0 (#545): the intrinsic value of the forward; at the
            // forward gamma is a Dirac, no number.
            if (closed_form::at_the_forward(F, K))
                out.greeks.gamma.reset();
            out.diagnostics = "CommodityAnalyticEngine:Black76 (F=" + std::to_string(F) +
                              "; sigma = 0: the intrinsic value of the forward)";
            res_ = out;
            return;
        }
        const Real d1 = (std::log(F / K) + 0.5 * sigma * sigma * T) / (sigma * std::sqrt(T));
        const Real d2 = d1 - sigma * std::sqrt(T);
        out.diagnostics = "CommodityAnalyticEngine:Black76 (F=" +
                          std::to_string(F) + ", d1=" + std::to_string(d1) +
                          ", d2=" + std::to_string(d2) + ")";
        res_ = out;
    }

} // namespace quantModeling
