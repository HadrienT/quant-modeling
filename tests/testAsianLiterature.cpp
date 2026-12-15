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

#include "quantModeling/engines/pde/asian_vecer.hpp"
#include "quantModeling/pricers/adapters/equity_asian.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"
#include "support/asian_vecer_oracle.hpp"
#include "support/rqmc_tolerance.hpp"

#include <chrono>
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

        /// The fixing dates of the registry's PDE route: round(252 T) dates
        /// on the script's hourly grid, S0 not included
        /// (pricers/adapters/equity_asian.cpp).
        std::vector<double> registry_fixings(double T)
        {
            return asian_bs_fixing_times(T);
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

        /// The library's asian-call on the case (tests/library_cases):
        /// monthly fixings from 2026-06-01, the start not in the average.
        struct TemplateCase
        {
            const char *id;
            double K, sigma;
        };
        const std::vector<TemplateCase> kTemplateCases = {
            {"asian_call_k90_1y", 90.0, 0.25},
            {"asian_call_k100_1y", 100.0, 0.25},
            {"asian_call_k110_1y", 110.0, 0.25},
            {"asian_call_k100_2y", 100.0, 0.5},
        };

        /// The template's fixings: its event dates but the first (s0).
        std::vector<double> template_fixings(const library_test::RenderedCase &c)
        {
            std::vector<double> t = library_test::event_times(c.script, c.valuation);
            t.erase(t.begin());
            return t;
        }

        double price_template(const library_test::RenderedCase &c, const scripting::ScriptModelSpec &spec,
                              double &std_error)
        {
            const auto r = library_test::price(c, spec, library_test::paths(200000, 5));
            std_error = library_test::std_error(r);
            return library_test::npv(r);
        }
    } // namespace

    TEST(AsianEngines, MonteCarloMatchesTheDiscreteOracle)
    {
        // The library's asian-call, as the site prices it, against the
        // oracle on its own fixing dates (r = 0.05, q = 0.02).
        for (const auto &c : kTemplateCases)
        {
            const auto &rc = library_test::rendered(c.id);
            const std::vector<double> fixings = template_fixings(rc);
            const double T = fixings.back();
            const AsianVecerOracle o{100.0, 0.05, 0.02, c.sigma, T};
            const double truth = o.discrete(true, c.K, fixings);
            double se = 0.0;
            const double v = price_template(rc, library_test::black_scholes(100.0, 0.05, 0.02, c.sigma), se);
            // se from 16 Sobol replicates: the t(15) threshold (#494)
            const double z = test_support::rqmc_z(3.5);
            record_margin(std::string("asian_mc_") + c.id, v, truth, z * se, se);
            EXPECT_NEAR(v, truth, z * se) << c.id;
            // The script prices the discrete contract, not the continuous
            // one the Analytic engine prices (#493).
            EXPECT_GT(std::abs(v - o.continuous(true, c.K)), 10.0 * se) << c.id;
        }
    }

    TEST(AsianEngines, LocalVolMonteCarloOnAFlatSurfaceMatchesTheOracle)
    {
        // A flat local vol is Black-Scholes: the template under local vol
        // must give the same discrete Asian.
        const auto &rc = library_test::rendered("asian_call_k100_1y");
        scripting::ScriptModelSpec spec = library_test::black_scholes(100.0, 0.05, 0.02, 0.0);
        spec.model = "local_vol";
        spec.K_grid = {20.0, 100.0, 500.0};
        spec.T_grid = {0.1, 1.0, 3.0};
        spec.sigma_loc_flat.assign(9, 0.25);
        double se = 0.0;
        const double v = price_template(rc, spec, se);
        const std::vector<double> fixings = template_fixings(rc);
        const double truth = AsianVecerOracle{100.0, 0.05, 0.02, 0.25, fixings.back()}.discrete(true, 100.0, fixings);
        // se from 16 Sobol replicates: the t(15) threshold (#494)
        const double z = test_support::rqmc_z(3.5);
        record_margin("asian_lv_mc_flat", v, truth, z * se, se);
        EXPECT_NEAR(v, truth, z * se);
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

    TEST(AsianAnalytic, GeometricGreeksAreTheDerivativesOfItsPrice)
    {
        // Issue #492: the five greeks differentiate the closed form, so they
        // match central differences of the price (which the test above checks
        // against Kemna-Vorst). They once were a European's on the asset with
        // sigma / sqrt(3) swapped in, off by up to 60 % on rho.
        const double S = 100.0, K = 100.0, T = 1.5, r = 0.05, q = 0.02, s = 0.3;
        for (const bool call : {true, false})
        {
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
            const char *names[] = {"delta", "gamma", "vega", "rho", "theta"};
            for (int k = 0; k < 5; ++k)
            {
                const std::string id = std::string(call ? "geo_call_" : "geo_put_") + names[k];
                record_margin(id, engine[k], fd[k], 1e-6 * std::max(1.0, std::abs(fd[k])));
                EXPECT_NEAR(engine[k], fd[k], 1e-6 * std::max(1.0, std::abs(fd[k]))) << id;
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

    TEST(AsianAnalytic, TurnbullWakemanHasNoSingularityWhereMuIsMinusSigmaSquared)
    {
        // Issue #556: E[A^2]'s closed form is 0/0 at r - q = -sigma^2. At
        // that point E[A^2] = 2 S^2 (e^a (a - 1) + 1) / a^2, a = (r - q) T;
        // the engine must give that limit, and its greeks, and stay smooth on
        // both sides.
        const double S = 100.0, K = 95.0, r = 0.01, sigma = 0.2, T = 2.0;
        const double q = r + sigma * sigma; // mu = -sigma^2
        const auto tw = [&](double dq)
        { return registry_asian(EngineKind::Analytic, true, S, K, T, r, q + dq, sigma, AsianAverageType::Arithmetic, true); };
        const double a = (r - q) * T;
        const double EA = S * std::expm1(a) / a;
        const double EA2 = 2.0 * S * S * (std::exp(a) * (a - 1.0) + 1.0) / (a * a);
        const double v = std::log(EA2 / (EA * EA));
        const double limit = black(true, EA, K, v, std::exp(-r * T));
        const auto at = tw(0.0);
        EXPECT_NEAR(at.npv, limit, 1e-12 * limit);
        for (auto g : {at.greeks.delta, at.greeks.gamma, at.greeks.vega, at.greeks.rho, at.greeks.theta})
            EXPECT_TRUE(g && std::isfinite(*g));
        // dV/dq by symmetric differences across the point: steady from
        // 1e-2 down to 1e-7 (rounding takes over below).
        const double reference = (tw(1e-5).npv - tw(-1e-5).npv) / 2e-5;
        for (int k = 2; k <= 7; ++k)
        {
            const double h = std::pow(10.0, -k);
            const double slope = (tw(h).npv - tw(-h).npv) / (2.0 * h);
            EXPECT_NEAR(slope, reference, 1e-3 * std::abs(reference) + 1e-9 / h) << h;
        }
    }

    // ── The PDE engine (#493): Vecer's equation in the library ─────────

    namespace
    {
        VecerAsianTerms vecer(bool call, double S, double K, double T, double r, double q, double sigma,
                              std::vector<double> fixings = {})
        {
            VecerAsianTerms t;
            t.spot = S;
            t.strike = K;
            t.maturity = T;
            t.rate = r;
            t.dividend = q;
            t.vol = sigma;
            t.is_call = call;
            t.fixings = std::move(fixings);
            return t;
        }
    } // namespace

    TEST(AsianPde, ReproducesLinetsky)
    {
        for (std::size_t i = 0; i < kLinetsky.size(); ++i)
        {
            const auto &c = kLinetsky[i];
            const auto t0 = std::chrono::steady_clock::now();
            const double v =
                price_arithmetic_asian_vecer(vecer(true, c.S0, kLinetskyK, c.T, c.r, 0.0, c.sigma), {}, false).npv;
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "[pde] linetsky case " << i + 1 << " rel " << (v - c.price) / c.price << " " << ms << " ms\n";
            record_margin("pde_linetsky_case" + std::to_string(i + 1), v, c.price, 1e-9);
            EXPECT_NEAR(v, c.price, 1e-9) << "case " << i + 1;
        }
    }

    TEST(AsianPde, ReproducesCernyKyriakou)
    {
        // Table 3: the average of S0 and 50 fixings, so a fixing at 0.
        const double strikes[] = {80.0, 90.0, 100.0, 110.0, 120.0};
        const double sigmas[] = {0.1, 0.3, 0.5};
        const double prices[3][5] = {{22.7771749, 13.7337773, 5.2489927, 0.7238324, 0.0264092},
                                     {23.0914378, 15.2207610, 9.0271888, 4.8349071, 2.3682854},
                                     {24.8242581, 18.3316740, 13.1580456, 9.2345134, 6.3719536}};
        const std::vector<double> times = uniform_times(1.0, 50, true);
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 5; ++k)
            {
                const double v =
                    price_arithmetic_asian_vecer(vecer(true, 100.0, strikes[k], 1.0, 0.1, 0.0, sigmas[i], times), {},
                                                 false)
                        .npv;
                record_margin("pde_cerny_kyriakou_" + std::to_string(i) + "_" + std::to_string(k), v, prices[i][k],
                              7e-8);
                EXPECT_NEAR(v, prices[i][k], 7e-8) << sigmas[i] << " " << strikes[k];
            }
    }

    TEST(AsianPde, RegistryPricesItsDiscreteContract)
    {
        // The registry's PDE route on its fixing dates, against
        // the oracle on the same dates.
        for (const auto &c : kMcCases)
        {
            const AsianVecerOracle o{100.0, 0.05, 0.02, c.sigma, c.T};
            const double truth = o.discrete(c.call, c.K, registry_fixings(c.T));
            const auto t0 = std::chrono::steady_clock::now();
            const auto r = registry_asian(EngineKind::PDEFiniteDifference, c.call, 100.0, c.K, c.T, 0.05, 0.02,
                                          c.sigma, AsianAverageType::Arithmetic, true);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "[pde] " << c.id << " rel " << (r.npv - truth) / truth << ", with greeks " << ms << " ms\n";
            record_margin(std::string("pde_registry_") + c.id, r.npv, truth, 1e-8 * truth);
            EXPECT_NEAR(r.npv, truth, 1e-8 * truth) << c.id;
        }
    }

    TEST(AsianPde, PutCallParityWithDividends)
    {
        // C - P = e^{-rT} (E[A] - K): the put is its own PDE.
        const std::vector<double> times = uniform_times(2.0, 24, false);
        double EA = 0.0;
        for (double t : times)
            EA += 100.0 * std::exp((0.04 - 0.06) * t) / static_cast<double>(times.size());
        for (double K : {85.0, 100.0, 115.0})
        {
            const double c = price_arithmetic_asian_vecer(vecer(true, 100.0, K, 2.0, 0.04, 0.06, 0.35, times)).npv;
            const double p = price_arithmetic_asian_vecer(vecer(false, 100.0, K, 2.0, 0.04, 0.06, 0.35, times)).npv;
            EXPECT_NEAR(c - p, std::exp(-0.08) * (EA - K), 1e-10) << K;
        }
    }

    TEST(AsianPde, OneFixingIsBlackScholes)
    {
        for (double K : {80.0, 100.0, 125.0})
            for (bool call : {true, false})
            {
                const double F = 100.0 * std::exp((0.05 - 0.03) * 1.5);
                const double bs = black(call, F, K, 0.09 * 1.5, std::exp(-0.05 * 1.5));
                const double v = price_arithmetic_asian_vecer(vecer(call, 100.0, K, 1.5, 0.05, 0.03, 0.3, {1.5})).npv;
                record_margin("pde_one_fixing_K" + std::to_string(static_cast<int>(K)) + (call ? "c" : "p"), v, bs,
                              1e-9 * bs);
                EXPECT_NEAR(v, bs, 1e-9 * bs) << K << call;
            }
    }

    TEST(AsianPde, GreeksAreTheDerivativesOfTheOraclesPrice)
    {
        // Independent of the engine: central differences of the oracle's
        // price (Richardson-extrapolated in the bump, so the reference is
        // good to about its own pricing error over the bump), on the Monte
        // Carlo's dates with dividends.
        const double S = 100.0, r = 0.05, q = 0.02, sigma = 0.3, T = 1.0;
        const std::vector<double> times = registry_fixings(T);
        struct Case
        {
            bool call;
            double K;
        };
        for (const Case c : {Case{true, 90.0}, Case{true, 115.0}, Case{false, 100.0}})
        {
            const auto g = price_arithmetic_asian_vecer(vecer(c.call, S, c.K, T, r, q, sigma, times)).greeks;
            const auto price = [&](double s0, double vol, double rate, double dT)
            {
                AsianVecerOracle o{s0, rate, q, vol, T + dT};
                o.cells_per_dev = 100;
                o.steps_per_year = 2000;
                std::vector<double> shifted = times;
                for (double &t : shifted)
                    t += dT;
                return o.discrete(c.call, c.K, shifted);
            };
            const double p0 = price(S, sigma, r, 0.0);
            // f(h) a central difference of step h, error c h^2: (4 f(h/2) - f(h)) / 3.
            const auto richardson = [](auto f, double h)
            { return (4.0 * f(0.5 * h) - f(h)) / 3.0; };
            const double delta = richardson(
                [&](double h)
                { return (price(S + h, sigma, r, 0.0) - price(S - h, sigma, r, 0.0)) / (2.0 * h); },
                2.0);
            const double gamma = richardson(
                [&](double h)
                { return (price(S + h, sigma, r, 0.0) - 2.0 * p0 + price(S - h, sigma, r, 0.0)) / (h * h); },
                2.0);
            const double vega = richardson(
                [&](double h)
                { return (price(S, sigma + h, r, 0.0) - price(S, sigma - h, r, 0.0)) / (2.0 * h); },
                0.02);
            const double rho = richardson(
                [&](double h)
                { return (price(S, sigma, r + h, 0.0) - price(S, sigma, r - h, 0.0)) / (2.0 * h); },
                0.02);
            // The fixings move with the maturity: the step stays below the
            // first one (T / 252).
            const double theta = -richardson(
                [&](double h)
                { return (price(S, sigma, r, h) - price(S, sigma, r, -h)) / (2.0 * h); }, 0.003);
            const std::string id = std::string(c.call ? "call" : "put") + "_K" + std::to_string(static_cast<int>(c.K));
            std::cout << std::setprecision(6) << "[pde greeks] " << id << " delta " << *g.delta << " " << *g.delta - delta
                      << " gamma " << *g.gamma << " " << *g.gamma - gamma << " vega " << *g.vega << " "
                      << *g.vega - vega << " rho " << *g.rho << " " << *g.rho - rho << " theta " << *g.theta << " "
                      << *g.theta - theta << "\n";
            EXPECT_NEAR(*g.delta, delta, 1e-6) << id;
            EXPECT_NEAR(*g.gamma, gamma, 1e-6) << id;
            EXPECT_NEAR(*g.vega, vega, 3e-5) << id; // the reference's noise over a 1e-2 step
            EXPECT_NEAR(*g.rho, rho, 1e-5) << id;
            EXPECT_NEAR(*g.theta, theta, 3e-5) << id; // the reference's noise over a 3e-3 step
        }
    }

    TEST(AsianPde, GreeksKeepPutCallParity)
    {
        // C - P = e^{-rT} (E[A] - K), E[A] = S mean(e^{(r-q) t_i}): gamma and
        // vega agree, delta, rho and theta differ by the forward's. Exact
        // identities, so they hold far tighter than the oracle can check.
        const double S = 100.0, r = 0.05, q = 0.02, sigma = 0.3, T = 1.0;
        const std::vector<double> times = registry_fixings(T);
        const double n = static_cast<double>(times.size());
        double m = 0.0, dm_dr = 0.0, dm_dT = 0.0; // mean of e^{(r-q) t_i}, the fixings moving with T
        for (double t : times)
        {
            m += std::exp((r - q) * t) / n;
            dm_dr += t * std::exp((r - q) * t) / n;
            dm_dT += (r - q) * std::exp((r - q) * t) / n;
        }
        for (double K : {90.0, 100.0, 115.0})
        {
            const auto c = price_arithmetic_asian_vecer(vecer(true, S, K, T, r, q, sigma, times));
            const auto p = price_arithmetic_asian_vecer(vecer(false, S, K, T, r, q, sigma, times));
            const double df = std::exp(-r * T);
            EXPECT_NEAR(*c.greeks.delta - *p.greeks.delta, df * m, 1e-9) << K;
            EXPECT_NEAR(*c.greeks.gamma - *p.greeks.gamma, 0.0, 1e-9) << K;
            EXPECT_NEAR(*c.greeks.vega - *p.greeks.vega, 0.0, 1e-6) << K;
            EXPECT_NEAR(*c.greeks.rho - *p.greeks.rho, -T * df * (S * m - K) + df * S * dm_dr, 1e-6) << K;
            EXPECT_NEAR(*c.greeks.theta - *p.greeks.theta, -(-r * df * (S * m - K) + df * S * dm_dT), 1e-6) << K;
        }
    }

    TEST(AsianPde, AccurateWhereTheSpotMeetsTheKink)
    {
        // Z0 = 0 when K = e^{rT} S0 Q0: the spot's node and the payoff's
        // kink meet, and the grid drops the kink's anchor within 1 % of its
        // sinh width. Around and at that strike the price keeps its accuracy
        // against the oracle.
        const double S = 100.0, r = 0.03, q = 0.01, sigma = 0.25, T = 1.0;
        const std::vector<double> times = uniform_times(T, 12, false);
        double Q0 = 0.0;
        for (double t : times)
            Q0 += std::exp(-r * (T - t) - q * t) / 12.0;
        const double Katm = std::exp(r * T) * S * Q0;
        const AsianVecerOracle o{S, r, q, sigma, T};
        for (double dK : {-1e-2, -1e-4, -1e-7, 0.0, 1e-7, 1e-4, 1e-2})
        {
            const double K = Katm + dK;
            const double v = price_arithmetic_asian_vecer(vecer(true, S, K, T, r, q, sigma, times), {}, false).npv;
            const double truth = o.discrete(true, K, times);
            record_margin("pde_kink_dK" + std::to_string(dK), v, truth, 1e-8 * truth);
            EXPECT_NEAR(v, truth, 1e-8 * truth) << dK;
        }
    }

    TEST(AsianPde, FixingsAlreadyAboveTheStrikeMakeAForward)
    {
        // Half the fixings at 0 (the spot), a strike below half the spot:
        // A - K > 0 whatever happens, the call is a forward on the average.
        const std::vector<double> times = {0.0, 1.0};
        const auto c = price_arithmetic_asian_vecer(vecer(true, 100.0, 40.0, 1.0, 0.05, 0.02, 0.3, times));
        const double forward = std::exp(-0.05) * (0.5 * 100.0 + 0.5 * 100.0 * std::exp(0.03) - 40.0);
        EXPECT_NEAR(c.npv, forward, 1e-12);
        EXPECT_NEAR(price_arithmetic_asian_vecer(vecer(false, 100.0, 40.0, 1.0, 0.05, 0.02, 0.3, times)).npv, 0.0,
                    0.0);
        EXPECT_NEAR(*c.greeks.gamma, 0.0, 0.0);
    }

    TEST(AsianPde, RefusesWhatItCannotPrice)
    {
        EXPECT_THROW(price_arithmetic_asian_vecer(vecer(true, 100.0, 100.0, 1.0, 0.05, 0.0, 0.0)), InvalidInput);
        EXPECT_THROW(price_arithmetic_asian_vecer(vecer(true, 100.0, 100.0, 0.0, 0.05, 0.0, 0.2)), InvalidInput);
        EXPECT_THROW(price_arithmetic_asian_vecer(vecer(true, 100.0, 100.0, 1.0, 0.05, 0.0, 0.2, {1.5})),
                     InvalidInput);
        EXPECT_THROW(registry_asian(EngineKind::PDEFiniteDifference, true, 100.0, 100.0, 1.0, 0.05, 0.0, 0.2,
                                    AsianAverageType::Geometric),
                     UnsupportedInstrument);
    }
} // namespace quantModeling
