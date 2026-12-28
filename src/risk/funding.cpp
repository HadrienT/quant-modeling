#include "quantModeling/risk/funding.hpp"

#include "quantModeling/utils/bucketed_regression.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    Estimate recursive_fva(const ExposurePaths &funded, const std::vector<Real> &value,
                           const CreditCurve &counterparty, const CreditCurve &own, const FundingSpreads &spreads)
    {
        const std::size_t n = funded.dates(), N = funded.paths;
        if (funded.trades() != 1 || n == 0 || N == 0)
            throw InvalidInput("recursive FVA: needs the cube of one netting set (one trade)");
        if (funded.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("recursive FVA: it is a price and needs a risk-neutral simulation");
        if (!value.empty() && value.size() != N * n)
            throw InvalidInput("recursive FVA: the value before collateral needs one value per path and date");
        if (!std::isfinite(spreads.borrowing) || !std::isfinite(spreads.lending))
            throw InvalidInput("recursive FVA: the spreads must be finite");

        const std::size_t R = value.empty() ? 2 : 3;
        std::vector<Real> rows(N * R), target(N), later(N, 0.0);
        for (std::size_t k = n; k-- > 0;)
        {
            const Time t = funded.times[k];
            const Time behind = t - (k == 0 ? 0.0 : funded.times[k - 1]);
            const Time ahead = k + 1 < n ? funded.times[k + 1] - t : 0.0;
            // The first period counts for its end alone (risk/xva.hpp).
            const Time length = (k == 0 ? behind : 0.5 * behind) + 0.5 * ahead;
            const Real survival = counterparty.survival(t) * own.survival(t);
            const auto implicit = [&](Real spread)
            {
                const Real factor = 1.0 + 0.5 * ahead * spread;
                if (!(factor > 0.0))
                    throw InvalidInput("recursive FVA: a spread is too negative for the dates of the simulation");
                return factor;
            };
            const Real when_borrowing = implicit(spreads.borrowing), when_lending = implicit(spreads.lending);

            // later[p]: the costs of path p after this date, discounted to
            // today and weighted by survival. Nothing at the last date.
            const bool regress = k + 1 < n && survival > 0.0;
            BucketedRegression fit;
            Real lowest = 0.0, highest = 0.0;
            if (regress)
            {
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real weight = funded.discount_weight[p * n + k];
                    rows[p * R] = std::log(weight);
                    rows[p * R + 1] = funded.trade_values[0][p * n + k];
                    if (R == 3)
                        rows[p * R + 2] = value[p * n + k];
                    target[p] = later[p] / (weight * survival);
                }
                fit = BucketedRegressionDesign(rows, R, N, {}).fit(target);
                const auto [low, high] = std::minmax_element(target.begin(), target.end());
                lowest = *low;
                highest = *high;
            }
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real expected = regress ? std::clamp(fit(rows.data() + p * R), lowest, highest) : 0.0;
                const Real held = funded.trade_values[0][p * n + k] + expected;
                const Real cost = held > 0.0 ? spreads.borrowing * held / when_borrowing
                                             : spreads.lending * held / when_lending;
                later[p] -= length * funded.discount_weight[p * n + k] * survival * cost;
            }
        }
        Real sum = 0.0, sum2 = 0.0;
        for (const Real x : later)
        {
            sum += x;
            sum2 += x * x;
        }
        const Real count = static_cast<Real>(N);
        Estimate out;
        out.value = sum / count;
        if (N > 1)
            out.error = std::sqrt(std::max(sum2 / count - out.value * out.value, 0.0) / (count - 1.0));
        return out;
    }
} // namespace quantModeling
