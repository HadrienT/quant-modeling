#include <gtest/gtest.h>

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_bs_sim_model.hpp"

#include "../support/cpu_gpu_tolerance.hpp"

#include "../multi_asset_lv_fixtures.hpp"

// Local vol on several underlyings on the GPU (issue #644): the kernels
// generated from the script's IR step each asset on its own grid, the draws
// mixed by the correlation factor, and their per-path adjoint gives every
// risk the CPU tape gives, each grid's points included. The tape is the
// oracle: on the same Philox draws or the same Sobol points the GPU agrees
// within the maintainer's tolerances (1e-12 relative on prices, 1e-10 of
// the largest risk on risks, tests/support/cpu_gpu_tolerance.hpp's); the
// differences come from the device's FMAs and libm, not from the paths.

namespace quantModeling
{
    namespace
    {
        using multi_lv::kCtx;
        using multi_lv::library_script;
        using multi_lv::model;

        class GpuMultiAssetLocalVolTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                if (gpu::device_count() == 0)
                    GTEST_SKIP() << "no CUDA device";
            }
        };

        const std::vector<std::string> kScripts{"himalaya", "worst-of-call", "dispersion-swap"};
        constexpr std::size_t kPaths = 4096; // a multiple of the tape's batches of 64
        constexpr std::uint64_t kSeed = 23;

        void expect_same(const AADSimulResults &gpu, const AADSimulResults &cpu, const std::string &what)
        {
            ASSERT_EQ(gpu.risk_labels, cpu.risk_labels) << what;
            ASSERT_EQ(gpu.risks.size(), cpu.risks.size()) << what;
            EXPECT_NEAR(gpu.price, cpu.price, 1e-12 * std::max(1.0, std::abs(cpu.price))) << what;
            double scale = 1.0;
            for (Real r : cpu.risks)
                scale = std::max(scale, std::abs(r));
            double worst = 0.0;
            for (std::size_t i = 0; i < cpu.risks.size(); ++i)
            {
                worst = std::max(worst, std::abs(gpu.risks[i] - cpu.risks[i]) / scale);
                EXPECT_NEAR(gpu.risks[i], cpu.risks[i], 1e-10 * scale) << what << " " << cpu.risk_labels[i];
            }
            std::printf("%s: price %.17g (gpu) %.17g (tape), worst risk difference %.3g of the largest\n",
                        what.c_str(), gpu.price, cpu.price, worst);
        }
    } // namespace

    // The per-path adjoint on Philox paths: the tape's price and risks.
    TEST_F(GpuMultiAssetLocalVolTest, AdjointMatchesTheTape)
    {
        for (const std::string &name : kScripts)
        {
            const std::string source = library_script(name);
            const ScriptedProduct<Real> product(source, kCtx);
            auto m = model<Real>(product.n_underlyings());
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why);
            ASSERT_TRUE(gpu.has_value()) << name << ": " << why;
            EXPECT_NE(gpu->diagnostics.find("per-path adjoint on GPU"), std::string::npos) << gpu->diagnostics;

            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = model<aad::Number>(tape_product.n_underlyings());
            const AADSimulResults tape =
                simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff, RngKind::Philox);
            expect_same(*gpu, tape, name + " philox");
        }
    }

    // The page's sampler: Sobol RQMC with the Brownian bridge, the same
    // points and replicates on both.
    TEST_F(GpuMultiAssetLocalVolTest, SobolAdjointMatchesTheTape)
    {
        for (const std::string &name : kScripts)
        {
            const std::string source = library_script(name);
            const ScriptedProduct<Real> product(source, kCtx);
            auto m = model<Real>(product.n_underlyings());
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol);
            ASSERT_TRUE(gpu.has_value()) << name << ": " << why;

            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = model<aad::Number>(tape_product.n_underlyings());
            const AADSimulResults tape = simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff,
                                                      RngKind::Philox, SamplerKind::Sobol);
            EXPECT_EQ(gpu->n_paths, tape.n_paths) << name;
            expect_same(*gpu, tape, name + " sobol");
        }
    }

    // The price kernel: the CPU generic engine's price on the same Philox
    // units (antithetic pairs), and the same bits from one run to the next
    // and on one card or two.
    TEST_F(GpuMultiAssetLocalVolTest, PriceMatchesTheCpuAndIsReproducible)
    {
        for (const std::string &name : kScripts)
        {
            const ScriptedProduct<Real> product(library_script(name), kCtx);
            auto m = model<Real>(product.n_underlyings());
            PricingSettings set;
            set.mc_paths = 1 << 15;
            set.mc_seed = 11;
            set.mc_rng = RngKind::Philox;
            set.mc_device = ComputeDevice::Cpu;
            const SimulationMCResult cpu = simulate_script(product, *m, set);
            set.mc_device = ComputeDevice::Gpu;
            const SimulationMCResult gpu = simulate_script(product, *m, set);
            ASSERT_EQ(gpu.device, "gpu") << name << ": " << gpu.diagnostics;
            EXPECT_EQ(gpu.n_paths, cpu.n_paths) << name;
            const double scale = std::max(1.0, std::abs(cpu.npv()));
            EXPECT_NEAR(gpu.npv(), cpu.npv(), 1e-12 * scale) << name << " " << gpu.diagnostics;
            EXPECT_NEAR(gpu.std_error(), cpu.std_error(), 1e-9 * std::max(cpu.std_error(), 1e-12)) << name;
            const SimulationMCResult again = simulate_script(product, *m, set);
            EXPECT_EQ(again.npv(), gpu.npv()) << name;
            if (gpu::device_count() > 1)
            {
                set.mc_gpus = 1;
                const SimulationMCResult one = simulate_script(product, *m, set);
                EXPECT_EQ(one.npv(), gpu.npv()) << name << ": one card against " << gpu.gpus;
            }
        }
    }

    // The adjoint's bits do not depend on the run or the cards either.
    TEST_F(GpuMultiAssetLocalVolTest, AdjointIsReproducible)
    {
        const ScriptedProduct<Real> product(library_script("himalaya"), kCtx);
        auto m = model<Real>(product.n_underlyings());
        std::string why;
        const auto a = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol);
        ASSERT_TRUE(a.has_value()) << why;
        const auto b = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol, 1);
        ASSERT_TRUE(b.has_value()) << why;
        EXPECT_EQ(a->price, b->price);
        EXPECT_EQ(a->risks, b->risks);
    }

    // ---- Second order on several underlyings (issue #696) ----

    namespace
    {
        double normal_pdf(double x)
        {
            return std::exp(-0.5 * x * x) / std::sqrt(2.0 * M_PI);
        }

        /// Margrabe's exchange option max(S1 - S2, 0) under two correlated
        /// Black-Scholes assets: its gamma matrix and each asset's vanna and
        /// volga against its own vol (Margrabe, The Value of an Option to
        /// Exchange One Asset for Another, J. Finance 1978). The price is
        /// homogeneous of degree 1 in the spots, so the Hessian times the
        /// spots is 0: Gamma12 = -Gamma11 S1 / S2, Gamma22 = Gamma11 (S1 / S2)^2.
        struct Margrabe
        {
            double S1 = 100.0, S2 = 95.0, q1 = 0.01, q2 = 0.02, v1 = 0.25, v2 = 0.30, rho = 0.4, r = 0.03, T = 1.0;
            double gamma[2][2]{}, vanna[2]{}, volga[2]{};

            void solve()
            {
                const double s = std::sqrt(v1 * v1 + v2 * v2 - 2.0 * rho * v1 * v2), sq = std::sqrt(T);
                const double d1 = (std::log(S1 * std::exp(-q1 * T) / (S2 * std::exp(-q2 * T))) + 0.5 * s * s * T) /
                                  (s * sq),
                             d2 = d1 - s * sq;
                const double g11 = std::exp(-q1 * T) * normal_pdf(d1) / (S1 * s * sq);
                gamma[0][0] = g11;
                gamma[0][1] = gamma[1][0] = -g11 * S1 / S2;
                gamma[1][1] = g11 * S1 * S1 / (S2 * S2);
                const double c[2] = {(v1 - rho * v2) / s, (v2 - rho * v1) / s};
                const double vega = S1 * std::exp(-q1 * T) * normal_pdf(d1) * sq; // dV / d sigma
                const double vomma = vega * d1 * d2 / s;                          // d2V / d sigma2
                // dDelta1 / dsigma = -e^{-q1 T} n(d1) d2 / sigma; dDelta2 / dsigma = e^{-q2 T} n(d2) d1 / sigma
                vanna[0] = -std::exp(-q1 * T) * normal_pdf(d1) * d2 / s * c[0];
                vanna[1] = std::exp(-q2 * T) * normal_pdf(d2) * d1 / s * c[1];
                for (int a = 0; a < 2; ++a)
                    volga[a] = vomma * c[a] * c[a] + vega * (1.0 - c[a] * c[a]) / s;
            }

            template <class T>
            MultiAssetBSSimModel<T> model(double shift1 = 0.0, double shift2 = 0.0) const
            {
                Eigen::MatrixXd corr(2, 2);
                corr << 1.0, rho, rho, 1.0;
                return MultiAssetBSSimModel<T>({T(S1 + shift1), T(S2 + shift2)}, T(r), {T(q1), T(q2)}, {T(v1), T(v2)},
                                               corr);
            }
        };

        const std::string kExchange = "2027-06-01\n    pays max(spot(0) - spot(1), 0)\n";
    } // namespace

    // Margrabe's closed form: the gamma matrix, the vannas and the volgas.
    // The bump's bias is O(h^2) with h = 1 % of each spot (measured by
    // SecondOrderBumpSizeOnMargrabe below): 1 % of the closed form on top of
    // four standard errors, as the one-asset test (testGpuRisks.cpp).
    TEST_F(GpuMultiAssetLocalVolTest, SecondOrderGammaMatrixIsMargrabes)
    {
        const ScriptedProduct<Real> product(kExchange, kCtx);
        Margrabe mg;
        mg.T = product.timeline().back();
        mg.solve();
        auto m = mg.model<Real>();
        std::string why;
        const auto so = simulate_script_second_order_gpu(product, m, 1 << 18, kSeed, why);
        ASSERT_TRUE(so.has_value()) << why;
        ASSERT_EQ(so->spot_labels, (std::vector<std::string>{"spot[0]", "spot[1]"}));
        ASSERT_EQ(so->gamma_matrix.size(), 4u);
        ASSERT_EQ(so->vannas.size(), 2u);
        ASSERT_EQ(so->volgas.size(), 2u);
        EXPECT_FALSE(so->vanna.has_value()) << "several assets: no scalar vanna";
        for (int a = 0; a < 2; ++a)
        {
            for (int b = 0; b < 2; ++b)
            {
                const double g = so->gamma_matrix[static_cast<std::size_t>(2 * a + b)],
                             e = so->gamma_matrix_std_errors[static_cast<std::size_t>(2 * a + b)];
                std::printf("Margrabe gamma[%d][%d]: %.6f +- %.6f, closed form %.6f\n", a, b, g, e, mg.gamma[a][b]);
                EXPECT_NEAR(g, mg.gamma[a][b], 4.0 * e + 0.01 * std::abs(mg.gamma[a][b])) << a << "," << b;
                EXPECT_LT(e, 0.05 * std::abs(mg.gamma[a][b])) << a << "," << b;
            }
            const auto i = static_cast<std::size_t>(a);
            std::printf("Margrabe asset %d: vanna %.5f +- %.5f (closed %.5f), volga %.4f +- %.4f (closed %.4f)\n", a,
                        so->vannas[i], so->vanna_std_errors[i], mg.vanna[a], so->volgas[i], so->volga_std_errors[i],
                        mg.volga[a]);
            EXPECT_NEAR(so->vannas[i], mg.vanna[a], 4.0 * so->vanna_std_errors[i] + 0.02 * std::abs(mg.vanna[a]));
            EXPECT_NEAR(so->volgas[i], mg.volga[a], 4.0 * so->volga_std_errors[i] + 0.02 * std::abs(mg.volga[a]));
        }
        // the matrix is symmetric by construction; its two raw estimates
        // (bump 0 on delta 1, bump 1 on delta 0) agree within their errors
        EXPECT_EQ(so->gamma_matrix[1], so->gamma_matrix[2]);
        const std::size_t s0 = 1, s1 = 2; // spot[0], spot[1] after "rate"
        ASSERT_EQ(so->labels[s0], "spot[0]");
        ASSERT_EQ(so->labels[s1], "spot[1]");
        const double raw01 = so->spot_rows[0][s1], raw10 = so->spot_rows[1][s0];
        EXPECT_NEAR(raw01, raw10, 4.0 * so->gamma_matrix_std_errors[1] * std::sqrt(2.0) + 0.01 * std::abs(raw01));
        EXPECT_NE(so->method.find("each underlying's spot"), std::string::npos) << so->method;
    }

    // The CPU tape is the oracle: on the same Sobol points, its risks at the
    // spots bumped as the GPU bumps them, differenced, are the GPU's rows.
    // The GPU's risks agree with the tape's within kCpuGpuRiskRel of the
    // largest risk (cpu_gpu_tolerance.hpp); the difference of two, over 2 h,
    // within kCpuGpuRiskRel * largest / h -- no tolerance of its own.
    TEST_F(GpuMultiAssetLocalVolTest, SecondOrderRowsAreTheTapesBumps)
    {
        const auto compare = [](const ScriptSecondOrderResults &so, std::size_t a, const AADSimulResults &up,
                                const AADSimulResults &down, const std::string &what)
        {
            const double h = so.spot_bumps[a];
            double largest = 0.0;
            for (std::size_t k = 0; k < up.risks.size(); ++k)
                largest = std::max({largest, std::abs(up.risks[k]), std::abs(down.risks[k])});
            ASSERT_EQ(up.risks.size(), so.spot_rows[a].size()) << what;
            double worst = 0.0;
            for (std::size_t k = 0; k < up.risks.size(); ++k)
            {
                const double tape = (up.risks[k] - down.risks[k]) / (2.0 * h);
                worst = std::max(worst, std::abs(so.spot_rows[a][k] - tape) * h / std::max(largest, 1e-300));
                EXPECT_NEAR(so.spot_rows[a][k], tape, test_support::risk_tolerance(largest) / h)
                    << what << " bump " << a << " on " << so.labels[k];
            }
            std::printf("%s, bump of asset %zu: worst |gpu - tape| * h / largest risk = %.3g\n", what.c_str(), a,
                        worst);
        };
        // (himalaya compares the spots -- "if q0 = best" -- so its hard
        // second order is the bump of its hard adjoint, allowed when its
        // jumps were measured: jumps_measured, #744)
        for (const std::string name : {"worst-of-call", "dispersion-swap", "basket-call", "himalaya"})
        {
            const ScriptedProduct<Real> product(library_script(name), kCtx);
            const std::size_t n = product.n_underlyings();
            auto m = model<Real>(n);
            std::string why;
            const bool jumps_measured = name == "himalaya";
            const auto so = simulate_script_second_order_gpu(product, *m, kPaths, kSeed, why, 1e-2, 2.5e-3, 0, false,
                                                             jumps_measured);
            ASSERT_TRUE(so.has_value()) << name << ": " << why;
            ASSERT_EQ(so->spot_labels.size(), n) << name;
            ASSERT_EQ(so->vannas.size(), n) << name << ": a vanna per asset against its own grid";
            const ScriptedProduct<aad::Number> tape_product(library_script(name), kCtx);
            for (std::size_t a = 0; a < n; ++a)
            {
                std::vector<double> shift(n, 0.0);
                shift[a] = so->spot_bumps[a];
                auto up_model = model<aad::Number>(n, 1.0 / 26.0, shift);
                shift[a] = -so->spot_bumps[a];
                auto down_model = model<aad::Number>(n, 1.0 / 26.0, shift);
                const AADSimulResults up = simulate_aad(tape_product, *up_model, kPaths, kSeed, first_aad_payoff,
                                                        RngKind::Philox, SamplerKind::Sobol);
                const AADSimulResults down = simulate_aad(tape_product, *down_model, kPaths, kSeed,
                                                          first_aad_payoff, RngKind::Philox, SamplerKind::Sobol);
                compare(*so, a, up, down, name);
            }
        }
        // Black-Scholes on two assets (the dual-number kernels, not the adjoint)
        const ScriptedProduct<Real> product(kExchange, kCtx);
        const ScriptedProduct<aad::Number> tape_product(kExchange, kCtx);
        const Margrabe mg;
        auto m = mg.model<Real>();
        std::string why;
        const auto so = simulate_script_second_order_gpu(product, m, kPaths, kSeed, why);
        ASSERT_TRUE(so.has_value()) << why;
        for (std::size_t a = 0; a < 2; ++a)
        {
            const double h = so->spot_bumps[a];
            auto up_model = mg.model<aad::Number>(a == 0 ? h : 0.0, a == 1 ? h : 0.0);
            auto down_model = mg.model<aad::Number>(a == 0 ? -h : 0.0, a == 1 ? -h : 0.0);
            const AADSimulResults up = simulate_aad(tape_product, up_model, kPaths, kSeed, first_aad_payoff,
                                                    RngKind::Philox, SamplerKind::Sobol);
            const AADSimulResults down = simulate_aad(tape_product, down_model, kPaths, kSeed, first_aad_payoff,
                                                      RngKind::Philox, SamplerKind::Sobol);
            compare(*so, a, up, down, "Margrabe, Black-Scholes");
        }
    }

    // A hard payoff that compares the spots on several underlyings (#744):
    // Vibrato covers one underlying, so its second order is refused -- unless
    // the caller says its jumps were measured to cost the hard adjoint less
    // than its error (a library product marked `# greeks: unsmoothed`); it is
    // then the bump on the GPU's hard adjoint, the same bits as that route,
    // and the method says what it differentiates.
    TEST_F(GpuMultiAssetLocalVolTest, AHardHimalayasSecondOrderNeedsItsJumpsMeasured)
    {
        const ScriptedProduct<Real> product(library_script("himalaya"), kCtx);
        ASSERT_TRUE(product.analysis().spot_comparison);
        ASSERT_FALSE(product.program().fuzzy);
        auto m = model<Real>(product.n_underlyings());
        std::string why;
        EXPECT_FALSE(simulate_script_second_order(product, *m, kPaths, kSeed, why).has_value());
        EXPECT_FALSE(why.empty());
        why.clear();
        EXPECT_FALSE(simulate_script_second_order_gpu(product, *m, kPaths, kSeed, why).has_value());
        EXPECT_NE(why.find("tick fuzzy"), std::string::npos) << why;

        why.clear();
        const auto so = simulate_script_second_order(product, *m, kPaths, kSeed, why, true);
        ASSERT_TRUE(so.has_value()) << why;
        const auto direct =
            simulate_script_second_order_gpu(product, *m, kPaths, kSeed, why, 1e-2, 2.5e-3, 0, false, true);
        ASSERT_TRUE(direct.has_value()) << why;
        EXPECT_EQ(so->gamma_matrix, direct->gamma_matrix);
        EXPECT_EQ(so->vannas, direct->vannas);
        EXPECT_EQ(so->volgas, direct->volgas);
        ASSERT_EQ(so->spot_labels.size(), 3u);
        EXPECT_NE(so->method.find("hard adjoint"), std::string::npos) << so->method;
    }

    // One asset: the matrix is the existing gamma; and an asset the payoff
    // does not read has no gamma, its cross terms exactly 0, the other's
    // row the one-asset closed form.
    TEST_F(GpuMultiAssetLocalVolTest, SecondOrderOfOneAssetIsTheGamma)
    {
        const ScriptedProduct<Real> call("2027-06-01\n    pays max(spot() - 100, 0)\n", kCtx);
        BlackScholesSimModel<Real> one(100.0, 0.03, 0.01, 0.25);
        std::string why;
        const auto so = simulate_script_second_order_gpu(call, one, 1 << 16, kSeed, why);
        ASSERT_TRUE(so.has_value()) << why;
        ASSERT_EQ(so->spot_labels, std::vector<std::string>{"spot"});
        ASSERT_EQ(so->gamma_matrix.size(), 1u);
        EXPECT_EQ(so->gamma_matrix[0], so->gamma);
        EXPECT_EQ(so->gamma_matrix_std_errors[0], so->gamma_std_error);
        ASSERT_TRUE(so->vanna.has_value());
        EXPECT_EQ(so->vannas.at(0), *so->vanna);
        EXPECT_EQ(so->volgas.at(0), *so->volga);

        const double S = 100.0, K = 100.0, r = 0.03, q = 0.01, vol = 0.25;
        const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot(0) - 100, 0) + 0 * spot(1)\n", kCtx);
        const double T = product.timeline().back();
        const double d1 = (std::log(S / K) + (r - q + 0.5 * vol * vol) * T) / (vol * std::sqrt(T));
        const double gamma = std::exp(-q * T) * normal_pdf(d1) / (S * vol * std::sqrt(T));
        Eigen::MatrixXd corr(2, 2);
        corr << 1.0, 0.5, 0.5, 1.0;
        MultiAssetBSSimModel<Real> two({100.0, 50.0}, r, {q, 0.0}, {vol, 0.2}, corr);
        const auto so2 = simulate_script_second_order_gpu(product, two, 1 << 18, kSeed, why);
        ASSERT_TRUE(so2.has_value()) << why;
        EXPECT_NEAR(so2->gamma_matrix[0], gamma, 4.0 * so2->gamma_matrix_std_errors[0] + 0.01 * gamma);
        EXPECT_EQ(so2->gamma_matrix[1], 0.0);
        EXPECT_EQ(so2->gamma_matrix[2], 0.0);
        EXPECT_EQ(so2->gamma_matrix[3], 0.0);
        EXPECT_EQ(so2->vannas[1], 0.0);
        EXPECT_EQ(so2->volgas[1], 0.0);
    }

    // The bump size (issue #696), a measurement run by hand
    // (--gtest_also_run_disabled_tests): Margrabe's gamma matrix at spot
    // bumps from 0.25 % to 5 %, the bias against the closed form next to
    // the standard error.
    TEST_F(GpuMultiAssetLocalVolTest, DISABLED_SecondOrderBumpSizeOnMargrabe)
    {
        const ScriptedProduct<Real> product(kExchange, kCtx);
        Margrabe mg;
        mg.T = product.timeline().back();
        mg.solve();
        auto m = mg.model<Real>();
        for (const double rel : {0.0025, 0.005, 0.01, 0.02, 0.05})
        {
            std::string why;
            const auto so = simulate_script_second_order_gpu(product, m, 1 << 18, kSeed, why, rel);
            ASSERT_TRUE(so.has_value()) << why;
            std::printf("bump %.2f %%:", rel * 100.0);
            for (int k = 0; k < 4; ++k)
            {
                const double exact = mg.gamma[k / 2][k % 2];
                std::printf("  G%d%d bias %+.2f %% err %.2f %%", k / 2, k % 2,
                            100.0 * (so->gamma_matrix[static_cast<std::size_t>(k)] - exact) / std::abs(exact),
                            100.0 * so->gamma_matrix_std_errors[static_cast<std::size_t>(k)] / std::abs(exact));
            }
            std::printf("  vanna0 bias %+.2f %% err %.2f %%\n", 100.0 * (so->vannas[0] - mg.vanna[0]) / std::abs(mg.vanna[0]),
                        100.0 * so->vanna_std_errors[0] / std::abs(mg.vanna[0]));
        }
    }

    // ---- The library's smoothed multi-asset products (issue #721) ----

    namespace
    {
        /// A library template's `# eps:`: its comparisons' smoothing
        /// half-width, a performance's on several underlyings.
        double template_eps(const std::string &source)
        {
            const auto at = source.find("# eps:");
            return at == std::string::npos ? 0.0 : std::stod(source.substr(at + 6));
        }
    } // namespace

    // The greeks run the Price page makes for altiplano, the worst-of
    // autocall and the worst-of reverse convertible: their comparisons
    // smoothed at the template's width (fuzzy), the terms as data. The tape
    // smoothed the same way is the oracle: the GPU's price and every risk
    // within the maintainer's tolerances on the same Sobol points, and the
    // second order's rows the tape's risks at the bumped spots, differenced
    // (as SecondOrderRowsAreTheTapesBumps for the unsmoothed scripts).
    TEST_F(GpuMultiAssetLocalVolTest, SmoothedLibraryProductsMatchTheTape)
    {
        for (const std::string name : {"altiplano", "worst-of-autocall", "worst-of-reverse-convertible"})
        {
            const std::string source = library_script(name);
            ScriptSettings set;
            set.fuzzy = true;
            set.default_eps = template_eps(source);
            set.terms_as_parameters = true;
            ASSERT_GT(set.default_eps, 0.0) << name << ": no # eps: in its template";
            const ScriptedProduct<Real> product(source, kCtx, set);
            const std::size_t n = product.n_underlyings();
            auto m = model<Real>(n);
            std::string why;
            const auto gpu = simulate_script_aad_gpu(product, *m, kPaths, kSeed, why, SamplerKind::Sobol);
            ASSERT_TRUE(gpu.has_value()) << name << ": " << why;
            const ScriptedProduct<aad::Number> tape_product(source, kCtx, set);
            auto tape_model = model<aad::Number>(n);
            const AADSimulResults tape = simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff,
                                                      RngKind::Philox, SamplerKind::Sobol);
            expect_same(*gpu, tape, name + " smoothed sobol");

            const auto so = simulate_script_second_order_gpu(product, *m, kPaths, kSeed, why);
            ASSERT_TRUE(so.has_value()) << name << ": " << why;
            ASSERT_EQ(so->spot_labels.size(), n) << name;
            ASSERT_EQ(so->gamma_matrix.size(), n * n) << name;
            ASSERT_EQ(so->vannas.size(), n) << name;
            for (std::size_t a = 0; a < n; ++a)
            {
                std::vector<double> shift(n, 0.0);
                shift[a] = so->spot_bumps[a];
                auto up_model = model<aad::Number>(n, 1.0 / 26.0, shift);
                shift[a] = -so->spot_bumps[a];
                auto down_model = model<aad::Number>(n, 1.0 / 26.0, shift);
                const AADSimulResults up = simulate_aad(tape_product, *up_model, kPaths, kSeed, first_aad_payoff,
                                                        RngKind::Philox, SamplerKind::Sobol);
                const AADSimulResults down = simulate_aad(tape_product, *down_model, kPaths, kSeed,
                                                          first_aad_payoff, RngKind::Philox, SamplerKind::Sobol);
                const double h = so->spot_bumps[a];
                double largest = 0.0;
                for (std::size_t k = 0; k < up.risks.size(); ++k)
                    largest = std::max({largest, std::abs(up.risks[k]), std::abs(down.risks[k])});
                ASSERT_EQ(up.risks.size(), so->spot_rows[a].size()) << name;
                double worst = 0.0;
                for (std::size_t k = 0; k < up.risks.size(); ++k)
                {
                    const double rows = (up.risks[k] - down.risks[k]) / (2.0 * h);
                    worst = std::max(worst, std::abs(so->spot_rows[a][k] - rows) * h / std::max(largest, 1e-300));
                    EXPECT_NEAR(so->spot_rows[a][k], rows, test_support::risk_tolerance(largest) / h)
                        << name << " bump " << a << " on " << so->labels[k];
                }
                std::printf("%s smoothed at %g, bump of asset %zu: worst |gpu - tape| * h / largest risk = %.3g\n",
                            name.c_str(), set.default_eps, a, worst);
            }
        }
    }

} // namespace quantModeling
