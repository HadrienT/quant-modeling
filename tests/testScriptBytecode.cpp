#include "library_exercise.hpp"
#include <gtest/gtest.h>

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_bs_sim_model.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/utils/thread_pool.hpp"

// Lot G2 of blueprint/wp/19-gpu.md: the scripts compiled to bytecode price to
// the same bits as the tree evaluators -- the 42 products of the library
// (api/app/product_library), hard and fuzzy, in double and under AAD.

namespace quantModeling
{
    namespace
    {
        struct LibraryScript
        {
            std::string name;
            std::string source;
        };

        std::vector<LibraryScript> library()
        {
            std::vector<LibraryScript> out;
            for (const auto &entry : std::filesystem::directory_iterator(QM_PRODUCT_LIBRARY_DIR))
            {
                if (entry.path().extension() != ".qms")
                    continue;
                std::ifstream in(entry.path());
                std::stringstream text;
                text << in.rdbuf();
                if (library_script_has_exercise(text.str()))
                    continue;
                out.push_back({entry.path().stem().string(), text.str()});
            }
            std::sort(out.begin(), out.end(), [](const auto &a, const auto &b)
                      { return a.name < b.name; });
            return out;
        }

        const ValuationContext kCtx{Date::from_iso("2026-06-01")};

        template <class T>
        std::unique_ptr<ISimulationModel<T>> model_for(std::size_t n)
        {
            if (n == 1)
                return std::make_unique<BlackScholesSimModel<T>>(T(100.0), T(0.03), T(0.01), T(0.25));
            Eigen::MatrixXd corr = Eigen::MatrixXd::Constant(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(n), 0.5);
            corr.diagonal().setOnes();
            std::vector<T> s0, q, vol;
            for (std::size_t i = 0; i < n; ++i)
            {
                s0.push_back(T(100.0 - 5.0 * static_cast<double>(i)));
                q.push_back(T(0.01));
                vol.push_back(T(0.2 + 0.05 * static_cast<double>(i)));
            }
            return std::make_unique<MultiAssetBSSimModel<T>>(s0, T(0.03), q, vol, corr);
        }

        SimulationMCResult price(const std::string &script, bool fuzzy, bool bytecode, bool smooth_ramp = false)
        {
            ScriptSettings s;
            s.fuzzy = fuzzy;
            s.bytecode = bytecode;
            s.smooth_ramp = smooth_ramp;
            ScriptedProduct<Real> product(script, kCtx, s);
            auto model = model_for<Real>(product.n_underlyings());
            PricingSettings mc;
            mc.mc_paths = 4000;
            mc.mc_seed = 17;
            return simulate<Real>(product, *model, mc);
        }
    } // namespace

    TEST(ScriptBytecode, TheLibraryHasItsFiftyTwoScriptsWithoutExercise)
    {
        EXPECT_EQ(library().size(), 52u);
    }

    TEST(ScriptBytecode, HardPricesAreBitIdenticalToTheTree)
    {
        for (const auto &s : library())
        {
            const auto tree = price(s.source, false, false);
            const auto code = price(s.source, false, true);
            EXPECT_EQ(code.npv(), tree.npv()) << s.name;
            EXPECT_EQ(code.std_error(), tree.std_error()) << s.name;
        }
    }

    TEST(ScriptBytecode, FuzzyPricesAreBitIdenticalToTheTree)
    {
        for (const auto &s : library())
        {
            const auto tree = price(s.source, true, false);
            const auto code = price(s.source, true, true);
            EXPECT_EQ(code.npv(), tree.npv()) << s.name;
            EXPECT_EQ(code.std_error(), tree.std_error()) << s.name;
        }
    }

    // Under AAD the bytecode records the same values: the price to the bit.
    // The risks to the rounding of their accumulation: the bytecode records
    // log(a / b) ^ c and q + log(a / b) ^ c as one node (issue 634; the
    // variance swaps' daily squared log-returns), whose partials are the
    // tree's chained products in another order. Measured: 3e-16 relative.
    TEST(ScriptBytecode, AadPricesAreBitIdenticalAndRisksMatchTheTree)
    {
        for (const auto &s : library())
            for (bool fuzzy : {false, true})
            {
                AADSimulResults r[2];
                for (int b = 0; b < 2; ++b)
                {
                    ScriptSettings settings;
                    settings.fuzzy = fuzzy;
                    settings.bytecode = (b == 1);
                    ScriptedProduct<aad::Number> product(s.source, kCtx, settings);
                    auto model = model_for<aad::Number>(product.n_underlyings());
                    r[b] = simulate_aad(product, *model, 256, 23);
                }
                EXPECT_EQ(r[1].price, r[0].price) << s.name << (fuzzy ? " fuzzy" : "");
                ASSERT_EQ(r[1].risks.size(), r[0].risks.size()) << s.name;
                for (std::size_t i = 0; i < r[0].risks.size(); ++i)
                    EXPECT_NEAR(r[1].risks[i], r[0].risks[i], 1e-13 * std::max(1.0, std::abs(r[0].risks[i])))
                        << s.name << (fuzzy ? " fuzzy " : " ") << r[0].risk_labels[i];
            }
    }

    // The compiled program is flat and bounded: what a GPU thread needs.
    TEST(ScriptBytecode, ProgramShape)
    {
        for (const auto &s : library())
        {
            ScriptedProduct<Real> product(s.source, kCtx, ScriptSettings{});
            const scripting::Program &p = product.program();
            ASSERT_EQ(p.n_events(), product.timeline().size()) << s.name;
            EXPECT_GT(p.code.size(), 0u) << s.name;
            EXPECT_LE(p.max_stack, 64) << s.name;
        }
    }

    // The C1 ramp (ScriptSettings::smooth_ramp, WP 27 §8 rung 2): the same
    // bits from the tree and from the bytecode, and another price than the
    // linear ramp's where a script has a smoothed condition.
    TEST(ScriptBytecode, SmoothRampPricesAreBitIdenticalToTheTree)
    {
        int moved = 0;
        for (const auto &s : library())
        {
            const auto tree = price(s.source, true, false, true);
            const auto code = price(s.source, true, true, true);
            EXPECT_EQ(code.npv(), tree.npv()) << s.name;
            EXPECT_EQ(code.std_error(), tree.std_error()) << s.name;
            moved += code.npv() != price(s.source, true, true, false).npv();
        }
        EXPECT_GT(moved, 5);
    }

    // Issue #422: a past fixing (`k = spot()` on a past date, replayed
    // once at construction) seeds a variable every path starts from. Under
    // AAD its value is a constant: the adjoint of k must reach no parameter,
    // and the risks are the same bits on one thread or four. The replayed
    // Numbers used to be the construction's tape nodes, which the run's
    // rewind hands to the model's parameters: k's adjoint landed on one of
    // them (here the spot), and with several threads the workers wrote into
    // the main thread's tape.
    TEST(ScriptBytecode, APastFixingIsAConstantUnderAad)
    {
        const double S0 = 100.0, K = 90.0, r = 0.03, q = 0.01, v = 0.25;
        const std::string src = "2026-01-05\n    k = spot()\n2027-06-01\n    pays max(spot() - k, 0)\n";
        const std::map<Date, std::vector<double>> fixings{{Date::from_iso("2026-01-05"), {K}}};
        for (bool bytecode : {false, true})
        {
            AADSimulResults r1, r4;
            double T = 0.0;
            for (int threads : {1, 4})
            {
                ScriptSettings settings;
                settings.bytecode = bytecode;
                ScriptedProduct<aad::Number> product(src, kCtx, settings, fixings);
                T = product.timeline().back();
                auto model = model_for<aad::Number>(1); // S0, r, q, v above
                ThreadPool pool;
                if (threads > 1)
                    pool.start(static_cast<std::size_t>(threads - 1));
                (threads == 1 ? r1 : r4) =
                    simulate_aad(product, *model, 1 << 14, 5, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol,
                                 nullptr, threads > 1 ? &pool : nullptr);
            }
            const std::string what = bytecode ? "bytecode" : "tree";
            ASSERT_EQ(r1.risk_labels.front(), "spot") << what;
            const double d1 = (std::log(S0 / K) + (r - q + 0.5 * v * v) * T) / (v * std::sqrt(T));
            const double delta = std::exp(-q * T) * 0.5 * std::erfc(-d1 / std::sqrt(2.0));
            EXPECT_NEAR(r1.risks[0], delta, 4.0 * r1.risk_std_errors[0] + 1e-3) << what;
            ASSERT_EQ(r1.risks.size(), r4.risks.size()) << what;
            EXPECT_EQ(r1.price, r4.price) << what;
            for (std::size_t i = 0; i < r1.risks.size(); ++i)
                EXPECT_EQ(r1.risks[i], r4.risks[i]) << what << " " << r1.risk_labels[i];
        }
    }

} // namespace quantModeling
