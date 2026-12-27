// Item G9 of blueprint/wp/23-xva.md §20 (issue #154): the flows of the
// margin period of risk that were not exchanged, read by a loop over
// (t - MPoR, t] at each reporting date (collateralised_value(), what the code
// does) against prefix sums of the path's flows (one pass over the dates,
// then one subtraction per reporting date).
//
//   build/qm_mpor_flows_bench [paths=4000] [repeats=7]
//
// The book of qm_gpu_exposure_bench (ten trades, a 10-day margin period),
// simulated once on the engine's own grid and once on a grid weekly to the
// horizon (the densest ExposureGridSettings allows); the netted values and
// flows of each path are then collateralised both ways, Withheld and
// OnlyBankPays. Prints the minimum time of the repeats, the number of grid
// dates each way reads, and how far the prefix sums move the collateralised
// values (they reassociate the sums: S(t) - S(t - MPoR) is not the window's
// own sum to the bit).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/collateral_path.hpp"

namespace qm = quantModeling;

namespace
{
    using Clock = std::chrono::steady_clock;

    qm::DiscountCurve curve(double level, double slope)
    {
        std::vector<qm::Time> times;
        std::vector<qm::Real> dfs;
        for (int k = 1; k <= 160; ++k)
        {
            const qm::Time t = 0.25 * k;
            times.push_back(t);
            dfs.push_back(std::exp(-(level + slope * (1.0 - std::exp(-t / 5.0))) * t));
        }
        return qm::DiscountCurve(times, dfs, qm::CurveExtrapolation::FlatForward);
    }

    qm::InterestRateSwap swap(const qm::HullWhiteCurveModel &m, qm::Time start, qm::Time tenor, bool payer,
                              double notional, double moneyness = 0.0)
    {
        const double par = qm::value_swap(qm::make_swap(start, tenor, 0.0, 1, 2),
                                          qm::MultiCurve{m.discount(), m.projection()})
                               .par_rate;
        return qm::make_swap(start, tenor, par + moneyness, 1, 2, notional, payer);
    }

    /// The book of qm_gpu_exposure_bench.
    void fill(qm::HullWhiteExposureEngine &engine, const qm::HullWhiteCurveModel &m)
    {
        engine.add(swap(m, 0.0, 2.0, true, 5e7));
        engine.add(swap(m, 0.0, 5.0, true, 4e7, 0.002));
        engine.add(swap(m, 0.0, 7.0, false, 3e7, -0.001));
        engine.add(swap(m, 0.0, 10.0, true, 5e7));
        engine.add(swap(m, 1.0, 10.0, true, 2e7, 0.003));
        engine.add(swap(m, 0.0, 15.0, false, 2e7));
        engine.add(swap(m, 0.0, 20.0, true, 3e7, -0.002));
        engine.add(swap(m, 2.0, 8.0, false, 2e7));
        engine.add(qm::Swaption{swap(m, 3.0, 7.0, true, 4e7, 0.002), 3.0});
        engine.add(qm::Swaption{swap(m, 5.0, 10.0, false, 3e7), 5.0}, -1.0);
    }

    qm::Csa csa()
    {
        qm::Csa c;
        c.minimum_transfer_amount = 1e5;
        c.rounding = 1e4;
        c.margin_period_of_risk = 10.0 / 250.0;
        return c;
    }

    void compare(const char *label, const qm::ExposurePaths &cube, qm::MarginPeriodCashflows mode, int repeats)
    {
        const std::size_t n = cube.dates(), N = cube.paths, K = cube.trades();
        // The netted rows, as collateralise() builds them.
        std::vector<qm::Real> value(N * n, 0.0), flow(N * n, 0.0);
        for (std::size_t k = 0; k < K; ++k)
            for (std::size_t x = 0; x < N * n; ++x)
            {
                value[x] += cube.trade_values[k][x];
                flow[x] += cube.trade_cashflows[k][x];
            }
        qm::Real today = 0.0;
        for (const qm::Real v : cube.trade_values_today)
            today += v;
        const qm::CollateralPlan plan = qm::collateral_plan(cube.times, csa(), today, mode);
        const qm::CollateralPlanView v = qm::view(plan);
        const std::size_t m = plan.reporting.size();
        long reads = 0;
        for (const int i : plan.reporting)
            reads += i - (plan.lagged[i] < 0 ? 0 : plan.lagged[i] + 1) + 1;

        std::vector<qm::Real> held(n), prefix(n), by_loop(N * m), by_prefix(N * m);
        const bool all = mode == qm::MarginPeriodCashflows::Withheld;
        double loop_secs = 1e300, prefix_secs = 1e300;
        for (int rep = 0; rep < repeats; ++rep)
        {
            const auto t0 = Clock::now();
            for (std::size_t p = 0; p < N; ++p)
            {
                const qm::Real *val = &value[p * n], *fl = &flow[p * n];
                qm::collateral_balances(v, val, held.data(), plan.held_today);
                for (std::size_t r = 0; r < m; ++r)
                    by_loop[p * m + r] =
                        qm::collateralised_value(v, static_cast<int>(r), val, fl, held.data(), plan.held_today);
            }
            const auto t1 = Clock::now();
            for (std::size_t p = 0; p < N; ++p)
            {
                const qm::Real *val = &value[p * n], *fl = &flow[p * n];
                qm::collateral_balances(v, val, held.data(), plan.held_today);
                qm::Real sum = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    sum += all ? fl[i] : qm::positive_part(fl[i]);
                    prefix[i] = sum;
                }
                for (std::size_t r = 0; r < m; ++r)
                {
                    const int i = plan.reporting[r], lagged = plan.lagged[i];
                    const qm::Real before = lagged < 0 ? 0.0 : prefix[lagged];
                    by_prefix[p * m + r] = val[i] -
                                           qm::collateral_held(v, static_cast<int>(r), held.data(), plan.held_today) +
                                           (prefix[i] - before);
                }
            }
            const auto t2 = Clock::now();
            loop_secs = std::min(loop_secs, std::chrono::duration<double>(t1 - t0).count());
            prefix_secs = std::min(prefix_secs, std::chrono::duration<double>(t2 - t1).count());
        }
        // How far the reassociated sums move: per value, against the size of
        // the collateralised values themselves (a value near zero would make
        // a relative gap of each one meaningless).
        long moved = 0;
        double worst_abs = 0.0, scale = 0.0;
        for (std::size_t x = 0; x < by_loop.size(); ++x)
        {
            const double d = std::abs(by_loop[x] - by_prefix[x]);
            moved += d != 0.0;
            worst_abs = std::max(worst_abs, d);
            scale = std::max(scale, std::abs(by_loop[x]));
        }
        std::printf("  %-14s %-12s n %4zu m %4zu  window reads %5ld (%.2f a date)  loop %8.4f s  prefix %8.4f s "
                    "(x%.2f)  moved %5.1f %%  worst %.1e (%.1e of max |V - C|)\n",
                    label, all ? "Withheld" : "OnlyBankPays", n, m, reads, static_cast<double>(reads) / m, loop_secs,
                    prefix_secs, loop_secs / prefix_secs, 100.0 * moved / static_cast<double>(by_loop.size()),
                    worst_abs, worst_abs / scale);
    }
} // namespace

int main(int argc, char **argv)
{
    const std::size_t paths = argc > 1 ? static_cast<std::size_t>(std::atof(argv[1])) : 4000;
    const int repeats = argc > 2 ? std::atoi(argv[2]) : 7;
    const qm::HullWhiteCurveModel model(0.03, 0.01, curve(0.035, 0.004), curve(0.038, 0.005));
    qm::HullWhiteExposureEngine engine(model);
    fill(engine, model);

    qm::ExposureSimulationSettings s;
    s.paths = paths;
    s.seed = 20261002;
    s.keep_cashflows = true;
    s.grid.margin_period_of_risk = csa().margin_period_of_risk;
    s.memory_limit_bytes = std::size_t{8} << 30;
    std::printf("Ten trades, 10-day margin period, %zu paths, minimum of %d runs, one thread:\n", paths, repeats);
    {
        const qm::ExposurePaths cube = engine.simulate(s);
        for (const auto mode : {qm::MarginPeriodCashflows::Withheld, qm::MarginPeriodCashflows::OnlyBankPays})
            compare("engine grid", cube, mode, repeats);
    }
    {
        qm::ExposureSimulationSettings weekly = s;
        weekly.grid.weekly_until = 20.0;
        weekly.grid.monthly_until = 20.0;
        const qm::ExposurePaths cube = engine.simulate(weekly);
        for (const auto mode : {qm::MarginPeriodCashflows::Withheld, qm::MarginPeriodCashflows::OnlyBankPays})
            compare("weekly grid", cube, mode, repeats);
    }
    return 0;
}
