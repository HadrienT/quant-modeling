// WP 34 lot 8: SABR, CEV, Bachelier and rough Bergomi against the literature.
//
// Published values: BENCHOP-SLV (von Sydow et al. 2019, Int. J. Comput.
// Math. 96(10), problem 1, tables A1 and A2, kbase
// `von-sydow-et-al-2019-benchopslv-article`): SABR European calls, r = 0,
// strikes K = F0 exp(0.1 sqrt(T) delta), delta in {-1, 0, 1}.
//   Set I:  T = 2,  F0 = 0.5,  alpha = 0.5, nu = 0.4, beta = 0.5, rho = 0
//   Set II: T = 10, F0 = 0.07, alpha = 0.4, nu = 0.8, beta = 0.5, rho = -0.6
// (BENCHOP writes sigma0 for the library's alpha and alpha for its nu.)
// Values read from the born-digital text layer (checked: text). Set I was
// computed there by an exact inverse-Laplace formula (error ~1e-14) and is
// recomputed here by Antonov-Spector's exact formula to 2e-16 (checked:
// both). Set II comes from a converged ADI (error ~1e-6), with no
// independent route (checked: text).
//
// Oracles (tests/support/sabr_oracle.hpp): Antonov-Spector 2012 exact price
// at rho = 0 and Cox-Schroder's CEV price, both with the forward absorbed at
// 0, both recomputed at 40 digits with mpmath.
//
// Identities: CEV at beta = 0 is the absorbed Bachelier (reflection);
// SABR -> CEV at O(nu^2); Hagan 2002's implied vol is exact to O(T^2)
// (vol error ratio 4 when T halves); at beta = 0 Hagan's formula is the
// Bachelier price without the boundary (Choi et al. 2022, section 3.2);
// Schachermayer-Teichmann's at-the-money bound between Bachelier and
// Black-Scholes; rough Bergomi's E[V_t] = xi0(t) (Wick exponential, read
// through the log contract) and, at H -> 1/2 and rho = 0, the Hull-White
// mixing of a lognormal variance (Bergomi 2005's one-factor limit).

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/mc/rough_bergomi_hybrid.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/sabr_pde.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#include "support/sabr_oracle.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::cev_call;
        using test_support::sabr_zero_correlation_call;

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

        /// Calls at several strikes on one maturity, one label each: one run
        /// prices them all on the same paths.
        template <class T>
        struct CallStripT final : ISimulatableProduct<T>
        {
            std::vector<Real> K;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_;
            CallStripT(std::vector<Real> strikes, Real maturity)
                : K(std::move(strikes)), tl_{maturity}, dl_(1), labels_(K.size())
            {
                for (std::size_t i = 0; i < K.size(); ++i)
                    labels_[i] = "K" + std::to_string(i);
            }
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::max;
                out.resize(K.size());
                for (std::size_t i = 0; i < K.size(); ++i)
                    out[i] = max(p[0].spots[0] - K[i], 0.0) / p[0].numeraire;
            }
        };

        /// -2 ln(S_T / F_T), undiscounted: its mean is E[int_0^T V dt] under
        /// a log-Euler step, whatever the variance path.
        template <class T>
        struct LogContractT final : ISimulatableProduct<T>
        {
            Real F;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"log"};
            LogContractT(Real f, Real maturity)
                : F(f), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::log;
                out.assign(1, -2.0 * log(p[0].spots[0] / F));
            }
        };

        struct BenchopSet
        {
            const char *name;
            double T, F0, alpha, nu, beta, rho;
            double value[3]; ///< at delta = -1, 0, 1
        };
        const BenchopSet kSetI{"I", 2.0, 0.5, 0.5, 0.4, 0.5, 0.0, {0.221383196830866, 0.193836689413803, 0.166240814653231}};
        const BenchopSet kSetII{"II", 10.0, 0.07, 0.4, 0.8, 0.5, -0.6, {0.052450313614407, 0.046585753491306, 0.039291470612989}};

        double benchop_strike(const BenchopSet &s, int i)
        {
            return s.F0 * std::exp(0.1 * std::sqrt(s.T) * (i - 1));
        }
        SABRParams params_of(const BenchopSet &s)
        {
            return {s.alpha, s.beta, s.rho, s.nu};
        }

        double hagan_call(double F, double K, double T, const SABRParams &p)
        {
            return black76_call_price(F, K, T, sabr_implied_vol(F, K, T, p), 1.0);
        }

        /// The three BENCHOP strikes of a set, on the same paths.
        SimulationMCResult sabr_mc(const BenchopSet &s, double max_dt, int paths, int seed)
        {
            CallStripT<Real> product({benchop_strike(s, 0), benchop_strike(s, 1), benchop_strike(s, 2)}, s.T);
            SABRSimModel<Real> model(s.F0, 0.0, s.alpha, s.beta, s.rho, s.nu, max_dt);
            PricingSettings settings;
            settings.mc_paths = paths;
            settings.mc_seed = seed;
            settings.mc_antithetic = true;
            return simulate<Real>(product, model, settings);
        }
    } // namespace

    // ── the oracles ────────────────────────────────────────────────────────

    TEST(SABROracle, CevAtBetaZeroIsTheAbsorbedBachelier)
    {
        // dF = sigma dW absorbed at 0: by reflection, the paths that touch 0
        // and end above K are the mirror images of those ending below -K, so
        // C = C_Bach(K) - P_Bach(-K) (Choi et al. 2022, section 3.2: CEV at
        // beta -> 0 is the Bachelier model with the absorbing boundary).
        const double F = 1.0, T = 2.0, sigma = 0.6;
        for (const double K : {0.5, 1.0, 1.7})
        {
            const double reflected =
                bachelier_swaption(true, F, K, T, sigma, 1.0) - bachelier_swaption(false, F, -K, T, sigma, 1.0);
            EXPECT_NEAR(cev_call(F, K, T, sigma, 0.0), reflected, 1e-14) << "K=" << K;
        }
    }

    TEST(SABROracle, CevMatchesItsFortyDigitRecomputation)
    {
        // mpmath, 40 digits: F0 = 0.5, K = 0.55, T = 2, sigma = 0.5, beta = 0.5.
        EXPECT_NEAR(cev_call(0.5, 0.55, 2.0, 0.5, 0.5), 0.17392489555364735936, 2e-15);
    }

    TEST(SABROracle, ZeroCorrelationReproducesBenchopSlvSetI)
    {
        // BENCHOP-SLV computed set I by a different exact formula (inverse
        // Laplace, appendix A.1); Antonov-Spector's integral meets it to
        // rounding.
        for (int i = 0; i < 3; ++i)
        {
            const double v = sabr_zero_correlation_call(kSetI.F0, benchop_strike(kSetI, i), kSetI.T, kSetI.alpha,
                                                        kSetI.beta, kSetI.nu);
            record_margin("oracle_A1_" + std::to_string(i), v, kSetI.value[i], 1e-14);
            EXPECT_NEAR(v, kSetI.value[i], 1e-14);
        }
    }

    TEST(SABROracle, ZeroCorrelationTendsToCevAtOrderNuSquared)
    {
        // SABR at rho = 0 is a CEV run on the clock int alpha_t^2 dt (Antonov
        // et al. 2013): nu -> 0 gives CEV(alpha), the gap shrinking as nu^2
        // (40-digit values: 1.551e-4, 3.980e-5, 1.001e-5).
        const double F0 = 0.5, K = 0.55, T = 2.0, alpha = 0.5, beta = 0.5;
        const double cev = cev_call(F0, K, T, alpha, beta);
        double previous = 0.0;
        for (const double nu : {0.1, 0.05, 0.025})
        {
            const double gap = sabr_zero_correlation_call(F0, K, T, alpha, beta, nu) - cev;
            EXPECT_GT(gap, 0.0) << "nu=" << nu;
            if (previous > 0.0)
            {
                EXPECT_GT(previous / gap, 3.8) << "nu=" << nu;
                EXPECT_LT(previous / gap, 4.1) << "nu=" << nu;
            }
            previous = gap;
        }
        EXPECT_NEAR(previous, 1.00135e-5, 1e-9);
    }

    // ── Bachelier and Black-Scholes ────────────────────────────────────────

    TEST(Bachelier, SchachermayerTeichmannAtTheMoneyBound)
    {
        // Schachermayer-Teichmann 2008, Proposition 2: with sigma_B = S sigma,
        // 0 <= C_Bach - C_BS <= S (sigma sqrt T)^3 / (12 sqrt(2 pi)) (2.7), and
        // 0 <= sigma_BS - sigma_B / S <= T sigma_BS^3 / 12 (2.9). From the
        // series of Phi, Phi(x/2) - Phi(-x/2) = (x - x^3/24 + x^5/640 -
        // x^7/21504 + x^9/884736 - ...) / sqrt(2 pi), x = sigma sqrt T, the gap is S
        // x^3 / (24 sqrt(2 pi)) (1 - 3 x^2 / 80 + x^4 / 896 - x^6 / 36864 + ...):
        // order 3, at half the bound.
        const double S = 100.0, T = 1.0;
        const double leading = 1.0 / (24.0 * std::sqrt(2.0 * M_PI));
        for (const double sigma : {0.8, 0.4, 0.2, 0.1, 0.05})
        {
            const double x = sigma * std::sqrt(T);
            const double bach = bachelier_swaption(true, S, S, T, S * sigma, 1.0);
            const double bs = black76_call_price(S, S, T, sigma, 1.0);
            const double gap = bach - bs;
            EXPECT_GE(gap, 0.0) << "sigma=" << sigma;
            EXPECT_LE(gap, S * x * x * x / (12.0 * std::sqrt(2.0 * M_PI))) << "sigma=" << sigma;
            const double x2 = x * x;
            EXPECT_NEAR(gap / (S * x * x2 * leading), 1.0 - 3.0 * x2 / 80.0 + x2 * x2 / 896.0 - x2 * x2 * x2 / 36864.0,
                        1e-6 * x2 * x2 * x2 * x2 + 1e-10)
                << "sigma=" << sigma;

            const double sigma_bs = black76_implied_vol(bach, S, S, T, 1.0);
            EXPECT_GE(sigma_bs - sigma, -1e-12) << "sigma=" << sigma;
            EXPECT_LE(sigma_bs - sigma, T * sigma_bs * sigma_bs * sigma_bs / 12.0) << "sigma=" << sigma;
        }
    }

    TEST(Bachelier, HaganAtBetaZeroIsTheBachelierWithoutBoundary)
    {
        // At beta = 0 and nu = 0 Hagan's formula maps the normal vol alpha to
        // a Black vol; the asymptotics do not see the boundary at 0 (Choi et
        // al. 2022), so the target is the free Bachelier price. The mapping
        // is exact to O(T^2) in vol; at nu = 0 the error falls faster still
        // (measured -6.2e-6, -1.3e-6, -2.3e-7 at T = 1, 1/2, 1/4).
        const double F = 1.0, alpha = 0.3;
        const SABRParams p{alpha, 0.0, 0.0, 0.0};
        double previous = 0.0;
        for (const double T : {1.0, 0.5, 0.25})
        {
            const double K = 1.1;
            const double bach = bachelier_swaption(true, F, K, T, alpha, 1.0);
            const double vol_error = sabr_implied_vol(F, K, T, p) - black76_implied_vol(bach, F, K, T, 1.0);
            std::cout << "[measure] hagan_beta0 T=" << T << " vol_error=" << vol_error << "\n";
            EXPECT_LT(std::abs(vol_error), 1e-5 * T * T) << "T=" << T;
            if (previous != 0.0)
            {
                EXPECT_GT(previous / vol_error, 4.0) << "T=" << T;
            }
            previous = vol_error;
        }
    }

    // ── Hagan 2002 and the arbitrage-free PDE ──────────────────────────────

    TEST(SABRFormulas, HaganVolErrorIsOrderTSquared)
    {
        // Hagan et al. 2002 drop the O(eps^4) = O(nu^4 T^2) terms: against
        // the exact price at rho = 0 the ATM implied-vol error falls by 4 when
        // T halves (measured 5.7, 4.9, 4.35, 4.16 from T = 2 to 0.125). A
        // misprinted correction term would leave order 1.
        const double F0 = 0.5, alpha = 0.5, beta = 0.5, nu = 0.4;
        const SABRParams p{alpha, beta, 0.0, nu};
        double previous = 0.0;
        for (const double T : {0.5, 0.25, 0.125})
        {
            const double exact = sabr_zero_correlation_call(F0, F0, T, alpha, beta, nu);
            const double vol_error = sabr_implied_vol(F0, F0, T, p) - black76_implied_vol(exact, F0, F0, T, 1.0);
            EXPECT_GT(vol_error, 0.0) << "T=" << T;
            if (previous > 0.0)
            {
                EXPECT_GT(previous / vol_error, 3.9) << "T=" << T;
                EXPECT_LT(previous / vol_error, 4.6) << "T=" << T;
            }
            previous = vol_error;
        }
    }

    TEST(SABRFormulas, HaganWithoutVolOfVolIsCevToOrderTSquared)
    {
        // nu = 0: Hagan's formula is the CEV implied vol, exact to O(T^2).
        const double F0 = 0.5, K = 0.55, alpha = 0.5, beta = 0.5;
        const SABRParams p{alpha, beta, 0.0, 0.0};
        double previous = 0.0;
        for (const double T : {1.0, 0.5, 0.25})
        {
            const double cev = cev_call(F0, K, T, alpha, beta);
            const double vol_error = sabr_implied_vol(F0, K, T, p) - black76_implied_vol(cev, F0, K, T, 1.0);
            std::cout << "[measure] hagan_cev T=" << T << " vol_error=" << vol_error << "\n";
            if (previous != 0.0)
            {
                EXPECT_GT(previous / vol_error, 3.5) << "T=" << T;
                EXPECT_LT(previous / vol_error, 4.5) << "T=" << T;
            }
            previous = vol_error;
        }
    }

    TEST(SABRFormulas, ArbitrageFreePdeWithoutVolOfVolIsCevAtSecondOrder)
    {
        // nu = 0 makes Hagan et al. 2014's effective local vol exactly
        // alpha F^beta: the PDE solves CEV, its boundary at 1e-4 F0 standing
        // for the absorption at 0.
        const double F0 = 0.5, T = 2.0, alpha = 0.5, beta = 0.5;
        const SABRParams p{alpha, beta, 0.0, 0.0};
        const std::vector<double> strikes{0.4, 0.5, 0.6};
        std::vector<double> coarse_error;
        for (const std::size_t n : {200, 400})
        {
            SABRPDESettings settings;
            settings.n_space = n;
            settings.n_time = n / 2;
            const auto pde = sabr_arbitrage_free_prices(F0, T, p, strikes, settings);
            for (std::size_t i = 0; i < strikes.size(); ++i)
            {
                const double exact = cev_call(F0, strikes[i], T, alpha, beta);
                const double error = pde.call_prices[i] - exact;
                if (n == 200)
                    coarse_error.push_back(error);
                else
                {
                    record_margin("pde_cev_K" + std::to_string(strikes[i]), pde.call_prices[i], exact, 5e-6);
                    EXPECT_NEAR(pde.call_prices[i], exact, 5e-6);
                    EXPECT_GT(coarse_error[i] / error, 3.5) << "K=" << strikes[i];
                    EXPECT_LT(coarse_error[i] / error, 4.5) << "K=" << strikes[i];
                }
            }
        }
    }

    TEST(SABRFormulas, HaganAndPdeCarryTheirAsymptoticErrorOnBenchop)
    {
        // Known issue #500: Hagan 2002 and the arbitrage-free PDE
        // (Hagan et al. 2014) approximate SABR to O(nu^4 T^2) in vol, so
        // BENCHOP's long maturities are out of their reach: set I (T = 2)
        // +1.9 % to +2.4 % (Hagan) and +1.6 % to +2.1 % (PDE, converged in
        // its grid), set II (T = 10) +17 % to +36 % and +8 % to +20 %. The
        // gaps are pinned: when an accurate SABR pricer lands, test it on
        // these values and close the issue.
        const double hagan_gap[2][3] = {{4.29831584e-3, 4.12311222e-3, 3.91779829e-3},
                                        {9.10912502e-3, 1.16325275e-2, 1.42767723e-2}};
        const double pde_gap[2][3] = {{3.57106700e-3, 3.54175271e-3, 3.44831068e-3},
                                      {4.11564647e-3, 5.73349786e-3, 7.81352539e-3}};
        int k = 0;
        for (const BenchopSet *s : {&kSetI, &kSetII})
        {
            const std::vector<double> strikes{benchop_strike(*s, 0), benchop_strike(*s, 1), benchop_strike(*s, 2)};
            SABRPDESettings settings;
            settings.n_space = 400;
            settings.n_time = 200;
            const auto pde = sabr_arbitrage_free_prices(s->F0, s->T, params_of(*s), strikes, settings);
            for (int i = 0; i < 3; ++i)
            {
                const std::string id = std::string("A") + (k == 0 ? "1" : "2") + "_" + std::to_string(i);
                const double hagan = hagan_call(s->F0, strikes[i], s->T, params_of(*s)) - s->value[i];
                record_margin("hagan_" + id + "_pinned", hagan, hagan_gap[k][i], 1e-8);
                EXPECT_NEAR(hagan, hagan_gap[k][i], 1e-8) << "the Hagan gap moved: re-measure #500";
                const double pde_error = pde.call_prices[i] - s->value[i];
                record_margin("pde_" + id + "_pinned", pde_error, pde_gap[k][i], 1e-8);
                EXPECT_NEAR(pde_error, pde_gap[k][i], 1e-8) << "the PDE gap moved: re-measure #500";
            }
            ++k;
        }
    }

    // ── the Monte Carlo ────────────────────────────────────────────────────

    namespace
    {
        /// The three strikes of a set at the default step, within 3
        /// standard errors of BENCHOP's values.
        void expect_benchop_at_default_step(const BenchopSet &s)
        {
            const auto mc = sabr_mc(s, 1.0 / 50.0, 100000, 7);
            for (int i = 0; i < 3; ++i)
            {
                const double v = mc.values[static_cast<std::size_t>(i)];
                const double se = mc.std_errors[static_cast<std::size_t>(i)];
                record_margin(std::string("mc_") + s.name + "_" + std::to_string(i), v, s.value[i], 3.0 * se, se);
                EXPECT_NEAR(v, s.value[i], 3.0 * se) << "set " << s.name << " i=" << i;
            }
        }
    } // namespace

    // Issue #499: the forward is stepped conditionally on the vol path, by
    // the exact absorbed-CEV transition (models/equity/sabr_sim_model.hpp),
    // between the two halves of the correlation shift since issue #601.
    // The Euler step it replaced was high by +0.42 % on set I and +3.6 % to
    // +4.0 % on set II at the default 1/50, 5 to 8 standard errors.

    TEST(SABRMonteCarlo, MatchesBenchopSlvSetIAtTheDefaultStep)
    {
        // rho = 0: exact up to the mid-point clock on int alpha^2 dt, a
        // second-order error, -2.0e-5 at 1/10 (64 million GPU paths, F_T as
        // control variate, issue #601), so some 1e-6 at 1/50.
        expect_benchop_at_default_step(kSetI);
    }

    TEST(SABRMonteCarlo, MatchesBenchopSlvSetIIAtTheDefaultStep)
    {
        // rho = -0.6: the symmetric split of the correlation shift (issue
        // #601) leaves +1.6e-6 at the money at 1/50, standard error 1.6e-5
        // on 64 million GPU paths (the Lie split before it: +1.9e-4).
        expect_benchop_at_default_step(kSetII);
    }

    TEST(SABRMonteCarlo, ZeroCorrelationIsExactOnACoarseStep)
    {
        // At rho = 0 the forward is the absorbed CEV run on the clock int
        // alpha^2 dt, and its transitions compose: the step only enters
        // through the mid-point clock, second order, -1.2e-4 at 1/4 (-4.5e-4
        // at 1/2; 64 million GPU paths, F_T as control variate, issue #601),
        // under the noise of these paths (std error ~4e-4).
        const auto mc = sabr_mc(kSetI, 0.25, 100000, 11);
        for (int i = 0; i < 3; ++i)
        {
            const double v = mc.values[static_cast<std::size_t>(i)];
            const double se = mc.std_errors[static_cast<std::size_t>(i)];
            record_margin("mc_I_coarse_" + std::to_string(i), v, kSetI.value[i], 3.0 * se, se);
            EXPECT_NEAR(v, kSetI.value[i], 3.0 * se) << "i=" << i;
        }
    }

    TEST(SABRMonteCarlo, CorrelationShiftErrorShowsOnACoarseStep)
    {
        // What the step still costs at rho != 0 (issue #601): on set II at
        // 1/2 the price is high by 1.147e-3 at the money (64 million GPU
        // paths, the same step code, std error 1.6e-5), against 3.47e-3 when
        // the whole shift came before the Bessel step (#499). Pinned within
        // 4 standard errors of both runs, so that a change of the scheme
        // shows here: 200,000 paths resolve it to about 8 standard errors.
        const auto mc = sabr_mc(kSetII, 0.5, 200000, 13);
        const double bias = mc.values[1] - kSetII.value[1], se = mc.std_errors[1];
        std::cout << "[measure] mc_II_half bias=" << bias << " se=" << se << "\n";
        EXPECT_GT(bias, 4.0 * se);
        EXPECT_NEAR(bias, 1.147e-3, 4.0 * std::hypot(se, 1.6e-5));
    }

    // ── rough Bergomi ──────────────────────────────────────────────────────

    TEST(RoughBergomiLiterature, ExpectedVarianceIsTheForwardVariance)
    {
        // Bayer-Friz-Gatheral 2016: V_t = xi0(t) exp(eta W^alpha_t - eta^2
        // t^(2H) / 2) is a Wick exponential, E[V_t] = xi0(t) for every H. The
        // log contract reads it: under the log-Euler step, E[-2 ln(S_T /
        // F_T)] = sum_i E[V_(t_i)] dt exactly. The hybrid scheme's own
        // variance of W^alpha falls short of t^(2H) by 0.05 % (n = 100,
        // computed from its weights), which moves E[V_T] by -0.1 %, ten times
        // below this test's resolution.
        const double H = 0.1, eta = 1.9, rho = -0.7, xi0 = 0.04, T = 1.0;
        {
            LogContractT<Real> product(100.0, T);
            RoughBergomiSimModel<Real> model(100.0, 0.0, 0.0, xi0, eta, rho, H, 100);
            PricingSettings settings;
            settings.mc_paths = 200000;
            settings.mc_seed = 3;
            const auto mc = simulate<Real>(product, model, settings);
            record_margin("rbergomi_log_flat", mc.npv(), xi0 * T, 3.0 * mc.std_error(), mc.std_error());
            EXPECT_NEAR(mc.npv(), xi0 * T, 3.0 * mc.std_error());
        }
        {
            // A rising curve, read at the left end of each 1/100 step.
            ForwardVarianceCurve curve{{0.25, 0.5, 0.75, 1.0}, {0.02, 0.03, 0.04, 0.06}};
            double expected = 0.0;
            for (int i = 0; i < 100; ++i)
                expected += curve(i * 0.01) * 0.01;
            LogContractT<Real> product(100.0, T);
            RoughBergomiSimModel<Real> model(100.0, 0.0, 0.0, curve, eta, rho, H, 100);
            PricingSettings settings;
            settings.mc_paths = 200000;
            settings.mc_seed = 4;
            const auto mc = simulate<Real>(product, model, settings);
            record_margin("rbergomi_log_curve", mc.npv(), expected, 3.0 * mc.std_error(), mc.std_error());
            EXPECT_NEAR(mc.npv(), expected, 3.0 * mc.std_error());
        }
    }

    TEST(RoughBergomiLiterature, AtHalfTheVarianceIsLognormalAndMixes)
    {
        // At H = 1/2 the kernel is flat and V_t = xi0 exp(eta W_t - eta^2 t /
        // 2), Bergomi 2005's one-factor model without mean reversion. At rho
        // = 0 the price is Hull-White's mixing E[BS(int V dt)], estimated here
        // from our own exact lognormal variance on the engine's grid (left
        // points, as its log-Euler step). The hybrid engine needs H < 1/2
        // (its weights divide by H - 1/2): H = 0.4999 moves the price by
        // O(1e-4), far below the noise.
        const double S = 100.0, K = 100.0, T = 1.0, xi0 = 0.04, eta = 1.0;
        const std::size_t n = 50;
        RoughBergomiParams p;
        p.H = 0.4999;
        p.eta = eta;
        p.rho = 0.0;
        const RoughBergomiSettings settings{n, 200000, 11};
        const auto engine = rough_bergomi_price(S, K, T, 1.0, p, [&](Real)
                                                { return xi0; }, true, settings);

        std::mt19937_64 rng(5);
        std::normal_distribution<double> normal;
        const double dt = T / static_cast<double>(n);
        const int paths = 200000;
        double sum = 0.0, sum2 = 0.0;
        for (int j = 0; j < paths; ++j)
        {
            double W = 0.0, integrated = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                integrated += xi0 * std::exp(eta * W - 0.5 * eta * eta * static_cast<double>(i) * dt) * dt;
                W += std::sqrt(dt) * normal(rng);
            }
            const double v = black76_call_price(S, K, T, std::sqrt(integrated / T), 1.0);
            sum += v;
            sum2 += v * v;
        }
        const double mixing = sum / paths;
        const double mixing_se = std::sqrt((sum2 / paths - mixing * mixing) / paths);
        const double se = std::hypot(engine.std_error, mixing_se);
        record_margin("rbergomi_half_mixing", engine.price, mixing, 3.0 * se, se);
        EXPECT_NEAR(engine.price, mixing, 3.0 * se);
    }
} // namespace quantModeling
