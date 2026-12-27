// Issue #640: the CRN-bumped variance-parameter risks below Feller (#311) on
// the GPU. The bumped pricings take the request's device; on the GPU they run
// the compiled script's price kernel, which returns the same Sobol replicates
// as the CPU, so the risks must agree with the CPU's and bracket Lewis's
// derivative as the CPU's do (tests/testVarianceRisksCrn.cpp).
#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "../support/heston_lewis_oracle.hpp"
#include "../support/rqmc_tolerance.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        constexpr double kS = 100.0, kK = 100.0, kR = 0.02, kT = 1.0;

        /// 2 kappa theta / xi^2 = 0.42, as tests/testVarianceRisksCrn.cpp.
        const HestonParams kBelowFeller{/*v0=*/0.04, /*kappa=*/1.5, /*theta=*/0.05, /*xi=*/0.6, /*rho=*/-0.7};
        double HestonParams::*const kFields[] = {&HestonParams::v0, &HestonParams::kappa, &HestonParams::theta,
                                                 &HestonParams::xi, &HestonParams::rho};
        const char *const kNames[] = {"v0", "kappa", "theta", "xi", "rho"};

        scripting::ScriptModelSpec spec(const std::string &model)
        {
            scripting::ScriptModelSpec s;
            s.model = model;
            s.spot = kS;
            s.rate = kR;
            s.heston = kBelowFeller;
            s.max_dt = 1.0 / 100;
            if (model == "slv")
            {
                s.K_grid = {50.0, 100.0, 150.0};
                s.T_grid = {0.5, 1.0, 2.0};
                s.leverage_flat.assign(9, 1.0);
            }
            return s;
        }

        PricingSettings sobol(ComputeDevice device)
        {
            PricingSettings s;
            s.mc_paths = 16384;
            s.mc_seed = 1;
            s.mc_sampler = SamplerKind::Sobol;
            s.mc_device = device;
            return s;
        }

        double lewis_derivative(double HestonParams::*f)
        {
            const auto call = [](const HestonParams &h)
            {
                return test_support::HestonLewisOracle{kS, kR, 0.0, kT, h.v0, h.kappa, h.theta, h.xi, h.rho}.call(kK);
            };
            const double x = kBelowFeller.*f;
            const double step = 1e-5 * std::max(std::fabs(x), 0.1);
            HestonParams up = kBelowFeller, dn = kBelowFeller;
            up.*f = x + step;
            dn.*f = x - step;
            return (call(up) - call(dn)) / (2.0 * step);
        }
    } // namespace

    class GpuVarianceRisksCrn : public ::testing::TestWithParam<const char *>
    {
    };

    TEST_P(GpuVarianceRisksCrn, MatchTheCpuAndBracketLewis)
    {
        if (gpu::device_count() == 0)
            GTEST_SKIP() << "no CUDA device";
        const ScriptedProduct<Real> product("2025-06-03\n    pays max(spot() - 100, 0)\n",
                                            ValuationContext{Date::from_iso("2024-06-03")});
        std::string why;
        const auto cpu = variance_parameter_risks_crn(product, spec(GetParam()), sobol(ComputeDevice::Cpu), nullptr, why);
        ASSERT_TRUE(cpu) << why;
        const auto gpu = variance_parameter_risks_crn(product, spec(GetParam()), sobol(ComputeDevice::Gpu), nullptr, why);
        ASSERT_TRUE(gpu) << why;
        EXPECT_EQ(cpu->device, "cpu");
        EXPECT_EQ(gpu->device, "gpu");
        EXPECT_EQ(gpu->pricings, 10);
        for (int i = 0; i < 5; ++i)
        {
            // The CPU/GPU rule (memory: prices within 1e-12): each price
            // within 1e-12 P, so each difference within ~1e-12 P / h, with
            // P ~ 10 here; 1e-9 leaves room for the replicates' own sums.
            EXPECT_NEAR(gpu->values[i], cpu->values[i], 1e-9 * (1.0 + std::fabs(cpu->values[i])))
                << GetParam() << " " << kNames[i];
            EXPECT_NEAR(gpu->std_errors[i], cpu->std_errors[i], 1e-9 * (1.0 + cpu->std_errors[i]))
                << GetParam() << " " << kNames[i];
            // 16 paired Sobol replicates: the t(15) threshold with a
            // Gaussian 4's tail, 5.48 s.e. (#494)
            EXPECT_NEAR(gpu->values[i], lewis_derivative(kFields[i]), test_support::rqmc_z(4.0) * gpu->std_errors[i])
                << GetParam() << " " << kNames[i];
        }
    }

    INSTANTIATE_TEST_SUITE_P(HestonAndUnitLeverageSlv, GpuVarianceRisksCrn, ::testing::Values("heston", "slv"));
} // namespace quantModeling
