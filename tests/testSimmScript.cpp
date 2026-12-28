#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/script_future_value.hpp"
#include "quantModeling/risk/simm.hpp"
#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Script part of #154 S1 (blueprint/wp/23-xva.md): the sensitivities SIMM
// needs, on every path, of a trade written as a script. The oracles are the
// same trade as a native instrument, a closed form, and a bumped script.

namespace quantModeling
{
    namespace
    {
        constexpr Real kA = 0.03, kSigma = 0.01, kRate = 0.04;
        constexpr int kStart = 1, kEnd = 6;
        const Date kToday = Date::from_iso("2024-06-03");

        std::string year(int k)
        {
            return (kToday + 365 * k).to_iso();
        }

        std::string number(Real x)
        {
            char text[40];
            std::snprintf(text, sizeof text, "%.12f", x);
            return text;
        }

        HullWhiteCurveModel model(Real rate = kRate, Real sigma = kSigma)
        {
            return HullWhiteCurveModel(kA, sigma, DiscountCurve(rate));
        }

        Real par_rate(const HullWhiteCurveModel &m)
        {
            return value_swap(make_swap(kStart, kEnd - kStart, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                .par_rate;
        }

        InterestRateSwap payer(const HullWhiteCurveModel &m)
        {
            return make_swap(kStart, kEnd - kStart, par_rate(m), 1, 1, 1e7, true);
        }

        /// 10 M, payer, from kStart to kEnd: each coupon fixed a year ahead.
        std::string swap_script(Real K)
        {
            std::string script = year(kStart) + "\n    libor = 1 / df(" + year(kStart + 1) + ") - 1\n";
            for (int k = kStart + 1; k <= kEnd; ++k)
            {
                script += year(k) + "\n    pays 10000000 * (libor - " + number(K) + ")\n";
                if (k < kEnd)
                    script += "    libor = 1 / df(" + year(k + 1) + ") - 1\n";
            }
            return script;
        }

        /// What is left of that swap on year k.
        std::string remaining(int k, Real K)
        {
            std::string value = "10000000 * (1 - df(" + year(kEnd) + ")";
            for (int j = k + 1; j <= kEnd; ++j)
                value += " - " + number(K) + " * df(" + year(j) + ")";
            return value + ")";
        }

        /// The same dates as the swap: the same grid, hence the same paths.
        std::string nothing_until_the_end(int from)
        {
            std::string script;
            for (int k = from; k <= kEnd; ++k)
                script += year(k) + "\n    nothing = 0\n";
            return script;
        }

        std::string bermudan_script(Real K)
        {
            std::string script;
            for (int k = kStart; k < kEnd; ++k)
                script += year(k) + "\n    v = " + remaining(k, K) +
                          "\n    if exercise(max(v, 0), v) then\n        pays max(v, 0)\n    endIf\n";
            return script + nothing_until_the_end(kEnd);
        }

        template <class Trade>
        ExposurePaths margins(const HullWhiteCurveModel &m, Trade trade, std::size_t paths = 2000)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(std::move(trade));
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 7;
            s.simm = true;
            return engine.simulate(s);
        }

        ExposurePaths scripted(const HullWhiteCurveModel &m, const std::string &script)
        {
            return margins(m, make_script_future_value(script, ValuationContext{kToday}, m));
        }

        Real mean_at(const ExposurePaths &x, std::size_t i)
        {
            Real sum = 0.0;
            for (std::size_t p = 0; p < x.paths; ++p)
                sum += x.simm[p * x.dates() + i];
            return sum / static_cast<Real>(x.paths);
        }

        bool a_whole_year(Time t)
        {
            return std::abs(t - std::round(t)) < 1e-9;
        }

        simm::Sensitivities today(const FutureValue &trade)
        {
            std::vector<BondExposure> bonds;
            std::vector<VolExposure> vols;
            EXPECT_TRUE(trade.sensitivities_today(bonds, vols));
            const simm::MarginTable table = simm::margin_table();
            simm::Sensitivities s;
            for (const BondExposure &b : bonds)
                simm::add_bond(table, s, b.maturity, b.amount);
            for (const VolExposure &v : vols)
                simm::add_vega(table, s, v.expiry, v.vega_times_vol);
            return s;
        }

        template <class A>
        Real sum(const A &values)
        {
            Real total = 0.0;
            for (const Real v : values)
                total += v;
            return total;
        }
    } // namespace

    TEST(SimmScript, ASwapHasTheMarginOfTheNativeOneOnEveryPath)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths native = margins(m, payer(m)), script = scripted(m, swap_script(par_rate(m)));
        ASSERT_EQ(native.times, script.times);
        const Real scale = native.simm_today.total();
        EXPECT_NEAR(script.simm_today.total(), scale, 1e-3 * scale);
        // A swap has no vega: what the volatility's noise leaves of one.
        EXPECT_LT(script.simm_today.vega + script.simm_today.curvature, 1e-3 * scale);
        for (std::size_t i = 0; i < native.dates(); ++i)
        {
            // On a fixing date the script has read its coupon, the native
            // swap still holds it as floating.
            if (a_whole_year(native.times[i]))
                continue;
            Real squares = 0.0;
            for (std::size_t p = 0; p < native.paths; ++p)
                squares += std::pow(script.simm[p * native.dates() + i] - native.simm[p * native.dates() + i], 2);
            EXPECT_LT(std::sqrt(squares / static_cast<Real>(native.paths)), 3e-3 * scale) << native.times[i];
        }
    }

    TEST(SimmScript, ASwaptionHasTheMarginOfTheNativeOneUntilItsExpiry)
    {
        const HullWhiteCurveModel m = model();
        const Real K = par_rate(m);
        const ExposurePaths native = margins(m, Swaption{payer(m), 1.0});
        const ExposurePaths script =
            scripted(m, year(kStart) + "\n    pays max(" + remaining(kStart, K) + ", 0)\n" + nothing_until_the_end(2));
        ASSERT_EQ(native.times, script.times);
        EXPECT_NEAR(script.simm_today.delta, native.simm_today.delta, 0.01 * native.simm_today.delta);
        EXPECT_NEAR(script.simm_today.vega, native.simm_today.vega, 0.02 * native.simm_today.vega);
        EXPECT_NEAR(script.simm_today.curvature, native.simm_today.curvature, 0.02 * native.simm_today.curvature);
        for (std::size_t i = 0; native.times[i] < 0.97; ++i)
            EXPECT_NEAR(mean_at(script, i), mean_at(native, i), 0.02 * native.simm_today.total()) << native.times[i];
        // Paid in cash, it is over.
        EXPECT_EQ(mean_at(script, native.dates() - 2), 0.0);
    }

    TEST(SimmScript, ABermudanHasTheMarginOfTheOneOnNodes)
    {
        const HullWhiteCurveModel m = model();
        std::vector<Time> rights;
        for (int k = kStart; k < kEnd; ++k)
            rights.push_back(k);
        const ExposurePaths native = margins(m, BermudanSwaption{payer(m), rights, /*cash_settled=*/true});
        const ExposurePaths script = scripted(m, bermudan_script(par_rate(m)));
        ASSERT_EQ(native.times, script.times);
        const Real scale = native.simm_today.total();
        EXPECT_NEAR(script.simm_today.delta, native.simm_today.delta, 0.03 * native.simm_today.delta);
        EXPECT_NEAR(script.simm_today.vega, native.simm_today.vega, 0.03 * native.simm_today.vega);
        for (std::size_t i = 0; i < native.dates(); ++i)
            EXPECT_NEAR(mean_at(script, i), mean_at(native, i), 0.02 * scale) << native.times[i];
    }

    TEST(SimmScript, ADigitalHasTheSensitivitiesOfItsClosedForm)
    {
        // Pays 100 in year 2 if P(2, 7) is below K then: 100 P(0, 2) N(d),
        // the logarithm of P(2, 7) being Gaussian under the 2-year measure.
        const HullWhiteCurveModel m = model();
        const Time e = 2.0, T = 7.0;
        const Real K = 0.80, G = m.G(e, T), sd = G * std::sqrt(m.y(e));
        const Real P1 = m.discount().discount(e), forward = m.discount().discount(T) / P1;
        const Real d = (std::log(K / forward) + 0.5 * sd * sd) / sd;
        const Real on_T = -100.0 * P1 * norm_pdf(d) / sd; // to ln P(0, T), and minus that to ln P(0, e)
        const Real value = 100.0 * P1 * norm_cdf(d);
        const Real vega = 100.0 * P1 * norm_pdf(d) * (sd - d);

        ScriptExposureSettings settings;
        settings.sensitivity_paths = 100000;
        const auto trade = make_script_future_value(year(2) + "\n    if df(" + year(7) + ") < " + number(K) +
                                                        " then\n        pays 100\n    endIf\n",
                                                    ValuationContext{kToday}, m, settings);
        const simm::Sensitivities got = today(*trade);
        const simm::MarginTable table = simm::margin_table();
        simm::Sensitivities expected;
        simm::add_bond(table, expected, T, on_T);
        simm::add_bond(table, expected, e, value - on_T);
        simm::add_vega(table, expected, e, vega);
        const Real largest = std::abs(T * on_T) * 1e-4;
        for (std::size_t v = 0; v < simm::vertices; ++v)
        {
            EXPECT_NEAR(got.delta[v], expected.delta[v], 0.03 * largest) << v;
            EXPECT_NEAR(got.vega[v], expected.vega[v], 0.05 * std::abs(100.0 * P1 * norm_pdf(d))) << v;
        }

        // The same on the paths, a year before.
        const ExposurePaths ahead = margins(m, make_script_future_value(year(2) + "\n    if df(" + year(7) + ") < " +
                                                                            number(K) + " then\n        pays 100000000\n    endIf\n",
                                                                        ValuationContext{kToday}, m));
        std::size_t i = 0;
        while (ahead.times[i] < 1.0 - 1e-9)
            ++i;
        const Time t = ahead.times[i], left = e - t;
        const Real spread = G * std::sqrt(m.transition(t, e, e).variance);
        Real exact = 0.0;
        for (std::size_t p = 0; p < ahead.paths; ++p)
        {
            const Real bond = m.discount().discount(e) / ahead.discount_weight[p * ahead.dates() + i];
            const Real x = -std::log(bond / m.zcb(t, e, 0.0)) / m.G(t, e);
            const Real near = m.zcb(t, e, x), at = (std::log(K * near / m.zcb(t, T, x)) + 0.5 * spread * spread) / spread;
            const Real far = -1e8 * near * norm_pdf(at) / spread;
            simm::Sensitivities s;
            simm::add_bond(table, s, T - t, far);
            simm::add_bond(table, s, left, 1e8 * near * norm_cdf(at) - far);
            simm::add_vega(table, s, left, 1e8 * near * norm_pdf(at) * (spread - at));
            exact += simm::two_sided_interest_rate_margin(s, table).received.total() / static_cast<Real>(ahead.paths);
        }
        EXPECT_NEAR(mean_at(ahead, i), exact, 0.03 * exact);
    }

    TEST(SimmScript, TheVegaGoesToTheExpiryOfEachOption)
    {
        // Two caplets on P(e, e + 1), in years 1 and 5, one script; each has
        // the vega of the option alone, at its own vertex.
        const HullWhiteCurveModel m = model();
        const ValuationContext ctx{kToday};
        const auto option = [](int e)
        { return year(e) + "\n    pays 10000 * max(0.96 - df(" + year(e + 1) + "), 0)\n"; };
        const auto closed = [&](Time e)
        {
            const Real G = m.G(e, e + 1.0), sd = G * std::sqrt(m.y(e)), P1 = m.discount().discount(e);
            const Real F = m.discount().discount(e + 1.0) / P1;
            return 10000.0 * P1 * F * norm_pdf((std::log(F / 0.96) + 0.5 * sd * sd) / sd) * sd;
        };
        const simm::Sensitivities both = today(*make_script_future_value(option(1) + option(5), ctx, m));
        for (std::size_t v = 0; v < simm::vertices; ++v)
        {
            const Time at = simm::margin_table().vertex_years[v];
            const Real expected = at == 1.0 || at == 5.0 ? closed(at) : 0.0;
            EXPECT_NEAR(both.vega[v], expected, 0.02 * closed(5.0)) << at;
        }
    }

    TEST(SimmScript, ATargetRedemptionHasTheSensitivitiesOfItsBumpedPrice)
    {
        // Its life depends on a sum of coupons: a condition on a variable.
        const auto script = []
        {
            std::string s = year(1) + "\n    alive = 1\n    total = 0\n    fixing = 1 / df(" + year(2) + ") - 1\n";
            for (int k = 2; k <= 6; ++k)
                s += year(k) + "\n    coupon = max(fixing - 0.02, 0)\n    total = total + coupon\n    pays alive * 1000 * (coupon - 0.015)\n"
                               "    if total > 0.05 then\n        alive = 0\n    endIf\n    fixing = 1 / df(" +
                     year(k + 1) + ") - 1\n";
            return s;
        }();
        const ValuationContext ctx{kToday};
        ScriptExposureSettings settings;
        settings.pricing_paths = 200000;
        settings.sensitivity_paths = 60000;
        const auto price = [&](Real rate, Real sigma)
        {
            const HullWhiteCurveModel m = model(rate, sigma);
            return make_script_future_value(script, ctx, m, settings)->value_today();
        };
        const HullWhiteCurveModel m = model();
        const simm::Sensitivities got = today(*make_script_future_value(script, ctx, m, settings));
        const Real h = 2e-3, delta = (price(kRate + h, kSigma) - price(kRate - h, kSigma)) / (2.0 * h) * 1e-4;
        const Real vega = (price(kRate, 1.1 * kSigma) - price(kRate, 0.9 * kSigma)) / 0.2;
        EXPECT_NEAR(sum(got.delta), delta, 0.03 * std::abs(delta));
        EXPECT_NEAR(sum(got.vega), vega, 0.05 * std::abs(vega));
    }

    TEST(SimmScript, AConditionDecidedIsAFactOnEveryPath)
    {
        // hit is set in year 1; year 5 then pays 10 M (P(5, 10) - 0.7) or
        // nothing: from year 1 on, two bonds or nothing, exactly. Whatever
        // the units the condition is written in.
        const HullWhiteCurveModel m = model();
        const simm::MarginTable table = simm::margin_table();
        const Real level = 1.0 / m.zcb(1.0, 2.0, 0.0) - 1.0;
        std::vector<Real> today;
        for (const Real unit : {1.0, 1e-2, 1e6})
        {
            const std::string script = year(1) + "\n    hit = 0\n    if " + number(unit) + " * (1 / df(" + year(2) +
                                       ") - 1) < " + number(unit * level) + " then\n        hit = 1\n    endIf\n" +
                                       year(5) + "\n    if hit = 1 then\n        pays 10000000 * (df(" + year(10) +
                                       ") - 0.7)\n    endIf\n";
            const ExposurePaths got = scripted(m, script);
            today.push_back(got.simm_today.total());
            const std::size_t n = got.dates();
            const Time H = got.times.back();
            const auto state = [&](std::size_t p, std::size_t i)
            {
                const Real bond = m.discount().discount(H) / got.discount_weight[p * n + i];
                return -std::log(bond / m.zcb(got.times[i], H, 0.0)) / m.G(got.times[i], H);
            };
            std::size_t fixing = 0;
            while (got.times[fixing] < 1.0 - 1e-9)
                ++fixing;
            for (std::size_t i = fixing + 1; got.times[i] < 4.5; i += 5)
            {
                const Time t = got.times[i];
                Real squares = 0.0, scale = 0.0, dead = 0.0;
                std::size_t alive = 0;
                for (std::size_t p = 0; p < got.paths; ++p)
                {
                    if (state(p, fixing) >= 0.0)
                    {
                        dead = std::max(dead, got.simm[p * n + i]);
                        continue;
                    }
                    simm::Sensitivities left;
                    simm::add_bond(table, left, 10.0 - t, 1e7 * m.zcb(t, 10.0, state(p, i)));
                    simm::add_bond(table, left, 5.0 - t, -0.7e7 * m.zcb(t, 5.0, state(p, i)));
                    const Real exact = simm::two_sided_interest_rate_margin(left, table).received.total();
                    squares += std::pow(got.simm[p * n + i] - exact, 2);
                    scale += exact;
                    ++alive;
                }
                const Real count = static_cast<Real>(alive);
                EXPECT_EQ(dead, 0.0) << unit << " " << t;
                EXPECT_LT(std::sqrt(squares / count), 0.03 * scale / count) << unit << " " << t;
            }
        }
        EXPECT_NEAR(today[1], today[0], 1e-6 * today[0]);
        EXPECT_NEAR(today[2], today[0], 1e-6 * today[0]);
    }

    TEST(SimmScript, CompoundConditionsHaveTheSensitivityOfTheirIntegral)
    {
        // One event in year 2: the price is an integral over one Gaussian,
        // which a parallel move of the curve is taken on.
        const HullWhiteCurveModel m = model();
        const Time e = 2.0;
        const std::string far = "df(" + year(7) + ")", near = "df(" + year(3) + ")";
        struct Case
        {
            std::string body;
            std::function<Real(Real, Real)> pays; // of P(2, 7) and P(2, 3)
        };
        const auto when = [](const std::string &condition)
        { return "    if " + condition + " then\n        pays 100\n    endIf\n"; };
        const std::vector<Case> cases = {
            {when(far + " > 0.8 and " + far + " < 0.84"), [](Real x, Real)
             { return x > 0.8 && x < 0.84 ? 100.0 : 0.0; }},
            {when(far + " < 0.79 or " + near + " > 0.97"), [](Real x, Real y)
             { return x < 0.79 || y > 0.97 ? 100.0 : 0.0; }},
            {"    if " + far + " <= 0.82 then\n        pays 100\n    else\n        if " + near +
                 " > 0.965 then\n            pays 40\n        endIf\n    endIf\n",
             [](Real x, Real y)
             { return x <= 0.82 ? 100.0 : y > 0.965 ? 40.0
                                                    : 0.0; }},
            // One threshold, three times.
            {when(far + " > 0.82 and " + far + " >= 0.82 and 0.82 < " + far), [](Real x, Real)
             { return x > 0.82 ? 100.0 : 0.0; }},
            // Two blocks, of which one runs.
            {when(far + " > 0.82") + "    if " + far + " <= 0.82 then\n        pays 30\n    endIf\n", [](Real x, Real)
             { return x > 0.82 ? 100.0 : 30.0; }},
            // A few paths far from the threshold.
            {"    x = " + far + " - 0.82\n    if " + near + " > 0.975 then\n        x = 1000\n    endIf\n" + when("x > 0"),
             [](Real x, Real y)
             { return y > 0.975 || x > 0.82 ? 100.0 : 0.0; }},
            // A variable that stays on its threshold on one side.
            {"    v = max(" + far + " - 0.82, 0)\n" + when("v > 0"), [](Real x, Real)
             { return x > 0.82 ? 100.0 : 0.0; }},
            {"    v = min(" + far + " - 0.82, 0)\n" + when("v < 0"), [](Real x, Real)
             { return x < 0.82 ? 100.0 : 0.0; }},
        };
        const Real sd = std::sqrt(m.y(e));
        for (const Case &c : cases)
        {
            const auto price = [&](Real move)
            {
                constexpr int n = 200000;
                const auto bond = [&](Time T, Real z)
                {
                    const Real s = m.G(e, T) * sd;
                    return std::exp(-(kRate + move) * (T - e) - s * z - 0.5 * s * s);
                };
                Real total = 0.0;
                for (int k = 0; k < n; ++k)
                {
                    const Real z = -8.0 + 16.0 * (k + 0.5) / n;
                    total += norm_pdf(z) * c.pays(bond(7.0, z), bond(3.0, z)) * 16.0 / n;
                }
                return total * std::exp(-(kRate + move) * e);
            };
            const Real h = 5e-4, exact = (price(h) - price(-h)) / (2.0 * h) * 1e-4;
            ScriptExposureSettings settings;
            settings.sensitivity_paths = 200000;
            const Real got = sum(
                today(*make_script_future_value(year(2) + "\n" + c.body, ValuationContext{kToday}, m, settings)).delta);
            EXPECT_NEAR(got, exact, 0.03 * std::abs(exact) + 0.002) << c.body;
        }
    }

    TEST(SimmScript, TwoExclusiveRightsAreOneThreshold)
    {
        const HullWhiteCurveModel m = model();
        const std::string v = remaining(2, par_rate(m)), pays = " then\n        if exercise(max(v, 0), v) then\n"
                                                                "            pays max(v, 0)\n        endIf\n    endIf\n";
        const ValuationContext ctx{kToday};
        const auto twice = make_script_future_value(
            year(2) + "\n    v = " + v + "\n    if v > 0" + pays + "    if v <= 0" + pays, ctx, m);
        const auto once = make_script_future_value(year(2) + "\n    pays max(" + v + ", 0)\n", ctx, m);
        EXPECT_NEAR(sum(today(*twice).delta), sum(today(*once).delta), 0.03 * std::abs(sum(today(*once).delta)));
    }

    TEST(SimmScript, ABranchWithNoValueOnItsOtherSideIsRefusedByName)
    {
        const HullWhiteCurveModel m = model();
        const std::string script = year(1) + "\n    x = df(" + year(2) + ") - 0.96\n    y = 0\n    if x > 0 then\n" +
                                   "        y = sqrt(x)\n    endIf\n    pays 1000 * y\n";
        try
        {
            today(*make_script_future_value(script, ValuationContext{kToday}, m));
            FAIL() << "accepted";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("guards an amount"), std::string::npos) << e.what();
        }
    }

    TEST(SimmScript, TheMarginMovesNoValueAndReplaysOnAnyNumberOfThreads)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(bermudan_script(par_rate(m)), ValuationContext{kToday}, m));
        ExposureSimulationSettings s;
        s.paths = 1000;
        s.seed = 7;
        const ExposurePaths without = engine.simulate(s);
        s.simm = true;
        const ExposurePaths with = engine.simulate(s);
        EXPECT_EQ(with.trade_values, without.trade_values);
        ThreadPool pool;
        pool.start(4);
        EXPECT_EQ(engine.simulate(s, &pool).simm, with.simm);
        EXPECT_EQ(scripted(m, bermudan_script(par_rate(m))).simm_today.total(), with.simm_today.total());
        s.simm = false;
        EXPECT_EQ(engine.simulate(s).trade_values, without.trade_values);

        // A run refused in between leaves nothing behind.
        s.simm = true;
        const std::vector<Real> margin = engine.simulate(s).simm;
        ExposureSimulationSettings refused = s;
        refused.simm = false;
        refused.pilot_paths = 60000;
        refused.memory_limit_bytes = std::size_t{70} << 20;
        try
        {
            engine.simulate(refused);
            FAIL() << "not refused";
        }
        catch (const InvalidInput &e)
        {
            // Once the sensitivities are dropped, not before.
            EXPECT_NE(std::string(e.what()).find("regressions fitted on it"), std::string::npos) << e.what();
        }
        EXPECT_EQ(engine.simulate(s).simm, margin);

        // What the sensitivities need counts in the engine's memory limit.
        const auto trade = make_script_future_value(bermudan_script(par_rate(m)), ValuationContext{kToday}, m);
        trade->bind(without.times);
        const std::size_t before = trade->fit_memory(10000);
        trade->request_sensitivities(true);
        EXPECT_GT(trade->fit_memory(10000), before);
        trade->request_sensitivities(false);
        EXPECT_EQ(trade->fit_memory(10000), before);
    }
} // namespace quantModeling
