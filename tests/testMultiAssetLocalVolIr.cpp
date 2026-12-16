#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"
#include "quantModeling/scripting/ir_path.hpp"

#include "multi_asset_lv_fixtures.hpp"

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// Local vol on several underlyings in the script IR (issue #644): the IR's
// step is MultiAssetLocalVolSimModel::generate_path -- the draws mixed by
// the correlation factor's full rows, then mc::local_vol_step on each
// asset's own grid -- so the IR's CPU adjoint (simulate_script_aad_ir) gives
// the CPU tape's price and risks, every point of every grid included. The
// tape stays the oracle; the GPU's kernels are generated from the same IR
// (tests/gpu/testGpuMultiAssetLocalVol.cpp).

namespace quantModeling
{
    namespace
    {
        using multi_lv::library_script;
        using multi_lv::model;
        const ValuationContext kCtx = multi_lv::kCtx;

        void expect_rows_near(const std::vector<Real> &got, const std::vector<Real> &want, double rel,
                              const std::string &what)
        {
            ASSERT_EQ(got.size(), want.size()) << what;
            double scale = 1.0;
            for (Real r : want)
                scale = std::max(scale, std::abs(r));
            double worst = 0.0;
            for (std::size_t i = 0; i < want.size(); ++i)
            {
                worst = std::max(worst, std::abs(got[i] - want[i]) / scale);
                EXPECT_NEAR(got[i], want[i], rel * scale) << what << " risk " << i;
            }
            std::printf("%s: worst difference %.3g of the largest\n", what.c_str(), worst);
        }

        constexpr std::size_t kPaths = 512; // a multiple of the batches of 64
        constexpr std::uint64_t kSeed = 7;
    } // namespace

    // The device description: one grid per asset in order, the factor's
    // full rows, every step drawing the n gaussians.
    TEST(MultiAssetLocalVolIr, DescribesEveryGridAndTheFactor)
    {
        auto m = model<Real>(3);
        const ScriptedProduct<Real> product("2027-06-01\n    pays spot(0) + spot(1) + spot(2)\n", kCtx);
        m->init(product.timeline(), product.defline());
        DeviceModel dm;
        ASSERT_TRUE(m->describe_device(dm));
        EXPECT_EQ(dm.kind, DeviceModel::Kind::LocalVol);
        EXPECT_EQ(dm.n_assets, 3);
        EXPECT_EQ(dm.n_grids(), 3);
        EXPECT_EQ(dm.factors, 3);
        EXPECT_EQ(dm.stride, 3);
        EXPECT_EQ(dm.chol.size(), 9u);
        std::size_t values = 0, strikes = 0;
        for (int a = 0; a < 3; ++a)
        {
            EXPECT_EQ(dm.nK_of(a), 6 + 2 * a);
            EXPECT_EQ(dm.nT_of(a), 4 + a);
            values += static_cast<std::size_t>(dm.nK_of(a) * dm.nT_of(a));
            strikes += static_cast<std::size_t>(dm.nK_of(a));
        }
        EXPECT_EQ(dm.grid.size(), values);
        EXPECT_EQ(dm.K.size(), strikes);
        EXPECT_EQ(dm.t, m->sim_timeline());
        // The tape's model has no device description (AAD numbers).
        auto tape = model<aad::Number>(3);
        tape->init(product.timeline(), product.defline());
        DeviceModel none;
        EXPECT_FALSE(tape->describe_device(none));
    }

    // The engine's CPU entry point from the IR gives the tape's price and
    // every risk (the rate, the spots, the dividends, each grid's points)
    // on the library's multi-asset scripts. Measured on these three
    // (2026-12-16, 512 Philox paths): the prices agree to the bit, the risks
    // within 1.6e-15 of the largest and their errors within 4.7e-14, the
    // rounding of the tape's accumulation against the IR's; asserted at the
    // maintainer's CPU/GPU tolerances, 1e-12 and 1e-10 (1e-9 the errors).
    TEST(MultiAssetLocalVolIr, AdjointIsTheTapesOnTheLibrary)
    {
        for (const std::string name : {"himalaya", "worst-of-call", "dispersion-swap"})
        {
            const std::string source = library_script(name);
            ASSERT_FALSE(source.empty()) << name;
            const ScriptedProduct<Real> product(source, kCtx);
            auto m = model<Real>(product.n_underlyings());
            std::string why;
            const auto ir = simulate_script_aad_ir(product, *m, kPaths, kSeed, why);
            ASSERT_TRUE(ir.has_value()) << name << ": " << why;

            const ScriptedProduct<aad::Number> tape_product(source, kCtx);
            auto tape_model = model<aad::Number>(tape_product.n_underlyings());
            const AADSimulResults tape =
                simulate_aad(tape_product, *tape_model, kPaths, kSeed, first_aad_payoff, RngKind::Philox);
            EXPECT_EQ(ir->risk_labels, tape.risk_labels) << name;
            EXPECT_NEAR(ir->price, tape.price, 1e-12 * std::max(1.0, std::abs(tape.price))) << name;
            std::printf("%s: price %.17g (IR) %.17g (tape)\n", name.c_str(), ir->price, tape.price);
            expect_rows_near(ir->risks, tape.risks, 1e-10, name);
            expect_rows_near(ir->risk_std_errors, tape.risk_std_errors, 1e-9, name + " errors");
        }
    }

    // A payoff on asset 1 alone: the other assets' spots, dividends and
    // grids do not move it, whatever the correlation (asset 1's path reads
    // their draws, not their spots) -- exact zeros, as on the tape.
    TEST(MultiAssetLocalVolIr, OtherAssetsGridsHaveNoRisk)
    {
        const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot(1) - 80, 0)\n", kCtx);
        auto m = model<Real>(3);
        std::string why;
        const auto ir = simulate_script_aad_ir(product, *m, kPaths, kSeed, why);
        ASSERT_TRUE(ir.has_value()) << why;
        double own = 0.0;
        for (std::size_t i = 0; i < ir->risks.size(); ++i)
        {
            const std::string &label = ir->risk_labels[i];
            const bool asset1 = label == "spot[1]" || label == "div[1]" || label.rfind("lvol[1:", 0) == 0;
            if (label == "rate" || asset1)
            {
                if (label.rfind("lvol[1:", 0) == 0)
                    own += std::abs(ir->risks[i]);
                continue;
            }
            EXPECT_EQ(ir->risks[i], 0.0) << label;
        }
        EXPECT_GT(own, 1.0); // asset 1's own vegas are there
    }

    // The sum of an asset's grid risks is the derivative of the price in a
    // parallel shift of that asset's surface: central differences on the
    // same paths, of a payoff smooth in the spots. The difference's error
    // is O(h^2) plus the rounding of a 1e-5 bump: measured 4.2e-8, 2.7e-10
    // and 2.1e-10 relative on the three assets (2026-12-16); asserted at
    // 1e-6.
    TEST(MultiAssetLocalVolIr, GridRisksSumToTheParallelShift)
    {
        const ScriptedProduct<Real> product("2027-06-01\n    pays spot(0) * spot(1) / spot(2)\n", kCtx);
        const std::size_t n = 3;
        auto base = model<Real>(n);
        std::string why;
        const auto ir = simulate_script_aad_ir(product, *base, kPaths, kSeed, why);
        ASSERT_TRUE(ir.has_value()) << why;
        const double h = 1e-5;
        for (std::size_t a = 0; a < n; ++a)
        {
            double vega = 0.0;
            const std::string prefix = "lvol[" + std::to_string(a) + ":";
            for (std::size_t i = 0; i < ir->risks.size(); ++i)
                if (ir->risk_labels[i].rfind(prefix, 0) == 0)
                    vega += ir->risks[i];
            const auto shifted = [&](double by)
            {
                auto m = model<Real>(n);
                const std::vector<std::string> &labels = m->parameter_labels();
                for (std::size_t i = 0; i < labels.size(); ++i)
                    if (labels[i].rfind(prefix, 0) == 0)
                        *m->parameters()[i] += by;
                std::string w;
                return simulate_script_aad_ir(product, *m, kPaths, kSeed, w)->price;
            };
            const double fd = (shifted(h) - shifted(-h)) / (2.0 * h);
            std::printf("asset %zu: grid risks %.17g, central difference %.17g (%.3g relative)\n", a, vega, fd,
                        std::abs(vega - fd) / std::max(1.0, std::abs(fd)));
            EXPECT_NEAR(vega, fd, 1e-6 * std::max(1.0, std::abs(fd))) << "asset " << a;
        }
    }

    // The IR covers no knock-out, bridge survival or forward curve on several
    // assets, and says so rather than mis-stepping.
    TEST(MultiAssetLocalVolIr, PathProgramRefusesWhatItDoesNotStep)
    {
        EXPECT_EQ(scripting::ir::path_program_unsupported(DeviceModel::Kind::LocalVol, 3), "");
        EXPECT_NE(scripting::ir::path_program_unsupported(DeviceModel::Kind::Heston, 2), "");
        const ScriptedProduct<Real> product("2027-06-01\n    pays spot(0) + spot(1)\n", kCtx);
        EXPECT_THROW(scripting::ir::path_layout(DeviceModel::Kind::LocalVol, 2, product.ir(), true, false, true),
                     InvalidInput); // a conditioned coarse path
        EXPECT_THROW(scripting::ir::path_layout(DeviceModel::Kind::LocalVol, 2, product.ir(), false, false, false,
                                                false, true),
                     InvalidInput); // a forward curve
    }

} // namespace quantModeling
