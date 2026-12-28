#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/model_advice.hpp"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using scripting::Advice;
        using scripting::advise;
        using scripting::ModelKind;
        using scripting::ScriptAnalysis;

        ScriptAnalysis analyze(const std::string &src)
        {
            const ValuationContext ctx{Date::from_iso("2024-06-03")};
            return ScriptedProduct<Real>(src, ctx).analysis();
        }

        bool has(const std::vector<Advice> &v, const std::string &code)
        {
            return std::any_of(v.begin(), v.end(),
                               [&](const Advice &a)
                               { return a.code == code; });
        }

        const std::string vanilla = "2025-06-03\n    pays max(spot() - 100, 0)\n";
        const std::string linear_forward = "2025-06-03\n    pays spot() - 100\n";
        const std::string digital =
            "2025-06-03\n    if spot() > 100 then pays 1 endIf\n";
        const std::string knock_in =
            "2024-12-03\n    if spot() < 70 then ki = 1 endIf\n"
            "2025-06-03\n"
            "    if ki = 1 and spot() < 100 then pays spot()\n"
            "    else pays 100 endIf\n";
        const std::string asian =
            "2024-12-03\n    acc = spot()\n"
            "2025-06-03\n    acc = acc + spot()\n    pays max(acc / 2 - 100, 0)\n";
        const std::string forward_start =
            "2024-12-03\n    k = spot()\n"
            "2025-06-03\n    pays max(spot() - k, 0)\n";
        const std::string no_spot_at_all =
            "2024-12-03\n    c = 0\n"
            "2025-06-03\n    c = c + 25\n    pays 1000 + c\n";
    } // namespace

    // ── what the script's price depends on ──────────────────────────────────

    TEST(ScriptAnalysis, VanillaIsNonlinearButNeitherThresholdNorPathDependent)
    {
        const ScriptAnalysis a = analyze(vanilla);
        EXPECT_TRUE(a.nonlinear_in_spot);
        EXPECT_FALSE(a.spot_threshold_test);
        EXPECT_FALSE(a.path_dependent);
    }

    TEST(ScriptAnalysis, ALinearPayoffDependsOnNoSmileAtAll)
    {
        const ScriptAnalysis a = analyze(linear_forward);
        EXPECT_FALSE(a.nonlinear_in_spot);
        EXPECT_FALSE(a.spot_threshold_test);
        EXPECT_FALSE(a.path_dependent);
    }

    TEST(ScriptAnalysis, ADigitalIsAThresholdTest)
    {
        const ScriptAnalysis a = analyze(digital);
        EXPECT_TRUE(a.nonlinear_in_spot);
        EXPECT_TRUE(a.spot_threshold_test);
        EXPECT_FALSE(a.path_dependent);
    }

    TEST(ScriptAnalysis, AKnockInFlagCarriesThePathEvenThoughItIsAssignedAConstant)
    {
        // `ki = 1` never mentions spot, but it is assigned under a
        // spot-derived condition: that is exactly how the flag records the
        // path, so it must count as spot-derived and carried across events.
        const ScriptAnalysis a = analyze(knock_in);
        EXPECT_TRUE(a.spot_threshold_test);
        EXPECT_TRUE(a.path_dependent);
    }

    TEST(ScriptAnalysis, ARunningSumIsPathDependent)
    {
        const ScriptAnalysis a = analyze(asian);
        EXPECT_TRUE(a.path_dependent);
        EXPECT_TRUE(a.nonlinear_in_spot);
    }

    TEST(ScriptAnalysis, AReferenceLevelFixedEarlierIsPathDependent)
    {
        EXPECT_TRUE(analyze(forward_start).path_dependent);
    }

    // ── past events are known fixings, not path state ───────────────────────

    namespace
    {
        // The forward start valued once its strike date has passed (on it,
        // or later): the strike is a known close.
        ScriptAnalysis analyze_seasoned(const std::string &src, const std::string &valuation,
                                        const std::map<Date, std::vector<double>> &fixings)
        {
            const ValuationContext ctx{Date::from_iso(valuation)};
            return ScriptedProduct<Real>(src, ctx, {}, fixings).analysis();
        }
        const std::map<Date, std::vector<double>> strike_fixed{
            {Date::from_iso("2024-12-03"), {100.0}}};
    } // namespace

    TEST(ScriptAnalysis, AReferenceLevelAlreadyFixedIsAConstantNotPathDependence)
    {
        // Struck on the valuation date (how the Pricing page starts a library
        // product) or before it: a European on a known strike.
        for (const char *valuation : {"2024-12-03", "2025-01-15"})
        {
            const ScriptAnalysis a = analyze_seasoned(forward_start, valuation, strike_fixed);
            EXPECT_FALSE(a.path_dependent) << valuation;
            EXPECT_TRUE(a.nonlinear_in_spot) << valuation;
        }
    }

    TEST(ScriptAnalysis, ARunningQuantityStillAccumulatingStaysPathDependent)
    {
        // The average's first fixing is known, but it still accumulates over
        // two future dates: the joint law of those dates matters.
        const std::string asian3 = "2024-12-03\n    acc = spot()\n"
                                   "2025-03-03\n    acc = acc + spot()\n"
                                   "2025-06-03\n    acc = acc + spot()\n"
                                   "    pays max(acc / 3 - 100, 0)\n";
        EXPECT_TRUE(analyze_seasoned(asian3, "2024-12-03", strike_fixed).path_dependent);
    }

    TEST(ScriptAnalysis, OneFutureDateLeftOnAKnownStateIsNotPathDependent)
    {
        // The knock-in observation is past: what remains is a European whose
        // payoff the known flag selects.
        const ScriptAnalysis a = analyze_seasoned(knock_in, "2024-12-03", strike_fixed);
        EXPECT_FALSE(a.path_dependent);
        EXPECT_TRUE(a.spot_threshold_test);
    }

    TEST(ScriptAnalysis, QuantitiesNotDerivedFromSpotAreNotPathDependence)
    {
        // A coupon counter carried across events, no spot anywhere.
        const ScriptAnalysis a = analyze(no_spot_at_all);
        EXPECT_FALSE(a.path_dependent);
        EXPECT_FALSE(a.nonlinear_in_spot);
    }

    TEST(ScriptAnalysis, ReadingAVariableInTheEventThatAssignsItIsNotPathDependence)
    {
        const ScriptAnalysis a = analyze(
            "2025-06-03\n    x = spot()\n    pays max(x - 100, 0)\n");
        EXPECT_FALSE(a.path_dependent);
        EXPECT_TRUE(a.nonlinear_in_spot);
    }

    TEST(ScriptAnalysis, ReportsTheNumberOfUnderlyingsTheScriptReads)
    {
        EXPECT_EQ(analyze(vanilla).n_underlyings, 1u);
        EXPECT_EQ(analyze("2025-06-03\n    pays max(spot(1) - 100, 0)\n")
                      .n_underlyings,
                  2u);
    }

    // ── a flag a fuzzy `if` resets inside its own test (#752) ───────────────

    namespace
    {
        /// The names of ScriptAnalysis::fuzzy_self_referencing_flags.
        std::vector<std::string> self_referencing(const std::string &src)
        {
            const ValuationContext ctx{Date::from_iso("2024-06-03")};
            const ScriptedProduct<Real> product(src, ctx);
            std::vector<std::string> names;
            for (std::size_t slot : product.analysis().fuzzy_self_referencing_flags)
                names.push_back(product.variable_names().at(slot));
            return names;
        }

        using Names = std::vector<std::string>;
    } // namespace

    TEST(ScriptAnalysis, AFlagResetInTheIfThatTestsItIsFound)
    {
        // The athena's writing before #743: smoothed, `alive = 1` reads
        // alive, the `and` takes min(alive, d) and the reset removes
        // min(alive, d) * alive instead of d * alive -- a first-order bias.
        EXPECT_EQ(self_referencing("2024-07-01\n    alive = 1\n"
                                   "2024-12-03  2025-06-03\n"
                                   "    if alive = 1 and spot() >= 100 then\n"
                                   "        pays 105\n"
                                   "        alive = 0\n"
                                   "    endIf\n"
                                   "2025-12-03\n"
                                   "    if alive = 1 then pays spot() endIf\n"),
                  Names{"alive"});
    }

    TEST(ScriptAnalysis, AFlagResetByANestedIfIsFound)
    {
        // Tested by the outer `if`, reset by an inner one: the outer blend
        // carries the inner assignment all the same.
        EXPECT_EQ(self_referencing("2024-07-01\n    ki = 0\n"
                                   "2024-12-03  2025-06-03\n"
                                   "    if ki = 0 then\n"
                                   "        if spot() < 70 then ki = 1 endIf\n"
                                   "    endIf\n"
                                   "2025-12-03\n"
                                   "    if ki = 1 then pays max(100 - spot(), 0) endIf\n"),
                  Names{"ki"});
        // and in the else branch of a nested test
        EXPECT_EQ(self_referencing("2024-07-01\n    alive = 1\n"
                                   "2024-12-03  2025-06-03\n"
                                   "    if alive = 1 then\n"
                                   "        if spot() < 120 then pays 1 else alive = 0 endIf\n"
                                   "    endIf\n"),
                  Names{"alive"});
    }

    TEST(ScriptAnalysis, TheSmoothedBarrierWritingHasNoSelfReferencingFlag)
    {
        // Savine's smoothed barrier (Modern Computational Finance, 2018,
        // 6.3): the flows paid times the flag, the flag reset under the
        // spot's test alone -- the rewritten athena (#743).
        EXPECT_TRUE(self_referencing("2024-07-01\n    alive = 1\n"
                                     "2024-12-03  2025-06-03\n"
                                     "    if spot() >= 100 then\n"
                                     "        pays alive * 105\n"
                                     "        alive = 0\n"
                                     "    endIf\n"
                                     "2025-12-03\n"
                                     "    pays alive * spot()\n")
                        .empty());
        // a flag tested elsewhere than where it is reset (an up-and-out on
        // dates, a knock-in read at maturity)
        EXPECT_TRUE(self_referencing("2024-07-01\n    alive = 1\n"
                                     "2024-12-03  2025-06-03\n"
                                     "    if spot() >= 130 then alive = 0 endIf\n"
                                     "2025-12-03\n"
                                     "    if alive = 1 then pays max(spot() - 100, 0) endIf\n")
                        .empty());
        EXPECT_TRUE(self_referencing(knock_in).empty());
    }

    TEST(ScriptAnalysis, ARunningMaximumIsNoFlag)
    {
        // Smoothed, `if spot() > best then best = spot()` is a smoothed max,
        // whose bias is of the width's square: `best` takes a continuum of
        // values, it is no flag, and its test is no discrete one.
        EXPECT_TRUE(self_referencing("2024-07-01\n    best = spot()\n"
                                     "2024-12-03  2025-06-03\n"
                                     "    if spot() > best then best = spot() endIf\n"
                                     "2025-12-03\n"
                                     "    pays max(best - 100, 0)\n")
                        .empty());
    }

    TEST(ScriptAnalysis, ACounterIncrementedInTheIfThatTestsItIsFound)
    {
        // "Pays once the third time the spot is above 105" (#755): `n < 3`
        // is a discrete test of a counter, interpolated over n in [2, 3];
        // smoothed, the `and` takes min(that degree, d) and the increment
        // blends n + 1 with n by it. Measured (WP 26 § #755, Black-Scholes,
        // 8 paired seeds of 50,000 paths): smoothed minus hard -0.30,
        // -0.87, -2.34, -3.96 at widths 0.1, 0.3, 1, 3 %, of the order of
        // the width. The counter is no flag (n = n + 1), and is reported
        // all the same.
        EXPECT_EQ(self_referencing("2024-07-01\n    n = 0\n"
                                   "2024-08-01  2024-09-02  2024-10-01  2024-11-01  2024-12-02\n"
                                   "    if n < 3 and spot() >= 105 then\n"
                                   "        n = n + 1\n"
                                   "        if n = 3 then pays 100 endIf\n"
                                   "    endIf\n"),
                  Names{"n"});
        // The same product, the increment under the spot's test alone and
        // the count read by an `if` that does not assign it: the smoothed
        // price is off by the width's square (+0.009, +0.09, +0.71 at 0.3,
        // 1, 3 %), nothing to report.
        EXPECT_TRUE(self_referencing("2024-07-01\n    n = 0\n"
                                     "2024-08-01  2024-09-02  2024-10-01  2024-11-01  2024-12-02\n"
                                     "    if spot() >= 105 then\n"
                                     "        n = n + 1\n"
                                     "        if n = 3 then pays 100 endIf\n"
                                     "    endIf\n")
                        .empty());
        // A counter stepped under call() alone stays crisp: its test blends
        // nothing.
        EXPECT_TRUE(self_referencing("2024-07-01\n    n = 0\n"
                                     "2024-08-01  2024-09-02  2024-10-01  2024-11-01  2024-12-02\n"
                                     "    if n < 3 then\n"
                                     "        if call(spot()) then\n"
                                     "            pays 100\n"
                                     "            n = n + 1\n"
                                     "        endIf\n"
                                     "    endIf\n")
                        .empty());
    }

    TEST(ScriptAnalysis, AFlagDecidedByCallOrExerciseStaysCrisp)
    {
        // call() / exercise() are crisp decisions in fuzzy mode too
        // (FuzzyEvaluator::push_condition): a flag set under them alone is
        // always 0 or 1, and its `if called = 0` blends nothing -- the
        // scripting assistant's issuer-callable note.
        EXPECT_TRUE(self_referencing("2024-07-01\n    s0 = spot()\n    called = 0\n"
                                     "2024-12-03  2025-06-03\n"
                                     "    if called = 0 then\n"
                                     "        pays 60\n"
                                     "        if call(spot() / s0) then\n"
                                     "            pays 1000\n"
                                     "            called = 1\n"
                                     "        endIf\n"
                                     "    endIf\n"
                                     "2025-12-03\n"
                                     "    if called = 0 then pays 1000 * spot() / s0 endIf\n")
                        .empty());
        EXPECT_TRUE(self_referencing("2024-07-01\n    done = 0\n"
                                     "2024-12-03  2025-06-03\n"
                                     "    if done = 0 then\n"
                                     "        if exercise(max(100 - spot(), 0), spot()) then\n"
                                     "            pays max(100 - spot(), 0)\n"
                                     "            done = 1\n"
                                     "        endIf\n"
                                     "    endIf\n")
                        .empty());
        // ...but not once a smoothed condition decides it too: `and` is a
        // min, and the spot's degree can be interior.
        EXPECT_EQ(self_referencing("2024-07-01\n    done = 0\n"
                                   "2024-12-03  2025-06-03\n"
                                   "    if done = 0 then\n"
                                   "        if spot() < 90 and exercise(max(100 - spot(), 0)) then\n"
                                   "            pays max(100 - spot(), 0)\n"
                                   "            done = 1\n"
                                   "        endIf\n"
                                   "    endIf\n"),
                  Names{"done"});
    }

    TEST(ScriptAnalysis, AFlagSetOnlyInThePastIsCrisp)
    {
        // A historical event is replayed by the hard evaluator: a flag it
        // set holds one of its numbers. Here the only blurring assignment is
        // in the past, so the future test-and-reset is crisp.
        const ValuationContext ctx{Date::from_iso("2024-06-03")};
        const ScriptedProduct<Real> product("2024-01-02\n    if spot() > 100 then alive = 1 endIf\n"
                                            "2024-12-03  2025-06-03\n"
                                            "    if alive = 1 then\n"
                                            "        if call(spot()) then\n"
                                            "            pays 100\n"
                                            "            alive = 0\n"
                                            "        endIf\n"
                                            "    endIf\n",
                                            ctx, {}, {{Date::from_iso("2024-01-02"), {105.0}}});
        EXPECT_TRUE(product.analysis().fuzzy_self_referencing_flags.empty());
        // the same flag set by a future smoothed test is blurred
        EXPECT_EQ(self_referencing("2024-07-01\n    if spot() > 100 then alive = 1 endIf\n"
                                   "2024-12-03  2025-06-03\n"
                                   "    if alive = 1 then\n"
                                   "        if call(spot()) then\n"
                                   "            pays 100\n"
                                   "            alive = 0\n"
                                   "        endIf\n"
                                   "    endIf\n"),
                  Names{"alive"});
    }

    // ── what to tell the user, given the model they chose ───────────────────

    TEST(ModelAdvice, FlatVolWarnsAboutAThresholdTestAndNamesTheFix)
    {
        const auto adv =
            advise(analyze(digital), ModelKind::BlackScholesFlatVol, 1.0, 0.0);
        ASSERT_TRUE(has(adv, "flat_vol_smile"));
        const auto it = std::find_if(adv.begin(), adv.end(), [](const Advice &a)
                                     { return a.code == "flat_vol_smile"; });
        EXPECT_EQ(it->severity, "warning");
        EXPECT_NE(it->message.find("local_vol"), std::string::npos);
        EXPECT_NE(it->message.find("skew"), std::string::npos);
    }

    TEST(ModelAdvice, FlatVolAlsoWarnsForAPlainNonlinearPayoff)
    {
        EXPECT_TRUE(has(advise(analyze(vanilla), ModelKind::BlackScholesFlatVol,
                               1.0, 0.0),
                        "flat_vol_smile"));
    }

    TEST(ModelAdvice, FlatVolIsFineForALinearPayoff)
    {
        EXPECT_TRUE(advise(analyze(linear_forward),
                           ModelKind::BlackScholesFlatVol, 1.0, 0.0)
                        .empty());
    }

    TEST(ModelAdvice, ThePathDependenceNoteAppliesToBothModels)
    {
        for (ModelKind m : {ModelKind::BlackScholesFlatVol,
                            ModelKind::LocalVolSurface})
        {
            const auto adv = advise(analyze(knock_in), m, 1.0, 2.0);
            ASSERT_TRUE(has(adv, "forward_smile"));
            const auto it = std::find_if(adv.begin(), adv.end(),
                                         [](const Advice &a)
                                         { return a.code == "forward_smile"; });
            EXPECT_EQ(it->severity, "info");
        }
    }

    TEST(ModelAdvice, LocalVolDoesNotGetTheFlatVolWarning)
    {
        EXPECT_FALSE(has(advise(analyze(digital), ModelKind::LocalVolSurface,
                                1.0, 2.0),
                         "flat_vol_smile"));
    }

    TEST(ModelAdvice, LocalVolWarnsWhenEventsOutrunTheCalibratedSurface)
    {
        const auto adv =
            advise(analyze(vanilla), ModelKind::LocalVolSurface, 2.5, 1.2);
        ASSERT_TRUE(has(adv, "surface_extrapolated"));
        const auto it = std::find_if(adv.begin(), adv.end(), [](const Advice &a)
                                     { return a.code == "surface_extrapolated"; });
        EXPECT_NE(it->message.find("2.50"), std::string::npos);
        EXPECT_NE(it->message.find("1.20"), std::string::npos);
    }

    TEST(ModelAdvice, NoExtrapolationWarningInsideTheSurface)
    {
        EXPECT_FALSE(has(advise(analyze(vanilla), ModelKind::LocalVolSurface,
                                1.0, 1.2),
                         "surface_extrapolated"));
    }

    // Issue #967: what a variable carries was propagated by reading the whole
    // script again until nothing changed, once per link of a chain written in
    // reverse order. This script took over a minute.
    TEST(ScriptAnalysis, AReversedChainIsFollowedInOnePass)
    {
        const auto chain = [](const std::string &last, const std::string &payment)
        {
            std::string s = "schedule(2024-07-01, 2024-12-01, 1D, NONE, F)\n    zz = 1";
            for (int i = 0; i < 1'900; ++i)
                s += "+1";
            s += "\n2025-06-01\n";
            for (int i = 0; i < 1'000; ++i)
                s += "    v" + std::to_string(i) + " = v" + std::to_string(i + 1) + "\n";
            return s + "    v1000 = " + last + "\n2025-07-01\n    pays " + payment + "\n";
        };
        const ScriptAnalysis spot = analyze(chain("spot()", "max(v0, 1)"));
        EXPECT_TRUE(spot.path_dependent);
        EXPECT_TRUE(spot.nonlinear_in_spot);
        const ScriptAnalysis number = analyze(chain("100", "max(v0, 1)"));
        EXPECT_FALSE(number.path_dependent);
        EXPECT_FALSE(number.nonlinear_in_spot);
    }

} // namespace quantModeling
