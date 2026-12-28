// The vols of a smile at fixed moneynesses (blueprint/wp/40-exotic-desk.md,
// sections 11 and 12), and the P&L explain on them. Properties: the spline goes
// through its nodes, is smooth where its pieces meet and straight beyond them;
// a smile made of nodes is found again; a parabola explained on nodes or on its
// own factors gives the same terms.
#include <gtest/gtest.h>

#include "quantModeling/market/smile_nodes.hpp"
#include "quantModeling/pricers/pnl_explain.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        const std::vector<Real> kVols = {0.42, 0.33, 0.27, 0.215, 0.18, 0.165, 0.17};

        SmileNodes smile(const SmileNodeGrid &grid = {})
        {
            return SmileNodes(grid, kVols);
        }

        struct Quotes
        {
            std::vector<Real> strikes, vols;
        };

        template <class F>
        Quotes quotes(Real forward, Time expiry, F vol, Real from = -1.4, Real to = 0.75, int n = 60)
        {
            Quotes q;
            for (int i = 0; i < n; ++i)
            {
                const Real x = from + (to - from) * i / (n - 1);
                q.strikes.push_back(forward * std::exp(x * std::sqrt(expiry)));
                q.vols.push_back(vol(x));
            }
            return q;
        }
    } // namespace

    TEST(SmileNodes, TheSplineIsNaturalAndGoesThroughItsNodes)
    {
        const SmileNodeGrid grid;
        const SmileNodes s = smile();
        for (std::size_t i = 0; i < kVols.size(); ++i)
            EXPECT_NEAR(s.vol(grid.nodes[i]), kVols[i], 1e-15);
        const Real h = 1e-4;
        const auto bend = [&](Real x)
        { return (s.vol(x + h) - 2.0 * s.vol(x) + s.vol(x - h)) / (h * h); };
        for (std::size_t i = 0; i < grid.nodes.size(); ++i)
        {
            const Real x = grid.nodes[i];
            EXPECT_NEAR((s.vol(x + h) - s.vol(x - h)) / (2.0 * h), s.slope(x), 1e-4);
            EXPECT_NEAR(bend(x - 1.5 * h), bend(x + 1.5 * h), 0.02); // continuous
            if (i == 0 || i + 1 == grid.nodes.size())
            {
                EXPECT_NEAR(bend(x), 0.0, 0.02); // natural
            }
        }
        // Straight beyond the nodes, flat beyond the range.
        EXPECT_NEAR(s.vol(-1.2), kVols.front() - 0.2 * s.slope(-1.0), 1e-14);
        EXPECT_NEAR(s.slope(0.6), s.slope(0.35), 1e-14);
        EXPECT_DOUBLE_EQ(s.vol(-4.0), s.vol(grid.lowest));
        EXPECT_DOUBLE_EQ(s.vol(3.0), s.vol(grid.highest));
        EXPECT_DOUBLE_EQ(s.slope(3.0), 0.0);
    }

    TEST(SmileNodes, ASmileMadeOfNodesIsFoundAgain)
    {
        const SmileNodes truth = smile();
        const Real F = 5100.0;
        const Time T = 0.37;
        Quotes q = quotes(F, T, [&](Real x)
                          { return truth.vol(x); });
        SmileNodes f = fit_smile_nodes(q.strikes, q.vols, F, T);
        for (std::size_t i = 0; i < kVols.size(); ++i)
            EXPECT_NEAR(f.vols()[i], kVols[i], 2e-5); // the penalty's pull
        // A quote outside the range does not count.
        q.strikes.push_back(F * std::exp(-1.6 * std::sqrt(T)));
        q.vols.push_back(3.0);
        EXPECT_EQ(fit_smile_nodes(q.strikes, q.vols, F, T).vols(), f.vols());
        // Quotes near the money only: the far nodes follow the last straight line.
        q = quotes(F, T, [](Real x)
                   { return 0.2 - 0.1 * x; }, -0.2, 0.1, 20);
        f = fit_smile_nodes(q.strikes, q.vols, F, T);
        const SmileNodeGrid grid;
        for (std::size_t i = 0; i < kVols.size(); ++i)
            EXPECT_NEAR(f.vols()[i], 0.2 - 0.1 * grid.nodes[i], 1e-7);
    }

    TEST(SmileNodes, PillarsAreLinearInTotalVarianceAndFlatOutside)
    {
        SmileNodeCurve c;
        c.expiries = {0.25, 1.0};
        c.vols = {kVols, kVols};
        for (Real &v : c.vols[1])
            v += 0.03;
        const SmileNodeCurve p = c.on({0.1, 0.25, 0.625, 1.0, 3.0});
        for (std::size_t k = 0; k < kVols.size(); ++k)
        {
            EXPECT_DOUBLE_EQ(p.vols[0][k], c.vols[0][k]);
            const Real v0 = c.vols[0][k], v1 = c.vols[1][k];
            EXPECT_NEAR(p.vols[2][k] * p.vols[2][k] * 0.625, 0.5 * (v0 * v0 * 0.25 + v1 * v1), 1e-15);
            EXPECT_DOUBLE_EQ(p.vols[4][k], c.vols[1][k]);
        }
        EXPECT_THROW(c.on({1.0, 0.5}), InvalidInput);
    }

    TEST(SmileNodes, RefusesWhatIsNoSmile)
    {
        const Quotes q = quotes(100.0, 1.0, [](Real)
                                { return 0.2; });
        const auto fit = [&](const SmileNodeGrid &g)
        { return fit_smile_nodes(q.strikes, q.vols, 100.0, 1.0, g); };
        EXPECT_NO_THROW(fit({}));
        EXPECT_THROW(fit({{0.0, 0.1}, -1.0, 1.0}), InvalidInput);
        EXPECT_THROW(fit({{0.0, 0.0, 0.1}, -1.0, 1.0}), InvalidInput);
        EXPECT_THROW(fit({{-0.5, 0.0, 0.5}, -0.4, 1.0}), InvalidInput); // the range leaves a node out
        EXPECT_THROW(fit_smile_nodes({90, 95, 100, 105}, {0.2, 0.2, 0.2, 0.2}, 100.0, 1.0), InvalidInput);
        EXPECT_THROW(fit_smile_nodes(q.strikes, q.vols, 100.0, 0.0), InvalidInput);
        EXPECT_THROW(fit_smile_nodes(q.strikes, {0.2}, 100.0, 1.0), InvalidInput);
        Quotes bad = q;
        bad.vols[3] = std::numeric_limits<Real>::quiet_NaN();
        EXPECT_THROW(fit_smile_nodes(bad.strikes, bad.vols, 100.0, 1.0), InvalidInput);
        SmileNodeCurve c;
        EXPECT_THROW(c.check(), InvalidInput);
        c.expiries = {1.0};
        c.vols = {{0.2, 0.2}};
        EXPECT_THROW(c.check(), InvalidInput);
    }

    namespace book
    {
        namespace
        {
            struct Smile
            {
                Real level, skew, curvature;
            };

            /// A put on a surface the same at every expiry.
            Request put(Real spot, const VolFactors &factors, Time expiry)
            {
                Request r;
                Underlying u;
                u.key = "IDX";
                u.spot = spot;
                u.rate = 0.04;
                u.dividend_yield = 0.01;
                r.underlyings = {u};
                Position p;
                p.key = "p";
                p.underlying = "IDX";
                p.is_call = false;
                p.strike = 4600.0;
                p.expiry = expiry;
                p.quantity = 10.0;
                p.multiplier = 100.0;
                const Real x = smile_moneyness(p.strike, spot * std::exp(0.03 * expiry), expiry);
                p.vol = std::visit([&](const auto &c)
                                   { return c.at(expiry).vol(x); },
                                   factors);
                r.positions = {p};
                return r;
            }

            ExplainRequest day(const VolFactors &open, const VolFactors &close)
            {
                constexpr Time elapsed = 1.0 / 365.0;
                ExplainRequest r;
                r.open = put(5000.0, open, 0.4);
                r.close = put(4925.0, close, 0.4 - elapsed);
                r.elapsed = elapsed;
                r.open_factors["IDX"] = open;
                r.close_factors["IDX"] = close;
                return r;
            }

            SmileNodeCurve nodes(const std::vector<Real> &vols)
            {
                SmileNodeCurve c;
                c.expiries = {0.25, 0.5, 1.0};
                c.vols = {vols, vols, vols};
                return c;
            }
        } // namespace

        TEST(PnlExplainOnNodes, AParabolaHasTheTermsOfItsOwnFactors)
        {
            const auto both = [](const Smile &s)
            {
                SmileFactorCurve parabola;
                parabola.expiries = {0.25, 0.5, 1.0};
                parabola.factors.assign(3, {s.level, s.skew, s.curvature});
                // Many nodes: the spline is then the parabola near the money.
                SmileNodeCurve fine;
                fine.grid.nodes.clear();
                for (int i = 0; i <= 60; ++i)
                    fine.grid.nodes.push_back(-1.5 + 2.3 * i / 60.0);
                std::vector<Real> vols;
                for (const Real x : fine.grid.nodes)
                    vols.push_back(s.level + x * (s.skew + x * s.curvature));
                fine.grid.highest = 0.9;
                fine.expiries = parabola.expiries;
                fine.vols.assign(3, vols);
                return std::pair{parabola, fine};
            };
            const auto [p0, n0] = both({0.18, -0.10, 0.06});
            const auto [p1, n1] = both({0.19, -0.11, 0.075});
            const PnlExplain a = explain_pnl(day(p0, p1)).total, b = explain_pnl(day(n0, n1)).total;
            const auto same = [&](Real PnlTerms::*term)
            {
                EXPECT_GT(std::abs(a.terms.*term), 1.0);
                EXPECT_NEAR(b.terms.*term, a.terms.*term, 2e-3 * std::abs(a.terms.vega_level));
            };
            for (Real PnlTerms::*term : {&PnlTerms::vega_roll, &PnlTerms::vega_level, &PnlTerms::vega_skew,
                                         &PnlTerms::vega_curvature, &PnlTerms::vanna, &PnlTerms::volga})
                same(term);
            EXPECT_NEAR(b.unexplained, a.unexplained, 2e-3 * std::abs(a.terms.vega_level));
        }

        TEST(PnlExplainOnNodes, AHumpBetweenTheStrikesIsExplained)
        {
            std::vector<Real> after = kVols;
            after[3] += 0.004; // around the put's strike
            const PnlExplain p = explain_pnl(day(nodes(kVols), nodes(after))).total;
            EXPECT_NEAR(p.terms.vega_level, 0.0, 1e-6); // the vol at the money has not moved
            EXPECT_GT(p.terms.vega_curvature, 1000.0);
            // The mark is on the nodes' surface at both dates.
            EXPECT_NEAR(p.unexplained_marks, 0.0, 1e-6);
            EXPECT_NEAR(p.terms.total() + p.unexplained, p.actual, 1e-8);
            EXPECT_LT(std::abs(p.unexplained), 0.05 * std::abs(p.actual));
        }

        TEST(PnlExplainOnNodes, RefusesTwoSurfacesThatDiffer)
        {
            const SmileNodeCurve open = nodes(kVols);
            SmileNodeCurve close = open;
            close.expiries.back() = 1.1;
            EXPECT_THROW(explain_pnl(day(open, close)), InvalidInput);
            close = open;
            close.grid.nodes[1] = -0.5;
            EXPECT_THROW(explain_pnl(day(open, close)), InvalidInput);
            SmileFactorCurve parabola;
            parabola.expiries = open.expiries;
            parabola.factors.assign(3, {0.18, -0.1, 0.06});
            EXPECT_THROW(explain_pnl(day(open, parabola)), InvalidInput);
        }
    } // namespace book
} // namespace quantModeling
