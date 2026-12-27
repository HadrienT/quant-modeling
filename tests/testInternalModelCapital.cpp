#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

// blueprint/wp/23-xva.md §20, K1 and K2 of #154: the internal models method
// under a stressed calibration (CRE53.7), and its exposure at default of a
// future date path by path.

namespace quantModeling
{
    namespace
    {
        constexpr Real kA = 0.03, kSigma = 0.01;
        constexpr Real kNotional = 100.0;
        constexpr Time kTenor = 5.0;
        constexpr Time kMpor = 10.0 / 250.0;

        HullWhiteCurveModel model(Real sigma = kSigma, const DiscountCurve &curve = DiscountCurve(0.04))
        {
            return HullWhiteCurveModel(kA, sigma, curve);
        }

        Real par_rate(Time tenor = kTenor)
        {
            const HullWhiteCurveModel m = model();
            return value_swap(make_swap(0.0, tenor, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()}).par_rate;
        }

        /// Monthly all along, so that the year after an anniversary has the
        /// dates of the first one.
        ExposureSimulationSettings settings(std::size_t paths, std::uint64_t seed = 42)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            s.grid.weekly_until = 0.0;
            s.grid.monthly_until = 100.0;
            return s;
        }

        ExposurePaths swap_paths(Real sigma, std::size_t paths, std::uint64_t seed = 42, bool payer = true,
                                 bool margined = false)
        {
            const HullWhiteCurveModel m = model(sigma);
            HullWhiteExposureEngine engine(m);
            engine.add(make_swap(0.0, kTenor, par_rate(), 1, 1, kNotional, payer));
            ExposureSimulationSettings s = settings(paths, seed);
            if (margined)
            {
                s.grid = {}; // the margin model needs dates near today
                s.grid.margin_period_of_risk = kMpor;
                s.keep_cashflows = true;
                s.simm = true;
            }
            return engine.simulate(s);
        }

        CapitalInputs capital(FutureExposure future = FutureExposure::ExpectedProfile)
        {
            CapitalInputs in;
            in.method = ExposureMethod::InternalModel;
            in.future_exposure = future;
            in.pd = 0.01;
            in.sector = ba_cva::Sector::Financial;
            in.quality = ba_cva::CreditQuality::InvestmentGrade;
            return in;
        }

        XvaInputs report_inputs(FutureExposure future = FutureExposure::ExpectedProfile, bool csa = false,
                                bool margin = false)
        {
            XvaInputs in;
            in.counterparty = CreditCurve(0.02);
            in.own = CreditCurve(0.01);
            in.borrowing_spread = 0.005;
            in.capital = capital(future);
            if (csa)
            {
                in.csa.emplace();
                in.csa->margin_period_of_risk = kMpor;
            }
            if (margin)
                in.initial_margin.emplace();
            return in;
        }

        std::size_t date_at(const std::vector<Time> &times, Time t)
        {
            std::size_t i = 0;
            while (i + 1 < times.size() && times[i] < t - 1e-9)
                ++i;
            return i;
        }

        /// The figures of the bank at t when the rate state is x: today's
        /// figures of the swap that is left, on the curve of that day. Its
        /// scenarios are another simulation, so this shares nothing with the
        /// regression. `t` is a payment date: nothing fixed is left.
        ExposurePaths paths_from(Time t, Real x, std::size_t inner_paths)
        {
            const HullWhiteCurveModel m = model();
            const Time left = kTenor - t;
            std::vector<Time> events, pillars;
            for (Time e = 1.0; e <= left + 1e-9; e += 1.0)
                events.push_back(e);
            pillars = exposure_grid(left, events, settings(1).grid);
            std::vector<Real> factors;
            for (const Time u : pillars)
                factors.push_back(m.zcb(t, t + u, x));
            const HullWhiteCurveModel then = model(kSigma, DiscountCurve(pillars, factors));
            HullWhiteExposureEngine engine(then);
            engine.add(make_swap(0.0, left, par_rate(), 1, 1, kNotional, true));
            return engine.simulate(settings(inner_paths, 7));
        }

        /// E[.] over x(t) under the t-forward measure, on `nodes` equally
        /// likely scenarios (the midpoints of as many quantile bands).
        struct Nested
        {
            Real ead = 0.0, default_capital = 0.0, cva_capital = 0.0;
            /// EAD of the average of the inner profiles: what
            /// FutureExposure::ExpectedProfile takes, on the same scenarios.
            Real ead_of_the_average = 0.0;
        };
        Nested nested(Time t, std::size_t nodes, std::size_t inner_paths)
        {
            const HullWhiteCurveModel::Transition step = model().transition(0.0, t, t);
            const Real count = static_cast<Real>(nodes);
            Nested out;
            std::vector<Time> times;
            std::vector<Real> ee, bond;
            Real now = 0.0;
            for (std::size_t k = 0; k < nodes; ++k)
            {
                const Real u = (static_cast<Real>(k) + 0.5) / count;
                const Real x = step.drift + std::sqrt(step.variance) * inverse_normal_cdf(u);
                const ExposurePaths paths = paths_from(t, x, inner_paths);
                const CapitalProfile at = projected_capital(paths, capital(), nullptr, false);
                out.ead += at.ead_today / count;
                out.default_capital += at.default_capital_today / count;
                out.cva_capital += at.cva_capital_today / count;
                const ExposureStatistics inner = exposure_statistics(paths);
                times = inner.times;
                ee.resize(times.size(), 0.0);
                bond.resize(times.size(), 0.0);
                for (std::size_t i = 0; i < times.size(); ++i)
                {
                    ee[i] += inner.ee[i] * paths.discount[i] / count;
                    bond[i] += paths.discount[i] / count;
                }
                now += std::max(paths.trade_values_today[0], 0.0) / count;
            }
            for (std::size_t i = 0; i < times.size(); ++i)
                ee[i] /= bond[i];
            out.ead_of_the_average = internal_model_exposure(times, ee, bond, 0.0, now).ead();
            return out;
        }

        void expect_same_profile(const CapitalProfile &a, const CapitalProfile &b)
        {
            EXPECT_EQ(a.ead_today, b.ead_today);
            EXPECT_EQ(a.default_capital_today, b.default_capital_today);
            EXPECT_EQ(a.cva_capital_today, b.cva_capital_today);
            EXPECT_EQ(a.expected_ead, b.expected_ead);
            EXPECT_EQ(a.expected_ead_error, b.expected_ead_error);
            EXPECT_EQ(a.discounted_default_capital, b.discounted_default_capital);
            EXPECT_EQ(a.discounted_capital, b.discounted_capital);
        }
    } // namespace

    // ── K1: the stressed calibration ─────────────────────────────────────────

    TEST(StressedCapital, TheSameParametersChangeNothing)
    {
        for (const auto future : {FutureExposure::ExpectedProfile, FutureExposure::PathByPath})
            for (const bool csa : {false, true})
            {
                const ExposurePaths paths = swap_paths(kSigma, 1500, 42, true, csa);
                const XvaInputs in = report_inputs(future, csa);
                const XvaReport alone = xva_report(paths, in);
                const ExposurePaths again = swap_paths(kSigma, 1500, 42, true, csa);
                const XvaReport with = xva_report(paths, in, nullptr, &again);
                expect_same_profile(*with.capital, *alone.capital);
                EXPECT_EQ(with.kva, alone.kva);
                EXPECT_EQ(with.kva_error, alone.kva_error);
                EXPECT_FALSE(with.capital->stressed_today);
                EXPECT_EQ(std::count(with.capital->stressed.begin(), with.capital->stressed.end(), true), 0);
                ASSERT_TRUE(with.capital_comparison);
                EXPECT_EQ(with.capital_comparison->kva_stressed->value, alone.kva);
                EXPECT_EQ(with.capital_comparison->kva_current->value, alone.kva);
                // Nothing else in the report reads the stressed simulation.
                EXPECT_EQ(with.cva.value, alone.cva.value);
                EXPECT_EQ(with.fca, alone.fca);
            }
        // Under initial margin too, by regression and by SIMM on every path.
        const ExposurePaths paths = swap_paths(kSigma, 1500, 42, true, true);
        for (const auto margin : {XvaInputs::MarginModel::Regression, XvaInputs::MarginModel::SimmPerPath})
        {
            XvaInputs in = report_inputs(FutureExposure::ExpectedProfile, true, true);
            in.margin_model = margin;
            const XvaReport alone = xva_report(paths, in), with = xva_report(paths, in, nullptr, &paths);
            EXPECT_LT(alone.kva, 0.0);
            EXPECT_NEAR(with.kva, alone.kva, 1e-9 * std::abs(alone.kva));
            EXPECT_NEAR(with.capital_comparison->kva_stressed->value, alone.kva, 1e-9 * std::abs(alone.kva));
        }
    }

    TEST(StressedCapital, AHigherVolatilityNeverLowersTheEffectiveEpeOfASwap)
    {
        for (const bool payer : {true, false})
        {
            const ExposurePaths paths = swap_paths(kSigma, 4000, 42, payer);
            const XvaInputs in = report_inputs();
            const Real current = xva_report(paths, in).capital->ead_today;
            Real previous = current;
            for (const Real sigma : {0.0125, 0.015, 0.02})
            {
                const ExposurePaths harder = swap_paths(sigma, 4000, 42, payer);
                const XvaReport report = xva_report(paths, in, nullptr, &harder);
                const CapitalComparison &both = *report.capital_comparison;
                EXPECT_TRUE(report.capital->stressed_today);
                EXPECT_EQ(report.capital->ead_today, both.stressed->ead_today);
                EXPECT_EQ(both.current->ead_today, current);
                EXPECT_GE(report.capital->ead_today, previous);
                previous = report.capital->ead_today;
                // The capital retained is the larger at each date, and costs
                // at least what each calibration does.
                for (std::size_t i = 0; i < report.capital->times.size(); ++i)
                    EXPECT_EQ(report.capital->discounted_default_capital[i],
                              std::max(both.current->discounted_default_capital[i],
                                       both.stressed->discounted_default_capital[i]));
                EXPECT_LT(report.kva, both.kva_current->value);
                EXPECT_LE(report.kva, both.kva_stressed->value + 1e-12);
            }
            // An at-the-money exposure is proportional to the volatility.
            EXPECT_NEAR(previous / current, 2.0, 0.1);
        }
    }

    TEST(StressedCapital, ACalmerPeriodLeavesTheCurrentCapitalToTheBit)
    {
        const ExposurePaths paths = swap_paths(kSigma, 3000), calmer = swap_paths(0.006, 3000);
        const XvaReport alone = xva_report(paths, report_inputs());
        const XvaReport with = xva_report(paths, report_inputs(), nullptr, &calmer);
        expect_same_profile(*with.capital, *alone.capital);
        EXPECT_EQ(with.kva, alone.kva);
        EXPECT_GT(with.capital_comparison->kva_stressed->value, alone.kva);
    }

    TEST(StressedCapital, TheDefaultRiskRequirementDecidesAndTheCvaChargeFollows)
    {
        CapitalProfile a, b;
        a.times = b.times = {1.0, 2.0};
        a.ead_today = 10.0, a.default_capital_today = 1.0, a.cva_capital_today = 5.0;
        b.ead_today = 11.0, b.default_capital_today = 1.1, b.cva_capital_today = 4.0;
        a.expected_ead = {10.0, 9.0}, b.expected_ead = {12.0, 8.0};
        a.expected_ead_error = {0.1, 0.1}, b.expected_ead_error = {0.2, 0.2};
        a.discounted_default_capital = {1.0, 0.9}, b.discounted_default_capital = {1.2, 0.8};
        a.discounted_cva_capital = {3.0, 0.1}, b.discounted_cva_capital = {1.0, 5.0};
        a.discounted_capital = {4.0, 1.0}, b.discounted_capital = {2.2, 5.8};
        const CapitalProfile k = greater_of_calibrations(a, b);
        EXPECT_TRUE(k.stressed_today);
        EXPECT_EQ(k.ead_today, 11.0);
        EXPECT_EQ(k.cva_capital_today, 4.0); // with its calibration, though smaller
        EXPECT_EQ(k.stressed, (std::vector<bool>{true, false}));
        EXPECT_EQ(k.expected_ead, (std::vector<Real>{12.0, 9.0}));
        EXPECT_EQ(k.expected_ead_error, (std::vector<Real>{0.2, 0.1}));
        EXPECT_EQ(k.discounted_capital, (std::vector<Real>{2.2, 1.0}));
        b.times = {1.0, 3.0};
        EXPECT_THROW(greater_of_calibrations(a, b), InvalidInput);
    }

    TEST(StressedCapital, TheCurrentExposureStaysOnTheCurrentMarket)
    {
        // A bought swaption: worth more under the stressed volatility, but
        // what the counterparty owes today is its market value.
        const auto simulated = [](Real sigma)
        {
            const HullWhiteCurveModel m = model(sigma);
            HullWhiteExposureEngine engine(m);
            engine.add(Swaption(make_swap(4.9, 1.0, 0.04, 1, 1, kNotional, true), 4.9));
            return engine.simulate(settings(500));
        };
        ExposurePaths paths = simulated(kSigma), harder = simulated(0.02);
        ASSERT_GT(harder.trade_values_today[0], 1.5 * paths.trade_values_today[0]);
        // With values that vanish after today only the current exposure is
        // left: the same under both calibrations.
        for (ExposurePaths *p : {&paths, &harder})
            std::fill(p->trade_values[0].begin(), p->trade_values[0].end(), 0.0);
        const XvaReport report = xva_report(paths, report_inputs(), nullptr, &harder);
        EXPECT_GT(report.capital->ead_today, 0.0);
        EXPECT_NEAR(report.capital_comparison->stressed->ead_today, internal_model_alpha * paths.trade_values_today[0],
                    1e-12 * kNotional);
    }

    // ── K2: the exposure at default path by path ─────────────────────────────

    TEST(PathByPathCapital, TodayIsTodaysAndTheDispersionOnlyAdds)
    {
        const ExposurePaths paths = swap_paths(kSigma, 8000);
        const CapitalProfile expected = projected_capital(paths, capital());
        const CapitalProfile by_path = projected_capital(paths, capital(FutureExposure::PathByPath));
        EXPECT_EQ(by_path.ead_today, expected.ead_today);
        EXPECT_EQ(by_path.default_capital_today, expected.default_capital_today);
        EXPECT_EQ(by_path.cva_capital_today, expected.cva_capital_today);
        // The maximum of conditional expectations is on average at least the
        // maximum of their expectations.
        for (std::size_t i = 0; i < expected.times.size(); ++i)
            EXPECT_GE(by_path.expected_ead[i],
                      expected.expected_ead[i] - 3.0 * by_path.expected_ead_error[i] - 1e-12)
                << "at " << expected.times[i];
        EXPECT_EQ(by_path.expected_ead.back(), 0.0);
        // Under a CSA the exposure of a date is the move of ten days, which a
        // path then keeps as a floor for its year: a real difference.
        const ExposurePaths margined = swap_paths(kSigma, 8000, 42, true, true);
        Csa csa;
        csa.margin_period_of_risk = kMpor;
        const ExposurePaths move = collateralise(margined, csa);
        const CapitalProfile a = projected_capital(move, capital());
        const CapitalProfile b = projected_capital(move, capital(FutureExposure::PathByPath));
        const std::size_t i = date_at(a.times, 2.5);
        EXPECT_GT(b.expected_ead[i], a.expected_ead[i] + 3.0 * b.expected_ead_error[i]);
    }

    TEST(PathByPathCapital, WithoutDispersionItIsTheExpectedProfile)
    {
        // The scenarios collapse onto the forward curve: every path is in the
        // state of the expected profile. An off-market swap has a value.
        const HullWhiteCurveModel m = model(1e-9);
        HullWhiteExposureEngine engine(m);
        engine.add(make_swap(0.0, kTenor, 0.03, 1, 1, kNotional, true));
        const ExposurePaths paths = engine.simulate(settings(400));
        const CapitalProfile a = projected_capital(paths, capital());
        const CapitalProfile b = projected_capital(paths, capital(FutureExposure::PathByPath));
        for (std::size_t i = 0; i < a.times.size(); ++i)
        {
            EXPECT_NEAR(b.expected_ead[i], a.expected_ead[i], 1e-5);
            EXPECT_NEAR(b.discounted_default_capital[i], a.discounted_default_capital[i], 1e-6);
            EXPECT_NEAR(b.discounted_cva_capital[i], a.discounted_cva_capital[i], 1e-6);
        }
        EXPECT_GT(a.expected_ead[date_at(a.times, 1.0)], 1.0);
    }

    TEST(PathByPathCapital, ItIsANestedSimulation)
    {
        const ExposurePaths paths = swap_paths(kSigma, 40000);
        const CapitalProfile by_path = projected_capital(paths, capital(FutureExposure::PathByPath));
        const CapitalProfile expected = projected_capital(paths, capital(), nullptr, false);
        for (const Time t : {1.0, 2.0, 3.0})
        {
            const std::size_t i = date_at(by_path.times, t);
            ASSERT_NEAR(by_path.times[i], t, 1e-9);
            const Nested oracle = nested(t, 60, 3000);
            const Real df = paths.discount[i];
            // The levels, within the noise of both.
            const Real rel = 3.0 * by_path.expected_ead_error[i] / by_path.expected_ead[i] + 0.005;
            EXPECT_NEAR(by_path.expected_ead[i], oracle.ead, rel * oracle.ead);
            EXPECT_NEAR(by_path.discounted_default_capital[i] / df, oracle.default_capital,
                        rel * oracle.default_capital);
            EXPECT_NEAR(by_path.discounted_cva_capital[i] / df, oracle.cva_capital, rel * oracle.cva_capital);
            // What the dispersion of the scenarios adds, where the noise of
            // the level cancels: about 1 % of the EAD of this swap.
            const Real added = by_path.expected_ead[i] - expected.expected_ead[i];
            const Real oracle_added = oracle.ead - oracle.ead_of_the_average;
            EXPECT_GT(oracle_added, 0.0);
            EXPECT_NEAR(added, oracle_added, 0.2 * oracle_added);
        }
    }

    TEST(PathByPathCapital, TheReportedErrorIsTheDispersionBetweenSeeds)
    {
        constexpr std::size_t kSeeds = 16;
        std::vector<Real> kva_values, dispersion_values, ead_values;
        Real kva_error = 0.0, dispersion_error = 0.0, ead_error = 0.0;
        for (std::size_t s = 0; s < kSeeds; ++s)
        {
            const XvaReport r = xva_report(swap_paths(kSigma, 3000, 100 + s), report_inputs(FutureExposure::PathByPath));
            const std::size_t i = date_at(r.capital->times, 2.0);
            kva_values.push_back(r.kva);
            ead_values.push_back(r.capital->expected_ead[i]);
            dispersion_values.push_back(r.capital_comparison->kva_dispersion->value);
            kva_error += r.kva_error / kSeeds;
            ead_error += r.capital->expected_ead_error[i] / kSeeds;
            dispersion_error += r.capital_comparison->kva_dispersion->error / kSeeds;
        }
        const auto spread = [](const std::vector<Real> &v)
        { return batch_error(v) * std::sqrt(static_cast<Real>(v.size())); };
        // 16 seeds know a standard deviation to about 18 %.
        EXPECT_NEAR(spread(kva_values) / kva_error, 1.0, 0.5);
        EXPECT_NEAR(spread(ead_values) / ead_error, 1.0, 0.5);
        EXPECT_LT(spread(dispersion_values), 1.5 * dispersion_error);
    }

    TEST(PathByPathCapital, AnExercisedOptionIsSeenInTheState)
    {
        // Past its expiry a swaption is its swap where it was exercised and
        // nothing elsewhere: at the same rate the exposure to come is one or
        // the other, which the value says and the rate does not.
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(Swaption(make_swap(1.0, kTenor - 1.0, par_rate(), 1, 1, kNotional, true), 1.0));
        const ExposurePaths paths = engine.simulate(settings(40000));
        const CapitalProfile by_path = projected_capital(paths, capital(FutureExposure::PathByPath), nullptr, false);
        const std::size_t i = date_at(by_path.times, 2.0);

        // x(1) then x(2), each on equally likely bands, under the 2-forward
        // measure; exercised where the swap is worth something at 1.
        const auto first = m.transition(0.0, 1.0, 2.0), second = m.transition(1.0, 2.0, 2.0);
        constexpr std::size_t kNodes = 24;
        const auto quantile = [](std::size_t k)
        { return inverse_normal_cdf((static_cast<Real>(k) + 0.5) / kNodes); };
        Real oracle = 0.0;
        for (std::size_t a = 0; a < kNodes; ++a)
        {
            const Real x1 = first.decay * 0.0 + first.drift + std::sqrt(first.variance) * quantile(a);
            Real swap = 1.0 - m.zcb(1.0, kTenor, x1);
            for (Time e = 2.0; e <= kTenor + 1e-9; e += 1.0)
                swap -= par_rate() * m.zcb(1.0, e, x1);
            if (swap <= 0.0)
                continue;
            for (std::size_t b = 0; b < kNodes; ++b)
            {
                const Real x2 = second.decay * x1 + second.drift + std::sqrt(second.variance) * quantile(b);
                oracle += projected_capital(paths_from(2.0, x2, 1000), capital(), nullptr, false).ead_today / (kNodes * kNodes);
            }
        }
        EXPECT_NEAR(by_path.expected_ead[i], oracle, 0.03 * oracle);
    }

    TEST(PathByPathCapital, UnderACsaAndInitialMarginAndWhateverTheThreads)
    {
        const ExposurePaths paths = swap_paths(kSigma, 3000, 42, true, true);
        const ExposurePaths harder = swap_paths(0.015, 3000, 42, true, true);
        ThreadPool pool;
        pool.start(2);
        for (const bool margin : {false, true})
        {
            const XvaInputs in = report_inputs(FutureExposure::PathByPath, true, margin);
            const XvaReport a = xva_report(paths, in, nullptr, &harder), b = xva_report(paths, in, &pool, &harder);
            expect_same_profile(*a.capital, *b.capital);
            EXPECT_EQ(a.kva, b.kva);
            EXPECT_EQ(a.kva_error, b.kva_error);
            const CapitalComparison &c = *a.capital_comparison;
            EXPECT_LT(a.kva, 0.0);
            EXPECT_NEAR(c.kva_dispersion->value, a.kva - c.kva_expected_profile->value, 1e-12);
            // A path's exposure today counts for its whole year: under a CSA
            // the dispersion of the ten-day move is what it adds.
            EXPECT_LT(c.kva_dispersion->value, 0.0);
            for (const Real v : a.capital->expected_ead)
                EXPECT_TRUE(std::isfinite(v) && v >= 0.0);
        }
    }

    TEST(PathByPathCapital, RefusesWhatItCannotRead)
    {
        const ExposurePaths paths = swap_paths(kSigma, 300);
        CapitalInputs standard = capital(FutureExposure::PathByPath);
        standard.method = ExposureMethod::SaCcr;
        EXPECT_THROW(projected_capital(paths, standard), InvalidInput);
        CapitalInputs wrong = capital(FutureExposure::PathByPath);
        wrong.value_before_collateral = {1.0};
        EXPECT_THROW(projected_capital(paths, wrong), InvalidInput);
        // The reductions keep no path to fit on: they say so.
        EXPECT_THROW(internal_model_capital(paths.times, paths.discount, std::vector<Real>(paths.dates(), 0.0), {}, 0.0,
                                            capital(FutureExposure::PathByPath)),
                     InvalidInput);
        EXPECT_NE(reduction_obstacle(report_inputs(FutureExposure::PathByPath)), "");
        EXPECT_EQ(reduction_obstacle(report_inputs()), "");
        // A stressed simulation of something else, or for another method.
        const ExposurePaths fewer = swap_paths(0.02, 200);
        EXPECT_THROW(xva_report(paths, report_inputs(), nullptr, &fewer), InvalidInput);
        ExposurePaths historical = paths;
        historical.measure = ExposureMeasure::Historical;
        EXPECT_THROW(xva_report(paths, report_inputs(), nullptr, &historical), InvalidInput);
        XvaInputs none = report_inputs();
        none.capital.reset();
        EXPECT_THROW(xva_report(paths, none, nullptr, &paths), InvalidInput);
    }
} // namespace quantModeling
