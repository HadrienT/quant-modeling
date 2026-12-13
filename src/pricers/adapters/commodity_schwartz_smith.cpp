#include "quantModeling/pricers/adapters/commodity_schwartz_smith.hpp"

#include "quantModeling/engines/analytic/schwartz_smith.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/commodity/future.hpp"
#include "quantModeling/instruments/commodity/future_option.hpp"
#include "quantModeling/models/commodity/schwartz_smith.hpp"
#include "quantModeling/models/commodity/schwartz_smith_sim_model.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include <memory>

namespace quantModeling
{
    namespace
    {
        std::shared_ptr<SchwartzSmithModel> analytic_model(const SchwartzSmithModelInput &in)
        {
            return std::make_shared<SchwartzSmithModel>(in.spot, in.rate, in.chi0, in.kappa, in.sigma_chi, in.mu_xi,
                                                        in.sigma_xi, in.rho, in.lambda_chi);
        }
    } // namespace

    PricingResult price_commodity_future_schwartz_smith_analytic(const SchwartzSmithFutureInput &in)
    {
        CommodityFuture fut(in.maturity, in.strike, in.notional);
        PricingContext ctx{MarketView{}, PricingSettings{}, analytic_model(in)};
        SchwartzSmithAnalyticEngine engine(ctx);
        return price(fut, engine);
    }

    PricingResult price_commodity_future_option_schwartz_smith_analytic(const SchwartzSmithFutureOptionInput &in)
    {
        CommodityFutureOption opt(in.strike, in.expiry, in.futures_maturity, in.is_call, in.notional);
        PricingContext ctx{MarketView{}, PricingSettings{}, analytic_model(in)};
        SchwartzSmithAnalyticEngine engine(ctx);
        return price(opt, engine);
    }

    PricingResult price_commodity_future_option_schwartz_smith_mc(const SchwartzSmithFutureOptionInput &in)
    {
        if (!(in.expiry > 0.0) || in.futures_maturity < in.expiry)
            throw InvalidInput("Schwartz-Smith futures option: needs 0 < expiry <= futures_maturity");
        if (!(in.strike > 0.0))
            throw InvalidInput("Schwartz-Smith futures option: strike must be > 0");
        if (in.n_paths <= 0)
            throw InvalidInput("Schwartz-Smith futures option: n_paths must be > 0");
        const CommodityFutureOption opt(in.strike, in.expiry, in.futures_maturity, in.is_call, in.notional);
        SimulatableCommodityFutureOption<Real> product(opt);
        SchwartzSmithSimModel<Real> model(in.spot, in.rate, in.chi0, in.kappa, in.sigma_chi, in.mu_xi, in.sigma_xi,
                                          in.rho, in.lambda_chi);
        PricingSettings ps;
        ps.mc_paths = in.n_paths;
        ps.mc_seed = in.seed;
        const SimulationMCResult res = simulate<Real>(product, model, ps);
        PricingResult out;
        out.npv = res.npv();
        out.mc_std_error = res.std_error();
        out.diagnostics = "SchwartzSmithSimModel:FuturesOption (exact simulation; " + res.diagnostics + ")";
        return out;
    }

} // namespace quantModeling
