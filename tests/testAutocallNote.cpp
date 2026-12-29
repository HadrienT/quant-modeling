// Autocallable notes and the explain of their P&L (blueprint/wp/40-exotic-desk.md,
// section 13). Oracles: under a flat vol, the closed form of one observation
// and its integral over the lognormal spot of the one before; on a smile, the
// identities of the explain and the order of what it leaves.
#include <gtest/gtest.h>

#include "quantModeling/pricers/autocall_note.hpp"

#include <cmath>
#include <vector>

namespace quantModeling::book
{
    namespace
    {
        constexpr Real kDay = 1.0 / 365.0;

        Real normal(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        AutocallNote note(std::vector<Time> observations)
        {
            AutocallNote n;
            n.key = "note";
            n.initial = 5000.0;
            n.coupon = 0.04;
            n.observations = std::move(observations);
            return n;
        }

        NoteCurve curve(Real rate, Real dividend, Time by = 0.0)
        {
            return {{0.25 - by, 1.0 - by, 2.5 - by}, {rate, rate, rate}, {dividend, dividend, dividend}};
        }

        SmileNodeCurve surface(const std::vector<Real> &smile)
        {
            SmileNodeCurve c;
            c.expiries = {0.25, 0.75, 2.0}; // fewer than the study's: each node is a fit
            for (std::size_t i = 0; i < c.expiries.size(); ++i)
            {
                c.vols.push_back(smile);
                for (Real &v : c.vols.back())
                    v += 0.004 * static_cast<Real>(i);
            }
            return c;
        }

        const std::vector<Real> kSmile = {0.40, 0.315, 0.26, 0.212, 0.18, 0.158, 0.150};

        SmileNodeCurve flat(Real vol)
        {
            SmileNodeCurve c = surface(kSmile);
            for (auto &row : c.vols)
                row.assign(row.size(), vol);
            return c;
        }

        /// The last observation of a unit note under a flat vol.
        Real last_period(const AutocallNote &n, Real spot, Time t, std::size_t elapsed, Real r, Real q, Real vol)
        {
            const Real sd = vol * std::sqrt(t), forward = spot * std::exp((r - q) * t);
            const auto above = [&](Real k)
            { return normal((std::log(forward / k) - 0.5 * sd * sd) / sd); };
            const Real recall = n.recall * n.initial, low = n.protection * n.initial;
            const Real part = normal((std::log(low / forward) - 0.5 * sd * sd) / sd) * forward / n.initial;
            return std::exp(-r * t) *
                   (above(recall) * (1.0 + n.coupon * static_cast<Real>(elapsed)) + above(low) - above(recall) + part);
        }

        /// Two observations: Simpson's rule on the log of the first one's spot,
        /// on each side of the recall level.
        Real two_periods(const AutocallNote &n, Real spot, Real r, Real q, Real vol)
        {
            const Time t = n.observations[0], next = n.observations[1] - t;
            const Real sd = vol * std::sqrt(t), mean = std::log(spot) + (r - q - 0.5 * vol * vol) * t;
            const Real recall = std::log(n.recall * n.initial), low = mean - 9.0 * sd;
            constexpr int kCells = 2000;
            Real sum = 0.0;
            const Real h = (recall - low) / kCells;
            for (int i = 0; i <= kCells; ++i)
            {
                const Real x = low + h * i, z = (x - mean) / sd;
                const Real w = i == 0 || i == kCells ? 1.0 : (i % 2 == 1 ? 4.0 : 2.0);
                sum += w * std::exp(-0.5 * z * z) * last_period(n, std::exp(x), next, 2, r, q, vol);
            }
            sum *= h / 3.0 / (sd * std::sqrt(2.0 * M_PI));
            return std::exp(-r * t) * (sum + normal((mean - recall) / sd) * (1.0 + n.coupon));
        }

        struct Two
        {
            NoteMarket open, close;
        };

        /// A day's move of everything, times `size`.
        Two day(Real size)
        {
            Two d;
            d.open = {4900.0, curve(0.03, 0.015), surface(kSmile)};
            d.close = {4900.0 * (1.0 - 0.008 * size), curve(0.03 + 2e-4 * size, 0.015 - 1e-4 * size, kDay * size),
                       surface(kSmile)};
            for (auto &row : d.close.vols.vols)
                for (std::size_t k = 0; k < row.size(); ++k)
                    row[k] += size * (0.006 - 0.004 * d.open.vols.grid.nodes[k] + (k == 3 ? 0.001 : 0.0));
            return d;
        }

        /// Fast enough for a test, and the identities hold on any grid.
        NoteSettings coarse()
        {
            NoteSettings s;
            s.space_steps = 200;
            s.time_steps = 100;
            return s;
        }
    } // namespace

    TEST(AutocallNote, ItsValueIsTheClosedFormUnderAFlatVol)
    {
        const Real r = 0.04, q = 0.01, vol = 0.2;
        const NoteModel model(flat(vol));
        EXPECT_LT(model.fit_error(), 2e-4);
        for (const Real spot : {3600.0, 4600.0, 5000.0, 5300.0})
        {
            const AutocallNote one = note({0.5});
            EXPECT_NEAR(model.value(one, spot, curve(r, q)), 100.0 * last_period(one, spot, 0.5, 1, r, q, vol), 0.01);
            const AutocallNote two = note({0.5, 1.0});
            EXPECT_NEAR(model.value(two, spot, curve(r, q)), 100.0 * two_periods(two, spot, r, q, vol), 0.015);
        }
        // Two periods gone by: the coupons not paid are in the next recall.
        AutocallNote late = note({0.5});
        late.past = 2;
        const Real more = 100.0 * 2.0 * late.coupon * std::exp(-0.5 * r) *
                          normal((std::log(5000.0 / 5000.0) + (r - q - 0.5 * vol * vol) * 0.5) / (vol * std::sqrt(0.5)));
        EXPECT_NEAR(model.value(late, 5000.0, curve(r, q)) - model.value(note({0.5}), 5000.0, curve(r, q)), more, 0.01);
    }

    TEST(AutocallNote, TheFairCouponGivesTheValueAsked)
    {
        const NoteMarket m = day(0.0).open;
        AutocallNote n = note({0.5, 1.0, 1.5, 2.0});
        n.initial = m.spot;
        n.coupon = fair_coupon(n, m, 100.0);
        EXPECT_GT(n.coupon, 0.02);
        EXPECT_LT(n.coupon, 0.08);
        EXPECT_NEAR(NoteModel(m.vols).value(n, m.spot, m.curve), 100.0, 1e-8);
    }

    TEST(AutocallNote, TheExplainLeavesTheGridsError)
    {
        const std::vector<AutocallNote> notes = {note({0.3, 0.8, 1.3, 1.8})};
        for (const Real size : {1.0, 2.0})
        {
            const Two d = day(size);
            const NoteExplain e = explain_notes(notes, d.open, d.close, kDay * size).front();
            const PnlExplain &p = e.pnl;
            EXPECT_NEAR(p.terms.total() + p.unexplained, p.actual, 1e-10);
            EXPECT_EQ(e.event, 0.0);
            EXPECT_FALSE(e.ended);
            EXPECT_LT(p.actual, -0.4 * size);
            EXPECT_LT(p.terms.delta, -0.3 * size);
            EXPECT_LT(p.terms.vega_level, -0.1 * size);
            for (const Real t : {p.terms.vega_skew, p.terms.vega_curvature, p.terms.vanna, p.terms.rate, p.terms.dividend})
                EXPECT_GT(std::abs(t), 1e-3);
            // A value moves with its grid by 0.001 to 0.004 of 100.
            EXPECT_LT(std::abs(p.unexplained), 0.008);
        }
    }

    /// Calls quoted near the money only: past them the nodes are a straight line down,
    /// to vols no local vol gives. The fit then went from one solution to another between two
    /// bumps of a node, and the vega was fifty times what it is (#929). The smiles are made up,
    /// the last two drawn at random (scripts/autocall_fit_stability.py: seed 21, and seed 19 of a draft of it).
    TEST(AutocallNote, AVegaIsTheOneOfAParallelMoveWhereTheCallsAreNotQuoted)
    {
        const auto wing = [](Real last)
        {
            const std::vector<Real> near = {0.395, 0.27, 0.205, 0.155, 0.12, 0.089, 0.085},
                                    far = {0.395, 0.27, 0.205, 0.155, 0.12, last + 0.01, last};
            return std::vector<std::vector<Real>>{near, near, far, far, far};
        };
        const std::vector<std::vector<std::vector<Real>>> smiles = {
            wing(0.042), wing(0.020),
            // Its error at the last node of a pillar needs the weights by vega...
            {{0.4329, 0.3052, 0.2350, 0.1810, 0.1437, 0.1088, 0.0959}, {0.4191, 0.2975, 0.2308, 0.1796, 0.1443, 0.1102, 0.0712}, {0.4714, 0.3247, 0.2478, 0.1891, 0.1505, 0.1205, 0.1598}, {0.4146, 0.3006, 0.2375, 0.1880, 0.1536, 0.1205, 0.0943}, {0.4517, 0.3222, 0.2525, 0.2014, 0.1658, 0.1347, 0.1078}},
            // ... and this one the smoothing, with the weights.
            {{0.5539, 0.4065, 0.3357, 0.2854, 0.2558, 0.2280, 0.2242}, {0.5557, 0.4081, 0.3373, 0.2871, 0.2574, 0.2296, 0.2257}, {0.5583, 0.4107, 0.3397, 0.2897, 0.2599, 0.2320, 0.2223}, {0.5632, 0.4157, 0.3445, 0.2948, 0.2644, 0.2372, 0.2105}, {0.5670, 0.4203, 0.3488, 0.2994, 0.2685, 0.2415, 0.2098}}};
        for (std::size_t s = 0; s < smiles.size(); ++s)
        {
            SCOPED_TRACE(s);
            Two d = day(0.0);
            for (NoteMarket *m : {&d.open, &d.close})
            {
                m->spot = 2000.0;
                m->curve = NoteCurve{{0.06, 1.0, 2.45}, {0.01, 0.01, 0.01}, {0.015, 0.015, 0.015}};
                m->vols.expiries = {1.0 / 12.0, 0.25, 0.5, 1.0, 2.0};
                m->vols.vols = smiles[s];
            }
            for (Real &t : d.close.curve.times)
                t -= kDay;
            AutocallNote n = note({0.5, 1.0, 1.5, 2.0});
            n.initial = 2000.0;
            n.coupon = 0.05;
            const NoteExplain e = explain_notes({n}, d.open, d.close, kDay, coarse()).front();
            Real sum = 0.0;
            for (const auto &row : e.vega)
                for (const Real v : row)
                    sum += v;
            const NoteVolShift together = note_vol_shift({n}, d.open, 0.001, coarse()).front();
            // The limits of the ladder's check (scripts/pnl_autocall_ladder_real.py). The wing down to 2 %
            // comes nearest, 13 % off on this grid.
            EXPECT_NEAR(sum, together.vega, 0.20 * std::abs(together.vega));
            EXPECT_LT(std::abs(together.vega), 100.0);
            EXPECT_LT(std::abs(together.bend), 0.05);
            EXPECT_LT(std::abs(e.pnl.unexplained), 0.05);
        }
    }

    /// The two values are on the grid of the nodes' vegas. On a grid each, as value_notes lays them, a point now
    /// and then goes to the next cell between two of them: at 3 % under the recall level below, the vega read 47 % more.
    TEST(AutocallNote, TheVegaTogetherIsReadOnTheNodesGrid)
    {
        NoteMarket open = day(0.0).open;
        open.vols.expiries = {1.0 / 12.0, 0.25, 0.5, 1.0, 2.0};
        open.vols.vols.assign(5, kSmile);
        open.curve = NoteCurve{{0.05, 1.0, 2.5}, {0.03, 0.03, 0.03}, {0.015, 0.015, 0.015}};
        NoteMarket close = open;
        for (Real &t : close.curve.times)
            t -= kDay;
        std::vector<AutocallNote> notes;
        for (int i = -6; i <= 6; ++i)
        {
            AutocallNote n = note({0.05, 0.55, 1.05});
            n.past = 1;
            n.initial = 4900.0 * (1.0 + 0.01 * i);
            notes.push_back(n);
        }
        const std::vector<NoteExplain> explained = explain_notes(notes, open, close, kDay);
        const std::vector<NoteVolShift> one = note_vol_shift(notes, open), two = note_vol_shift(notes, open, 0.002);
        ASSERT_EQ(one.size(), notes.size());
        for (std::size_t i = 0; i < notes.size(); ++i)
        {
            SCOPED_TRACE(i);
            Real sum = 0.0;
            for (const auto &row : explained[i].vega)
                for (const Real v : row)
                    sum += v;
            EXPECT_NEAR(sum, one[i].vega, 0.01 * std::abs(sum));
            // A second difference: four times larger for twice the shift.
            EXPECT_NEAR(two[i].bend / one[i].bend, 4.0, 0.4);
        }
        EXPECT_THROW(note_vol_shift(notes, open, 0.0), InvalidInput);
    }

    TEST(AutocallNote, OneFactorMovesOneTerm)
    {
        const std::vector<AutocallNote> notes = {note({0.3, 0.8, 1.3, 1.8})};
        const NoteMarket open = day(0.0).open;
        const auto explained = [&](const NoteMarket &close)
        { return explain_notes(notes, open, close, kDay, coarse()).front().pnl; };
        NoteMarket close = open;
        close.curve = curve(0.03, 0.015, kDay);
        const PnlExplain still = explained(close);
        for (const Real t : {still.terms.delta, still.terms.gamma, still.terms.vega_level, still.terms.vega_skew,
                             still.terms.vega_curvature, still.terms.vanna, still.terms.rate, still.terms.dividend})
            EXPECT_EQ(t, 0.0);
        EXPECT_NEAR(still.terms.theta + still.terms.vega_roll, still.actual, 2e-4);

        // A parallel move is a level, a straight one through the money a skew.
        NoteMarket tilted = close;
        for (auto &row : tilted.vols.vols)
            for (std::size_t k = 0; k < row.size(); ++k)
                row[k] -= 0.002 * tilted.vols.grid.nodes[k];
        for (auto &row : close.vols.vols)
            for (Real &v : row)
                v += 0.002;
        const PnlTerms level = explained(close).terms, skew = explained(tilted).terms;
        EXPECT_LT(level.vega_level, -0.05);
        EXPECT_NEAR(level.vega_skew, 0.0, 1e-9);
        EXPECT_NEAR(level.vega_curvature, 0.0, 1e-9);
        EXPECT_NEAR(skew.vega_level, 0.0, 1e-9);
        EXPECT_GT(std::abs(skew.vega_skew), 1e-3);
        EXPECT_NEAR(skew.vega_curvature, 0.0, 1e-9);
    }

    TEST(AutocallNote, AnObservationIsExplained)
    {
        const NoteSettings s = coarse();
        const auto explained = [&](Real close_spot, std::vector<Time> observations)
        {
            Two d = day(1.0);
            d.open.spot = 4995.0;
            d.close.spot = close_spot;
            return explain_notes({note(std::move(observations))}, d.open, d.close, kDay, s).front();
        };
        // Recalled: the cash, and nothing left to explain.
        const NoteExplain recalled = explained(5000.0, {kDay, 0.5, 1.0});
        EXPECT_TRUE(recalled.ended);
        EXPECT_DOUBLE_EQ(recalled.cash, 104.0);
        EXPECT_DOUBLE_EQ(recalled.pnl.value_close, 104.0);
        EXPECT_NEAR(recalled.pnl.unexplained, 0.0, 1e-10);
        // The last date, below the protection level.
        const NoteExplain lost = explained(3400.0, {kDay});
        EXPECT_TRUE(lost.ended);
        EXPECT_DOUBLE_EQ(lost.cash, 68.0);
        EXPECT_NEAR(lost.pnl.unexplained, 0.0, 1e-10);
        // Not recalled: it goes on, and what is left is the vols' and the
        // rates' share of the day, small beside the event's.
        const NoteExplain on = explained(4700.0, {kDay, 0.5, 1.0});
        EXPECT_FALSE(on.ended);
        EXPECT_EQ(on.cash, 0.0);
        EXPECT_GT(std::abs(on.event), 0.2);
        EXPECT_LT(std::abs(on.pnl.unexplained), 0.3 * std::abs(on.event));
        EXPECT_NEAR(on.pnl.terms.total() + on.event + on.pnl.unexplained, on.pnl.actual, 1e-10);
    }

    TEST(AutocallNote, RefusesWhatItCannotRead)
    {
        const Two d = day(1.0);
        const auto refuse = [&](const AutocallNote &n)
        { EXPECT_THROW(explain_notes({n}, d.open, d.close, kDay, coarse()), InvalidInput); };
        refuse(note({}));
        refuse(note({0.5, 0.5}));
        refuse(note({0.5 * kDay, 0.5})); // between the two closes
        AutocallNote n = note({0.5});
        n.protection = 1.1;
        refuse(n);
        EXPECT_THROW(explain_notes({note({0.5})}, d.open, d.open, kDay, coarse()), InvalidInput); // no time went by
        n = note({0.5});
        EXPECT_THROW(fair_coupon(n, {1.0, d.open.curve, d.open.vols}, 100.0), InvalidInput); // never recalled
    }
} // namespace quantModeling::book
