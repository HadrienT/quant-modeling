#include "quantModeling/engines/analytic/schwartz_smith.hpp"

#include "quantModeling/instruments/commodity/forward.hpp"
#include "quantModeling/instruments/commodity/future.hpp"
#include "quantModeling/instruments/commodity/future_option.hpp"
#include "quantModeling/instruments/commodity/option.hpp"
#include "quantModeling/models/commodity/schwartz_smith.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        PricingResult option_result(const SchwartzSmithModel &m, Time t, Time T, Real K, bool call, Real notional)
        {
            if (!(t > 0.0))
                throw InvalidInput("SchwartzSmithAnalyticEngine: the option expiry must be > 0");
            if (T < t)
                throw InvalidInput("SchwartzSmithAnalyticEngine: the futures must not mature before the option expires");
            if (!(K > 0.0))
                throw InvalidInput("SchwartzSmithAnalyticEngine: the strike must be > 0");
            PricingResult out;
            out.npv = notional * m.futures_option(t, T, K, call);
            out.diagnostics = "SchwartzSmithAnalyticEngine:FuturesOption (F_T=" + std::to_string(m.futures(T)) +
                              ", sigma_X=" + std::to_string(std::sqrt(m.log_futures_variance(t, T))) + ")";
            return out;
        }
    } // namespace

    void SchwartzSmithAnalyticEngine::visit(const CommodityFuture &fut)
    {
        const auto &m = require_model<SchwartzSmithModel>("SchwartzSmithAnalyticEngine");
        if (!(fut.maturity > 0.0))
            throw InvalidInput("CommodityFuture: maturity must be > 0");
        const Real F = m.futures(fut.maturity);
        PricingResult out;
        out.npv = fut.notional * (F - fut.strike);
        out.diagnostics = "SchwartzSmithAnalyticEngine:Futures (F=" + std::to_string(F) + ", undiscounted)";
        res_ = out;
    }

    void SchwartzSmithAnalyticEngine::visit(const CommodityForward &fwd)
    {
        const auto &m = require_model<SchwartzSmithModel>("SchwartzSmithAnalyticEngine");
        if (!(fwd.maturity > 0.0))
            throw InvalidInput("CommodityForward: maturity must be > 0");
        const Real F = m.futures(fwd.maturity);
        PricingResult out;
        out.npv = fwd.notional * (F - fwd.strike) * m.discount(fwd.maturity);
        out.diagnostics = "SchwartzSmithAnalyticEngine:Forward (F=" + std::to_string(F) + ")";
        res_ = out;
    }

    void SchwartzSmithAnalyticEngine::visit(const CommodityFutureOption &opt)
    {
        const auto &m = require_model<SchwartzSmithModel>("SchwartzSmithAnalyticEngine");
        res_ = option_result(m, opt.expiry, opt.futures_maturity, opt.strike, opt.is_call, opt.notional);
    }

    void SchwartzSmithAnalyticEngine::visit(const CommodityOption &opt)
    {
        const auto &m = require_model<SchwartzSmithModel>("SchwartzSmithAnalyticEngine");
        res_ = option_result(m, opt.maturity, opt.maturity, opt.strike, opt.is_call, opt.notional);
    }

} // namespace quantModeling
