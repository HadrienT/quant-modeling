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
#include "quantModeling/models/equity/sabr_pde_2d.hpp"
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
        // Issue #500: Hagan 2002 and the arbitrage-free PDE (Hagan et al.
        // 2014) approximate SABR to O(nu^4 T^2) in vol, so BENCHOP's long
        // maturities are out of their reach: set I (T = 2) +1.9 % to +2.4 %
        // (Hagan) and +1.6 % to +2.1 % (PDE, converged in its grid), set II
        // (T = 10) +17 % to +36 % and +8 % to +20 %. The gaps stay pinned, so
        // that a change of either formula shows here; the accurate pricer
        // is the 2D PDE, tested on the same values by the SABRPde2D tests
        // below (errors 1.8e-5 and 2.9e-6 at its default grid).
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

    // ── the 2D PDE in (F, ln alpha) (issue #500) ───────────────────────────

    namespace
    {
        SABRPDE2DSettings grid_2d(std::size_t nx, std::size_t ny, std::size_t nt)
        {
            SABRPDE2DSettings st;
            st.x_intervals = nx;
            st.y_intervals = ny;
            st.time_steps = nt;
            return st;
        }

        std::vector<double> benchop_strikes(const BenchopSet &s)
        {
            return {benchop_strike(s, 0), benchop_strike(s, 1), benchop_strike(s, 2)};
        }
    } // namespace

    TEST(SABRPde2D, IsSecondOrderOnBenchopSlvSetI)
    {
        // Set I is exact (inverse Laplace, ~1e-14, and Antonov-Spector to
        // rounding above), so the whole error is the grid's. Doubling the
        // three grids divides it by 4 (measured 4.03, 4.00, 4.00 from
        // 150 x 60 x 40 to the default 300 x 120 x 80, and again to
        // 600 x 240 x 160: no floor from the domain). At the default it is
        // -1.6e-5 to -1.8e-5, 0.73 bp of implied vol at most: the target is
        // 1 bp, the accuracy that makes the pricer a reference for Hagan's
        // 1.9 % to 2.4 %.
        const auto strikes = benchop_strikes(kSetI);
        const auto coarse = sabr_pde_2d_prices(kSetI.F0, kSetI.T, params_of(kSetI), strikes, grid_2d(150, 60, 40));
        const auto fine = sabr_pde_2d_prices(kSetI.F0, kSetI.T, params_of(kSetI), strikes);
        for (int i = 0; i < 3; ++i)
        {
            const auto k = static_cast<std::size_t>(i);
            const double e_coarse = coarse.call_prices[k] - kSetI.value[i];
            const double e_fine = fine.call_prices[k] - kSetI.value[i];
            EXPECT_GT(e_coarse / e_fine, 3.5) << "i=" << i;
            EXPECT_LT(e_coarse / e_fine, 4.5) << "i=" << i;
            const double vol = black76_implied_vol(fine.call_prices[k], kSetI.F0, strikes[k], kSetI.T, 1.0);
            const double exact = black76_implied_vol(kSetI.value[i], kSetI.F0, strikes[k], kSetI.T, 1.0);
            record_margin("pde2d_A1_vol_" + std::to_string(i), vol, exact, 1e-4);
            EXPECT_NEAR(vol, exact, 1e-4) << "i=" << i;
        }
    }

    TEST(SABRPde2D, MatchesBenchopSlvSetIIWithinItsReferenceAccuracy)
    {
        // Set II (rho = -0.6, nu = 0.8, T = 10: Hagan +17 % to +36 %) has no
        // exact price; BENCHOP's comes from a modified Craig-Sneyd ADI on
        // 890 x 445 x 445 (appendix A.1), the same method as this one, to
        // about 1e-6. The default grid is within 2.9e-6 of it (0.05 bp of
        // vol), 600 x 240 x 160 within 1.1e-6 at the money: the reference's
        // own accuracy. Tolerances: 5e-6 and 2e-6.
        const auto strikes = benchop_strikes(kSetII);
        const auto pde = sabr_pde_2d_prices(kSetII.F0, kSetII.T, params_of(kSetII), strikes);
        for (int i = 0; i < 3; ++i)
        {
            const double v = pde.call_prices[static_cast<std::size_t>(i)];
            record_margin("pde2d_A2_" + std::to_string(i), v, kSetII.value[i], 5e-6);
            EXPECT_NEAR(v, kSetII.value[i], 5e-6) << "i=" << i;
        }
        const auto fine =
            sabr_pde_2d_prices(kSetII.F0, kSetII.T, params_of(kSetII), {strikes[1]}, grid_2d(600, 240, 160));
        record_margin("pde2d_A2_fine_1", fine.call_prices[0], kSetII.value[1], 2e-6);
        EXPECT_NEAR(fine.call_prices[0], kSetII.value[1], 2e-6);
    }

    TEST(SABRPde2D, WithoutVolOfVolIsCevAtSecondOrder)
    {
        // nu = 0 leaves the CEV diffusion on the x-lines alone: against
        // Cox-Schroder's sum, the error falls by 4 when the grids double
        // (the y grid is then a stack of copies).
        const double F0 = 0.5, T = 2.0, alpha = 0.5, beta = 0.5;
        const SABRParams p{alpha, beta, 0.0, 0.0};
        const std::vector<double> strikes{0.4, 0.5, 0.6};
        const auto coarse = sabr_pde_2d_prices(F0, T, p, strikes, grid_2d(150, 20, 40));
        const auto fine = sabr_pde_2d_prices(F0, T, p, strikes, grid_2d(300, 20, 80));
        for (std::size_t i = 0; i < strikes.size(); ++i)
        {
            const double exact = cev_call(F0, strikes[i], T, alpha, beta);
            const double e_coarse = coarse.call_prices[i] - exact, e_fine = fine.call_prices[i] - exact;
            std::cout << "[measure] pde2d_cev K=" << strikes[i] << " error=" << e_fine << " ratio=" << e_coarse / e_fine
                      << "\n";
            EXPECT_GT(e_coarse / e_fine, 3.5) << "K=" << strikes[i];
            EXPECT_LT(e_coarse / e_fine, 4.5) << "K=" << strikes[i];
        }
    }

    TEST(SABRPde2D, MatchesTheExactZeroCorrelationPriceAtLongMaturities)
    {
        // Antonov-Spector 2012's parameters (section 7: F0 = 1, v0 = 0.25,
        // gamma = 0.3), at rho = 0 where their formula is exact (eq. 2.15,
        // tests/support/sabr_oracle.hpp): every skew and maturity of their
        // tables. Measured at the default grid: -0.39 to -0.80 bp of vol.
        for (const double beta : {0.3, 0.6, 0.9})
            for (const double T : {10.0, 20.0})
            {
                const SABRParams p{0.25, beta, 0.0, 0.3};
                const std::vector<double> strikes{0.1, 1.0, 2.0};
                const auto pde = sabr_pde_2d_prices(1.0, T, p, strikes);
                for (std::size_t i = 0; i < strikes.size(); ++i)
                {
                    const double exact = sabr_zero_correlation_call(1.0, strikes[i], T, 0.25, beta, 0.3);
                    const double vol = black76_implied_vol(pde.call_prices[i], 1.0, strikes[i], T, 1.0);
                    const double target = black76_implied_vol(exact, 1.0, strikes[i], T, 1.0);
                    const std::string id = "pde2d_zc_b" + std::to_string(beta).substr(0, 3) + "_T" +
                                           std::to_string(static_cast<int>(T)) + "_K" + std::to_string(i);
                    record_margin(id, vol, target, 1e-4);
                    EXPECT_NEAR(vol, target, 1e-4) << "beta=" << beta << " T=" << T << " K=" << strikes[i];
                }
            }
    }

    namespace
    {
        /// Antonov & Spector 2012 (kbase
        /// `antonov-spector-2012-advanced-analytics-sabr-model`), section 7,
        /// Tables 1-18: F0 = 1, v0 = 0.25, gamma = 0.3, the Monte Carlo
        /// implied vol (%) at K = 0.4, 1.0, 1.6. The text layer puts some
        /// captions below their tables (checked: text); each table is
        /// identified by its Hagan column, which sabr_implied_vol reproduces
        /// at the money to the printed 0.01 % (asserted below).
        struct AntonovSpectorTable
        {
            int table;
            double beta, rho, T;
            double hagan_atm;
            double mc[3];
        };

        /// Our own Monte Carlo of the same tables (issue #632): 2e7 paths a
        /// table of SABRSimModel's scheme on the GPU (gpu/sabr.hpp; seeds 1
        /// to 10 of 2e6 paths, step 1/50), the call through the put and the
        /// parity C = P + F0 - K (the put's payoff is bounded; the call's
        /// variance at beta = 0.9, T = 20 left 60 bp of standard error on
        /// 2e6 paths). Implied vol (%) and its standard error (bp, through
        /// the Black vega). benchmarks/sabr_antonov_spector_mc.cpp
        /// (qm_sabr_antonov_spector_mc_bench 2e7 10, then 2e7 20), one V100,
        /// 2026-12-16; rerun 2026-12-17 after issue #690 (the shift's
        /// crossings of 0 now absorbed: tables 1, 4, 10 and 13 moved by 0.3
        /// to 2.1 bp, the others by 0.01 bp at most), and again after issue
        /// #718 (the crossing exact given the vol path, a fourth draw per
        /// step: a new stream, so every value moved within its noise, by 2.1
        /// bp at most, at K = 1.6, where the T = 10 tables all moved down
        /// together: the seeds are shared). Checked: at rho = 0
        /// the same runs meet the exact price within 1.8 standard errors at
        /// 10 and 20 years (beta 0.3 and 0.9); the step halved (1/100, 1e7
        /// paths) and independent seeds (1001 on, tables 1, 4, 10 to 15, 18)
        /// move them within their errors. The seeds are the same in every
        /// table, so the tables' errors are correlated.
        struct OwnMonteCarlo
        {
            int table;
            double vol[3]; // %
            double se_bp[3];
        };
        const OwnMonteCarlo kOwnMonteCarlo[] = {
            {1, {38.2218, 23.0899, 15.3416}, {0.73, 0.77, 1.39}},
            {2, {34.6443, 22.2904, 16.0569}, {0.67, 0.72, 1.27}},
            {3, {30.9793, 21.5857, 16.8229}, {0.58, 0.65, 1.15}},
            {4, {37.5311, 24.1036, 18.8113}, {0.72, 0.76, 1.17}},
            {5, {34.2580, 23.6136, 19.7318}, {0.65, 0.71, 1.09}},
            {6, {30.8146, 23.1215, 20.6743}, {0.57, 0.65, 1.00}},
            {7, {36.6298, 25.0267, 21.4998}, {0.70, 0.75, 1.08}},
            {8, {33.6085, 24.8437, 22.7346}, {0.63, 0.70, 1.00}},
            {9, {30.3976, 24.6198, 23.9989}, {0.56, 0.64, 0.93}},
            {10, {32.1742, 20.4099, 13.9366}, {0.58, 0.63, 0.93}},
            {11, {29.5891, 19.5863, 14.3313}, {0.54, 0.59, 0.87}},
            {12, {26.5864, 18.7850, 14.7508}, {0.48, 0.54, 0.81}},
            {13, {31.9426, 21.5271, 17.1515}, {0.57, 0.63, 0.84}},
            {14, {29.7092, 21.1437, 17.8784}, {0.53, 0.59, 0.79}},
            {15, {27.0267, 20.6593, 18.5683}, {0.48, 0.55, 0.74}},
            {16, {31.6814, 22.6915, 19.7878}, {0.56, 0.62, 0.79}},
            {17, {29.7532, 22.7226, 20.9407}, {0.53, 0.59, 0.75}},
            {18, {27.3642, 22.6018, 22.0450}, {0.47, 0.55, 0.71}},
        };
        const AntonovSpectorTable kAntonovSpector[] = {
            {1, 0.3, -0.8, 10, 24.27, {38.14, 23.04, 15.33}},
            {2, 0.6, -0.8, 10, 22.93, {34.63, 22.29, 16.07}},
            {3, 0.9, -0.8, 10, 21.71, {30.98, 21.6, 16.84}},
            {4, 0.3, -0.5, 10, 25.79, {37.48, 24.08, 18.8}},
            {5, 0.6, -0.5, 10, 24.87, {34.24, 23.61, 19.73}},
            {6, 0.9, -0.5, 10, 24.07, {30.81, 23.13, 20.68}},
            {7, 0.3, -0.2, 10, 26.80, {36.62, 25.02, 21.49}},
            {8, 0.6, -0.2, 10, 26.30, {33.6, 24.84, 22.73}},
            {9, 0.9, -0.2, 10, 25.93, {30.39, 24.63, 24.01}},
            {10, 0.3, -0.8, 20, 23.54, {32.13, 20.37, 13.92}},
            {11, 0.6, -0.8, 20, 20.86, {29.58, 19.58, 14.33}},
            {12, 0.9, -0.8, 20, 18.41, {26.59, 18.8, 14.77}},
            {13, 0.3, -0.5, 20, 26.58, {31.92, 21.52, 17.15}},
            {14, 0.6, -0.5, 20, 24.74, {29.72, 21.15, 17.88}},
            {15, 0.9, -0.5, 20, 23.14, {27.04, 20.67, 18.58}},
            {16, 0.3, -0.2, 20, 28.60, {31.68, 22.68, 19.78}},
            {17, 0.6, -0.2, 20, 27.61, {29.76, 22.74, 20.96}},
            {18, 0.9, -0.2, 20, 26.85, {27.39, 22.66, 22.12}},
        };

        void expect_antonov_spector_tables(double T)
        {
            const std::vector<double> strikes{0.4, 1.0, 1.6};
            for (const auto &t : kAntonovSpector)
            {
                if (t.T != T)
                    continue;
                const SABRParams p{0.25, t.beta, t.rho, 0.3};
                EXPECT_NEAR(100.0 * sabr_implied_vol(1.0, 1.0, T, p), t.hagan_atm, 0.005) << "table " << t.table;
                const auto pde = sabr_pde_2d_prices(1.0, T, p, strikes);
                const OwnMonteCarlo &own = kOwnMonteCarlo[t.table - 1];
                ASSERT_EQ(own.table, t.table);
                for (std::size_t i = 0; i < strikes.size(); ++i)
                {
                    const double vol = 100.0 * black76_implied_vol(pde.call_prices[i], 1.0, strikes[i], T, 1.0);
                    record_margin("pde2d_AS_table" + std::to_string(t.table) + "_K" + std::to_string(i), vol,
                                  t.mc[i], 0.10);
                    EXPECT_NEAR(vol, t.mc[i], 0.10) << "table " << t.table << " K=" << strikes[i];
                    // Our Monte Carlo: the PDE's own error (0.8 bp at worst
                    // against the exact rho = 0 price on these parameters,
                    // 0.56 bp against 900 x 480 x 240 at rho != 0, under
                    // 0.15 bp from a wider domain) as 1 bp, plus 2 standard
                    // errors of the Monte Carlo (issue #690's acceptance).
                    // Measured: |PDE - MC| at most 1.7 bp (tables 1 and 2,
                    // K = 1.6), 49 % of its bound the most used (table 3,
                    // K = 1.6; before #718, 70 % at table 7, K = 0.4). Before #690
                    // the Monte Carlo missed the shift's crossings of 0 and
                    // table 10 (beta 0.3, rho -0.8, 20 years) sat 1.6 to 3.0
                    // bp under the PDE (+1.4 to +2.4 on independent seeds);
                    // an independent Euler scheme with absorption tested on
                    // each step's Brownian bridge (4e7 paths, steps 1/250 to
                    // 1/4000) sided with the PDE: 32.18 / 20.42 / 13.94 to
                    // 13.95 % against the PDE's 32.17 / 20.41 / 13.95. Now
                    // 0.2 / 0.2 / 1.3 bp (-0.2 / 0.0 / 0.8 on seeds 1001 on);
                    // since #718 -0.2 / 0.2 / 1.4, and at the step 1/5 the
                    // absorbed mass 0.30645 and 0.30635 (seeds 1 and 1001)
                    // against the Euler scheme's 0.30644 to 0.30648 (0.30579
                    // and 0.30589 before #718).
                    const double tol = 0.01 + 2.0 * 0.01 * own.se_bp[i];
                    record_margin("pde2d_own_mc_table" + std::to_string(t.table) + "_K" + std::to_string(i), vol,
                                  own.vol[i], tol, 0.01 * own.se_bp[i]);
                    EXPECT_NEAR(vol, own.vol[i], tol) << "table " << t.table << " K=" << strikes[i];
                }
            }
        }
    } // namespace

    // Antonov-Spector's Monte Carlo states no error. Their own best
    // approximation (ZC Map) misses it by up to 450 bp, Hagan by up to
    // 3,500 bp. The PDE is within 3 bp in 14 tables and within 9 bp in all
    // (largest: table 1, beta = 0.3, rho = -0.8, 10Y, +8 bp at K = 0.4;
    // table 18, beta = 0.9, rho = -0.2, 20Y, -7 bp at K = 1.6), on the
    // default grid and on 400 x 200 x 200 alike (moved by under 1 bp),
    // while it is within 0.8 bp of the exact price at rho = 0 on the same
    // parameters (test above).
    //
    // Whose residual it is (issue #632): our own Monte Carlo, 2e7 paths a
    // table (kOwnMonteCarlo, standard errors 0.5 to 1.4 bp), puts
    // Antonov-Spector's values outside 3 of its standard errors in 13 of
    // the 54, by up to 8.7 bp: table 1 at K = 0.4 is 8.7 bp below ours
    // (6.6 before issue #690's fix of our scheme, 7.1 then on independent
    // seeds), table 18 at K = 1.6 7.8 bp above (6.0 on independent seeds,
    // 9.3 at the step halved), table 4 at K = 0.4 5.8 bp below. The PDE is
    // within 1.7 bp of ours everywhere, 0.7 bp and 0.4 bp at those two
    // points. So the residuals are the reference's, and the PDE is now held
    // to our Monte Carlo instead (1 bp + 2 standard errors);
    // Antonov-Spector's tables keep their 10 bp, their Monte Carlo's
    // measured error.

    TEST(SABRPde2D, MatchesAntonovSpectorMonteCarloTables10Y)
    {
        expect_antonov_spector_tables(10.0);
    }

    TEST(SABRPde2D, MatchesAntonovSpectorMonteCarloTables20Y)
    {
        expect_antonov_spector_tables(20.0);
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
