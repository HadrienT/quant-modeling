#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/core/period.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/schedule.hpp"

namespace quantModeling
{

    TEST(Schedule, QuarterlyBackwardIsAdjustedAndBounded)
    {
        Schedule s(Date(2023, 3, 15), Date(2024, 3, 15), Period::parse("3M"),
                   TARGET::instance(), BusinessDayConvention::ModifiedFollowing,
                   DateGenerationRule::Backward);
        EXPECT_EQ(s.size(), 5u);
        EXPECT_EQ(s.front(), Date(2023, 3, 15));
        EXPECT_EQ(s.back(), Date(2024, 3, 15));
        for (const Date &d : s)
            EXPECT_TRUE(TARGET::instance().is_business_day(d));
    }

    TEST(Schedule, ForwardAndBackwardSamePeriodCount)
    {
        const Date eff(2023, 3, 15), term(2024, 3, 15);
        const Period q = Period::parse("3M");
        Schedule fwd(eff, term, q, TARGET::instance(),
                     BusinessDayConvention::ModifiedFollowing,
                     DateGenerationRule::Forward);
        Schedule bwd(eff, term, q, TARGET::instance(),
                     BusinessDayConvention::ModifiedFollowing,
                     DateGenerationRule::Backward);
        EXPECT_EQ(fwd.size(), bwd.size());
    }

    TEST(Schedule, ThirdWednesdayRuleYieldsImmDates)
    {
        Schedule s(Date(2023, 3, 1), Date(2024, 6, 1), Period::parse("3M"),
                   TARGET::instance(), BusinessDayConvention::Unadjusted,
                   DateGenerationRule::ThirdWednesday);
        EXPECT_FALSE(s.empty());
        for (const Date &d : s)
            EXPECT_TRUE(imm::is_imm_date(d));
    }

    TEST(Schedule, ExplicitListIsSortedUnique)
    {
        Schedule s(std::vector<Date>{Date(2024, 1, 1), Date(2023, 1, 1),
                                     Date(2023, 1, 1)});
        EXPECT_EQ(s.size(), 2u);
        EXPECT_EQ(s.front(), Date(2023, 1, 1));
    }

    TEST(Schedule, RejectsBadInput)
    {
        EXPECT_THROW(Schedule(Date(2024, 1, 1), Date(2023, 1, 1), Period::parse("3M"),
                              NullCalendar::instance()),
                     InvalidInput);
    }

    TEST(Imm, ThirdWednesdayAndNext)
    {
        EXPECT_EQ(imm::third_wednesday(2024, Month::June), Date(2024, 6, 19));
        EXPECT_EQ(imm::third_wednesday(2024, Month::March), Date(2024, 3, 20));
        EXPECT_EQ(imm::next(Date(2024, 1, 1)), Date(2024, 3, 20));
        EXPECT_EQ(imm::next(Date(2024, 3, 20)), Date(2024, 6, 19));
        EXPECT_EQ(imm::next(Date(2024, 3, 20), /*include_ref=*/true),
                  Date(2024, 3, 20));
        EXPECT_TRUE(imm::is_imm_date(Date(2024, 3, 20)));
        EXPECT_FALSE(imm::is_imm_date(Date(2024, 3, 19)));
    }

    TEST(Schedule, ATenorIsBounded)
    {
        for (const char *ok : {"200Y", "2400M", "10600W", "73200D", "-3M"})
            EXPECT_NO_THROW(Period::parse(ok)) << ok;
        for (const char *longer : {"201Y", "2401M", "10601W", "73201D", "2147483647D", "178956971Y", "306783379W", "-2147483648M"})
            EXPECT_THROW(Period::parse(longer), InvalidInput) << longer;
        // Built by hand, it is refused by the schedule and by the arithmetic.
        const Date from(2025, 6, 3), to(2035, 6, 3);
        for (const DateGenerationRule rule : {DateGenerationRule::Forward, DateGenerationRule::Backward})
            EXPECT_THROW(Schedule(from, to, Period{2147483647, TimeUnit::Months}, NullCalendar::instance(),
                                  BusinessDayConvention::Unadjusted, rule),
                         InvalidInput);
        for (const TimeUnit unit : {TimeUnit::Days, TimeUnit::Weeks, TimeUnit::Months, TimeUnit::Years})
            for (const int n : {2147483647, -2147483647 - 1})
                EXPECT_THROW(advance(from, Period{n, unit}), InvalidInput);
    }

    TEST(Schedule, TheLongestTenorGivesTheTwoEnds)
    {
        for (const char *tenor : {"200Y", "2400M", "10600W", "73200D"})
        {
            const Schedule s(Date(2025, 6, 3), Date(2035, 6, 3), Period::parse(tenor), NullCalendar::instance(),
                             BusinessDayConvention::Unadjusted);
            EXPECT_EQ(s.size(), 2u) << tenor;
        }
    }

    TEST(Schedule, TheNumberOfDatesIsBounded)
    {
        const Date from(2000, 1, 1);
        const auto daily = [&](const Date &to)
        {
            return Schedule(from, to, Period::parse("1D"), NullCalendar::instance(), BusinessDayConvention::Unadjusted).size();
        };
        EXPECT_EQ(daily(Date(2200, 1, 1)), 73'050u);
        EXPECT_THROW(daily(Date(9999, 12, 31)), InvalidInput);
    }

} // namespace quantModeling
