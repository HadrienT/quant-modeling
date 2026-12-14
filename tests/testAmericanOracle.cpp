// WP 34 lot 2: American options against an independent oracle.
//
// The oracle is Andersen, Lake and Offengenden's spectral collocation of the
// exercise boundary (2016, kbase `andersen-lake-offengenden-2016-american-option-pricing`),
// written for the tests in tests/support/american_put_alo.hpp. It shares no
// code with the engines. It is first held to the paper's own published values
// (Tables 2 and 3, page images re-read), then used as the reference for the
// 20 American puts of Longstaff and Schwartz (2001, Table 1).
//
// What the measurements found (WP 34 status):
// - Longstaff-Schwartz's "finite difference American" column is low by up to
//   0.0087: their 3-decimal values are no better than 1e-2. The corpus cases
//   that compare with it (tests/literature/longstaff_schwartz_2001.yaml) keep
//   their 0.01 band for that reason; the engines are held here to the oracle.
// - The PDE engine (Crank-Nicolson + Rannacher, Brennan-Schwartz) converges at
//   order ~1.7 and is at 3.6e-5 with 1000 x 1000 nodes; ALO's Table 7 reports
//   2.1e-4 for their Crank-Nicolson reference at that size, on another set.
// - The CRR and trinomial trees converge at order 1, oscillating, with
//   errors of 5e-4 and 1e-3 at 2000 steps: Leisen-Reimer 1996 and
//   Broadie-Detemple 1996 (BBSR) reach that accuracy about ten times faster.
//   CRR's error oscillates with the step count: from 250 to 1000 steps it
//   grew at S = 36 (a measured "order" of -0.9), so no order is tested for it.
//   Since #487 the binomial engine also builds those two lattices: BBSR (the
//   American default) is at 4.1e-4 with 250 steps and 3.4e-5 with 2000, its
//   error falling on every put; Leisen-Reimer only halves CRR's error on
//   these Americans, though it is of order 2 on Europeans.
// - ALO itself reaches 1e-9 in about 1e-4 s: no engine of the library does.
// - #610: in the drift-dominated regime (r - q >> sigma^2) the oracle's
//   Jacobi-Newton iteration cycles; it once returned 0.564141 for 0.4544288
//   without warning. It now accepts a boundary on its residual only, finishes
//   by full Newton, and is held to the extrapolated PDE there (below).
//
// Tolerances below are the measured errors with a margin of about 1.5, named
// as such: they say what the engines achieve, not what is acceptable.
#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/american_put_alo.hpp"
#include "support/library_product.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace quantModeling
{
    namespace
    {
        using test_support::AmericanPutAlo;

        double american(EngineKind e, double S, double K, double T, double r, double q, double v, bool call,
                        int steps, TreeMethod method = TreeMethod::CRR)
        {
            AmericanVanillaBSInput in{};
            in.tree_method = method;
            in.spot = S;
            in.strike = K;
            in.maturity = T;
            in.rate = r;
            in.dividend = q;
            in.vol = v;
            in.is_call = call;
            in.tree_steps = steps;
            in.pde_space_steps = steps;
            in.pde_time_steps = steps;
            return default_registry()
                .price(PricingRequest{InstrumentKind::EquityAmericanVanillaOption, ModelKind::BlackScholes, e,
                                      PricingInput{in}})
                .npv;
        }

        double european(double S, double K, double T, double r, double q, double v, bool call)
        {
            VanillaBSInput in{};
            in.spot = S;
            in.strike = K;
            in.maturity = T;
            in.rate = r;
            in.dividend = q;
            in.vol = v;
            in.is_call = call;
            return default_registry()
                .price(PricingRequest{InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes,
                                      EngineKind::Analytic, PricingInput{in}})
                .npv;
        }

        AmericanPutAlo oracle(double K, double r, double q, double v, int n = 32,
                              AmericanPutAlo::System s = AmericanPutAlo::System::A)
        {
            AmericanPutAlo o{K, r, q, v};
            o.system = s;
            o.n = n;
            o.h = 1.0 / n;
            return o;
        }

        // ── The oracle against the paper that defines it ──────────────────────

        // ALO Table 2 (p. 28): the 1-year American premium for K = S = 100,
        // r = q = 5 %, sigma = 0.25, converged to 0.106952702747 (12 decimals).
        TEST(AloOracle, ReproducesThePublishedPremium)
        {
            const AmericanPutAlo o = oracle(100.0, 0.05, 0.05, 0.25, 48);
            EXPECT_NEAR(o.price(100.0, 1.0) - o.european_put(1.0, 100.0), 0.106952702747, 1e-12);
        }

        // ALO Table 3 (p. 29): 3-year puts, K = 100, r = q = 4 %, sigma = 0.2, "True
        // Price" column, held to half a unit of its last printed digit.
        TEST(AloOracle, ReproducesThePublishedPrices)
        {
            const AmericanPutAlo o = oracle(100.0, 0.04, 0.04, 0.2, 48);
            EXPECT_NEAR(o.price(80.0, 3.0), 23.22834, 5e-6);
            EXPECT_NEAR(o.price(100.0, 3.0), 12.60521, 5e-6);
            EXPECT_NEAR(o.price(120.0, 3.0), 6.482425, 5e-7);
        }

        // ── The oracle in the drift-dominated regime (#610) ──────────────────
        // r - q from 4 to 80 sigma^2, where ALO (Section 6.2) find fixed point
        // system A oscillating. The oracle once returned 0.564141 for the first
        // case (true value 0.4544288) without warning: its iteration stopped on a
        // small step far from the root. It now accepts a boundary only on the
        // residual of eq. (17), and solves by full Newton when Jacobi-Newton cycles.

        struct DriftCase
        {
            double S, T, r, q, vol;
            double tol; ///< against the extrapolated PDE: 3 to 4 times the measured gap, in the comment
        };

        const DriftCase kDrift[] = {
            {100, 1.0, 0.10, 0.00, 0.05, 5e-8}, // the case of #610; 1.4e-8
            {100, 1.0, 0.20, 0.00, 0.05, 5e-7}, // 1.4e-7
            {100, 1.0, 0.20, 0.00, 0.10, 1e-7}, // 2.6e-8
            {102, 1.0, 0.20, 0.03, 0.05, 2e-8}, // 3.5e-9
            {100, 1.0, 0.15, 0.05, 0.05, 5e-8}, // 1.2e-8
            {100, 1.0, 0.20, 0.10, 0.05, 5e-8}, // 1.1e-8
            {100, 3.0, 0.20, 0.02, 0.08, 1e-6}, // 3.7e-7
            {101, 0.5, 0.12, 0.00, 0.05, 3e-8}, // 8.1e-9
            {105, 2.0, 0.20, 0.00, 0.10, 3e-8}, // 9.8e-9
        };

        class DriftDominatedPuts : public ::testing::TestWithParam<DriftCase>
        {
        };

        // Reference: the PDE engine (Crank-Nicolson + Rannacher) at 4000 and 8000
        // nodes in space and time, Richardson-extrapolated at order 2. Its error
        // falls by 4.0 to 4.2 per doubling on every case, which the test checks,
        // so the extrapolation removes the leading term; what remains of the gap
        // (1e-8 on most cases, 3.7e-7 at most) is the PDE's next order, largest
        // where its error is largest (sigma = 0.05 with r = 0.2, T = 3).
        TEST_P(DriftDominatedPuts, OracleMatchesTheExtrapolatedPde)
        {
            const DriftCase c = GetParam();
            const double alo = oracle(100.0, c.r, c.q, c.vol).price(c.S, c.T);
            const double p4 = american(EngineKind::PDEFiniteDifference, c.S, 100.0, c.T, c.r, c.q, c.vol, false, 4000);
            const double p8 = american(EngineKind::PDEFiniteDifference, c.S, 100.0, c.T, c.r, c.q, c.vol, false, 8000);
            const double ref = (4.0 * p8 - p4) / 3.0;
            std::cout << "[oracle #610] S=" << c.S << " T=" << c.T << " r=" << c.r << " q=" << c.q
                      << " vol=" << c.vol << ": ALO " << std::setprecision(10) << alo << ", PDE 4000 " << p4
                      << ", PDE 8000 " << p8 << ", extrapolated " << ref << ", ALO - extrapolated "
                      << std::setprecision(3) << alo - ref << ", PDE error ratio " << (p4 - alo) / (p8 - alo)
                      << "\n";
            EXPECT_NEAR(alo, ref, c.tol);
            // Second order towards the oracle: the PDE converges to it, not near it.
            EXPECT_GT((p4 - alo) / (p8 - alo), 3.6);
            EXPECT_LT((p4 - alo) / (p8 - alo), 4.6);
        }

        // Systems A and B are two forms of the same boundary equation, solved by
        // different iterations: they agree to the discretisation (3.5e-10 at most
        // on this grid; 1.8e-9 at most over a sweep of 144 at-the-money puts, r up
        // to 0.2, q up to 0.1, sigma from 0.05 to 0.5, T from 0.25 to 3), and each
        // residual is below the tolerance of 1e-13.
        TEST_P(DriftDominatedPuts, FixedPointSystemsAgree)
        {
            const DriftCase c = GetParam();
            const AmericanPutAlo a = oracle(100.0, c.r, c.q, c.vol);
            const AmericanPutAlo b = oracle(100.0, c.r, c.q, c.vol, 48, AmericanPutAlo::System::B);
            EXPECT_LT(a.solve_boundary(c.T).residual, a.boundary_tolerance);
            EXPECT_LT(b.solve_boundary(c.T).residual, b.boundary_tolerance);
            const double pa = a.price(c.S, c.T), pb = b.price(c.S, c.T);
            std::cout << "[oracle #610] system A (n = 32) - system B (n = 48): " << std::setprecision(3) << pa - pb
                      << "\n";
            EXPECT_NEAR(pa, pb, 1e-9); // measured 3.5e-10
        }

        std::string drift_name(const ::testing::TestParamInfo<DriftCase> &info)
        {
            const DriftCase &c = info.param;
            const auto pct = [](double x)
            { return std::to_string(static_cast<int>(std::lround(x * 100))); };
            return "S" + std::to_string(static_cast<int>(c.S)) + "_T" + pct(c.T) + "_r" + pct(c.r) + "_q" + pct(c.q) +
                   "_v" + pct(c.vol);
        }

        INSTANTIATE_TEST_SUITE_P(Grid, DriftDominatedPuts, ::testing::ValuesIn(kDrift), drift_name);

        // Without its Newton stage the oracle cannot solve the case of #610 (system A
        // cycles): it refuses, it does not return the boundary it stopped on.
        TEST(AloOracle, RefusesABoundaryItDidNotSolve)
        {
            AmericanPutAlo o = oracle(100.0, 0.10, 0.0, 0.05);
            o.max_newton_iterations = 0;
            EXPECT_THROW(o.price(100.0, 1.0), std::runtime_error);
        }

        // ── The 20 puts of Longstaff-Schwartz 2001, Table 1 ───────────────────
        // K = 40, r = 6 %, no dividend; S, sigma and T as tabulated, with the
        // "finite difference American" column the paper prints.

        struct LsCase
        {
            double S, vol, T, published_fd;
        };

        const LsCase kLs[] = {
            {36, .2, 1, 4.478},
            {36, .2, 2, 4.840},
            {36, .4, 1, 7.101},
            {36, .4, 2, 8.508},
            {38, .2, 1, 3.250},
            {38, .2, 2, 3.745},
            {38, .4, 1, 6.148},
            {38, .4, 2, 7.670},
            {40, .2, 1, 2.314},
            {40, .2, 2, 2.885},
            {40, .4, 1, 5.312},
            {40, .4, 2, 6.920},
            {42, .2, 1, 1.617},
            {42, .2, 2, 2.212},
            {42, .4, 1, 4.582},
            {42, .4, 2, 6.248},
            {44, .2, 1, 1.110},
            {44, .2, 2, 1.690},
            {44, .4, 1, 3.948},
            {44, .4, 2, 5.647},
        };

        class LongstaffSchwartzPuts : public ::testing::TestWithParam<LsCase>
        {
        };

        TEST_P(LongstaffSchwartzPuts, EnginesAgainstTheOracle)
        {
            const LsCase c = GetParam();
            const double K = 40.0, r = 0.06;
            const double truth = oracle(K, r, 0.0, c.vol).price(c.S, c.T);

            // The oracle is converged in its discretisation, and fixed point system B
            // agrees. B's Jacobi-Newton contracts slowly (close to one, the weakness
            // ALO note for it, Section 6.1.3); the oracle's Newton stage finishes it.
            EXPECT_NEAR(oracle(K, r, 0.0, c.vol, 48).price(c.S, c.T), truth, 2e-10);
            EXPECT_NEAR(oracle(K, r, 0.0, c.vol, 48, AmericanPutAlo::System::B).price(c.S, c.T), truth, 1e-9);

            // The paper's finite difference value: low, by up to 0.0087.
            EXPECT_LT(c.published_fd - truth, 5e-4) << "published " << c.published_fd << ", oracle " << truth;
            EXPECT_GT(c.published_fd - truth, -0.0090) << "published " << c.published_fd << ", oracle " << truth;

            // Measured errors, x1.5 (header).
            EXPECT_NEAR(american(EngineKind::PDEFiniteDifference, c.S, K, c.T, r, 0.0, c.vol, false, 1000), truth,
                        6e-5);
            EXPECT_NEAR(american(EngineKind::BinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 2000), truth, 8e-4);
            // #487: Leisen-Reimer at 2000 steps (4.0e-4 measured), BBSR at 250
            // (4.1e-4) and 2000 (3.4e-5).
            EXPECT_NEAR(american(EngineKind::BinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 2000,
                                 TreeMethod::LeisenReimer),
                        truth, 6e-4);
            EXPECT_NEAR(
                american(EngineKind::BinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 250, TreeMethod::BBSR), truth,
                6e-4);
            EXPECT_NEAR(
                american(EngineKind::BinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 2000, TreeMethod::BBSR), truth,
                5e-5);
            EXPECT_NEAR(american(EngineKind::TrinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 2000), truth,
                        1.5e-3);
        }

        std::string ls_name(const ::testing::TestParamInfo<LsCase> &info)
        {
            const LsCase &c = info.param;
            return "S" + std::to_string(static_cast<int>(c.S)) + "_v" +
                   std::to_string(static_cast<int>(std::lround(c.vol * 100))) + "_T" +
                   std::to_string(static_cast<int>(c.T));
        }

        INSTANTIATE_TEST_SUITE_P(Table1, LongstaffSchwartzPuts, ::testing::ValuesIn(kLs), ls_name);

        // ── Longstaff-Schwartz Monte Carlo ─────────────────────────────────────
        // LS Table 1 (p. 127, page image re-read): their LSM estimate and standard
        // error, 100,000 paths, 50 exercise dates a year. LSM prices a Bermudan with
        // a regressed, suboptimal policy: it is a lower bound of the American put.
        // Measured on the 20 rows: 2 to 6 standard errors below the oracle (0.005
        // to 0.018), within noise of the paper's own LSM, with a standard error
        // about four times smaller than theirs. Issue #488 (testLsmDual): the
        // Bermudan accounts for 0.003 to 0.009 of it, the rule for the rest; the
        // rule's dual bound brackets the American on every row.

        struct LsmRow
        {
            int index;
            double ls_lsm, ls_se;
        };

        class LongstaffSchwartzLsm : public ::testing::TestWithParam<LsmRow>
        {
        };

        TEST_P(LongstaffSchwartzLsm, IsALowerBoundConsistentWithThePaper)
        {
            const LsmRow row = GetParam();
            const LsCase c = kLs[row.index];
            // The library's american-put (exercise every week, against LS's
            // 50 a year), strike 40 / S of the spot, as the site prices it.
            const auto sheet = library_test::rendered("american_put_k40_s" + std::to_string(int(c.S)) + "_" +
                                                      std::to_string(int(c.T)) + "y");
            const double T = library_test::maturity(sheet);
            PricingSettings settings = library_test::paths(100000, 1);
            settings.mc_device = ComputeDevice::Cpu;
            const PricingResult r = price_by_script(
                library_test::route(sheet, library_test::black_scholes(c.S, 0.06, 0.0, c.vol)), settings, false);
            const double truth = oracle(40.0, 0.06, 0.0, c.vol).price(c.S, T);
            ASSERT_GT(r.mc_std_error, 0.0);
            EXPECT_LT(r.npv - truth, 3.0 * r.mc_std_error) << "above the American value";
            EXPECT_LT(truth - r.npv, 0.025) << "Bermudan and policy bias beyond the measured 0.018";
            EXPECT_NEAR(r.npv, row.ls_lsm, 3.0 * std::hypot(r.mc_std_error, row.ls_se)) << "against LS's own LSM";
        }

        INSTANTIATE_TEST_SUITE_P(Table1, LongstaffSchwartzLsm,
                                 ::testing::Values(LsmRow{0, 4.472, 0.010}, LsmRow{6, 6.139, 0.019},
                                                   LsmRow{11, 6.921, 0.022}, LsmRow{13, 2.206, 0.010},
                                                   LsmRow{17, 1.675, 0.009}),
                                 [](const ::testing::TestParamInfo<LsmRow> &row_info)
                                 { return ls_name(::testing::TestParamInfo<LsCase>(kLs[row_info.param.index], 0)); });

        // ── Convergence orders ─────────────────────────────────────────────────

        // The mean order over two doublings, 250 -> 1000 nodes: one doubling can
        // land on an oscillation of the error (measured 2.9 then 1.4 at S = 36).
        double order(EngineKind e, const LsCase &c, int n, TreeMethod method = TreeMethod::CRR)
        {
            const double truth = oracle(40.0, 0.06, 0.0, c.vol).price(c.S, c.T);
            const double e1 = std::abs(american(e, c.S, 40.0, c.T, 0.06, 0.0, c.vol, false, n, method) - truth);
            const double e4 = std::abs(american(e, c.S, 40.0, c.T, 0.06, 0.0, c.vol, false, 4 * n, method) - truth);
            return 0.5 * std::log2(e1 / e4);
        }

        // #487, on the 20 puts: the largest error of each lattice. BBSR at 250
        // steps beats CRR at 2000 (4.1e-4 against 5.5e-4, for an eighth of the
        // time); Leisen-Reimer only halves CRR's error at equal steps on
        // Americans (Leisen & Reimer's 9-10x is not reproduced here), though it
        // is of order 2 on Europeans (below).
        double largest_error(TreeMethod method, int n)
        {
            double worst = 0.0;
            for (const LsCase &c : kLs)
            {
                const double truth = oracle(40.0, 0.06, 0.0, c.vol).price(c.S, c.T);
                worst = std::max(worst, std::abs(american(EngineKind::BinomialTree, c.S, 40.0, c.T, 0.06, 0.0,
                                                          c.vol, false, n, method) -
                                                 truth));
            }
            return worst;
        }

        TEST(AmericanConvergence, BbsrAt250StepsBeatsCrrAt2000)
        {
            const double bbsr = largest_error(TreeMethod::BBSR, 250);
            const double crr = largest_error(TreeMethod::CRR, 2000);
            std::cout << "[trees] largest error: BBSR 250 " << bbsr << ", CRR 2000 " << crr << "\n";
            EXPECT_LT(bbsr, crr);
            EXPECT_LT(largest_error(TreeMethod::LeisenReimer, 250), largest_error(TreeMethod::CRR, 250));
        }

        // BBSR's error falls on every one of the 20 puts from 250 to 1000
        // steps, where CRR's grows on three of them (orders -0.9, -0.3, -0.2).
        // Measured: BBSR's order 0.37 to 1.91, mean 1.18; Broadie & Detemple's
        // Richardson assumes an error in 1/n that the last-step smoothing only
        // approximately delivers, so no sharper order is claimed.
        TEST(AmericanConvergence, BbsrErrorFallsOnEveryPut)
        {
            double sum = 0.0;
            for (const LsCase &c : kLs)
            {
                const double p = order(EngineKind::BinomialTree, c, 250, TreeMethod::BBSR);
                EXPECT_GT(p, 0.3) << "S=" << c.S << " vol=" << c.vol << " T=" << c.T;
                sum += p;
            }
            EXPECT_GT(sum / std::size(kLs), 1.0);
        }

        // Leisen-Reimer is of order 2 on a European (their §4): the error
        // falls by 16 from 101 to 401 steps.
        TEST(AmericanConvergence, LeisenReimerIsSecondOrderOnEuropeans)
        {
            auto error = [](int n)
            {
                VanillaBSInput in{};
                in.spot = 36.0;
                in.strike = 40.0;
                in.maturity = 1.0;
                in.rate = 0.06;
                in.vol = 0.2;
                in.is_call = false;
                in.tree_steps = n;
                in.tree_method = TreeMethod::LeisenReimer;
                const double tree = default_registry()
                                        .price(PricingRequest{InstrumentKind::EquityVanillaOption,
                                                              ModelKind::BlackScholes, EngineKind::BinomialTree,
                                                              PricingInput{in}})
                                        .npv;
                return std::abs(tree - european(36.0, 40.0, 1.0, 0.06, 0.0, 0.2, false));
            };
            EXPECT_NEAR(0.5 * std::log2(error(101) / error(401)), 2.0, 0.05);
        }

        // Crank-Nicolson with a Rannacher start: order 2 on smooth data, less at the
        // free boundary. Measured 1.8-2.1; ALO's Table 1 shows about 1.7 for theirs.
        TEST(AmericanConvergence, PdeIsCloseToSecondOrder)
        {
            for (const LsCase &c : {kLs[0], kLs[11], kLs[19]})
                EXPECT_GT(order(EngineKind::PDEFiniteDifference, c, 250), 1.6) << "S=" << c.S << " vol=" << c.vol;
        }

        // ── Identities ─────────────────────────────────────────────────────────

        // McDonald-Schroder put-call symmetry: C(S, K, r, q) = P(K, S, q, r). The
        // oracle prices puts; through the symmetry it prices calls on a dividend
        // payer, which checks the engines' call side.
        TEST(AmericanSymmetry, CallsOnADividendPayerMatchTheOraclePut)
        {
            struct Call
            {
                double S, K, T, r, q, vol;
            };
            for (const Call &c : {Call{100, 100, 1, .03, .07, .25}, Call{110, 100, 3, .02, .05, .2},
                                  Call{90, 100, 0.5, .05, .10, .35}})
            {
                // P(K, S, q, r): spot K, strike S, rate q, dividend r.
                const double truth = oracle(c.S, c.q, c.r, c.vol).price(c.K, c.T);
                EXPECT_NEAR(american(EngineKind::PDEFiniteDifference, c.S, c.K, c.T, c.r, c.q, c.vol, true, 1000),
                            truth, 2e-4)
                    << "S=" << c.S << " K=" << c.K;
                EXPECT_NEAR(american(EngineKind::BinomialTree, c.S, c.K, c.T, c.r, c.q, c.vol, true, 2000), truth,
                            2e-3)
                    << "S=" << c.S << " K=" << c.K;
            }
        }

        // No dividend: an American call is never exercised early (Merton 1973), so
        // it is worth the European call on every engine, to its discretisation.
        TEST(AmericanSymmetry, CallWithoutDividendIsEuropean)
        {
            for (double S : {80.0, 100.0, 125.0})
            {
                const double euro = european(S, 100.0, 1.0, 0.05, 0.0, 0.3, true);
                EXPECT_NEAR(american(EngineKind::PDEFiniteDifference, S, 100.0, 1.0, 0.05, 0.0, 0.3, true, 1000),
                            euro, 1e-4);
                EXPECT_NEAR(american(EngineKind::BinomialTree, S, 100.0, 1.0, 0.05, 0.0, 0.3, true, 2000), euro,
                            2e-3);
            }
        }
    } // namespace
} // namespace quantModeling
