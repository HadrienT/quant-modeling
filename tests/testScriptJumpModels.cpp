#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/jump_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

// Scripts under the models with jumps (blueprint/wp/43-jumps.md): the
// simulation and the calibration price the same law.

namespace quantModeling
{
    namespace
    {
        constexpr double kSpot = 100.0, kRate = 0.03, kDiv = 0.01;
        const Date kToday = Date::from_iso("2026-06-01");
        const std::string kLast = "2027-06-01"; // one year

        struct Case
        {
            JumpModel model;
            std::vector<Real> params; ///< jump_parameter_names order
            scripting::ScriptModelSpec spec;
        };

        std::vector<Case> cases()
        {
            scripting::ScriptModelSpec s;
            s.spot = kSpot;
            s.rate = kRate;
            s.dividend = kDiv;
            s.max_dt = 1.0 / 64.0;
            s.variance_scheme = mc::VarianceScheme::QE;
            s.jumps = LogNormalJumps{0.8, -0.12, 0.1};
            std::vector<Case> out;
            s.model = "bates";
            s.heston = HestonParams{0.03, 2.0, 0.04, 0.5, -0.6};
            out.push_back({JumpModel::Bates, {0.03, 2.0, 0.04, 0.5, -0.6, 0.8, -0.12, 0.1}, s});
            s.model = "merton";
            s.vol = 0.15;
            out.push_back({JumpModel::Merton, {0.15, 0.8, -0.12, 0.1}, s});
            s.model = "kou";
            s.kou_prob_up = 0.3;
            s.kou_eta_up = 20.0;
            s.kou_eta_down = 8.0;
            out.push_back({JumpModel::Kou, {0.15, 0.8, 0.3, 20.0, 8.0}, s});
            return out;
        }

        SimulationMCResult price(const std::string &payoff, const scripting::ScriptModelSpec &spec)
        {
            const ScriptedProduct<Real> product(kLast + "\n    pays " + payoff + "\n", ValuationContext{kToday});
            const auto model = scripting::make_script_model<Real>(spec);
            PricingSettings settings;
            settings.mc_paths = 200000;
            settings.mc_seed = 7;
            return simulate<Real>(product, *model, settings);
        }
    } // namespace

    TEST(ScriptJumpModels, VanillasAndDigitalsMatchTheCharacteristicFunction)
    {
        const Real df = std::exp(-kRate), F = kSpot * std::exp(kRate - kDiv);
        for (const Case &c : cases())
        {
            const SimulationMCResult put = price("max(90 - spot(), 0)", c.spec);
            EXPECT_NEAR(put.npv(), jump_cos_prices(c.model, c.params, F, {90.0}, 1.0, df, false).front(),
                        4.0 * put.std_error())
                << c.spec.model;
            // lastStepDigital is the simulated spot's own threshold here.
            const SimulationMCResult digital = price("lastStepDigital(95)", c.spec);
            const std::vector<Real> calls = jump_cos_prices(c.model, c.params, F, {94.99, 95.01}, 1.0, df, true);
            EXPECT_NEAR(digital.npv(), (calls[0] - calls[1]) / 0.02, 4.0 * digital.std_error()) << c.spec.model;
        }
    }

    TEST(ScriptJumpModels, AKnockOutCannotConditionAStepWithJumps)
    {
        for (const Case &c : cases())
        {
            const ScriptedProduct<Real> product(kLast + "\n    knockOutAbove(150)\n    pays 1\n",
                                                ValuationContext{kToday});
            const auto model = scripting::make_script_model<Real>(c.spec);
            EXPECT_THROW(simulate<Real>(product, *model, PricingSettings{}), InvalidInput) << c.spec.model;
        }
    }

    TEST(ScriptJumpModels, AMissingDiffusionVolIsAnError)
    {
        scripting::ScriptModelSpec s = cases()[1].spec;
        s.vol = 0.0;
        EXPECT_THROW(scripting::make_script_model<Real>(s), InvalidInput);
    }
} // namespace quantModeling
