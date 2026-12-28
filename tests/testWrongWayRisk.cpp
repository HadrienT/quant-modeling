#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/market/csa.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

// Lot X6 of blueprint/wp/23-xva.md: wrong-way risk by Hull & White (2012),
// a hazard rate that depends on the value of the netting set.

namespace quantModeling
{
    namespace
    {
        constexpr Time kTenDays = 10.0 / 250.0;

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.03));
        }

        InterestRateSwap swap(const HullWhiteCurveModel &m, Time tenor, bool payer, Real notional)
        {
            const Real par =
                value_swap(make_swap(0.0, tenor, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                    .par_rate;
            return make_swap(0.0, tenor, par, 1, 1, notional, payer);
        }

        /// A payer 10Y of 100 and a receiver 5Y of 40.
        ExposurePaths book(const HullWhiteCurveModel &m, std::size_t paths = 10000, Real side = 1.0,
                           Time mpor = 0.0, std::uint64_t seed = 42)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(swap(m, 10.0, true, 100.0), side);
            engine.add(swap(m, 5.0, false, 40.0), side);
            ExposureSimulationSettings settings;
            settings.paths = paths;
            settings.seed = seed;
            settings.grid.margin_period_of_risk = mpor;
            return engine.simulate(settings);
        }

        XvaInputs inputs(Real b = 0.0)
        {
            XvaInputs in;
            in.counterparty = CreditCurve({2.0, 10.0}, {0.02, 0.035});
            in.own = CreditCurve(0.012);
            in.lgd_counterparty = 0.6;
            in.lgd_own = 0.55;
            in.wrong_way_b = b;
            return in;
        }

        /// What the period ending at each date is worth on the paths: 1 paid
        /// at its end on survival, mean_p D_i q_i, and on a default in it,
        /// mean_p D_i (q_{i-1} - q_i).
        struct PeriodLegs
        {
            std::vector<Real> survival, protection;
        };

        PeriodLegs period_legs(const ExposurePaths &paths, const PathwiseSurvival &q)
        {
            const std::size_t n = paths.dates(), N = paths.paths;
            PeriodLegs out{std::vector<Real>(n, 0.0), std::vector<Real>(n, 0.0)};
            for (std::size_t i = 0; i < n; ++i)
            {
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real w = paths.discount_weight[p * n + i], now = q.survival[p * n + i];
                    out.survival[i] += w * now;
                    out.protection[i] += w * (q.before(p, i) - now);
                }
                out.survival[i] /= static_cast<Real>(N);
                out.protection[i] /= static_cast<Real>(N);
            }
            return out;
        }

        /// The par spread of a CDS of maturity T on the simulated scenarios,
        /// settled at the end of each period of the grid.
        Real cds_spread(const ExposurePaths &paths, const PathwiseSurvival &q, Time maturity, Real lgd)
        {
            const PeriodLegs legs = period_legs(paths, q);
            Real protection = 0.0, annuity = 0.0;
            for (std::size_t i = 0; i < paths.dates() && paths.times[i] < maturity + 1e-9; ++i)
            {
                protection += lgd * legs.protection[i];
                annuity += legs.survival[i] * (paths.times[i] - (i == 0 ? 0.0 : paths.times[i - 1]));
            }
            return protection / annuity;
        }
    } // namespace

    TEST(WrongWayRisk, TheCdsOfEveryPeriodIsRepricedWhateverB)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m);
        const CreditCurve curve = inputs().counterparty;
        for (const Real b : {-0.2, -0.05, 0.05, 0.2})
        {
            const PathwiseSurvival q = wrong_way_survival(paths, {}, curve, b);
            ASSERT_EQ(q.a.size(), paths.dates());
            const PeriodLegs legs = period_legs(paths, q);
            for (std::size_t i = 0; i < paths.dates(); ++i)
            {
                const Real before = i == 0 ? 1.0 : curve.survival(paths.times[i - 1]);
                ASSERT_NEAR(legs.protection[i] / legs.survival[i], before / curve.survival(paths.times[i]) - 1.0,
                            1e-10)
                    << "b=" << b << " t=" << paths.times[i];
            }
            // A survival probability: in (0, 1], falling along each path.
            const std::size_t n = paths.dates();
            for (std::size_t p = 0; p < paths.paths; p += 97)
                for (std::size_t i = 0; i < n; ++i)
                {
                    ASSERT_GE(q.survival[p * n + i], 0.0);
                    ASSERT_LE(q.survival[p * n + i], q.before(p, i));
                }
        }
    }

    // #896: a(t) was solved on the plain mean of the survivals, under the
    // measure of the simulation, and the five-year CDS the counterparty's
    // hazard is read from came back off its quote.
    TEST(WrongWayRisk, TheQuotedCdsIsRepricedUnderWrongWayRisk)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m);
        const CreditCurve curve(0.02);
        for (const Time maturity : {5.0, 10.0})
        {
            const Real quote = cds_spread(paths, wrong_way_survival(paths, {}, curve, 0.0), maturity, 0.6);
            for (const Real b : {-0.2, 0.1, 0.2})
                EXPECT_NEAR(cds_spread(paths, wrong_way_survival(paths, {}, curve, b), maturity, 0.6), quote,
                            1e-3 * quote)
                    << "b=" << b << " maturity " << maturity;
        }
    }

    // Under a CSA the grid has dates a day apart. On 1,000 paths the noise of
    // the covariance between survival and discounting moves from one to the
    // next by more than the default probability of a well-rated name: the
    // mean of D q cannot always be held to S times that of D there, the CDS
    // of the period can (#896).
    TEST(WrongWayRisk, AHazardIsFoundOnShortPeriodsForAGoodName)
    {
        const HullWhiteCurveModel m = model();
        const CreditCurve curve(0.0038 / 0.6);
        for (const std::uint64_t seed : {1, 2, 3, 4})
        {
            const ExposurePaths paths = book(m, 1000, 1.0, kTenDays, seed);
            for (const Real b : {-0.3, -0.1, 0.1, 0.3})
                EXPECT_NO_THROW(wrong_way_survival(paths, {}, curve, b)) << "b=" << b << " seed " << seed;
        }
    }

    TEST(WrongWayRisk, WithoutDependenceEveryPathHasTheMarketsSurvival)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 2000);
        const CreditCurve curve = inputs().counterparty;
        const PathwiseSurvival q = wrong_way_survival(paths, {}, curve, 0.0);
        EXPECT_TRUE(q.a.empty());
        const std::size_t n = paths.dates();
        for (std::size_t p = 0; p < paths.paths; p += 211)
            for (std::size_t i = 0; i < n; ++i)
                ASSERT_EQ(q.survival[p * n + i], curve.survival(paths.times[i]));

        // b = 0 in the report is lot X3, to the bit.
        const XvaReport independent = xva_report(paths, inputs());
        EXPECT_EQ(independent.cva.value, independent.cva_independent.value);
        EXPECT_EQ(independent.dva.value, independent.dva_independent.value);
        EXPECT_EQ(independent.cva.error, independent.cva_independent.error);
        // And the dependence comes in continuously: a tiny b, a tiny change.
        const XvaReport almost = xva_report(paths, inputs(1e-9));
        EXPECT_EQ(almost.cva_independent.value, independent.cva.value);
        EXPECT_NEAR(almost.cva.value, independent.cva.value, 1e-7 * std::abs(independent.cva.value));
        EXPECT_NEAR(almost.dva.value, independent.dva.value, 1e-7 * std::abs(independent.dva.value));
    }

    TEST(WrongWayRisk, TheHazardIsHigherWhereTheCounterpartyOwesMore)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m);
        const CreditCurve curve = inputs().counterparty;
        const std::size_t n = paths.dates(), N = paths.paths;
        std::size_t i = 0;
        while (paths.times[i] < 5.0 - 1e-9)
            ++i;
        // Split the paths by the value of the set at five years.
        const auto conditional = [&](Real b)
        {
            const PathwiseSurvival q = wrong_way_survival(paths, {}, curve, b);
            Real owed = 0.0, owing = 0.0;
            std::size_t n_owed = 0, n_owing = 0;
            for (std::size_t p = 0; p < N; ++p)
            {
                const Real v = paths.trade_values[0][p * n + i] + paths.trade_values[1][p * n + i];
                // Default probability of the period ending at t_i.
                const Real pd = q.before(p, i) - q.survival[p * n + i];
                (v > 0.0 ? owed : owing) += pd;
                ++(v > 0.0 ? n_owed : n_owing);
            }
            return std::pair{owed / static_cast<Real>(n_owed), owing / static_cast<Real>(n_owing)};
        };
        const auto [wrong_up, wrong_down] = conditional(0.1);
        const auto [right_up, right_down] = conditional(-0.1);
        EXPECT_GT(wrong_up, 1.2 * wrong_down); // wrong-way: defaults when it owes
        EXPECT_LT(right_up, right_down / 1.2); // right-way: defaults when it is owed
    }

    TEST(WrongWayRisk, CvaAndDvaBothGrowWithB)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 5000);
        std::vector<Real> cva, dva;
        const std::vector<Real> bs = {-0.1, -0.05, -0.02, 0.0, 0.02, 0.05, 0.1};
        for (const Real b : bs)
        {
            const XvaReport r = xva_report(paths, inputs(b));
            cva.push_back(r.cva.value);
            dva.push_back(r.dva.value);
            EXPECT_LT(r.cva.value, 0.0);
            EXPECT_GT(r.cva.error, 0.0);
            // The independent figures do not depend on b.
            EXPECT_EQ(r.cva_independent.value, xva_report(paths, inputs()).cva.value);
        }
        // More default where the exposure is: a larger cost, monotonically.
        for (std::size_t k = 1; k < bs.size(); ++k)
        {
            EXPECT_LT(cva[k], cva[k - 1]) << "b=" << bs[k];
            // The DVA grows too: the bank's own default counts on the paths
            // where it owes, and with b > 0 the counterparty survives longer
            // exactly there, so the bank is more often the first to default.
            EXPECT_GT(dva[k], dva[k - 1]) << "b=" << bs[k];
        }
        // The ratio to publish (blueprint §8.2): CVA with wrong-way risk over
        // the independent CVA.
        EXPECT_LT(cva.front() / cva[3], 0.8);
        EXPECT_GT(cva.back() / cva[3], 1.2);
    }

    TEST(WrongWayRisk, SeenFromTheOtherSideWrongWayIsRightWay)
    {
        // The counterparty holds the mirror book. Its hazard rising with the
        // bank's value is its hazard falling with its own value: b changes
        // sign with the side, and the survival of each path is the same.
        const HullWhiteCurveModel m = model();
        const ExposurePaths ours = book(m, 3000), theirs = book(m, 3000, -1.0);
        const CreditCurve curve = inputs().counterparty;
        const PathwiseSurvival a = wrong_way_survival(ours, {}, curve, 0.1);
        const PathwiseSurvival b = wrong_way_survival(theirs, {}, curve, -0.1);
        for (std::size_t c = 0; c < a.survival.size(); c += 53)
            ASSERT_NEAR(a.survival[c], b.survival[c], 1e-12);
    }

    TEST(WrongWayRisk, UnderACsaTheExposureIsAMoveAndTheLevelOfTheValueHardlyMatters)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 5000, 1.0, kTenDays);
        XvaInputs in = inputs(0.1);
        Csa csa;
        csa.margin_period_of_risk = kTenDays;
        in.csa = csa;
        const XvaReport collateralised = xva_report(paths, in);
        const XvaReport open_set = xva_report(paths, inputs(0.1));
        const Real with_csa = collateralised.cva.value / collateralised.cva_independent.value;
        const Real without = open_set.cva.value / open_set.cva_independent.value;
        // Without collateral the exposure is the value itself: a hazard that
        // rises with it doubles the CVA.
        EXPECT_GT(without, 1.8);
        // Under a perfect CSA the exposure is the move of the value over ten
        // days, which is no larger where the value is high: the same hazard
        // changes the CVA by a fraction of that, and not upwards (those are
        // the scenarios of high rates, where a move is discounted more).
        EXPECT_GT(with_csa, 0.7);
        EXPECT_LT(with_csa, 1.05);
        EXPECT_LT(collateralised.cva.value, 0.0);
        // Each trade has its figures; no Euler share under a CSA.
        for (const TradeContribution &c : collateralised.contributions)
        {
            EXPECT_TRUE(std::isnan(c.marginal_cva));
            EXPECT_TRUE(std::isnan(c.marginal_cva_error));
        }
        const XvaReport &o = open_set;
        ASSERT_EQ(o.contributions.size(), 2u);
        for (const TradeContribution &c : o.contributions)
        {
            EXPECT_TRUE(std::isfinite(c.standalone_cva));
            EXPECT_TRUE(std::isfinite(c.incremental_cva));
            EXPECT_TRUE(std::isfinite(c.marginal_cva));
        }
        // The payer alone is wrong-way with b > 0: dearer than independent.
        XvaInputs payer = inputs();
        payer.trades = {0};
        EXPECT_LT(o.contributions[0].standalone_cva, xva_report(paths, payer).cva.value);
    }

    // ── #154 C4: the calibration's noise, and the Euler allocation ───────────

    TEST(WrongWayRisk, TheCalibrationsMultipliersAreTheDerivativesToTheMarketSurvival)
    {
        // The derivative of the mean of L in ρ_i = S(t_i) / S(t_{i-1}),
        // through a(t): bump the survival curve the hazard is solved against
        // and the CVA moves by the sum of these times Δρ_i. The path
        // influences are -Σ y_i g_i: the same multipliers.
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 2000);
        const std::size_t n = paths.dates(), N = paths.paths;
        const Real b = 0.1;
        const auto curve = [](Real bump)
        { return CreditCurve({2.0, 5.0, 10.0}, {0.02, 0.03 + bump, 0.035}); };
        // A functional of the survival with the shape of the CVA.
        const auto weight = [&](std::size_t p, std::size_t i)
        {
            const std::size_t c = p * n + i;
            return paths.discount_weight[c] *
                   std::max(paths.trade_values[0][c] + paths.trade_values[1][c], 0.0);
        };
        const auto mean = [&](const PathwiseSurvival &q)
        {
            Real sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
                for (std::size_t i = 0; i < n; ++i)
                    sum += weight(p, i) * (q.before(p, i) - q.survival[p * n + i]);
            return sum / static_cast<Real>(N);
        };
        const CreditCurve market = curve(0.0);
        const PathwiseSurvival q = wrong_way_survival(paths, {}, market, b);
        const HazardCalibrationInfluence influence = hazard_calibration_influence(
            {q, paths.discount_weight, market},
            [&](std::size_t i, std::vector<Real> &d)
            {
                for (std::size_t p = 0; p < N; ++p)
                    d[p] = (i + 1 < n ? weight(p, i + 1) : 0.0) - weight(p, i);
            });
        const Real h = 1e-5;
        const CreditCurve up = curve(h), down = curve(-h);
        Real predicted = 0.0, total = 0.0;
        for (std::size_t i = 0; i < n; ++i)
            predicted += influence.to_period_survival[i] *
                         (period_survival(up, paths.times, i) - period_survival(down, paths.times, i));
        const Real moved = mean(wrong_way_survival(paths, {}, up, b)) -
                           mean(wrong_way_survival(paths, {}, down, b));
        // A central difference: its error is of order h², 1e-10 of the hazard
        // squared, and the solve's 1e-13 on a(t) over 2h.
        EXPECT_NEAR(predicted, moved, 1e-6 * std::abs(moved));
        EXPECT_GT(std::abs(moved), 1e-6);
        // The calibration holds on the sample: the influences have no mean.
        Real scale = 0.0;
        for (const Real x : influence.path)
        {
            total += x;
            scale += std::abs(x);
        }
        EXPECT_GT(scale, 0.0);
        EXPECT_LT(std::abs(total), 1e-8 * scale);
        // Nothing calibrated, nothing to add.
        const HazardCalibrationInfluence none = hazard_calibration_influence(
            {wrong_way_survival(paths, {}, market, 0.0), paths.discount_weight, market},
            [](std::size_t, std::vector<Real> &d)
            { std::fill(d.begin(), d.end(), 1.0); });
        EXPECT_EQ(none.path, std::vector<Real>(N, 0.0));
    }

    /// The dispersion of each figure between 24 seeds over the error it
    /// reports, on `n_paths` paths, for each b and with or without a CSA.
    void errors_hold_the_calibrations_noise(std::size_t n_paths, const std::vector<std::pair<Real, bool>> &cases)
    {
        const HullWhiteCurveModel m = model();
        struct Dispersion
        {
            Real sum = 0.0, sum2 = 0.0, reported = 0.0;
            int runs = 0;
            void add(Real value, Real error)
            {
                sum += value;
                sum2 += value * value;
                reported += error;
                ++runs;
            }
            Real sd() const
            {
                const Real mean = sum / runs;
                return std::sqrt(std::max(sum2 - runs * mean * mean, 0.0) / (runs - 1));
            }
            Real ratio() const { return sd() / (reported / runs); }
        };
        for (const auto &[b, collateralised] : cases)
        {
            XvaInputs in = inputs(b);
            if (collateralised)
            {
                Csa csa;
                csa.margin_period_of_risk = kTenDays;
                in.csa = csa;
            }
            // CVA, DVA, then stand-alone, incremental and marginal by trade.
            std::vector<Dispersion> figures(8);
            for (std::uint64_t seed = 1; seed <= 24; ++seed)
            {
                const XvaReport r =
                    xva_report(book(m, n_paths, 1.0, collateralised ? kTenDays : 0.0, seed), in);
                figures[0].add(r.cva.value, r.cva.error);
                figures[1].add(r.dva.value, r.dva.error);
                for (std::size_t j = 0; j < 2; ++j)
                {
                    const TradeContribution &x = r.contributions[j];
                    figures[2 + 3 * j].add(x.standalone_cva, x.standalone_cva_error);
                    figures[3 + 3 * j].add(x.incremental_cva, x.incremental_cva_error);
                    if (!collateralised)
                        figures[4 + 3 * j].add(x.marginal_cva, x.marginal_cva_error);
                }
            }
            // Three sampling standard deviations of a dispersion over 24
            // seeds, 1 / sqrt(2 x 23) = 15 %: [0.56, 1.44], as in
            // testXvaReport.cpp. Measured at 2 000 paths (2026-12-19): 0.68
            // to 1.26 over the 28 figures; with a(t) taken as known 0.35 to
            // 1.97, 10 of them outside the band, on both sides of it.
            for (std::size_t k = 0; k < figures.size(); ++k)
                if (figures[k].runs > 0)
                {
                    EXPECT_GT(figures[k].ratio(), 0.56) << "b=" << b << ", figure " << k;
                    EXPECT_LT(figures[k].ratio(), 1.44) << "b=" << b << ", figure " << k;
                }
        }
    }

    // The two cases the conditional error missed most: below the dispersion
    // without a CSA, above it under one.
    TEST(WrongWayRisk, TheErrorsHoldTheCalibrationsNoiseBetweenSeeds)
    {
        errors_hold_the_calibrations_noise(500, {{-0.1, false}, {-0.1, true}});
    }

    TEST(WrongWayRiskLong, TheErrorsHoldTheCalibrationsNoiseBetweenSeeds)
    {
        errors_hold_the_calibrations_noise(2000, {{0.1, false}, {0.1, true}, {-0.1, false}, {-0.1, true}});
    }

    TEST(WrongWayRisk, TheCalibrationsNoiseMovesTheErrorsNeverTheValues)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 1000);
        XvaInputs in = inputs(-0.1);
        const XvaReport with = xva_report(paths, in);
        in.hazard_noise_in_errors = false;
        const XvaReport without = xva_report(paths, in);
        EXPECT_EQ(with.cva.value, without.cva.value);
        EXPECT_EQ(with.dva.value, without.dva.value);
        EXPECT_NE(with.cva.error, without.cva.error);
        for (std::size_t j = 0; j < 2; ++j)
        {
            const TradeContribution &a = with.contributions[j], &b = without.contributions[j];
            EXPECT_EQ(a.standalone_cva, b.standalone_cva);
            EXPECT_EQ(a.incremental_cva, b.incremental_cva);
            EXPECT_EQ(a.marginal_cva, b.marginal_cva);
            EXPECT_NE(a.marginal_cva_error, b.marginal_cva_error);
        }
    }

    // A path the hazard has all but killed keeps a survival far below the
    // smallest normal number: 1 / q overflows there, and one such path among
    // 50 000 turned the errors of the CVA and the DVA into NaN.
    TEST(WrongWayRisk, APathWithNextToNoSurvivalLeavesTheErrorsFinite)
    {
        const auto influence = [](Real nearly_dead)
        {
            PathwiseSurvival q;
            q.times = {1.0, 2.0};
            q.paths = 3;
            q.drivers.value = 1.0;
            q.a = {0.0, 0.0};
            q.survival = {0.95, 0.9, 0.97, nearly_dead, 0.9, 0.85};
            const std::vector<Real> discount = {0.98, 0.95, 0.97, 0.96, 0.99, 0.94};
            const CreditCurve curve = inputs().counterparty;
            return hazard_calibration_influence({q, discount, curve},
                                                [](std::size_t i, std::vector<Real> &d)
                                                { const Real t = static_cast<Real>(i);
                                                  d = {1.0 + t, 2.0, -0.5 * t}; });
        };
        const HazardCalibrationInfluence tiny = influence(1e-310), small = influence(1e-290);
        for (std::size_t i = 0; i < 2; ++i)
        {
            ASSERT_TRUE(std::isfinite(tiny.to_period_survival[i])) << "date " << i;
            EXPECT_NEAR(tiny.to_period_survival[i], small.to_period_survival[i], 1e-12) << "date " << i;
        }
        for (std::size_t p = 0; p < 3; ++p)
        {
            ASSERT_TRUE(std::isfinite(tiny.path[p])) << "path " << p;
            EXPECT_NEAR(tiny.path[p], small.path[p], 1e-12) << "path " << p;
        }
    }

    TEST(WrongWayRisk, TheMarginalCvasAddUpToTheCva)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 5000);
        for (const Real b : {-0.1, 0.05, 0.1})
        {
            const XvaReport r = xva_report(paths, inputs(b));
            Real sum = 0.0;
            for (const TradeContribution &c : r.contributions)
            {
                EXPECT_GT(c.marginal_cva_error, 0.0);
                sum += c.marginal_cva;
            }
            EXPECT_NEAR(sum, r.cva.value, 1e-12 * std::abs(r.cva.value)) << "b=" << b;
        }
        // Continuous at independence: the Euler share of lot X3.
        const XvaReport independent = xva_report(paths, inputs()), almost = xva_report(paths, inputs(1e-9));
        for (std::size_t j = 0; j < 2; ++j)
            EXPECT_NEAR(almost.contributions[j].marginal_cva, independent.contributions[j].marginal_cva,
                        1e-7 * std::abs(independent.cva.value));

        // The derivative with respect to the trade's weight, the default
        // probability of each scenario held (Gregory §15.2.2): a 1e-4 change
        // of the payer's size, the survival of each path that of the book.
        const std::size_t n = paths.dates(), N = paths.paths;
        const XvaInputs in = inputs(0.1);
        const PathwiseSurvival q = wrong_way_survival(paths, {}, in.counterparty, in.wrong_way_b);
        const auto cva = [&](Real size)
        {
            Real sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
                for (std::size_t i = 0; i < n; ++i)
                {
                    const auto positive = [&](std::size_t k)
                    {
                        const std::size_t c = p * n + k;
                        return paths.discount_weight[c] *
                               std::max(size * paths.trade_values[0][c] + paths.trade_values[1][c], 0.0);
                    };
                    // The mean of the period's two ends (risk/xva.hpp).
                    const Real mean = i == 0 ? positive(0) : 0.5 * (positive(i - 1) + positive(i));
                    const Real own = in.own.survival(i == 0 ? 0.0 : paths.times[i - 1]);
                    sum += mean * own * (q.before(p, i) - q.survival[p * n + i]);
                }
            return -in.lgd_counterparty * sum / static_cast<Real>(N);
        };
        const Real h = 1e-4, marginal = xva_report(paths, in).contributions[0].marginal_cva;
        // The kink of the positive part enters at order h only on the paths
        // that cross zero: a relative h².. h, far inside 1e-3.
        EXPECT_NEAR((cva(1.0 + h) - cva(1.0 - h)) / (2.0 * h), marginal, 1e-3 * std::abs(marginal));
    }

    TEST(WrongWayRisk, RejectsWhatItCannotCalibrate)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 500);
        const CreditCurve curve = inputs().counterparty;
        EXPECT_THROW(wrong_way_survival(paths, {}, curve, std::nan("")), InvalidInput);
        EXPECT_THROW(wrong_way_survival(paths, {7}, curve, 0.1), InvalidInput);
        ExposurePaths historical = paths;
        historical.measure = ExposureMeasure::Historical;
        EXPECT_THROW(wrong_way_survival(historical, {}, curve, 0.1), InvalidInput);
        // A b so large that the default probability of a period would have
        // to sit on a handful of paths: refused, and nothing overflows on
        // the way.
        EXPECT_THROW(wrong_way_survival(paths, {}, curve, 50.0), InvalidInput);
        // A survival curve cannot rise; a flat one (no default) is fine.
        const PathwiseSurvival safe = wrong_way_survival(paths, {}, CreditCurve(0.0), 0.1);
        for (const Real q : safe.survival)
            ASSERT_NEAR(q, 1.0, 1e-9);
    }

} // namespace quantModeling
