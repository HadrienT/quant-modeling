#include "quantModeling/risk/leverage.hpp"

#include "live_trades.hpp"
#include "quantModeling/risk/collateral.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        /// The aggregate add-on, with the margined maturity factor where it
        /// is allowed and lowers it (LEV30.16).
        Real leverage_add_on(const std::vector<sa_ccr::Trade> &live, const CapitalInputs &in)
        {
            if (live.empty())
                return 0.0;
            const Real unmargined = sa_ccr::add_ons(live).aggregate();
            return in.margin ? std::min(unmargined, sa_ccr::add_ons(live, in.margin).aggregate()) : unmargined;
        }
    } // namespace

    LeverageProfile projected_leverage(const ExposurePaths &cube, const CapitalInputs &in, const LeverageTerms &terms,
                                       const std::vector<Real> &cost_weights)
    {
        if (cube.trades() != 1 || cube.trade_values_today.size() != 1)
            throw InvalidInput("leverage projection: the cube must hold one netting set");
        if (cube.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("leverage projection: its cost is a price and needs a risk-neutral simulation");
        if (!(terms.ratio > 0.0 && terms.ratio < 1.0))
            throw InvalidInput("leverage projection: the leverage ratio must be in (0, 1)");
        if (in.trades.empty())
            throw InvalidInput("leverage projection: the exposure measure is SA-CCR's and needs the regulatory "
                               "description of each trade");
        const std::size_t n = cube.dates(), N = cube.paths;
        if (N == 0)
            throw InvalidInput("leverage projection: the cube has no path");
        if (!cost_weights.empty() && cost_weights.size() != n)
            throw InvalidInput("leverage projection: one cost weight per date of the cube");

        std::vector<sa_ccr::Trade> live;
        const auto aged_to = [&](Time t)
        {
            live.clear();
            for (const sa_ccr::Trade &trade : in.trades)
                if (auto aged = aged_trade(trade, t))
                    live.push_back(std::move(*aged));
        };

        LeverageProfile out;
        out.times = cube.times;
        out.expected_exposure.assign(n, 0.0);
        out.expected_exposure_error.assign(n, 0.0);
        out.discounted_tier1.assign(n, 0.0);
        aged_to(0.0);
        out.exposure_today = leverage::derivative_exposure(cube.trade_values_today[0], 0.0, leverage_add_on(live, in));
        out.tier1_today = terms.ratio * out.exposure_today;

        const LiveTrades trades(in, cube.times, N);
        const Real count = static_cast<Real>(N);
        const auto error_of = [count](Real sum, Real sum2)
        {
            const Real mean = sum / count;
            return count > 1.0 ? std::sqrt(std::max(sum2 / count - mean * mean, 0.0) / (count - 1.0)) : 0.0;
        };
        std::vector<Real> path_cost(cost_weights.empty() ? 0 : N, 0.0);
        for (std::size_t i = 0; i < n; ++i)
        {
            aged_to(cube.times[i]);
            Real add_on = leverage_add_on(live, in);
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                if (trades.per_path())
                {
                    trades.on_path(p, i, live);
                    add_on = leverage_add_on(live, in);
                }
                const Real discounted = cube.discount_weight[p * n + i] *
                                        leverage::derivative_exposure(cube.trade_values[0][p * n + i], 0.0, add_on);
                sum += discounted;
                sum2 += discounted * discounted;
                if (!path_cost.empty())
                    path_cost[p] += cost_weights[i] * terms.ratio * discounted;
            }
            out.expected_exposure[i] = sum / count / cube.discount[i];
            out.expected_exposure_error[i] = error_of(sum, sum2) / cube.discount[i];
            out.discounted_tier1[i] = terms.ratio * sum / count;
        }
        Real sum = 0.0, sum2 = 0.0;
        for (const Real c : path_cost)
        {
            sum += c;
            sum2 += c * c;
        }
        if (!path_cost.empty())
            out.cost = {sum / count, error_of(sum, sum2)};
        return out;
    }

    ExposurePaths cash_margined(const ExposurePaths &paths, const Csa &csa, const std::vector<std::size_t> &trades)
    {
        Csa cash = csa;
        cash.margin_period_of_risk = 0.0;
        cash.independent_amount = 0.0;
        return collateralise(paths, cash, trades);
    }

} // namespace quantModeling
