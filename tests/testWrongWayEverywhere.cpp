#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/regulatory/irb.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// blueprint/wp/23-xva.md (#154 C5): wrong-way risk in every adjustment, not
// the CVA and the DVA alone. The oracles are a quadrature that carries the
// density of the forward killed by both hazards, and Black's formula for the
// jump: neither reads the engine's paths.

namespace quantModeling
{
    namespace
    {
        constexpr Real kSpot = 1.10, kVolatility = 0.09;
        constexpr Time kMpor = 10.0 / 250.0;

        CrossCurrencyHullWhiteModel model(Real rates_volatility = 0.010)
        {
            return CrossCurrencyHullWhiteModel(
                HullWhiteCurveModel(0.03, rates_volatility, DiscountCurve(0.04)),
                HullWhiteCurveModel(0.05, 0.8 * rates_volatility, DiscountCurve(0.025)), kSpot, kVolatility,
                {0.35, 0.25, -0.40});
        }

        ExposureSimulationSettings settings(std::size_t paths, bool collateral = false, std::vector<Real> jumps = {})
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.keep_cashflows = true;
            if (collateral)
                s.grid.margin_period_of_risk = kMpor;
            if (!jumps.empty())
                s.jump_at_default = JumpAtDefault{std::move(jumps), CreditCurve({1.0, 3.0}, {0.02, 0.05}), true};
            return s;
        }

        XvaInputs inputs(Real b, Real own_b, bool collateral = false)
        {
            XvaInputs in;
            in.counterparty = CreditCurve({1.0, 3.0}, {0.02, 0.05});
            in.own = CreditCurve(0.015);
            in.lgd_counterparty = 0.6;
            in.lgd_own = 0.55;
            in.borrowing_spread = 0.006;
            in.lending_spread = 0.004;
            in.wrong_way_b = b;
            in.own_wrong_way_b = own_b;
            in.wrong_way_everywhere = true;
            if (collateral)
            {
                in.csa = Csa{};
                in.csa->margin_period_of_risk = kMpor;
                in.collateral_spread = 0.003;
            }
            return in;
        }

        sa_ccr::Trade fx_trade(Real notional, Time maturity, bool long_foreign)
        {
            sa_ccr::Trade t{};
            t.subclass = sa_ccr::SubClass::ForeignExchange;
            t.hedging_set = "EUR/USD";
            t.notional = notional;
            t.long_primary_risk_factor = long_foreign;
            t.maturity = maturity;
            return t;
        }

        CapitalInputs capital(std::vector<sa_ccr::Trade> trades)
        {
            CapitalInputs c;
            c.trades = std::move(trades);
            c.pd = 0.02;
            return c;
        }

        /// A forward, a cross-currency swap and a dollar swap.
        void add_book(CrossCurrencyExposureEngine &engine, Real side = 1.0)
        {
            engine.add(FXForward(1.08, 2.5, 100.0), side);
            engine.add(CrossCurrencySwap(3.0, 60.0, 66.0, 0.025, 0.04), -side);
            engine.add_domestic(make_swap(0.0, 3.0, 0.041, 1, 4, 100.0, true), side);
        }

        std::vector<sa_ccr::Trade> book_trades()
        {
            return {fx_trade(110.0, 2.5, true), fx_trade(66.0, 3.0, false), fx_trade(100.0, 3.0, true)};
        }

        struct Named
        {
            const char *name;
            Estimate value;
        };

        std::vector<Named> figures(const WrongWayAdjustments &w)
        {
            return {{"cva", w.cva}, {"dva", w.dva}, {"unilateral cva", w.cva_unilateral}, {"fca", w.fca}, {"fba", w.fba}, {"fva", w.fva}, {"colva", w.colva}, {"mva", w.mva}, {"kva", w.kva}};
        }

        /// The figures of the report that hold no scenario, in the same order.
        std::vector<Named> independent(const XvaReport &r)
        {
            return {{"cva", r.cva_independent}, {"dva", r.dva_independent}, {"unilateral cva", {r.cva_unilateral, r.cva_unilateral_error}}, {"fca", {r.fca, r.fca_error}}, {"fba", {r.fba, r.fba_error}}, {"fva", {r.fca + r.fba, r.fva_error}}, {"colva", {r.colva, r.colva_error}}, {"mva", {r.mva, r.mva_error}}, {"kva", {r.kva, r.kva_error}}};
        }

        void expect_same(const std::vector<Named> &a, const std::vector<Named> &b)
        {
            for (std::size_t k = 0; k < a.size(); ++k)
            {
                EXPECT_EQ(a[k].value.value, b[k].value.value) << a[k].name;
                EXPECT_EQ(a[k].value.error, b[k].value.error) << a[k].name;
            }
        }

        /// Everything the report said before this option existed.
        void expect_same_report(const XvaReport &a, const XvaReport &b)
        {
            expect_same(independent(a), independent(b));
            EXPECT_EQ(a.cva.value, b.cva.value);
            EXPECT_EQ(a.cva.error, b.cva.error);
            EXPECT_EQ(a.dva.value, b.dva.value);
            EXPECT_EQ(a.dva.error, b.dva.error);
            EXPECT_EQ(a.exposure.discounted_ee, b.exposure.discounted_ee);
            for (std::size_t j = 0; j < a.contributions.size(); ++j)
            {
                EXPECT_EQ(a.contributions[j].incremental_cva, b.contributions[j].incremental_cva);
                EXPECT_EQ(a.contributions[j].incremental_cva_error, b.contributions[j].incremental_cva_error);
            }
        }

        /**
         * The adjustments of N (F_t - K) P(t, T), F a lognormal martingale and
         * the rates known, under both hazards: densities of the Brownian
         * motion of F, killed by one hazard or by both, carried from date to
         * date by the trapezoid rule.
         */
        struct Quadrature
        {
            Real cva = 0.0, dva = 0.0, unilateral = 0.0, fca = 0.0, fba = 0.0, kva = 0.0;
        };

        Quadrature quadrature(const CrossCurrencyHullWhiteModel &m, const std::vector<Time> &times, Real K, Time T,
                              Real N, Real quantity, const XvaInputs &in, const std::vector<Real> &capital_rate,
                              const std::vector<Real> &add_on)
        {
            const Real h = 0.02;
            const auto side = static_cast<std::size_t>(7.5 * std::sqrt(T) / h);
            const std::size_t points = 2 * side + 1; // 0 is one of them
            const auto x = [&](std::size_t k)
            { return h * (static_cast<Real>(k) - static_cast<Real>(side)); };
            using Density = std::vector<Real>;
            const auto carried = [&](const Density &from, Time dt)
            {
                const Real sd = std::sqrt(dt);
                const auto width = static_cast<std::ptrdiff_t>(std::ceil(8.0 * sd / h));
                std::vector<Real> kernel;
                for (std::ptrdiff_t k = -width; k <= width; ++k)
                    kernel.push_back(h / sd * norm_pdf(static_cast<Real>(k) * h / sd));
                Density to(points, 0.0);
                for (std::size_t k = 0; k < points; ++k)
                    for (std::ptrdiff_t j = -width; j <= width; ++j)
                    {
                        const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(k) - j;
                        if (at >= 0 && at < static_cast<std::ptrdiff_t>(points))
                            to[k] += from[static_cast<std::size_t>(at)] * kernel[static_cast<std::size_t>(j + width)];
                    }
                return to;
            };
            const auto total = [](const Density &d)
            {
                Real sum = 0.0;
                for (const Real v : d)
                    sum += v;
                return sum;
            };
            const auto times_of = [&](const Density &a, const std::vector<Real> &b)
            {
                Density out(points);
                for (std::size_t k = 0; k < points; ++k)
                    out[k] = a[k] * b[k];
                return out;
            };
            // The Brownian motion starts at 0: a point mass.
            Density both(points, 0.0);
            both[side] = 1.0;
            Density alone_c = both, alone_i = both;
            std::vector<Real> positive_before, negative_before;
            std::vector<Real> on_dates_fca, on_dates_fba, on_dates_kva;
            Quadrature out;
            Time previous = 0.0;
            for (std::size_t i = 0; i < times.size(); ++i)
            {
                const Time t = times[i], dt = t - previous;
                const Real discount = m.domestic().discount().discount(t);
                const Real bond = t > T - 1e-9 ? 0.0 : m.domestic().discount().discount(T) / discount;
                std::vector<Real> value(points), positive(points), negative(points), capital(points);
                for (std::size_t k = 0; k < points; ++k)
                {
                    const Real F = m.forward_fx(T) * std::exp(kVolatility * x(k) - 0.5 * kVolatility * kVolatility * t);
                    value[k] = quantity * N * bond * (F - K);
                    positive[k] = discount * std::max(value[k], 0.0);
                    negative[k] = discount * std::min(value[k], 0.0);
                    capital[k] = discount * capital_rate[i] * sa_ccr::exposure_at_default(value[k], add_on[i]);
                }
                Density next = carried(both, dt);
                const Density next_c = carried(alone_c, dt), next_i = carried(alone_i, dt);
                // The survival of the period on each state, for the hazard
                // that gives the market's.
                const auto survival = [&](const Density &from, const CreditCurve &curve, Real b)
                {
                    const Real target = curve.survival(t) / curve.survival(previous) * total(from);
                    const auto of = [&](Real a)
                    {
                        std::vector<Real> s(points);
                        for (std::size_t k = 0; k < points; ++k)
                            s[k] = std::exp(-std::exp(std::min(a + b * value[k], 50.0)) * dt);
                        return s;
                    };
                    Real low = -60.0, high = 20.0;
                    for (int step = 0; step < 100; ++step)
                    {
                        const Real mid = 0.5 * (low + high);
                        (total(times_of(from, of(mid))) > target ? low : high) = mid;
                    }
                    return of(0.5 * (low + high));
                };
                const std::vector<Real> q_c = survival(next_c, in.counterparty, in.wrong_way_b);
                const std::vector<Real> q_i = survival(next_i, in.own, -in.own_wrong_way_b);
                std::vector<Real> dies_c(points), dies_i(points);
                for (std::size_t k = 0; k < points; ++k)
                {
                    dies_c[k] = 1.0 - q_c[k];
                    dies_i[k] = 1.0 - q_i[k];
                }
                // E[<e>_i (alive at the start) (defaults in the period)].
                const auto on_default = [&](const Density &before, const std::vector<Real> &e_before,
                                            const std::vector<Real> &e, const std::vector<Real> &dies)
                {
                    const Real end = total(times_of(times_of(carried(before, dt), e), dies));
                    if (i == 0)
                        return end;
                    return 0.5 * (end + total(times_of(carried(times_of(before, e_before), dt), dies)));
                };
                out.cva -= in.lgd_counterparty * on_default(both, positive_before, positive, dies_c);
                out.dva -= in.lgd_own * on_default(both, negative_before, negative, dies_i);
                out.unilateral -= in.lgd_counterparty * on_default(alone_c, positive_before, positive, dies_c);
                both = times_of(times_of(next, q_c), q_i);
                alone_c = times_of(next_c, q_c);
                alone_i = times_of(next_i, q_i);
                on_dates_fca.push_back(total(times_of(both, positive)));
                on_dates_fba.push_back(total(times_of(both, negative)));
                on_dates_kva.push_back(total(times_of(both, capital)));
                const auto step = [&](const std::vector<Real> &e)
                { return dt * (i == 0 ? e[0] : 0.5 * (e[i - 1] + e[i])); };
                out.fca -= in.borrowing_spread * step(on_dates_fca);
                out.fba -= in.lending_spread * step(on_dates_fba);
                out.kva -= in.cost_of_capital * step(on_dates_kva);
                positive_before = positive;
                negative_before = negative;
                previous = t;
            }
            return out;
        }

        /// The capital per unit of EAD and the add-on of one trade at each date.
        void capital_terms(const CapitalInputs &c, const std::vector<Time> &times, std::vector<Real> &rate,
                           std::vector<Real> &add_on)
        {
            for (const Time t : times)
            {
                const auto aged = aged_trade(c.trades[0], t);
                rate.push_back(0.0);
                add_on.push_back(0.0);
                if (!aged)
                    continue;
                const Time m = effective_maturity(c.trades, t);
                ba_cva::Counterparty name;
                name.sector = c.sector;
                name.quality = c.quality;
                name.netting_sets.push_back({1.0, m, false});
                rate.back() = irb::capital_requirement(c.pd, c.lgd, std::min(m, 5.0), false) +
                              ba_cva::capital_reduced({name});
                add_on.back() = sa_ccr::add_ons({*aged}).aggregate();
            }
        }
    } // namespace

    TEST(WrongWayEverywhere, NothingElseMovesAndNoScenarioIsTheReport)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        for (const bool collateral : {false, true})
        {
            const ExposurePaths plain = engine.simulate(settings(400, collateral));
            const ExposurePaths no_jump = engine.simulate(settings(400, collateral, {0.0}));
            const ExposurePaths jump = engine.simulate(settings(400, collateral, {-0.2}));
            for (const bool internal : {false, true})
            {
                XvaInputs in = inputs(0.0, 0.0, collateral);
                in.capital = capital(book_trades());
                if (internal)
                    in.capital->method = ExposureMethod::InternalModel;
                if (collateral)
                {
                    in.initial_margin = DimSettings{};
                    in.initial_margin_spread = 0.004;
                }
                // b = 0 and J = 0 are the independent figures, to the bit.
                const XvaReport none = xva_report(plain, in), zero = xva_report(no_jump, in);
                ASSERT_TRUE(none.wrong_way && zero.wrong_way);
                expect_same(figures(*none.wrong_way), independent(none));
                expect_same(figures(*zero.wrong_way), independent(zero));
                expect_same_report(none, zero);
                for (const Named &f : figures(*none.wrong_way))
                {
                    const std::string name = f.name;
                    if (collateral || (name != "colva" && name != "mva"))
                    {
                        EXPECT_GT(f.value.error, 0.0) << name;
                    }
                }
                // Asked for, the scenarios move no other figure.
                for (const Real b : {0.0, 0.05})
                {
                    XvaInputs off = in;
                    off.wrong_way_b = b;
                    XvaInputs on = off;
                    off.wrong_way_everywhere = false;
                    const ExposurePaths &cube = b == 0.0 ? jump : plain;
                    const XvaReport without = xva_report(cube, off), with = xva_report(cube, on);
                    EXPECT_FALSE(without.wrong_way);
                    expect_same_report(without, with);
                    EXPECT_EQ(with.wrong_way->cva.value, with.cva.value);
                    EXPECT_EQ(with.wrong_way->dva.value, with.dva.value);
                    for (std::size_t k = 0; k < 9; ++k)
                    {
                        const Named now = figures(*with.wrong_way)[k], before = independent(with)[k];
                        if (before.value.value != 0.0)
                        {
                            EXPECT_NE(now.value.value, before.value.value) << now.name << " b=" << b;
                        }
                    }
                }
            }
        }
    }

    TEST(WrongWayEverywhere, ASmallDependenceTendsToIndependence)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        const ExposurePaths cube = engine.simulate(settings(1000, true));
        for (const auto &[method, future] :
             {std::pair{ExposureMethod::SaCcr, FutureExposure::ExpectedProfile},
              std::pair{ExposureMethod::InternalModel, FutureExposure::ExpectedProfile},
              std::pair{ExposureMethod::InternalModel, FutureExposure::PathByPath}})
        {
            XvaInputs in = inputs(1e-10, -1e-10, true);
            in.capital = capital(book_trades());
            in.capital->method = method;
            in.capital->future_exposure = future;
            in.initial_margin = DimSettings{};
            in.initial_margin_spread = 0.004;
            const XvaReport r = xva_report(cube, in);
            const std::vector<Named> now = figures(*r.wrong_way), before = independent(r);
            for (std::size_t k = 0; k < now.size(); ++k)
            {
                EXPECT_NE(before[k].value.value, 0.0) << now[k].name;
                EXPECT_NEAR(now[k].value.value, before[k].value.value, 1e-8 * std::abs(before[k].value.value))
                    << now[k].name;
                EXPECT_NEAR(now[k].value.error, before[k].value.error, 1e-6 * before[k].value.error) << now[k].name;
            }
        }
    }

    /// Seen from the counterparty the trades change sign, the two hazards
    /// and their parameters change places, and so do the CVA and the DVA, the
    /// FCA and the FBA.
    TEST(WrongWayEverywhere, TheTwoSidesSeeTheSameScenario)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine ours(m), theirs(m);
        add_book(ours);
        add_book(theirs, -1.0);
        const XvaInputs in = inputs(0.06, 0.03, true);
        XvaInputs mirrored = in;
        std::swap(mirrored.counterparty, mirrored.own);
        std::swap(mirrored.lgd_counterparty, mirrored.lgd_own);
        std::swap(mirrored.borrowing_spread, mirrored.lending_spread);
        std::swap(mirrored.wrong_way_b, mirrored.own_wrong_way_b);
        const WrongWayAdjustments a = *xva_report(ours.simulate(settings(1000, true)), in).wrong_way;
        const WrongWayAdjustments b = *xva_report(theirs.simulate(settings(1000, true)), mirrored).wrong_way;
        for (const auto &[x, y] : {std::pair{a.cva, b.dva}, std::pair{a.dva, b.cva}, std::pair{a.fca, b.fba},
                                   std::pair{a.fba, b.fca}, std::pair{a.colva, b.colva}})
        {
            EXPECT_NEAR(x.value, -y.value, 1e-9 * std::abs(x.value));
            EXPECT_NEAR(x.error, y.error, 1e-7 * x.error);
        }
    }

    TEST(WrongWayEverywhere, AnFxForwardUnderBothHazardsIsItsQuadrature)
    {
        const CrossCurrencyHullWhiteModel m = model(1e-9); // rates that do not move
        const Time T = 3.0;
        const Real K = 1.13, N = 100.0;
        for (const Real quantity : {1.0, -1.0})
            for (const auto &[b, own_b] : {std::pair{0.06, 0.0}, std::pair{-0.04, 0.0}, std::pair{0.05, 0.08}})
            {
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(K, T, N), quantity);
                XvaInputs in = inputs(b, own_b);
                in.capital = capital({fx_trade(N * kSpot, T, quantity > 0.0)});
                const XvaReport r = xva_report(engine.simulate(settings(20000)), in);
                std::vector<Real> rate, add_on;
                capital_terms(*in.capital, r.exposure.times, rate, add_on);
                const Quadrature exact = quadrature(m, r.exposure.times, K, T, N, quantity, in, rate, add_on);
                const WrongWayAdjustments &w = *r.wrong_way;
                for (const auto &[name, value, want, market] :
                     {std::tuple{"cva", w.cva, exact.cva, r.cva_independent.value},
                      std::tuple{"dva", w.dva, exact.dva, r.dva_independent.value},
                      std::tuple{"unilateral", w.cva_unilateral, exact.unilateral, r.cva_unilateral},
                      std::tuple{"fca", w.fca, exact.fca, r.fca}, std::tuple{"fba", w.fba, exact.fba, r.fba},
                      std::tuple{"kva", w.kva, exact.kva, r.kva}})
                {
                    EXPECT_NEAR(value.value, want, 3.5 * value.error)
                        << name << " b=" << b << " own=" << own_b << " quantity=" << quantity;
                    // An error that says something: under 2 % of the figure.
                    EXPECT_LT(value.error, 0.02 * std::abs(want)) << name;
                    // Where the counterparty dies with the value, less is
                    // funded and less capital held.
                    if (own_b == 0.0 && std::string(name) == "fca")
                    {
                        EXPECT_EQ(b > 0.0, std::abs(want) < std::abs(market)) << b;
                    }
                }
            }
    }

    /// MVA and ColVA from their definition, on the margins of the same model.
    TEST(WrongWayEverywhere, MarginsAreHeldWhileBothPartiesLiveOnThePath)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        const ExposurePaths cube = engine.simulate(settings(800, true));
        XvaInputs in = inputs(0.06, 0.04, true);
        in.initial_margin = DimSettings{};
        in.initial_margin_spread = 0.004;
        const XvaReport r = xva_report(cube, in);
        const std::vector<std::size_t> all{0, 1, 2};
        const InitialMargin posted = DynamicInitialMargin::fit(cube, kMpor, all).margin(cube);
        const std::vector<Real> held = discounted_collateral_paths(cube, *in.csa, all);
        const PathwiseSurvival q_c = wrong_way_survival(cube, all, in.counterparty, 0.06);
        const PathwiseSurvival q_i = wrong_way_survival(cube, all, in.own, -0.04);
        const std::size_t n = cube.dates(), k = posted.times.size();
        Real mva = 0.0, colva = 0.0;
        for (std::size_t p = 0; p < cube.paths; ++p)
        {
            Real margin_before = 0.0, held_before = 0.0;
            Time previous = 0.0;
            for (std::size_t c = 0; c < k; ++c)
            {
                const auto i = static_cast<std::size_t>(
                    std::find(cube.times.begin(), cube.times.end(), posted.times[c]) - cube.times.begin());
                const Real alive = q_c.survival[p * n + i] * q_i.survival[p * n + i];
                const Real im = alive * cube.discount_weight[p * n + i] * posted.margin[p * k + c];
                const Real vm = alive * held[p * k + c];
                const Time dt = posted.times[c] - previous;
                mva -= 0.004 * dt * (c == 0 ? im : 0.5 * (im + margin_before));
                colva -= 0.003 * dt * (c == 0 ? vm : 0.5 * (vm + held_before));
                margin_before = im;
                held_before = vm;
                previous = posted.times[c];
            }
        }
        const Real count = static_cast<Real>(cube.paths);
        EXPECT_NEAR(r.wrong_way->mva.value, mva / count, 1e-10 * std::abs(mva / count));
        EXPECT_NEAR(r.wrong_way->colva.value, colva / count, 1e-10 * std::abs(colva / count));
    }

    /**
     * The jump: funding, collateral and capital are read while the
     * counterparty is alive, at a spot whose mean is F S_C(t)^J, and the
     * unilateral CVA at the one that has jumped.
     */
    TEST(WrongWayEverywhere, UnderAJumpAnFxForwardIsBlacksFormula)
    {
        const auto black = [](Real forward, Real strike, Real deviation, bool call)
        {
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                        : strike * norm_cdf(-d2) - forward * norm_cdf(-d1);
        };
        const CrossCurrencyHullWhiteModel m = model();
        const Time T = 5.0;
        const Real K = 1.15, N = 100.0;
        for (const Real quantity : {1.0, -1.0})
            for (const Real J : {-0.30, 0.25})
            {
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(K, T, N), quantity);
                const XvaInputs in = inputs(0.0, 0.0);
                const XvaReport r = xva_report(engine.simulate(settings(20000, false, {J})), in);
                const std::vector<Time> &times = r.exposure.times;
                const std::vector<Real> cost = running_cost_weights(times, in.counterparty, in.own, 1.0);
                const std::vector<Real> dies = first_to_default_weights(times, in.counterparty, CreditCurve(0.0));
                Real fca = 0.0, fba = 0.0, unilateral = 0.0;
                for (std::size_t i = 0; i < times.size() && times[i] < T - 1e-9; ++i)
                {
                    const Real mean = m.forward_fx(T) * std::pow(in.counterparty.survival(times[i]), J);
                    const Real sd = std::sqrt(m.forward_variance(0.0, T) - m.forward_variance(times[i], T));
                    const Real unit = N * m.domestic().discount().discount(T);
                    fca += in.borrowing_spread * cost[i] * unit * black(mean, K, sd, quantity > 0.0);
                    fba -= in.lending_spread * cost[i] * unit * black(mean, K, sd, quantity < 0.0);
                    unilateral -=
                        in.lgd_counterparty * dies[i] * unit * black(mean * (1.0 + J), K, sd, quantity > 0.0);
                }
                const WrongWayAdjustments &w = *r.wrong_way;
                EXPECT_NEAR(w.fca.value, fca, 3.5 * w.fca.error) << J << " " << quantity;
                EXPECT_NEAR(w.fba.value, fba, 3.5 * w.fba.error) << J << " " << quantity;
                EXPECT_NEAR(w.cva_unilateral.value, unilateral, 3.5 * w.cva_unilateral.error) << J << " " << quantity;
                // The drift is seen: the old figure is far from it.
                EXPECT_GT(std::abs(r.fca - fca), 5.0 * r.fca_error) << J << " " << quantity;
            }
    }

    /// Under a jump the ColVA is on the value before the default, and the
    /// capital of an option at the moneyness its drifting spot gives it.
    TEST(WrongWayEverywhere, UnderAJumpTheMarginAndTheCapitalFollowTheDrift)
    {
        const CrossCurrencyHullWhiteModel m = model(1e-9);
        const Real J = -0.3, K = 1.12;
        {
            CrossCurrencyExposureEngine engine(m);
            engine.add(FXForward(K, 3.0, 100.0));
            const XvaInputs in = inputs(0.0, 0.0, true);
            const ExposurePaths cube = engine.simulate(settings(20000, true, {J}));
            const XvaReport r = xva_report(cube, in);
            const std::vector<Real> weight =
                running_cost_weights(r.exposure.times, in.counterparty, in.own, in.collateral_spread);
            const DiscountCurve &d = m.domestic().discount();
            Real colva = 0.0;
            for (std::size_t i = 0; i < weight.size(); ++i)
            {
                // The margin called at t - MPoR.
                const Time t = r.exposure.times[i], s = std::max(t - kMpor, 0.0);
                const Real F = m.forward_fx(3.0) * std::pow(in.counterparty.survival(s), J);
                colva += weight[i] * d.discount(t) * 100.0 * d.discount(3.0) / d.discount(s) * (F - K);
            }
            EXPECT_NEAR(r.wrong_way->colva.value, colva, 3.5 * r.wrong_way->colva.error);
            EXPECT_GT(std::abs(r.colva - colva), 5.0 * r.colva_error);
        }
        CrossCurrencyExposureEngine engine(m);
        engine.add(VanillaOption(std::make_shared<PlainVanillaPayoff>(OptionType::Call, K),
                                 std::make_shared<EuropeanExercise>(3.0), 100.0));
        ExposureSimulationSettings s = settings(2000, false, {J});
        s.option_underlying = true;
        const ExposurePaths cube = engine.simulate(s);
        XvaInputs in = inputs(0.0, 0.0);
        sa_ccr::Trade option = fx_trade(110.0, 3.0, true);
        option.option = sa_ccr::OptionTerms{sa_ccr::OptionType::Call, sa_ccr::OptionSide::Bought, kSpot, K, 3.0};
        in.capital = capital({option});
        in.capital->option_underlying = {OptionUnderlyingPaths{cube.option_underlying[0], true, {}}};
        const Real kva_jump = xva_report(cube, in).wrong_way->kva.value;
        // By hand: the same capital on the cube before the default.
        const ExposurePaths &alive = cube.jump->alive;
        CapitalInputs moved = *in.capital;
        for (std::size_t c = 0; c < cube.paths * cube.dates(); ++c)
            moved.option_underlying[0]->values[c] *=
                std::pow(in.counterparty.survival(cube.times[c % cube.dates()]), J);
        const CapitalProfile profile = projected_capital(alive, moved);
        const Real want = kva(profile.times, profile.discounted_capital, in.counterparty, in.own, in.cost_of_capital);
        EXPECT_NEAR(kva_jump, want, 1e-12 * std::abs(want));
        const CapitalProfile unmoved = projected_capital(alive, *in.capital);
        EXPECT_GT(std::abs(kva(unmoved.times, unmoved.discounted_capital, in.counterparty, in.own,
                               in.cost_of_capital) -
                           want),
                  1e-3 * std::abs(want));
    }

    /// The dispersion of each figure between seeds over the error it reports.
    void errors_are_the_dispersion(std::size_t paths, int seeds, Real band)
    {
        const CrossCurrencyHullWhiteModel m = model();
        for (const auto &[b, own_b, jump, collateral, hazard] :
             {// A weak name: with a(t) taken as known the unilateral CVA's
              // error is 1.8 times too small.
              std::tuple{-0.1, 0.0, 0.0, false, 0.15}, std::tuple{-0.08, 0.0, 0.0, false, 0.0},
              std::tuple{0.05, 0.08, 0.0, false, 0.0},
              std::tuple{-0.06, -0.06, 0.0, true, 0.0},
              std::tuple{0.0, 0.0, -0.25, true, 0.0}})
        {
            CrossCurrencyExposureEngine engine(m);
            add_book(engine);
            XvaInputs in = inputs(b, own_b, collateral);
            in.capital = capital(book_trades());
            in.capital->method = collateral ? ExposureMethod::InternalModel : ExposureMethod::SaCcr;
            if (hazard > 0.0)
                in.counterparty = CreditCurve(hazard);
            if (collateral)
            {
                in.initial_margin = DimSettings{};
                in.initial_margin_spread = 0.004;
            }
            std::array<Real, 9> sum{}, sum2{}, variance{};
            std::vector<Named> last;
            for (int k = 0; k < seeds; ++k)
            {
                ExposureSimulationSettings s =
                    settings(paths, collateral, jump != 0.0 ? std::vector<Real>{jump} : std::vector<Real>{});
                s.seed = 500 + static_cast<std::uint64_t>(k);
                last = figures(*xva_report(engine.simulate(s), in).wrong_way);
                for (std::size_t f = 0; f < last.size(); ++f)
                {
                    sum[f] += last[f].value.value;
                    sum2[f] += last[f].value.value * last[f].value.value;
                    variance[f] += last[f].value.error * last[f].value.error / seeds;
                }
            }
            for (std::size_t f = 0; f < last.size(); ++f)
            {
                if (variance[f] == 0.0)
                    continue;
                const Real mean = sum[f] / seeds;
                const Real dispersion = std::sqrt((sum2[f] / seeds - mean * mean) * seeds / (seeds - 1.0));
                const Real ratio = dispersion / std::sqrt(variance[f]);
                EXPECT_NEAR(ratio, 1.0, band)
                    << last[f].name << " b=" << b << " own=" << own_b << " J=" << jump << " csa=" << collateral;
            }
        }
    }

    // A standard deviation on 40 draws is known to 11 %.
    TEST(WrongWayEverywhere, TheErrorsAreTheDispersionBetweenSeeds)
    {
        errors_are_the_dispersion(400, 40, 0.4);
    }

    TEST(WrongWayEverywhere, WhatItCannotDoIsRefused)
    {
        const CrossCurrencyHullWhiteModel m = model();
        CrossCurrencyExposureEngine engine(m);
        add_book(engine);
        const ExposurePaths cube = engine.simulate(settings(100)), jump = engine.simulate(settings(100, false, {-0.1}));
        XvaInputs in = inputs(0.05, 0.05);
        EXPECT_NO_THROW(xva_report(cube, in));
        in.wrong_way_everywhere = false; // the bank's hazard would be ignored
        EXPECT_THROW(xva_report(cube, in), InvalidInput);
        EXPECT_THROW(xva_report(cube, inputs(0.05, std::nan(""))), InvalidInput);
        EXPECT_THROW(xva_report(jump, inputs(0.0, 0.05)), InvalidInput);
        in = inputs(0.05, 0.0);
        in.capital = capital(book_trades());
        in.capital->method = ExposureMethod::InternalModel;
        EXPECT_NO_THROW(xva_report(cube, in));
        EXPECT_THROW(xva_report(cube, in, nullptr, &cube), InvalidInput);
        // The reduction, on a card or not, says why it cannot.
        EXPECT_NE(reduction_obstacle(inputs(0.05, 0.0)).find("wrong-way"), std::string::npos);
        EXPECT_THROW(netting_set_request(inputs(0.0, 0.0)), InvalidInput);
        XvaInputs before = inputs(0.05, 0.0);
        before.wrong_way_everywhere = false;
        EXPECT_TRUE(reduction_obstacle(before).empty());
    }
} // namespace quantModeling
