#include <gtest/gtest.h>

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/script_future_value.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/scripting/script_error.hpp"
#include "support/rate_scripts.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

// Lot X4b of blueprint/wp/23-xva.md: the exposure of a trade written as a
// script. The oracle is the same trade as a native instrument: a swap in
// closed form, a Bermudan by the regression of lot X4a.

namespace quantModeling
{
    namespace
    {
        const Date kToday = Date::from_iso("2024-06-03");
        ValuationContext ctx()
        {
            return ValuationContext{kToday};
        }

        /// Year k on the script's calendar: exactly t = k under ACT/365F.
        std::string year(int k)
        {
            return (kToday + 365 * k).to_iso();
        }

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.04));
        }

        Real par_rate(const HullWhiteCurveModel &m, Time start, Time tenor)
        {
            return value_swap(make_swap(start, tenor, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                .par_rate;
        }

        /**
         * A payer swap of 100, annual on both legs, from `start` to `end`
         * (whole years), as a script: on each coupon date it pays the
         * floating coupon fixed a year earlier against the fixed one, and
         * fixes the next, 1 / df(next date) - 1, in the variable `libor`.
         * A coupon starting today is known today.
         */
        std::string swap_script(const HullWhiteCurveModel &m, int start, int end, Real fixed_rate)
        {
            std::string script;
            if (start > 0)
                script += year(start) + "\n    libor = 1 / df(" + year(start + 1) + ") - 1\n";
            for (int k = start + 1; k <= end; ++k)
            {
                script += year(k) + "\n";
                if (k == 1 && start == 0)
                    script += "    pays 100 * (" +
                              std::to_string(1.0 / m.discount().discount(1.0) - 1.0 - fixed_rate) + ")\n";
                else
                    script += "    pays 100 * (libor - " + std::to_string(fixed_rate) + ")\n";
                if (k < end)
                    script += "    libor = 1 / df(" + year(k + 1) + ") - 1\n";
            }
            return script;
        }

        ExposureSimulationSettings settings(std::size_t paths)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = 7;
            s.keep_cashflows = true;
            return s;
        }

        /// A trade whose "value" is the state: how a test reads the paths.
        class StateOfThePath final : public FutureValue
        {
          public:
            explicit StateOfThePath(Time maturity)
                : maturity_(maturity) {}
            std::vector<Time> event_times() const override { return {maturity_}; }
            Time maturity() const override { return maturity_; }
            Real value_today() const override { return 0.0; }
            void bind(const std::vector<Time> &) override {}
            Real value(std::size_t i, const Real *state) const override { return state[i]; }
            Real cashflow(std::size_t, const Real *) const override { return 0.0; }

          private:
            Time maturity_;
        };

        Real maximum(const std::vector<Real> &v)
        {
            return *std::max_element(v.begin(), v.end());
        }

        Real worst_gap(const std::vector<Real> &a, const std::vector<Real> &b)
        {
            Real worst = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
                worst = std::max(worst, std::abs(a[i] - b[i]));
            return worst;
        }
    } // namespace

    TEST(ExposureScript, ASwapWrittenAsAScriptPaysAndIsWorthWhatTheSwapIs)
    {
        const HullWhiteCurveModel m = model();
        // Six decimals in the script: the same rate on both sides.
        const Real K = std::stod(std::to_string(par_rate(m, 0.0, 6.0)));
        HullWhiteExposureEngine engine(m);
        engine.add(make_swap(0.0, 6.0, K, 1, 1, 100.0, true));
        engine.add(make_script_future_value(swap_script(m, 0, 6, K), ctx(), m));
        const ExposurePaths paths = engine.simulate(settings(20000));
        EXPECT_EQ(paths.pilot_paths, 80000u);

        // The same coupons on the same paths: df() read off the state is
        // the model's zero-coupon bond.
        const std::size_t n = paths.dates();
        for (std::size_t c = 0; c < paths.paths * n; c += 13)
            ASSERT_NEAR(paths.trade_cashflows[1][c], paths.trade_cashflows[0][c], 2e-4)
                << "path " << c / n << ", t=" << paths.times[c % n];
        // Today's value: the script's own Monte-Carlo price, against 0 for a
        // par swap.
        EXPECT_NEAR(paths.trade_values_today[1], paths.trade_values_today[0], 0.08);

        // The exposure of the script is the swap's, within the Monte-Carlo
        // error of the regression (as the twin of lot X4a). Between two
        // coupon dates the value depends on the coupon already fixed: the
        // script's variable `libor` is a regressor.
        const ExposureStatistics exact = exposure_statistics(paths, {0}, 0.99);
        const ExposureStatistics script = exposure_statistics(paths, {1}, 0.99);
        EXPECT_LT(worst_gap(script.ee, exact.ee), 0.02 * maximum(exact.ee));
        EXPECT_LT(worst_gap(script.pfe, exact.pfe), 0.04 * maximum(exact.pfe));
        Real gap = 0.0, scale = 0.0;
        for (std::size_t c = 0; c < paths.paths * n; ++c)
        {
            const Real d = paths.trade_values[1][c] - paths.trade_values[0][c];
            gap += d * d;
            scale += paths.trade_values[0][c] * paths.trade_values[0][c];
        }
        EXPECT_LT(std::sqrt(gap / scale), 0.04);
    }

    TEST(ExposureScript, ABermudanWrittenAsAScriptHasTheExposureOfTheNativeOneUntilExercised)
    {
        const HullWhiteCurveModel m = model();
        const Real K = std::stod(std::to_string(par_rate(m, 1.0, 5.0)));
        // The right, on years 1 to 5, to receive the value of what is left of
        // a payer swap ending in year 6 — cash-settled: once exercised the
        // trade is over, which the script records in `done`.
        // Swap value at year e: 1 - df(end) - K Σ df(coupon dates).
        std::string script;
        for (int e = 1; e <= 5; ++e)
        {
            std::string value = "1 - df(" + year(6) + ")";
            for (int k = e + 1; k <= 6; ++k)
                value += " - " + std::to_string(K) + " * df(" + year(k) + ")";
            script += year(e) + "\n    value = 100 * (" + value +
                      ")\n    if exercise(max(value, 0), value) then\n        pays max(value, 0)\n        done = 1\n"
                      "    endIf\n";
        }
        // A last date, after every exercise date, with nothing on it: the
        // grid then runs as long as the native trade's.
        script += year(6) + "\n    done = done\n";

        std::vector<Time> exercise;
        for (int e = 1; e <= 5; ++e)
            exercise.push_back(static_cast<Time>(e));
        const BermudanSwaption native{make_swap(1.0, 5.0, K, 1, 1, 100.0, true), exercise};
        const Real lattice = hull_white_bermudan_swaption(native, m);

        HullWhiteExposureEngine engine(m);
        engine.add(native);
        engine.add(make_script_future_value(script, ctx(), m));
        const ExposurePaths paths = engine.simulate(settings(20000));
        const std::size_t n = paths.dates();

        // Today: the script's Longstaff-Schwartz price, a lower bound close
        // to the lattice.
        EXPECT_LT(paths.trade_values_today[1], lattice * 1.01);
        EXPECT_GT(paths.trade_values_today[1], lattice * 0.97);

        const ExposureStatistics a = exposure_statistics(paths, {0});
        const ExposureStatistics b = exposure_statistics(paths, {1});
        std::size_t first = 0;
        while (paths.times[first] < 1.0 - 1e-9)
            ++first;
        // Until the first exercise date both are the same option.
        for (std::size_t i = 0; i < first; ++i)
        {
            EXPECT_NEAR(b.discounted_ee[i], a.discounted_ee[i], 0.03 * lattice) << paths.times[i];
            EXPECT_GE(b.discounted_ene[i], -0.01 * lattice);
        }
        // Cash-settled: the script pays the swap's value once and is then
        // worth nothing, where the native one becomes the swap.
        std::size_t exercised = 0;
        for (std::size_t p = 0; p < paths.paths; ++p)
        {
            std::size_t paid = n;
            for (std::size_t i = 0; i < n; ++i)
                if (paths.trade_cashflows[1][p * n + i] != 0.0)
                {
                    ASSERT_EQ(paid, n) << "paid twice";
                    ASSERT_GT(paths.trade_cashflows[1][p * n + i], 0.0);
                    paid = i;
                }
            if (paid == n)
                continue;
            ++exercised;
            for (std::size_t i = paid; i < n; ++i)
                ASSERT_EQ(paths.trade_values[1][p * n + i], 0.0);
        }
        EXPECT_GT(exercised, paths.paths / 3);
        EXPECT_LT(exercised, paths.paths);
    }

    TEST(ExposureScript, ExerciseIsARegimeWithoutAFlagInTheScript)
    {
        // The same cash-settled Bermudan with and without its own `done`
        // flag: the regimes are the same, so are the exposures, to the bit
        // (WP 23 §20, A5). Before, the unflagged one kept a value after its
        // exercise.
        const HullWhiteCurveModel m = model();
        const std::string K = std::to_string(par_rate(m, 1.0, 5.0));
        std::string flagged, bare;
        for (int e = 1; e <= 5; ++e)
        {
            std::string value = "1 - df(" + year(6) + ")";
            for (int k = e + 1; k <= 6; ++k)
                value += " - " + K + " * df(" + year(k) + ")";
            const std::string head = year(e) + "\n    value = 100 * (" + value +
                                     ")\n    if exercise(max(value, 0), value) then\n        pays max(value, 0)\n";
            flagged += head + "        done = 1\n    endIf\n";
            bare += head + "    endIf\n";
        }
        flagged += year(6) + "\n    done = done\n";
        bare += year(6) + "\n    value = value\n";

        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(flagged, ctx(), m));
        engine.add(make_script_future_value(bare, ctx(), m));
        const ExposurePaths paths = engine.simulate(settings(5000));
        EXPECT_EQ(paths.trade_values[0], paths.trade_values[1]);
        EXPECT_EQ(paths.trade_cashflows[0], paths.trade_cashflows[1]);
        const std::size_t n = paths.dates();
        std::size_t exercised = 0;
        for (std::size_t p = 0; p < paths.paths; ++p)
        {
            bool over = false;
            for (std::size_t i = 0; i < n; ++i)
            {
                over = over || paths.trade_cashflows[1][p * n + i] != 0.0;
                if (over)
                {
                    ASSERT_EQ(paths.trade_values[1][p * n + i], 0.0);
                }
            }
            exercised += over;
        }
        EXPECT_GT(exercised, paths.paths / 3);
    }

    TEST(ExposureScript, SameBitsWhateverTheNumberOfThreadsAndDateByDate)
    {
        const HullWhiteCurveModel m = model();
        const std::string script = swap_script(m, 1, 4, 0.04);
        const auto run = [&](ThreadPool *pool)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(script, ctx(), m), -2.0);
            ExposureSimulationSettings s = settings(1500);
            s.pilot_paths = 4000;
            return engine.simulate(s, pool);
        };
        const ExposurePaths serial = run(nullptr);
        ThreadPool many;
        many.start(6);
        const ExposurePaths parallel = run(&many);
        EXPECT_EQ(parallel.trade_values, serial.trade_values);
        EXPECT_EQ(parallel.trade_cashflows, serial.trade_cashflows);
        // A forward-starting swap pays nothing before its first coupon.
        const std::size_t n = serial.dates();
        for (std::size_t i = 0; i < n && serial.times[i] < 2.0 - 1e-9; ++i)
            EXPECT_EQ(serial.trade_cashflows[0][i], 0.0);
    }

    TEST(ExposureScript, TheFitsMemoryCountsAgainstTheEnginesLimit)
    {
        // Seven variables carried over forty quarterly events: the fit keeps
        // every pilot path's flows by date and its variables after each
        // event, more than the pilot's own state and deflator.
        const HullWhiteCurveModel m = model();
        constexpr std::size_t kEvents = 40, kVariables = 7, kPilot = 4000;
        std::string script;
        for (std::size_t e = 1; e <= kEvents; ++e)
        {
            script += (kToday + static_cast<int>(91 * e)).to_iso() + "\n";
            for (std::size_t v = 0; v < kVariables; ++v)
                script += "    v" + std::to_string(v) + " = df(" +
                          (kToday + static_cast<int>(91 * (e + v + 1))).to_iso() + ")\n";
            script += "    pays v0 - v6\n";
        }
        ScriptExposureSettings quick;
        quick.pricing_paths = 1000; // today's value is not what is tested
        const auto run = [&](std::size_t limit)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(script, ctx(), m, quick));
            ExposureSimulationSettings s;
            s.paths = 100;
            s.pilot_paths = kPilot;
            s.memory_limit_bytes = limit;
            return engine.simulate(s);
        };
        const ExposurePaths free_run = run(std::size_t{4} << 30);
        const std::size_t n = free_run.dates(), cell = sizeof(Real);
        const std::size_t pilot = 2 * kPilot * n * cell;
        const std::size_t kept = kPilot * (n + kEvents * kVariables) * cell;
        ASSERT_GT(kept, pilot);
        // Room for the cube, the pilot and what the fit keeps, but not for
        // its regressions: refused before a path is drawn. Counting the
        // pilot's matrices alone, as until 2026-12-19, it ran.
        EXPECT_THROW(run(pilot + kept), InvalidInput);
        // And what it is said to need is enough, with the same numbers.
        std::unique_ptr<FutureValue> trade = make_script_future_value(script, ctx(), m, quick);
        trade->bind(free_run.times);
        const std::size_t needed = pilot + trade->fit_memory(kPilot);
        EXPECT_GT(needed, pilot + kept);
        EXPECT_LT(needed, 2 * (pilot + kept)); // a bound, not a blank cheque
        EXPECT_THROW(run(needed - 1), InvalidInput);
        EXPECT_EQ(run(needed).trade_values, free_run.trade_values);
    }

    TEST(ExposureScript, TodaysValueCarriesItsMonteCarloError)
    {
        // A swap starting in one year, whose closed form is the oracle of
        // both the value and its error.
        const HullWhiteCurveModel m = model();
        const std::string script = swap_script(m, 1, 4, 0.035);
        const Real exact =
            value_swap(make_swap(1.0, 3.0, 0.035, 1, 1, 100.0, true), MultiCurve{m.discount(), m.projection()}).npv;
        Real sum = 0.0, sum2 = 0.0, reported = 0.0;
        constexpr int kSeeds = 24;
        for (int seed = 1; seed <= kSeeds; ++seed)
        {
            ScriptExposureSettings s;
            s.pricing_paths = 4000;
            s.seed = static_cast<std::uint64_t>(seed);
            const auto trade = make_script_future_value(script, ctx(), m, s);
            ASSERT_GT(trade->value_today_error(), 0.0);
            const Real gap = trade->value_today() - exact;
            sum += gap;
            sum2 += gap * gap;
            reported += trade->value_today_error() / kSeeds;
        }
        const Real mean = sum / kSeeds;
        const Real dispersion = std::sqrt((sum2 - kSeeds * mean * mean) / (kSeeds - 1));
        // Three sampling standard deviations of a dispersion over 24 seeds,
        // 1 / sqrt(2 x 23) = 15 %: [0.56, 1.44], as in testXvaReport.cpp.
        EXPECT_GT(dispersion / reported, 0.56);
        EXPECT_LT(dispersion / reported, 1.44);
        EXPECT_LT(std::abs(mean), 4.0 * reported / std::sqrt(Real{kSeeds}));

        // On the cube: the script's error for the position held, zero for a
        // value in closed form.
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(script, ctx(), m), -2.0);
        engine.add(make_swap(1.0, 3.0, 0.035, 1, 1, 100.0, true));
        ExposureSimulationSettings few = settings(200);
        few.pilot_paths = 2000;
        const ExposurePaths paths = engine.simulate(few);
        ASSERT_EQ(paths.trade_values_today_error.size(), 2u);
        EXPECT_EQ(paths.trade_values_today_error[0],
                  2.0 * make_script_future_value(script, ctx(), m)->value_today_error());
        EXPECT_EQ(paths.trade_values_today_error[1], 0.0);
    }

    TEST(ExposureScript, RejectsWhatTheEngineCannotSimulate)
    {
        const HullWhiteCurveModel m = model();
        // An equity: the engine simulates rates only.
        EXPECT_THROW(make_script_future_value(year(1) + "\n    pays max(spot() - 100, 0)\n", ctx(), m),
                     InvalidInput);
        // Not a script.
        EXPECT_THROW(make_script_future_value("pays 1", ctx(), m), scripting::ScriptError);
        // More variables than a regression takes.
        std::string many = year(1) + "\n";
        for (int v = 0; v < 8; ++v)
            many += "    v" + std::to_string(v) + " = df(" + year(2) + ")\n";
        many += year(2) + "\n    pays v0\n";
        EXPECT_THROW(make_script_future_value(many, ctx(), m), InvalidInput);
        ScriptExposureSettings few;
        few.pricing_paths = 10;
        EXPECT_THROW(make_script_future_value(year(1) + "\n    pays 1\n", ctx(), m, few), InvalidInput);

        // A zero-coupon bond: worth P(0, 2) today, and P(t, 2 | x) at t —
        // the regression of one certain payment recovers the bond.
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(year(2) + "\n    pays 100\n", ctx(), m));
        const ExposurePaths paths = engine.simulate(settings(5000));
        // (Today's value is the script's Monte-Carlo price: the bank account
        // it is discounted with is simulated.)
        EXPECT_NEAR(paths.trade_values_today[0], 100.0 * m.discount().discount(2.0), 0.01);
        const ExposureStatistics s = exposure_statistics(paths);
        for (std::size_t i = 0; i + 1 < s.times.size(); ++i)
            EXPECT_NEAR(s.discounted_ee[i], 100.0 * m.discount().discount(2.0),
                        4.0 * s.discounted_ee_error[i] + 0.02);
        EXPECT_EQ(s.discounted_ee.back(), 0.0); // paid: nothing left
    }

    TEST(ExposureScript, TheHistoricalRunAfterThePricingOneIsThatOfAFreshEngine)
    {
        // The API's order: the pricing scenarios, then the historical ones on
        // the same engine and grid. Each run has a pilot of its own, and its
        // values must be read off the regressions fitted on that pilot.
        const HullWhiteCurveModel m = model();
        const std::string script = swap_script(m, 0, 6, 0.04);
        const ExposureSimulationSettings pricing = settings(4000);
        ExposureSimulationSettings historical = pricing;
        historical.historical = HistoricalRateDynamics{1.0, 0.0, 0.006};
        HullWhiteExposureEngine fresh(m), reused(m);
        fresh.add(make_script_future_value(script, ctx(), m));
        reused.add(make_script_future_value(script, ctx(), m));

        const ExposurePaths first = reused.simulate(pricing);
        const ExposurePaths expected = fresh.simulate(historical), again = reused.simulate(historical);
        ASSERT_EQ(expected.times, again.times);
        EXPECT_EQ(fresh.pilot_dispersion(), reused.pilot_dispersion());
        EXPECT_EQ(expected.trade_values[0], again.trade_values[0]);
        // And back.
        EXPECT_EQ(first.trade_values[0], reused.simulate(pricing).trade_values[0]);
    }

    // ── Bonds take the noise off the flows (#956) ────────────────────────────

    TEST(ExposureScript, UnderACsaTheEepeOfASwapIsItsClosedForms)
    {
        // What a CSA leaves is the move of the value over ten days; EEPE keeps
        // the running maximum, so one noisy date of the regression shows in
        // it. Without the controls it is up to 33 % too high on these
        // dynamics (`script_regression_bias margined`).
        const HullWhiteCurveModel m = model();
        const Real rate = 0.0408;
        const auto margined = [&](std::unique_ptr<FutureValue> trade, std::uint64_t seed)
        {
            ExposureSimulationSettings s = settings(5000);
            s.seed = seed;
            s.grid.margin_period_of_risk = Csa{}.margin_period_of_risk;
            s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
            HullWhiteExposureEngine engine(m);
            engine.add(std::move(trade));
            CollateralSettings withheld;
            withheld.cashflows = MarginPeriodCashflows::Withheld;
            return exposure_statistics(collateralise(engine.simulate(s), Csa{}, {}, withheld));
        };
        Real without = 0.0;
        for (const std::uint64_t seed : {1u, 3u, 6u})
        {
            SCOPED_TRACE(seed);
            const std::string script = swap_script(m, 0, 10, rate);
            ScriptExposureSettings plain;
            plain.bond_controls = false;
            const ExposureStatistics exact = margined(make_future_value(make_swap(0.0, 10.0, rate, 1, 1, 100.0), m), seed),
                                     with = margined(make_script_future_value(script, ctx(), m), seed),
                                     noisy = margined(make_script_future_value(script, ctx(), m, plain), seed);
            EXPECT_NEAR(with.eepe, exact.eepe, 0.01 * exact.eepe);
            EXPECT_NEAR(maximum(with.pfe), maximum(exact.pfe), 0.01 * maximum(exact.pfe));
            without = std::max(without, std::abs(noisy.eepe / exact.eepe - 1.0));
        }
        EXPECT_GT(without, 0.02);
    }

    TEST(ExposureScript, TheBondControlsLeaveWhatIsEstimated)
    {
        // Neither a cap nor an option on a bond is a combination of bonds: with
        // and without the controls the regression estimates the same thing,
        // here against a pilot ten times larger without them. Their mean gap
        // over the paths, at the worst date, is what a control whose mean is
        // not zero would show. The option pays on the last date of the grid
        // only, where the discount factor is known and the state is the
        // control (#978): it is held to its closed form.
        const HullWhiteCurveModel m = model();
        std::string cap;
        for (int k = 1; k <= 6; ++k)
            cap += year(k) + "\n" + (k > 1 ? "    pays 100 * max(libor - 0.04, 0)\n" : "    strike = 0.04\n") +
                   (k < 6 ? "    libor = 1 / df(" + year(k + 1) + ") - 1\n" : "");
        const std::string option = year(5) + "\n    pays 100 * max(df(" + year(10) + ") - 0.8, 0)\n";
        const auto run = [&](const std::string &script, bool controls, std::size_t pilot, bool historical)
        {
            ScriptExposureSettings t;
            t.bond_controls = controls;
            ExposureSimulationSettings s = settings(2000);
            s.pilot_paths = pilot;
            if (historical)
                s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(script, ctx(), m, t));
            return engine.simulate(s);
        };
        const auto worst_mean_gap = [](const ExposurePaths &a, const ExposurePaths &b)
        {
            const std::size_t n = a.times.size(), N = a.trade_values[0].size() / n;
            Real worst = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                Real gap = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                    gap += (a.trade_values[0][p * n + i] - b.trade_values[0][p * n + i]) / static_cast<Real>(N);
                worst = std::max(worst, std::abs(gap));
            }
            return worst;
        };
        for (const bool historical : {false, true})
        {
            SCOPED_TRACE(historical ? "historical" : "pricing");
            const ExposurePaths large = run(cap, false, 400000, historical);
            EXPECT_LT(worst_mean_gap(run(cap, true, 40000, historical), large), 0.01 * large.trade_values_today[0]);
            HullWhiteExposureEngine engine(m);
            engine.add(std::make_unique<testing_support::BondOption>(m, 5.0, 10.0, 0.8, 1));
            ExposureSimulationSettings s = settings(2000);
            if (historical)
                s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
            const ExposurePaths exact = engine.simulate(s);
            EXPECT_LT(worst_mean_gap(run(option, true, 40000, historical), exact), 0.01 * exact.trade_values_today[0]);
        }
    }

    TEST(ExposureScript, UnderACsaTheEepeOfAnOptionPaidOnTheLastDateIsItsClosedForms)
    {
        // The discount factor to the last date of the grid is known under the
        // engine's measure: no bond controls what is paid there, and the EEPE
        // was 11 to 41 % too high on these seeds (#978;
        // `script_regression_bias terminal`).
        const HullWhiteCurveModel m = model();
        const Real strike = 0.818731;
        const std::string script =
            year(5) + "\n    pays 100 * max(" + std::to_string(strike) + " - df(" + year(10) + "), 0)\n";
        const auto eepe = [&](std::unique_ptr<FutureValue> trade, std::uint64_t seed)
        {
            ExposureSimulationSettings s = settings(5000);
            s.seed = seed;
            s.pilot_paths = 40000;
            s.grid.margin_period_of_risk = Csa{}.margin_period_of_risk;
            s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
            HullWhiteExposureEngine engine(m);
            engine.add(std::move(trade));
            CollateralSettings withheld;
            withheld.cashflows = MarginPeriodCashflows::Withheld;
            return exposure_statistics(collateralise(engine.simulate(s), Csa{}, {}, withheld)).eepe;
        };
        for (const std::uint64_t seed : {1u, 3u, 4u})
        {
            SCOPED_TRACE(seed);
            ScriptExposureSettings plain;
            plain.bond_controls = false;
            const Real exact = eepe(std::make_unique<testing_support::BondOption>(m, 5.0, 10.0, strike, -1), seed);
            EXPECT_NEAR(eepe(make_script_future_value(script, ctx(), m), seed), exact, 0.01 * exact);
            EXPECT_GT(eepe(make_script_future_value(script, ctx(), m, plain), seed), 1.08 * exact);
        }
    }

    TEST(ExposureScript, ARegimeOnOneSideOfTheStatesKeepsItsValue)
    {
        // A flag that records, a month before the option pays, which side of a
        // level the bond is on, and changes nothing of what is paid (#978):
        // calls struck on the side a regime never sees took 0.03 off a mean
        // value of 0.33.
        const HullWhiteCurveModel m = model();
        const Real strike = 0.818731;
        const std::string bond = "df(" + year(10) + ")";
        const std::string script = (kToday + 365 * 5 - 30).to_iso() + "\n    up = 0\n    if " + bond +
                                   " > 0.80 then\n        up = 1\n    endIf\n" + year(5) + "\n    pays 100 * max(" +
                                   std::to_string(strike) + " - " + bond + ", 0)\n";
        ExposureSimulationSettings s = settings(5000);
        s.pilot_paths = 40000;
        s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
        HullWhiteExposureEngine engine(m);
        engine.add(make_script_future_value(script, ctx(), m));
        engine.add(std::make_unique<testing_support::BondOption>(m, 5.0, 10.0, strike, -1));
        const ExposurePaths x = engine.simulate(s);
        const std::size_t n = x.times.size(), N = x.trade_values[0].size() / n;
        for (std::size_t i = 0; i < n; ++i)
        {
            Real gap = 0.0, squares = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real d = x.trade_values[0][p * n + i] - x.trade_values[1][p * n + i];
                gap += d / static_cast<Real>(N);
                squares += d * d / static_cast<Real>(N);
            }
            EXPECT_LT(std::abs(gap), 0.01) << "t = " << x.times[i];
            EXPECT_LT(std::sqrt(squares), 0.08) << "t = " << x.times[i];
        }
    }

    TEST(ExposureScript, ManyEventsThatPayNothingLeaveTheLastDateItsControls)
    {
        // Sixty events a month apart: the bonds to them took every column, and
        // the EEPE was 14 % too high (#978).
        const HullWhiteCurveModel m = model();
        const Real strike = 0.818731;
        std::string script;
        std::vector<Time> dates;
        for (int k = 1; 30 * k < 5 * 365 - 5; ++k)
        {
            dates.push_back(30 * k / 365.0);
            script += (kToday + 30 * k).to_iso() + "\n    seen = df(" + (kToday + 30 * k + 365).to_iso() + ")\n";
        }
        script += year(5) + "\n    pays 100 * max(" + std::to_string(strike) + " - df(" + year(10) + "), 0)\n";
        const auto eepe = [&](bool scripted)
        {
            ExposureSimulationSettings s = settings(10000);
            s.seed = 2;
            s.pilot_paths = 40000;
            s.pilot_coverage = PilotCoverage::PerDate;
            s.grid.margin_period_of_risk = Csa{}.margin_period_of_risk;
            s.historical = HistoricalRateDynamics{0.3, 0.025, 0.008};
            HullWhiteExposureEngine engine(m);
            if (scripted)
                engine.add(make_script_future_value(script, ctx(), m));
            else
                engine.add(std::make_unique<testing_support::BondOption>(m, 5.0, 10.0, strike, -1, dates));
            CollateralSettings withheld;
            withheld.cashflows = MarginPeriodCashflows::Withheld;
            return exposure_statistics(collateralise(engine.simulate(s), Csa{}, {}, withheld)).eepe;
        };
        const Real exact = eepe(false);
        EXPECT_NEAR(eepe(true), exact, 0.04 * exact);
    }

    TEST(ExposureScript, TheBondControlsHoldOnALongScript)
    {
        // Forty quarterly events, more than the controls have columns for.
        const HullWhiteCurveModel m = model();
        std::string script;
        for (int k = 1; k <= 40; ++k)
        {
            const auto date = [](int q)
            { return (kToday + 91 * q).to_iso(); };
            script += date(k) + "\n" + (k > 1 ? "    pays 100 * (libor - 0.0100)\n" : "    strike = 0.01\n") +
                      (k < 40 ? "    libor = 1 / df(" + date(k + 1) + ") - 1\n" : "");
        }
        const auto worst = [&](bool controls)
        {
            // What each fixing pays at the next date is worth, at the fixing,
            // 1 - 1.01 P: the value at the first event is a sum of bonds.
            ScriptExposureSettings t;
            t.bond_controls = controls;
            ExposureSimulationSettings s = settings(2000);
            s.pilot_paths = 20000;
            HullWhiteExposureEngine engine(m);
            engine.add(make_script_future_value(script, ctx(), m, t));
            engine.add(std::make_unique<StateOfThePath>(40 * 91 / 365.0));
            const ExposurePaths x = engine.simulate(s);
            const std::size_t n = x.times.size();
            const Time first = 91 / 365.0;
            const std::size_t i = static_cast<std::size_t>(
                std::lower_bound(x.times.begin(), x.times.end(), first - 1e-9) - x.times.begin());
            Real squares = 0.0;
            for (std::size_t p = 0; p < 2000; ++p)
            {
                const Real state = x.trade_values[1][p * n + i];
                Real exact = 100.0 * (1.0 - m.zcb(first, 40 * 91 / 365.0, state));
                for (int k = 2; k <= 40; ++k)
                    exact -= 1.0 * m.zcb(first, k * 91 / 365.0, state);
                squares += std::pow(x.trade_values[0][p * n + i] - exact, 2) / 2000.0;
            }
            return std::sqrt(squares);
        };
        const Real with = worst(true), without = worst(false);
        EXPECT_LT(with, 0.03);
        EXPECT_LT(with, 0.25 * without);
    }
} // namespace quantModeling
