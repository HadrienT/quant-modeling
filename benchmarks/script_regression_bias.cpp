// Issue #947, blueprint/wp/23-xva.md §14.32: the bias a regression puts in the
// CVA of a script on rates, by the certificate of the exposure engine
// (engines/xva/regression_certificate.hpp).
//
//   build/qm_script_regression_bias bias [threads=2] [pilot=40000] [seeds=3] [script=all]
//   build/qm_script_regression_bias check [threads=2] [outer=200000] [seed=1]
//   build/qm_script_regression_bias margined [threads=2] [seeds=4] [script=all]
//   build/qm_script_regression_bias terminal [threads=2] [seeds=4]
//
// bias   per script and regression: the bias of the CVA (a negative number) in
//        % of its size, so that > 0 is a CVA too small, the
//        mean over the seeds of pilot and certificate, its spread from one
//        pilot to the next less the certificate's own noise, and the CPU time of the fit;
// check  the certificate of the ratchet against a plain nested simulation that
//        shares no code with it: its own payoff, written here in C++, its own
//        paths, K inner paths, the 1/K bias removed by 2 P_K - P_{K/2}.
// margined under a CSA whose cash flows are withheld over the margin period
//        and the historical measure (#956): EEPE and peak PFE with and without
//        ScriptExposureSettings::bond_controls, against the same swap in closed
//        form or, for the other scripts, against ten times the pilot with the
//        controls (that reference has a noise of its own);
// terminal  the same for scripts whose only payment is on the last date of the
//        grid (#978): options on a zero-coupon bond, against their closed form.
//
// Notional 100, flat curve at 4 %, a = 3 %, sigma = 1 %, hazard 2 %, loss 60 %.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <string>
#include <vector>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/script_future_value.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/rate_scripts.hpp"

namespace qm = quantModeling;
using qm::Real;
using qm::Time;

namespace
{
    double cpu_seconds()
    {
        return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
    }

    int argument(int argc, char **argv, int i, int fallback)
    {
        return argc > i ? std::atoi(argv[i]) : fallback;
    }

    void cva_weights(const std::vector<Time> &times, std::vector<Real> &out)
    {
        out.assign(times.size(), 0.0);
        Time before = 0.0;
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            out[i] = -0.6 * (std::exp(-0.02 * before) - std::exp(-0.02 * times[i]));
            before = times[i];
        }
    }

    qm::HullWhiteCurveModel model()
    {
        return qm::HullWhiteCurveModel(0.03, 0.01, qm::DiscountCurve(0.04));
    }

    void bias(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t pilot = static_cast<std::size_t>(argument(argc, argv, 3, 40000));
        const int seeds = argument(argc, argv, 4, 3);
        const std::string only = argc > 5 ? argv[5] : "all";
        struct Variant
        {
            const char *name;
            int buckets;
            std::size_t pilot;
            bool on_variable;
            bool controls = false;
        };
        const std::vector<Variant> variants{{"4 buckets", 4, pilot, false},
                                            {"16 buckets", 16, pilot, false},
                                            {"4 buckets on the variable", 4, pilot, true},
                                            {"4 buckets, pilot x 4", 4, 4 * pilot, false},
                                            {"16 buckets, pilot x 4", 16, 4 * pilot, false},
                                            {"4 buckets, bond controls", 4, pilot, false, true}};
        const qm::HullWhiteCurveModel m = model();
        std::printf("%zu pilot paths, %d seeds; bias in %% of the CVA\n%-18s %-26s | %8s | %8s %7s %7s | %6s\n", pilot, seeds,
                    "script", "regression", "CVA", "bias", "+- 95 %", "spread", "fit s");
        for (const auto &[name, script] : qm::testing_support::rate_scripts(m))
        {
            if (only != "all" && only != name)
                continue;
            for (const Variant &v : variants)
            {
                qm::ScriptExposureSettings trade;
                trade.regression.buckets = v.buckets;
                trade.bucket_on_variable = v.on_variable;
                trade.bond_controls = v.controls;
                double sum = 0.0, squares = 0.0, noise = 0.0, truncation = 0.0, cva = 0.0, fit = 0.0;
                for (int s = 1; s <= seeds; ++s)
                {
                    qm::HullWhiteExposureEngine engine(m);
                    engine.add(qm::make_script_future_value(script, qm::testing_support::script_context(), m, trade));
                    qm::ExposureSimulationSettings settings;
                    settings.pilot_paths = v.pilot;
                    settings.seed = static_cast<std::uint64_t>(s);
                    settings.paths = 1;
                    const double t0 = cpu_seconds();
                    (void)engine.simulate(settings);
                    fit += cpu_seconds() - t0;
                    qm::RegressionCertificateSettings c;
                    c.target = 0.004;
                    c.max_paths = 3'000'000;
                    const qm::RegressionCertificate r = engine.certify_regression(cva_weights, settings, c, &pool);
                    const double relative = 100.0 * r.bias / std::abs(r.exposure);
                    sum += relative;
                    squares += relative * relative;
                    noise += std::pow(100.0 * r.bias_std_error / r.exposure, 2);
                    truncation += 100.0 * r.truncation / std::abs(r.exposure);
                    cva += r.exposure;
                }
                const double mean = sum / seeds;
                std::printf("%-18s %-26s | %8.4f | %+8.2f %7.2f %7.2f | %6.2f\n", name.c_str(), v.name, cva / seeds, mean,
                            (1.96 * std::sqrt(noise) + truncation) / seeds,
                            seeds > 1 ? std::sqrt(std::max(0.0, (squares / seeds - mean * mean) * seeds / (seeds - 1) - noise / seeds)) : 0.0,
                            fit / seeds);
                std::fflush(stdout);
            }
        }
    }

    /// The ratchet of support/rate_scripts.hpp written again: yearly fixings
    /// L_k, k = 0..5; at year k + 1 the bank receives 100 max(L_k - S_k, 0) and
    /// pays the premium, with S_0 = 4 % and S_{k+1} = min(S_k, L_k) + 0.25 %.
    struct Ratchet
    {
        static constexpr int kYears = 6;
        static constexpr double a = 0.03, sigma = 0.01, r = 0.04;

        /// The state and its integral, drawn together from their exact law
        /// under the risk-neutral measure: the engine draws the state alone,
        /// under another one.
        struct Path
        {
            double t = 0, x = 0, integral = 0;
            double strike = 0.04, libor = 0;
        };
        static double B(double tau) { return -std::expm1(-a * tau) / a; }
        /// Variance of the integral of x from 0 to t, x(0) = 0.
        static double V(double t)
        {
            return sigma * sigma / (a * a) * (t - 2 * B(t) + 0.5 * B(2 * t));
        }
        template <class Rng>
        static void step(Path &p, double to, Rng &g)
        {
            std::normal_distribution<double> n;
            const double h = to - p.t;
            const double e = std::exp(-a * h), b = B(h);
            const double vx = 0.5 * sigma * sigma * B(2 * h);
            const double vi = sigma * sigma / (a * a) * (h - 2 * b + 0.5 * B(2 * h));
            const double cov = 0.5 * sigma * sigma * b * b;
            const double z1 = n(g), z2 = n(g);
            const double sx = std::sqrt(vx);
            p.integral += p.x * b + cov / sx * z1 + std::sqrt(std::max(0.0, vi - cov * cov / vx)) * z2;
            p.x = p.x * e + sx * z1;
            p.t = to;
        }
        /// exp(-integral of r) with r = x + phi fitted to the flat curve.
        static double discount(const Path &p) { return std::exp(-r * p.t - p.integral - 0.5 * V(p.t)); }
        /// P(t, t + 1): the curve's ratio, the state and the convexity.
        static double bond(const Path &p)
        {
            const double b = B(1.0);
            const double y = V(p.t + 1.0) - V(p.t) - V(1.0);
            return std::exp(-r - b * p.x - 0.5 * y);
        }
        static double fix(const Path &p) { return 1.0 / bond(p) - 1.0; }
    };

    void check(int argc, char **argv, qm::ThreadPool &pool)
    {
        const std::size_t outer = static_cast<std::size_t>(argument(argc, argv, 3, 200000));
        const std::uint64_t seed = static_cast<std::uint64_t>(argument(argc, argv, 4, 1));
        const qm::HullWhiteCurveModel m = model();
        std::string script;
        for (const auto &[name, text] : qm::testing_support::rate_scripts(m))
            if (name == "ratchet")
                script = text;
        const double premium = qm::testing_support::kRatchetPremium;

        std::vector<Time> times;
        std::vector<Real> a;
        for (const bool coarse : {false, true})
        {
            qm::ScriptExposureSettings trade;
            trade.bond_controls = false;
            if (coarse)
                trade.regression.degree = trade.regression.buckets = 1;
            qm::HullWhiteExposureEngine engine(m);
            engine.add(qm::make_script_future_value(script, qm::testing_support::script_context(), m, trade));
            qm::ExposureSimulationSettings settings;
            settings.paths = 1000000;
            settings.pilot_paths = 40000;
            settings.seed = seed;
            qm::NettingSetRequest request;
            request.weights = [](const std::vector<Time> &t, std::vector<Real> &on_positive, std::vector<Real> &on_negative)
            { cva_weights(t, on_positive); on_negative.assign(t.size(), 0.0); };
            const qm::NettingSetExposure x = engine.simulate_netting_set(settings, request, &pool);
            times = engine.grid(settings.grid);
            cva_weights(times, a);
            qm::RegressionCertificateSettings c;
            c.target = coarse ? 0.005 : 0.002;
            c.max_paths = 40'000'000;
            const double t0 = cpu_seconds();
            const qm::RegressionCertificate r = engine.certify_regression(cva_weights, settings, c, &pool);
            const Real mean = x.weighted_positive.value, error = x.weighted_positive.error;
            std::printf("%s\n  engine, by regression  %.5f +- %.5f\n  certificate: bias      %+.5f +- %.5f, truncation %.5f, "
                        "levels %d to %d, %.1e paths, %.1f CPU s\n  corrected              %.5f +- %.5f\n",
                        coarse ? "one straight line" : "4 buckets of degree 2", mean, error, r.bias, r.bias_std_error,
                        r.truncation, r.first_level, r.last_level, static_cast<double>(r.paths), cpu_seconds() - t0,
                        mean - r.bias, std::hypot(error, r.bias_std_error));
            std::fflush(stdout);
        }

        double total = 0.0;
        std::vector<double> cumulative;
        for (const Real w : a)
            cumulative.push_back(total += std::abs(w));
        for (const int K : {64, 256})
        {
            const std::size_t blocks = 200;
            std::vector<std::array<double, 2>> sums(blocks, {0.0, 0.0});
            const std::size_t n = outer * 64 / static_cast<std::size_t>(K) / blocks;
            qm::run_in_chunks(
                &pool, blocks, 5,
                [&](std::size_t from, std::size_t to)
                {
                    for (std::size_t b = from; b < to; ++b)
                    {
                        std::mt19937_64 g(1000 * seed + 7919 * b + static_cast<std::size_t>(K));
                        std::uniform_real_distribution<double> uniform(0.0, total);
                        for (std::size_t s = 0; s < n; ++s)
                        {
                            const std::size_t i = std::min<std::size_t>(
                                static_cast<std::size_t>(std::upper_bound(cumulative.begin(), cumulative.end(), uniform(g)) -
                                                         cumulative.begin()),
                                times.size() - 1);
                            Ratchet::Path at;
                            at.libor = Ratchet::fix(at);
                            const auto pay = [&](Ratchet::Path &p)
                            {
                                const double flow = 100.0 * (std::max(p.libor - p.strike, 0.0) - premium);
                                p.strike = std::min(p.strike, p.libor) + 0.0025;
                                p.libor = Ratchet::fix(p);
                                return flow;
                            };
                            int next = 1;
                            for (; next <= Ratchet::kYears && next <= times[i] + 1e-9; ++next)
                            {
                                Ratchet::step(at, next, g);
                                (void)pay(at);
                            }
                            if (times[i] > at.t + 1e-9)
                                Ratchet::step(at, times[i], g);
                            std::array<double, 2> half{0.0, 0.0};
                            for (int j = 0; j < K; ++j)
                            {
                                Ratchet::Path p = at;
                                for (int k = next; k <= Ratchet::kYears; ++k)
                                {
                                    Ratchet::step(p, k, g);
                                    half[static_cast<std::size_t>(j % 2)] += Ratchet::discount(p) * pay(p);
                                }
                            }
                            const double full = std::max((half[0] + half[1]) / K, 0.0);
                            const double coarse = 0.5 * (std::max(2 * half[0] / K, 0.0) + std::max(2 * half[1] / K, 0.0));
                            const double x = -total * (2 * full - coarse);
                            sums[b][0] += x;
                            sums[b][1] += x * x;
                        }
                    }
                });
            double x = 0.0, xx = 0.0;
            for (const auto &s : sums)
            {
                x += s[0];
                xx += s[1];
            }
            const double count = static_cast<double>(n * blocks);
            x /= count;
            std::printf("nested, K = %-4d         %.5f +- %.5f\n", K, x, std::sqrt((xx / count - x * x) / count));
            std::fflush(stdout);
        }
    }

    /// EEPE, peak PFE and CPU seconds of simulate() of one trade under a CSA
    /// that withholds its cash flows, historical measure.
    std::array<double, 3> margined_figures(const qm::HullWhiteCurveModel &m, std::unique_ptr<qm::FutureValue> trade,
                                           std::size_t pilot, int seed, qm::ThreadPool &pool)
    {
        qm::ExposureSimulationSettings s;
        s.paths = 10000;
        s.pilot_paths = pilot;
        s.seed = static_cast<std::uint64_t>(seed);
        s.keep_cashflows = true;
        s.memory_limit_bytes = std::size_t{4} << 30;
        s.grid.margin_period_of_risk = qm::Csa{}.margin_period_of_risk;
        s.historical = qm::HistoricalRateDynamics{0.3, 0.025, 0.008};
        qm::HullWhiteExposureEngine engine(m);
        engine.add(std::move(trade));
        qm::CollateralSettings withheld;
        withheld.cashflows = qm::MarginPeriodCashflows::Withheld;
        const double t0 = cpu_seconds();
        const qm::ExposurePaths cube = engine.simulate(s, &pool);
        const double seconds = cpu_seconds() - t0;
        const auto x = qm::exposure_statistics(qm::collateralise(cube, qm::Csa{}, {}, withheld));
        return {x.eepe, *std::max_element(x.pfe.begin(), x.pfe.end()), seconds};
    }

    std::unique_ptr<qm::FutureValue> scripted(const qm::HullWhiteCurveModel &m, const std::string &script, bool controls,
                                              int pricing_paths = 50000)
    {
        qm::ScriptExposureSettings trade;
        trade.bond_controls = controls;
        trade.pricing_paths = pricing_paths;
        return qm::make_script_future_value(script, qm::testing_support::script_context(), m, trade);
    }

    void margined(int argc, char **argv, qm::ThreadPool &pool)
    {
        const int seeds = argument(argc, argv, 3, 4);
        const std::string only = argc > 4 ? argv[4] : "all";
        const qm::HullWhiteCurveModel m = model();
        const Real par = std::stod(std::to_string(
            qm::value_swap(qm::make_swap(0.0, 10.0, 0.0, 1, 1), qm::MultiCurve{m.discount(), m.projection()}).par_rate));
        std::printf("10 000 paths, 40 000 pilot paths; gaps to the reference in %%; s: CPU seconds of simulate()\n%-18s %4s | %8s "
                    "%8s | %8s %8s %6s | %8s %8s %6s\n",
                    "script", "seed", "EEPE", "PFE", "without", "", "s", "with", "", "s");
        for (const auto &[name, script] : qm::testing_support::rate_scripts(m))
        {
            if (only != "all" && only != name)
                continue;
            for (int seed = 1; seed <= seeds; ++seed)
            {
                const auto exact = name == "swap"
                                       ? margined_figures(m, qm::make_future_value(qm::make_swap(0.0, 10.0, par, 1, 1, 100.0), m), 0, seed, pool)
                                       : margined_figures(m, scripted(m, script, true, 1000000), 400000, seed, pool);
                const auto without = margined_figures(m, scripted(m, script, false), 40000, seed, pool),
                           with = margined_figures(m, scripted(m, script, true), 40000, seed, pool);
                std::printf("%-18s %4d | %8.4f %8.4f", name.c_str(), seed, exact[0], exact[1]);
                for (const auto &f : {without, with})
                    std::printf(" | %+8.2f %+8.2f %6.1f", 100.0 * (f[0] / exact[0] - 1.0), 100.0 * (f[1] / exact[1] - 1.0),
                                f[2]);
                std::printf("\n");
                std::fflush(stdout);
            }
        }
    }

    void terminal(int argc, char **argv, qm::ThreadPool &pool)
    {
        const int seeds = argument(argc, argv, 3, 4);
        const qm::HullWhiteCurveModel m = model();
        std::printf("10 000 paths, 40 000 pilot paths; gaps to the closed form in %%; at the money: K = P(0, 10) / P(0, expiry); "
                    "+ 0: a payment of 0 at year 10\n%-26s %4s | %8s %8s | %8s %8s | %8s %8s | %8s %8s\n",
                    "option on the 10-year bond", "seed", "EEPE", "PFE", "without", "", "with", "", "with, +0", "");
        for (const int expiry : {5, 1})
            for (const int phi : {-1, 1})
                for (const double moneyness : {1.0, phi > 0 ? 1.05 : 0.95})
                {
                    const double strike =
                        std::stod(std::to_string(moneyness * m.discount().discount(10.0) / m.discount().discount(expiry)));
                    const std::string bond = "df(" + qm::testing_support::script_year(10) + ")", k = std::to_string(strike);
                    const std::string script = qm::testing_support::script_year(expiry) + "\n    pays 100 * max(" +
                                               (phi > 0 ? bond + " - " + k : k + " - " + bond) + ", 0)\n";
                    const std::string longer = script + qm::testing_support::script_year(10) + "\n    pays 0\n";
                    const std::string name = std::string(phi > 0 ? "call " : "put ") + std::to_string(expiry) + "y, K = " + k;
                    for (int seed = 1; seed <= seeds; ++seed)
                    {
                        const auto exact = margined_figures(
                            m, std::make_unique<qm::testing_support::BondOption>(m, expiry, 10.0, strike, phi), 0, seed, pool);
                        std::printf("%-26s %4d | %8.4f %8.4f", name.c_str(), seed, exact[0], exact[1]);
                        for (const auto &f : {margined_figures(m, scripted(m, script, false), 40000, seed, pool),
                                              margined_figures(m, scripted(m, script, true), 40000, seed, pool),
                                              margined_figures(m, scripted(m, longer, true), 40000, seed, pool)})
                            std::printf(" | %+8.2f %+8.2f", 100.0 * (f[0] / exact[0] - 1.0), 100.0 * (f[1] / exact[1] - 1.0));
                        std::printf("\n");
                        std::fflush(stdout);
                    }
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
    if (what == "bias")
        bias(argc, argv, pool);
    else if (what == "check")
        check(argc, argv, pool);
    else if (what == "margined")
        margined(argc, argv, pool);
    else if (what == "terminal")
        terminal(argc, argv, pool);
    else
    {
        std::fprintf(stderr, "usage: %s bias|check|margined|terminal [threads] ...\n", argv[0]);
        return 2;
    }
    return 0;
}
