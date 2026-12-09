// WP 34 lot 4: Asian options against the literature
// (blueprint/wp/34-literature-corpus.md).
//
// One test oracle, written from the papers for the tests only (decision D4):
// support/asian_vecer_oracle.hpp, Vecer's one-dimensional PDE for the
// arithmetic average, continuous or on any fixing dates, with Richardson in
// space. It is first checked against the published values (re-read on the
// page images, WP §2.1), then the engines are measured against it.
//
// The published values, and what they are worth (WP §2.1 step 6):
// - Linetsky (2004), kbase `linetsky-2004-spectral-expansions-asian-average`,
//   Table 3, column EE: continuous average, the seven classic cases of
//   Table 1 (q = 0, K = 2), ten decimals, "identical to 10 decimals or
//   better" by two methods. The oracle agrees to 6.4e-9.
// - Cerny & Kyriakou (2011), kbase
//   `cerny-kyriakou-2011-improved-convolution-algorithm-discretely`,
//   Table 3: n = 50, T = 1, S0 = 100, seven decimals, "precision 1e-7". The
//   table prints neither the rate nor whether S0 counts in the average; the
//   oracle settles both: r = 0.1 and 51 points, S0 included (the
//   Carverhill-Clewlow convention), match all 15 cells within their
//   rounding, while r = 0.05 or 50 points miss by more than 0.1.

#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_builders.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/asian_vecer_oracle.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::AsianVecerOracle;

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(10) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        double norm_cdf(double x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        /// Black's formula on a lognormal variable of mean F and log-variance v, discounted by df.
        double black(bool call, double F, double K, double v, double df)
        {
            const double sd = std::sqrt(v);
            const double d1 = (std::log(F / K) + 0.5 * v) / sd, d2 = d1 - sd;
            return call ? df * (F * norm_cdf(d1) - K * norm_cdf(d2)) : df * (K * norm_cdf(-d2) - F * norm_cdf(-d1));
        }

        /// Geometric average on `times`: ln G is Gaussian, mean ln S + (b - s^2/2) mean(t),
        /// variance s^2 / n^2 sum_ij min(t_i, t_j) (Kemna & Vorst 1990).
        double geometric_discrete(bool call, double S, double K, double r, double q, double s,
                                  const std::vector<double> &times)
        {
            const double n = static_cast<double>(times.size());
            double mean_t = 0.0, cov = 0.0;
            for (double ti : times)
            {
                mean_t += ti / n;
                for (double tj : times)
                    cov += std::min(ti, tj) / (n * n);
            }
            const double v = s * s * cov;
            const double F = S * std::exp((r - q - 0.5 * s * s) * mean_t + 0.5 * v);
            return black(call, F, K, v, std::exp(-r * times.back()));
        }

        /// The continuous geometric average: mean(t) = T/2, variance s^2 T / 3.
        double geometric_continuous(bool call, double S, double K, double r, double q, double s, double T)
        {
            const double v = s * s * T / 3.0;
            const double F = S * std::exp((r - q - 0.5 * s * s) * T / 2.0 + 0.5 * v);
            return black(call, F, K, v, std::exp(-r * T));
        }

        std::vector<double> uniform_times(double T, int n, bool with_spot)
        {
            std::vector<double> t;
            for (int i = with_spot ? 0 : 1; i <= n; ++i)
                t.push_back(T * i / n);
            return t;
        }

        /// The fixing dates of the registry's Monte Carlo: round(252 T)
        /// dates on the script's hourly grid (pricers/adapters/
        /// equity_asian_lookback_script.cpp), S0 not included.
        std::vector<double> registry_fixings(double T)
        {
            const int ticks = ticks_for(T);
            const int n = std::max(1, static_cast<int>(std::lround(252.0 * T)));
            std::vector<double> t;
            for (int d : script_builders::evenly(ticks, n))
                t.push_back(d == ticks ? T : T * d / ticks);
            return t;
        }

        // Linetsky (2004) Table 1 and Table 3, column EE.
        struct LinetskyCase
        {
            double r, sigma, T, S0, price;
        };
        const std::vector<LinetskyCase> kLinetsky = {
            {0.02, 0.10, 1.0, 2.0, 0.0559860415},
            {0.18, 0.30, 1.0, 2.0, 0.2183875466},
            {0.0125, 0.25, 2.0, 2.0, 0.1722687410},
            {0.05, 0.50, 1.0, 1.9, 0.1931737903},
            {0.05, 0.50, 1.0, 2.0, 0.2464156905},
            {0.05, 0.50, 1.0, 2.1, 0.3062203648},
            {0.05, 0.50, 2.0, 2.0, 0.3500952190},
        };
        constexpr double kLinetskyK = 2.0;
    } // namespace

    // ── The oracle against the papers ──────────────────────────────────

    TEST(AsianVecerOracle, ReproducesLinetsky)
    {
        // Ten published decimals (5e-11) plus the oracle's own error,
        // measured at 2.2e-10 at most on these cases.
        for (std::size_t i = 0; i < kLinetsky.size(); ++i)
        {
            const auto &c = kLinetsky[i];
            const AsianVecerOracle o{c.S0, c.r, 0.0, c.sigma, c.T};
            const double v = o.continuous(true, kLinetskyK);
            record_margin("linetsky_case" + std::to_string(i + 1), v, c.price, 5e-10);
            EXPECT_NEAR(v, c.price, 5e-10) << "case " << i + 1;
        }
    }

    TEST(AsianVecerOracle, ReproducesCernyKyriakou)
    {
        // Table 3, re-read on the page image: calls, T = 1, r = 0.1, the
        // average of S0 and 50 equally spaced fixings.
        const double strikes[] = {80.0, 90.0, 100.0, 110.0, 120.0};
        struct Row
        {
            double sigma;
            double price[5];
        };
        const Row rows[] = {
            {0.1, {22.7771749, 13.7337773, 5.2489927, 0.7238324, 0.0264092}},
            {0.3, {23.0914378, 15.2207610, 9.0271888, 4.8349071, 2.3682854}},
            {0.5, {24.8242581, 18.3316740, 13.1580456, 9.2345134, 6.3719536}},
        };
        const std::vector<double> times = uniform_times(1.0, 50, true);
        // Seven decimals (5e-8) plus the oracle's error, 2e-8 at most.
        constexpr double tol = 7e-8;
        for (const auto &row : rows)
        {
            const AsianVecerOracle o{100.0, 0.1, 0.0, row.sigma, 1.0};
            for (int k = 0; k < 5; ++k)
            {
                const double v = o.discrete(true, strikes[k], times);
                record_margin("cerny_kyriakou_s" + std::to_string(row.sigma).substr(0, 3) + "_K" +
                                  std::to_string(static_cast<int>(strikes[k])),
                              v, row.price[k], tol);
                EXPECT_NEAR(v, row.price[k], tol) << row.sigma << " " << strikes[k];
            }
        }
    }

    // ── The oracle's own identities ────────────────────────────────────

    TEST(AsianVecerOracle, OneFixingIsBlackScholes)
    {
        const AsianVecerOracle o{100.0, 0.05, 0.03, 0.3, 1.5};
        for (double K : {80.0, 100.0, 125.0})
            for (bool call : {true, false})
            {
                const double F = 100.0 * std::exp((0.05 - 0.03) * 1.5);
                const double bs = black(call, F, K, 0.09 * 1.5, std::exp(-0.05 * 1.5));
                EXPECT_NEAR(o.discrete(call, K, {1.5}), bs, 1e-8) << K << call;
            }
    }

    TEST(AsianVecerOracle, PutCallParityWithDividends)
    {
        // C - P = e^{-rT} (E[A] - K), E[A] = mean of S e^{(r-q) t_i}. The
        // put is its own PDE, so this checks both boundary conditions.
        const AsianVecerOracle o{100.0, 0.04, 0.06, 0.35, 2.0};
        const std::vector<double> times = uniform_times(2.0, 24, false);
        double EA = 0.0;
        for (double t : times)
            EA += 100.0 * std::exp((0.04 - 0.06) * t) / static_cast<double>(times.size());
        for (double K : {85.0, 100.0, 115.0})
            EXPECT_NEAR(o.discrete(true, K, times) - o.discrete(false, K, times), std::exp(-0.08) * (EA - K), 1e-9)
                << K;
    }

    TEST(AsianVecerOracle, DiscreteTendsToContinuousAtFirstOrder)
    {
        // The discrete average misses the continuous one by O(1/n): the
        // error halves when the fixings double.
        const AsianVecerOracle o{100.0, 0.05, 0.02, 0.3, 1.0};
        const double cont = o.continuous(true, 100.0);
        double previous = 0.0;
        for (int n : {12, 24, 48, 96})
        {
            const double err = std::abs(o.discrete(true, 100.0, uniform_times(1.0, n, false)) - cont);
            if (previous > 0.0)
            {
                const double order = std::log2(previous / err);
                std::cout << "[order] n=" << n << " order=" << order << "\n";
                EXPECT_NEAR(order, 1.0, 0.1) << n;
            }
            previous = err;
        }
    }

    TEST(AsianVecerOracle, GeometricIsBelowArithmetic)
    {
        // AM-GM date by date, so the arithmetic call is worth more and the
        // put less; the gap shrinks with the vol.
        const std::vector<double> times = uniform_times(1.0, 12, false);
        for (double s : {0.1, 0.3, 0.6})
        {
            const AsianVecerOracle o{100.0, 0.05, 0.0, s, 1.0};
            EXPECT_GT(o.discrete(true, 100.0, times), geometric_discrete(true, 100.0, 100.0, 0.05, 0.0, s, times));
            EXPECT_LT(o.discrete(false, 100.0, times), geometric_discrete(false, 100.0, 100.0, 0.05, 0.0, s, times));
        }
    }

    // ── The engines against the oracle ─────────────────────────────────

    namespace
    {
        PricingResult registry_asian(EngineKind e, bool call, double S, double K, double T, double r, double q,
                                     double s, AsianAverageType avg = AsianAverageType::Arithmetic,
                                     bool greeks = false)
        {
            AsianBSInput in{S, K, T, r, q, s, call};
            in.average_type = avg;
            in.compute_greeks = greeks;
            return default_registry().price(
                PricingRequest{InstrumentKind::EquityAsianOption, ModelKind::BlackScholes, e, PricingInput{in}});
        }

        struct McCase
        {
            const char *id;
            bool call;
            double K, T, sigma;
        };
        const std::vector<McCase> kMcCases = {
            {"call_K90", true, 90.0, 1.0, 0.25},
            {"call_K100", true, 100.0, 1.0, 0.25},
            {"call_K110", true, 110.0, 1.0, 0.25},
            {"put_K100", false, 100.0, 1.0, 0.25},
            {"put_K110", false, 110.0, 1.0, 0.25},
            {"call_K100_vol50_T2", true, 100.0, 2.0, 0.5},
        };
    } // namespace

    TEST(AsianEngines, MonteCarloMatchesTheDiscreteOracle)
    {
        // The registry's Monte Carlo, on its own fixing dates, against the
        // oracle on the same dates (r = 0.05, q = 0.02).
        for (const auto &c : kMcCases)
        {
            const AsianVecerOracle o{100.0, 0.05, 0.02, c.sigma, c.T};
            const double truth = o.discrete(c.call, c.K, registry_fixings(c.T));
            const auto r = registry_asian(EngineKind::MonteCarlo, c.call, 100.0, c.K, c.T, 0.05, 0.02, c.sigma);
            record_margin(std::string("asian_mc_") + c.id, r.npv, truth, 3.5 * r.mc_std_error, r.mc_std_error);
            EXPECT_NEAR(r.npv, truth, 3.5 * r.mc_std_error) << c.id;
            // The engine prices the discrete contract, not the continuous
            // one the Analytic engine prices (#493).
            EXPECT_GT(std::abs(r.npv - o.continuous(c.call, c.K)), 10.0 * r.mc_std_error) << c.id;
        }
    }

    TEST(AsianEngines, GeometricMonteCarloMatchesKemnaVorst)
    {
        for (const auto &c : kMcCases)
        {
            const double truth = geometric_discrete(c.call, 100.0, c.K, 0.05, 0.02, c.sigma, registry_fixings(c.T));
            const auto r = registry_asian(EngineKind::MonteCarlo, c.call, 100.0, c.K, c.T, 0.05, 0.02, c.sigma,
                                          AsianAverageType::Geometric);
            record_margin(std::string("asian_geo_mc_") + c.id, r.npv, truth, 3.5 * r.mc_std_error, r.mc_std_error);
            EXPECT_NEAR(r.npv, truth, 3.5 * r.mc_std_error) << c.id;
        }
    }

    TEST(AsianEngines, LocalVolMonteCarloOnAFlatSurfaceMatchesTheOracle)
    {
        // A flat local vol is Black-Scholes: the local-vol route must give
        // the same discrete Asian.
        AsianLocalVolInput in{100.0, 100.0, 1.0, 0.05, 0.02, true, AsianAverageType::Arithmetic, {}};
        in.surface.K_grid = {20.0, 100.0, 500.0};
        in.surface.T_grid = {0.1, 1.0, 3.0};
        in.surface.sigma_loc_flat.assign(9, 0.25);
        const auto r = default_registry().price(PricingRequest{InstrumentKind::EquityAsianOption,
                                                               ModelKind::DupireLocalVol, EngineKind::MonteCarlo,
                                                               PricingInput{in}});
        const double truth = AsianVecerOracle{100.0, 0.05, 0.02, 0.25, 1.0}.discrete(true, 100.0, registry_fixings(1.0));
        record_margin("asian_lv_mc_flat", r.npv, truth, 3.5 * r.mc_std_error, r.mc_std_error);
        EXPECT_NEAR(r.npv, truth, 3.5 * r.mc_std_error);
    }

    TEST(AsianAnalytic, GeometricIsTheContinuousClosedForm)
    {
        for (bool call : {true, false})
            for (double K : {90.0, 100.0, 110.0})
            {
                const auto r = registry_asian(EngineKind::Analytic, call, 100.0, K, 1.5, 0.05, 0.02, 0.3,
                                              AsianAverageType::Geometric);
                EXPECT_NEAR(r.npv, geometric_continuous(call, 100.0, K, 0.05, 0.02, 0.3, 1.5), 1e-12) << K << call;
            }
    }

    TEST(AsianAnalytic, GeometricGreeksAreNotTheDerivativesOfItsPriceYet)
    {
        // Issue #492: the price is right (test above), but the five greeks
        // are a European's on the asset with sigma / sqrt(3) swapped in:
        // they ignore that the average's forward is S e^{b_G T} and that b_G
        // depends on sigma and r. Measured against central differences of
        // the price, then pinned: when the fix lands, the pins fail and this
        // test becomes a plain check against `fd` at 1e-6.
        const double S = 100.0, K = 100.0, T = 1.5, r = 0.05, q = 0.02, s = 0.3;
        struct Pin
        {
            bool call;
            double delta, gamma, vega, rho, theta;
        };
        const Pin pins[] = {
            {true, 0.5465593615, 0.01802098126, 19.11413707, 66.63788545, -3.831291314},
            {false, -0.4238861721, 0.01802098126, 19.11413707, -72.5236375, -1.133464949},
        };
        for (const auto &pin : pins)
        {
            const bool call = pin.call;
            const auto g = registry_asian(EngineKind::Analytic, call, S, K, T, r, q, s, AsianAverageType::Geometric,
                                          true)
                               .greeks;
            auto p = [&](double S_, double T_, double r_, double s_)
            { return geometric_continuous(call, S_, K, r_, q, s_, T_); };
            const double hS = 1e-2, hx = 1e-5;
            const double fd[] = {
                (p(S + hS, T, r, s) - p(S - hS, T, r, s)) / (2 * hS),
                (p(S + hS, T, r, s) - 2 * p(S, T, r, s) + p(S - hS, T, r, s)) / (hS * hS),
                (p(S, T, r, s + hx) - p(S, T, r, s - hx)) / (2 * hx),
                (p(S, T, r + hx, s) - p(S, T, r - hx, s)) / (2 * hx),
                -(p(S, T + hx, r, s) - p(S, T - hx, r, s)) / (2 * hx),
            };
            const double engine[] = {g.delta.value_or(NAN), g.gamma.value_or(NAN), g.vega.value_or(NAN),
                                     g.rho.value_or(NAN), g.theta.value_or(NAN)};
            const double pinned[] = {pin.delta, pin.gamma, pin.vega, pin.rho, pin.theta};
            const char *names[] = {"delta", "gamma", "vega", "rho", "theta"};
            for (int k = 0; k < 5; ++k)
            {
                const std::string id = std::string(call ? "geo_call_" : "geo_put_") + names[k];
                record_margin(id, engine[k], fd[k], 1e-6);
                EXPECT_GT(std::abs(engine[k] - fd[k]), 1e-4) << id << ": fixed? flip this test (#492)";
                EXPECT_NEAR(engine[k], pinned[k], 1e-8 * std::max(1.0, std::abs(pinned[k])))
                    << id << ": the known error moved, re-measure (#492)";
            }
        }
    }

    TEST(AsianAnalytic, TurnbullWakemanIsAnApproximation)
    {
        // Issue #493: the analytic arithmetic engine is Turnbull-Wakeman's
        // lognormal moment match on the continuous average, the default
        // engine of POST /price/option/asian. Against Linetsky it is always
        // too high, from +0.12 % (case 1, sigma^2 T = 0.01) to +2.6 %
        // (case 7, sigma^2 T = 0.5). The measured errors are pinned.
        const double measured[] = {6.768107932e-05, 0.001441638399, 0.001220979533, 0.002205524489,
                                   0.003375046355, 0.004425311313, 0.009109136242};
        for (std::size_t i = 0; i < kLinetsky.size(); ++i)
        {
            const auto &c = kLinetsky[i];
            const double v = registry_asian(EngineKind::Analytic, true, c.S0, kLinetskyK, c.T, c.r, 0.0, c.sigma).npv;
            const std::string id = "turnbull_wakeman_case" + std::to_string(i + 1);
            record_margin(id, v, c.price, measured[i]);
            std::cout << "[tw] case " << i + 1 << " relative error " << (v - c.price) / c.price << "\n";
            EXPECT_NEAR(v - c.price, measured[i], 1e-9) << id << ": the known error moved, re-measure (#493)";
        }
    }
} // namespace quantModeling
