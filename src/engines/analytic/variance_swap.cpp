#include "quantModeling/engines/analytic/variance_swap.hpp"

#include "quantModeling/models/equity/local_vol_model.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace quantModeling
{

    void VarianceSwapAnalyticEngine::visit(const VarianceSwap &vs)
    {
        const auto &m = require_model<ILocalVolModel>("VarianceSwapAnalyticEngine");

        if (vs.maturity <= 0.0)
            throw InvalidInput("VarianceSwap: maturity must be > 0");
        if (vs.notional == 0.0)
            throw InvalidInput("VarianceSwap: notional must be non-zero");

        const Real sigma = m.vol_sigma();
        const Real T = vs.maturity;

        // Continuous monitoring: the fair variance is sigma^2. On a schedule
        // t_1 < ... < t_n the payoff is (1/T) sum ln^2(S_i / S_{i-1}), from
        // S_0 at t = 0, and each ln-return is N(mu dt, sigma^2 dt) with
        // mu = r - q - sigma^2 / 2, so the fair variance is exactly
        // (1/T) sum (sigma^2 dt_i + mu^2 dt_i^2) (#504).
        Real realised_var = sigma * sigma;
        if (!vs.observation_dates.empty())
        {
            std::vector<Time> dates = vs.observation_dates;
            std::sort(dates.begin(), dates.end());
            dates.erase(std::unique(dates.begin(), dates.end()), dates.end());
            if (!(dates.front() > 0.0) || dates.back() > T * (1.0 + 1e-12))
                throw InvalidInput("VarianceSwap: observation dates must lie in (0, maturity]");
            const Real mu = m.rate_r() - m.yield_q() - 0.5 * sigma * sigma;
            Real sum = 0.0, previous = 0.0;
            for (const Time t : dates)
            {
                const Real dt = t - previous;
                sum += sigma * sigma * dt + mu * mu * dt * dt;
                previous = t;
            }
            realised_var = sum / T;
        }
        const Real df = m.discount_curve().discount(T);

        PricingResult out;
        out.npv = vs.notional * (realised_var - vs.strike_var) * df;
        out.diagnostics = "VarianceSwapAnalyticEngine (BS, fair_var=" +
                          std::to_string(realised_var) + ")";
        res_ = out;
    }

} // namespace quantModeling
