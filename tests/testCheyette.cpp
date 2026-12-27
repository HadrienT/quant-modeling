// Cheyette with a constant volatility against the library's Hull-White
// (blueprint/wp/39-rates-smile.md): the same model, reached through another
// state, another engine and other formulas.

#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/swaption_lsm.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp"
#include "quantModeling/models/rates/cheyette_sim_model.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        /// Zero rates from 3 % to 4.5 %, plus a constant spread.
        DiscountCurve curve(Real spread = 0.0)
        {
            std::vector<Time> t{0.5, 1, 2, 3, 5, 7, 10, 15, 20, 30};
            std::vector<Real> df;
            for (const Time u : t)
                df.push_back(std::exp(-(0.03 + 0.0015 * std::min(u, 10.0) + spread) * u));
            return {t, df, CurveExtrapolation::FlatForward};
        }

        PricingSettings settings(int paths)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 7;
            return s;
        }

        PricingResult price(const Instrument &trade, const CheyetteModel &model, int paths)
        {
            CheyetteSwaptionEngine engine(
                PricingContext{MarketView{}, settings(paths), std::make_shared<CheyetteModel>(model)});
            trade.accept(engine);
            return engine.results();
        }
    } // namespace

    TEST(Cheyette, EveryPathIsTheHullWhiteHybridsPath)
    {
        // The hybrid of issue #86 steps (x, int x) with moments integrated by
        // Gauss-Legendre and y(t) in closed form; on the same normals the
        // bonds and the bank account must be the same numbers.
        const TimeLine dates{0.25, 1.0, 1.01, 4.0, 12.0};
        std::vector<SampleDef> defline(dates.size());
        for (std::size_t i = 0; i < dates.size(); ++i)
            defline[i].discount_mats = {dates[i], dates[i] + 0.5, dates[i] + 10.0};
        for (const Real a : {-0.02, 0.003, 0.05, 0.4})
        {
            HullWhiteEquitySimModel<Real> hybrid(100.0, 0.0, 0.2, HullWhiteCurveModel(a, 0.012, curve()), 0.3);
            CheyetteSimModel cheyette(CheyetteModel(a, 0.012, curve()));
            hybrid.init(dates, defline);
            cheyette.init(dates, defline);
            ASSERT_EQ(hybrid.sim_dim(), 3 * dates.size());
            ASSERT_EQ(cheyette.sim_dim(), 2 * dates.size());
            Scenario<Real> hw, ch;
            allocate_scenario(hw, defline, 1);
            allocate_scenario(ch, defline, 1);
            PhiloxGaussianSource source(5);
            for (int p = 0; p < 200; ++p)
            {
                source.set_path(static_cast<std::uint64_t>(p));
                std::vector<double> z3, z2;
                for (std::size_t i = 0; i < dates.size(); ++i)
                {
                    const double zx = source.next(), zi = source.next(), equity = source.next();
                    z3.insert(z3.end(), {zx, zi, equity});
                    z2.insert(z2.end(), {zx, zi});
                }
                hybrid.generate_path(z3, hw);
                cheyette.generate_path(z2, ch);
                for (std::size_t i = 0; i < dates.size(); ++i)
                {
                    ASSERT_NEAR(ch[i].numeraire / hw[i].numeraire, 1.0, 1e-12) << "a=" << a << " t=" << dates[i];
                    for (std::size_t k = 0; k < 3; ++k)
                        ASSERT_NEAR(ch[i].discounts[k] / hw[i].discounts[k], 1.0, 1e-12)
                            << "a=" << a << " t=" << dates[i] << " bond " << k;
                }
            }
        }
    }

    TEST(Cheyette, TheStateYIsHullWhitesVarianceAndTheBondsAreItsBonds)
    {
        const Real a = 0.07, sigma = 0.011;
        const CheyetteModel cheyette(a, sigma, curve());
        const HullWhiteCurveModel hw(a, sigma, curve());
        CheyetteModel::State s;
        Time t = 0.0;
        for (const Time dt : {0.1, 0.9, 3.0, 6.0})
        {
            s = cheyette.step(dt)(s, 0.7, -0.4);
            t += dt;
            EXPECT_NEAR(s.y, hw.y(t), 1e-15) << "t=" << t;
            for (const Time T : {t, t + 0.25, t + 10.0})
                EXPECT_NEAR(cheyette.zcb(t, T, s.x, s.y), hw.zcb(t, T, s.x), 1e-14) << "t=" << t << " T=" << T;
        }
    }

    TEST(Cheyette, OneStepHasTheLawOfTwo)
    {
        // The step is affine in the state and in its normals: its means and
        // covariances follow from a few evaluations.
        const CheyetteModel m(0.09, 0.013, curve());
        const auto whole = m.step(5.0), first = m.step(1.7), second = m.step(3.3);
        const CheyetteModel::State start{0.004, 0.0002, 0.01};
        const auto one = [&](double z1, double z2)
        { return whole(start, z1, z2); };
        const auto two = [&](double z1, double z2, double z3, double z4)
        { return second(first(start, z1, z2), z3, z4); };
        const auto m1 = one(0, 0), m2 = two(0, 0, 0, 0);
        EXPECT_NEAR(m1.x, m2.x, 1e-16);
        EXPECT_NEAR(m1.y, m2.y, 1e-17);
        EXPECT_NEAR(m1.integral, m2.integral, 1e-15);
        Real xx1 = 0, xi1 = 0, ii1 = 0, xx2 = 0, xi2 = 0, ii2 = 0;
        for (const auto &e : {one(1, 0), one(0, 1)})
        {
            xx1 += (e.x - m1.x) * (e.x - m1.x);
            xi1 += (e.x - m1.x) * (e.integral - m1.integral);
            ii1 += (e.integral - m1.integral) * (e.integral - m1.integral);
        }
        for (const auto &e : {two(1, 0, 0, 0), two(0, 1, 0, 0), two(0, 0, 1, 0), two(0, 0, 0, 1)})
        {
            xx2 += (e.x - m2.x) * (e.x - m2.x);
            xi2 += (e.x - m2.x) * (e.integral - m2.integral);
            ii2 += (e.integral - m2.integral) * (e.integral - m2.integral);
        }
        EXPECT_NEAR(xx1 / xx2, 1.0, 1e-12);
        EXPECT_NEAR(xi1 / xi2, 1.0, 1e-12);
        EXPECT_NEAR(ii1 / ii2, 1.0, 1e-12);
    }

    TEST(Cheyette, WithoutMeanReversionItIsHoLee)
    {
        // a = 0, which HullWhiteCurveModel refuses: x = sigma W + sigma^2 t^2 / 2,
        // int x ~ N(sigma^2 t^3 / 6, sigma^2 t^3 / 3).
        const Real sigma = 0.01;
        const Time t = 4.0;
        const CheyetteModel m(0.0, sigma, curve());
        EXPECT_DOUBLE_EQ(m.G(1.0, 6.0), 5.0);
        const auto step = m.step(t);
        const auto mean = step({}, 0, 0), z1 = step({}, 1, 0), z2 = step({}, 0, 1);
        EXPECT_NEAR(mean.y, sigma * sigma * t, 1e-18);
        EXPECT_NEAR(mean.x, sigma * sigma * t * t / 2, 1e-18);
        EXPECT_NEAR(mean.integral, sigma * sigma * t * t * t / 6, 1e-17);
        EXPECT_NEAR(z1.x - mean.x, sigma * std::sqrt(t), 1e-16);
        const Real v = std::pow(z1.integral - mean.integral, 2) + std::pow(z2.integral - mean.integral, 2);
        EXPECT_NEAR(v, sigma * sigma * t * t * t / 3, 1e-16);
    }

    TEST(Cheyette, AScriptRepricesTheCurveAndReadsTheShortRate)
    {
        const Date today = Date::from_iso("2024-06-03"), t1 = today + 2 * 365, t2 = today + 9 * 365;
        const auto run = [&](const std::string &script)
        {
            ScriptedProduct<Real> product(script, ValuationContext{today});
            CheyetteSimModel model(CheyetteModel(0.05, 0.012, curve()));
            return simulate<Real>(product, model, settings(65536));
        };
        const auto bond = run(t1.to_iso() + "\n    pays df(" + t2.to_iso() + ")\n");
        EXPECT_NEAR(bond.npv(), curve().discount(9.0), 4.0 * bond.std_error());
        EXPECT_LT(bond.std_error(), 1e-4);
        // E[r(t) / B(t)] = -dP(0, t)/dt; t = 4 is inside a pillar interval.
        const auto rate = run((today + 4 * 365).to_iso() + "\n    pays spot()\n");
        const Real h = 1e-4, slope = (curve().discount(4.0 - h) - curve().discount(4.0 + h)) / (2.0 * h);
        EXPECT_NEAR(rate.npv(), slope, 4.0 * rate.std_error());
        EXPECT_LT(rate.std_error(), 1e-4);
    }

    TEST(Cheyette, EuropeanSwaptionsAreHullWhitesClosedForm)
    {
        const Real a = 0.04, sigma = 0.011;
        for (const Real basis : {0.0, 0.0025})
        {
            const CheyetteModel cheyette(a, sigma, curve(), curve(basis));
            const HullWhiteCurveModel hw(a, sigma, curve(), curve(basis));
            for (const Time expiry : {1.0, 5.0})
                for (const Real strike : {0.03, 0.045, 0.06})
                    for (const bool payer : {true, false})
                    {
                        const Swaption s{make_swap(expiry, 7.0, strike, 1, 4, 1.0, payer), expiry};
                        const Real exact = hull_white_european_swaption(s, hw);
                        const PricingResult mc = price(s, cheyette, 65536);
                        EXPECT_NEAR(mc.npv, exact, 4.0 * mc.mc_std_error)
                            << "basis=" << basis << " T=" << expiry << " K=" << strike << " payer=" << payer;
                        // 0.2 bp of the notional: the agreement says something.
                        EXPECT_LT(mc.mc_std_error, 2e-5);
                    }
        }
    }

    TEST(Cheyette, BermudanSwaptionsAreHullWhitesLattice)
    {
        const Real a = 0.03, sigma = 0.01;
        const CheyetteModel cheyette(a, sigma, curve(), curve(0.0025));
        const HullWhiteCurveModel hw(a, sigma, curve(), curve(0.0025));
        for (const bool payer : {true, false})
            for (const Real strike : {0.04, 0.05})
            {
                std::vector<Time> dates;
                for (int i = 1; i < 10; ++i)
                    dates.push_back(i);
                const BermudanSwaption b{make_swap(1.0, 9.0, strike, 1, 4, 1.0, payer), dates};
                // Refined: the default 401 points are up to 0.13 % too high here.
                const Real lattice = hull_white_bermudan_swaption(b, hw, {3201, 8.0});
                const PricingResult mc = price(b, cheyette, 131072);
                EXPECT_LT(mc.npv, lattice + 4.0 * mc.mc_std_error) << "K=" << strike << " payer=" << payer;
                EXPECT_GT(mc.npv, lattice * 0.9995 - 4.0 * mc.mc_std_error) << "K=" << strike << " payer=" << payer;
                EXPECT_LT(mc.mc_std_error, 0.0025 * lattice);
            }
    }

    TEST(Cheyette, BermudansWithASpreadAndExerciseBetweenCouponsAreTheLattices)
    {
        const Real a = 0.03, sigma = 0.01;
        const BermudanSwaption b{make_swap(1.5, 8.0, 0.045, 1, 4, 1.0, false, 0.002), {0.7, 1.9, 3.5, 6.2}};
        const Real lattice = hull_white_bermudan_swaption(b, HullWhiteCurveModel(a, sigma, curve()), {3201, 8.0});
        const PricingResult mc = price(b, CheyetteModel(a, sigma, curve()), 131072);
        EXPECT_LT(mc.npv, lattice + 4.0 * mc.mc_std_error);
        EXPECT_GT(mc.npv, lattice * 0.9995 - 4.0 * mc.mc_std_error);
        EXPECT_LT(mc.mc_std_error, 0.0025 * lattice);
    }

    TEST(Cheyette, TheShortRateTodayIsFiniteOnACurveThatJumpsAtZero)
    {
        // Discount factors held flat before the first pillar (the default):
        // no forward there, then the first segment's.
        const DiscountCurve jump({0.5, 1.0, 5.0}, {0.985, 0.97, 0.85});
        CheyetteSimModel sim(CheyetteModel(0.03, 0.01, jump));
        sim.init({0.0, 0.5}, std::vector<SampleDef>(2));
        Scenario<Real> path;
        allocate_scenario(path, std::vector<SampleDef>(2), 1);
        sim.generate_path(std::vector<double>{0.0, 0.0}, path);
        EXPECT_NEAR(path[0].spots[0], 0.0, 1e-9);
        EXPECT_NEAR(path[1].spots[0], std::log(0.985 / 0.97) / 0.5, 1e-4);
    }

    TEST(Cheyette, ThePriceDoesNotDependOnTheThreads)
    {
        const CheyetteModel m(0.03, 0.01, curve());
        const InterestRateSwap swap = make_swap(1.0, 5.0, 0.04);
        const std::vector<Time> dates{1.0, 2.0, 3.0, 4.0, 5.0};
        CheyetteSimModel alone(m), shared(m);
        ThreadPool pool;
        pool.start(3);
        const MultiCurve curves{m.discount(), m.projection()};
        const auto one = simulate_swaption(swap, dates, curves, alone, settings(16384));
        const auto four = simulate_swaption(swap, dates, curves, shared, settings(16384), {}, &pool);
        EXPECT_EQ(one.npv(), four.npv());
        EXPECT_EQ(one.std_error(), four.std_error());
    }

    TEST(Cheyette, RefusesWhatItDoesNotPrice)
    {
        EXPECT_THROW(CheyetteModel(0.03, 0.0, curve()), InvalidInput);
        EXPECT_THROW(CheyetteModel(std::nan(""), 0.01, curve()), InvalidInput);
        const CheyetteModel m(0.03, 0.01, curve());
        EXPECT_THROW(m.step(0.0), InvalidInput);
        EXPECT_THROW(price(Swaption{make_swap(1.0, 5.0, 0.04), 2.0}, m, 1024), InvalidInput);
        EXPECT_THROW(price(BermudanSwaption{make_swap(1.0, 5.0, 0.04), {2.0, 1.0}}, m, 1024), InvalidInput);
        // Expiring now: the swap or nothing, as Hull-White's closed form.
        const Swaption today{make_swap(0.0, 5.0, 0.02), 0.0};
        EXPECT_NEAR(price(today, m, 1024).npv, hull_white_european_swaption(today, HullWhiteCurveModel(0.03, 0.01, curve())),
                    1e-14);
        // A pilot too small to learn a rule is refused, not priced.
        const MultiCurve curves{m.discount(), m.projection()};
        CheyetteSimModel small(m);
        EXPECT_THROW(simulate_swaption(make_swap(1.0, 5.0, 0.04), {1.0, 2.0}, curves, small, settings(1024), {500, 4}),
                     InvalidInput);
        // A mean reversion whose bonds overflow.
        EXPECT_THROW(price(Swaption{make_swap(1.0, 9.0, 0.04), 1.0}, CheyetteModel(-100.0, 0.01, curve()), 1024),
                     InvalidInput);
        // No coupon left to enter: worth nothing.
        EXPECT_EQ(price(BermudanSwaption{make_swap(1.0, 5.0, 0.04), {7.0}}, m, 1024).npv, 0.0);
        CheyetteSimModel sim(m);
        SampleDef forward;
        forward.forward_mats = {2.0};
        EXPECT_THROW(sim.init({1.0}, {forward}), InvalidInput);
    }

} // namespace quantModeling
