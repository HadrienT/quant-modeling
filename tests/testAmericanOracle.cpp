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
// - ALO itself reaches 1e-9 in about 1e-4 s: no engine of the library does.
//
// Tolerances below are the measured errors with a margin of about 1.5, named
// as such: they say what the engines achieve, not what is acceptable.
#include <gtest/gtest.h>

#include "quantModeling/pricers/registry.hpp"
#include "support/american_put_alo.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        using test_support::AmericanPutAlo;

        double american(EngineKind e, double S, double K, double T, double r, double q, double v, bool call,
                        int steps)
        {
            AmericanVanillaBSInput in{};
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
            in.compute_greeks = false;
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
            // agrees. B is iterated to 1e-11 only: below that it stalls with a
            // contraction close to one, the weakness ALO note for it (Section 6.1.3).
            EXPECT_NEAR(oracle(K, r, 0.0, c.vol, 48).price(c.S, c.T), truth, 2e-10);
            AmericanPutAlo b = oracle(K, r, 0.0, c.vol, 48, AmericanPutAlo::System::B);
            b.boundary_tolerance = 1e-11;
            EXPECT_NEAR(b.price(c.S, c.T), truth, 1e-9);

            // The paper's finite difference value: low, by up to 0.0087.
            EXPECT_LT(c.published_fd - truth, 5e-4) << "published " << c.published_fd << ", oracle " << truth;
            EXPECT_GT(c.published_fd - truth, -0.0090) << "published " << c.published_fd << ", oracle " << truth;

            // Measured errors, x1.5 (header).
            EXPECT_NEAR(american(EngineKind::PDEFiniteDifference, c.S, K, c.T, r, 0.0, c.vol, false, 1000), truth,
                        6e-5);
            EXPECT_NEAR(american(EngineKind::BinomialTree, c.S, K, c.T, r, 0.0, c.vol, false, 2000), truth, 8e-4);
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
        // about four times smaller than theirs.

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
            AmericanVanillaBSInput in{};
            in.spot = c.S;
            in.strike = 40.0;
            in.maturity = c.T;
            in.rate = 0.06;
            in.dividend = 0.0;
            in.vol = c.vol;
            in.is_call = false;
            in.compute_greeks = false;
            in.n_paths = 100000;
            in.exercise_per_year = 50;
            in.seed = 1;
            const PricingResult r =
                default_registry().price(PricingRequest{InstrumentKind::EquityAmericanVanillaOption,
                                                        ModelKind::BlackScholes, EngineKind::MonteCarlo,
                                                        PricingInput{in}});
            const double truth = oracle(40.0, 0.06, 0.0, c.vol).price(c.S, c.T);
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
        double order(EngineKind e, const LsCase &c, int n)
        {
            const double truth = oracle(40.0, 0.06, 0.0, c.vol).price(c.S, c.T);
            const double e1 = std::abs(american(e, c.S, 40.0, c.T, 0.06, 0.0, c.vol, false, n) - truth);
            const double e4 = std::abs(american(e, c.S, 40.0, c.T, 0.06, 0.0, c.vol, false, 4 * n) - truth);
            return 0.5 * std::log2(e1 / e4);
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
