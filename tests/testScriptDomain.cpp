#include <gtest/gtest.h>

#include "quantModeling/scripting/domain.hpp"
#include "quantModeling/scripting/parser.hpp"
#include "quantModeling/scripting/visitors/domain_processor.hpp"
#include "quantModeling/scripting/visitors/if_processor.hpp"
#include "quantModeling/scripting/visitors/var_indexer.hpp"

#include <string>
#include <vector>

namespace quantModeling::scripting
{
    namespace
    {
        /// Parse `if <cond> then x = 1 endIf` (optionally prefixed by setup
        /// statements) and return the condition node of the last event's `if`.
        const NodeComparison &condition_of(const std::vector<Event> &events)
        {
            const Node &iff = *events.back().statements.at(0)->arguments.at(0);
            return dynamic_cast<const NodeComparison &>(*iff.arguments.at(0));
        }

        std::vector<Event> analysed(const std::string &src, double eps = 0.01)
        {
            std::vector<Event> events = parse_script(src);
            VarIndexer indexer;
            indexer.index(events);
            IfProcessor().process(events);
            DomainProcessor(indexer.count(), eps).process(events);
            return events;
        }
    } // namespace

    // ── Domain arithmetic ───────────────────────────────────────────────────

    TEST(Domain, SingletonArithmetic)
    {
        const Domain a = Domain::singleton(3.0);
        const Domain b = Domain::singleton(5.0);
        EXPECT_TRUE((a + b).contains(8.0));
        EXPECT_TRUE((a - b).contains(-2.0));
        EXPECT_TRUE((a * b).contains(15.0));
        EXPECT_TRUE((a + b).is_discrete());
    }

    TEST(Domain, UnionOfSingletonsStaysDiscrete)
    {
        const Domain flag =
            domain_union(Domain::singleton(0.0), Domain::singleton(1.0));
        EXPECT_TRUE(flag.is_discrete());
        const Domain shifted = flag - Domain::singleton(1.0); // {-1, 0}
        EXPECT_TRUE(shifted.is_discrete());
        EXPECT_TRUE(shifted.contains(0.0));
        EXPECT_TRUE(shifted.contains(-1.0));
        EXPECT_FALSE(shifted.all_negative());     // 0 is in it
        EXPECT_FALSE(shifted.all_non_negative()); // -1 is in it
    }

    TEST(Domain, IntervalsAreNotDiscrete)
    {
        const Domain spot = Domain::greater_than(0.0);
        EXPECT_FALSE(spot.is_discrete());
        EXPECT_TRUE(spot.all_positive());

        const Domain diff = spot - Domain::singleton(100.0); // (-100, +inf)
        EXPECT_FALSE(diff.is_discrete());
        EXPECT_FALSE(diff.all_positive());
        EXPECT_FALSE(diff.all_negative());
        EXPECT_TRUE(diff.contains(0.0));

        const Domain minus_spot = spot - spot; // whole real line
        EXPECT_TRUE(minus_spot.contains(0.0));
        EXPECT_FALSE(minus_spot.all_positive());
    }

    TEST(Domain, MinMaxAbs)
    {
        const Domain r = Domain::real_line();
        EXPECT_TRUE(domain_max(r, Domain::singleton(0.0)).all_non_negative());
        EXPECT_TRUE(domain_abs(r).all_non_negative());
        EXPECT_TRUE(domain_min(Domain::singleton(2.0), Domain::singleton(5.0))
                        .contains(2.0));
    }

    // ── DomainProcessor drives the smoothing decision ───────────────────────

    TEST(DomainProcessor, ConstantConditionsFold)
    {
        EXPECT_TRUE(condition_of(analysed(
                                     "2025-01-01\n    if 1 > 0 then x = 1 endIf\n"))
                        .alwaysTrue);
        EXPECT_TRUE(condition_of(analysed(
                                     "2025-01-01\n    if 2 < 1 then x = 1 endIf\n"))
                        .alwaysFalse);
    }

    TEST(DomainProcessor, SpotIsAlwaysPositive)
    {
        // spot() > 0 can never be false
        EXPECT_TRUE(condition_of(analysed(
                                     "2025-01-01\n    if spot() > 0 then x = 1 endIf\n"))
                        .alwaysTrue);
    }

    TEST(DomainProcessor, FlagTestIsDiscrete)
    {
        // ki takes only 0 and 1 -> `ki = 1` is an isolated test, never smoothed
        const auto events = analysed(
            "2025-01-01\n    ki = 0\n"
            "2025-06-01\n    if spot() < 90 then ki = 1 endIf\n"
            "2025-12-01\n    if ki = 1 then x = 1 endIf\n");
        const NodeComparison &c = condition_of(events);
        EXPECT_TRUE(c.discrete);
        EXPECT_EQ(c.eps, 0.0);
        EXPECT_FALSE(c.alwaysTrue);
        EXPECT_FALSE(c.alwaysFalse);
        // fuzzy mode: a tent of half-width 1 around ki - 1 = 0, so that a
        // blended ki holds to its own degree
        EXPECT_EQ(c.discrete_eps, 1.0);
        EXPECT_EQ(c.discrete_shift, 0.0);
    }

    TEST(DomainProcessor, ADiscreteOrderTestInterpolatesBetweenItsNeighbours)
    {
        // n in {0, 1, 2, 3}: n > 2 is the ramp from 2 (degree 0) to 3 (1),
        // n >= 2 from 1 to 2, n < 2 the negation of n >= 2's -- in units of
        // the compared expression x = n - 2
        const std::string setup = "2025-01-01\n    n = 0\n"
                                  "2025-03-01\n    if spot() < 90 then n = 1 endIf\n"
                                  "2025-06-01\n    if spot() < 80 then n = 2 endIf\n"
                                  "2025-09-01\n    if spot() < 70 then n = 3 endIf\n";
        // the events kept alive: the comparison is a node inside them
        const auto gt_events = analysed(setup + "2025-12-01\n    if n > 2 then x = 1 endIf\n");
        const NodeComparison &gt = condition_of(gt_events);
        EXPECT_TRUE(gt.discrete);
        EXPECT_EQ(gt.discrete_shift, 0.5); // x from 0 to 1
        EXPECT_EQ(gt.discrete_eps, 0.5);
        // the events kept alive: the comparison is a node inside them
        const auto ge_events = analysed(setup + "2025-12-01\n    if n >= 2 then x = 1 endIf\n");
        const NodeComparison &ge = condition_of(ge_events);
        EXPECT_EQ(ge.discrete_shift, -0.5); // x from -1 to 0
        EXPECT_EQ(ge.discrete_eps, 0.5);
        // the events kept alive: the comparison is a node inside them
        const auto lt_events = analysed(setup + "2025-12-01\n    if n < 2 then x = 1 endIf\n");
        const NodeComparison &lt = condition_of(lt_events);
        EXPECT_EQ(lt.discrete_shift, -0.5);
        EXPECT_EQ(lt.discrete_eps, 0.5);
    }

    TEST(DomainProcessor, MarketTestGetsAnEps)
    {
        // spot() vs a strike straddles zero and is continuous -> smoothed
        const auto events =
            analysed("2025-01-01\n    if spot() > 100 then x = 1 endIf\n", 0.5);
        const NodeComparison &c = condition_of(events);
        EXPECT_FALSE(c.discrete);
        EXPECT_FALSE(c.alwaysTrue);
        EXPECT_FALSE(c.alwaysFalse);
        EXPECT_DOUBLE_EQ(c.eps, 0.5);
    }

    TEST(DomainProcessor, BarrierOnARelativeLevelGetsAnEps)
    {
        const auto events = analysed(
            "2025-01-01\n    s0 = spot()\n"
            "2025-12-01\n    if spot() < 0.70 * s0 then x = 1 endIf\n",
            0.25);
        const NodeComparison &c = condition_of(events);
        EXPECT_FALSE(c.discrete);
        EXPECT_DOUBLE_EQ(c.eps, 0.25);
    }

    // Issue #967: the values x_i can take are the sums of two of those
    // x_{i-1} can, so a dozen lines never finished.
    TEST(DomainProcessor, ADomainThatGrowsWithoutEndBecomesAnInterval)
    {
        const auto test_after = [](int n, const std::string &condition)
        {
            std::string s = "2025-01-01\n    x0 = 1\n    x0 = 2\n";
            for (int i = 1; i <= n; ++i)
                s += "    x" + std::to_string(i) + " = x" + std::to_string(i - 1) + " * 3.1 + x" +
                     std::to_string(i - 1) + "\n";
            return analysed(s + "2025-06-01\n    if x" + std::to_string(n) + condition + " then y = 1 endIf\n", 0.25);
        };
        // Few values: a discrete test, as before.
        const auto few = test_after(2, " > 1");
        EXPECT_TRUE(condition_of(few).discrete);
        // Too many: what they span, smoothed as any other quantity ...
        const auto many = test_after(40, " > 1");
        EXPECT_FALSE(condition_of(many).discrete);
        EXPECT_FALSE(condition_of(many).alwaysTrue);
        EXPECT_DOUBLE_EQ(condition_of(many).eps, 0.25);
        // ... and folded where no value can change the answer.
        const auto folded = test_after(40, " >= 0");
        EXPECT_TRUE(condition_of(folded).alwaysTrue);
    }

    TEST(DomainProcessor, ASetOfTooManyValuesBecomesAnInterval)
    {
        // Twenty lines give `a` every integer up to a million, and the nested
        // sum held a copy of them per level: gigabytes for 800 characters.
        std::string s = "2025-01-01\n";
        for (int i = 0; i < 20; ++i)
            s += "    a = a + " + std::to_string(1 << i) + "\n";
        s += "    z = ";
        for (int i = 0; i < 150; ++i)
            s += "a+(";
        s += "a" + std::string(150, ')') + "\n2025-06-01\n    if z > 3 then x = 1 endIf\n";
        EXPECT_FALSE(condition_of(analysed(s)).discrete);
    }

    TEST(Domain, HullSpansTheParts)
    {
        const Domain d = domain_union(Domain::singleton(-1.0), Domain::singleton(3.0)).hull();
        ASSERT_EQ(d.parts().size(), 1u);
        EXPECT_DOUBLE_EQ(d.parts()[0].lo, -1.0);
        EXPECT_DOUBLE_EQ(d.parts()[0].hi, 3.0);
        EXPECT_TRUE(Domain::singleton(2.0).hull().is_discrete());
        EXPECT_TRUE(Domain().hull().empty());
    }

    TEST(DomainProcessor, ADailyCounterStaysDiscrete)
    {
        // Thirty years of a counter: its domain is {0, 1, ..., 7828}, and the
        // pass, which sorted it again for each value it added, took minutes.
        const auto events = analysed("schedule(2025-01-01, 2055-01-01, 1D, TARGET, F)\n"
                                     "    n = n + 1\n"
                                     "2055-06-01\n    if n >= 3 then x = 1 endIf\n");
        const NodeComparison &c = condition_of(events);
        EXPECT_TRUE(c.discrete);
        EXPECT_DOUBLE_EQ(c.discrete_eps, 0.5);
        EXPECT_DOUBLE_EQ(c.discrete_shift, -0.5);
    }

} // namespace quantModeling::scripting
