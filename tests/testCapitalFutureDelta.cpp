#include <gtest/gtest.h>

#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/regulatory/sa_ccr.hpp"

#include <cmath>
#include <vector>

// Item B5 of #154 (blueprint/wp/23-xva.md §20): the SA-CCR supervisory delta
// of an option (CRE52.40) at the moneyness of each path and date, and the
// exercise state of a European per path, in the projected capital.

namespace quantModeling
{
    namespace
    {
        constexpr Real kNotional = 100.0;
        constexpr Real kStrike = 0.03;

        /// A 1Y-into-10Y payer swaption, bought (CRE52.42: S the exercise
        /// date, E the end of the swap, T the last exercise date).
        sa_ccr::Trade swaption(sa_ccr::OptionType type = sa_ccr::OptionType::Call,
                               sa_ccr::OptionSide side = sa_ccr::OptionSide::Bought,
                               Real price = 0.035)
        {
            sa_ccr::Trade t;
            t.subclass = sa_ccr::SubClass::InterestRate;
            t.hedging_set = "USD";
            t.notional = kNotional;
            t.maturity = 11.0;
            t.start = 1.0;
            t.end = 11.0;
            sa_ccr::OptionTerms o;
            o.type = type;
            o.side = side;
            o.underlying_price = price;
            o.strike = kStrike;
            o.exercise = 1.0;
            t.option = o;
            return t;
        }

        sa_ccr::Trade swap(bool payer)
        {
            sa_ccr::Trade t;
            t.subclass = sa_ccr::SubClass::InterestRate;
            t.hedging_set = "USD";
            t.notional = 50.0;
            t.long_primary_risk_factor = payer;
            t.maturity = 5.0;
            t.end = 5.0;
            return t;
        }

        OptionPathState at(Real underlying, Real at_exercise = 0.0)
        {
            OptionPathState s;
            s.underlying = underlying;
            s.underlying_at_exercise = at_exercise;
            return s;
        }

        /// A cube of one netting set, values chosen by hand, flat discount.
        ExposurePaths cube(const std::vector<Time> &times, const std::vector<Real> &values,
                           std::size_t paths)
        {
            ExposurePaths c;
            c.times = times;
            c.discount.assign(times.size(), 1.0);
            c.paths = paths;
            c.discount_weight.assign(paths * times.size(), 1.0);
            c.trade_values_today = {1.0};
            c.trade_values = {values};
            return c;
        }

        CapitalInputs inputs(std::vector<sa_ccr::Trade> trades)
        {
            CapitalInputs in;
            in.trades = std::move(trades);
            in.pd = 0.01;
            in.lgd = 0.40;
            in.sector = ba_cva::Sector::Financial;
            in.quality = ba_cva::CreditQuality::InvestmentGrade;
            return in;
        }

        Real delta(const std::optional<sa_ccr::Trade> &t)
        {
            return t ? sa_ccr::supervisory_delta(*t) : 0.0;
        }
    } // namespace

    // Today's slice: the path's P equal to today's gives today's delta.
    TEST(CapitalFutureDelta, TodaysMoneynessGivesTheScalarDelta)
    {
        for (const auto type : {sa_ccr::OptionType::Call, sa_ccr::OptionType::Put})
            for (const auto side : {sa_ccr::OptionSide::Bought, sa_ccr::OptionSide::Sold})
            {
                const sa_ccr::Trade t = swaption(type, side);
                EXPECT_NEAR(delta(aged_trade(t, 0.0, at(0.035))), sa_ccr::supervisory_delta(t),
                            1e-12);
                // At a later date before exercise: the aged trade of today.
                EXPECT_NEAR(delta(aged_trade(t, 0.5, at(0.035))), delta(aged_trade(t, 0.5)),
                            1e-12);
            }
    }

    // CRE52.40: a bought call and a bought put rise with P, sold ones fall;
    // deep in the money the delta tends to ±1, deep out of it to 0.
    TEST(CapitalFutureDelta, DeltaMonotoneInMoneynessAndBounded)
    {
        for (const auto type : {sa_ccr::OptionType::Call, sa_ccr::OptionType::Put})
            for (const auto side : {sa_ccr::OptionSide::Bought, sa_ccr::OptionSide::Sold})
            {
                const sa_ccr::Trade t = swaption(type, side);
                const Real sign = side == sa_ccr::OptionSide::Bought ? 1.0 : -1.0;
                Real previous = -2.0 * sign;
                for (Real p = 0.001; p < 0.5; p *= 1.25)
                {
                    const Real d = delta(aged_trade(t, 0.5, at(p)));
                    EXPECT_GE(sign * (d - previous), 0.0) << "P = " << p;
                    EXPECT_LE(std::abs(d), 1.0);
                    previous = d;
                }
            }
        const sa_ccr::Trade call = swaption(sa_ccr::OptionType::Call);
        const sa_ccr::Trade put = swaption(sa_ccr::OptionType::Put);
        EXPECT_NEAR(delta(aged_trade(call, 0.5, at(100.0 * kStrike))), 1.0, 1e-9);
        EXPECT_NEAR(delta(aged_trade(put, 0.5, at(kStrike / 100.0))), -1.0, 1e-9);
        EXPECT_NEAR(delta(aged_trade(call, 0.5, at(kStrike / 100.0))), 0.0, 1e-9);
    }

    // A path where P + λ <= 0: the limits of Φ, an empty call and a put that
    // is its underlying.
    TEST(CapitalFutureDelta, NonPositiveShiftedPriceTakesTheLimit)
    {
        EXPECT_FALSE(aged_trade(swaption(sa_ccr::OptionType::Call), 0.5, at(-0.01)));
        const auto bought = aged_trade(swaption(sa_ccr::OptionType::Put), 0.5, at(-0.01));
        ASSERT_TRUE(bought);
        EXPECT_FALSE(bought->option);
        EXPECT_DOUBLE_EQ(sa_ccr::supervisory_delta(*bought), -1.0);
        const auto sold = aged_trade(
            swaption(sa_ccr::OptionType::Put, sa_ccr::OptionSide::Sold), 0.5, at(-0.01));
        EXPECT_DOUBLE_EQ(delta(sold), 1.0);
        // With a shift, the same P is a valid price.
        sa_ccr::Trade shifted = swaption(sa_ccr::OptionType::Call);
        shifted.option->shift = 0.02;
        const auto s = aged_trade(shifted, 0.5, at(-0.01));
        ASSERT_TRUE(s && s->option);
        EXPECT_GT(delta(s), 0.0);
    }

    // Past its exercise date a European is its swap where it ended in the
    // money and nothing where it did not; a Bermudan stays its swap.
    TEST(CapitalFutureDelta, ExerciseStatePerPath)
    {
        const sa_ccr::Trade call = swaption(sa_ccr::OptionType::Call);
        const auto exercised = aged_trade(call, 2.0, at(0.01, 0.04));
        ASSERT_TRUE(exercised);
        EXPECT_FALSE(exercised->option);
        EXPECT_DOUBLE_EQ(sa_ccr::supervisory_delta(*exercised), 1.0);
        EXPECT_FALSE(aged_trade(call, 2.0, at(0.04, 0.02)));

        const sa_ccr::Trade put = swaption(sa_ccr::OptionType::Put, sa_ccr::OptionSide::Sold);
        EXPECT_DOUBLE_EQ(delta(aged_trade(put, 2.0, at(0.0, 0.02))), 1.0);
        EXPECT_FALSE(aged_trade(put, 2.0, at(0.0, 0.04)));

        OptionPathState bermudan = at(0.04, 0.02);
        bermudan.exercise_by_moneyness = false;
        EXPECT_DOUBLE_EQ(delta(aged_trade(call, 2.0, bermudan)), delta(aged_trade(call, 2.0)));
        // A linear trade ignores the state.
        EXPECT_DOUBLE_EQ(delta(aged_trade(swap(true), 2.0, at(0.0))), 1.0);
    }

    // Underlying paths flat at today's price, in the money: the profile is
    // the one of today's moneyness, date by date.
    TEST(CapitalFutureDelta, FlatUnderlyingReproducesTheProfile)
    {
        const std::vector<Time> times = {0.25, 0.5, 1.0, 2.0, 4.0};
        const std::size_t N = 3, n = times.size();
        std::vector<Real> values(N * n);
        for (std::size_t k = 0; k < values.size(); ++k)
            values[k] = 2.0 * std::sin(0.7 * static_cast<Real>(k));
        const ExposurePaths c = cube(times, values, N);

        CapitalInputs base = inputs({swaption(), swap(false)});
        base.margin = sa_ccr::MarginAgreement{};
        CapitalInputs flat = base;
        flat.option_underlying = {OptionUnderlyingPaths{std::vector<Real>(N * n, 0.035), true},
                                  std::nullopt};
        const CapitalProfile a = projected_capital(c, base);
        const CapitalProfile b = projected_capital(c, flat);
        EXPECT_DOUBLE_EQ(a.ead_today, b.ead_today);
        for (std::size_t i = 0; i < n; ++i)
        {
            EXPECT_NEAR(b.expected_ead[i], a.expected_ead[i], 1e-12 * a.expected_ead[i]) << i;
            EXPECT_NEAR(b.discounted_capital[i], a.discounted_capital[i],
                        1e-12 * a.discounted_capital[i])
                << i;
        }
    }

    // The EAD of each path is SA-CCR's with that path's trades: an oracle
    // built from the formulas of sa_ccr, before and after the exercise.
    TEST(CapitalFutureDelta, PathEadIsSaCcrOnThePathTrades)
    {
        const std::vector<Time> times = {0.5, 1.0, 3.0};
        const std::size_t N = 2, n = times.size();
        const std::vector<Real> values = {1.0, 2.0, 3.0, -0.5, 0.2, 0.1};
        // Path 0 ends in the money, path 1 out of it.
        const std::vector<Real> underlying = {0.05, 0.045, 0.04, 0.02, 0.015, 0.03};
        const sa_ccr::Trade option = swaption();
        const sa_ccr::Trade hedge = swap(false);
        CapitalInputs in = inputs({option, hedge});
        in.option_underlying = {OptionUnderlyingPaths{underlying, true}, std::nullopt};
        const CapitalProfile profile = projected_capital(cube(times, values, N), in);

        for (std::size_t i = 0; i < n; ++i)
        {
            Real expected = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                std::vector<sa_ccr::Trade> live;
                sa_ccr::Trade o = option;
                const Time t = times[i];
                if (t < 1.0 - 1e-12)
                {
                    o.option->underlying_price = underlying[p * n + i];
                    live.push_back(*aged_trade(o, t));
                }
                else if (underlying[p * n + 1] > kStrike)
                    live.push_back(*aged_trade(option, t));
                live.push_back(*aged_trade(hedge, t));
                expected += sa_ccr::exposure_at_default(values[p * n + i],
                                                        sa_ccr::add_ons(live).aggregate());
            }
            EXPECT_NEAR(profile.expected_ead[i], expected / N, 1e-12 * expected) << i;
        }
        // The moneyness matters: path 0 is deep in the money, the add-on is
        // above today's.
        const CapitalProfile today = projected_capital(cube(times, values, N), inputs({option, hedge}));
        EXPECT_NE(profile.expected_ead[0], today.expected_ead[0]);
    }

    TEST(CapitalFutureDelta, RejectsInconsistentPaths)
    {
        const ExposurePaths c = cube({0.5, 1.0}, std::vector<Real>(4, 1.0), 2);
        CapitalInputs in = inputs({swaption(), swap(true)});
        in.option_underlying = {OptionUnderlyingPaths{std::vector<Real>(3, 0.03), true},
                                std::nullopt};
        EXPECT_THROW(projected_capital(c, in), InvalidInput);
        in.option_underlying = {std::nullopt,
                                OptionUnderlyingPaths{std::vector<Real>(4, 0.03), true}};
        EXPECT_THROW(projected_capital(c, in), InvalidInput);
        in.option_underlying = {OptionUnderlyingPaths{std::vector<Real>(4, 0.03), true}};
        EXPECT_THROW(projected_capital(c, in), InvalidInput);
    }

} // namespace quantModeling
