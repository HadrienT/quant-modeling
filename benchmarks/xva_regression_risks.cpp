// Item X8-A1 of blueprint/wp/23-xva.md §20 (issue #154): the CVA sensitivities
// of options valued by regression (xva_risks()), against exposures that owe
// nothing to a regression, revalued on bumped markets.
//
//   build/qm_xva_regression_risks_bench bermudans [paths=32000] [threads=3]
//   build/qm_xva_regression_risks_bench americans [paths=64000] [threads=3]
//   build/qm_xva_regression_risks_bench rates     [paths=32000] [threads=3]
//   build/qm_xva_regression_risks_bench seeds     [paths=5000]  [threads=3] [seeds=24]
//   build/qm_xva_regression_risks_bench cost      [paths=5000]
//
// bermudans  annual rights, against LatticeBermudanValue on the same paths;
// americans  a share under a known rate, against the backward induction of
//            tests/support/early_exercise_cva.hpp (no simulation);
// rates      the same Americans under a rate that moves, where there is no
//            exact price: against the engine's own values without a ramp, a
//            new pilot fit on each bumped market, wide bumps, same draws;
// seeds      the dispersion of a sensitivity between seeds of the scenarios
//            and of the pilot, over the error it reports;
// cost       wall time on one thread: a valuation, the pilot's fit and replay
//            (the call less its paths), the adjoint of the paths.
//
// `still`: the fitted coefficients held (XvaRiskInputs::move_regressions).
// `sharp`: no ramp (exercise_smoothing = 0). Sensitivities per unit of input.

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include "support/early_exercise_cva.hpp"
#include "support/hull_white_lattice_value.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    ThreadPool pool;

    std::size_t argument(int argc, char **argv, int k, std::size_t otherwise)
    {
        return argc > k ? static_cast<std::size_t>(std::strtoul(argv[k], nullptr, 10)) : otherwise;
    }

    XvaRiskInputs inputs()
    {
        XvaRiskInputs in;
        in.counterparty = CreditCurve({2.0, 5.0, 10.0}, {0.012, 0.018, 0.025});
        in.own = CreditCurve(0.008);
        return in;
    }

    ExposureSimulationSettings settings(std::size_t paths, std::uint64_t seed = 20261227)
    {
        ExposureSimulationSettings s;
        s.paths = paths;
        s.seed = seed;
        s.memory_limit_bytes = std::size_t{3} << 30;
        return s;
    }

    /// The three runs of a sensitivity: as shipped, `still`, `sharp`.
    template <class Run>
    std::vector<XvaRisks> variants(const Run &run)
    {
        XvaRiskInputs still = inputs(), sharp = inputs();
        still.move_regressions = false;
        sharp.exercise_smoothing = 0.0;
        return {run(inputs()), run(still), run(sharp)};
    }

    void line(const std::string &label, const std::vector<XvaRisks> &r, const std::vector<std::size_t> &factors,
              std::size_t output, Real exact)
    {
        std::vector<Real> risk;
        for (const XvaRisks &v : r)
        {
            Real sum = 0.0;
            for (const std::size_t j : factors)
                sum += v.risks[output * v.factors.size() + j];
            risk.push_back(sum);
        }
        // The error of a sum, from the batches'.
        const XvaRisks &v = r.front();
        const std::size_t P = v.factors.size();
        Real mean = 0.0, square = 0.0;
        for (std::size_t b = 0; b < v.batches; ++b)
        {
            Real x = 0.0;
            for (const std::size_t j : factors)
                x += v.batch_risks[(b * kXvaOutputs + output) * P + j];
            mean += x;
            square += x * x;
        }
        const Real B = static_cast<Real>(v.batches);
        mean /= B;
        const Real error = std::sqrt(std::max(square / B - mean * mean, 0.0) / (B - 1.0));
        std::printf("  %-4s %-12s reference %12.5g | adjoint %12.5g (%.1e) %+6.1f%% | still %+7.1f%% | sharp %+7.1f%%\n",
                    output == 0 ? "CVA" : "DVA", label.c_str(), exact, risk[0], error, 100.0 * (risk[0] / exact - 1.0),
                    100.0 * (risk[1] / exact - 1.0), 100.0 * (risk[2] / exact - 1.0));
        std::fflush(stdout);
    }

    // ── Bermudans ─────────────────────────────────────────────────────────

    const std::vector<Time> kPillars{1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 15.0};

    struct RateMarket
    {
        std::vector<Real> zero{0.031, 0.033, 0.034, 0.036, 0.037, 0.038, 0.039};
        Real a = 0.04, sigma = 0.011;
        HullWhiteCurveModel model() const
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < kPillars.size(); ++k)
                dfs.push_back(std::exp(-zero[k] * kPillars[k]));
            return HullWhiteCurveModel(a, sigma, DiscountCurve(kPillars, dfs, CurveExtrapolation::FlatForward));
        }
    };

    BermudanSwaption bermudan(Time last, Real strike, bool payer)
    {
        std::vector<Time> rights;
        for (Time t = 1.0; t < last; t += 1.0)
            rights.push_back(t);
        return {make_swap(1.0, last - 1.0, strike, 1, 2, 1e7, payer), rights};
    }

    XvaRisks bermudan_risks(const BermudanSwaption &b, const ExposureSimulationSettings &s, const XvaRiskInputs &in,
                            ThreadPool *threads)
    {
        const HullWhiteCurveModel model = RateMarket{}.model();
        HullWhiteExposureEngine engine(model);
        engine.add(make_future_value(b, model, AmcSettings{}));
        return engine.xva_risks(s, in, threads);
    }

    void bermudans(std::size_t paths)
    {
        struct Case
        {
            const char *name;
            BermudanSwaption trade;
        };
        for (const Case &c : {Case{"payer 10Y, 3.9 %", bermudan(10.0, 0.039, true)},
                              Case{"receiver 10Y, 3.9 %", bermudan(10.0, 0.039, false)},
                              Case{"payer 10Y, 3.0 %", bermudan(10.0, 0.030, true)}})
        {
            const ExposureSimulationSettings s = settings(paths);
            const std::vector<XvaRisks> r =
                variants([&](const XvaRiskInputs &in)
                         { return bermudan_risks(c.trade, s, in, &pool); });
            const XvaRiskInputs in = inputs();
            const auto exact = [&](const RateMarket &m)
            {
                const HullWhiteCurveModel model = m.model();
                HullWhiteExposureEngine engine(model);
                engine.add(std::make_unique<testing_support::LatticeBermudanValue>(c.trade, model));
                const ExposureProfile p = exposure_profile(engine.simulate(s, &pool));
                return std::array<Real, 2>{cva_bilateral(p, in.counterparty, in.own, in.lgd_counterparty),
                                           dva(p, in.counterparty, in.own, in.lgd_own)};
            };
            const std::array<Real, 2> level = exact({});
            std::printf("%s: CVA %.1f (%.1f), lattice %.1f; DVA %.1f, lattice %.1f\n", c.name, r[0].values[0].value,
                        r[0].values[0].error, level[0], r[0].values[1].value, level[1]);
            const auto row = [&](const std::string &label, const std::vector<std::size_t> &factors,
                                 const std::function<void(RateMarket &, Real)> &move, Real h)
            {
                RateMarket up, down;
                move(up, h);
                move(down, -h);
                const std::array<Real, 2> high = exact(up), low = exact(down);
                for (std::size_t o = 0; o < 2; ++o)
                    line(label, r, factors, o, (high[o] - low[o]) / (2.0 * h));
            };
            row("zero, all", {0, 1, 2, 3, 4, 5, 6}, [](RateMarket &m, Real h)
                {
                    for (Real &z : m.zero)
                        z += h; }, 5e-4);
            row("zero 5Y", {3}, [](RateMarket &m, Real h)
                { m.zero[3] += h; }, 5e-4);
            row("zero 10Y", {5}, [](RateMarket &m, Real h)
                { m.zero[5] += h; }, 5e-4);
            row("reversion", {7}, [](RateMarket &m, Real h)
                { m.a += h; }, 5e-3);
            row("volatility", {8}, [](RateMarket &m, Real h)
                { m.sigma += h; }, 5e-4);
        }
    }

    // ── Americans ─────────────────────────────────────────────────────────

    struct ShareMarket
    {
        Real spot, r, q, vol, sigma_r = 1e-8, rho = 0.0;
        CrossCurrencyHullWhiteModel model() const
        {
            return make_asset_model(HullWhiteCurveModel(0.05, sigma_r, DiscountCurve(r)), spot, q, vol, rho);
        }
    };
    struct American
    {
        const char *name;
        Real strike;
        bool call;
        Time expiry;
        ShareMarket market;
        VanillaOption trade() const
        {
            return VanillaOption(std::make_shared<PlainVanillaPayoff>(call ? OptionType::Call : OptionType::Put, strike),
                                 std::make_shared<AmericanExercise>(expiry), 1.0);
        }
    };
    const std::vector<American> kAmericans{{"put 105, 2Y, r 5 %, q 1 %", 105.0, false, 2.0, {100.0, 0.05, 0.01, 0.25}},
                                           {"put 90, 5Y, r 4 %, q 0", 90.0, false, 5.0, {100.0, 0.04, 0.0, 0.25}},
                                           {"call 100, 3Y, r 3 %, q 6 %", 100.0, true, 3.0, {100.0, 0.03, 0.06, 0.25}}};

    struct ShareFactor
    {
        const char *name;
        XvaRiskFactor factor;
        Real ShareMarket::*of;
        Real h;
    };
    const std::vector<ShareFactor> kShareFactors{{"spot", XvaRiskFactor::Spot, &ShareMarket::spot, 1.0},
                                                 {"volatility", XvaRiskFactor::SpotVolatility, &ShareMarket::vol, 0.01},
                                                 {"rate", XvaRiskFactor::ZeroRate, &ShareMarket::r, 0.002},
                                                 {"dividend", XvaRiskFactor::ForeignZeroRate, &ShareMarket::q, 0.002},
                                                 {"rate vol", XvaRiskFactor::Sigma, &ShareMarket::sigma_r, 0.001}};

    XvaRisks american_risks(const American &a, const ExposureSimulationSettings &s, const XvaRiskInputs &in,
                            ThreadPool *threads)
    {
        const CrossCurrencyHullWhiteModel model = a.market.model();
        CrossCurrencyExposureEngine engine(model);
        engine.add(a.trade());
        return engine.xva_risks(s, in, threads);
    }

    std::size_t factor_of(const XvaRisks &r, XvaRiskFactor factor)
    {
        return static_cast<std::size_t>(std::find(r.factors.begin(), r.factors.end(), factor) - r.factors.begin());
    }

    void americans(std::size_t paths, bool rate_moves)
    {
        for (American a : kAmericans)
        {
            if (rate_moves)
            {
                a.market.sigma_r = 0.01;
                a.market.rho = 0.3;
            }
            const ExposureSimulationSettings s = settings(paths);
            const std::vector<XvaRisks> r = variants([&](const XvaRiskInputs &in)
                                                     { return american_risks(a, s, in, &pool); });
            const XvaRiskInputs in = inputs();
            const auto exact = [&](const ShareMarket &m)
            {
                const CrossCurrencyHullWhiteModel model = m.model();
                CrossCurrencyExposureEngine engine(model);
                engine.add(a.trade());
                if (!rate_moves)
                    return testing_support::early_exercise_cva({m.spot, m.r, m.q, m.vol, a.strike, a.call}, engine.grid(),
                                                               in.counterparty, in.own, in.lgd_counterparty);
                XvaRiskInputs sharp = in;
                sharp.exercise_smoothing = 0.0;
                return engine.xva_values(s, sharp, &pool).values[0].value;
            };
            std::printf("%s: CVA %.6f (%.1e), reference %.6f\n", a.name, r[0].values[0].value, r[0].values[0].error,
                        exact(a.market));
            for (const ShareFactor &f : kShareFactors)
            {
                if (f.factor == XvaRiskFactor::Sigma && !rate_moves)
                    continue;
                ShareMarket up = a.market, down = a.market;
                up.*f.of += f.h;
                down.*f.of -= f.h;
                line(f.name, r, {factor_of(r[0], f.factor)}, 0, (exact(up) - exact(down)) / (2.0 * f.h));
            }
        }
    }

    // ── Noise and cost ────────────────────────────────────────────────────

    void seeds(std::size_t paths, std::size_t count)
    {
        const auto table = [&](const char *name, const std::vector<XvaRiskFactor> &factors,
                               const std::function<XvaRisks(const ExposureSimulationSettings &)> &run)
        {
            std::vector<XvaRisks> runs;
            for (std::size_t k = 0; k < count; ++k)
                runs.push_back(run(settings(paths, 1000 + k)));
            std::printf("%s, %zu seeds, %zu paths, pilot %zu\n", name, count, paths,
                        HullWhiteExposureEngine::pilot_paths(settings(paths)));
            const Real n = static_cast<Real>(count);
            for (std::size_t j = 0; j < runs[0].factors.size(); ++j)
            {
                if (std::find(factors.begin(), factors.end(), runs[0].factors[j]) == factors.end())
                    continue;
                Real mean = 0.0, square = 0.0, error = 0.0;
                for (const XvaRisks &r : runs)
                {
                    mean += r.risks[j] / n;
                    square += r.risks[j] * r.risks[j] / n;
                    error += r.errors[j] / n;
                }
                const Real sd = std::sqrt(std::max(square - mean * mean, 0.0) * n / (n - 1.0));
                if (mean != 0.0)
                    std::printf("  %-34s mean %12.5g  between seeds %8.2g  reported %8.2g  ratio %.2f\n",
                                runs[0].labels[j].c_str(), mean, sd, error, sd / error);
            }
            std::fflush(stdout);
        };
        table("Bermudan payer 10Y, 3.9 %", {XvaRiskFactor::ZeroRate, XvaRiskFactor::MeanReversion, XvaRiskFactor::Sigma},
              [](const ExposureSimulationSettings &s)
              { return bermudan_risks(bermudan(10.0, 0.039, true), s, inputs(), &pool); });
        American a = kAmericans.front();
        a.market.sigma_r = 0.01;
        a.market.rho = 0.3;
        table("American put 105, 2Y", {XvaRiskFactor::ZeroRate, XvaRiskFactor::ForeignZeroRate, XvaRiskFactor::Spot, XvaRiskFactor::SpotVolatility, XvaRiskFactor::Sigma},
              [&a](const ExposureSimulationSettings &s)
              { return american_risks(a, s, inputs(), &pool); });
    }

    void cost(std::size_t paths)
    {
        const auto timed = [](const char *name, const auto &values, const auto &risks)
        {
            const auto since = [](auto from)
            { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
            auto start = std::chrono::steady_clock::now();
            const XvaValues v = values();
            const double valuation = since(start);
            start = std::chrono::steady_clock::now();
            const XvaRisks r = risks();
            const double all = since(start);
            std::printf("%-28s valuation %.2f s (paths %.2f, fit %.2f); risks %.2f s (paths %.2f, fit and replay %.2f), %zu inputs\n",
                        name, valuation, v.seconds, v.fit_seconds, all, r.seconds, r.fit_seconds + r.replay_seconds,
                        r.factors.size());
        };
        const ExposureSimulationSettings s = settings(paths);
        for (const Time last : {10.0, 20.0})
        {
            const BermudanSwaption b = bermudan(last, 0.039, true);
            timed(last < 15.0 ? "Bermudan payer 10Y" : "Bermudan payer 20Y", [&]
                  {
                      const HullWhiteCurveModel model = RateMarket{}.model();
                      HullWhiteExposureEngine engine(model);
                      engine.add(make_future_value(b, model, AmcSettings{}));
                      return engine.xva_values(s, inputs()); }, [&]
                  { return bermudan_risks(b, s, inputs(), nullptr); });
        }
        for (const American &a : kAmericans)
            timed(a.name, [&]
                  {
                      const CrossCurrencyHullWhiteModel model = a.market.model();
                      CrossCurrencyExposureEngine engine(model);
                      engine.add(a.trade());
                      return engine.xva_values(s, inputs()); }, [&]
                  { return american_risks(a, s, inputs(), nullptr); });
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "";
    const std::size_t threads = argument(argc, argv, 3, 3);
    if (what != "cost" && threads > 1)
        pool.start(threads - 1);
    if (what == "bermudans")
        bermudans(argument(argc, argv, 2, 32000));
    else if (what == "americans" || what == "rates")
        americans(argument(argc, argv, 2, what == "rates" ? 32000 : 64000), what == "rates");
    else if (what == "seeds")
        seeds(argument(argc, argv, 2, 5000), argument(argc, argv, 4, 24));
    else if (what == "cost")
        cost(argument(argc, argv, 2, 5000));
    else
    {
        std::fprintf(stderr, "usage: %s bermudans|americans|rates|seeds|cost [paths] [threads] [seeds]\n", argv[0]);
        return 1;
    }
    pool.stop();
    return 0;
}
