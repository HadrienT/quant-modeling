// WP 34 lot 9: multi-asset options and quantos against the literature.
//
// Published values, all European calls under correlated Black-Scholes:
// - Choi 2018 ("Sum of all Black-Scholes-Merton models", J. Futures Markets
//   38(6), kbase `choi-2018-sum-all-black-scholes`), converged prices to
//   seven decimals, read from the born-digital text layer (arXiv 1805.03172):
//   Table 4 (set S1: the Dempster-Hong spread), Table 5 (S2: a spread over
//   a correlation sweep), Tables 6-8 (B1: Krekel et al.'s four-asset basket
//   over strike, correlation and volatility sweeps), Table 9 (B2: the G-7
//   basket of Milevsky-Posner, parameters in its Table 3).
// - Li, Zhou and Deng 2010 ("Multi-asset spread option pricing and hedging",
//   Quant. Finance 10(3), `li-et-al-2010-multi-asset-spread-option`), Table
//   1: three-asset spreads by two-dimensional numerical integration, four
//   decimals, text layer.
// - Deelstra, Liinev and Vanmaele 2004 ("Pricing of arithmetic basket
//   options by conditioning", Insurance Math. Econom. 34(1),
//   `deelstra-et-al-2004-pricing-arithmetic-basket-options`), Table 2: the
//   conditional lower bound LBFA1 to four decimals, their LBopt and best
//   upper bound, and a two-decimal Monte Carlo column, text layer.
// - BENCHOP 2015 problem 6 (`von-sydow-et-al-2015-benchop-benchmarking-
//   project-option`): a K = 0 spread, Margrabe by its eq. (A14).
// Every value is recomputed by tests/support/multi_asset_oracle.hpp
// (checked: both).
//
// Identities: Stulz 1982 equals its integration over one asset; min + max =
// the two vanillas (Stulz, derived); max and min of the assets themselves
// are Margrabe exchanges; the spread oracle at K = 0 is Margrabe; conditional
// lower <= exact <= comonotonic upper, all equal at rho = 1; a basket on one
// asset is Black-Scholes; the quanto at rho = 0 is Black on the foreign
// forward, its calls minus puts a quanto forward, and it is the option on
// S X / X written on two domestic tradables (Reiner 1992's drift without
// the quanto formula).

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/multi_asset.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/multi_asset_bs_sim_model.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/library_product.hpp"
#include "support/multi_asset_oracle.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::Assets;
        using test_support::TwoAssets;

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error << " z=" << (observed - expected) / std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        Eigen::MatrixXd equicorrelation(int n, double rho)
        {
            Eigen::MatrixXd c = Eigen::MatrixXd::Constant(n, n, rho);
            c.diagonal().setOnes();
            return c;
        }

        // Choi 2018, Table 2: S1 (Dempster-Hong), S2, B1 (Krekel), B2 (G-7).
        Assets choi_s1()
        {
            return {{100.0, 96.0}, {0.05, 0.05}, {0.2, 0.1}, equicorrelation(2, 0.5), 0.1, 1.0};
        }
        Assets choi_s2(double rho)
        {
            return {{200.0, 100.0}, {0.0, 0.0}, {0.15, 0.3}, equicorrelation(2, rho), 0.0, 1.0};
        }
        Assets choi_b1(double rho, double sigma123 = 0.4, double sigma4 = 0.4)
        {
            return {{100.0, 100.0, 100.0, 100.0},
                    {0.0, 0.0, 0.0, 0.0},
                    {sigma123, sigma123, sigma123, sigma4},
                    equicorrelation(4, rho),
                    0.0,
                    5.0};
        }
        // Choi 2018, Table 3: weights, vols, upper-triangle correlations (%)
        // and dividend yields of the G-7 basket; r = 6.3 %, S = 100.
        const std::vector<double> kG7Weights{0.10, 0.15, 0.15, 0.05, 0.20, 0.10, 0.25};
        Assets choi_b2(double T)
        {
            const double upper[6][6] = {{35, 10, 27, 4, 17, 71}, {39, 27, 50, -8, 15}, {53, 70, -23, 9}, {46, -22, 32}, {-29, 13}, {-3}};
            Eigen::MatrixXd c = Eigen::MatrixXd::Identity(7, 7);
            for (int i = 0; i < 6; ++i)
                for (int k = 0; k < 6 - i; ++k)
                    c(i, i + 1 + k) = c(i + 1 + k, i) = upper[i][k] / 100.0;
            return {std::vector<double>(7, 100.0),
                    {0.0169, 0.0239, 0.0136, 0.0192, 0.0081, 0.0362, 0.0166},
                    {0.1155, 0.2068, 0.1453, 0.1799, 0.1559, 0.1462, 0.1568},
                    c,
                    0.063,
                    T};
        }
        // Li-Zhou-Deng 2010, section "Spread options on 3 assets".
        Assets li_three(double sigma)
        {
            Eigen::MatrixXd c(3, 3);
            c << 1.0, 0.2, 0.8, 0.2, 1.0, 0.4, 0.8, 0.4, 1.0;
            return {{150.0, 60.0, 50.0}, {0.0, 0.0, 0.0}, {sigma, sigma, sigma}, c, 0.05, 0.25};
        }

        // Published values.
        const double kS1Strikes[11] = {0.0, 0.4, 0.8, 1.2, 1.6, 2.0, 2.4, 2.8, 3.2, 3.6, 4.0};
        const double kS1[11] = {8.5132252, 8.3124607, 8.1149938, 7.9208198, 7.7299325, 7.5423239,
                                7.3579843, 7.1769024, 6.9990651, 6.8244581, 6.6530651};
        const double kS2Rho[10] = {0.9, 0.7, 0.5, 0.3, 0.1, -0.1, -0.3, -0.5, -0.7, -0.9};
        const double kS2[10] = {5.4792720, 9.3209439, 11.9804918, 14.1425869, 16.0102190,
                                17.6770249, 19.1954201, 20.5982705, 21.9077989, 23.1398674};
        const double kB1Strikes[11] = {50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150};
        const double kB1K[11] = {54.3101761, 47.4811265, 41.5225192, 36.3517843, 31.8768032, 28.0073695,
                                 24.6605295, 21.7625789, 19.2493294, 17.0655420, 15.1640103};
        const double kB1Rho[6] = {-0.1, 0.1, 0.3, 0.5, 0.8, 0.95};
        const double kB1R[6] = {17.7569163, 21.6920965, 25.0292992, 28.0073695, 32.0412265, 33.9186874};
        const double kB1Sigma[7] = {0.05, 0.1, 0.2, 0.4, 0.6, 0.8, 1.0};
        const double kB1S[7] = {19.4590950, 20.9682321, 25.3794239, 36.0485407, 46.8189186, 56.7772198, 65.4256003};
        const double kB2T[4] = {0.5, 1.0, 2.0, 3.0};
        const double kB2Strikes[3] = {80, 100, 120};
        const double kB2[3][4] = {{21.6022546, 23.1411627, 26.0424328, 28.6992602},
                                  {3.8828353, 6.2216810, 10.2156012, 13.7425580},
                                  {0.0235189, 0.3535584, 2.0570044, 4.4578389}};
        const double kLiStrikes[5] = {30, 35, 40, 45, 50};
        const double kLi03[5] = {13.5762, 10.3573, 7.6610, 5.4914, 3.8150};
        const double kLi06[5] = {20.2066, 17.4770, 15.0280, 12.8516, 10.9347};

        // Deelstra-Liinev-Vanmaele 2004, Table 2: two assets, S = (130, 70),
        // weights (0.3, 0.7), equal vols, r = 5 %, no dividends; K is 1.1,
        // 1 and 0.9 times the forward basket, printed to the cent (the
        // printed K reproduces LBFA1, the unrounded one misses by 1e-3).
        // Columns: MC (two decimals), LBFA1 (our lower bound), LBopt, UB
        // (their best upper bound, sharper than the comonotonic one).
        struct DlvRow
        {
            double T, K, rho, vol, mc, lb_fa1, lb_opt, ub;
        };
        const DlvRow kDlv[24] = {
            {1, 101.76, 0.3, 0.2, 2.57, 2.5611, 2.5611, 2.8737}, {1, 101.76, 0.3, 0.4, 8.07, 7.9855, 7.9855, 9.0400}, {1, 101.76, 0.7, 0.2, 3.28, 3.2788, 3.2788, 3.4057}, {1, 101.76, 0.7, 0.4, 9.61, 9.5767, 9.5767, 9.9963}, {3, 112.47, 0.3, 0.2, 6.53, 6.4823, 6.4823, 7.3026}, {3, 112.47, 0.3, 0.4, 16.65, 16.2771, 16.2772, 18.9776}, {3, 112.47, 0.7, 0.2, 7.84, 7.8478, 7.8478, 8.1762}, {3, 112.47, 0.7, 0.4, 19.07, 19.0234, 19.0234, 20.0905}, {1, 92.51, 0.3, 0.2, 5.69, 5.6750, 5.6750, 5.8848}, {1, 92.51, 0.3, 0.4, 11.39, 11.3112, 11.3113, 12.1387}, {1, 92.51, 0.7, 0.2, 6.47, 6.4724, 6.4724, 6.5595}, {1, 92.51, 0.7, 0.4, 12.90, 12.8889, 12.8889, 13.2216}, {3, 102.24, 0.3, 0.2, 9.89, 9.8066, 9.8066, 10.4308}, {3, 102.24, 0.3, 0.4, 19.76, 19.4182, 19.4186, 21.9157}, {3, 102.24, 0.7, 0.2, 11.18, 11.1778, 11.1778, 11.4310}, {3, 102.24, 0.7, 0.4, 22.12, 22.0729, 22.0729, 23.0263}, {1, 83.26, 0.3, 0.2, 10.90, 10.8905, 10.8906, 10.9984}, {1, 83.26, 0.3, 0.4, 15.78, 15.7025, 15.7027, 16.3073}, {1, 83.26, 0.7, 0.2, 11.52, 11.5195, 11.5195, 11.5680}, {1, 83.26, 0.7, 0.4, 17.13, 17.1329, 17.1329, 17.3822}, {3, 92.02, 0.3, 0.2, 14.41, 14.3585, 14.3586, 14.7923}, {3, 92.02, 0.3, 0.4, 23.46, 23.1587, 23.1598, 25.2074}, {3, 92.02, 0.7, 0.2, 15.58, 15.5827, 15.5827, 15.7644}, {3, 92.02, 0.7, 0.4, 25.69, 25.6415, 25.6416, 26.4286}};
        Assets dlv_assets(const DlvRow &row)
        {
            return {{130.0, 70.0}, {0.0, 0.0}, {row.vol, row.vol}, equicorrelation(2, row.rho), 0.05, row.T};
        }
        const std::vector<double> kDlvWeights{0.3, 0.7};

        /// Half a unit in the last published decimal, and the oracle's own
        /// quadrature error well inside it.
        constexpr double kSevenDecimals = 6e-8;
        constexpr double kFourDecimals = 5.1e-5;
    } // namespace

    // ── the oracles against the published values ───────────────────────────

    TEST(MultiAssetOracle, ReproducesChoiSpreads)
    {
        for (int i = 0; i < 11; ++i)
        {
            const double v = test_support::linear_call(choi_s1(), {1.0, -1.0}, kS1Strikes[i]);
            record_margin("oracle_choi_S1_K" + std::to_string(kS1Strikes[i]), v, kS1[i], kSevenDecimals);
            EXPECT_NEAR(v, kS1[i], kSevenDecimals);
        }
        for (int i = 0; i < 10; ++i)
        {
            const double v = test_support::linear_call(choi_s2(kS2Rho[i]), {1.0, -1.0}, 100.0);
            record_margin("oracle_choi_S2_rho" + std::to_string(kS2Rho[i]), v, kS2[i], kSevenDecimals);
            EXPECT_NEAR(v, kS2[i], kSevenDecimals);
        }
    }

    TEST(MultiAssetOracle, ReproducesChoiKrekelBaskets)
    {
        const std::vector<double> w(4, 0.25);
        // 35 nodes a dimension: the rho and sigma sweeps stop moving at 1e-9 from 35 to 50 nodes,
        // where 17 nodes still miss by 2e-5 at rho = -0.1 and 3e-6 at sigma4 = 1.
        const std::vector<int> nodes{35, 35, 35};
        for (int i = 0; i < 11; ++i)
        {
            const double v = test_support::basket_call(choi_b1(0.5), w, kB1Strikes[i], nodes);
            record_margin("oracle_choi_B1_K" + std::to_string(kB1Strikes[i]), v, kB1K[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1K[i], kSevenDecimals);
        }
        for (int i = 0; i < 6; ++i)
        {
            const double v = test_support::basket_call(choi_b1(kB1Rho[i]), w, 100.0, nodes);
            record_margin("oracle_choi_B1_rho" + std::to_string(kB1Rho[i]), v, kB1R[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1R[i], kSevenDecimals);
        }
        for (int i = 0; i < 7; ++i)
        {
            const double v = test_support::basket_call(choi_b1(0.5, kB1Sigma[i], 1.0), w, 100.0, nodes);
            record_margin("oracle_choi_B1_sigma" + std::to_string(kB1Sigma[i]), v, kB1S[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1S[i], kSevenDecimals);
        }
    }

    TEST(MultiAssetOracle, ReproducesChoiG7Basket)
    {
        for (int t = 0; t < 4; ++t)
            for (int k = 0; k < 3; ++k)
            {
                const double v =
                    test_support::basket_call(choi_b2(kB2T[t]), kG7Weights, kB2Strikes[k], {9, 8, 6, 5, 4, 3});
                const std::string id = "oracle_choi_B2_T" + std::to_string(kB2T[t]) + "_K" + std::to_string(kB2Strikes[k]);
                record_margin(id, v, kB2[k][t], 2.5e-7);
                // Choi's seven decimals, and 2e-7 of our quadrature at T = 3.
                EXPECT_NEAR(v, kB2[k][t], 2.5e-7);
            }
    }

    TEST(MultiAssetOracle, ReproducesLiZhouDengThreeAssetSpreads)
    {
        // The text gives sigma = 0.3 and 0.5, the table's header 0.3 and 0.6:
        // the table is right (sigma = 0.5 gives 17.9316 at K = 30, not 20.2066).
        for (int i = 0; i < 5; ++i)
        {
            const double v03 = test_support::linear_call(li_three(0.3), {1.0, -1.0, -1.0}, kLiStrikes[i]);
            const double v06 = test_support::linear_call(li_three(0.6), {1.0, -1.0, -1.0}, kLiStrikes[i]);
            record_margin("oracle_li_s03_K" + std::to_string(kLiStrikes[i]), v03, kLi03[i], kFourDecimals);
            record_margin("oracle_li_s06_K" + std::to_string(kLiStrikes[i]), v06, kLi06[i], kFourDecimals);
            EXPECT_NEAR(v03, kLi03[i], kFourDecimals);
            EXPECT_NEAR(v06, kLi06[i], kFourDecimals);
        }
        EXPECT_NEAR(test_support::linear_call(li_three(0.5), {1.0, -1.0, -1.0}, 30.0), 17.9316, 1e-3);
    }

    TEST(MultiAssetOracle, ReproducesDeelstraLiinevVanmaeleBounds)
    {
        // Our conditional lower bound is their LBFA1 (Lambda = sum_i w_i
        // S_i(0) sigma_i W_i(T), the same variable up to a constant): all 24
        // values to their four decimals. Then the exact price (Choi's
        // rotation) sits between their LBopt and their best upper bound, and
        // below the comonotonic one.
        double worst_mc = 0.0;
        for (const DlvRow &row : kDlv)
        {
            const Assets a = dlv_assets(row);
            const std::string id = "oracle_dlv_T" + std::to_string(row.T) + "_K" + std::to_string(row.K) + "_rho" +
                                   std::to_string(row.rho) + "_vol" + std::to_string(row.vol);
            const double lb = test_support::basket_conditional_lower(a, kDlvWeights, row.K);
            // One misprint: T = 1, ATM, rho = 0.3, vol = 0.4 prints 11.3112
            // where the bound is 11.3112664 (their LBopt, which can only be
            // higher, prints 11.3113): one unit low in the last decimal.
            const bool misprint = &row == &kDlv[9];
            const double published = misprint ? 11.3113 : row.lb_fa1;
            record_margin(id, lb, published, kFourDecimals);
            EXPECT_NEAR(lb, published, kFourDecimals) << id;
            if (misprint)
            {
                EXPECT_NEAR(lb - row.lb_fa1, 6.6e-5, 1e-6) << id;
            }
            const double exact = test_support::basket_call(a, kDlvWeights, row.K, {40});
            EXPECT_LE(row.lb_opt, exact + kFourDecimals) << id;
            EXPECT_LE(exact, row.ub + kFourDecimals) << id;
            EXPECT_LE(row.ub, test_support::basket_comonotonic_upper(a, kDlvWeights, row.K) + kFourDecimals) << id;
            worst_mc = std::max(worst_mc, std::abs(row.mc - exact));
        }
        // Their Monte Carlo column is printed to two decimals but misses the
        // exact price by up to 0.033 (T = 3, ATM, rho = 0.3, vol = 0.2: 9.89
        // for 9.8568), and four of its values sit below their own lower
        // bound (T = 3, 10 % OTM, rho = 0.7, vol = 0.2: 7.84 under LBFA1
        // 7.8478): a soft reference only.
        std::cout << "[dlv] worst MC column error " << worst_mc << "\n";
        EXPECT_LT(worst_mc, 0.034);
    }

    // ── identities ─────────────────────────────────────────────────────────

    TEST(MultiAssetIdentities, SpreadAtZeroStrikeIsMargrabe)
    {
        for (const double rho : {-0.5, 0.0, 0.7})
        {
            const TwoAssets two{22.0, 20.0, 0.06, 0.04, 0.2, 0.15, rho, 0.1, 0.1};
            Assets a{{22.0, 20.0}, {0.06, 0.04}, {0.2, 0.15}, equicorrelation(2, rho), 0.1, 0.1};
            EXPECT_NEAR(test_support::linear_call(a, {1.0, -1.0}, 0.0), test_support::margrabe_exchange(two), 1e-12)
                << "rho=" << rho;
        }
    }

    TEST(MultiAssetIdentities, StulzEqualsItsIntegrationAndItsParities)
    {
        // Stulz's bivariate-normal formula against the integration of one
        // asset out; then C_min + C_max = C_1 + C_2, and the puts by parity.
        const TwoAssets cases[] = {{100.0, 100.0, 0.0, 0.0, 0.3, 0.3, 0.5, 0.05, 1.0},
                                   {100.0, 105.0, 0.06, 0.09, 0.11, 0.16, 0.63, 0.05, 0.5},
                                   {1.0, 1.0, 0.02, 0.0, 0.2, 0.4, -0.3, 0.03, 2.0}};
        for (const TwoAssets &a : cases)
            for (const double K : {0.9 * a.S1, a.S1, 1.2 * a.S1})
            {
                const double cmin = test_support::stulz_call(a, K, false);
                const double cmax = test_support::stulz_call(a, K, true);
                EXPECT_NEAR(cmin, test_support::stulz_by_integration(a, K, false), 1e-11 * a.S1);
                EXPECT_NEAR(cmax, test_support::stulz_by_integration(a, K, true), 1e-11 * a.S1);
                Assets one{{a.S1, a.S2}, {a.q1, a.q2}, {a.sigma1, a.sigma2}, equicorrelation(2, a.rho), a.r, a.T};
                const double c1 = test_support::black_forward_call(a.S1 * std::exp((a.r - a.q1) * a.T), K,
                                                                   a.sigma1 * std::sqrt(a.T)) *
                                  std::exp(-a.r * a.T);
                const double c2 = test_support::black_forward_call(a.S2 * std::exp((a.r - a.q2) * a.T), K,
                                                                   a.sigma2 * std::sqrt(a.T)) *
                                  std::exp(-a.r * a.T);
                EXPECT_NEAR(cmin + cmax, c1 + c2, 1e-11 * a.S1);
                // The puts: P_min - C_min = K e^{-rT} - value of the min.
                const double pmin = test_support::stulz_put(a, K, false);
                const double pmax = test_support::stulz_put(a, K, true);
                const double p1 = c1 - a.S1 * std::exp(-a.q1 * a.T) + K * std::exp(-a.r * a.T);
                const double p2 = c2 - a.S2 * std::exp(-a.q2 * a.T) + K * std::exp(-a.r * a.T);
                EXPECT_NEAR(pmin + pmax, p1 + p2, 1e-11 * a.S1);
                EXPECT_GE(pmin, std::max(p1, p2) - 1e-12);
            }
    }

    TEST(MultiAssetIdentities, BasketBoundsAndPerfectCorrelation)
    {
        // Conditional lower <= exact <= comonotonic upper on Krekel's basket
        // across correlations, and at rho = 1 all three coincide whatever the
        // vols: the basket is then a monotone function of one normal.
        const std::vector<double> w(4, 0.25);
        const std::vector<int> nodes{35, 35, 35};
        for (const double rho : {-0.1, 0.3, 0.8})
        {
            const Assets a = choi_b1(rho, 0.2, 0.6);
            const double exact = test_support::basket_call(a, w, 100.0, nodes);
            EXPECT_LE(test_support::basket_conditional_lower(a, w, 100.0), exact + 1e-9) << "rho=" << rho;
            EXPECT_LE(exact, test_support::basket_comonotonic_upper(a, w, 100.0) + 1e-9) << "rho=" << rho;
        }
        Assets one = choi_b1(1.0);
        one.sigma = {0.1, 0.2, 0.4, 0.8};
        for (const double K : {60.0, 100.0, 160.0})
        {
            const double upper = test_support::basket_comonotonic_upper(one, w, K);
            EXPECT_NEAR(test_support::basket_conditional_lower(one, w, K), upper, 1e-11 * K) << "K=" << K;
            EXPECT_NEAR(test_support::basket_call(one, w, K, {9, 9, 9}), upper, 1e-9 * K) << "K=" << K;
        }
    }

    TEST(MultiAssetIdentities, QuantoLimits)
    {
        // Reiner 1992: under the domestic measure the foreign asset drifts at
        // r_f - q - rho sigma_S sigma_X, so the quanto is X̄ times Black on the
        // forward S e^{(r_f - q - rho sigma_S sigma_X) T}, discounted at r_d.
        // At rho = 0 the FX vol drops out, at sigma_X = 0 the correlation does
        // (a deterministic conversion), at sigma_S = 0 the payoff is the
        // discounted intrinsic value on the quanto forward (#501: both were
        // rejected), and calls minus puts are a quanto forward.
        QuantoBSInput in{};
        in.spot = 100.0;
        in.strike = 105.0;
        in.maturity = 0.5;
        in.rate_domestic = 0.08;
        in.rate_foreign = 0.05;
        in.dividend = 0.04;
        in.vol = 0.2;
        in.fx_rate = 1.5;
        const auto price = [&](const QuantoBSInput &q)
        {
            return default_registry()
                .price({InstrumentKind::EquityVanillaOption, ModelKind::QuantoBlackScholes, EngineKind::Analytic,
                        PricingInput{q}})
                .npv;
        };
        const double df = std::exp(-in.rate_domestic * in.maturity);
        const double plain_forward = in.spot * std::exp((in.rate_foreign - in.dividend) * in.maturity);
        const double plain =
            in.fx_rate * df * test_support::black_forward_call(plain_forward, in.strike, in.vol * std::sqrt(in.maturity));
        for (const double fx_vol : {0.01, 0.1, 0.3})
        {
            in.fx_vol = fx_vol;
            in.correlation = 0.0;
            EXPECT_NEAR(price(in), plain, 1e-12 * plain) << "fx_vol=" << fx_vol;
        }
        in.fx_vol = 0.1;
        for (const double rho : {-0.6, 0.5})
        {
            in.correlation = rho;
            in.is_call = true;
            const double call = price(in);
            in.is_call = false;
            const double put = price(in);
            const double quanto_forward =
                plain_forward * std::exp(-rho * in.vol * in.fx_vol * in.maturity);
            EXPECT_NEAR(call - put, in.fx_rate * df * (quanto_forward - in.strike), 1e-12 * plain) << "rho=" << rho;
            in.is_call = true;
        }
        in.fx_vol = 0.0;
        for (const double rho : {-1.0, 0.0, 0.7})
        {
            in.correlation = rho;
            EXPECT_NEAR(price(in), plain, 1e-12 * plain) << "fx_vol = 0, rho=" << rho;
        }
        in.fx_vol = 0.1;
        in.correlation = 0.5;
        in.vol = 0.0; // no quanto drift either: rho sigma_S sigma_X = 0
        for (const double K : {90.0, 105.0, plain_forward})
            for (const bool call : {true, false})
            {
                in.strike = K;
                in.is_call = call;
                const double intrinsic = std::max(call ? plain_forward - K : K - plain_forward, 0.0);
                const auto r = default_registry().price({InstrumentKind::EquityVanillaOption, ModelKind::QuantoBlackScholes,
                                                         EngineKind::Analytic, PricingInput{in}});
                EXPECT_NEAR(r.npv, in.fx_rate * df * intrinsic, 1e-12 * plain) << "vol = 0, K=" << K << " call=" << call;
                ASSERT_TRUE(r.greeks.delta.has_value());
                EXPECT_TRUE(std::isfinite(*r.greeks.delta));
            }
        in.vol = -0.1;
        EXPECT_THROW(price(in), InvalidInput);
    }

    // ── the engines ────────────────────────────────────────────────────────

    TEST(MultiAssetEngines, WorstAndBestOfMonteCarloAgainstStulz)
    {
        // The library's worst-of and best-of calls (WP 36 lot 6), two assets
        // in performance terms, against Stulz's prices generated by the
        // oracle (D4: no published table in the kbase gives them). The
        // templates read three underlyings: the third is made inert, nearly
        // deterministic (vol 1e-8) and far above the others for the worst-of
        // (dividend -3, a drift of +3 a year) or far below for the best-of
        // (dividend +3), so the two-asset payoff is priced exactly.
        struct Case
        {
            TwoAssets a;
            double K;
            const char *worst_id, *best_id;
        };
        const Case cases[] = {{{1.0, 1.0, 0.0, 0.0, 0.3, 0.3, 0.5, 0.05, 1.0}, 1.0, "worst_of_call_k100_t1", "best_of_call_k100_t1"},
                              {{1.0, 1.0, 0.02, 0.0, 0.2, 0.4, -0.3, 0.03, 2.0}, 0.9, "worst_of_call_k90_t2", "best_of_call_k90_t2"}};
        std::uint64_t seed = 121;
        for (const Case &c : cases)
            for (const bool worst : {true, false})
            {
                const auto &sheet = library_test::rendered(worst ? c.worst_id : c.best_id);
                TwoAssets a = c.a;
                a.T = library_test::event_times(sheet.script, sheet.valuation).back(); // the rendered dates
                scripting::ScriptModelSpec spec;
                spec.model = "black_scholes";
                spec.rate = a.r;
                spec.spots = {100.0, 50.0, 70.0}; // performance: the levels do not matter
                spec.vols = {a.sigma1, a.sigma2, 1e-8};
                spec.dividends = {a.q1, a.q2, worst ? -3.0 : 3.0};
                spec.correlation = {1.0, a.rho, 0.0, a.rho, 1.0, 0.0, 0.0, 0.0, 1.0};
                const auto mc = library_test::price(sheet, spec, library_test::paths(200000, static_cast<int>(seed++)));
                const double exact = 100.0 * test_support::stulz_call(a, c.K, !worst);
                const std::string id = std::string(worst ? "worst" : "best") + "_call_K" + std::to_string(c.K);
                record_margin(id, library_test::npv(mc), exact, 3.0 * library_test::std_error(mc),
                              library_test::std_error(mc));
                EXPECT_NEAR(library_test::npv(mc), exact, 3.0 * library_test::std_error(mc)) << id;
            }
    }

    namespace
    {
        /// X̄ (S X / X - K)^+ on the domestic tradables X (the FX rate) and S X
        /// (the foreign asset in domestic currency).
        template <class T>
        struct QuantoOnTradablesT final : ISimulatableProduct<T>
        {
            Real K, fixed_rate;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};
            QuantoOnTradablesT(Real k, Real xbar, Real maturity)
                : K(k), fixed_rate(xbar), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 2; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::max;
                out.assign(1, fixed_rate * max(p[0].spots[1] / p[0].spots[0] - K, 0.0) / p[0].numeraire);
            }
        };
    } // namespace

    TEST(MultiAssetEngines, QuantoIsTheOptionOnTwoDomesticTradables)
    {
        // Under the domestic measure X drifts at r_d - r_f and S X at r_d - q,
        // with vol sqrt(sigma_S^2 + sigma_X^2 + 2 rho sigma_S sigma_X) and
        // corr(X, S X) = (sigma_X + rho sigma_S) / vol(S X). S = S X / X then
        // drifts at r_f - q - rho sigma_S sigma_X: Reiner's quanto drift,
        // reached here without it.
        QuantoBSInput in{};
        in.spot = 100.0;
        in.strike = 105.0;
        in.maturity = 0.5;
        in.rate_domestic = 0.08;
        in.rate_foreign = 0.05;
        in.dividend = 0.04;
        in.vol = 0.2;
        in.fx_vol = 0.1;
        in.fx_rate = 1.5;
        for (const double rho : {-0.6, 0.3})
        {
            in.correlation = rho;
            const double analytic = default_registry()
                                        .price({InstrumentKind::EquityVanillaOption, ModelKind::QuantoBlackScholes,
                                                EngineKind::Analytic, PricingInput{in}})
                                        .npv;
            const double vol_sx = std::sqrt(in.vol * in.vol + in.fx_vol * in.fx_vol + 2.0 * rho * in.vol * in.fx_vol);
            Eigen::MatrixXd corr(2, 2);
            const double c = (in.fx_vol + rho * in.vol) / vol_sx;
            corr << 1.0, c, c, 1.0;
            const double x0 = 1.3; // today's FX rate: the price does not depend on it
            MultiAssetBSSimModel<Real> model({x0, in.spot * x0}, in.rate_domestic, {in.rate_foreign, in.dividend},
                                             {in.fx_vol, vol_sx}, corr);
            QuantoOnTradablesT<Real> product(in.strike, in.fx_rate, in.maturity);
            PricingSettings settings;
            settings.mc_paths = 400000;
            settings.mc_seed = 13;
            settings.mc_antithetic = true;
            const auto mc = simulate<Real>(product, model, settings);
            record_margin("quanto_tradables_rho" + std::to_string(rho), mc.npv(), analytic, 3.0 * mc.std_error(),
                          mc.std_error());
            EXPECT_NEAR(mc.npv(), analytic, 3.0 * mc.std_error());
        }
    }

    TEST(MultiAssetEngines, QuantoMonteCarloEngineAgainstAnalytic)
    {
        // The library's quanto call (WP 36 lot 6) simulated as the site does:
        // Black-Scholes at the domestic rate, its dividend raised to the
        // quanto's effective yield q_eff = r_d - r_f + q + rho sigma_S sigma_X,
        // against Reiner's closed form (the registry's analytic route).
        QuantoBSInput in{};
        in.spot = 100.0;
        in.strike = 105.0;
        in.rate_domestic = 0.08;
        in.rate_foreign = 0.05;
        in.dividend = 0.04;
        in.vol = 0.2;
        in.fx_vol = 0.1;
        in.fx_rate = 1.5;
        in.is_call = true;
        const auto &sheet = library_test::rendered("quanto_call_k105_t05");
        in.maturity = library_test::event_times(sheet.script, sheet.valuation).back();
        int seed = 191;
        for (const double rho : {-0.6, 0.3})
        {
            in.correlation = rho;
            const auto analytic = default_registry().price(
                {InstrumentKind::EquityVanillaOption, ModelKind::QuantoBlackScholes, EngineKind::Analytic,
                 PricingInput{in}});
            const double q_eff = in.rate_domestic - in.rate_foreign + in.dividend + rho * in.vol * in.fx_vol;
            const auto mc = library_test::price(
                sheet, library_test::black_scholes(in.spot, in.rate_domestic, q_eff, in.vol),
                library_test::paths(400000, seed++));
            record_margin(std::string("quanto_mc_call_rho") + std::to_string(rho), library_test::npv(mc),
                          analytic.npv, 3.0 * library_test::std_error(mc), library_test::std_error(mc));
            EXPECT_NEAR(library_test::npv(mc), analytic.npv, 3.0 * library_test::std_error(mc)) << rho;
        }
    }
    // ── the analytic engine (#502) against the published values and the oracles ──

    namespace
    {
        analytic::LognormalAssets lognormal(const Assets &a)
        {
            analytic::LognormalAssets out;
            out.forwards = a.forwards();
            out.vols = a.sigma;
            const int n = static_cast<int>(a.S.size());
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j)
                    out.correlation.push_back(a.corr(i, j));
            out.maturity = a.T;
            out.discount = std::exp(-a.r * a.T);
            return out;
        }

        double engine_call(const Assets &a, const std::vector<double> &w, double K)
        {
            return analytic::linear_option(lognormal(a), w, K, true).value;
        }
    } // namespace

    TEST(MultiAssetAnalytic, BivariateNormalIsTheOraclesIntegral)
    {
        // Genz 2004 against adaptive Gauss-Kronrod, every branch of Genz
        // (|rho| < 0.3, < 0.75, < 0.925, beyond, and both signs).
        double worst = 0.0;
        for (const double rho : {-0.999, -0.95, -0.9, -0.6, -0.2, 0.0, 0.25, 0.5, 0.8, 0.93, 0.99, 0.9999})
            for (const double a : {-4.0, -1.5, -0.3, 0.0, 0.7, 2.0, 5.0})
                for (const double b : {-3.0, -0.8, 0.0, 0.4, 1.9})
                {
                    const double e = analytic::bivariate_normal_cdf(a, b, rho);
                    const double o = test_support::bivariate_normal_cdf(a, b, rho);
                    worst = std::max(worst, std::abs(e - o));
                    EXPECT_NEAR(e, o, 1e-14) << a << " " << b << " " << rho;
                }
        record_margin("analytic_bivariate_normal_worst", worst, 0.0, 1e-14);
        // rho = +-1: the min of the two marginals, or their overlap.
        EXPECT_NEAR(analytic::bivariate_normal_cdf(0.3, -0.2, 1.0), test_support::norm_cdf(-0.2), 1e-15);
        EXPECT_NEAR(analytic::bivariate_normal_cdf(0.3, 0.2, -1.0),
                    test_support::norm_cdf(0.3) + test_support::norm_cdf(0.2) - 1.0, 1e-15);
    }

    TEST(MultiAssetAnalytic, ReproducesChoiAndLiZhouDengSpreads)
    {
        for (int i = 0; i < 11; ++i)
        {
            const double v = engine_call(choi_s1(), {1.0, -1.0}, kS1Strikes[i]);
            record_margin("analytic_choi_S1_K" + std::to_string(kS1Strikes[i]), v, kS1[i], kSevenDecimals);
            EXPECT_NEAR(v, kS1[i], kSevenDecimals);
            EXPECT_NEAR(v, test_support::linear_call(choi_s1(), {1.0, -1.0}, kS1Strikes[i]), 1e-9);
        }
        for (int i = 0; i < 10; ++i)
        {
            const double v = engine_call(choi_s2(kS2Rho[i]), {1.0, -1.0}, 100.0);
            record_margin("analytic_choi_S2_rho" + std::to_string(kS2Rho[i]), v, kS2[i], kSevenDecimals);
            EXPECT_NEAR(v, kS2[i], kSevenDecimals);
        }
        for (int i = 0; i < 5; ++i)
            for (const double sigma : {0.3, 0.6})
            {
                const double v = engine_call(li_three(sigma), {1.0, -1.0, -1.0}, kLiStrikes[i]);
                const double published = sigma == 0.3 ? kLi03[i] : kLi06[i];
                record_margin("analytic_li_s" + std::to_string(sigma) + "_K" + std::to_string(kLiStrikes[i]), v,
                              published, kFourDecimals);
                EXPECT_NEAR(v, published, kFourDecimals);
                // the oracle's adaptive Gauss-Kronrod is good to a few 1e-9 here
                EXPECT_NEAR(v, test_support::linear_call(li_three(sigma), {1.0, -1.0, -1.0}, kLiStrikes[i]), 1e-8);
            }
    }

    TEST(MultiAssetAnalytic, ReproducesChoiBaskets)
    {
        const std::vector<double> w(4, 0.25);
        for (int i = 0; i < 11; ++i)
        {
            const double v = engine_call(choi_b1(0.5), w, kB1Strikes[i]);
            record_margin("analytic_choi_B1_K" + std::to_string(kB1Strikes[i]), v, kB1K[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1K[i], kSevenDecimals);
        }
        for (int i = 0; i < 6; ++i)
        {
            const double v = engine_call(choi_b1(kB1Rho[i]), w, 100.0);
            record_margin("analytic_choi_B1_rho" + std::to_string(kB1Rho[i]), v, kB1R[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1R[i], kSevenDecimals);
        }
        for (int i = 0; i < 7; ++i)
        {
            const double v = engine_call(choi_b1(0.5, kB1Sigma[i], 1.0), w, 100.0);
            record_margin("analytic_choi_B1_sigma" + std::to_string(kB1Sigma[i]), v, kB1S[i], kSevenDecimals);
            EXPECT_NEAR(v, kB1S[i], kSevenDecimals);
        }
        for (int t = 0; t < 4; ++t)
            for (int k = 0; k < 3; ++k)
            {
                const analytic::QuadraturePrice p =
                    analytic::linear_option(lognormal(choi_b2(kB2T[t])), kG7Weights, kB2Strikes[k], true);
                const std::string id =
                    "analytic_choi_B2_T" + std::to_string(kB2T[t]) + "_K" + std::to_string(kB2Strikes[k]);
                record_margin(id, p.value, kB2[k][t], kSevenDecimals);
                EXPECT_NEAR(p.value, kB2[k][t], kSevenDecimals) << p.evaluations << " evaluations";
            }
    }

    TEST(MultiAssetAnalytic, MargrabeStulzAndParities)
    {
        const TwoAssets cases[] = {{100.0, 100.0, 0.0, 0.0, 0.3, 0.3, 0.5, 0.05, 1.0},
                                   {100.0, 105.0, 0.06, 0.09, 0.11, 0.16, 0.63, 0.05, 0.5},
                                   {1.0, 1.0, 0.02, 0.0, 0.2, 0.4, -0.3, 0.03, 2.0}};
        for (const TwoAssets &a : cases)
        {
            const double F1 = a.S1 * std::exp((a.r - a.q1) * a.T), F2 = a.S2 * std::exp((a.r - a.q2) * a.T);
            const double df = std::exp(-a.r * a.T);
            const double margrabe = analytic::exchange_option(F1, F2, a.sigma1, a.sigma2, a.rho, a.T, df);
            EXPECT_NEAR(margrabe, test_support::margrabe_exchange(a), 1e-13 * a.S1);
            const Assets two{{a.S1, a.S2}, {a.q1, a.q2}, {a.sigma1, a.sigma2}, equicorrelation(2, a.rho), a.r, a.T};
            EXPECT_NEAR(engine_call(two, {1.0, -1.0}, 0.0), margrabe, 1e-10 * a.S1);
            for (const double K : {0.9 * a.S1, a.S1, 1.2 * a.S1})
                for (const bool on_max : {false, true})
                {
                    const double c = analytic::min_max_option(F1, F2, a.sigma1, a.sigma2, a.rho, K, a.T, df, true, on_max);
                    const double p = analytic::min_max_option(F1, F2, a.sigma1, a.sigma2, a.rho, K, a.T, df, false, on_max);
                    EXPECT_NEAR(c, test_support::stulz_call(a, K, on_max), 1e-12 * a.S1);
                    EXPECT_NEAR(p, test_support::stulz_put(a, K, on_max), 1e-12 * a.S1);
                }
            // Baskets: a put by parity, and the one-asset basket is Black.
            const analytic::LognormalAssets l = lognormal(two);
            const double call = analytic::linear_option(l, {0.4, 0.6}, a.S1, true).value;
            const double put = analytic::linear_option(l, {0.4, 0.6}, a.S1, false).value;
            EXPECT_NEAR(call - put, df * (0.4 * F1 + 0.6 * F2 - a.S1), 1e-12 * a.S1);
            EXPECT_NEAR(analytic::linear_option(l, {1.0, 0.0}, a.S1, true).value,
                        df * test_support::black_forward_call(F1, a.S1, a.sigma1 * std::sqrt(a.T)), 1e-12 * a.S1);
            // All weights negative: the put on the flipped basket.
            EXPECT_NEAR(analytic::linear_option(l, {-0.4, -0.6}, -a.S1, true).value, put, 1e-12 * a.S1);
        }
    }
    // ── Johnson 1987: the min and the max of three assets (#606) ────────────

    namespace
    {
        analytic::LognormalAssets three(const double S[3], const double sigma[3], double r12, double r13, double r23,
                                        double r, double T, const double q[3] = nullptr)
        {
            Eigen::MatrixXd c(3, 3);
            c << 1.0, r12, r13, r12, 1.0, r23, r13, r23, 1.0;
            return lognormal(Assets{{S[0], S[1], S[2]},
                                    {q ? q[0] : 0.0, q ? q[1] : 0.0, q ? q[2] : 0.0},
                                    {sigma[0], sigma[1], sigma[2]},
                                    c,
                                    r,
                                    T});
        }
        Assets oracle_three(const analytic::LognormalAssets &l, double r)
        {
            // forwards back to spots with no dividend at the rate r
            Assets a;
            for (int i = 0; i < 3; ++i)
            {
                a.S.push_back(l.forwards[i] * std::exp(-r * l.maturity));
                a.q.push_back(0.0);
                a.sigma.push_back(l.vols[i]);
            }
            a.corr = Eigen::MatrixXd(3, 3);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    a.corr(i, j) = l.correlation[i * 3 + j];
            a.r = r;
            a.T = l.maturity;
            return a;
        }
        double vanilla(const analytic::LognormalAssets &l, int i, double K)
        {
            return l.discount * test_support::black_forward_call(l.forwards[i], K, l.vols[i] * std::sqrt(l.maturity));
        }
        double pair_min(const analytic::LognormalAssets &l, int i, int j, double K)
        {
            return analytic::min_max_option(l.forwards[i], l.forwards[j], l.vols[i], l.vols[j], l.correlation[i * 3 + j],
                                            K, l.maturity, l.discount, true, false);
        }
    } // namespace

    TEST(MultiAssetAnalytic, TrivariateNormalIsTheOraclesIntegral)
    {
        // Plackett-Genz against integrating X1 out (nested Gauss-Kronrod),
        // each correlation the largest in turn, both signs, near-singular
        // matrices included.
        const double R[][3] = {{0.0, 0.0, 0.0}, {0.5, 0.5, 0.5}, {0.9, 0.9, 0.9}, {0.6, 0.4, 0.6}, {-0.4, 0.3, 0.5}, {0.95, 0.2, 0.1}, {0.1, -0.9, 0.2}, {0.1, 0.05, -0.97}, {0.99, 0.98, 0.975}, {-0.45, -0.45, -0.05}, {0.7, -0.6, 0.0}};
        const double H[] = {-3.0, -1.2, 0.0, 0.5, 2.2};
        double worst = 0.0;
        for (const auto &r : R)
            for (const double h1 : H)
                for (const double h2 : H)
                    for (const double h3 : {-2.0, 0.3, 1.7})
                    {
                        const double e = analytic::trivariate_normal_cdf(h1, h2, h3, r[0], r[1], r[2]);
                        const double o = test_support::trivariate_normal_cdf(h1, h2, h3, r[0], r[1], r[2]);
                        worst = std::max(worst, std::abs(e - o));
                        EXPECT_NEAR(e, o, 1e-13) << h1 << " " << h2 << " " << h3 << " | " << r[0] << " " << r[1]
                                                 << " " << r[2];
                    }
        record_margin("analytic_trivariate_normal_worst", worst, 0.0, 1e-13);
        // Closed forms: independent, the orthant P(X < 0) = 1/8 + (asin r12 +
        // asin r13 + asin r23) / (4 pi), and an infinite bound.
        EXPECT_NEAR(analytic::trivariate_normal_cdf(0.3, -0.5, 1.1, 0.0, 0.0, 0.0),
                    test_support::norm_cdf(0.3) * test_support::norm_cdf(-0.5) * test_support::norm_cdf(1.1), 1e-16);
        for (const auto &r : R)
            EXPECT_NEAR(analytic::trivariate_normal_cdf(0.0, 0.0, 0.0, r[0], r[1], r[2]),
                        0.125 + (std::asin(r[0]) + std::asin(r[1]) + std::asin(r[2])) / (4.0 * M_PI), 2e-16);
        EXPECT_NEAR(analytic::trivariate_normal_cdf(0.4, std::numeric_limits<double>::infinity(), -0.2, 0.5, 0.3, 0.6),
                    analytic::bivariate_normal_cdf(0.4, -0.2, 0.3), 1e-16);
        EXPECT_THROW(analytic::trivariate_normal_cdf(0.0, 0.0, 0.0, 0.9, 0.9, -0.9), InvalidInput);
    }

    TEST(MultiAssetAnalytic, JohnsonAtTwoAssetsIsStulz)
    {
        const TwoAssets cases[] = {{100.0, 100.0, 0.0, 0.0, 0.3, 0.3, 0.5, 0.05, 1.0},
                                   {100.0, 105.0, 0.06, 0.09, 0.11, 0.16, 0.63, 0.05, 0.5},
                                   {1.0, 1.0, 0.02, 0.0, 0.2, 0.4, -0.3, 0.03, 2.0}};
        for (const TwoAssets &a : cases)
        {
            const double F1 = a.S1 * std::exp((a.r - a.q1) * a.T), F2 = a.S2 * std::exp((a.r - a.q2) * a.T);
            const double df = std::exp(-a.r * a.T);
            analytic::LognormalAssets l{{F1, F2}, {a.sigma1, a.sigma2}, {1.0, a.rho, a.rho, 1.0}, a.T, df};
            for (const double K : {0.0, 0.5 * a.S1, 0.9 * a.S1, a.S1, 1.2 * a.S1})
                for (const bool call : {true, false})
                    for (const bool on_max : {false, true})
                    {
                        const double j = analytic::min_max_option(l, K, call, on_max);
                        const double s =
                            analytic::min_max_option(F1, F2, a.sigma1, a.sigma2, a.rho, K, a.T, df, call, on_max);
                        EXPECT_NEAR(j, s, 1e-14 * a.S1) << K << call << on_max;
                    }
            // one asset: Black
            analytic::LognormalAssets one{{F1}, {a.sigma1}, {1.0}, a.T, df};
            EXPECT_NEAR(analytic::min_max_option(one, a.S1, true, true),
                        df * test_support::black_forward_call(F1, a.S1, a.sigma1 * std::sqrt(a.T)), 1e-14 * a.S1);
        }
    }

    TEST(MultiAssetAnalytic, ReproducesBoyleTseJohnsonValues)
    {
        // Boyle and Tse 1990 (J. Financial Quant. Anal. 25(2), kbase
        // `boyle-tse-1990-algorithm-computing-values-options`), Tables 2-7:
        // Johnson's 1987 values ("accurate") of calls on the max and the min
        // of three assets, r = 10 %, T = 1, no dividends, to three decimals.
        struct Table
        {
            double S[3], sigma[3], r12, r13, r23;
            double max[5], min[5];
        };
        const Table tables[] = {
            {{40, 40, 40}, {0.3, 0.3, 0.3}, 0.9, 0.9, 0.9, {16.351, 12.384, 8.986, 6.270, 4.229}, {10.405, 7.094, 4.588, 2.840, 1.698}},
            {{40, 40, 40}, {0.25, 0.3, 0.35}, 0.9, 0.9, 0.9, {16.687, 12.661, 9.223, 6.496, 4.462}, {10.178, 6.917, 4.427, 2.681, 1.545}},
            {{40, 40, 40}, {0.3, 0.3, 0.3}, 0.6, 0.4, 0.6, {20.018, 15.730, 11.832, 8.520, 5.895}, {7.214, 4.345, 2.419, 1.262, 0.626}},
            {{40, 40, 40}, {0.25, 0.3, 0.35}, 0.6, 0.4, 0.6, {20.153, 15.847, 11.929, 8.611, 5.995}, {7.172, 4.311, 2.379, 1.220, 0.589}},
            {{40, 45, 50}, {0.3, 0.3, 0.3}, 0.9, 0.9, 0.9, {23.765, 19.448, 15.436, 11.882, 8.888}, {12.686, 9.084, 6.200, 4.061, 2.570}},
            {{40, 45, 50}, {0.3, 0.3, 0.3}, 0.6, 0.4, 0.6, {26.955, 22.510, 18.245, 14.321, 10.889}, {9.973, 6.600, 4.078, 2.373, 1.314}},
        };
        const double strikes[5] = {30, 35, 40, 45, 50};
        for (int t = 0; t < 6; ++t)
        {
            const Table &b = tables[t];
            const analytic::LognormalAssets l = three(b.S, b.sigma, b.r12, b.r13, b.r23, 0.1, 1.0);
            for (int k = 0; k < 5; ++k)
                for (const bool on_max : {true, false})
                {
                    const double v = analytic::min_max_option(l, strikes[k], true, on_max);
                    const double published = on_max ? b.max[k] : b.min[k];
                    const std::string id = std::string("johnson_boyle_tse_T") + std::to_string(t + 2) +
                                           (on_max ? "_max_K" : "_min_K") + std::to_string(int(strikes[k]));
                    // Two printed values sit 0.9e-3 and 1.0e-3 away (Table 2's min
                    // at K = 50, 1.69748; Table 3's min at K = 45, 2.68007),
                    // where the integration oracle agrees with the engine to
                    // 1e-12: the 1987 trivariate CDF's error, or a misprint.
                    const bool off = (t == 0 && !on_max && k == 4) || (t == 1 && !on_max && k == 3);
                    const double tol = off ? 1.1e-3 : 5.1e-4;
                    record_margin(id, v, published, tol);
                    EXPECT_NEAR(v, published, tol) << id;
                    EXPECT_NEAR(v, test_support::johnson_by_integration(oracle_three(l, 0.1), strikes[k], on_max),
                                1e-12 * b.S[0])
                        << id;
                }
        }
    }

    TEST(MultiAssetAnalytic, JohnsonEqualsItsIntegrationOverTheThirdAsset)
    {
        const double S1[3] = {100, 95, 110}, v1[3] = {0.2, 0.35, 0.25}, q1[3] = {0.01, 0.0, 0.03};
        const double S2[3] = {1, 1, 1}, v2[3] = {0.45, 0.15, 0.3};
        const analytic::LognormalAssets cases[] = {three(S1, v1, 0.5, 0.3, 0.7, 0.04, 1.5, q1),
                                                   three(S2, v2, -0.2, 0.4, 0.1, 0.02, 0.75),
                                                   three(S2, v2, 0.85, 0.8, 0.9, 0.0, 3.0)};
        const double rs[3] = {0.04, 0.02, 0.0};
        double worst = 0.0;
        for (int c = 0; c < 3; ++c)
        {
            const analytic::LognormalAssets &l = cases[c];
            const Assets a = oracle_three(l, rs[c]);
            const double scale = l.forwards[0];
            for (const double k : {0.7, 1.0, 1.25})
                for (const bool on_max : {true, false})
                {
                    const double K = k * scale;
                    const double e = analytic::min_max_option(l, K, true, on_max);
                    const double o = test_support::johnson_by_integration(a, K, on_max);
                    worst = std::max(worst, std::abs(e - o) / scale);
                    EXPECT_NEAR(e, o, 1e-13 * scale) << c << " " << k << " " << on_max;
                }
        }
        record_margin("johnson_vs_integration_worst_relative", worst, 0.0, 1e-13);
    }

    TEST(MultiAssetAnalytic, JohnsonIdentitiesAndBounds)
    {
        const double S[3] = {100, 90, 105}, v[3] = {0.25, 0.4, 0.3}, q[3] = {0.02, 0.0, 0.01};
        for (const auto &rho : {std::array<double, 3>{0.5, 0.3, 0.7}, std::array<double, 3>{-0.3, 0.2, 0.4},
                                std::array<double, 3>{0.9, 0.85, 0.95}})
        {
            const analytic::LognormalAssets l = three(S, v, rho[0], rho[1], rho[2], 0.03, 2.0, q);
            const double df = l.discount;
            const double e_min = analytic::min_max_option(l, 0.0, true, false);
            const double e_max = analytic::min_max_option(l, 0.0, true, true);
            double prev_max = 1e300, prev_min = 1e300, prev_slope_max = -1e300;
            for (const double K : {60.0, 80.0, 95.0, 100.0, 110.0, 130.0})
            {
                const double cmax = analytic::min_max_option(l, K, true, true);
                const double cmin = analytic::min_max_option(l, K, true, false);
                const double pmax = analytic::min_max_option(l, K, false, true);
                const double pmin = analytic::min_max_option(l, K, false, false);
                // inclusion-exclusion over the order statistics, through
                // f(x) = (x - K)^+, monotone: max = sum - pairs' min + min
                const double vanillas = vanilla(l, 0, K) + vanilla(l, 1, K) + vanilla(l, 2, K);
                const double pairs = pair_min(l, 0, 1, K) + pair_min(l, 0, 2, K) + pair_min(l, 1, 2, K);
                EXPECT_NEAR(cmax, vanillas - pairs + cmin, 1e-12 * S[0]) << K;
                // parity, on E[m] = the call at K = 0
                EXPECT_NEAR(cmax - pmax, e_max - df * K, 1e-12 * S[0]);
                EXPECT_NEAR(cmin - pmin, e_min - df * K, 1e-12 * S[0]);
                // bounds: the min of three below every pair's, the max above
                // every vanilla and below their sum
                EXPECT_LE(cmin, std::min({pair_min(l, 0, 1, K), pair_min(l, 0, 2, K), pair_min(l, 1, 2, K)}));
                EXPECT_GE(cmax, std::max({vanilla(l, 0, K), vanilla(l, 1, K), vanilla(l, 2, K)}));
                EXPECT_LE(cmax, vanillas);
                EXPECT_GE(cmin, 0.0);
                EXPECT_GE(pmin, pmax);
                // decreasing in K
                EXPECT_LT(cmax, prev_max);
                EXPECT_LT(cmin, prev_min);
                prev_max = cmax;
                prev_min = cmin;
                (void)prev_slope_max;
            }
            // E[min] + E[max] by inclusion-exclusion at K = 0
            const double sumF = df * (l.forwards[0] + l.forwards[1] + l.forwards[2]);
            const double pairs0 = pair_min(l, 0, 1, 0.0) + pair_min(l, 0, 2, 0.0) + pair_min(l, 1, 2, 0.0);
            EXPECT_NEAR(e_max, sumF - pairs0 + e_min, 1e-12 * S[0]);
            // the strike-derivative: -df P(m > K) in [-df, 0], and convexity
            const double K = 100.0, h = 1e-3;
            for (const bool on_max : {true, false})
            {
                const double up = analytic::min_max_option(l, K + h, true, on_max);
                const double mid = analytic::min_max_option(l, K, true, on_max);
                const double dn = analytic::min_max_option(l, K - h, true, on_max);
                const double slope = (up - dn) / (2.0 * h);
                EXPECT_LT(slope, 0.0);
                EXPECT_GT(slope, -df);
                EXPECT_GT(up - 2.0 * mid + dn, 0.0);
            }
        }
        // A third asset nearly deterministic and far above (min) or below
        // (max) leaves Stulz on the first two.
        const double S3[3] = {100, 95, 1e5}, v3[3] = {0.3, 0.2, 1e-6};
        const analytic::LognormalAssets far_up = three(S3, v3, 0.4, 0.0, 0.0, 0.02, 1.0);
        EXPECT_NEAR(analytic::min_max_option(far_up, 100.0, true, false), pair_min(far_up, 0, 1, 100.0), 1e-12);
        const double S4[3] = {100, 95, 1e-3};
        const analytic::LognormalAssets far_down = three(S4, v3, 0.4, 0.0, 0.0, 0.02, 1.0);
        EXPECT_NEAR(analytic::min_max_option(far_down, 100.0, true, true),
                    analytic::min_max_option(far_down.forwards[0], far_down.forwards[1], 0.3, 0.2, 0.4, 100.0, 1.0,
                                             far_down.discount, true, true),
                    1e-12);
        EXPECT_THROW(analytic::min_max_option(analytic::LognormalAssets{{1, 1, 1, 1}, {0.2, 0.2, 0.2, 0.2}, std::vector<double>(16, 0.0), 1.0, 1.0},
                                              1.0, true, true),
                     InvalidInput);
    }

    TEST(MultiAssetEngines, ThreeAssetWorstAndBestOfMonteCarloAgainstJohnson)
    {
        // The library's worst-of and best-of calls, all three assets live,
        // against Johnson in performance terms (each S_i(0) = 1).
        std::uint64_t seed = 606;
        const double v[3] = {0.25, 0.35, 0.2}, q[3] = {0.01, 0.0, 0.02}, ones[3] = {1.0, 1.0, 1.0};
        for (const bool worst : {true, false})
        {
            const auto &sheet = library_test::rendered(worst ? "worst_of_call_k100_t1" : "best_of_call_k100_t1");
            const double T = library_test::event_times(sheet.script, sheet.valuation).back();
            const double r = 0.03;
            scripting::ScriptModelSpec spec;
            spec.model = "black_scholes";
            spec.rate = r;
            spec.spots = {100.0, 50.0, 70.0};
            spec.vols = {v[0], v[1], v[2]};
            spec.dividends = {q[0], q[1], q[2]};
            spec.correlation = {1.0, 0.6, 0.3, 0.6, 1.0, 0.45, 0.3, 0.45, 1.0};
            const auto mc = library_test::price(sheet, spec, library_test::paths(400000, static_cast<int>(seed++)));
            const double exact =
                100.0 * analytic::min_max_option(three(ones, v, 0.6, 0.3, 0.45, r, T, q), 1.0, true, !worst);
            const std::string id = std::string(worst ? "worst" : "best") + "_of_3_call_vs_johnson";
            record_margin(id, library_test::npv(mc), exact, 3.0 * library_test::std_error(mc),
                          library_test::std_error(mc));
            EXPECT_NEAR(library_test::npv(mc), exact, 3.0 * library_test::std_error(mc)) << id;
        }
    }
} // namespace quantModeling
