#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/scripting/cuda_codegen.hpp"
#include "quantModeling/scripting/ir_path.hpp"
#include "quantModeling/utils/philox.hpp"
#include "support/hhw_cases.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

// Heston-Hull-White in the IR (issue #751): the step and the dates the GPU's
// kernels are generated from, run on the host against the CPU model
// (HestonHullWhiteSimModel) path by path on the same draws.

namespace quantModeling
{
    namespace
    {
        namespace ir = scripting::ir;
        using namespace test_support::hhw;

        struct Case
        {
            ScriptedProduct<Real> product;
            std::unique_ptr<ISimulationModel<Real>> model;
            DeviceModel dm;
            std::vector<std::vector<Time>> mats;
            Case(const std::string &script, const scripting::ScriptModelSpec &spec)
                : product(script, ValuationContext{kToday}), model(scripting::make_script_model<Real>(spec))
            {
                model->init(product.timeline(), product.defline());
                EXPECT_TRUE(model->describe_device(dm));
                for (const SampleDef &d : product.defline())
                    mats.push_back(d.discount_mats);
            }
        };

        double relative(double a, double b)
        {
            return std::abs(a - b) / std::max(1.0, std::abs(b));
        }
    } // namespace

    TEST(HestonHullWhiteIr, APathIsTheCpuModels)
    {
        constexpr std::uint64_t kPaths = 4000;
        for (const Market &market : markets())
            for (const Product &p : products())
            {
                SCOPED_TRACE(market.name + ", " + p.name);
                Case c(p.script, market.spec);
                const ir::PathProgram program = ir::path_program(c.product.ir(), c.dm.kind, 1, false, false, true);
                const ir::PathData data =
                    ir::path_data(program.layout, c.dm, c.product.ir(), c.mats, c.product.baseline());
                ir::PathScratch scratch(program);
                Scenario<Real> path;
                allocate_scenario(path, c.product.defline(), 1);
                std::vector<double> z(c.model->sim_dim());
                std::vector<Real> pay;
                double worst = 0.0, deflated = 0.0, sum = 0.0;
                for (std::uint64_t i = 0; i < kPaths; ++i)
                {
                    PhiloxGaussianSource source(11);
                    source.set_path(i);
                    for (double &x : z)
                        x = source.next();
                    c.model->generate_path(z, path);
                    c.product.payoffs(path, pay);
                    mc::PathDraws draws;
                    draws.seed = 11;
                    draws.stride = c.dm.stride;
                    draws.begin(i);
                    const double got =
                        ir::run_path(program, data, c.dm, c.product.ir(), draws, 1.0, scratch);
                    worst = std::max(worst, relative(got, pay.front()));
                    sum += pay.front();
                    // the kernels' spot control: state slot 0 over the row's first number
                    const std::size_t e = path.size() - 1;
                    const double row0 = data.event_rows[e * static_cast<std::size_t>(program.layout.event_cols)];
                    deflated = std::max(deflated, relative(scratch.state[0] / row0,
                                                           path[e].spots[0] / path[e].numeraire));
                }
                EXPECT_LT(worst, 1e-11);
                EXPECT_LT(deflated, 1e-12);
                EXPECT_GT(sum, 0.0);
            }
    }

    // Where the spot's loading on the rate's noise is at its cap, its own
    // noise has no variance left. The root of what rounding leaves there was
    // 1e-8 of the loading, which put 1e-10 between the CPU's price and the
    // card's (issue #751).
    TEST(HestonHullWhiteIr, AtTheLoadingsCapTheSpotsOwnNoiseIsOut)
    {
        const auto all = markets();
        const auto market = std::find_if(all.begin(), all.end(), [](const Market &m)
                                         { return m.name == "variance started at zero"; });
        ASSERT_NE(market, all.end());
        const ScriptedProduct<Real> product((kToday + 90).to_iso() + "\n    pays spot()\n", ValuationContext{kToday});
        auto model = scripting::make_script_model<Real>(market->spec);
        model->init(product.timeline(), product.defline());
        ASSERT_EQ(model->sim_dim(), 5u); // one step, from V = 0: past the cap whatever V' > 0
        Scenario<Real> path(1);
        for (int i = 1; i < 200; ++i)
        {
            std::vector<double> z{0.02 * i, 0.3, -2.0, 0.1, 0.2};
            model->generate_path(z, path);
            const double spot = path[0].spots[0];
            z[2] = 2.0;
            model->generate_path(z, path);
            EXPECT_EQ(path[0].spots[0], spot) << i;
        }
    }

    // The markets reach what they are there for: both sides of the coupling
    // table's jump, its closed form past the last node. (The loading's cap
    // binds under "variance started at zero" only: without it that market
    // fails APathIsTheCpuModels.)
    TEST(HestonHullWhiteIr, TheMarketsReachEveryBranch)
    {
        using C = DeviceModel::HhwStep;
        bool jump = false, past = false, flat = false;
        for (const Market &m : markets())
        {
            Case c(products().front().script, m.spec);
            const Real *row = c.dm.hhw.steps.data();
            jump = jump || row[C::JumpCell] >= 0.0;
            past = past || std::sqrt(m.spec.heston.v0) * row[C::InvScale] > detail::HhwCouplingTable::kSMax;
            flat = flat || row[C::InvScale] == 0.0;
        }
        EXPECT_TRUE(jump);
        EXPECT_TRUE(past);
        EXPECT_TRUE(flat);
    }

    // One kernel serves every market: the source holds none of its numbers.
    TEST(HestonHullWhiteIr, TheKernelDoesNotDependOnTheMarket)
    {
        std::string first;
        for (const Market &m : markets())
        {
            Case c(products()[2].script, m.spec);
            const scripting::CudaSource src = scripting::cuda_path_source(
                c.product.ir(), static_cast<int>(c.dm.kind), 1, scripting::PathKernel::Price, true, false, false, false, 0);
            ASSERT_FALSE(src.source.empty()) << src.why;
            if (first.empty())
                first = src.source;
            EXPECT_EQ(src.source, first) << m.name;
        }
    }

    TEST(HestonHullWhiteIr, RisksAndKnockOutsAreRefused)
    {
        Case c(products().front().script, markets().front().spec);
        EXPECT_THROW(ir::path_program(c.product.ir(), c.dm.kind, 1, true), InvalidInput);
        std::string why;
        EXPECT_FALSE(simulate_script_aad_ir(c.product, *c.model, 64, 1, why).has_value());
        EXPECT_NE(why.find("prices only"), std::string::npos) << why;
        // Declined with a reason, not thrown: a digital's second order.
        const ScriptedProduct<Real> digital("2025-06-02\n    if spot() > 100 then\n        pays 1\n    endIf\n",
                                            ValuationContext{kToday});
        why.clear();
        EXPECT_FALSE(simulate_script_second_order_vibrato(digital, *c.model, 64, 1, why).has_value());
        EXPECT_FALSE(why.empty());
        why.clear();
        EXPECT_FALSE(simulate_script_second_order(digital, *c.model, 64, 1, why).has_value());
        EXPECT_FALSE(why.empty());
        const ScriptedProduct<Real> barrier("2025-06-02\n    alive = 1\n    knockOutAbove(120)\n    pays 1\n",
                                            ValuationContext{kToday});
        EXPECT_FALSE(ir::path_program_unsupported(barrier.ir(), c.dm.kind, 1).empty());
    }
} // namespace quantModeling
