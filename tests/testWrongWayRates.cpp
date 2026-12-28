#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// Issue #154 C2, blueprint/wp/23-xva.md: wrong-way risk through a market
// factor, a hazard rate exp(a(t) + b V(t) + c R(t)) that follows the level of
// rates R. The oracle is a quadrature on the model's state that carries its
// density killed by the hazard: it reads no path.

namespace quantModeling
{
    namespace
    {
        constexpr Time kTenDays = 10.0 / 250.0, kTenor = 5.0;

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.03));
        }

        InterestRateSwap swap(const HullWhiteCurveModel &m, Time tenor, bool payer, Real notional)
        {
            const Real par =
                value_swap(make_swap(0.0, tenor, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()}).par_rate;
            return make_swap(0.0, tenor, par, 1, 1, notional, payer);
        }

        ExposureSimulationSettings settings(std::size_t paths, std::uint64_t seed = 42)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            s.rate_level_tenor = kTenor;
            return s;
        }

        /// A payer 10Y of 100 and a receiver 5Y of 40.
        ExposurePaths book(const HullWhiteCurveModel &m, const ExposureSimulationSettings &s, Real side = 1.0)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(swap(m, 10.0, true, 100.0), side);
            engine.add(swap(m, 5.0, false, 40.0), side);
            return engine.simulate(s);
        }

        ExposurePaths one_swap(const HullWhiteCurveModel &m, const ExposureSimulationSettings &s, bool payer)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(swap(m, 10.0, payer, 100.0));
            return engine.simulate(s);
        }

        XvaInputs inputs(Real c, Real b = 0.0)
        {
            XvaInputs in;
            in.counterparty = CreditCurve({2.0, 10.0}, {0.02, 0.035});
            in.own = CreditCurve(0.012);
            in.lgd_counterparty = 0.6;
            in.lgd_own = 0.55;
            in.borrowing_spread = 0.006;
            in.lending_spread = 0.004;
            in.wrong_way_b = b;
            in.wrong_way_rates = c;
            return in;
        }

        /// The adjustments of two amounts known today, under the hazard
        /// exp(a + b V + c R): the density of the state x under the measure
        /// of the last date, alive or not, carried from date to date.
        struct Quadrature
        {
            Real cva = 0.0, dva = 0.0, unilateral = 0.0, fca = 0.0, fba = 0.0;
        };

        Quadrature quadrature(const HullWhiteCurveModel &m, const std::vector<Time> &times,
                              const std::vector<std::pair<Time, Real>> &flows, const XvaInputs &in)
        {
            using Row = std::vector<Real>;
            const Real h = 4e-4, a = m.mean_reversion();
            const Time horizon = times.back();
            const std::size_t side = 450, points = 2 * side + 1; // ± 18 %, 7 deviations
            const auto x = [&](std::size_t k)
            { return h * (static_cast<Real>(k) - static_cast<Real>(side)); };
            const auto total = [](const Row &d)
            {
                Real sum = 0.0;
                for (const Real v : d)
                    sum += v;
                return sum;
            };
            const auto times_of = [&](const Row &d, const Row &e)
            {
                Row out(points);
                for (std::size_t k = 0; k < points; ++k)
                    out[k] = d[k] * e[k];
                return out;
            };
            Row alive(points, 0.0);
            alive[side] = 1.0;
            Row positive_before, negative_before;
            std::vector<Real> funded, lent;
            Quadrature out;
            Time previous = 0.0;
            for (std::size_t i = 0; i < times.size(); ++i)
            {
                const Time t = times[i], dt = t - previous;
                const auto step = m.transition(previous, t, horizon);
                const Real sd = std::sqrt(step.variance);
                const auto carried = [&](const Row &from)
                {
                    Row to(points, 0.0);
                    for (std::size_t j = 0; j < points; ++j)
                    {
                        if (from[j] == 0.0)
                            continue;
                        const Real mean = step.decay * x(j) + step.drift, middle = mean / h + static_cast<Real>(side);
                        const Real width = 8.0 * sd / h;
                        const auto first = static_cast<std::size_t>(std::max(std::ceil(middle - width), 0.0));
                        const auto last = static_cast<std::size_t>(
                            std::clamp(std::floor(middle + width), 0.0, static_cast<Real>(points - 1)));
                        for (std::size_t k = first; k <= last; ++k)
                            to[k] += from[j] * h / sd * norm_pdf((x(k) - mean) / sd);
                    }
                    return to;
                };
                // The numeraire: D(t) under the horizon's measure.
                Row weight(points), positive(points), negative(points), exponent(points);
                for (std::size_t k = 0; k < points; ++k)
                {
                    weight[k] = m.discount().discount(horizon) / m.zcb(t, horizon, x(k));
                    Real value = 0.0;
                    for (const auto &[at, amount] : flows)
                        if (at > t + 1e-9)
                            value += amount * m.zcb(t, at, x(k));
                    positive[k] = weight[k] * std::max(value, 0.0);
                    negative[k] = weight[k] * std::min(value, 0.0);
                    // The rate less what is known today, which a(t) absorbs.
                    exponent[k] = in.wrong_way_b * value +
                                  in.wrong_way_rates * x(k) * (1.0 - std::exp(-a * kTenor)) / (a * kTenor);
                }
                const Row next = carried(alive);
                const auto survival = [&](Real level)
                {
                    Row s(points);
                    for (std::size_t k = 0; k < points; ++k)
                        s[k] = std::exp(-std::exp(std::min(level + exponent[k], 50.0)) * dt);
                    return s;
                };
                const Real target = in.counterparty.survival(t) / in.counterparty.survival(previous) *
                                    total(times_of(next, weight));
                Real low = -60.0, high = 20.0;
                for (int iteration = 0; iteration < 80; ++iteration)
                {
                    const Real mid = 0.5 * (low + high);
                    (total(times_of(times_of(next, weight), survival(mid))) > target ? low : high) = mid;
                }
                const Row q = survival(0.5 * (low + high));
                Row dies(points), everywhere(points, 1.0);
                for (std::size_t k = 0; k < points; ++k)
                    dies[k] = 1.0 - q[k];
                // E[<e>_i alive before, `event` in the period].
                const auto over_period = [&](const Row &before, const Row &e, const Row &event)
                {
                    const Real end = total(times_of(times_of(next, e), event));
                    return i == 0 ? end
                                  : 0.5 * (end + total(times_of(carried(times_of(alive, before)), event)));
                };
                const Real own_before = in.own.survival(previous), own_now = in.own.survival(t);
                const Real loss = -in.lgd_counterparty * over_period(positive_before, positive, dies);
                out.unilateral += loss;
                out.cva += own_before * loss;
                out.dva -= in.lgd_own * (own_before - own_now) * over_period(negative_before, negative, everywhere);
                alive = times_of(next, q);
                funded.push_back(own_now * total(times_of(alive, positive)));
                lent.push_back(own_now * total(times_of(alive, negative)));
                out.fca -= in.borrowing_spread * dt * (i == 0 ? funded[0] : 0.5 * (funded[i - 1] + funded[i]));
                out.fba -= in.lending_spread * dt * (i == 0 ? lent[0] : 0.5 * (lent[i - 1] + lent[i]));
                positive_before = positive;
                negative_before = negative;
                previous = t;
            }
            return out;
        }
    } // namespace

    // What the simulation keeps is a rate of the model: it reprices today's
    // bonds, E[D(t) exp(-R(t) tenor)] = P(0, t + tenor). The rest of the cube
    // is the one without it, to the bit.
    TEST(WrongWayRates, TheLevelKeptIsTheZeroRateOfTheScenario)
    {
        const HullWhiteCurveModel m(0.03, 0.01, DiscountCurve({1.0, 5.0, 30.0}, {0.98, 0.86, 0.30}));
        const auto check = [&](const ExposurePaths &with, const ExposurePaths &without)
        {
            EXPECT_TRUE(without.rate_level.empty());
            EXPECT_EQ(with.trade_values, without.trade_values);
            EXPECT_EQ(with.discount_weight, without.discount_weight);
            EXPECT_EQ(with.rate_level_tenor, kTenor);
            const std::size_t n = with.dates(), N = with.paths;
            ASSERT_EQ(with.rate_level.size(), N * n);
            for (std::size_t i = 0; i < n; ++i)
            {
                Real sum = 0.0, sum2 = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real bond = with.discount_weight[p * n + i] * std::exp(-with.rate_level[p * n + i] * kTenor);
                    sum += bond;
                    sum2 += bond * bond;
                }
                const Real mean = sum / static_cast<Real>(N);
                const Real error = std::sqrt(std::max(sum2 / static_cast<Real>(N) - mean * mean, 0.0) / static_cast<Real>(N));
                ASSERT_NEAR(mean, m.discount().discount(with.times[i] + kTenor), 4.5 * error + 1e-12)
                    << "t=" << with.times[i];
            }
        };
        ExposureSimulationSettings on = settings(4000), off = on;
        off.rate_level_tenor.reset();
        check(book(m, on), book(m, off));
        const CrossCurrencyHullWhiteModel two(m, HullWhiteCurveModel(0.05, 0.008, DiscountCurve(0.025)), 1.10, 0.09,
                                              {0.35, 0.25, -0.40});
        CrossCurrencyExposureEngine engine(two);
        engine.add(FXForward(1.08, 5.0, 100.0));
        check(engine.simulate(on), engine.simulate(off));
    }

    TEST(WrongWayRates, NoDependenceIsTheReportAndASmallOneTendsToIt)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, settings(1500));
        const XvaReport none = xva_report(paths, inputs(0.0)), almost = xva_report(paths, inputs(1e-7));
        EXPECT_EQ(none.cva.value, none.cva_independent.value);
        EXPECT_EQ(almost.cva_independent.value, none.cva.value);
        EXPECT_NE(almost.cva.value, none.cva.value);
        for (const auto &[a, b] : {std::pair{almost.cva, none.cva}, std::pair{almost.dva, none.dva}})
        {
            EXPECT_NEAR(a.value, b.value, 1e-7 * std::abs(b.value));
            EXPECT_NEAR(a.error, b.error, 1e-6 * b.error);
        }
        // With the value's dependence alone the report is what it was on a
        // cube without the level.
        ExposurePaths bare = paths;
        bare.rate_level.clear();
        const XvaReport kept = xva_report(paths, inputs(0.0, 0.1)), without = xva_report(bare, inputs(0.0, 0.1));
        EXPECT_EQ(kept.cva.value, without.cva.value);
        EXPECT_EQ(kept.cva.error, without.cva.error);
        EXPECT_EQ(kept.contributions[0].incremental_cva, without.contributions[0].incremental_cva);
    }

    TEST(WrongWayRates, TheCdsOfEveryPeriodIsRepriced)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, settings(5000));
        const CreditCurve curve = inputs(0.0).counterparty;
        const std::size_t n = paths.dates(), N = paths.paths;
        for (const HazardDrivers drivers :
             {HazardDrivers{0.0, -50.0}, HazardDrivers{0.0, 50.0}, HazardDrivers{0.1, 50.0}})
        {
            const PathwiseSurvival q = wrong_way_survival(paths, {}, curve, drivers);
            for (std::size_t i = 0; i < n; ++i)
            {
                Real survival = 0.0, protection = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real w = paths.discount_weight[p * n + i], now = q.survival[p * n + i];
                    survival += w * now;
                    protection += w * (q.before(p, i) - now);
                }
                const Real before = i == 0 ? 1.0 : curve.survival(paths.times[i - 1]);
                ASSERT_NEAR(protection / survival, before / curve.survival(paths.times[i]) - 1.0, 1e-10)
                    << "c=" << drivers.rates << " t=" << paths.times[i];
            }
        }
    }

    // A name that suffers when rates rise costs more on a payer swap and less
    // on a receiver; a hazard that follows the value costs more on both.
    TEST(WrongWayRates, WrongWayForAPayerIsRightWayForAReceiver)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths payer = one_swap(m, settings(5000), true), receiver = one_swap(m, settings(5000), false);
        const std::vector<Real> cs = {-100.0, -50.0, -20.0, 0.0, 20.0, 50.0, 100.0};
        std::vector<Real> pays, receives;
        for (const Real c : cs)
        {
            pays.push_back(xva_report(payer, inputs(c)).cva.value);
            receives.push_back(xva_report(receiver, inputs(c)).cva.value);
        }
        for (std::size_t k = 1; k < cs.size(); ++k)
        {
            EXPECT_LT(pays[k], pays[k - 1]) << "c=" << cs[k];
            EXPECT_GT(receives[k], receives[k - 1]) << "c=" << cs[k];
        }
        EXPECT_GT(pays[5] / pays[3], 1.3);
        EXPECT_LT(receives[5] / receives[3], 0.8);
        EXPECT_LT(xva_report(payer, inputs(0.0, 0.1)).cva.value, 1.2 * pays[3]);
        EXPECT_LT(xva_report(receiver, inputs(0.0, 0.1)).cva.value, 1.2 * receives[3]);
    }

    // The hazard is the name's: on the same scenarios each path has the same
    // survival whatever is traded with it, and whichever side is taken. Every
    // tenor is a line of the same state, so another one only changes the unit.
    TEST(WrongWayRates, TheSurvivalIsTheNamesNotTheTrades)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths ours = book(m, settings(1000)), theirs = book(m, settings(1000), -1.0);
        const CreditCurve curve = inputs(0.0).counterparty;
        const HazardDrivers drivers{0.0, 60.0};
        const PathwiseSurvival all = wrong_way_survival(ours, {}, curve, drivers);
        EXPECT_EQ(all.survival, wrong_way_survival(ours, {1}, curve, drivers).survival);
        EXPECT_EQ(all.survival, wrong_way_survival(theirs, {}, curve, drivers).survival);
        ExposureSimulationSettings other = settings(1000);
        other.rate_level_tenor = 0.5;
        const Real ratio = (m.G(0.0, kTenor) / kTenor) / (m.G(0.0, 0.5) / 0.5);
        const PathwiseSurvival rescaled = wrong_way_survival(book(m, other), {}, curve, HazardDrivers{0.0, 60.0 * ratio});
        for (std::size_t k = 0; k < all.survival.size(); ++k)
            ASSERT_NEAR(all.survival[k], rescaled.survival[k], 1e-11);
    }

    // 100 received in eight years against 88 paid in four: a forward loan, then
    // a loan, whose value is a function of the state on every date.
    TEST(WrongWayRates, TwoKnownFlowsAreTheirQuadrature)
    {
        const HullWhiteCurveModel m = model();
        for (const Real side : {1.0, -1.0})
        {
            const std::vector<std::pair<Time, Real>> flows = {{4.0, -side * 88.0}, {8.0, side * 100.0}};
            HullWhiteExposureEngine engine(m);
            for (const auto &[at, amount] : flows)
                engine.add(make_cash_flow_future_value(at, amount, m));
            const ExposurePaths paths = engine.simulate(settings(20000));
            for (const auto &[c, b] : {std::pair{60.0, 0.0}, std::pair{-60.0, 0.0},
                                       std::pair{40.0, 0.08}})
            {
                XvaInputs in = inputs(c, b);
                in.wrong_way_everywhere = true;
                const XvaReport r = xva_report(paths, in);
                const Quadrature exact = quadrature(m, paths.times, flows, in);
                const WrongWayAdjustments &w = *r.wrong_way;
                EXPECT_EQ(w.cva.value, r.cva.value);
                for (const auto &[name, got, want] :
                     {std::tuple{"cva", w.cva, exact.cva}, std::tuple{"dva", w.dva, exact.dva},
                      std::tuple{"unilateral", w.cva_unilateral, exact.unilateral},
                      std::tuple{"fca", w.fca, exact.fca}, std::tuple{"fba", w.fba, exact.fba}})
                {
                    EXPECT_NEAR(got.value, want, 3.5 * got.error)
                        << name << " c=" << c << " b=" << b << " side=" << side;
                    EXPECT_LT(got.error, 0.04 * std::abs(want)) << name << " c=" << c << " side=" << side;
                }
            }
        }
    }

    // The survival does not move with the trades: the shares are the
    // derivatives of the CVA with respect to each trade's weight and add up
    // to it, and a trade alone is its own netting set.
    TEST(WrongWayRates, TheTradesSharesAreThoseOfOneHazard)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m), heavier(m);
        for (HullWhiteExposureEngine *e : {&engine, &heavier})
        {
            e->add(swap(m, 10.0, true, 100.0), e == &heavier ? 1.0 + 1e-4 : 1.0);
            e->add(swap(m, 5.0, false, 40.0));
            e->add(swap(m, 7.0, false, 30.0));
        }
        const ExposurePaths paths = engine.simulate(settings(2000));
        const XvaInputs in = inputs(50.0);
        const XvaReport r = xva_report(paths, in);
        Real sum = 0.0;
        for (std::size_t j = 0; j < 3; ++j)
        {
            const TradeContribution &c = r.contributions[j];
            sum += c.marginal_cva;
            XvaInputs alone = in, others = in;
            alone.trades = {j};
            others.trades = {j == 0 ? std::size_t{1} : std::size_t{0}, j == 2 ? std::size_t{1} : std::size_t{2}};
            const Estimate own = xva_report(paths, alone).cva;
            EXPECT_EQ(c.standalone_cva, own.value);
            EXPECT_NEAR(c.standalone_cva_error, own.error, 1e-12 * own.error);
            EXPECT_EQ(c.incremental_cva, r.cva.value - xva_report(paths, others).cva.value);
        }
        EXPECT_NEAR(sum, r.cva.value, 1e-12 * std::abs(r.cva.value));
        const Real bumped = xva_report(heavier.simulate(settings(2000)), in).cva.value;
        EXPECT_NEAR((bumped - r.cva.value) / 1e-4, r.contributions[0].marginal_cva,
                    2e-3 * std::abs(r.contributions[0].marginal_cva));
    }

    // The errors hold the noise of a(t): held to the dispersion between
    // seeds, in the band of testWrongWayRisk.cpp.
    TEST(WrongWayRates, TheErrorsAreTheDispersionBetweenSeeds)
    {
        const HullWhiteCurveModel m = model();
        for (const Real c : {-60.0, 60.0})
        {
            constexpr int kSeeds = 24, kFigures = 8;
            std::vector<Real> sum(kFigures, 0.0), sum2(kFigures, 0.0), reported(kFigures, 0.0);
            for (int seed = 1; seed <= kSeeds; ++seed)
            {
                XvaInputs in = inputs(c);
                in.wrong_way_everywhere = true;
                const XvaReport r = xva_report(book(m, settings(500, static_cast<std::uint64_t>(seed))), in);
                const TradeContribution &t = r.contributions[0];
                const WrongWayAdjustments &w = *r.wrong_way;
                const std::vector<Estimate> all = {r.cva,
                                                   r.dva,
                                                   {t.standalone_cva, t.standalone_cva_error},
                                                   {t.incremental_cva, t.incremental_cva_error},
                                                   {t.marginal_cva, t.marginal_cva_error},
                                                   w.cva_unilateral,
                                                   w.fca,
                                                   w.fba};
                for (std::size_t k = 0; k < all.size(); ++k)
                {
                    sum[k] += all[k].value;
                    sum2[k] += all[k].value * all[k].value;
                    reported[k] += all[k].error / kSeeds;
                }
            }
            for (std::size_t k = 0; k < sum.size(); ++k)
            {
                const Real mean = sum[k] / kSeeds;
                const Real ratio = std::sqrt((sum2[k] - kSeeds * mean * mean) / (kSeeds - 1)) / reported[k];
                EXPECT_GT(ratio, 0.56) << "c=" << c << ", figure " << k;
                EXPECT_LT(ratio, 1.44) << "c=" << c << ", figure " << k;
            }
        }
    }

    // Under a CSA with initial margin every figure is there, each subset on
    // the same survival, and b = 0 is not needed for it.
    TEST(WrongWayRates, UnderMarginEveryAdjustmentIsGiven)
    {
        const HullWhiteCurveModel m = model();
        ExposureSimulationSettings s = settings(1000);
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = kTenDays;
        const ExposurePaths paths = book(m, s);
        XvaInputs in = inputs(60.0);
        in.csa = Csa{};
        in.csa->margin_period_of_risk = kTenDays;
        in.collateral_spread = 0.003;
        in.initial_margin = DimSettings{};
        in.initial_margin_spread = 0.004;
        in.wrong_way_everywhere = true;
        const XvaReport r = xva_report(paths, in);
        const WrongWayAdjustments &w = *r.wrong_way;
        for (const auto &[now, market] :
             {std::pair{w.cva.value, r.cva_independent.value}, std::pair{w.fca.value, r.fca},
              std::pair{w.fba.value, r.fba}, std::pair{w.colva.value, r.colva}, std::pair{w.mva.value, r.mva}})
        {
            EXPECT_TRUE(std::isfinite(now));
            EXPECT_NE(now, market);
        }
        XvaInputs alone = in;
        alone.trades = {0};
        alone.initial_margin.reset();
        alone.initial_margin_spread = 0.0;
        in.initial_margin.reset();
        in.initial_margin_spread = 0.0;
        EXPECT_EQ(xva_report(paths, in).contributions[0].standalone_cva, xva_report(paths, alone).cva.value);
    }

    // An independent amount the bank posted is lost without any trade (#903):
    // what the only trade adds is measured against that loss, on the hazard
    // of the same scenarios. A second trade of weight zero gives the oracle.
    TEST(WrongWayRates, TheOnlyTradeIsMeasuredAgainstWhatTheBankPosted)
    {
        const HullWhiteCurveModel m = model();
        ExposureSimulationSettings s = settings(500);
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = kTenDays;
        HullWhiteExposureEngine alone(m), with_nothing(m);
        alone.add(swap(m, 10.0, true, 100.0));
        with_nothing.add(swap(m, 10.0, true, 100.0));
        with_nothing.add(swap(m, 10.0, false, 40.0), 0.0);
        const ExposurePaths one = alone.simulate(s), two = with_nothing.simulate(s);
        for (const Real b : {0.0, 0.1})
        {
            XvaInputs in = inputs(60.0, b);
            in.csa = Csa{};
            in.csa->margin_period_of_risk = kTenDays;
            in.csa->independent_amount = -5.0;
            const XvaReport r = xva_report(one, in), oracle = xva_report(two, in);
            const TradeContribution &got = r.contributions[0], &want = oracle.contributions[0];
            EXPECT_NEAR(r.cva.value, oracle.cva.value, 1e-12 * std::abs(r.cva.value));
            EXPECT_GT(std::abs(got.incremental_cva - r.cva.value), 0.1 * std::abs(r.cva.value)) << "b=" << b;
            EXPECT_NEAR(got.incremental_cva, want.incremental_cva, 1e-10 * std::abs(r.cva.value)) << "b=" << b;
            EXPECT_NEAR(got.incremental_cva_error, want.incremental_cva_error, 1e-8 * want.incremental_cva_error)
                << "b=" << b;
        }
    }

    TEST(WrongWayRates, WhatItCannotDoIsRefused)
    {
        const HullWhiteCurveModel m = model();
        ExposureSimulationSettings s = settings(200);
        const ExposurePaths kept = book(m, s);
        EXPECT_NO_THROW(xva_report(kept, inputs(50.0)));
        EXPECT_THROW(xva_report(kept, inputs(std::nan(""))), InvalidInput);
        // So strong that a handful of paths would hold every default.
        EXPECT_THROW(xva_report(kept, inputs(1e5)), InvalidInput);
        for (const Real tenor : {0.0, -1.0, std::numeric_limits<Real>::infinity()})
        {
            s.rate_level_tenor = tenor;
            EXPECT_THROW(book(m, s), InvalidInput) << tenor;
        }
        s.rate_level_tenor.reset();
        EXPECT_THROW(xva_report(book(m, s), inputs(50.0)), InvalidInput);
        // The reduction keeps no rate.
        EXPECT_NE(reduction_obstacle(inputs(50.0)).find("level of rates"), std::string::npos);
        EXPECT_THROW(netting_set_request(inputs(50.0)), InvalidInput);
        // Nor does a report on a reduction made for something else.
        HullWhiteExposureEngine reducing(m);
        reducing.add(swap(m, 10.0, true, 100.0));
        const NettingSetExposure reduced = reducing.simulate_netting_set(settings(200), netting_set_request(inputs(0.0)));
        EXPECT_NO_THROW(xva_report(reduced, inputs(0.0)));
        EXPECT_THROW(xva_report(reduced, inputs(50.0)), InvalidInput);
        // With a jump at default, one scenario at a time.
        const CrossCurrencyHullWhiteModel two(m, m, 1.10, 0.09, {0.35, 0.25, -0.40});
        CrossCurrencyExposureEngine engine(two);
        engine.add(FXForward(1.08, 2.0, 100.0));
        ExposureSimulationSettings jump = settings(200);
        jump.jump_at_default = JumpAtDefault{{-0.2}, inputs(0.0).counterparty, true};
        const ExposurePaths jumped = engine.simulate(jump);
        EXPECT_NO_THROW(xva_report(jumped, inputs(0.0)));
        EXPECT_THROW(xva_report(jumped, inputs(50.0)), InvalidInput);
    }
} // namespace quantModeling
