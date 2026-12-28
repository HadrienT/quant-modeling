// A script's simulation stopped by its caller (#981): ScriptSettings::stop is
// read on every path evaluated on the CPU, whatever the engine.
//
// Properties checked:
//  - a run told to stop ends with SimulationStopped, on one thread and on a
//    pool, on the bytecode and on the tree evaluator: the plain engine, the
//    pilot of an early exercise, the adjoint;
//  - a run never told to stop gives the bits of a run without a stop test;
//  - the test is read at most once per period, whatever the paths;
//  - a stop is no refusal of the inputs: not a std::runtime_error.

#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/utils/stop_poll.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <type_traits>

namespace quantModeling
{
    namespace
    {
        const ValuationContext kCtx{Date::from_iso("2025-06-02")};
        const std::string kAsian = "2025-09-01 2025-12-01 2026-03-02\n    a = a + spot()\n"
                                   "2026-06-01\n    a = a + spot()\n    pays max(a / 4 - 100, 0)\n";
        const std::string kBermudan = "2025-12-01 2026-03-02 2026-06-01\n    if exercise() then\n"
                                      "        pays max(100 - spot(), 0)\n    endIf\n";

        std::shared_ptr<StopPoll> always()
        {
            return std::make_shared<StopPoll>([]
                                              { return true; });
        }

        ScriptSettings with(std::shared_ptr<StopPoll> stop, bool bytecode = true)
        {
            ScriptSettings s;
            s.bytecode = bytecode;
            s.stop = std::move(stop);
            return s;
        }

        PricingSettings paths(int n)
        {
            PricingSettings s;
            s.mc_paths = n;
            s.mc_seed = 5;
            s.mc_sampler = SamplerKind::Sobol;
            return s;
        }

        template <class T>
        BlackScholesSimModel<T> black_scholes()
        {
            return BlackScholesSimModel<T>(T(100.0), T(0.03), T(0.01), T(0.2));
        }
    } // namespace

    TEST(ScriptStop, EveryEngineEndsWhenItsCallerGivesUp)
    {
        for (const bool bytecode : {true, false})
            for (const std::size_t workers : {0, 3})
            {
                ThreadPool pool;
                if (workers > 0)
                    pool.start(workers);
                ThreadPool *const p = workers > 0 ? &pool : nullptr;
                const auto settings = with(always(), bytecode);

                const ScriptedProduct<Real> plain(kAsian, kCtx, settings);
                auto model = black_scholes<Real>();
                EXPECT_THROW(simulate<Real>(plain, model, paths(20000), p), SimulationStopped) << bytecode << workers;

                ScriptedProduct<Real> early(kBermudan, kCtx, with(always(), bytecode));
                auto pilot = black_scholes<Real>();
                EXPECT_THROW(fit_exercise_policy(early, pilot, 20000, 5, {}, p), SimulationStopped)
                    << bytecode << workers;

                const ScriptedProduct<aad::Number> adjoint(kAsian, kCtx, with(always(), bytecode));
                auto on_tape = black_scholes<aad::Number>();
                EXPECT_THROW(simulate_aad(adjoint, on_tape, 20000, 5, first_aad_payoff, RngKind::Philox,
                                          SamplerKind::Sobol, nullptr, p),
                             SimulationStopped)
                    << bytecode << workers;
            }
    }

    // Its pieces run the script outside the engine's usual loop (#747).
    TEST(ScriptStop, APreintegratedRunEndsToo)
    {
        const std::string digital = "2026-06-01\n    pays 100 * lastStepDigital(100)\n";
        ScriptSettings s = with(always());
        s.preintegration = true;
        const ScriptedProduct<Real> product(digital, kCtx, s);
        ASSERT_NE(product.preintegration_plan(), nullptr) << product.preintegration_refusal();
        auto model = black_scholes<Real>();
        EXPECT_THROW(simulate<Real>(product, model, paths(20000)), SimulationStopped);
        const ScriptedProduct<aad::Number> adjoint(digital, kCtx, s);
        auto on_tape = black_scholes<aad::Number>();
        EXPECT_THROW(simulate_aad(adjoint, on_tape, 20000, 5), SimulationStopped);
    }

    TEST(ScriptStop, TheAdjointPricesAsBeforeAfterAStop)
    {
        // The thread's tape is left mid-path by the stop: the next run
        // starts from its beginning.
        const auto run = [](std::shared_ptr<StopPoll> stop)
        {
            const ScriptedProduct<aad::Number> product(kAsian, kCtx, with(std::move(stop)));
            auto model = black_scholes<aad::Number>();
            return simulate_aad(product, model, 5000, 5);
        };
        const AADSimulResults before = run(nullptr);
        EXPECT_THROW(run(always()), SimulationStopped);
        const AADSimulResults after = run(nullptr);
        EXPECT_EQ(before.price, after.price);
        EXPECT_EQ(before.risks, after.risks);
    }

    TEST(ScriptStop, ARunThatIsNotStoppedKeepsItsBits)
    {
        std::atomic<int> readings{0};
        const auto start = std::chrono::steady_clock::now();
        const auto stop = std::make_shared<StopPoll>([&]
                                                     { ++readings; return false; });
        ThreadPool pool;
        pool.start(3);
        for (const bool bytecode : {true, false})
        {
            const ScriptedProduct<Real> a(kAsian, kCtx, with(nullptr, bytecode));
            const ScriptedProduct<Real> b(kAsian, kCtx, with(stop, bytecode));
            auto m1 = black_scholes<Real>(), m2 = black_scholes<Real>();
            const auto ra = simulate<Real>(a, m1, paths(20000), &pool), rb = simulate<Real>(b, m2, paths(20000), &pool);
            EXPECT_EQ(ra.npv(), rb.npv());
            EXPECT_EQ(ra.std_error(), rb.std_error());
        }
        const auto periods = (std::chrono::steady_clock::now() - start) / StopPoll::kPeriod;
        EXPECT_GE(readings.load(), 1);
        EXPECT_LE(readings.load(), periods + 1);
    }

    TEST(ScriptStop, AStopIsNoRefusalOfTheInputs)
    {
        static_assert(!std::is_base_of_v<std::runtime_error, SimulationStopped>);
        static_assert(!std::is_base_of_v<InvalidInput, SimulationStopped>);
    }

} // namespace quantModeling
