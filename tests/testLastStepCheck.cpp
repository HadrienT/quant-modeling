// Issue #959: a lastStep*() is the payoff's expectation over the model's last
// step into its date. It has the payoff's price when it is added, or
// multiplied by what is known before the date; multiplied by something that
// moves with the date's spot, it has another price. ScriptedProduct refuses
// those scripts (scripting/visitors/last_step_check.hpp).
//
// Properties checked:
//  - the size of the error on the issue's example, in closed form, against
//    the script written with the payoff itself;
//  - every way the date's spot can reach the expectation is refused, with the
//    date, the function and the payoff to write in the message: a test, a
//    variable, a knock-out (conditioned or as its threshold), a survival, an
//    exercise, a later date;
//  - so is an expectation that enters a function that is not linear;
//  - what the tower property allows is accepted, and has the payoff's price.

#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{
    namespace
    {
        const ValuationContext kCtx{Date::from_iso("2024-06-03")};
        const std::string kFirst = "2024-12-03\n", kLast = "2025-06-03\n";

        /// The message of the refusal, empty when the script is accepted.
        std::string refusal(const std::string &src, const ScriptSettings &settings = {},
                            const std::map<Date, std::vector<double>> &fixings = {})
        {
            try
            {
                ScriptedProduct<Real> product(src, kCtx, settings, fixings);
                return "";
            }
            catch (const InvalidInput &e)
            {
                return e.what();
            }
        }

        SimulationMCResult price(const std::string &src)
        {
            ScriptedProduct<Real> product(src, kCtx);
            BlackScholesSimModel<Real> model(100.0, 0.02, 0.0, 0.2);
            PricingSettings settings;
            settings.mc_paths = 100000;
            settings.mc_seed = 7;
            return simulate<Real>(product, model, settings);
        }
    } // namespace

    TEST(LastStepCheck, ATestOnTheDatesSpotIsRefusedAndSaysWhatToWrite)
    {
        const std::string why = refusal(kLast + "    if spot() < 105 then pays lastStepCall(100) endIf\n");
        EXPECT_NE(why.find("lastStepCall() on 2025-06-03"), std::string::npos) << why;
        EXPECT_NE(why.find("max(spot() - K, 0)"), std::string::npos) << why;

        const std::string put = refusal(kLast + "    if spot() > 80 then pays lastStepPut(100) endIf\n");
        EXPECT_NE(put.find("max(K - spot(), 0)"), std::string::npos) << put;
        const std::string digital = refusal(kLast + "    if spot() < 120 then pays lastStepDigital(100) endIf\n");
        EXPECT_NE(digital.find("if spot() > K then"), std::string::npos) << digital;
    }

    TEST(LastStepCheck, EveryWayTheDatesSpotReachesTheExpectationIsRefused)
    {
        for (const std::string &src : {
                 kLast + "    pays spot() * lastStepCall(100)\n",
                 kLast + "    pays lastStepCall(100) / spot()\n",
                 kLast + "    pays smooth(105 - spot(), 1) * lastStepCall(100)\n",
                 kLast + "    pays vol() * lastStepCall(100)\n",
                 kLast + "    if spot() < 105 then pays 0 else pays lastStepCall(100) endIf\n",
                 // through variables, in either order
                 kLast + "    in = 0\n    if spot() < 105 then in = 1 endIf\n    pays in * lastStepCall(100)\n",
                 kLast + "    in = 0\n    if spot() < 105 then in = 1 endIf\n"
                         "    if in = 1 then pays lastStepCall(100) endIf\n",
                 kLast + "    c = lastStepCall(100)\n    if spot() >= 105 then c = 0 endIf\n    pays c\n",
                 kLast + "    c = 0\n    if spot() < 105 then c = lastStepCall(100) endIf\n    pays c\n",
                 // c + c is another multiple of the expectation than c
                 kLast + "    c = lastStepCall(100)\n    if spot() < 105 then c = c + c endIf\n    pays c\n",
                 kLast + "    if spot() < 105 and 1 = 1 then pays lastStepCall(100) endIf\n",
                 // its sign, or its place in a difference, set by the test
                 kLast + "    c = lastStepCall(100)\n    if spot() < 105 then c = -c endIf\n    pays c\n",
                 kLast + "    p = lastStepDigital(100)\n    if spot() < 105 then p = 1 - p endIf\n    pays p\n",
                 kLast + "    c = lastStepCall(100)\n    d = 0 - c\n"
                         "    if spot() < 105 then e = c else e = d endIf\n    pays e\n",
                 // under two ifs, the outer one on the spot
                 kFirst + "    n = 1\n" + kLast +
                     "    if spot() < 105 then if n = 1 then pays lastStepCall(100) endIf endIf\n",
                 // another underlying of the same date: the two are correlated
                 kLast + "    if spot(1) < 105 then pays lastStepCall(100) endIf\n",
                 // the survival of the date's step, which knows where it ends
                 kLast + "    pays survivalAbove(80) * lastStepCall(100)\n",
                 // an exercise decided on the date's spot
                 kFirst + "    if exercise(spot()) then pays lastStepPut(100) endIf\n" + kLast +
                     "    if exercise(spot()) then pays max(100 - spot(), 0) endIf\n",
                 // a later date's spot, which starts from this one's
                 kFirst + "    c = lastStepCall(100)\n" + kLast + "    if spot() > 100 then pays c endIf\n",
                 // two expectations of one step, or of two steps in a row
                 kLast + "    pays lastStepDigital(100) * lastStepCall(90)\n",
                 kFirst + "    a = lastStepDigital(100)\n" + kLast + "    pays a * lastStepCall(100)\n",
                 // a strike set on the date
                 kLast + "    pays lastStepCall(spot())\n",
                 kLast + "    controlPays spot() * lastStepCall(100)\n    pays max(spot() - 100, 0)\n",
             })
            EXPECT_NE(refusal(src).find("lastStep"), std::string::npos) << src << refusal(src);
    }

    // The model used to refuse the pair when it conditions on the knock-out,
    // and nothing did when the knock-out is its threshold.
    TEST(LastStepCheck, AKnockOutOfTheSameDateIsRefusedConditionedOrNot)
    {
        ScriptSettings thresholds;
        thresholds.knock_outs_as_thresholds = true;
        const std::string same = kLast + "    knockOutAbove(105)\n    pays lastStepCall(100)\n";
        EXPECT_NE(refusal(same).find("knock-out"), std::string::npos);
        EXPECT_NE(refusal(same, thresholds).find("knock-out"), std::string::npos);

        const std::string before = kFirst + "    knockOutAbove(105)\n" + kLast + "    pays lastStepCall(100)\n";
        EXPECT_EQ(refusal(before), "");
        EXPECT_EQ(refusal(before, thresholds), "");
    }

    TEST(LastStepCheck, AFunctionThatIsNotLinearIsRefused)
    {
        for (const char *use : {"pays max(lastStepCall(100) - 5, 0)", "pays 1 / lastStepDigital(100)",
                                "pays sqrt(lastStepCall(100))", "pays lastStepCall(100) ^ 2",
                                "if lastStepDigital(100) > 0.5 then pays 1 endIf",
                                "pays lastStepCall(100 * lastStepDigital(100))"})
            EXPECT_NE(refusal(kLast + "    " + use + "\n").find("can only be added"), std::string::npos) << use;
    }

    TEST(LastStepCheck, WhatIsKnownBeforeTheDateIsAcceptedAndHasThePayoffsPrice)
    {
        const std::string first = kFirst + "    s0 = spot()\n    n = 0\n    if spot() > 95 then n = 1 endIf\n" + kLast;
        for (const auto &[smooth, hard] : std::vector<std::pair<std::string, std::string>>{
                 {"if s0 < 105 then pays lastStepCall(100) endIf", "if s0 < 105 then pays max(spot() - 100, 0) endIf"},
                 {"pays n * lastStepPut(s0) / s0", "pays n * max(s0 - spot(), 0) / s0"},
                 {"c = 0\n    if n = 1 then c = 2 * lastStepCall(s0) endIf\n    pays c - 1",
                  "c = 0\n    if n = 1 then c = 2 * max(spot() - s0, 0) endIf\n    pays c - 1"},
                 // the date's spot beside the expectation, not times it
                 {"if spot() > 110 then pays 3 endIf\n    pays spot() - lastStepCall(100)",
                  "if spot() > 110 then pays 3 endIf\n    pays spot() - max(spot() - 100, 0)"},
                 // an `if` on the spot that leaves the expectation alone (a
                 // running total), or that sets a variable already paid
                 {"c = lastStepCall(100)\n    if spot() > 110 then c = c + 5 endIf\n    pays c",
                  "c = max(spot() - 100, 0)\n    if spot() > 110 then c = c + 5 endIf\n    pays c"},
                 {"c = lastStepCall(100)\n    pays c\n    if spot() > 110 then c = 5\n    pays c endIf",
                  "pays max(spot() - 100, 0)\n    if spot() > 110 then pays 5 endIf"},
                 // a branch never run, a test decided by its constant half
                 {"pays lastStepCall(100)\n    if 1 = 0 then pays spot() * lastStepCall(100) endIf",
                  "pays max(spot() - 100, 0)"},
                 {"if spot() > 105 or 1 = 1 then pays lastStepCall(100) endIf", "pays max(spot() - 100, 0)"},
                 // a test folded to a constant tests nothing
                 {"if spot() > 0 - 1 then pays lastStepCall(100) endIf", "pays max(spot() - 100, 0)"},
             })
        {
            ASSERT_EQ(refusal(first + "    " + smooth + "\n"), "") << smooth;
            const auto a = price(first + "    " + smooth + "\n"), b = price(first + "    " + hard + "\n");
            EXPECT_NEAR(a.npv(), b.npv(), 4.0 * std::hypot(a.std_error(), b.std_error())) << smooth;
        }
    }

    // The check keeps one entry a date: a balance that earns interest, over
    // many dates, takes no longer to follow than another script.
    TEST(LastStepCheck, ABalanceOverManyDatesIsFollowedInNoTime)
    {
        std::string src = "2024-06-04\n    c = 0\n    n = 1\n";
        for (int year = 2025; year < 2031; ++year)
            for (int month = 1; month <= 12; ++month)
                src += std::to_string(year) + (month < 10 ? "-0" : "-") + std::to_string(month) +
                       "-15\n    c = c + lastStepCall(100)\n    c = c + 0.01 * c\n"
                       "    if n = 1 then c = 1.01 * c endIf\n";
        EXPECT_EQ(refusal(src + "2031-06-03\n    pays c\n"), "");
        EXPECT_NE(refusal(src + "2031-06-03\n    pays c * spot()\n"), "");
    }

    // A past date's lastStep*() is the payoff on a known fixing (WP 36).
    TEST(LastStepCheck, APastDateIsNotChecked)
    {
        const std::string src = "2024-03-04\n    c = 0\n    if spot() < 105 then c = lastStepCall(100) endIf\n" + kLast +
                                "    if spot() > 100 then pays c endIf\n";
        EXPECT_EQ(refusal(src, {}, {{Date::from_iso("2024-03-04"), {103.0}}}), "");
    }

    // The size of what went unsaid: under Black-Scholes in one step the
    // refused script multiplied the whole call by the probability of the test.
    TEST(LastStepCheck, TheRefusedScriptsPriceWasFarFromThePayoffs)
    {
        const auto right = price(kLast + "    if spot() < 105 then pays max(spot() - 100, 0) endIf\n");
        const auto call = price(kLast + "    pays lastStepCall(100)\n");
        const auto below = price(kLast + "    if spot() < 105 then pays 1 endIf\n");
        const double wrong = call.npv() * below.npv() / std::exp(-0.02 * kCtx.t(Date::from_iso("2025-06-03")));
        EXPECT_GT(wrong, 5.0 * right.npv());
    }

} // namespace quantModeling
