#include "quantModeling/pricers/adapters/equity_asian.hpp"

#include "quantModeling/engines/analytic/asian.hpp"
#include "quantModeling/engines/pde/asian_vecer.hpp"
#include "quantModeling/instruments/equity/asian.hpp"
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/pricer.hpp"

#include "quantModeling/pricers/script_route.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>

namespace quantModeling
{
    std::vector<Time> asian_bs_fixing_times(Time maturity)
    {
        // round(252 T) dates evenly spaced on the script routes' hourly grid
        // (ScriptRoute::maturity: one tick is T / ticks_for(T)), the last one
        // the maturity itself.
        const int ticks = std::max(1, ticks_for(maturity));
        const int n = std::max(1, static_cast<int>(std::lround(252.0 * maturity)));
        std::set<int> dates;
        for (int k = 1; k <= n; ++k)
            dates.insert(std::max(1, static_cast<int>((static_cast<long long>(k) * ticks + n / 2) / n)));
        dates.insert(ticks);
        const double tick = maturity / static_cast<double>(ticks);
        std::vector<Time> t;
        for (int d : dates)
            t.push_back(d == ticks ? maturity : static_cast<double>(d) * tick);
        return t;
    }

    PricingResult price_equity_asian_bs(const AsianBSInput &in, EngineKind engine)
    {
        // The Monte Carlo is the library's asian-call script (WP 36 lot 6).
        if (engine == EngineKind::MonteCarlo)
            throw UnsupportedInstrument("price_equity_asian_bs: Analytic or PDEFiniteDifference");

        std::shared_ptr<IPayoff> payoff;
        if (in.average_type == AsianAverageType::Arithmetic)
        {
            payoff = std::make_shared<ArithmeticAsianPayoff>(
                in.is_call ? OptionType::Call : OptionType::Put,
                static_cast<Real>(in.strike));
        }
        else
        {
            payoff = std::make_shared<GeometricAsianPayoff>(
                in.is_call ? OptionType::Call : OptionType::Put,
                static_cast<Real>(in.strike));
        }

        auto exercise = std::make_shared<EuropeanExercise>(
            static_cast<Real>(in.maturity));

        AsianOption opt(payoff, exercise, in.average_type, 1.0);

        auto model = std::make_shared<BlackScholesModel>(
            static_cast<Real>(in.spot),
            static_cast<Real>(in.rate),
            static_cast<Real>(in.dividend),
            static_cast<Real>(in.vol));

        MarketView market = {};
        const bool use_mc = engine == EngineKind::MonteCarlo;
        PricingSettings settings = {
            use_mc ? in.n_paths : 0,
            use_mc ? in.seed : 0,
            true,
            0,  // tree_steps
            0,  // pde_space_steps
            0}; // pde_time_steps

        PricingContext ctx{market, settings, model};

        if (engine == EngineKind::PDEFiniteDifference)
        {
            // Vecer's PDE on asian_bs_fixing_times (#493).
            if (in.average_type != AsianAverageType::Arithmetic)
                throw UnsupportedInstrument(
                    "The PDE engine prices arithmetic Asians; the geometric Asian is the Analytic engine's closed form");
            BSArithmeticAsianPdeEngine pde_engine(ctx, asian_bs_fixing_times(in.maturity), in.compute_greeks);
            return price(opt, pde_engine);
        }

        if (in.average_type == AsianAverageType::Arithmetic)
        {
            // Turnbull-Wakeman: a moment-matching approximation on the
            // continuous average, up to 2.6 % high (#493).
            BSEuroArithmeticAsianAnalyticEngine analytic_engine(ctx);
            return price(opt, analytic_engine);
        }

        BSEuroGeometricAsianAnalyticEngine analytic_engine(ctx);
        return price(opt, analytic_engine);
    }

} // namespace quantModeling
