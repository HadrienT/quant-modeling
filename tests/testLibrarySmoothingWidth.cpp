// The library's smoothing widths (`# eps:`) under Heston, where the greeks of a
// knock-out product come from a run on its thresholds smoothed at that width
// (pricing_service._knock_out_library): what the width costs the delta, against
// the preintegrated adjoint of the same script (issue #747), unbiased with no
// width (issue #892; WP 26 §5). qm_smoothing_width_sv_bench measures the others.

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "support/library_product.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        AADSimulResults greeks(const std::string &script, const ScriptSettings &set, std::uint64_t seed,
                               ThreadPool &pool)
        {
            const Date start = Date::from_iso("2027-01-04"); // the templates' first event
            const ScriptedProduct<Number> p(script, ValuationContext{start}, set, {{start, {100.0}}});
            // SPY's Heston fit of 2026-12-04 (benchmarks/data), Feller 0.18, at the page's 64 steps a year
            BatesSimModel<Number> m{Number(100.0), Number(0.037), Number(0.011), Number(0.0406), Number(4.03),
                                    Number(0.0539), Number(1.569), Number(-0.746), Number(0.0), Number(0.0),
                                    Number(0.0), 1.0 / 64.0};
            return simulate_aad(p, m, 50000, seed, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol, nullptr,
                                &pool);
        }
    } // namespace

    TEST(LibrarySmoothingWidth, TheDoubleNoTouchsHestonDeltaIsWithinTwoOfItsErrors)
    {
        const std::string script = library_test::template_source("double-no-touch");
        ScriptSettings smoothed, preintegrated;
        smoothed.fuzzy = smoothed.knock_outs_as_thresholds = true;
        smoothed.default_eps = std::stod(script.substr(script.find("# eps: ") + 7)) * 100.0;
        preintegrated.preintegration = true;
        ThreadPool pool;
        pool.start(3);

        double gap = 0.0, variance = 0.0;
        const int seeds = 3;
        for (int k = 1; k <= seeds; ++k)
        {
            const auto page = greeks(script, smoothed, static_cast<std::uint64_t>(k), pool);
            const auto exact = greeks(script, preintegrated, static_cast<std::uint64_t>(k), pool);
            gap += (page.risks[0] - exact.risks[0]) / seeds;
            variance += page.risk_std_errors[0] * page.risk_std_errors[0] / seeds;
        }
        // the error the page displays beside the delta; at 1 % of the level the gap was 3 of them
        EXPECT_LT(std::abs(gap), 2.0 * std::sqrt(variance)) << "gap " << gap;
    }
} // namespace quantModeling
