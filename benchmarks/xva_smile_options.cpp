// The smile between the options on a share in the xVA (issue #173): one
// volatility per share, each option revalued at its own on the same paths, and
// the map of the smile (models/rates/smile_map.hpp), on the same netting sets.
// Prints value today, CVA, DVA, peak PFE, and what each method breaks.
//
//   ./build/qm_xva_smile_options [paths]

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    constexpr Real kSpot = 100.0;

    struct Leg
    {
        Real strike;
        bool call;
        Time expiry;
        Real quantity;
        bool american = false;
    };

    /// Raw SVI in ln(K / F) / sqrt(T). At the money 17 % (index) or 32 % (stock).
    Real smile(bool index, Real K, Real F, Time T)
    {
        const Real x = std::log(K / F) / std::sqrt(T);
        const Real w = index ? 0.0040 + 0.110 * (-0.70 * (x - 0.03) + std::sqrt((x - 0.03) * (x - 0.03) + 0.045))
                             : 0.0550 + 0.180 * (-0.45 * (x - 0.02) + std::sqrt((x - 0.02) * (x - 0.02) + 0.060));
        return std::sqrt(w);
    }

    VanillaOption option(const Leg &l)
    {
        std::shared_ptr<const IExercise> exercise = std::make_shared<EuropeanExercise>(l.expiry);
        if (l.american)
            exercise = std::make_shared<AmericanExercise>(l.expiry);
        return VanillaOption(std::make_shared<PlainVanillaPayoff>(l.call ? OptionType::Call : OptionType::Put, l.strike),
                             std::move(exercise), 1.0);
    }

    enum class Method
    {
        OneVolatility,
        OwnVolatility,
        Map
    };

    struct Result
    {
        Real today = 0.0, cva = 0.0, dva = 0.0, pfe = 0.0, seconds = 0.0;
        ExposurePaths cube;
        CrossCurrencyScenarios scenarios;
    };

    HullWhiteCurveModel rate()
    {
        return HullWhiteCurveModel(0.05, 0.01, DiscountCurve(0.04));
    }
    CrossCurrencyHullWhiteModel share(Real vol)
    {
        return make_asset_model(rate(), kSpot, 0.015, vol, -0.1);
    }
    CrossCurrencyHullWhiteModel calibrated(Real market, Time T)
    {
        const CrossCurrencyHullWhiteModel m = share(0.2);
        return share(calibrated_fx_volatility(m.domestic(), m.foreign(), m.correlations(), T, market));
    }

    Result run(bool index, const std::vector<Leg> &legs, Method method, bool csa, std::size_t paths, ThreadPool *pool)
    {
        const Real F0 = kSpot;
        const auto forward = [&](Time T)
        { return F0 * std::exp((0.04 - 0.015) * T); };
        const auto vol = [&](const Leg &l)
        { return smile(index, l.strike, forward(l.expiry), l.expiry); };
        // The site's rule: the longest option, the first of them.
        const Leg &longest = *std::max_element(legs.begin(), legs.end(), [](const Leg &a, const Leg &b)
                                               { return a.expiry < b.expiry; });
        const CrossCurrencyHullWhiteModel model = calibrated(vol(longest), longest.expiry);
        const auto started = std::chrono::steady_clock::now();
        CrossCurrencyExposureEngine engine(model);
        std::map<Time, std::shared_ptr<const SmileMap>> maps;
        std::vector<std::unique_ptr<CrossCurrencyHullWhiteModel>> own;
        for (const Leg &l : legs)
        {
            if (method == Method::OneVolatility)
                engine.add(option(l), l.quantity);
            else if (method == Method::OwnVolatility)
            {
                own.push_back(std::make_unique<CrossCurrencyHullWhiteModel>(calibrated(vol(l), l.expiry)));
                engine.add(make_cross_currency_future_value(option(l), *own.back()), l.quantity);
            }
            else
            {
                auto &map = maps[l.expiry];
                if (!map)
                    map = make_smile_map(sample_smile([&](Real K)
                                                      { return smile(index, K, forward(l.expiry), l.expiry); },
                                                      model.forward_fx(l.expiry), l.expiry),
                                         l.expiry, model);
                engine.add(make_smile_option(option(l), model, map), l.quantity);
            }
        }
        ExposureSimulationSettings s;
        s.paths = paths;
        s.seed = 42;
        s.keep_cashflows = true;
        s.option_underlying = true;
        Csa terms;
        if (csa)
            s.grid.margin_period_of_risk = terms.margin_period_of_risk;
        Result out;
        out.cube = engine.simulate(s, pool, &out.scenarios);
        const ExposureProfile profile = csa ? exposure_profile(collateralise(out.cube, terms)) : exposure_profile(out.cube);
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const CreditCurve party(0.02), bank(0.01);
        out.cva = cva_bilateral(profile, party, bank, 0.6);
        out.dva = dva(profile, party, bank, 0.6);
        for (const Real x : (csa ? exposure_statistics(collateralise(out.cube, terms), {}, 0.975)
                                 : exposure_statistics(out.cube, {}, 0.975))
                                .pfe)
            out.pfe = std::max(out.pfe, x);
        for (const Real v : out.cube.trade_values_today)
            out.today += v;
        return out;
    }

    Real discounted_mean(const ExposurePaths &cube, std::size_t trade, std::size_t i)
    {
        Real sum = 0.0;
        for (std::size_t p = 0; p < cube.paths; ++p)
            sum += cube.discount_weight[p * cube.dates() + i] *
                   (cube.trade_values[trade][p * cube.dates() + i] + cube.trade_cashflows[trade][p * cube.dates() + i]);
        return sum / static_cast<Real>(cube.paths);
    }
} // namespace

int main(int argc, char **argv)
{
    const std::size_t paths = argc > 1 ? static_cast<std::size_t>(std::atol(argv[1])) : 50000;
    ThreadPool pool;
    pool.start(3);
    struct Case
    {
        const char *name;
        std::vector<Leg> legs;
    };
    const std::vector<Case> cases{
        {"bought 2Y call 100", {{100, true, 2, 1}}},
        {"bought 2Y call 100, 1Y put 80", {{100, true, 2, 1}, {80, false, 1, 1}}},
        {"put spread 1Y: +100 -80", {{100, false, 1, 1}, {80, false, 1, -1}}},
        {"risk reversal 1Y: +110 call -90 put", {{110, true, 1, 1}, {90, false, 1, -1}}},
        {"bought 2Y call 110, sold 3M put 90", {{110, true, 2, 1}, {90, false, 0.25, -1}}},
        {"American puts 2Y 100 and 1Y 80", {{100, false, 2, 1, true}, {80, false, 1, 1, true}}},
    };
    const char *names[] = {"one volatility", "own volatility", "smile map"};
    for (const bool index : {true, false})
        for (const bool csa : {false, true})
        {
            std::printf("\n%s, %s, %zu paths, one unit of a share at 100\n", index ? "index" : "single stock",
                        csa ? "daily margin" : "no margin", paths);
            std::printf("%-38s %-15s %9s %10s %10s %9s %7s\n", "netting set", "method", "today", "CVA", "DVA", "peak PFE",
                        "s");
            for (const Case &c : cases)
                for (int m = 0; m < 3; ++m)
                {
                    const Result r = run(index, c.legs, static_cast<Method>(m), csa, paths, &pool);
                    std::printf("%-38s %-15s %9.4f %10.5f %10.5f %9.3f %7.3f\n", c.name, names[m], r.today, r.cva, r.dva,
                                r.pfe, r.seconds);
                }
        }

    // What is discounted has to keep its mean: a bought 1Y put 80, the share
    // calibrated on a 2Y call 100.
    std::printf("\nMean of the discounted 1Y put 80 (index), today and at a date\n%-15s %8s %8s %8s %8s %8s\n", "method",
                "0", "3M", "6M", "9M", "1Y");
    for (int m = 0; m < 3; ++m)
    {
        const Result r = run(true, cases[1].legs, static_cast<Method>(m), false, paths, &pool);
        std::printf("%-15s %8.4f", names[m], r.cube.trade_values_today[1]);
        for (const Time t : {0.25, 0.5, 0.75, 1.0})
        {
            const std::size_t i = static_cast<std::size_t>(
                std::lower_bound(r.cube.times.begin(), r.cube.times.end(), t - 1e-9) - r.cube.times.begin());
            std::printf(" %8.4f", discounted_mean(r.cube, 1, i));
        }
        std::printf("\n");
    }

    // The price of the map: the options of two expiries see two shares.
    for (const bool index : {true, false})
    {
        const Result r = run(index, {{100, true, 2, 1}, {100, true, 1, 1}, {100, true, 0.5, 1}}, Method::Map, false, paths, &pool);
        const std::size_t n = r.cube.dates();
        std::printf("\n%s: share of the 2Y options over that of another expiry, rms and 99 %% quantile of |ln|\n",
                    index ? "index" : "single stock");
        for (const auto &[other, t] : std::vector<std::pair<std::size_t, Time>>{{1, 0.25}, {1, 0.5}, {1, 1.0}, {2, 0.25}, {2, 0.5}})
        {
            const std::size_t i = static_cast<std::size_t>(
                std::lower_bound(r.cube.times.begin(), r.cube.times.end(), t - 1e-9) - r.cube.times.begin());
            std::vector<Real> gap;
            Real sum2 = 0.0;
            for (std::size_t p = 0; p < paths; ++p)
            {
                const Real a = r.cube.option_underlying[0][p * n + i], b = r.cube.option_underlying[other][p * n + i];
                gap.push_back(a > 0.0 && b > 0.0 ? std::abs(std::log(a / b)) : 10.0);
                sum2 += (a - b) * (a - b) / (kSpot * kSpot);
            }
            const auto q = gap.begin() + static_cast<std::ptrdiff_t>(0.99 * static_cast<double>(paths));
            std::nth_element(gap.begin(), q, gap.end());
            std::printf("  %s expiry, seen at %.2f y: rms %.2f %% of the spot, 99 %% %.2f %%\n", other == 1 ? "1Y" : "6M", t,
                        100.0 * std::sqrt(sum2 / static_cast<Real>(paths)), 100.0 * *q);
        }
    }
    return 0;
}
