// WP 34 lot 6: jump diffusions against the literature
// (blueprint/wp/34-literature-corpus.md).
//
// Test oracles written from the papers for the tests only (decision D4):
// support/jump_diffusion_oracle.hpp, Merton's Poisson series and Lewis's
// Fourier integral for Merton, Kou and Bates. They share no code with the
// library's simulation models. They are first checked against the published
// values (re-read in the papers, WP §2.1, and recomputed at 40 digits with
// mpmath, 2026-12-10), then the engines are measured against them. The
// library prices these models only by Monte Carlo
// (MertonJumpDiffusionSimModel, KouJumpDiffusionSimModel, BatesSimModel);
// there is no jump engine in the pricer registry, no PDE and no American.
//
// The published values, and what they are worth (WP §2.1 step 6):
// - d'Halluin, Forsyth & Vetzal (2005), kbase
//   `dhalluin-forsyth-vetzal-2005-jump-diffusion` (authors' version, text
//   layer read on pages 16-20): Table 1, sigma = 0.15, r = 0.05, ln Y ~
//   N(-0.90, 0.45^2), lambda = 0.1, T = 0.25, K = 100. "Exact solution" of
//   the call (Table 3), the put at S = 100 (Table 2) and the digital put
//   (Table 4) at S = 90, 100, 110, six decimals: all eleven are right to
//   their last digit. Table 5 gives the Kou call for p = 0.3445,
//   eta1 = 3.0465, eta2 = 3.0775 (same sigma, r, lambda, T): the exact
//   values are right; their own PDE column stops 3.4e-5 short at S = 100.
// - Patel & Mehra (2018), kbase `arxiv-1804.09043`, Table 2: the same
//   parameters, the put with its delta and gamma "in [28]" at S = 90, 100,
//   110 (read in the arXiv LaTeX). Eight of nine are right to six
//   decimals; the gamma at S = 100, printed 0.048825, is 0.0488256704: the
//   last digit is truncated, not rounded (6.7e-7).
// - Kou (2002), kbase `kou-2002-jump-diffusion-model-option`, footnote 9
//   (page image re-read): eta1 = 10, eta2 = 5, lambda = 1, p = 0.4,
//   sigma = 0.16, r = 5 %, S = 100, K = 98, T = 0.5, call 9.14732 by the Hh
//   series. Exact 9.1473173039: right to its five decimals.
// - BENCHOP (von Sydow et al. 2015), problem 5: the parameters only
//   (r = 0.03, lambda = 0.4, gamma = -0.5, delta = 0.4, sigma = 0.15,
//   K = 100, T = 1, S = 90, 100, 110), like problem 4 in lot 5: the
//   values are the 40-digit recomputation, status RECOMP. Its formula (A13)
//   writes the series with weights at lambda and a scaled spot; it equals
//   the lambda (1 + k) form to 1e-31.
//
// Not done in lot 6: Kou-Wang (2004)'s American, lookback and up-and-in
// tables (continuous monitoring and early exercise: no such engine under
// jumps), Petrella-Kou (2004) discrete barriers (paper not fetched), the
// American puts of d'Halluin et al. and Patel-Mehra, and Haug's Merton grid
// (Haug's book is not in the kbase).

#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/kou_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/merton_jump_diffusion_sim_model.hpp"
#include "support/jump_diffusion_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::BatesOracle;
        using test_support::HestonLewisOracle;
        using test_support::KouOracle;
        using test_support::MertonOracle;

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        double black_scholes(bool call, double S, double K, double r, double q, double vol, double T)
        {
            return test_support::jump_detail::black_scholes(call, S, K, r, q, vol, T).price;
        }

        // ── the published values ──────────────────────────────────────────

        /// A published value: what the paper prints, its exact value (40-digit
        /// recomputation) and the oracle's.
        struct Published
        {
            std::string id;
            std::function<double()> oracle;
            double exact;
            double printed;
            double printed_tolerance; ///< half a unit of the last printed digit
        };

        MertonOracle dhfv(double S)
        {
            return {S, 0.05, 0.0, 0.25, 0.15, 0.1, -0.90, 0.45};
        }
        MertonOracle benchop(double S)
        {
            return {S, 0.03, 0.0, 1.0, 0.15, 0.4, -0.5, 0.4};
        }
        KouOracle dhfv_kou(double S)
        {
            return {S, 0.05, 0.0, 0.25, 0.15, 0.1, 0.3445, 3.0465, 3.0775};
        }
        const KouOracle kKou2002{100.0, 0.05, 0.0, 0.5, 0.16, 1.0, 0.4, 10.0, 5.0};

        std::vector<Published> published()
        {
            const double h6 = 5e-7;
            return {
                {"dhfv_call_S90", []
                 { return dhfv(90).call(100); }, 0.52763802476035448, 0.527638, h6},
                {"dhfv_call_S100", []
                 { return dhfv(100).call(100); }, 4.3912456892026421, 4.391246, h6},
                {"dhfv_call_S110", []
                 { return dhfv(110).call(100); }, 12.643405833395184, 12.643406, h6},
                {"dhfv_put_S100", []
                 { return dhfv(100).put(100); }, 3.1490257385907849, 3.149026, h6},
                {"dhfv_digital_put_S90", []
                 { return dhfv(90).digital_put(100); }, 0.85489802081826583, 0.854898, h6},
                {"dhfv_digital_put_S100", []
                 { return dhfv(100).digital_put(100); }, 0.38715331838206414, 0.387153,
                 h6},
                {"dhfv_digital_put_S110", []
                 { return dhfv(110).digital_put(100); }, 0.077923214002374547, 0.077923,
                 h6},
                {"pm_put_S90", []
                 { return dhfv(90).put(100); }, 9.2854180741484973, 9.285418, h6},
                {"pm_put_S110", []
                 { return dhfv(110).put(100); }, 1.4011858827833269, 1.401186, h6},
                {"pm_delta_S90", []
                 { return dhfv(90).series(false, 100).delta; }, -0.84671537786308984, -0.846715,
                 h6},
                {"pm_delta_S100", []
                 { return dhfv(100).series(false, 100).delta; }, -0.35566306099615629, -0.355663,
                 h6},
                {"pm_delta_S110", []
                 { return dhfv(110).series(false, 100).delta; }, -0.058101231976855708, -0.058101,
                 h6},
                {"pm_gamma_S90", []
                 { return dhfv(90).series(false, 100).gamma; }, 0.034860138991182227, 0.034860, h6},
                // Printed 0.048825: truncated, 6.7e-7 from the exact value.
                {"pm_gamma_S100", []
                 { return dhfv(100).series(false, 100).gamma; }, 0.048825670350722128, 0.048825,
                 1e-6},
                {"pm_gamma_S110", []
                 { return dhfv(110).series(false, 100).gamma; }, 0.012129411952811922, 0.012129, h6},
                {"kou2002_fn9", []
                 { return kKou2002.call(98); }, 9.1473173039369267, 9.14732, 5e-6},
                {"dhfv_kou_call_S90", []
                 { return dhfv_kou(90).call(100); }, 0.67267733163244516, 0.672677, h6},
                {"dhfv_kou_call_S100", []
                 { return dhfv_kou(100).call(100); }, 3.9734788496795988, 3.973479, h6},
                {"dhfv_kou_call_S110", []
                 { return dhfv_kou(110).call(100); }, 11.794582990254749, 11.794583, h6},
                {"benchop_p5_S90", []
                 { return benchop(90).call(100); }, 7.5425260126697933, 7.5425260126697933, 0.0},
                {"benchop_p5_S100", []
                 { return benchop(100).call(100); }, 14.336250885310665, 14.336250885310665,
                 0.0},
                {"benchop_p5_S110", []
                 { return benchop(110).call(100); }, 22.359969565189870, 22.359969565189870,
                 0.0},
            };
        }

        // ── products ──────────────────────────────────────────────────────

        enum class Payoff
        {
            Call,
            Put,
            DigitalPut,
            DeflatedSpot
        };

        template <class T>
        struct EuropeanT final : ISimulatableProduct<T>
        {
            Payoff kind;
            Real K;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            EuropeanT(Payoff k, Real strike, Real maturity)
                : kind(k), K(strike), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::max;
                const T &s = p[0].spots[0];
                switch (kind)
                {
                    case Payoff::Call:
                        out.assign(1, max(s - K, 0.0) / p[0].numeraire);
                        break;
                    case Payoff::Put:
                        out.assign(1, max(K - s, 0.0) / p[0].numeraire);
                        break;
                    case Payoff::DigitalPut:
                        out.assign(1, T(to_double(s) < K ? 1.0 : 0.0) / p[0].numeraire);
                        break;
                    case Payoff::DeflatedSpot:
                        out.assign(1, s / p[0].numeraire);
                        break;
                }
            }
        };

        /// Plain pseudo-random paths, antithetic: the standard error of an
        /// i.i.d. sample, so a z-score is a z-score (#494 is about RQMC's).
        PricingSettings mc_settings(int paths, int seed)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = seed;
            s.mc_antithetic = true;
            s.mc_sampler = SamplerKind::PseudoRandom;
            return s;
        }

        SimulationMCResult merton_mc(const MertonOracle &o, Payoff kind, double K, int paths, int seed)
        {
            EuropeanT<Real> product(kind, K, o.T);
            MertonJumpDiffusionSimModel<Real> model(o.S, o.r, o.q, o.sigma, o.lambda, o.mu, o.delta);
            return simulate<Real>(product, model, mc_settings(paths, seed));
        }

        SimulationMCResult kou_mc(const KouOracle &o, Payoff kind, double K, int paths, int seed)
        {
            EuropeanT<Real> product(kind, K, o.T);
            KouJumpDiffusionSimModel<Real> model(o.S, o.r, o.q, o.sigma, o.lambda, o.p, o.eta1, o.eta2);
            return simulate<Real>(product, model, mc_settings(paths, seed));
        }

        struct TapeSwitch
        {
            aad::Tape *saved = aad::Number::tape;
            explicit TapeSwitch(aad::Tape &t) { aad::Number::tape = &t; }
            ~TapeSwitch() { aad::Number::tape = saved; }
        };

        AADSimulResults merton_aad(const MertonOracle &o, Payoff kind, double K, std::size_t paths, int seed)
        {
            using aad::Number;
            aad::Tape tape;
            TapeSwitch guard(tape);
            EuropeanT<Number> product(kind, K, o.T);
            MertonJumpDiffusionSimModel<Number> model{Number(o.S), Number(o.r), Number(o.q), Number(o.sigma),
                                                      Number(o.lambda), Number(o.mu), Number(o.delta)};
            return simulate_aad(product, model, paths, seed);
        }
    } // namespace

    // ── the oracles against the papers ──────────────────────────────────────

    TEST(JumpOracle, ReproducesThePublishedValues)
    {
        for (const auto &c : published())
        {
            const double v = c.oracle();
            record_margin("oracle_" + c.id, v, c.exact, 1e-11);
            EXPECT_NEAR(v, c.exact, 1e-11) << c.id;
            // The paper's own digits against the exact value (WP §2.1 step 6).
            EXPECT_NEAR(c.printed, c.exact, c.printed_tolerance) << c.id << " as printed";
        }
    }

    // ── identities ──────────────────────────────────────────────────────────

    TEST(JumpOracle, MertonSeriesEqualsFourier)
    {
        // Merton (1976): two independent routes to the same price, the
        // Poisson series and Lewis's integral of the characteristic function.
        for (const MertonOracle &o : {dhfv(90), dhfv(100), dhfv(110), benchop(90), benchop(100), benchop(110)})
            for (double K : {80.0, 100.0, 125.0})
            {
                const double series = o.call(K), fourier = o.call_fourier(K);
                record_margin("merton_series_fourier_S" + std::to_string(static_cast<int>(o.S)), fourier, series,
                              1e-11);
                EXPECT_NEAR(fourier, series, 1e-11) << o.S << " " << K;
            }
    }

    TEST(JumpOracle, BenchopWeightedFormEqualsTheSeries)
    {
        // BENCHOP (A13): weights at lambda, spot scaled by (1 + k)^n
        // e^{-lambda k T}, rate r. The series weights at lambda (1 + k) with r_n.
        for (const MertonOracle &o : {benchop(90), benchop(100), benchop(110), dhfv(100)})
        {
            const double k = o.k();
            double w = std::exp(-o.lambda * o.T), a13 = 0.0;
            for (int n = 0; n < 200; ++n)
            {
                const double s = std::pow(1.0 + k, n) * std::exp(-o.lambda * o.T * k) * o.S;
                a13 += w * black_scholes(true, s, 100.0, o.r, o.q, std::sqrt(o.sigma * o.sigma + o.delta * o.delta * n / o.T),
                                         o.T);
                w *= o.lambda * o.T / (n + 1.0);
            }
            EXPECT_NEAR(a13, o.call(100.0), 1e-12) << o.S;
        }
    }

    TEST(JumpOracle, NoJumpsIsBlackScholes)
    {
        // lambda = 0 exactly (Merton 1976; Kou 2002 Corollary 3 (2)).
        MertonOracle m = dhfv(100);
        m.lambda = 0.0;
        KouOracle k = kKou2002;
        k.lambda = 0.0;
        for (double K : {80.0, 100.0, 120.0})
        {
            EXPECT_NEAR(m.call(K), black_scholes(true, 100, K, m.r, m.q, m.sigma, m.T), 1e-13);
            EXPECT_NEAR(m.call_fourier(K), black_scholes(true, 100, K, m.r, m.q, m.sigma, m.T), 1e-11);
            EXPECT_NEAR(k.call(K), black_scholes(true, 100, K, k.r, k.q, k.sigma, k.T), 1e-11);
        }
    }

    TEST(JumpOracle, KouWithVanishingJumpsIsBlackScholes)
    {
        // Kou (2002) Corollary 3 (1): eta1, eta2 -> infinity gives Black-
        // Scholes. The jump variance is lambda E[J^2] = O(1/eta^2), so the
        // gap falls by 4 each time eta doubles.
        auto gap = [](double eta)
        {
            const KouOracle o{100.0, 0.05, 0.0, 0.5, 0.16, 1.0, 0.4, eta, eta};
            return o.call(98.0) - black_scholes(true, 100, 98, 0.05, 0.0, 0.16, 0.5);
        };
        const double g1 = gap(200.0), g2 = gap(400.0), g3 = gap(800.0);
        EXPECT_GT(g1, 0.0);
        EXPECT_NEAR(g1 / g2, 4.0, 0.05);
        EXPECT_NEAR(g2 / g3, 4.0, 0.02);
        EXPECT_LT(std::abs(g3), 1e-3);
    }

    TEST(JumpOracle, BatesWithVanishingVolOfVolIsMerton)
    {
        // Bates (1996) with xi -> 0 and v0 = theta is Merton with sigma^2 =
        // theta: the gap is O(rho xi), O(xi^2) at rho = 0 (as Heston's in
        // lot 5). QuantLib's batesmodel.cpp checks the same limit. Below
        // xi = 5e-3 the characteristic function cancels and the quadrature
        // takes seconds, so the orders are read on [5e-3, 2e-2], where the
        // ratio at rho != 0 still carries its O(xi) correction (1.977, then
        // 1.989).
        auto gap = [](double xi, double rho)
        {
            const BatesOracle b{{100.0, 0.05, 0.0, 1.0, 0.0433, 1.0, 0.0433, xi, rho}, 2.0, -0.2, 0.2};
            const MertonOracle m{100.0, 0.05, 0.0, 1.0, std::sqrt(0.0433), 2.0, -0.2, 0.2};
            return b.put(95.0) - m.put(95.0);
        };
        EXPECT_NEAR(gap(2e-2, -0.5) / gap(1e-2, -0.5), 2.0, 0.03);
        EXPECT_NEAR(gap(1e-2, -0.5) / gap(5e-3, -0.5), 2.0, 0.015);
        EXPECT_NEAR(gap(2e-2, 0.0) / gap(1e-2, 0.0), 4.0, 0.02);
        EXPECT_NEAR(gap(1e-2, 0.0) / gap(5e-3, 0.0), 4.0, 0.005);
    }

    TEST(JumpOracle, BatesWithoutJumpsIsHeston)
    {
        const HestonLewisOracle h{100.0, 0.03, 0.0, 1.0, 0.0225, 2.0, 0.0225, 0.25, -0.5};
        const BatesOracle b{h, 0.0, -0.5, 0.4};
        for (double K : {90.0, 100.0, 110.0})
            EXPECT_NEAR(b.call(K), h.call(K), 1e-13) << K;
    }

    // ── the engines against the oracles ─────────────────────────────────────

    TEST(JumpEngines, MertonMonteCarloMatchesTheSeries)
    {
        // One exact step per date: unbiased, so within its standard error.
        struct Run
        {
            std::string id;
            MertonOracle o;
            Payoff kind;
            double truth;
        };
        const std::vector<Run> runs = {
            {"dhfv_call_S90", dhfv(90), Payoff::Call, dhfv(90).call(100)},
            {"dhfv_call_S100", dhfv(100), Payoff::Call, dhfv(100).call(100)},
            {"dhfv_call_S110", dhfv(110), Payoff::Call, dhfv(110).call(100)},
            {"dhfv_put_S100", dhfv(100), Payoff::Put, dhfv(100).put(100)},
            {"dhfv_digital_put_S100", dhfv(100), Payoff::DigitalPut, dhfv(100).digital_put(100)},
            {"benchop_p5_S90", benchop(90), Payoff::Call, benchop(90).call(100)},
            {"benchop_p5_S100", benchop(100), Payoff::Call, benchop(100).call(100)},
            {"benchop_p5_S110", benchop(110), Payoff::Call, benchop(110).call(100)},
        };
        int seed = 1;
        for (const auto &run : runs)
        {
            const auto r = merton_mc(run.o, run.kind, 100.0, 400000, seed++);
            record_margin("merton_mc_" + run.id, r.npv(), run.truth, 3.5 * r.std_error(), r.std_error());
            EXPECT_NEAR(r.npv(), run.truth, 3.5 * r.std_error()) << run.id;
        }
    }

    TEST(JumpEngines, MertonAadDeltaMatchesPatelMehra)
    {
        // Patel-Mehra Table 2's put deltas, through the tape.
        for (double S : {90.0, 100.0, 110.0})
        {
            const auto r = merton_aad(dhfv(S), Payoff::Put, 100.0, 200000, 3);
            const double truth = dhfv(S).series(false, 100.0).delta;
            ASSERT_EQ(r.risk_labels[0], "spot");
            record_margin("merton_aad_delta_S" + std::to_string(static_cast<int>(S)), r.risks[0], truth,
                          3.5 * r.risk_std_errors[0], r.risk_std_errors[0]);
            EXPECT_NEAR(r.risks[0], truth, 3.5 * r.risk_std_errors[0]) << S;
        }
    }

    TEST(JumpEngines, JumpIntensityRiskIsExact)
    {
        // Issue #495. The jump count comes from a plain double draw, so the
        // tape sees lambda only through the compensator -lambda k T; the
        // value of one more jump comes from the count's score,
        // E[f sum_i (N_i / lambda - dt_i)], which the models report through
        // add_path_score(). Before it, BENCHOP problem 5 gave 25.9 for 16.4.
        const auto central = [](auto price, double lambda)
        {
            const double h = 1e-5;
            return (price(lambda + h) - price(lambda - h)) / (2.0 * h);
        };
        const auto check = [](const std::string &id, const AADSimulResults &r, std::size_t index, double truth)
        {
            ASSERT_EQ(r.risk_labels[index], "jump_intensity") << id;
            record_margin("aad_jump_intensity_" + id, r.risks[index], truth, 3.5 * r.risk_std_errors[index],
                          r.risk_std_errors[index]);
            EXPECT_NEAR(r.risks[index], truth, 3.5 * r.risk_std_errors[index]) << id;
        };

        const MertonOracle mo = benchop(100);
        check("merton_benchop5", merton_aad(mo, Payoff::Call, 100.0, 200000, 5), 4,
              central(
                  [&](double l)
                  {
                      MertonOracle b = mo;
                      b.lambda = l;
                      return b.call(100.0);
                  },
                  mo.lambda));

        using aad::Number;
        {
            const KouOracle ko = kKou2002;
            aad::Tape tape;
            TapeSwitch guard(tape);
            EuropeanT<Number> product(Payoff::Call, 98.0, ko.T);
            KouJumpDiffusionSimModel<Number> model{Number(ko.S), Number(ko.r), Number(ko.q),
                                                   Number(ko.sigma), Number(ko.lambda), Number(ko.p),
                                                   Number(ko.eta1), Number(ko.eta2)};
            check("kou2002", simulate_aad(product, model, 200000, 6), 4,
                  central(
                      [&](double l)
                      {
                          KouOracle b = ko;
                          b.lambda = l;
                          return b.call(98.0);
                      },
                      ko.lambda));
        }
        {
            // Bates on a fine variance step, so that the Euler bias stays
            // inside the risk's standard error.
            const HestonLewisOracle h{100.0, 0.03, 0.0, 1.0, 0.0225, 2.0, 0.0225, 0.25, -0.5};
            const BatesOracle bo{h, 0.4, -0.5, 0.4};
            aad::Tape tape;
            TapeSwitch guard(tape);
            EuropeanT<Number> product(Payoff::Call, 100.0, h.T);
            BatesSimModel<Number> model{Number(h.S), Number(h.r), Number(h.q), Number(h.v0),
                                        Number(h.kappa), Number(h.theta), Number(h.xi), Number(h.rho),
                                        Number(bo.lambda), Number(bo.mu), Number(bo.delta), 1.0 / 200.0};
            check("bates", simulate_aad(product, model, 100000, 7), 8,
                  central(
                      [&](double l)
                      {
                          BatesOracle b = bo;
                          b.lambda = l;
                          return b.call(100.0);
                      },
                      bo.lambda));
        }
    }

    TEST(JumpEngines, SecondOrderAadRefusesAJumpCount)
    {
        // The score's own derivatives are not implemented: the forward-over-
        // adjoint engine refuses a model with a score rather than return a
        // gamma without its likelihood-ratio part.
        using aad::Number;
        aad::Tape tape;
        TapeSwitch guard(tape);
        const MertonOracle o = benchop(100);
        EuropeanT<SecondOrderNumber> product(Payoff::Call, 100.0, o.T);
        MertonJumpDiffusionSimModel<SecondOrderNumber> model{
            SecondOrderNumber(o.S), SecondOrderNumber(o.r), SecondOrderNumber(o.q),
            SecondOrderNumber(o.sigma), SecondOrderNumber(o.lambda), SecondOrderNumber(o.mu),
            SecondOrderNumber(o.delta)};
        EXPECT_THROW(simulate_aad_second_order(product, model, 0, 64), InvalidInput);
    }

    TEST(JumpEngines, KouMonteCarloMatchesThePublishedCases)
    {
        struct Run
        {
            std::string id;
            KouOracle o;
            double K;
        };
        const std::vector<Run> runs = {
            {"kou2002_fn9", kKou2002, 98.0},
            {"dhfv_kou_call_S90", dhfv_kou(90), 100.0},
            {"dhfv_kou_call_S100", dhfv_kou(100), 100.0},
            {"dhfv_kou_call_S110", dhfv_kou(110), 100.0},
        };
        int seed = 21;
        for (const auto &run : runs)
        {
            const auto r = kou_mc(run.o, Payoff::Call, run.K, 400000, seed++);
            const double truth = run.o.call(run.K);
            record_margin("kou_mc_" + run.id, r.npv(), truth, 3.5 * r.std_error(), r.std_error());
            EXPECT_NEAR(r.npv(), truth, 3.5 * r.std_error()) << run.id;
        }
    }

    TEST(JumpEngines, KouMonteCarloStaysAMartingaleWhenLambdaTIsLarge)
    {
        // Issue #496. A European is one step of length T, so at Kou-Wang
        // (2004) Table 2's lambda = 7, T = 1 the jump count exceeds 10 with
        // probability 0.099. The old fixed budget of 10 jumps per step cut
        // it, and the deflated spot's mean fell to 99.799; the budget is now
        // sized so that P(N > budget) < 1e-16.
        const KouOracle o{100.0, 0.05, 0.0, 1.0, 0.2, 7.0, 0.6, 25.0, 25.0};
        const auto r = kou_mc(o, Payoff::DeflatedSpot, 0.0, 400000, 31);
        record_margin("kou_martingale_lambda7", r.npv(), o.S, 3.5 * r.std_error(), r.std_error());
        EXPECT_NEAR(r.npv(), o.S, 3.5 * r.std_error());
        // Kou-Wang's at-the-money European put against the oracle.
        const auto put = kou_mc(o, Payoff::Put, 100.0, 400000, 32);
        record_margin("kou_put_lambda7", put.npv(), o.put(100.0), 3.5 * put.std_error(), put.std_error());
        EXPECT_NEAR(put.npv(), o.put(100.0), 3.5 * put.std_error());
    }

    TEST(JumpEngines, KouJumpSideRiskIsExact)
    {
        // Which side a jump lands on comes from a plain double, as the jump
        // count does, but the inverse CDF is continuous at the side
        // boundary u = 1 - p (both branches give a zero jump there): a path
        // that changes side changes nothing, so the pathwise derivative in p
        // is the whole of dV/dp, unlike lambda's.
        using aad::Number;
        const KouOracle o = kKou2002;
        aad::Tape tape;
        TapeSwitch guard(tape);
        EuropeanT<Number> product(Payoff::Call, 98.0, o.T);
        KouJumpDiffusionSimModel<Number> model{Number(o.S), Number(o.r), Number(o.q), Number(o.sigma),
                                               Number(o.lambda), Number(o.p), Number(o.eta1), Number(o.eta2)};
        const auto r = simulate_aad(product, model, 200000, 7);
        ASSERT_EQ(r.risk_labels[5], "jump_prob_up");
        const double h = 1e-5;
        KouOracle up = o, dn = o;
        up.p += h;
        dn.p -= h;
        const double truth = (up.call(98.0) - dn.call(98.0)) / (2.0 * h);
        record_margin("kou_aad_jump_prob_up", r.risks[5], truth, 3.5 * r.risk_std_errors[5], r.risk_std_errors[5]);
        EXPECT_NEAR(r.risks[5], truth, 3.5 * r.risk_std_errors[5]);
    }

    TEST(JumpEngines, BatesMonteCarloAgainstTheOracle)
    {
        // BENCHOP problem 4's Heston (Feller satisfied) with problem 5's
        // jumps. The model steps its variance by full-truncation Euler at
        // max_dt = 1/50 by default.
        const HestonLewisOracle h{100.0, 0.03, 0.0, 1.0, 0.0225, 2.0, 0.0225, 0.25, -0.5};
        const BatesOracle o{h, 0.4, -0.5, 0.4};
        for (double max_dt : {1.0 / 50.0, 1.0 / 200.0})
            for (double K : {90.0, 100.0, 110.0})
            {
                EuropeanT<Real> product(Payoff::Call, K, h.T);
                BatesSimModel<Real> model(h.S, h.r, h.q, h.v0, h.kappa, h.theta, h.xi, h.rho, o.lambda, o.mu,
                                          o.delta, max_dt);
                const auto r = simulate<Real>(product, model, mc_settings(400000, 41));
                const double truth = o.call(K);
                record_margin("bates_mc_dt" + std::to_string(static_cast<int>(1.0 / max_dt)) + "_K" +
                                  std::to_string(static_cast<int>(K)),
                              r.npv(), truth, 3.5 * r.std_error(), r.std_error());
                EXPECT_NEAR(r.npv(), truth, 3.5 * r.std_error()) << max_dt << " " << K;
            }
    }
} // namespace quantModeling
