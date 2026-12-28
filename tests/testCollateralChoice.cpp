#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/collateral_choice.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// blueprint/wp/23-xva.md §14.29 (#154 B7): the cheapest-to-deliver collateral.
// The oracles are the maximum of two Gaussians, Black's formula and a backward
// quadrature: none reads the simulated spreads.

namespace quantModeling
{
    namespace
    {
        constexpr Real kVolatility = 0.09;

        /// Rates known, so that the value of a forward is lognormal.
        CrossCurrencyHullWhiteModel model()
        {
            return CrossCurrencyHullWhiteModel(HullWhiteCurveModel(0.03, 1e-9, DiscountCurve(0.04)),
                                               HullWhiteCurveModel(0.05, 1e-9, DiscountCurve(0.025)), 1.10,
                                               kVolatility, {0.35, 0.25, -0.40});
        }

        ExposurePaths forward_cube(Real strike, Time maturity, Real quantity, std::size_t paths, Time mpor = 0.0,
                                   std::uint64_t seed = 42)
        {
            const CrossCurrencyHullWhiteModel m = model();
            CrossCurrencyExposureEngine engine(m);
            engine.add(FXForward(strike, maturity, 100.0), quantity);
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            s.grid.margin_period_of_risk = mpor;
            return engine.simulate(s);
        }

        CollateralAsset flat(Real spread, Real mean_reversion = 0.0, Real volatility = 0.0)
        {
            CollateralAsset a;
            a.forward_spreads = {spread};
            a.mean_reversion = mean_reversion;
            a.volatility = volatility;
            return a;
        }

        /// Cash of the trades' currency at the rate of discount, and two
        /// currencies whose spreads move.
        CollateralChoice three()
        {
            CollateralChoice c;
            c.assets = {flat(0.0), flat(0.0010, 0.10, 0.0040), flat(-0.0005, 0.40, 0.0060)};
            c.assets[1].until = {1.0, 2.5};
            c.assets[1].forward_spreads = {0.0020, -0.0010, 0.0015};
            c.correlation = {1.0, 0.0, 0.0, 0.0, 1.0, 0.6, 0.0, 0.6, 1.0};
            return c;
        }

        XvaInputs inputs(const CollateralChoice &choice, Time mpor = 0.0)
        {
            XvaInputs in;
            in.counterparty = CreditCurve({1.0, 3.0}, {0.02, 0.05});
            in.own = CreditCurve(0.015);
            in.csa = Csa{};
            in.csa->margin_period_of_risk = mpor;
            in.collateral_choice = choice;
            return in;
        }

        /// The mean and variance of a spread, and the covariance of two: the
        /// solution of the Hull-White equation, written out.
        Real mean(const CollateralAsset &a, Time t)
        {
            const Real B = (1.0 - std::exp(-a.mean_reversion * t)) / a.mean_reversion;
            return a.forward_spread(t) + 0.5 * std::pow(a.volatility * B, 2);
        }
        Real covariance(const CollateralAsset &a, const CollateralAsset &b, Real rho, Time t)
        {
            const Real k = a.mean_reversion + b.mean_reversion;
            return rho * a.volatility * b.volatility * (1.0 - std::exp(-k * t)) / k;
        }

        /// E[max(X, Y)] of two Gaussians (Clark 1961).
        Real expected_maximum(Real m1, Real m2, Real deviation)
        {
            const Real d = (m1 - m2) / deviation;
            return m1 * norm_cdf(d) + m2 * norm_cdf(-d) + deviation * norm_pdf(d);
        }

        /// max(0, s_1) and max(s_1, s_2) of three(), at t.
        Real best_of_cash_and_one(const CollateralChoice &c, Time t)
        {
            const CollateralAsset &a = c.assets[1];
            return expected_maximum(mean(a, t), 0.0, std::sqrt(covariance(a, a, 1.0, t)));
        }
        Real best_of_the_two(const CollateralChoice &c, Time t)
        {
            const CollateralAsset &a = c.assets[1], &b = c.assets[2];
            return expected_maximum(mean(a, t), mean(b, t),
                                    std::sqrt(covariance(a, a, 1.0, t) + covariance(b, b, 1.0, t) -
                                              2.0 * covariance(a, b, c.correlation[5], t)));
        }

        Real black(Real forward, Real strike, Real deviation, bool call)
        {
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                        : strike * norm_cdf(-d2) - forward * norm_cdf(-d1);
        }

        /// E[exp(-∫_0^T max(0, s))], s one Hull-White spread of flat forward,
        /// backward on a lattice of x with the Gaussian transition.
        Real discount_by_quadrature(const CollateralAsset &a, Time T)
        {
            const std::size_t steps = 200;
            const Time dt = T / static_cast<Real>(steps);
            const Real decay = std::exp(-a.mean_reversion * dt), sd = std::sqrt(covariance(a, a, 1.0, dt));
            const Real h = sd / 5.0, reach = 7.0 * std::sqrt(covariance(a, a, 1.0, T));
            const auto side = static_cast<std::ptrdiff_t>(reach / h);
            const auto size = static_cast<std::size_t>(2 * side + 1);
            std::vector<Real> value(size, 1.0), back(size);
            for (std::size_t i = steps; i-- > 0;)
            {
                const auto cost = [&](Time t, Real x)
                { return std::exp(-0.5 * dt * std::max(mean(a, t) + x, 0.0)); };
                const Time start = static_cast<Real>(i) * dt;
                for (std::size_t j = 0; j < size; ++j)
                    value[j] *= cost(start + dt, h * (static_cast<Real>(j) - static_cast<Real>(side)));
                for (std::size_t j = 0; j < size; ++j)
                {
                    const Real x = h * (static_cast<Real>(j) - static_cast<Real>(side));
                    const auto centre = static_cast<std::ptrdiff_t>(std::lround(decay * x / h));
                    Real sum = 0.0, mass = 0.0;
                    for (std::ptrdiff_t m = centre - 40; m <= centre + 40; ++m)
                    {
                        const Real w = norm_pdf((static_cast<Real>(m) * h - decay * x) / sd);
                        mass += w;
                        sum += w * value[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(m + side, 0, 2 * side))];
                    }
                    back[j] = sum / mass * cost(start, x);
                }
                std::swap(value, back);
            }
            return value[static_cast<std::size_t>(side)];
        }
    } // namespace

    TEST(CollateralChoice, OneCollateralIsAConstantSpreadAndNoOtherFigureMoves)
    {
        const Time mpor = 10.0 / 250.0;
        const ExposurePaths cube = forward_cube(1.12, 3.0, 1.0, 1000, mpor);
        CollateralChoice one;
        // Small enough for the discounting at the spread, which colva() leaves
        // out, to be nothing.
        one.assets = {flat(1e-8)};
        XvaInputs on = inputs(one, mpor);
        on.collateral_spread = 1e-8;
        on.borrowing_spread = 0.01;
        XvaInputs off = on;
        off.collateral_choice.reset();
        const XvaReport a = xva_report(cube, off), b = xva_report(cube, on);
        EXPECT_FALSE(a.collateral_choice);
        EXPECT_EQ(a.cva.value, b.cva.value);
        EXPECT_EQ(a.fca, b.fca);
        EXPECT_EQ(a.colva, b.colva);
        EXPECT_NEAR(b.collateral_choice->colva.value / a.colva, 1.0, 1e-7);
        EXPECT_NEAR(b.collateral_choice->colva.error / a.colva_error, 1.0, 1e-7);
        EXPECT_EQ(b.collateral_choice->time_value.value, 0.0);
        EXPECT_NE(reduction_obstacle(on).find("cheapest"), std::string::npos);
    }

    TEST(CollateralChoice, TheExpectedSpreadIsTheMaximumOfTwoGaussians)
    {
        const CollateralChoice c = three();
        const std::vector<Time> times{0.25, 1.0, 1.7, 2.5, 5.0};
        const CollateralChoiceCurve cash = collateral_choice_curve(c, times, {0, 1});
        const CollateralChoiceCurve two = collateral_choice_curve(c, times, {1, 2});
        const CollateralChoiceCurve all = collateral_choice_curve(c, times);
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            EXPECT_NEAR(cash.expected_spread[i].value, best_of_cash_and_one(c, times[i]),
                        3.5 * cash.expected_spread[i].error);
            EXPECT_NEAR(two.expected_spread[i].value, best_of_the_two(c, times[i]),
                        3.5 * two.expected_spread[i].error);
            EXPECT_LT(cash.expected_spread[i].error, 2e-5);
            // One more collateral is worth something on every path.
            EXPECT_GT(all.expected_spread[i].value, std::max(cash.expected_spread[i].value, two.expected_spread[i].value));
            EXPECT_LT(all.discount[i].value, std::min(cash.discount[i].value, two.discount[i].value));
            EXPECT_LT(all.discount[i].value, all.intrinsic_discount[i]);
        }
        // Known spreads: the largest forward of each period.
        EXPECT_NEAR(cash.intrinsic_discount.back(), std::exp(-(0.0020 + 2.5 * 0.0015)), 1e-14);
    }

    TEST(CollateralChoice, TheDiscountFactorIsItsQuadratureAndOneCollateralItsCurve)
    {
        CollateralChoice c;
        c.assets = {flat(0.0), flat(-0.0010, 0.15, 0.0100)};
        const std::vector<Time> times{2.0, 10.0};
        const CollateralChoiceCurve choice = collateral_choice_curve(c, times);
        // Alone, each collateral gives back its curve, whatever it moves.
        const CollateralChoiceCurve alone = collateral_choice_curve(c, times, {1});
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            EXPECT_NEAR(alone.discount[i].value, std::exp(0.0010 * times[i]), 3.5 * alone.discount[i].error + 1e-7);
            EXPECT_NEAR(alone.intrinsic_discount[i], std::exp(0.0010 * times[i]), 1e-14);
            const Real exact = discount_by_quadrature(c.assets[1], times[i]);
            EXPECT_NEAR(choice.discount[i].value, exact, 3.5 * choice.discount[i].error + 2e-5) << times[i];
            EXPECT_LT(choice.discount[i].error, 3e-4);
        }
        // Out of the money today, and 5 % of a ten-year flow all the same.
        EXPECT_EQ(choice.intrinsic_discount[1], 1.0);
        EXPECT_LT(choice.discount[1].value, 0.95);
    }

    /// A collateral of `values` on given dates, no rate and no default.
    static CollateralChoiceCost cost_of(const CollateralChoice &c, const std::vector<Time> &times,
                                        const std::vector<Real> &values, std::size_t paths)
    {
        ExposurePaths cube;
        cube.times = times;
        cube.discount.assign(times.size(), 1.0);
        cube.paths = paths;
        cube.discount_weight.assign(paths * times.size(), 1.0);
        cube.trade_values.resize(1);
        for (std::size_t p = 0; p < paths; ++p)
            cube.trade_values[0].insert(cube.trade_values[0].end(), values.begin(), values.end());
        cube.trade_values_today = {values[0]};
        Csa csa;
        csa.margin_period_of_risk = 0.0;
        return cheapest_to_deliver_colva(cube, csa, {}, CreditCurve(0.0), CreditCurve(0.0), c);
    }

    static CollateralChoiceCost constant_cost(const CollateralChoice &c, const std::vector<Time> &times,
                                              std::size_t paths)
    {
        return cost_of(c, times, std::vector<Real>(times.size(), 1.0), paths);
    }

    /// Where a forward jumps between two dates, the collateral is on the line
    /// that joins them: 1.6 at 1.3, from 1 to 3.
    TEST(CollateralChoice, TheCollateralIsOnALineBetweenTwoDates)
    {
        const Real e = 1e-6; // no discounting to speak of
        CollateralChoice c;
        c.assets = {flat(0.0)};
        c.assets[0].until = {1.3};
        c.assets[0].forward_spreads = {e, -e};
        const Real exact = -e * (1.0 + 0.3 * 1.3 - 0.7 * 2.3);
        EXPECT_NEAR(cost_of(c, {1.0, 2.0}, {1.0, 3.0}, 2).colva.value, exact, 1e-11);
        EXPECT_NEAR(cost_of(c, {1.0, 2.0}, {-1.0, -3.0}, 2).colva.value, -exact, 1e-11);
    }

    /// The jump of a forward stays at its date, on the grid or off it.
    TEST(CollateralChoice, AKnownSpreadCostsItsIntegralWhereverItJumps)
    {
        for (const Time jump : {1.0, 1.1})
            for (const Time step : {1.0, 0.25})
            {
                std::vector<Time> times;
                for (Time t = step; t < 4.0 + 1e-9; t += step)
                    times.push_back(t);
                CollateralChoice c;
                c.assets = {flat(0.0)};
                c.assets[0].until = {jump};
                c.assets[0].forward_spreads = {0.0100, 0.0};
                const CollateralChoiceCost cost = constant_cost(c, times, 2);
                EXPECT_NEAR(cost.colva.value, std::expm1(-0.0100 * jump), 1e-15) << jump << " " << step;
                EXPECT_EQ(cost.time_value.value, 0.0);
            }
    }

    /// The best collateral changes between two dates.
    TEST(CollateralChoice, TheBestCollateralMayChangeBetweenTwoDates)
    {
        CollateralChoice c;
        c.assets = {flat(0.0), flat(0.0)};
        for (const std::size_t k : {0u, 1u})
        {
            c.assets[k].until = {2.625};
            c.assets[k].forward_spreads = {k == 0 ? 0.0100 : -0.0100, k == 0 ? -0.0100 : 0.0100};
        }
        std::vector<Time> times;
        for (int i = 1; i <= 20; ++i)
            times.push_back(0.25 * i);
        const CollateralChoiceCost cost = constant_cost(c, times, 2);
        EXPECT_NEAR(cost.colva.value, std::expm1(-0.0100 * 5.0), 1e-14);
        EXPECT_NEAR(cost.intrinsic.value, std::expm1(-0.0100 * 5.0), 1e-14);
    }

    /// The change of rate, by the ColVA and by the discount factor.
    TEST(CollateralChoice, AFullCollateralCostsTheDiscountFactorOfTheChoice)
    {
        std::vector<Time> times;
        for (int i = 1; i <= 60; ++i)
            times.push_back(i / 6.0);
        // A collateral whose curve is the trades' costs nothing.
        CollateralChoice c;
        c.assets = {flat(0.0, 0.05, 0.0100)};
        const CollateralChoiceCost alone = constant_cost(c, times, 40000);
        EXPECT_NEAR(alone.colva.value, 0.0, 3.5 * alone.colva.error);
        EXPECT_LT(alone.colva.error, 1e-3);
        EXPECT_EQ(alone.intrinsic.value, 0.0);
        // Cash next to it.
        c.assets.push_back(flat(0.0));
        const CollateralChoiceCost option = constant_cost(c, times, 40000);
        const Real exact = discount_by_quadrature(c.assets[0], 10.0) - 1.0;
        EXPECT_NEAR(option.colva.value, exact, 3.5 * option.colva.error);
        EXPECT_LT(option.colva.error, 0.01 * std::abs(exact));
        EXPECT_EQ(option.intrinsic.value, 0.0);

        // A forward far in the money: its discounted value keeps its mean, so
        // the adjustment is its value today at one rate less at the other.
        const ExposurePaths cube = forward_cube(0.30, 10.0, 1.0, 20000);
        XvaInputs in = inputs(c);
        in.counterparty = in.own = CreditCurve(0.0);
        const CollateralChoiceCost deep = *xva_report(cube, in).collateral_choice;
        EXPECT_NEAR(deep.colva.value, exact * cube.trade_values_today[0], 3.5 * deep.colva.error);
        EXPECT_LT(deep.colva.error, 0.02 * std::abs(deep.colva.value));
    }

    /// Each side's collateral is charged the best of its own list. At spreads
    /// a thousandth as large, where the maximum scales and neither the
    /// convexity nor the discounting counts.
    TEST(CollateralChoice, TheColvaIsTheCollateralTimesTheExpectedMaximum)
    {
        const Time T = 4.0;
        const Real K = 1.15, scale = 1e-3;
        const CrossCurrencyHullWhiteModel m = model();
        CollateralChoice c = three();
        for (CollateralAsset &a : c.assets)
        {
            a.volatility *= scale;
            for (Real &f : a.forward_spreads)
                f *= scale;
        }
        c.from_counterparty = {0, 1};
        c.from_bank = {1, 2};
        const ExposurePaths cube = forward_cube(K, T, 1.0, 40000);
        const XvaInputs in = inputs(c);
        const CollateralChoiceCost cost = *xva_report(cube, in).collateral_choice;
        // Per date: the length before it and the length after, each with the
        // forwards of its own side of a jump.
        Real exact = 0.0, charged_on_held = 0.0;
        for (std::size_t i = 0; i < cube.times.size() && cube.times[i] < T - 1e-9; ++i)
        {
            const Time t = cube.times[i], before = i == 0 ? 0.0 : cube.times[i - 1];
            const Real unit = 100.0 * m.domestic().discount().discount(T), sd = kVolatility * std::sqrt(t);
            const Real held = black(m.forward_fx(T), K, sd, true), posted = black(m.forward_fx(T), K, sd, false);
            const Real survival = in.counterparty.survival(t) * in.own.survival(t);
            CollateralChoice after = c;
            for (CollateralAsset &a : after.assets)
            {
                a.forward_spreads = {a.forward_spread(t + 1e-9)};
                a.until.clear();
            }
            const auto rate = [&](const CollateralChoice &side)
            { return held * best_of_cash_and_one(side, t) - posted * best_of_the_two(side, t); };
            charged_on_held += unit * survival * (t - before) * held * best_of_cash_and_one(c, t);
            exact -= unit * survival *
                     ((i == 0 ? 1.0 : 0.5) * (t - before) * rate(c) + 0.5 * (cube.times[i + 1] - t) * rate(after));
        }
        EXPECT_NEAR(cost.colva.value, exact, 3.5 * cost.colva.error);
        // The two sides offset each other: the precision is that of one.
        EXPECT_LT(cost.colva.error, 0.03 * charged_on_held);
        EXPECT_NEAR(cost.time_value.value, cost.colva.value - cost.intrinsic.value, 1e-15);
    }

    TEST(CollateralChoice, TheOptionCostsWhoHoldsAndPaysWhoPosts)
    {
        const ExposurePaths cube = forward_cube(1.15, 3.0, 1.0, 3000);
        CollateralChoice c = three();
        const auto colva = [&](std::vector<std::size_t> counterparty, std::vector<std::size_t> bank)
        {
            c.from_counterparty = std::move(counterparty);
            c.from_bank = std::move(bank);
            return xva_report(cube, inputs(c)).collateral_choice->colva.value;
        };
        const Real cash = colva({0}, {0});
        EXPECT_EQ(cash, 0.0);
        EXPECT_LT(colva({0, 1}, {0}), 0.0);
        EXPECT_LT(colva({0, 1, 2}, {0}), colva({0, 1}, {0}));
        EXPECT_GT(colva({0}, {0, 1}), 0.0);
        EXPECT_GT(colva({0}, {0, 1, 2}), colva({0}, {0, 1}));

        // Seen from the other side, on the same paths, the sign changes.
        ExposurePaths mirror = cube;
        for (Real &v : mirror.trade_values[0])
            v = -v;
        mirror.trade_values_today[0] = -mirror.trade_values_today[0];
        const Real here = colva({0, 1}, {1, 2});
        c.from_counterparty = {1, 2};
        c.from_bank = {0, 1};
        EXPECT_NEAR(xva_report(mirror, inputs(c)).collateral_choice->colva.value, -here, 1e-12);
    }

    TEST(CollateralChoice, TheErrorIsTheDispersionBetweenSeeds)
    {
        constexpr int kSeeds = 120;
        CollateralChoice c = three();
        Real sum = 0.0, sum2 = 0.0, variance = 0.0;
        Real curve_sum = 0.0, curve_sum2 = 0.0, curve_variance = 0.0;
        for (int k = 0; k < kSeeds; ++k)
        {
            const auto seed = static_cast<std::uint64_t>(500 + k);
            c.seed = seed;
            const Estimate e =
                xva_report(forward_cube(1.15, 3.0, 1.0, 400, 0.0, seed), inputs(c)).collateral_choice->colva;
            sum += e.value;
            sum2 += e.value * e.value;
            variance += e.error * e.error / kSeeds;
            const Estimate d = collateral_choice_curve(c, {3.0}, {}, 200).discount[0];
            curve_sum += d.value - 1.0;
            curve_sum2 += (d.value - 1.0) * (d.value - 1.0);
            curve_variance += d.error * d.error / kSeeds;
        }
        const auto dispersion = [](Real s, Real s2)
        { return std::sqrt((s2 / kSeeds - s * s / (kSeeds * kSeeds)) * kSeeds / (kSeeds - 1.0)); };
        EXPECT_NEAR(dispersion(sum, sum2) / std::sqrt(variance), 1.0, 0.25);
        EXPECT_NEAR(dispersion(curve_sum, curve_sum2) / std::sqrt(curve_variance), 1.0, 0.25);
    }

    TEST(CollateralChoice, ReadsTheForwardSpreadsOffTwoCurves)
    {
        const DiscountCurve reference(0.03);
        const DiscountCurve collateral({1.0, 3.0}, {std::exp(-0.032), std::exp(-0.032 - 2.0 * 0.029)});
        const CollateralAsset a = collateral_from_curves(collateral, reference, {1.0, 3.0}, 0.1, 0.002);
        EXPECT_NEAR(a.forward_spread(0.5), 0.002, 1e-14);
        EXPECT_NEAR(a.forward_spread(1.0), 0.002, 1e-14);
        EXPECT_NEAR(a.forward_spread(2.0), -0.001, 1e-14);
        EXPECT_NEAR(a.forward_spread(9.0), -0.001, 1e-14);
        EXPECT_EQ(a.volatility, 0.002);
        EXPECT_THROW(collateral_from_curves(collateral, reference, {1.0, 1.0}), InvalidInput);
        EXPECT_THROW(collateral_from_curves(collateral, reference, {}), InvalidInput);
    }

    TEST(CollateralChoice, RefusesWhatItCannotPrice)
    {
        const auto refused = [](auto change)
        {
            CollateralChoice c = three();
            change(c);
            EXPECT_THROW(c.validate(), InvalidInput);
        };
        refused([](CollateralChoice &c)
                { c.assets.clear(); });
        refused([](CollateralChoice &c)
                { c.assets[0].forward_spreads.clear(); });
        refused([](CollateralChoice &c)
                { c.assets[1].until = {2.5, 1.0}; });
        refused([](CollateralChoice &c)
                { c.assets[1].forward_spreads[0] = -100.0; });
        refused([](CollateralChoice &c)
                { c.assets[1].volatility = 50.0; });
        refused([](CollateralChoice &c)
                { c.assets[1].volatility = -0.01; });
        refused([](CollateralChoice &c)
                { c.assets[1].mean_reversion = -0.01; });
        refused([](CollateralChoice &c)
                { c.from_bank = {3}; });
        refused([](CollateralChoice &c)
                { c.from_counterparty = {1, 1}; });
        refused([](CollateralChoice &c)
                { c.correlation.pop_back(); });
        refused([](CollateralChoice &c)
                { c.correlation[1] = 0.5; });
        refused([](CollateralChoice &c)
                { c.correlation = {1.0, 0.9, -0.9, 0.9, 1.0, 0.9, -0.9, 0.9, 1.0}; });
        // Two spreads that move as one are a correlation all the same.
        CollateralChoice same = three();
        same.correlation = {1.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 1.0, 1.0};
        same.assets[2].mean_reversion = same.assets[1].mean_reversion;
        EXPECT_NO_THROW(collateral_choice_curve(same, {1.0}, {}, 10));
        // Four that one factor drives: rounding must not refuse them.
        CollateralChoice one_factor;
        one_factor.assets = {flat(0.0, 0.889, 0.0022), flat(0.0, 0.891, 0.0012), flat(0.0, 0.787, 0.0012),
                             flat(0.0, 0.243, 0.0063)};
        one_factor.correlation.assign(16, 1.0);
        for (const Time t : {0.16, 0.161, 0.163, 0.165})
            EXPECT_NO_THROW(constant_cost(one_factor, {t}, 2)) << t;

        EXPECT_THROW(collateral_choice_curve(three(), {}), InvalidInput);
        EXPECT_THROW(collateral_choice_curve(three(), {2.0, 1.0}), InvalidInput);
        EXPECT_THROW(collateral_choice_curve(three(), {1.0}, {7}), InvalidInput);
        ExposurePaths cube = forward_cube(1.15, 1.0, 1.0, 10);
        XvaInputs in = inputs(three());
        in.csa.reset();
        EXPECT_THROW(xva_report(cube, in), InvalidInput);
        cube.measure = ExposureMeasure::Historical;
        EXPECT_THROW(cheapest_to_deliver_colva(cube, Csa{}, {}, in.counterparty, in.own, three()), InvalidInput);
    }
} // namespace quantModeling
