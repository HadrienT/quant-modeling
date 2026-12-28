// Items A1, A2 and A8 of blueprint/wp/23-xva.md §20 (issue #154): the
// Hull-White Bermudan swaption valued by regression, against its lattice; and of
// its continuation on nodes, the engine's (issue #946, §14.25).
//
//   build/qm_bermudan_regression_bench dual [threads=2] [outer=2000] [inner=500] [pilot=80000]
//   build/qm_bermudan_regression_bench coverage [threads=2] [paths=4000] [pilot=80000] [seeds=4] [market=0]
//   build/qm_bermudan_regression_bench targets [threads=2] [paths=4000] [seeds=4]
//   build/qm_bermudan_regression_bench nodes [threads=2] [paths=20000]
//   build/qm_bermudan_regression_bench margined [threads=2] [paths=4000] [pilot=40000] [seeds=8]
//
// dual      the two bounds of the price under the fitted exercise rule, and
//           the lattice price between them;
// coverage  the error of the exposure under extreme historical dynamics,
//           with a pilot started from one state, from the default dispersion
//           and with PilotCoverage::PerDate; market 1, 2 or 3 runs one of
//           the three (maturity, mean reversion) pairs, 0 all of them;
// targets   the error of the exposure against the pilot's size and the
//           regression target, with the CPU time of the pilot and the fit;
// nodes     the regression and the nodes: error of the exposure and CPU time;
// margined  EPE, EEPE and peak PFE under a CSA whose cash flows are withheld
//           over the margin period, seed by seed.
//
// Errors are against LatticeBermudanValue on the same paths. EE and PFE 97.5 %:
// root mean square gap over the dates, in % of the exact profile's peak;
// cont: root mean square gap of the values where neither rule has exercised,
// relative to the exact values' there; flip: share of the paths and dates
// before the last exercise date where one rule has exercised and the other has
// not (the option and the swap are then worth different amounts, although the
// choice was nearly indifferent when it was made). A figure is the mean over
// the seeds of both pilot and paths.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/hull_white_lattice_value.hpp"

namespace qm = quantModeling;
using qm::Real;
using qm::Time;

namespace
{
    double cpu_seconds()
    {
        return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
    }

    qm::BermudanSwaption bermudan(const qm::HullWhiteCurveModel &m, int first, int maturity, Real moneyness,
                                  bool payer)
    {
        const Time start = first, tenor = maturity - first;
        const Real par = qm::value_swap(qm::make_swap(start, tenor, 0.0), qm::MultiCurve{m.discount(), m.projection()})
                             .par_rate;
        std::vector<Time> dates;
        for (int y = first; y < maturity; ++y)
            dates.push_back(y);
        return {qm::make_swap(start, tenor, par + moneyness, 1, 4, 100.0, payer), dates};
    }

    struct Error
    {
        double ee = 0.0, pfe = 0.0, value = 0.0, flip = 0.0;

        void add(const Error &e, double weight)
        {
            ee += weight * e.ee;
            pfe += weight * e.pfe;
            value += weight * e.value;
            flip += weight * e.flip;
        }
    };

    /// Not a trade: its "value" is the state, which the cube does not keep.
    class StateProbe final : public qm::FutureValue
    {
      public:
        explicit StateProbe(Time maturity)
            : maturity_(maturity) {}
        std::vector<Time> event_times() const override { return {maturity_}; }
        Time maturity() const override { return maturity_; }
        Real value_today() const override { return 0.0; }
        void bind(const std::vector<Time> &) override {}
        Real value(std::size_t i, const Real *state) const override { return state[i]; }
        Real cashflow(std::size_t, const Real *) const override { return 0.0; }

      private:
        Time maturity_;
    };

    /// Trade `k` of the cube, `fitted`, against trade 0, `exact`; trade 1 is
    /// the state.
    Error error_of(const qm::ExposurePaths &paths, std::size_t k, const qm::FutureValue &exact_trade,
                   const qm::FutureValue &fitted_trade, Time last_exercise)
    {
        const qm::ExposureStatistics exact = qm::exposure_statistics(paths, {0}, 0.975);
        const qm::ExposureStatistics fitted = qm::exposure_statistics(paths, {k}, 0.975);
        const auto gap = [](const std::vector<Real> &a, const std::vector<Real> &b)
        {
            double sum = 0.0, peak = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                sum += (a[i] - b[i]) * (a[i] - b[i]);
                peak = std::max(peak, b[i]);
            }
            return 100.0 * std::sqrt(sum / static_cast<double>(a.size())) / peak;
        };
        Error e;
        e.ee = gap(fitted.ee, exact.ee);
        e.pfe = gap(fitted.pfe, exact.pfe);
        double squares = 0.0, scale = 0.0, flips = 0.0, cells = 0.0;
        const std::size_t n = paths.dates();
        for (std::size_t p = 0; p < paths.paths; ++p)
            for (std::size_t i = 0; i < n && paths.times[i] < last_exercise - 1e-9; ++i)
            {
                const Real *state = paths.trade_values[1].data() + p * n;
                const bool a = exact_trade.regime(i, state) == 0, b = fitted_trade.regime(i, state) == 0;
                cells += 1.0;
                if (a != b)
                    flips += 1.0;
                if (!a || !b)
                    continue;
                const Real x = paths.trade_values[k][p * n + i], y = paths.trade_values[0][p * n + i];
                squares += (x - y) * (x - y);
                scale += y * y;
            }
        e.value = 100.0 * std::sqrt(squares / scale);
        e.flip = 100.0 * flips / cells;
        return e;
    }

    int argument(int argc, char **argv, int i, int fallback)
    {
        return argc > i ? std::atoi(argv[i]) : fallback;
    }

    void dual(int argc, char **argv, qm::ThreadPool &pool)
    {
        qm::ExerciseDualSettings d;
        d.outer_paths = argument(argc, argv, 3, 2000);
        d.inner_paths = argument(argc, argv, 4, 500);
        d.primal_paths = 2000000;
        const std::size_t pilot = static_cast<std::size_t>(argument(argc, argv, 5, 80000));
        const qm::HullWhiteCurveModel m(0.03, 0.01, qm::DiscountCurve(0.04));
        std::printf("annual rights from year 1, notional 100, flat 4 %%, a = 3 %%, sigma = 1 %%; pilot %zu; dual %d x %d; "
                    "rule %d paths\n",
                    pilot, d.outer_paths, d.inner_paths, d.primal_paths);
        std::printf("%-9s %4s %6s | %9s | %9s %7s | %8s %8s | %9s %7s | %8s %8s | %6s\n", "side", "mat", "K-par",
                    "lattice", "rule", "se", "gap", "se", "upper", "se", "rule-lat", "up-lat", "s");
        for (const bool payer : {true, false})
            for (const int maturity : {5, 10, 20})
                for (const Real moneyness : {-0.01, 0.0, 0.01})
                {
                    const qm::BermudanSwaption b = bermudan(m, 1, maturity, moneyness, payer);
                    qm::HullWhiteExposureEngine engine(m);
                    engine.add(qm::make_future_value(b, m, qm::AmcSettings{}));
                    qm::ExposureSimulationSettings s;
                    s.pilot_paths = pilot;
                    const auto t0 = std::chrono::steady_clock::now();
                    const qm::ExerciseDualBound r = engine.exercise_bounds(0, s, d, &pool);
                    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    const Real lattice = qm::hull_white_bermudan_swaption(b, m);
                    std::printf("%-9s %4d %+5.0fb | %9.5f | %9.5f %7.5f | %8.5f %8.5f | %9.5f %7.5f | %+8.5f %+8.5f | %6.1f\n",
                                payer ? "payer" : "receiver", maturity, 1e4 * moneyness, lattice, r.lower,
                                r.lower_std_error, r.gap, r.gap_std_error, r.upper, r.upper_std_error, r.lower - lattice,
                                r.upper - lattice, seconds);
                    std::fflush(stdout);
                }
    }

    /// The largest |state| of the engine's paths under `s`.
    Real reach(const qm::HullWhiteCurveModel &m, const qm::ExposureSimulationSettings &s, Time horizon)
    {
        if (!s.historical)
            return 0.0;
        // x = r - f(0, .) on a flat curve: its mean and deviation in closed form.
        const qm::HistoricalRateDynamics &h = *s.historical;
        const Real f = -std::log(m.discount().discount(1.0));
        Real worst = 0.0;
        for (int i = 1; i <= 200; ++i)
        {
            const Time t = horizon * i / 200.0;
            const Real b = std::exp(-h.mean_reversion * t);
            const Real mean = (h.long_run_rate - f) * (1.0 - b);
            const Real sd = h.sigma * std::sqrt((1.0 - b * b) / (2.0 * h.mean_reversion));
            worst = std::max(worst, std::abs(mean) + 5.0 * sd);
        }
        return worst;
    }

    void coverage(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t paths = static_cast<std::size_t>(argument(argc, argv, 3, 4000));
        const std::size_t pilot = static_cast<std::size_t>(argument(argc, argv, 4, 80000));
        const int seeds = argument(argc, argv, 5, 4);
        const int market = argument(argc, argv, 6, 0);
        struct Dynamics
        {
            const char *name;
            std::optional<qm::HistoricalRateDynamics> historical;
        };
        const std::vector<Dynamics> cases{
            {"pricing measure", std::nullopt},
            {"mild: a 0.10 theta 3 % sigma 1 %", qm::HistoricalRateDynamics{0.10, 0.03, 0.01}},
            {"drift down: a 1 theta 0", qm::HistoricalRateDynamics{1.0, 0.0, 0.01}},
            {"drift down: a 0.3 theta -2 %", qm::HistoricalRateDynamics{0.3, -0.02, 0.01}},
            {"drift up: a 0.3 theta 10 %", qm::HistoricalRateDynamics{0.3, 0.10, 0.01}},
            {"drift up: a 1 theta 15 %", qm::HistoricalRateDynamics{1.0, 0.15, 0.01}},
            {"vol x 0.25", qm::HistoricalRateDynamics{0.05, 0.04, 0.0025}},
            {"vol x 2", qm::HistoricalRateDynamics{0.05, 0.04, 0.02}},
            {"vol x 4", qm::HistoricalRateDynamics{0.05, 0.04, 0.04}},
            {"vol x 4, a 3", qm::HistoricalRateDynamics{3.0, 0.04, 0.04}},
            {"a 0.001 vol x 2", qm::HistoricalRateDynamics{0.001, 0.04, 0.02}},
            {"a 5 theta 10 % vol x 2", qm::HistoricalRateDynamics{5.0, 0.10, 0.02}},
        };
        std::printf("annual rights from year 1, notional 100, flat 4 %%, sigma = 1 %%, at the money; %zu paths, pilot %zu, "
                    "%d seeds\n",
                    paths, pilot, seeds);
        std::vector<std::pair<Real, int>> markets{{0.03, 10}, {0.15, 20}, {-0.02, 10}};
        if (market >= 1 && market <= 3)
            markets = {markets[static_cast<std::size_t>(market - 1)]};
        for (const auto &[a, maturity] : markets)
            for (const bool payer : {true, false})
            {
                const qm::HullWhiteCurveModel m(a, 0.01, qm::DiscountCurve(0.04));
                const qm::BermudanSwaption b = bermudan(m, 1, maturity, 0.0, payer);
                std::printf("\n%s, %d years, model a = %+.2f\n%-34s | %-33s | %-33s | %-33s\n%-34s", payer ? "payer" : "receiver",
                            maturity, a, "", "not dispersed", "one dispersion (default)", "per date", "historical dynamics");
                for (int k = 0; k < 3; ++k)
                    std::printf(" | %6s %6s %6s %6s %5s", "x0 sd", "EE %", "PFE %", "cont %", "flip%");
                std::printf("\n");
                for (const Dynamics &c : cases)
                {
                    // The pilot not dispersed at all, the default rule, and
                    // PilotCoverage::PerDate, on the same scenarios.
                    std::array<Error, 3> sum;
                    std::array<Real, 3> dispersion{};
                    for (int seed = 0; seed < seeds; ++seed)
                    {
                        qm::ExposureSimulationSettings s;
                        s.paths = paths;
                        s.seed = 1000 + static_cast<std::uint64_t>(seed);
                        s.pilot_paths = pilot;
                        s.historical = c.historical;
                        qm::HullWhiteExposureEngine reference(m);
                        auto exact = std::make_unique<qm::testing_support::LatticeBermudanValue>(
                            b, m, reach(m, s, maturity - 1.0));
                        const qm::FutureValue &lattice = *exact;
                        reference.add(std::move(exact));
                        reference.add(std::make_unique<StateProbe>(b.swap.maturity()));
                        qm::ExposurePaths cube = reference.simulate(s, &pool);
                        cube.trade_values.resize(3);
                        for (std::size_t k = 0; k < sum.size(); ++k)
                        {
                            s.pilot_dispersion = k == 0 ? std::optional<Real>(0.0) : std::nullopt;
                            s.pilot_coverage = k == 2 ? qm::PilotCoverage::PerDate : qm::PilotCoverage::OneDispersion;
                            qm::HullWhiteExposureEngine engine(m);
                            auto trade = qm::make_future_value(b, m, qm::AmcSettings{});
                            const qm::FutureValue &fitted = *trade;
                            engine.add(std::move(trade));
                            cube.trade_values[2] = engine.simulate(s, &pool).trade_values[0];
                            sum[k].add(error_of(cube, 2, lattice, fitted, b.exercise_times.back()), 1.0 / seeds);
                            dispersion[k] = engine.pilot_dispersion();
                        }
                    }
                    std::printf("%-34s", c.name);
                    for (std::size_t k = 0; k < sum.size(); ++k)
                        std::printf(" | %6.3f %6.2f %6.2f %6.2f %5.2f", dispersion[k], sum[k].ee, sum[k].pfe, sum[k].value,
                                    sum[k].flip);
                    std::printf("\n");
                    std::fflush(stdout);
                }
            }
    }

    void targets(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t paths = static_cast<std::size_t>(argument(argc, argv, 3, 4000));
        const int seeds = argument(argc, argv, 4, 4);
        const qm::HullWhiteCurveModel m(0.03, 0.01, qm::DiscountCurve(0.04));
        struct Target
        {
            const char *name;
            qm::RegressionTarget target;
        };
        const std::vector<Target> all{{"realised (default)", qm::RegressionTarget::Realised},
                                      {"control variate", qm::RegressionTarget::ControlVariate},
                                      {"next date", qm::RegressionTarget::NextDate}};
        const std::vector<std::size_t> sizes{5000, 20000, 80000};
        std::printf("annual rights from year 1, notional 100, flat 4 %%, a = 3 %%, sigma = 1 %%; %zu paths, %d seeds; "
                    "rule: the fitted rule's price less the lattice's, on 200 000 paths\n",
                    paths, seeds);
        for (const auto &[payer, maturity, moneyness] :
             std::vector<std::tuple<bool, int, Real>>{{true, 10, 0.0}, {false, 10, 0.0}, {true, 10, 0.01}, {true, 10, -0.01}, {false, 20, 0.0}})
        {
            const qm::BermudanSwaption b = bermudan(m, 1, maturity, moneyness, payer);
            const Real lattice = qm::hull_white_bermudan_swaption(b, m);
            std::printf("\n%s, %d years, strike par %+.0f bp, lattice %.4f\n%-20s %7s | %7s %7s %7s %7s | %8s | %8s\n",
                        payer ? "payer" : "receiver", maturity, 1e4 * moneyness, lattice, "target", "pilot", "EE %", "PFE %",
                        "cont %", "flip %", "rule", "fit cpu s");
            // One cube per seed holds the exact values and every target's.
            for (const std::size_t pilot : sizes)
            {
                std::vector<Error> sum(all.size());
                std::vector<double> rule(all.size(), 0.0), seconds(all.size(), 0.0);
                for (int seed = 0; seed < seeds; ++seed)
                {
                    qm::ExposureSimulationSettings s;
                    s.paths = paths;
                    s.seed = 1000 + static_cast<std::uint64_t>(seed);
                    s.pilot_paths = pilot;
                    qm::HullWhiteExposureEngine engine(m);
                    auto exact = std::make_unique<qm::testing_support::LatticeBermudanValue>(b, m);
                    std::vector<const qm::FutureValue *> trades{exact.get()};
                    engine.add(std::move(exact));
                    engine.add(std::make_unique<StateProbe>(b.swap.maturity()));
                    for (const Target &t : all)
                    {
                        qm::AmcSettings amc;
                        amc.target = t.target;
                        auto fitted = qm::make_future_value(b, m, amc);
                        trades.push_back(fitted.get());
                        engine.add(std::move(fitted));
                    }
                    const qm::ExposurePaths cube = engine.simulate(s, &pool);
                    const qm::PilotPaths drawn = engine.simulate_pilot(s);
                    for (std::size_t k = 0; k < all.size(); ++k)
                    {
                        sum[k].add(error_of(cube, k + 2, *trades[0], *trades[k + 1], b.exercise_times.back()), 1.0 / seeds);
                        qm::ExerciseDualSettings d;
                        d.outer_paths = 1;
                        d.inner_paths = 2;
                        rule[k] += (engine.exercise_bounds(k + 2, s, d).lower - lattice) / seeds;
                        qm::AmcSettings amc;
                        amc.target = all[k].target;
                        const std::unique_ptr<qm::FutureValue> alone = qm::make_future_value(b, m, amc);
                        alone->bind(drawn.times);
                        const double t0 = cpu_seconds();
                        alone->fit(drawn);
                        seconds[k] += (cpu_seconds() - t0) / seeds;
                    }
                }
                for (std::size_t k = 0; k < all.size(); ++k)
                    std::printf("%-20s %7zu | %7.2f %7.2f %7.2f %7.2f | %+8.4f | %8.3f\n", all[k].name, pilot, sum[k].ee,
                                sum[k].pfe, sum[k].value, sum[k].flip, rule[k], seconds[k]);
                std::fflush(stdout);
            }
        }
    }

    /// The continuation on nodes (the engine's, #946) against the regression.
    void nodes(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t paths = static_cast<std::size_t>(argument(argc, argv, 3, 20000));
        struct Case
        {
            const char *name;
            bool payer;
            int maturity;
            std::optional<qm::HistoricalRateDynamics> historical;
        };
        const std::vector<Case> cases{
            {"payer, 10 years", true, 10, std::nullopt},
            {"receiver, 10 years", false, 10, std::nullopt},
            {"payer, 20 years", true, 20, std::nullopt},
            {"payer, 10 years, a 0.10 theta 3 %", true, 10, qm::HistoricalRateDynamics{0.10, 0.03, 0.01}},
            {"payer, 10 years, vol x 2", true, 10, qm::HistoricalRateDynamics{0.05, 0.04, 0.02}},
        };
        const qm::HullWhiteCurveModel m(0.03, 0.01, qm::DiscountCurve(0.04));
        std::printf("annual rights from year 1, notional 100, flat 4 %%, a = 3 %%, sigma = 1 %%, at the money; %zu paths; s: CPU "
                    "seconds of simulate(), pilot or nodes included\n",
                    paths);
        std::printf("%-34s | %-41s | %-41s\n%-34s", "", "regression on a pilot", "nodes", "");
        for (int k = 0; k < 2; ++k)
            std::printf(" | %8s %8s %8s %7s %6s", "EE %", "PFE %", "cont %", "flip%", "s");
        std::printf("\n");
        for (const Case &c : cases)
        {
            const qm::BermudanSwaption b = bermudan(m, 1, c.maturity, 0.0, c.payer);
            qm::ExposureSimulationSettings s;
            s.paths = paths;
            s.historical = c.historical;
            qm::HullWhiteExposureEngine reference(m);
            auto exact = std::make_unique<qm::testing_support::LatticeBermudanValue>(b, m, reach(m, s, c.maturity - 1.0));
            const qm::FutureValue &lattice = *exact;
            reference.add(std::move(exact));
            reference.add(std::make_unique<StateProbe>(b.swap.maturity()));
            qm::ExposurePaths cube = reference.simulate(s, &pool);
            cube.trade_values.resize(3);
            std::printf("%-34s", c.name);
            for (const bool on_nodes : {false, true})
            {
                qm::HullWhiteExposureEngine engine(m);
                auto trade = on_nodes ? qm::make_future_value(b, m) : qm::make_future_value(b, m, qm::AmcSettings{});
                const qm::FutureValue &held = *trade;
                engine.add(std::move(trade));
                const double t0 = cpu_seconds();
                cube.trade_values[2] = engine.simulate(s, &pool).trade_values[0];
                const double seconds = cpu_seconds() - t0;
                const Error e = error_of(cube, 2, lattice, held, b.exercise_times.back());
                std::printf(" | %8.1e %8.1e %8.1e %7.3f %6.3f", e.ee, e.pfe, e.value, e.flip, seconds);
            }
            std::printf("\n");
            std::fflush(stdout);
        }
    }

    /// Under a CSA the exposure is the move of the value over the margin
    /// period: the regression's error against the nodes', seed by seed.
    void margined(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t paths = static_cast<std::size_t>(argument(argc, argv, 3, 4000));
        const std::size_t pilot = static_cast<std::size_t>(argument(argc, argv, 4, 40000));
        const int seeds = argument(argc, argv, 5, 8);
        const qm::HullWhiteCurveModel m(0.03, 0.01, qm::DiscountCurve(0.04));
        const qm::BermudanSwaption b = bermudan(m, 1, 10, 0.0, true);
        const qm::Csa csa;
        qm::CollateralSettings withheld;
        withheld.cashflows = qm::MarginPeriodCashflows::Withheld;
        qm::ExposureSimulationSettings s;
        s.paths = paths;
        s.pilot_paths = pilot;
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = csa.margin_period_of_risk;
        s.historical = qm::HistoricalRateDynamics{0.3, 0.025, 0.008};
        std::printf("payer, 10 years, historical a 0.3, theta 2.5 %%, sigma 0.8 %%; %zu paths, %zu pilot paths; gaps to the "
                    "lattice on the same paths\n%6s | %10s %10s %10s | %9s %9s %9s | %9s %9s %9s\n",
                    paths, pilot, "seed", "EPE", "EEPE", "PFE", "regr. %", "%", "%", "nodes %", "%", "%");
        for (int seed = 1; seed <= seeds; ++seed)
        {
            s.seed = seed;
            const auto figures = [&](std::unique_ptr<qm::FutureValue> trade)
            {
                qm::HullWhiteExposureEngine engine(m);
                engine.add(std::move(trade));
                const auto x = qm::exposure_statistics(qm::collateralise(engine.simulate(s, &pool), csa, {}, withheld));
                return std::array<Real, 3>{x.epe, x.eepe, *std::max_element(x.pfe.begin(), x.pfe.end())};
            };
            const auto exact = figures(std::make_unique<qm::testing_support::LatticeBermudanValue>(b, m, reach(m, s, 9.0)));
            const auto fitted = figures(qm::make_future_value(b, m, qm::AmcSettings{}));
            const auto nodes = figures(qm::make_future_value(b, m));
            std::printf("%6d | %10.5f %10.5f %10.5f |", seed, exact[0], exact[1], exact[2]);
            for (const auto &f : {fitted, nodes})
            {
                for (std::size_t k = 0; k < 3; ++k)
                    std::printf(" %+9.1e", 100.0 * (f[k] / exact[k] - 1.0));
                std::printf(" |");
            }
            std::printf("\n");
            std::fflush(stdout);
        }
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "";
    qm::ThreadPool pool;
    const int threads = argument(argc, argv, 2, 2);
    if (threads > 1)
        pool.start(static_cast<std::size_t>(threads - 1));
    if (what == "dual")
        dual(argc, argv, pool);
    else if (what == "coverage")
        coverage(argc, argv, pool);
    else if (what == "targets")
        targets(argc, argv, pool);
    else if (what == "nodes")
        nodes(argc, argv, pool);
    else if (what == "margined")
        margined(argc, argv, pool);
    else
    {
        std::fprintf(stderr, "usage: %s dual|coverage|targets|nodes|margined [threads] ...\n", argv[0]);
        return 2;
    }
    return 0;
}
