// The daily P&L explain (blueprint/wp/40-exotic-desk.md). Properties: the terms
// and the unexplained add up to the change of value that value_book gives; what
// is left out vanishes at third order in the moves; each risk factor moved alone
// lands in its own terms; a mark the factors do not see is reported as such; a
// dividend paid is not a loss; two books that differ are refused.
#include <gtest/gtest.h>

#include "quantModeling/market/smile_factors.hpp"
#include "quantModeling/pricers/pnl_explain.hpp"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace quantModeling::book
{
    namespace
    {
        const std::vector<Time> kPillars = {0.1, 0.25, 0.5, 1.0, 2.0};

        Position option(std::string key, bool call, Real K, Time T, bool american, Real qty)
        {
            Position p;
            p.key = std::move(key);
            p.underlying = "IDX";
            p.is_call = call;
            p.strike = K;
            p.expiry = T;
            p.american = american;
            p.quantity = qty;
            p.multiplier = 100.0;
            return p;
        }

        Position future(Time T, Real qty)
        {
            Position p;
            p.key = "fut";
            p.underlying = "IDX";
            p.kind = PositionKind::Future;
            p.expiry = T;
            p.quantity = qty;
            p.multiplier = 50.0;
            return p;
        }

        struct State
        {
            Real spot = 5000.0, rate = 0.04, dividend = 0.013;
            Real level = 0.18, skew = -0.10, curvature = 0.06;
        };

        SmileFactorCurve surface(const State &s)
        {
            SmileFactorCurve c;
            c.expiries = kPillars;
            for (Time t : kPillars) // a term structure, so that rolling down it matters
                c.factors.push_back({s.level + 0.01 * std::sqrt(t), s.skew / (1.0 + t), s.curvature});
            return c;
        }

        std::vector<Position> book()
        {
            return {option("c", true, 5200.0, 0.3, false, -3.0), option("p", false, 4600.0, 0.4, false, 5.0),
                    option("p_long", false, 5000.0, 1.3, false, -2.0), option("am", false, 5100.0, 0.7, true, 2.0),
                    future(0.25, 1.0)};
        }

        /// The book on a market whose own marks lie on the factors' surface.
        Request valued(const State &s, Time after, const std::vector<Position> &positions)
        {
            Request r;
            Underlying u;
            u.key = "IDX";
            u.spot = s.spot;
            u.rate = s.rate;
            u.dividend_yield = s.dividend;
            r.underlyings = {u};
            const SmileFactorCurve c = surface(s);
            for (Position p : positions)
            {
                p.expiry -= after;
                const Real F = s.spot * std::exp((s.rate - s.dividend) * p.expiry);
                if (p.kind == PositionKind::Option)
                    p.vol = c.at(p.expiry).vol(smile_moneyness(p.strike, F, p.expiry));
                r.positions.push_back(p);
            }
            return r;
        }

        ExplainRequest request(const State &a, const State &b, Time elapsed, const std::vector<Position> &positions = book())
        {
            ExplainRequest r;
            r.open = valued(a, 0.0, positions);
            r.close = valued(b, elapsed, positions);
            r.elapsed = elapsed;
            r.open_factors["IDX"] = surface(a);
            r.close_factors["IDX"] = surface(b);
            return r;
        }

        /// The moves of a rough day, times h; the time and the two carries,
        /// which are expanded at first order only, times h squared.
        State moved(const State &a, Real h)
        {
            State b = a;
            b.spot *= 1.0 - 0.03 * h;
            b.level += 0.02 * h;
            b.skew -= 0.015 * h;
            b.curvature += 0.01 * h;
            b.rate += 0.001 * h * h;
            b.dividend -= 0.0005 * h * h;
            return b;
        }

        constexpr Time kDay = 1.0 / 365.0;
    } // namespace

    TEST(PnlExplain, TermsAndUnexplainedAddUpToTheChangeOfValue)
    {
        const State a;
        const ExplainRequest r = request(a, moved(a, 1.0), kDay);
        const ExplainResult e = explain_pnl(r);
        const Result v0 = value_book(r.open), v1 = value_book(r.close);
        ASSERT_EQ(e.positions.size(), r.open.positions.size());
        Real sum = 0.0;
        for (std::size_t i = 0; i < e.positions.size(); ++i)
        {
            const PnlExplain &p = e.positions[i].pnl;
            const Real change = v1.positions[i].dollars.value - v0.positions[i].dollars.value;
            const Real scale = std::abs(v0.positions[i].dollars.value);
            EXPECT_NEAR(p.actual, change, 1e-12 * scale) << e.positions[i].key;
            EXPECT_NEAR(p.terms.total() + p.unexplained, p.actual, 1e-12 * scale) << e.positions[i].key;
            sum += p.unexplained;
        }
        EXPECT_NEAR(e.total.unexplained, sum, 1e-9 * std::abs(e.total.value_open));
        EXPECT_NEAR(e.total.explained + e.total.unexplained, e.total.actual, 1e-9 * std::abs(e.total.value_open));
        ASSERT_EQ(e.underlyings.size(), 1u);
        EXPECT_DOUBLE_EQ(e.underlyings[0].pnl.actual, e.total.actual);
        EXPECT_LT(std::abs(e.total.unexplained), 0.05 * std::abs(e.total.actual));
    }

    TEST(PnlExplain, WhatIsLeftVanishesAtThirdOrder)
    {
        // A wrong coefficient of any first- or second-order term leaves a
        // residual of order 1 or 2.
        const State a;
        std::vector<ExplainResult> e;
        const std::vector<Real> h = {0.5, 0.25, 0.125};
        for (Real x : h)
            e.push_back(explain_pnl(request(a, moved(a, x), kDay * x * x)));
        for (std::size_t i = 0; i < e[0].positions.size(); ++i)
        {
            if (e[0].positions[i].key == "fut")
                continue;
            const Real coarse = std::abs(e[1].positions[i].pnl.unexplained), fine = std::abs(e[2].positions[i].pnl.unexplained);
            const Real order = std::log2(coarse / fine);
            EXPECT_GT(order, 2.7) << e[0].positions[i].key << " " << coarse << " " << fine;
        }
    }

    TEST(PnlExplain, EachFactorAloneLandsInItsOwnTerms)
    {
        const State a;
        const Time instant = 1e-7; // no time passes, as far as the prices can tell
        const std::vector<Position> put = {option("p", false, 4600.0, 0.4, false, 5.0)};
        const auto run = [&](State b)
        { return explain_pnl(request(a, b, instant, put)).total; };

        State b = a;
        b.level += 0.001;
        PnlTerms t = run(b).terms;
        EXPECT_GT(std::abs(t.vega_level), 100.0);
        // The pillars' skew and curvature do not move; the level's
        // interpolation in total variance is the same function on both dates.
        EXPECT_NEAR(t.delta + t.gamma + t.rate + t.dividend + t.vega_skew + t.vega_curvature + t.vanna, 0.0, 1e-6);

        b = a;
        b.skew += 0.005;
        t = run(b).terms;
        EXPECT_GT(std::abs(t.vega_skew), 10.0);
        EXPECT_NEAR(t.delta + t.gamma + t.rate + t.dividend + t.vega_level + t.vega_curvature + t.vanna, 0.0, 1e-6);

        b = a;
        b.curvature += 0.005;
        t = run(b).terms;
        EXPECT_GT(std::abs(t.vega_curvature), 1.0);
        EXPECT_NEAR(t.delta + t.gamma + t.rate + t.dividend + t.vega_level + t.vega_skew + t.vanna, 0.0, 1e-6);

        // A spot move leaves the factors still: the vol of a strike moves along
        // the smile (vega_roll), which a fixed-strike delta does not know.
        b = a;
        b.spot *= 0.995;
        t = run(b).terms;
        EXPECT_GT(std::abs(t.delta), 100.0);
        EXPECT_GT(std::abs(t.vega_roll), 10.0);
        EXPECT_NEAR(t.vega_level + t.vega_skew + t.vega_curvature + t.rate + t.dividend, 0.0, 1e-6);

        // A rate move shifts the forwards, hence the place on the smile too.
        b = a;
        b.rate += 1e-4;
        const PnlExplain p = run(b);
        EXPECT_GT(std::abs(p.terms.rate), 10.0);
        EXPECT_LT(std::abs(p.unexplained), 2e-3 * std::abs(p.terms.rate));
    }

    TEST(PnlExplain, AMarkTheFactorsDoNotSeeIsReportedAsSuch)
    {
        const State a;
        const State b = moved(a, 0.3);
        ExplainRequest r = request(a, b, kDay);
        const ExplainResult clean = explain_pnl(r);
        r.close.positions[0].vol = *r.close.positions[0].vol + 0.002; // 20 bp of vol on one mark
        const ExplainResult off = explain_pnl(r);
        const PnlExplain &p = off.positions[0].pnl, &q = clean.positions[0].pnl;
        EXPECT_DOUBLE_EQ(p.explained, q.explained); // never spread over the terms
        EXPECT_NEAR(p.unexplained - q.unexplained, p.actual - q.actual, 1e-8);
        EXPECT_GT(std::abs(p.unexplained_marks), 100.0);
        EXPECT_NEAR(p.unexplained_marks - q.unexplained_marks, p.actual - q.actual, 0.03 * std::abs(p.actual - q.actual));
        EXPECT_NEAR(q.unexplained_marks, 0.0, 1e-6);
        EXPECT_DOUBLE_EQ(off.positions[1].pnl.unexplained, clean.positions[1].pnl.unexplained);
    }

    TEST(PnlExplain, ADividendPaidIsNotALoss)
    {
        // The spot falls by the dividend at the ex-date and nothing else
        // happens: the options and the future move by their theta only.
        const Real amount = 40.0;
        const Time elapsed = 2.0 * kDay;
        const State s;
        Request a = valued(s, 0.0, book()), b = valued(s, elapsed, book());
        for (std::size_t i = 0; i < a.positions.size(); ++i)
            if (a.positions[i].kind == PositionKind::Option)
                a.positions[i].vol = b.positions[i].vol = 0.2;
        a.underlyings[0].dividends = {{kDay, amount}, {0.2, amount}};
        b.underlyings[0].dividends = {{0.2 - elapsed, amount}};
        b.underlyings[0].spot = s.spot - amount;
        ExplainRequest r;
        r.open = a;
        r.close = b;
        r.elapsed = elapsed;
        SmileFactorCurve flat;
        flat.expiries = {1.0};
        flat.factors = {{0.2, 0.0, 0.0}};
        r.open_factors["IDX"] = r.close_factors["IDX"] = flat;
        const ExplainResult e = explain_pnl(r);
        EXPECT_DOUBLE_EQ(e.underlyings[0].dividends_paid, amount);
        for (const PositionExplain &p : e.positions)
        {
            const Real loss_if_ignored = std::abs(amount * 0.3 * 100.0 * 2.0);
            EXPECT_NEAR(p.pnl.terms.delta, 0.0, 1e-9) << p.key;
            EXPECT_LT(std::abs(p.pnl.unexplained), 0.01 * loss_if_ignored) << p.key;
        }
    }

    TEST(PnlExplain, SameBitsWhateverTheThreadsAndTheOrderOfTheClose)
    {
        const State a;
        ExplainRequest r = request(a, moved(a, 1.0), kDay);
        const ExplainResult one = explain_pnl(r);
        r.open.settings.threads = 4;
        std::swap(r.close.positions[0], r.close.positions[3]);
        const ExplainResult four = explain_pnl(r);
        EXPECT_EQ(std::memcmp(&one.total, &four.total, sizeof one.total), 0);
        for (std::size_t i = 0; i < one.positions.size(); ++i)
        {
            EXPECT_EQ(one.positions[i].key, four.positions[i].key);
            EXPECT_EQ(std::memcmp(&one.positions[i].pnl, &four.positions[i].pnl, sizeof(PnlExplain)), 0);
        }
    }

    TEST(PnlExplain, RefusesTwoBooksThatDiffer)
    {
        const State a;
        const ExplainRequest good = request(a, a, kDay);
        EXPECT_NO_THROW(explain_pnl(good));
        const auto refused = [&](auto change)
        {
            ExplainRequest r = good;
            change(r);
            EXPECT_THROW(explain_pnl(r), InvalidInput);
        };
        refused([](ExplainRequest &r)
                { r.elapsed = 0.0; });
        refused([](ExplainRequest &r)
                { r.elapsed = 3.0 * kDay; });
        refused([](ExplainRequest &r)
                { r.close.positions.pop_back(); });
        refused([](ExplainRequest &r)
                { r.close.positions[0].quantity += 1.0; });
        refused([](ExplainRequest &r)
                { r.close.positions[0].strike += 1.0; });
        refused([](ExplainRequest &r)
                { r.close.positions[1].key = "c"; });
        refused([](ExplainRequest &r)
                { r.open.positions[0].expiry = kDay; r.close.positions[0].expiry = 0.0; });
        refused([](ExplainRequest &r)
                { r.close_factors.clear(); });
        refused([](ExplainRequest &r)
                { r.close_factors["IDX"].expiries[0] += 0.01; });
        refused([](ExplainRequest &r)
                { r.open_factors["IDX"].factors[0].level = std::nan(""); });
    }

    TEST(SmileFactors, AParabolaIsFoundExactly)
    {
        const SmileFactors truth{0.19, -0.12, 0.07};
        const Real F = 5100.0;
        const Time T = 0.37;
        std::vector<Real> K, v;
        for (Real k = 4000.0; k <= 6000.0; k += 125.0)
        {
            K.push_back(k);
            v.push_back(truth.vol(smile_moneyness(k, F, T)));
        }
        const SmileFactors f = fit_smile_factors(K, v, F, T);
        EXPECT_NEAR(f.level, truth.level, 1e-13);
        EXPECT_NEAR(f.skew, truth.skew, 1e-12);
        EXPECT_NEAR(f.curvature, truth.curvature, 1e-12);
        EXPECT_THROW(fit_smile_factors({1.0, 1.0, 2.0}, {0.2, 0.2, 0.2}, 1.0, 1.0), InvalidInput);
        EXPECT_THROW(fit_smile_factors(K, v, F, 0.0), InvalidInput);
        v[2] = std::nan("");
        EXPECT_THROW(fit_smile_factors(K, v, F, T), InvalidInput);
    }

    TEST(SmileFactors, PillarsReadTheCurveAndStayFlatOutside)
    {
        SmileFactorCurve c;
        c.expiries = {0.25, 1.0};
        c.factors = {{0.20, -0.2, 0.1}, {0.24, -0.1, 0.05}};
        const SmileFactorCurve p = c.on({0.1, 0.25, 0.625, 1.0, 3.0});
        EXPECT_DOUBLE_EQ(p.factors[0].level, 0.20);
        EXPECT_NEAR(p.factors[1].level, 0.20, 1e-15);
        EXPECT_NEAR(p.factors[2].level * p.factors[2].level * 0.625, 0.5 * (0.04 * 0.25 + 0.0576), 1e-15);
        EXPECT_NEAR(p.factors[2].skew, -0.15, 1e-15);
        EXPECT_NEAR(p.factors[2].curvature, 0.075, 1e-15);
        EXPECT_NEAR(p.factors[3].level, 0.24, 1e-15);
        EXPECT_DOUBLE_EQ(p.factors[4].level, 0.24);
        EXPECT_THROW(c.on({1.0, 0.5}), InvalidInput);
    }
} // namespace quantModeling::book
