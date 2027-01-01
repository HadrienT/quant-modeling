// WP 34 lot 3: barriers and lookbacks against the literature
// (blueprint/wp/34-literature-corpus.md).
//
// Two test oracles, written from the papers for the tests only (decision D4):
// - support/discrete_barrier_oracle.hpp: a single barrier monitored on m
//   dates, by carrying the law of ln S from date to date on a grid;
// - support/lookback_oracle.hpp: the continuous closed forms (Goldman, Sosin
//   & Gatto 1979; Conze & Viswanathan 1991) and the discrete prices by the
//   Lindley recursion of the drawdown.
// Each oracle is first checked against the published values (re-read on the
// page images, WP §2.1), then the engines are measured against the oracles.
//
// The published values, and what they are worth (WP §2.1 step 6):
// - Fusai, Abrahams & Sgarra (2006), kbase
//   `fusai-et-al-2006-exact-analytical-solution-discrete`, down-and-out call,
//   S0 = K = 100, r = 0.1, sigma = 0.3, T = 0.2: Wiener-Hopf prices with ten
//   digits, the Pade [40/60] column, which agrees with Broadie & Yamamoto
//   (2005) to the last digit (Table II); their continuity-correction column
//   is the Broadie-Glasserman-Kou formula to ten digits too (Table V).
// - Broadie, Glasserman & Kou (1997), kbase
//   `broadie-et-al-1997-continuity-correction-discrete-barrier`, Tables 2.1
//   and 2.2, same option: three decimals; their "True" column comes from a
//   trinomial tree and is good to about 1e-3 (the m = 50, H = 99 row prints
//   2.337 where Fusai's ten digits give 2.33639).
// - Broadie, Glasserman & Kou (1999), kbase
//   `broadie-et-al-1999-connecting-discrete-continuous-path`, discrete
//   floating lookback puts, S0 = 100, r = 0.1, sigma = 0.3: Table 2 (one
//   analytic value, seven digits), Table 3 (five decimals, extrapolated
//   trinomial, good to 5e-6 against the oracle), Table 4 (a predetermined
//   maximum: good to about 1.5e-4 only, and 5.9e-4 off on one row, which two
//   independent recomputations confirm; see below).
// - Goldman, Sosin & Gatto (1979) Table 1 and Conze & Viswanathan (1991)
//   Tables I and II: two decimals, continuous monitoring. One Conze &
//   Viswanathan value is off by more than its rounding (see below).

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/engines/analytic/discrete_barrier.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/discrete_barrier_oracle.hpp"
#include "support/library_product.hpp"
#include "support/lookback_oracle.hpp"
#include "support/rqmc_tolerance.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::DiscreteBarrierOracle;
        using test_support::LookbackOracle;

        // The option of Fusai et al. and of Broadie, Glasserman & Kou (1997).
        constexpr double kS = 100.0, kK = 100.0, kR = 0.1, kVol = 0.3, kT = 0.2;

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

        BarrierClosedFormTerms dao_call(double H)
        {
            BarrierClosedFormTerms t;
            t.type = BarrierType::DownAndOut;
            t.is_call = true;
            t.spot = kS;
            t.strike = kK;
            t.barrier = H;
            t.maturity = kT;
            t.rate = kR;
            t.dividend = 0.0;
            t.vol = kVol;
            return t;
        }

        /// What the barrier oracle is worth after Richardson, measured below
        /// against Fusai's ten digits (largest error 2e-8 at m = 100).
        constexpr double kOracleError = 5e-8;

        DiscreteBarrierOracle fusai_oracle(int m)
        {
            return DiscreteBarrierOracle{kS, kR, 0.0, kVol, kT, m};
        }

        struct DiscreteRow
        {
            int m;
            double H, price;
            double rounding; ///< half a unit of the last printed digit
        };

        // Fusai, Abrahams & Sgarra (2006): Table II (Pade [40/60]), Table V
        // (Pade [40/60], m <= 1000) and Table I (Pade, five decimals).
        const std::vector<DiscreteRow> kFusaiExact = {
            {5, 99.0, 4.4891724312, 5e-11},
            {25, 99.0, 2.8124392982, 5e-11},
            {50, 99.0, 2.3363868958, 5e-11},
            {10, 99.0, 3.6728077261, 5e-11},
            {100, 99.0, 1.9905218655, 5e-11},
            {1000, 99.0, 1.4334240496, 5e-11},
            {5, 90.0, 6.24292, 5e-6},
            {5, 95.0, 5.67111, 5e-6},
            {5, 99.5, 4.29702, 5e-6},
            {5, 99.9, 4.13824, 5e-6},
        };
    } // namespace

    // ── The barrier oracle against the literature ──────────────────────

    TEST(DiscreteBarrierOracle, ReproducesFusaiAbrahamsSgarra)
    {
        for (const auto &row : kFusaiExact)
        {
            if (row.m > 100)
                continue; // the oracle's cost grows as m^1.5: m = 1000 is the engines' case below
            const double v = fusai_oracle(row.m).knock_out(true, kK, row.H);
            const double tol = row.rounding + kOracleError;
            record_margin("fusai_m" + std::to_string(row.m) + "_H" + std::to_string(row.H), v, row.price, tol);
            EXPECT_NEAR(v, row.price, tol) << "m=" << row.m << " H=" << row.H;
        }
    }

    TEST(DiscreteBarrierOracle, ConvergesAtSecondOrderAndExtrapolates)
    {
        const auto o = fusai_oracle(25);
        const double exact = 2.8124392982;
        const double e1 = o.knock_out_at(true, kK, 99.0, 0.0, 20, 1) - exact;
        const double e2 = o.knock_out_at(true, kK, 99.0, 0.0, 20, 2) - exact;
        const double e3 = o.knock_out_at(true, kK, 99.0, 0.0, 20, 4) - exact;
        std::cout << "[oracle] errors at 20/40/80 points per deviation: " << e1 << " " << e2 << " " << e3 << "\n";
        EXPECT_NEAR(std::log2(e1 / e2), 2.0, 0.3);
        EXPECT_NEAR(std::log2(e2 / e3), 2.0, 0.3);
    }

    TEST(DiscreteBarrierOracle, ReproducesBroadieGlassermanKouTrue)
    {
        // Tables 2.1 (m = 50) and 2.2 (m = 25, 5): H, then the "True"
        // column, good to about 1e-3 (a trinomial tree).
        struct Row
        {
            int m;
            double H, truth;
        };
        const std::vector<Row> rows = {
            {50, 85, 6.322},
            {50, 86, 6.306},
            {50, 87, 6.281},
            {50, 88, 6.242},
            {50, 89, 6.184},
            {50, 90, 6.098},
            {50, 91, 5.977},
            {50, 92, 5.810},
            {50, 93, 5.584},
            {50, 94, 5.288},
            {50, 95, 4.907},
            {50, 96, 4.427},
            {50, 97, 3.834},
            {50, 98, 3.126},
            {50, 99, 2.337},
            {25, 85, 6.326},
            {25, 87, 6.292},
            {25, 89, 6.210},
            {25, 91, 6.032},
            {25, 93, 5.688},
            {25, 95, 5.081},
            {25, 97, 4.116},
            {25, 99, 2.813},
            {5, 85, 6.337},
            {5, 87, 6.321},
            {5, 89, 6.281},
            {5, 91, 6.187},
            {5, 93, 6.000},
            {5, 95, 5.671},
            {5, 97, 5.167},
            {5, 99, 4.489},
        };
        for (const auto &row : rows)
        {
            const double v = fusai_oracle(row.m).knock_out(true, kK, row.H);
            record_margin("bgk97_m" + std::to_string(row.m) + "_H" + std::to_string(static_cast<int>(row.H)), v,
                          row.truth, 1e-3);
            EXPECT_NEAR(v, row.truth, 1e-3) << "m=" << row.m << " H=" << row.H;
        }
    }

    // ── The library's closed forms against the literature ──────────────

    TEST(BarrierClosedFormLiterature, ReinerRubinsteinAndTheShiftReproduceTheTables)
    {
        // Fusai et al. Table V: the continuous price (m = infinity) and the
        // continuity correction, ten digits each. Their correction takes
        // beta = 0.5826, the value Broadie, Glasserman & Kou print (backed out
        // of all six rows to 1e-9); the library takes the exact
        // -zeta(1/2) / sqrt(2 pi) = 0.58259716, which moves the m = 10 price
        // by 8.7e-6. Reiner-Rubinstein at their shifted barrier reproduces
        // them to the tenth digit, and the library's shift differs from
        // theirs by the rounding of beta only.
        EXPECT_NEAR(reiner_rubinstein_barrier(dao_call(99.0)), 1.1707930349, 5e-11);
        const std::vector<std::pair<int, double>> corrected = {
            {10, 3.3813685612}, {100, 1.9685666052}, {1000, 1.4334835904}, {10000, 1.2549196172}, {100000, 1.1975023139}, {1000000, 1.1792498768}};
        for (const auto &[m, v] : corrected)
        {
            const double shift = std::sqrt(kT / m) * kVol;
            EXPECT_NEAR(reiner_rubinstein_barrier(dao_call(99.0 * std::exp(-0.5826 * shift))), v, 5e-10) << "m=" << m;
            EXPECT_NEAR(broadie_glasserman_kou_barrier(dao_call(99.0), m),
                        reiner_rubinstein_barrier(dao_call(99.0 * std::exp(-0.5825971579390106 * shift))), 1e-13);
        }
        // Table I (m = 5): continuous price and continuity correction (beta =
        // 0.5826 again), five decimals.
        const std::vector<std::array<double, 3>> table1 = {{90.0, 5.97724, 6.24813},
                                                           {95.0, 4.39750, 5.64562},
                                                           {99.0, 1.17079, 4.04952},
                                                           {99.5, 0.60480, 3.73716},
                                                           {99.9, 0.12408, 3.46577}};
        for (const auto &[H, cont, cc] : table1)
        {
            EXPECT_NEAR(reiner_rubinstein_barrier(dao_call(H)), cont, 5e-6) << "H=" << H;
            const double shifted = H * std::exp(-0.5826 * kVol * std::sqrt(kT / 5));
            EXPECT_NEAR(reiner_rubinstein_barrier(dao_call(shifted)), cc, 5e-6) << "H=" << H;
        }
        // Broadie, Glasserman & Kou (1997) Table 2.1, m = 50: the continuous
        // barrier and the corrected one, (1), three decimals.
        const std::vector<std::array<double, 3>> table21 = {
            {85, 6.308, 6.322}, {86, 6.283, 6.306}, {87, 6.244, 6.281}, {88, 6.185, 6.242}, {89, 6.099, 6.184}, {90, 5.977, 6.098}, {91, 5.808, 5.977}, {92, 5.579, 5.810}, {93, 5.277, 5.585}, {94, 4.888, 5.288}, {95, 4.398, 4.907}, {96, 3.792, 4.428}, {97, 3.060, 3.836}, {98, 2.189, 3.121}, {99, 1.171, 2.271}};
        for (const auto &[H, cont, cc] : table21)
        {
            EXPECT_NEAR(reiner_rubinstein_barrier(dao_call(H)), cont, 5e-4) << "H=" << H;
            EXPECT_NEAR(broadie_glasserman_kou_barrier(dao_call(H), 50), cc, 5e-4) << "H=" << H;
        }
    }

    // ── The lookback oracle against the literature ─────────────────────

    TEST(LookbackOracle, ContinuousReproducesGoldmanSosinGatto)
    {
        // Table 1: S = M = 100, r = 0.06, sigma^2 = r/2, 2r, 4r (the paper's
        // columns r = 2 sigma^2, sigma^2 / 2, sigma^2 / 4); P_max is the
        // floating put, C_min the floating call. Two decimals.
        const double r = 0.06;
        const std::vector<double> T = {0.2, 0.5, 1.0, 5.0};
        const std::vector<std::vector<std::pair<double, double>>> table = {
            {{5.72, 6.62}, {12.31, 12.31}, {18.02, 16.82}},
            {{8.62, 10.84}, {19.35, 19.35}, {28.88, 25.92}},
            {{11.51, 15.88}, {27.10, 27.10}, {41.33, 35.50}},
            {{19.79, 39.22}, {56.14, 56.14}, {93.27, 67.35}},
        };
        const std::vector<double> var = {r / 2, 2 * r, 4 * r};
        for (std::size_t i = 0; i < T.size(); ++i)
            for (std::size_t j = 0; j < var.size(); ++j)
            {
                const LookbackOracle o{100.0, r, 0.0, std::sqrt(var[j]), T[i]};
                EXPECT_NEAR(o.floating_continuous(false, 100.0), table[i][j].first, 5e-3) << T[i] << " " << var[j];
                EXPECT_NEAR(o.floating_continuous(true, 100.0), table[i][j].second, 5e-3) << T[i] << " " << var[j];
            }
    }

    TEST(LookbackOracle, ContinuousReproducesConzeViswanathan)
    {
        // r = 0.1, sigma = 0.2, S0 = 100, 3 and 6 months. Two decimals.
        const std::vector<double> T = {0.25, 0.5};
        const double call[] = {8.95, 13.19}, put[] = {6.98, 9.29}; // Table I
        for (int i = 0; i < 2; ++i)
        {
            const LookbackOracle o{100.0, 0.1, 0.0, 0.2, T[i]};
            EXPECT_NEAR(o.floating_continuous(true, 100.0), call[i], 5e-3);
            EXPECT_NEAR(o.floating_continuous(false, 100.0), put[i], 5e-3);
        }
        // Table II, options on extrema: K, then call and put at 3 and 6
        // months.
        struct Row
        {
            double K, c3, c6, p3, p6;
        };
        const std::vector<Row> rows = {
            {95, 14.32, 18.92, 2.76, 4.44}, {100, 9.45, 14.17, 6.48, 8.32}, {105, 5.34, 9.89, 11.36, 13.07}};
        for (const auto &row : rows)
            for (int i = 0; i < 2; ++i)
            {
                const LookbackOracle o{100.0, 0.1, 0.0, 0.2, T[i]};
                const double c = o.fixed_continuous(true, row.K, 100.0), p = o.fixed_continuous(false, row.K, 100.0);
                const double pc = i == 0 ? row.c3 : row.c6, pp = i == 0 ? row.p3 : row.p6;
                if (row.K == 95 && i == 1)
                {
                    // Printed 18.92; the closed form gives 18.92634, and so
                    // does the paper's own Table I through the identity
                    // call(K <= M) = floating put + S - K e^{-rT}:
                    // 9.2931 + 100 - 95 e^{-0.05} = 18.9263. An erratum of
                    // 1.3e-3 beyond the rounding (WP §2.1 step 7).
                    EXPECT_NEAR(c, 18.92634, 1e-5);
                    EXPECT_NEAR(c, o.floating_continuous(false, 100.0) + 100.0 - 95.0 * std::exp(-0.05), 1e-12);
                }
                else
                    EXPECT_NEAR(c, pc, 5e-3) << "K=" << row.K << " T=" << T[i];
                EXPECT_NEAR(p, pp, 5e-3) << "K=" << row.K << " T=" << T[i];
            }
    }

    TEST(LookbackOracle, ReproducesBroadieGlassermanKou1999)
    {
        const LookbackOracle half{100.0, 0.1, 0.0, 0.3, 0.5};
        // Table 3's continuous price and Table 4's, with a predetermined
        // maximum of 110 and 120. Five decimals.
        EXPECT_NEAR(half.floating_continuous(false, 100.0), 15.35256, 5e-6);
        EXPECT_NEAR(half.floating_continuous(false, 110.0), 16.84677, 5e-6);
        EXPECT_NEAR(half.floating_continuous(false, 120.0), 21.06454, 5e-6);
        // Table 2: with m = 4 dates and T = 0.2 the paper calls the price
        // analytic, 6.574365. The oracle gives 6.5743661, and a backward
        // induction of the value function (exact on the reflection,
        // Gauss-Legendre and cubic splines, 2026-12-09) 6.5743660939: the
        // printed value is 1.1e-6 low, below what matters but above its
        // seventh digit.
        const LookbackOracle fifth{100.0, 0.1, 0.0, 0.3, 0.2};
        const double t2 = fifth.floating_discrete(false, 100.0, 4);
        record_margin("bgk99_table2_m4", t2, 6.5743660939, 2e-8);
        EXPECT_NEAR(t2, 6.5743660939, 2e-8);
        EXPECT_NEAR(t2, 6.574365, 1.5e-6);
        // Table 3: discrete floating put, T = 0.5, m dates.
        const std::vector<std::pair<int, double>> t3 = {{5, 10.06425}, {10, 11.39775}, {20, 12.44463}, {40, 13.23942}, {80, 13.82950}, {160, 14.26104}};
        for (const auto &[m, v] : t3)
        {
            const double o = half.floating_discrete(false, 100.0, m);
            record_margin("bgk99_table3_m" + std::to_string(m), o, v, 1e-5);
            EXPECT_NEAR(o, v, 1e-5) << "m=" << m;
        }
        // Table 4: a predetermined maximum. The paper's trinomial handles it
        // less well: its "True" column is good to about 1.5e-4, and its first
        // row (S+ = 110, m = 5) prints 13.29955 where the oracle gives
        // 13.300137 and so does a backward induction of the value function
        // with an exact treatment of the reflection (Gauss-Legendre on the
        // continuation region, cubic splines; 13.3001357, 2026-12-09), an
        // erratum of 5.9e-4 (WP §2.1 step 7).
        struct Row
        {
            double plus;
            int m;
            double truth;
        };
        const std::vector<Row> t4 = {
            {110, 10, 14.12285}, {110, 20, 14.80601}, {110, 40, 15.34459}, {110, 80, 15.75452}, {110, 160, 16.05908}, {120, 5, 18.83723}, {120, 10, 19.32291}, {120, 20, 19.74330}, {120, 40, 20.08297}, {120, 80, 20.34598}, {120, 160, 20.54389}};
        for (const auto &row : t4)
        {
            const double o = half.floating_discrete(false, row.plus, row.m);
            record_margin("bgk99_table4_S" + std::to_string(static_cast<int>(row.plus)) + "_m" +
                              std::to_string(row.m),
                          o, row.truth, 1.5e-4);
            EXPECT_NEAR(o, row.truth, 1.5e-4) << "S+=" << row.plus << " m=" << row.m;
        }
        const double first = half.floating_discrete(false, 110.0, 5);
        EXPECT_NEAR(first, 13.3001357, 2e-6);
        EXPECT_GT(first - 13.29955, 5e-4) << "the erratum is still there";
    }

    TEST(LookbackOracle, DiscreteTendsToContinuousAtTheBroadieGlassermanKouRate)
    {
        // The discrete maximum is the continuous one shifted down by
        // beta sigma sqrt(dt) (BGK 1999, Theorem 3): the error of the
        // corrected continuous price falls like 1/m, against 1/sqrt(m)
        // uncorrected (their Table 3 shows the same).
        const LookbackOracle o{100.0, 0.05, 0.02, 0.25, 1.0};
        const double beta = 0.5825971579390106;
        const double cont = o.floating_continuous(false, 100.0);
        double previous = 0.0;
        for (int m : {16, 64})
        {
            const double c = beta * 0.25 * std::sqrt(1.0 / m);
            const double approx = std::exp(-c) * (cont + 100.0 * std::exp(-0.02)) - 100.0 * std::exp(-0.02);
            const double err = std::abs(o.floating_discrete(false, 100.0, m) - approx);
            if (previous > 0.0)
            {
                EXPECT_GT(previous / err, 3.0) << "m=" << m; // 1/m: a factor 4
            }
            previous = err;
        }
    }

    TEST(LookbackOracle, FixedAndFloatingIdentitiesHoldDateByDate)
    {
        // The fixed strike from the floating one (support/lookback_oracle.hpp)
        // is an identity: check it against a direct Monte Carlo free route,
        // the m = 1 case, where the maximum of S and S_T is explicit.
        const LookbackOracle o{100.0, 0.05, 0.02, 0.25, 1.0};
        // m = 1: call on max(S, S_T) with K = 110 is the vanilla call (K above S).
        const double sd = 0.25;
        const double d1 = (std::log(100.0 / 110.0) + 0.03) / sd + 0.5 * sd;
        const double vanilla = 100.0 * std::exp(-0.02) * LookbackOracle::Phi(d1) -
                               110.0 * std::exp(-0.05) * LookbackOracle::Phi(d1 - sd);
        EXPECT_NEAR(o.fixed_discrete(true, 110.0, 100.0, 1), vanilla, 1e-7);
        // m = 1, K = 90 below S: E[max(S, S_T)] - K discounted
        // = S e^{-rT} + call(K = S) - K e^{-rT}.
        const double d1s = 0.03 / sd + 0.5 * sd;
        const double atm = 100.0 * std::exp(-0.02) * LookbackOracle::Phi(d1s) -
                           100.0 * std::exp(-0.05) * LookbackOracle::Phi(d1s - sd);
        EXPECT_NEAR(o.fixed_discrete(true, 90.0, 100.0, 1), (100.0 - 90.0) * std::exp(-0.05) + atm, 1e-7);
    }
} // namespace quantModeling

namespace quantModeling
{
    namespace
    {
        BarrierBSInput fusai_input(int m, double H, bool bridge = false)
        {
            BarrierBSInput in{kS, kK, kT, kR, 0.0, kVol, true};
            in.barrier_type = BarrierType::DownAndOut;
            in.barrier_level = H;
            in.n_steps = m;
            in.brownian_bridge = bridge;
            in.compute_greeks = false;
            return in;
        }

        PricingResult registry_barrier(const BarrierBSInput &in, EngineKind e)
        {
            return default_registry().price(
                PricingRequest{InstrumentKind::EquityBarrierOption, ModelKind::BlackScholes, e, PricingInput{in}});
        }

        /// What the PDE reaches at 3200 cells and 32 steps per interval on
        /// Fusai's rows: 4.1e-4 at H = 99.9 before #489's grid, 9.3e-5 at
        /// worst since (m = 100, the time error of 32 steps a date).
        constexpr double kPdeFusaiTolerance = 1.5e-4;

        /// What the quadrature engine adds to Fusai's rounding (measured below).
        constexpr double kQuadratureError = 1e-9;

        PdeLocalVolInput fusai_pde(int m, double H, int cells, int steps)
        {
            PdeLocalVolInput in;
            in.spot = kS;
            in.rate = kR;
            in.dividend = 0.0;
            in.vol = kVol;
            in.is_call = true;
            in.strike = kK;
            in.maturity = kT;
            in.lower_barrier = H;
            in.space_steps = cells;
            in.time_steps = steps;
            in.compute_greeks = false;
            for (int i = 1; i <= m; ++i)
                in.monitoring_dates.push_back(kT * i / m);
            return in;
        }
    } // namespace

    TEST(DiscreteBarrierEngines, PdeConvergesToFusaiAbrahamsSgarra)
    {
        // 3200 cells and 32 time steps per monitoring interval. Each date
        // knocks the solution out below the barrier, a discontinuity the
        // scheme smooths with Rannacher steps; the time error is second order
        // in the steps of an interval (on m = 100 with the old grid: 3.6e-2
        // at 2 steps, 7.1e-3 at 4, 2.5e-3 at 8, 1.3e-3 at 16; issue #489).
        for (const auto &row : kFusaiExact)
        {
            if (row.m > 100)
                continue;
            const double v = price_pde_local_vol(fusai_pde(row.m, row.H, 3200, std::max(400, 32 * row.m))).npv;
            const std::string id = "pde_fusai_m" + std::to_string(row.m) + "_H" + std::to_string(row.H);
            record_margin(id, v, row.price, kPdeFusaiTolerance);
            EXPECT_NEAR(v, row.price, kPdeFusaiTolerance) << id;
        }
    }

    TEST(DiscreteBarrierEngines, RegistryPdeDefaultsHoldEveryRow)
    {
        // The registry's PDE at its defaults (800 cells, 400 steps): until
        // #489 400 steps were spread over the dates whatever their number, so
        // m = 1000 got one step a date (2.8e-2 off) and m = 100 four (7.1e-3).
        // The solver now gives every interval 32 steps at least and
        // concentrates its grid at the barrier: 1.3e-4 at worst (m = 5,
        // H = 99.9), 1.5e-5 at m = 1000.
        for (const auto &row : kFusaiExact)
        {
            auto in = fusai_input(row.m, row.H);
            const double v = registry_barrier(in, EngineKind::PDEFiniteDifference).npv;
            const std::string id = "pde_registry_fusai_m" + std::to_string(row.m) + "_H" + std::to_string(row.H);
            record_margin(id, v, row.price, 2e-4 + row.rounding);
            EXPECT_NEAR(v, row.price, 2e-4 + row.rounding) << id;
        }
    }

    TEST(DiscreteBarrierEngines, PdeIsSecondOrderInSpace)
    {
        // m = 5, H = 99 (1 % below the spot), 1600 steps per interval so that
        // space dominates. Since #489 the grid concentrates around a discrete
        // barrier at a tenth of the usual width: the error is no longer even
        // from one refinement to the next (measured 1.8e-4, 9.6e-5, 1.8e-5,
        // 1.8e-6 at 200 to 1600 cells), so the order is taken over the three
        // doublings, 2.2.
        const double exact = 4.4891724312;
        const auto err = [&](int cells)
        { return std::abs(price_pde_local_vol(fusai_pde(5, 99.0, cells, 8000)).npv - exact); };
        const double coarse = err(200), fine = err(1600);
        const double order = std::log2(coarse / fine) / 3.0;
        std::cout << "[order] 200 -> 1600 cells: " << coarse << " -> " << fine << ", order " << order << "\n";
        EXPECT_GT(order, 1.8);
        // At the registry's 800 cells and 80 steps a date: 3.8e-5.
        EXPECT_LT(std::abs(price_pde_local_vol(fusai_pde(5, 99.0, 800, 400)).npv - exact), 5e-5);
    }

    TEST(DiscreteBarrierEngines, AnalyticReproducesFusaiAbrahamsSgarra)
    {
        // The registry's Analytic engine without the bridge is the backward
        // quadrature of discrete_barrier.hpp (#490): every row of Fusai et
        // al., m = 1000 included, to their printed digits.
        for (const auto &row : kFusaiExact)
        {
            const double v = registry_barrier(fusai_input(row.m, row.H), EngineKind::Analytic).npv;
            const double tol = row.rounding + kQuadratureError;
            const std::string id = "quadrature_fusai_m" + std::to_string(row.m) + "_H" + std::to_string(row.H);
            record_margin(id, v, row.price, tol);
            EXPECT_NEAR(v, row.price, tol) << id;
        }
    }

    TEST(DiscreteBarrierEngines, ShiftIsAnApproximationNearTheSpot)
    {
        // Broadie-Glasserman-Kou's shifted barrier, which the Analytic engine
        // used before #490: accurate far from the spot, not close to it, as
        // the paper says (their Table 2.2) and Fusai's Table V shows.
        // Measured: 5.2e-3 at H = 90, m = 5; 0.44 at H = 99 (-9.8 %); 0.67 at
        // H = 99.9 (-16 %); 5.8e-5 at H = 99, m = 1000.
        EXPECT_NEAR(broadie_glasserman_kou_barrier(dao_call(90.0), 5), 6.24292, 6e-3);
        EXPECT_NEAR(broadie_glasserman_kou_barrier(dao_call(99.0), 5), 4.4891724312 - 0.4396654, 1e-6)
            << "the known error moved: re-measure";
        EXPECT_NEAR(broadie_glasserman_kou_barrier(dao_call(99.0), 1000), 1.4334240496, 1e-4);
    }

    TEST(DiscreteBarrierEngines, QuadratureMatchesTheOracleOnEveryContract)
    {
        // Down and up, call and put, in and out, a rebate, a dividend yield,
        // the barrier on either side of the strike; the oracle is good to
        // about 5e-8 (kOracleError).
        const DiscreteBarrierOracle o{100.0, 0.05, 0.02, 0.25, 0.75, 12};
        const BarrierType types[] = {BarrierType::DownAndOut, BarrierType::DownAndIn, BarrierType::UpAndOut,
                                     BarrierType::UpAndIn};
        for (const BarrierType type : types)
        {
            const bool up = type == BarrierType::UpAndOut || type == BarrierType::UpAndIn;
            const bool in = type == BarrierType::DownAndIn || type == BarrierType::UpAndIn;
            for (const double H : up ? std::vector<double>{101.0, 110.0, 125.0} : std::vector<double>{80.0, 95.0, 99.5})
                for (const bool call : {true, false})
                    for (const double K : {90.0, 105.0})
                        for (const double rebate : {0.0, 3.0})
                        {
                            BarrierClosedFormTerms t;
                            t.type = type;
                            t.is_call = call;
                            t.spot = o.S;
                            t.strike = K;
                            t.barrier = H;
                            t.rebate = rebate;
                            t.maturity = o.T;
                            t.rate = o.r;
                            t.dividend = o.q;
                            t.vol = o.sigma;
                            const double v = discrete_barrier_quadrature(t, o.m, false).npv;
                            const double ref = in ? o.knock_in(call, K, H, rebate) : o.knock_out(call, K, H, rebate);
                            EXPECT_NEAR(v, ref, 1e-7) << "type=" << static_cast<int>(type) << " H=" << H
                                                      << " call=" << call << " K=" << K << " R=" << rebate;
                        }
        }
    }

    TEST(DiscreteBarrierEngines, QuadratureIsFastAndConvergedOnTheDefaultDates)
    {
        // One date is a closed form; it and the recursion meet at m = 2 the
        // oracle too. Knock-outs on m dates are worth more than on 2m dates
        // (a subset of them), and less than the vanilla.
        BarrierClosedFormTerms t = dao_call(95.0);
        const DiscreteBarrierOracle o{kS, kR, 0.0, kVol, kT, 1};
        EXPECT_NEAR(discrete_barrier_quadrature(t, 1, false).npv, o.knock_out(true, kK, 95.0), 1e-8);
        const DiscreteBarrierOracle o2{kS, kR, 0.0, kVol, kT, 2};
        EXPECT_NEAR(discrete_barrier_quadrature(t, 2, false).npv, o2.knock_out(true, kK, 95.0), 1e-8);
        double previous = o.vanilla(true, kK);
        for (int m : {1, 2, 4, 8, 16, 32, 64, 128, 256})
        {
            const double v = discrete_barrier_quadrature(t, m, false).npv;
            EXPECT_LT(v, previous) << "m=" << m;
            previous = v;
        }
        EXPECT_GT(previous, reiner_rubinstein_barrier(t));
    }

    TEST(DiscreteBarrierEngines, QuadratureGreeksMatchDifferences)
    {
        // Delta and gamma come from the derivatives of the first interval,
        // vega, rho and theta from central differences on fixed nodes;
        // the reference is Richardson-extrapolated central differences of
        // the price itself, good to about 1e-8. An up-and-in put with a
        // rebate and a dividend, and Fusai's down-and-out call near the
        // barrier, on 1 date (automatic differentiation) and on 12.
        BarrierClosedFormTerms a;
        a.type = BarrierType::UpAndIn;
        a.is_call = false;
        a.spot = 100.0;
        a.strike = 105.0;
        a.barrier = 115.0;
        a.rebate = 2.0;
        a.maturity = 0.75;
        a.rate = 0.05;
        a.dividend = 0.02;
        a.vol = 0.25;
        for (const auto &base : {a, dao_call(97.0)})
            for (int m : {1, 12})
            {
                const PricingResult g = discrete_barrier_quadrature(base, m, true);
                auto price = [&](auto bump)
                {
                    BarrierClosedFormTerms t = base;
                    bump(t);
                    return discrete_barrier_quadrature(t, m, false).npv;
                };
                // Richardson on h and h / 2 of central differences.
                auto first = [&](auto set, double h)
                {
                    auto d = [&](double e)
                    { return (price([&](auto &t)
                                    { set(t, e); }) -
                              price([&](auto &t)
                                    { set(t, -e); })) /
                             (2.0 * e); };
                    return (4.0 * d(h / 2) - d(h)) / 3.0;
                };
                const double v0 = g.npv;
                auto second_spot = [&](double h)
                {
                    auto d = [&](double e)
                    {
                        return (price([&](auto &t)
                                      { t.spot += e; }) -
                                2.0 * v0 + price([&](auto &t)
                                                 { t.spot -= e; })) /
                               (e * e);
                    };
                    return (4.0 * d(h / 2) - d(h)) / 3.0;
                };
                const std::string id = "type=" + std::to_string(static_cast<int>(base.type)) + " m=" + std::to_string(m);
                EXPECT_NEAR(*g.greeks.delta, first([](auto &t, double e)
                                                   { t.spot += e; }, 0.05),
                            1e-8)
                    << id;
                EXPECT_NEAR(*g.greeks.gamma, second_spot(0.1), 2e-7) << id;
                EXPECT_NEAR(*g.greeks.vega, first([](auto &t, double e)
                                                  { t.vol += e; }, 1e-3),
                            1e-7)
                    << id;
                EXPECT_NEAR(*g.greeks.rho, first([](auto &t, double e)
                                                 { t.rate += e; }, 1e-3),
                            1e-7)
                    << id;
                EXPECT_NEAR(*g.greeks.theta, -first([](auto &t, double e)
                                                    { t.maturity += e; }, 1e-3),
                            1e-7)
                    << id;
            }
    }

    TEST(DiscreteBarrierEngines, PdeDoubleKnockOutMatchesFusai)
    {
        // Fusai et al. Table III (Pade [40/60], agreeing with Fusai &
        // Recchioni 2007, Table 6, to their six digits): double knock-out
        // call, D = 90, U = 110, S0 = 100, K = 95, r = 0.05, T = 1, and
        // sigma = 0.2. Fusai et al.'s footnote says sigma = 0.1, an erratum:
        // their source, Fusai & Recchioni (kbase
        // `fusai-recchioni-2007-analysis-quadrature-methods-pricing`), states
        // 0.2 twice, and a Monte Carlo on the 50 dates (400,000 paths, numpy,
        // 2026-12-09) gives 0.1641 +- 0.0018 at 0.2 against 2.237 at 0.1.
        const std::vector<std::pair<int, double>> rows = {{50, 0.1639410637}, {100, 0.1189381452}, {150, 0.1016929046}};
        for (const auto &[m, exact] : rows)
        {
            PdeLocalVolInput in;
            in.spot = 100.0;
            in.rate = 0.05;
            in.dividend = 0.0;
            in.vol = 0.2;
            in.is_call = true;
            in.strike = 95.0;
            in.maturity = 1.0;
            in.lower_barrier = 90.0;
            in.upper_barrier = 110.0;
            // 32 steps per interval: the time error dominates below that
            // (m = 50: 1.8e-4 at 16 steps, 3.8e-5 at 32, 1.0e-5 at 64 with
            // 3200 cells, the space floor).
            in.space_steps = 1600;
            in.time_steps = 32 * m;
            in.compute_greeks = false;
            for (int i = 1; i <= m; ++i)
                in.monitoring_dates.push_back(static_cast<double>(i) / m);
            const double v = price_pde_local_vol(in).npv;
            record_margin("pde_fusai_double_m" + std::to_string(m), v, exact, 5e-5);
            EXPECT_NEAR(v, exact, 5e-5) << "m=" << m;
        }
    }
    // ── Lookbacks: the library's templates against the discrete oracle ──

    TEST(LookbackEngines, MonteCarloMatchesTheDiscreteOracle)
    {
        // The product library's lookback calls (WP 36 lot 6) on 51 weekly
        // dates and the maturity, 364 days from 2026-06-01: the oracle's 52
        // equal steps, S0 (fixed today) included. The puts have no template.
        const double T = 364.0 / 365.0;
        const LookbackOracle o{100.0, 0.05, 0.02, 0.25, T};
        const int m = 52;
        struct Case
        {
            const char *id;
            bool floating;
            double K, truth;
        };
        const std::vector<Case> cases = {
            {"floating_lookback_call_weekly", true, 100.0, o.floating_discrete(true, 100.0, m)},
            {"fixed_lookback_call_k95_weekly", false, 95.0, o.fixed_discrete(true, 95.0, 100.0, m)},
            {"fixed_lookback_call_k110_weekly", false, 110.0, o.fixed_discrete(true, 110.0, 100.0, m)},
        };
        for (const auto &c : cases)
        {
            const auto sheet = library_test::rendered(c.id);
            ASSERT_DOUBLE_EQ(library_test::maturity(sheet), T) << c.id;
            ASSERT_EQ(library_test::event_times(sheet.script, sheet.valuation).size(), std::size_t(m + 1)) << c.id;
            const auto r =
                library_test::price(sheet, library_test::black_scholes(100.0, 0.05, 0.02, 0.25),
                                    library_test::paths(200000, 3));
            const double v = library_test::npv(r), se = library_test::std_error(r);
            // se from 16 Sobol replicates: the t(15) threshold (#494)
            const double z = test_support::rqmc_z(3.5);
            record_margin(std::string("lookback_mc_") + c.id, v, c.truth, z * se, se);
            EXPECT_NEAR(v, c.truth, z * se) << c.id;
            // Discrete monitoring is worth less than continuous, by
            // O(sigma sqrt(dt)): the script must not be the continuous price.
            const double cont = c.floating ? o.floating_continuous(true, 100.0) : o.fixed_continuous(true, c.K, 100.0);
            EXPECT_GT(std::abs(v - cont), 10.0 * se) << c.id;
        }
    }

    // ── Digitals: Pooley, Vetzal & Forsyth (2003) ──────────────────────

    namespace
    {
        PricingResult registry_digital(bool asset, int cells, int steps, EngineKind e)
        {
            // PVF Table 1: an at-the-money digital call, S = K = 40,
            // sigma = 0.3, r = 0.05, T = 0.5 (their exact value 0.4922403
            // is the closed form at these inputs to all seven digits).
            DigitalBSInput in{40.0, 40.0, 0.5, 0.05, 0.0, 0.3, true};
            in.payoff_type = asset ? DigitalPayoffType::AssetOrNothing : DigitalPayoffType::CashOrNothing;
            in.cash_amount = 1.0;
            in.pde_space_steps = cells;
            in.pde_time_steps = steps;
            return default_registry().price(
                PricingRequest{InstrumentKind::EquityDigitalOption, ModelKind::BlackScholes, e, PricingInput{in}});
        }

        struct DigitalGreeks
        {
            double delta, gamma;
        };

        /// Closed-form delta and gamma of the PVF digital call, written on the
        /// test side (the Analytic engine's own came with #491).
        DigitalGreeks digital_greeks(bool asset)
        {
            const double S = 40.0, r = 0.05, v = 0.3, T = 0.5, sd = v * std::sqrt(T);
            const double d2 = (r - 0.5 * v * v) * T / sd, d1 = d2 + sd;
            const double phi1 = std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * M_PI);
            const double phi2 = std::exp(-0.5 * d2 * d2) / std::sqrt(2.0 * M_PI);
            if (asset)
                return {LookbackOracle::Phi(d1) + phi1 / sd, -phi1 * d2 / (S * sd * sd)};
            const double df = std::exp(-r * T);
            return {df * phi2 / (S * sd), -df * phi2 * d1 / (S * S * sd * sd)};
        }
    } // namespace

    TEST(DigitalPde, BeatsPooleyVetzalForsythAtSecondOrder)
    {
        // PVF reach 7.0e-6 at 641 nodes with Rannacher steps and a smoothed
        // payoff (their Table 4, averaging), quadratic convergence. Measured
        // here: 1.8e-6 at 400 cells and 200 steps, 4.5e-7 at 800.
        const double exact = 0.4922403;
        EXPECT_NEAR(registry_digital(false, 0, 0, EngineKind::Analytic).npv, exact, 5e-8);
        double previous = 0.0;
        for (int cells : {200, 400, 800})
        {
            const auto r = registry_digital(false, cells, cells / 2, EngineKind::PDEFiniteDifference);
            const double err = std::abs(r.npv - 0.49224034731308075);
            if (cells == 400)
            {
                record_margin("pvf_digital_pde400", r.npv, 0.49224034731308075, 5e-6);
                EXPECT_LT(err, 5e-6);
            }
            if (previous > 0.0)
            {
                EXPECT_GT(std::log2(previous / err), 1.7) << "cells=" << cells;
            }
            previous = err;
        }
    }

    TEST(DigitalPde, GreeksMatchTheClosedForms)
    {
        // PVF's point is that the smoothing and the Rannacher steps keep
        // delta and gamma free of oscillations (their Figure 2): at 400 cells
        // the cash digital's delta is right to 5e-7 and its gamma to 5e-8.
        for (bool asset : {false, true})
        {
            const auto r = registry_digital(asset, 400, 200, EngineKind::PDEFiniteDifference);
            const DigitalGreeks g = digital_greeks(asset);
            ASSERT_TRUE(r.greeks.delta && r.greeks.gamma);
            const double scale = asset ? 40.0 : 1.0; // the asset digital pays S, 40 times more
            record_margin(asset ? "pvf_asset_delta" : "pvf_cash_delta", *r.greeks.delta, g.delta, 2e-6 * scale);
            record_margin(asset ? "pvf_asset_gamma" : "pvf_cash_gamma", *r.greeks.gamma, g.gamma, 2e-7 * scale);
            EXPECT_NEAR(*r.greeks.delta, g.delta, 2e-6 * scale) << "asset " << asset;
            EXPECT_NEAR(*r.greeks.gamma, g.gamma, 2e-7 * scale) << "asset " << asset;
            EXPECT_NEAR(r.npv, registry_digital(asset, 0, 0, EngineKind::Analytic).npv, 5e-6 * scale);
        }
    }

    TEST(DigitalAnalytic, GreeksAreTheDerivativesOfItsPrice)
    {
        // Issue #491: the closed form's five greeks, cash- and asset-or-nothing,
        // calls and puts, against central differences of the engine's own
        // price (rho moves the drift and the discount, theta = -dV/dT), and
        // delta and gamma against the test-side closed forms on PVF's option.
        for (const bool asset : {false, true})
            for (const bool call : {true, false})
            {
                const auto V = [&](double S, double T, double r, double v)
                {
                    DigitalBSInput in{S, 40.0, T, r, 0.02, v, call};
                    in.payoff_type = asset ? DigitalPayoffType::AssetOrNothing : DigitalPayoffType::CashOrNothing;
                    in.cash_amount = 1.5;
                    return default_registry().price(PricingRequest{InstrumentKind::EquityDigitalOption,
                                                                   ModelKind::BlackScholes, EngineKind::Analytic,
                                                                   PricingInput{in}});
                };
                const double S = 42.0, T = 0.5, r = 0.05, v = 0.3, hS = 1e-2, hx = 1e-5;
                const auto g = V(S, T, r, v).greeks;
                const double fd[] = {
                    (V(S + hS, T, r, v).npv - V(S - hS, T, r, v).npv) / (2 * hS),
                    (V(S + hS, T, r, v).npv - 2 * V(S, T, r, v).npv + V(S - hS, T, r, v).npv) / (hS * hS),
                    (V(S, T, r, v + hx).npv - V(S, T, r, v - hx).npv) / (2 * hx),
                    (V(S, T, r + hx, v).npv - V(S, T, r - hx, v).npv) / (2 * hx),
                    -(V(S, T + hx, r, v).npv - V(S, T - hx, r, v).npv) / (2 * hx),
                };
                const std::optional<double> got[] = {g.delta, g.gamma, g.vega, g.rho, g.theta};
                const char *names[] = {"delta", "gamma", "vega", "rho", "theta"};
                for (int k = 0; k < 5; ++k)
                {
                    ASSERT_TRUE(got[k].has_value()) << names[k];
                    EXPECT_NEAR(*got[k], fd[k], 1e-6 * std::max(1.0, std::abs(fd[k])))
                        << (asset ? "asset " : "cash ") << (call ? "call " : "put ") << names[k];
                }
            }
        for (const bool asset : {false, true})
        {
            const auto r = registry_digital(asset, 0, 0, EngineKind::Analytic);
            const DigitalGreeks cf = digital_greeks(asset);
            EXPECT_NEAR(*r.greeks.delta, cf.delta, 1e-14);
            EXPECT_NEAR(*r.greeks.gamma, cf.gamma, 1e-15);
        }
    }

    TEST(DiscreteBarrierEngines, InPlusOutAtANegativeRateAndASmallDeviation)
    {
        // in + out = vanilla + rebate e^{-rT}, the vanilla written out here,
        // on the price and on the vega. Two corners that no other test
        // reaches (issue 1072): a discount factor above 1, and a deviation
        // vol sqrt(T) below 1 %, where the option at the money still has all
        // its time value and the zero-vol limit does not apply.
        struct Case
        {
            double barrier, rebate, r, vol, T;
            int dates;
        };
        const Case cases[] = {
            {90.0, 5.0, -0.02, 0.2, 2.0, 12},
            {90.0, 5.0, 0.0, 0.2, 2.0, 12},
            {90.0, 0.0, 0.03, 0.05, 0.01, 5},
            {99.9, 2.0, 0.03, 0.05, 0.01, 5},
            {99.9, 2.0, -0.02, 0.01, 0.04, 4},
        };
        const double S = 100.0, K = 100.0;
        const auto N = [](double x)
        { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
        for (const Case &c : cases)
            for (const bool is_call : {true, false})
            {
                BarrierClosedFormTerms t;
                t.type = BarrierType::DownAndIn;
                t.is_call = is_call;
                t.spot = S;
                t.strike = K;
                t.barrier = c.barrier;
                t.rebate = c.rebate;
                t.rate = c.r;
                t.vol = c.vol;
                t.maturity = c.T;
                const PricingResult in = discrete_barrier_quadrature(t, c.dates);
                t.type = BarrierType::DownAndOut;
                const PricingResult out = discrete_barrier_quadrature(t, c.dates);

                const double sd = c.vol * std::sqrt(c.T), df = std::exp(-c.r * c.T), w = is_call ? 1.0 : -1.0;
                const double d1 = (std::log(S / K) + c.r * c.T) / sd + 0.5 * sd;
                const double vanilla = w * (S * N(w * d1) - K * df * N(w * (d1 - sd)));
                const double vega = S * std::sqrt(c.T) * std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * std::acos(-1.0));
                const std::string tag = "H=" + std::to_string(c.barrier) + " r=" + std::to_string(c.r) +
                                        " vol=" + std::to_string(c.vol) + (is_call ? " call" : " put");
                EXPECT_NEAR(in.npv + out.npv, vanilla + c.rebate * df, 1e-10) << tag;
                EXPECT_NEAR(*in.greeks.vega + *out.greeks.vega, vega, 1e-10) << tag;
            }
    }
} // namespace quantModeling
