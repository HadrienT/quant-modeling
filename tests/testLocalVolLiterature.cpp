// WP 34 lot 7: local vol and stochastic local vol against the literature.
//
// Published values: BENCHOP-SLV (von Sydow et al. 2019, "BENCHOP-SLV: the
// BENCHmarking project in Option Pricing -- Stochastic and Local
// Volatility problems", Int. J. Comput. Math. 96(10), tables A3-A6): a
// European call and a continuous double no-touch under Heston and under the
// quadratic local-stochastic vol (QLSV) dS = f(S) sqrt(V) dW, f(s) = alpha
// s^2 / 2, alpha = 0.02, with T = 1, r = 0, kappa = 2.58, eta = 0.043,
// sigma = 1, rho = -0.36, V0 = 0.114 (Feller violated: 2 kappa eta / sigma^2
// = 0.22), K = 100, barriers 50 and 150, S0 in {75, 100, 125}.
//
// QLSV is the library's SLV with leverage L(s) = f(s) / s = 0.01 s: its
// leverage grid is linear in K between nodes, so two nodes hold it exactly.
//
// Identities: Black-Scholes is a flat local vol; SLV with a constant leverage
// c is Heston with (c^2 v0, kappa, c^2 theta, c xi, rho); Gyongy's round trip
// (Heston prices -> Dupire's local vol -> local-vol PDE) gives Heston back.

#include <gtest/gtest.h>

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/models/volatility.hpp"
#include "support/heston_dupire.hpp"
#include "support/heston_lewis_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::HestonLewisOracle;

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

        // BENCHOP-SLV's parameters (section 2.1 and 2.2 of the article).
        constexpr double kT = 1.0, kK = 100.0, kLow = 50.0, kHigh = 150.0;
        const HestonParams kBenchop{0.114, 2.58, 0.043, 1.0, -0.36};
        constexpr double kSpots[3] = {75.0, 100.0, 125.0};

        enum class Model
        {
            Heston,
            Qlsv
        };
        enum class Product
        {
            Call,
            DoubleNoTouch
        };

        struct BenchopCase
        {
            const char *table;
            Model model;
            Product product;
            double value[3]; ///< at S0 = 75, 100, 125
            double error;    ///< the article's estimated error of its reference
        };

        // Tables A3-A6, from the article's text layer (born digital,
        // checked: text). A3 is the Fourier-Gauss-Laguerre reference, A4-A6
        // ADI on 1514x758x757, 1486x744x743 and 2120x1061x1060 points.
        const BenchopCase kBenchopCases[] = {
            {"A3", Model::Heston, Product::Call, {0.908502728459621, 9.046650119220969, 28.514786399298796}, 1e-16},
            {"A4",
             Model::Heston,
             Product::DoubleNoTouch,
             {0.834539127387590, 0.899829293208866, 0.668399975738358},
             1.1e-7},
            {"A5", Model::Qlsv, Product::Call, {0.527472759419533, 8.902347915743665, 29.159828965633729}, 2.4e-6},
            {"A6",
             Model::Qlsv,
             Product::DoubleNoTouch,
             {0.933800903110254, 0.914799140676374, 0.592983062889906},
             7.3e-8},
        };

        std::string case_id(const BenchopCase &c, int k)
        {
            return std::string(c.table) + "_S" + std::to_string(static_cast<int>(kSpots[k]));
        }

        pde::PdeModel2D benchop_model(Model m, double S0)
        {
            pde::PdeModel2D model;
            model.curve = ForwardCurve::flat(S0, 0.0, 0.0);
            model.heston = kBenchop;
            if (m == Model::Qlsv)
                model.leverage = [](Time, const std::vector<Real> &S, std::vector<Real> &out)
                {
                    for (std::size_t i = 0; i < S.size(); ++i)
                        out[i] = 0.01 * S[i];
                };
            return model;
        }

        pde::PdeProblem1D benchop_problem(Product p)
        {
            pde::PdeProblem1D pb;
            pb.maturity = kT;
            if (p == Product::Call)
            {
                pb.payoff = [](Real S)
                { return std::max(S - kK, Real(0.0)); };
                pb.kinks = {kK};
            }
            else
            {
                pb.payoff = [](Real)
                { return Real(1.0); };
                pde::PdeKnockOut ko;
                ko.lower = kLow;
                ko.upper = kHigh;
                ko.continuous = true;
                pb.knock_out = ko;
            }
            return pb;
        }

        pde::PdeSettings2D benchop_pde_settings()
        {
            pde::PdeSettings2D s;
            s.x_intervals = 400;
            s.v_intervals = 200;
            s.time_steps = 200;
            return s;
        }

        /// Plain pseudo-random paths, antithetic: an i.i.d. standard error,
        /// so a z-score is a z-score (#494 is about RQMC's).
        PricingSettings mc_settings(int paths, int seed)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = seed;
            s.mc_antithetic = true;
            s.mc_sampler = SamplerKind::PseudoRandom;
            return s;
        }

        /// A call, a put (both struck at K = 100) and the spot at maturity.
        struct CallPutSpot final : ISimulatableProduct<Real>
        {
            TimeLine tl_{kT};
            std::vector<SampleDef> dl_ = std::vector<SampleDef>(1);
            std::vector<std::string> labels_{"call", "put", "spot"};
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
            {
                const Real S = p[0].spots[0], N = p[0].numeraire;
                out = {std::max(S - kK, 0.0) / N, std::max(kK - S, 0.0) / N, S / N};
            }
        };
        enum Leg
        {
            kCall = 0,
            kPut = 1,
            kSpot = 2
        };

        /// The library's SLV Monte Carlo on BENCHOP's Heston: leverage c
        /// (Heston) or 0.01 S (QLSV), on two strike nodes -- the grid is
        /// linear in K between nodes, so both are exact.
        SimulationMCResult slv_mc(Model m, double S0, double c, double dt, bool qe, int paths, int seed)
        {
            const std::vector<Real> K_grid{1e-3, 1e4}, T_grid{0.0, 2.0};
            std::vector<Real> lev;
            for (Real K : K_grid)
                for (std::size_t j = 0; j < T_grid.size(); ++j)
                    lev.push_back(m == Model::Qlsv ? 0.01 * K : c);
            SLVSimModel<Real> model{S0, 0.0, 0.0, kBenchop.v0, kBenchop.kappa, kBenchop.theta,
                                    kBenchop.xi, kBenchop.rho, K_grid, T_grid, lev, dt};
            if (qe)
                model.set_variance_scheme(mc::VarianceScheme::QE);
            return simulate<Real>(CallPutSpot{}, model, mc_settings(paths, seed));
        }
    } // namespace

    TEST(LocalVolOracle, BenchopHestonCallsAreLewis)
    {
        // A3 is a Fourier reference: Lewis's integral must give it to the
        // quadrature's precision.
        for (int k = 0; k < 3; ++k)
        {
            const HestonLewisOracle o{kSpots[k], 0.0, 0.0, kT, kBenchop.v0, kBenchop.kappa, kBenchop.theta,
                                      kBenchop.xi, kBenchop.rho};
            const double v = o.call(kK);
            record_margin("lewis_" + case_id(kBenchopCases[0], k), v, kBenchopCases[0].value[k], 1e-11);
            EXPECT_NEAR(v, kBenchopCases[0].value[k], 1e-11);
        }
    }

    // The production default grid (400 x 200 x 200). The article's own ADI
    // reaches about 1e-4 on the calls (its figures 3 to 6). Measured on
    // 2026-12-13, with the v grid tightened below Feller (#498): calls within
    // 1.11e-4 (A5 at S0 = 100; A3 at S0 = 100 fell from 2.9e-4 to 7.7e-5).
    // On 2026-12-14, with the x domain widened by the leverage (#497): A5
    // within 5.2e-5 (S0 = 100; it was 1.11e-4, and 2.2e-4 at S0 = 125, now
    // 4.7e-7), so the calls within 7.7e-5 (A3 at S0 = 100); double no-touch
    // within 8.4e-5 (A4 at S0 = 125).
    constexpr double kCallTolerance = 1e-4, kDntTolerance = 1e-4;

    namespace
    {
        void check_benchop_pde(const BenchopCase &c, std::initializer_list<int> spots)
        {
            const double tol = c.product == Product::Call ? kCallTolerance : kDntTolerance;
            for (int k : spots)
            {
                const double v = pde::solve_pde_2d(benchop_problem(c.product), benchop_model(c.model, kSpots[k]),
                                                   benchop_pde_settings())
                                     .value;
                record_margin("pde_" + case_id(c, k), v, c.value[k], tol);
                EXPECT_NEAR(v, c.value[k], tol) << case_id(c, k);
            }
        }
    } // namespace

    TEST(LocalVolEngines, BenchopHestonCallPde)
    {
        check_benchop_pde(kBenchopCases[0], {0, 1, 2});
    }

    TEST(LocalVolEngines, BenchopHestonDoubleNoTouchPde)
    {
        check_benchop_pde(kBenchopCases[1], {0, 1, 2});
    }

    TEST(LocalVolEngines, BenchopQlsvCallPde)
    {
        check_benchop_pde(kBenchopCases[2], {0, 1, 2});
    }

    TEST(LocalVolEngines, BenchopQlsvDoubleNoTouchPde)
    {
        check_benchop_pde(kBenchopCases[3], {0, 1, 2});
    }

    TEST(LocalVolEngines, QlsvCallConvergesOnTheLeveragedDomain)
    {
        // #497: the x domain is sized on sqrt(max(v0, theta) T) and widened
        // by the leverage on the body of the distribution, here 0.01 S =
        // 1.25 at the spot and 1.76 one standard deviation above, with cells
        // added at the same spacing. Before, the default domain floored the
        // error at -2.2e-4 (-2.91e-4, -2.48e-4, -2.39e-4 at n = 100, 200,
        // 400; -2.22e-4 at n = 200 after the Feller v grid of #498).
        // Measured on 2026-12-14: 5.0e-5, 1.2e-5, 4.7e-7, -6.8e-6, -9.6e-6 at
        // n = 100, 150, 200, 300, 400 (2n x n x n). QLSV's spot is a strict
        // local martingale, so its call depends on the far boundary more
        // than a true martingale's: the 1e-5 left at n = 300 and 400 is of
        // that order (a domain of 14 standard deviations gave 7.6e-6).
        const BenchopCase &c = kBenchopCases[2];
        const auto pb = benchop_problem(Product::Call);
        const auto model = benchop_model(Model::Qlsv, kSpots[2]);
        pde::PdeSettings2D coarse = benchop_pde_settings();
        coarse.x_intervals /= 2;
        coarse.v_intervals /= 2;
        coarse.time_steps /= 2;
        const double e_coarse = pde::solve_pde_2d(pb, model, coarse).value - c.value[2];
        const double e_default = pde::solve_pde_2d(pb, model, benchop_pde_settings()).value - c.value[2];
        record_margin("pde_A5_S125_half_grid", e_coarse, 0.0, 1e-4);
        record_margin("pde_A5_S125_default_grid", e_default, 0.0, 2e-5);
        EXPECT_LT(std::abs(e_coarse), 1e-4);
        EXPECT_LT(std::abs(e_default), 2e-5);
        EXPECT_LT(std::abs(e_default), 0.25 * std::abs(e_coarse)) << "the error must fall with the grid";
    }

    TEST(LocalVolEngines, ConstantLeverageIsAScaledHeston)
    {
        // dS/S = c sqrt(v) dW is Heston in u = c^2 v: (c^2 v0, kappa,
        // c^2 theta, c xi, rho). Lewis prices the scaled Heston exactly.
        // Measured before #498: PDE within 4.3e-5 relative (first order in v),
        // Monte Carlo |z| <= 0.65.
        const double c = 1.5;
        for (int k = 0; k < 3; ++k)
        {
            const double S0 = kSpots[k];
            const HestonLewisOracle o{S0, 0.0, 0.0, kT, c * c * kBenchop.v0, kBenchop.kappa, c * c * kBenchop.theta,
                                      c * kBenchop.xi, kBenchop.rho};
            const double truth = o.call(kK);
            pde::PdeModel2D model = benchop_model(Model::Heston, S0);
            model.leverage = [c](Time, const std::vector<Real> &S, std::vector<Real> &out)
            { std::fill(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(S.size()), c); };
            const double v = pde::solve_pde_2d(benchop_problem(Product::Call), model, benchop_pde_settings()).value;
            const std::string id = "S" + std::to_string(static_cast<int>(S0));
            record_margin("pde_constant_leverage_" + id, v, truth, 6e-5 * truth);
            EXPECT_NEAR(v, truth, 6e-5 * truth) << id;

            const auto r = slv_mc(Model::Heston, S0, c, 1.0 / 100, true, 200000, 11);
            record_margin("mc_constant_leverage_" + id, r.values[kCall], truth, 3.5 * r.std_errors[kCall], r.std_errors[kCall]);
            EXPECT_NEAR(r.values[kCall], truth, 3.5 * r.std_errors[kCall]) << id;
        }
    }

    TEST(LocalVolEngines, GyongyRoundTripGivesHestonBack)
    {
        // Gyongy: the local vol sigma^2(K, T) = E[v_T | S_T = K] has Heston's
        // marginals. Dupire's formula on exact Heston prices (COS, central
        // differences, support/heston_dupire.hpp) on a 200 x 100 grid, then
        // the library's 1D local-vol PDE, against Lewis. Measured: 2.1e-5 at
        // the money, 1.06e-3 at K = 130 (the finite differences of the
        // Dupire stencil, hx = 0.01; on 80 x 8 maturities from 0.02 the
        // grid's own interpolation gave 0.036).
        constexpr double S0 = 100.0;
        std::vector<Real> K_grid, T_grid;
        for (int i = 0; i < 200; ++i)
            K_grid.push_back(S0 * std::exp(-1.2 + 2.0 * static_cast<Real>(i) / 199.0));
        for (int j = 1; j <= 100; ++j)
            T_grid.push_back(0.01 * j);
        const GridLocalVol vol(K_grid, T_grid, test_support::heston_local_vol(kBenchop, S0, K_grid, T_grid));
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(S0, 0.0, 0.0), vol);
        const HestonLewisOracle o{S0, 0.0, 0.0, kT, kBenchop.v0, kBenchop.kappa, kBenchop.theta, kBenchop.xi,
                                  kBenchop.rho};
        for (double K : {70.0, 85.0, 100.0, 115.0, 130.0})
        {
            pde::PdeProblem1D pb;
            pb.maturity = kT;
            pb.payoff = [K](Real S)
            { return std::max(S - K, Real(0.0)); };
            pb.kinks = {K};
            pde::PdeSettings1D st;
            st.space_intervals = 1600;
            st.time_steps = 800;
            const double v = pde::solve_pde_1d(pb, model, st).value, truth = o.call(K);
            record_margin("gyongy_K" + std::to_string(static_cast<int>(K)), v, truth, 2e-3);
            EXPECT_NEAR(v, truth, 2e-3) << "K=" << K;
        }
    }

    TEST(LocalVolEngines, BenchopHestonSlvMonteCarlo)
    {
        // The library's SLV Monte Carlo (QE, as the site prices SLV) with
        // leverage 1 on BENCHOP's Heston calls (A3). Measured over four seeds
        // of 1e6 paths at 1/100: pooled z +2.4 at S0 = 100 (QE's time bias,
        // gone at 1/400: -0.7); at 2e5 paths it is under one standard error.
        for (int k = 0; k < 3; ++k)
        {
            const BenchopCase &c = kBenchopCases[0];
            const auto r = slv_mc(Model::Heston, kSpots[k], 1.0, 1.0 / 100, true, 200000, 13);
            record_margin("mc_" + case_id(c, k), r.values[kCall], c.value[k], 3.5 * r.std_errors[kCall],
                          r.std_errors[kCall]);
            EXPECT_NEAR(r.values[kCall], c.value[k], 3.5 * r.std_errors[kCall]) << case_id(c, k);
        }
    }

    TEST(LocalVolEngines, QlsvSlvMonteCarloPutsAreBenchops)
    {
        // QLSV's spot is a strict local martingale (below), so BENCHOP's
        // calls (A5), like every PDE with a linear far boundary, are the
        // parity value P + S0 - K, not E[(S_T - K)+]. The put is a bounded
        // payoff: its expectation is the PDE's, P = A5 - S0 + K. Measured at
        // 1/400 and 1e6 paths: 4.1576 for 4.1598 at S0 = 125 (0.2 standard
        // error); at 1/100 QE's time bias shows (4.2010, 4 standard errors).
        const BenchopCase &c = kBenchopCases[2];
        for (int k = 0; k < 3; ++k)
        {
            const double put = c.value[k] - kSpots[k] + kK;
            const auto r = slv_mc(Model::Qlsv, kSpots[k], 1.0, 1.0 / 400, true, 200000, 17);
            record_margin("mc_put_" + case_id(c, k), r.values[kPut], put, 3.5 * r.std_errors[kPut],
                          r.std_errors[kPut]);
            EXPECT_NEAR(r.values[kPut], put, 3.5 * r.std_errors[kPut]) << case_id(c, k);
        }
    }

    TEST(LocalVolEngines, QlsvSpotIsAStrictLocalMartingale)
    {
        // dS = 0.01 S^2 sqrt(v) dW: at fixed v, S^2 vol is the reciprocal of
        // a Bessel(3) process, the standard strict local martingale (Jarrow,
        // Kchia, Larsson & Protter 2013, example 4.1; Sin 1998 for
        // stochastic vol). E[S_T] < S0, put-call parity fails by the defect,
        // and the Monte Carlo call, an expectation, sits below BENCHOP's A5
        // by S0 - E[S_T]: measured at S0 = 125, 1/1600, 1e6 paths, the call
        // 0.241 below A5 and the defect 0.249. The step is a true martingale,
        // so the defect only grows as the step shrinks (124.81 at 1/100,
        // 124.75 at 1/1600). This run (2e6 paths, 1/100, seed
        // 19): E[S_T] = 124.842, 4.6 standard errors below S0.
        const double S0 = kSpots[2];
        const auto r = slv_mc(Model::Qlsv, S0, 1.0, 1.0 / 100, true, 2000000, 19);
        const double z = (r.values[kSpot] - S0) / r.std_errors[kSpot];
        std::cout << "[measure] qlsv E[S_T] = " << std::setprecision(8) << r.values[kSpot] << " for S0 = " << S0
                  << ", z = " << z << "; call shortfall to A5 = " << kBenchopCases[2].value[2] - r.values[kCall]
                  << "\n";
        EXPECT_LT(z, -3.0) << "QLSV's spot looks like a true martingale: re-check the SLV step";
        // And the same paths' parity: call - put = E[S_T] - K, path by path.
        EXPECT_NEAR(r.values[kCall] - r.values[kPut], r.values[kSpot] - kK, 1e-9);
    }

} // namespace quantModeling
