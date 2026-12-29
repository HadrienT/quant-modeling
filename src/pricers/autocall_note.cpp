#include "quantModeling/pricers/autocall_note.hpp"

#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/market/andreasen_huge.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

namespace quantModeling::book
{
    namespace
    {
        // Two instants closer than this are the same (a second is 3e-8 year).
        constexpr Time kSameInstant = 1e-7;
        // Steps of the differences: the spot's is relative, the vols' in vol.
        constexpr Real kSpotStep = 0.01;
        constexpr Real kNodeStep = 0.001;
        constexpr Real kLargestVolStep = 0.005;
        // The quotes the local vol is fitted on, read off the nodes: the
        // moneynesses the nodes were themselves fitted on, less their ends.
        constexpr Real kFirstQuote = -1.2, kLastQuote = 0.5, kQuoteStep = 0.025;
        constexpr Real kLeastVol = 0.01; // the straight line past the nodes may fall below

        /// Black's vega over sqrt(T), forward 1. As a quote's weight, it leaves
        /// to a strike the say its price has: where the nodes are extrapolated
        /// past the last quote, a vol may be one no local vol can give, on an
        /// option worth nothing.
        Real quote_vega(Real log_moneyness, Real sd)
        {
            return norm_pdf(-log_moneyness / sd + 0.5 * sd);
        }

        [[noreturn]] void fail(const std::string &what)
        {
            throw InvalidInput("autocallable note: " + what);
        }

        void check(const AutocallNote &n)
        {
            const std::string who = n.key + ": ";
            if (!(n.initial > 0.0) || !std::isfinite(n.initial) || !std::isfinite(n.coupon) ||
                !std::isfinite(n.notional))
                fail(who + "its initial spot must be > 0, its coupon and notional finite");
            if (!(n.protection > 0.0) || !(n.recall > n.protection) || !std::isfinite(n.recall))
                fail(who + "its protection level must be > 0 and below its recall level");
            if (n.observations.empty())
                fail(who + "it has no observation left");
            Time last = 0.0;
            for (const Time t : n.observations)
            {
                if (!(t > last) || !std::isfinite(t))
                    fail(who + "its observations must be > 0 and increasing");
                last = t;
            }
        }

        void check(const NoteCurve &c)
        {
            if (c.times.empty() || c.rates.size() != c.times.size() || c.dividends.size() != c.times.size())
                fail("the curve needs one rate and one dividend yield per expiry");
        }

        ForwardCurve forward_curve(Real spot, const NoteCurve &c)
        {
            check(c);
            if (!(spot > 0.0) || !std::isfinite(spot))
                fail("the spot must be > 0");
            std::vector<Real> forwards, discounts;
            for (std::size_t i = 0; i < c.times.size(); ++i)
            {
                forwards.push_back(spot * std::exp((c.rates[i] - c.dividends[i]) * c.times[i]));
                discounts.push_back(std::exp(-c.rates[i] * c.times[i]));
            }
            return ForwardCurve::from_pillars(spot, c.times, std::move(forwards), std::move(discounts));
        }

        /// The same rates to the same expiries, some time later.
        NoteCurve aged(NoteCurve c, Time by)
        {
            for (Time &t : c.times)
                t -= by;
            if (!(c.times.front() > 0.0))
                fail("an expiry of the curve is reached by the close");
            return c;
        }

        AutocallNote aged(AutocallNote n, Time by)
        {
            for (Time &t : n.observations)
                t -= by;
            return n;
        }

        SmileNodeCurve moved(SmileNodeCurve vols, const std::vector<std::vector<Real>> &by, Real times)
        {
            for (std::size_t i = 0; i < vols.vols.size(); ++i)
                for (std::size_t k = 0; k < vols.vols[i].size(); ++k)
                    vols.vols[i][k] += times * by[i][k];
            return vols;
        }

        std::vector<std::vector<Real>> difference(const SmileNodeCurve &a, const SmileNodeCurve &b)
        {
            std::vector<std::vector<Real>> out = a.vols;
            for (std::size_t i = 0; i < out.size(); ++i)
                for (std::size_t k = 0; k < out[i].size(); ++k)
                    out[i][k] -= b.vols[i][k];
            return out;
        }

        Real product(const std::vector<std::vector<Real>> &a, const std::vector<std::vector<Real>> &b)
        {
            Real sum = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
                for (std::size_t k = 0; k < a[i].size(); ++k)
                    sum += a[i][k] * b[i][k];
            return sum;
        }

        /// The nodes some time later, on another forward curve, had the vol of
        /// every strike and expiry stayed what the open's surface says.
        SmileNodeCurve held(const SmileNodeCurve &open, const ForwardCurve &before, const ForwardCurve &after,
                            Time elapsed)
        {
            SmileNodeCurve out = open;
            for (std::size_t i = 0; i < open.expiries.size(); ++i)
            {
                const Time t1 = open.expiries[i], t0 = t1 + elapsed;
                const SmileNodes smile = open.at(t0);
                const Real shift = std::log(after.forward(t1) / before.forward(t0));
                for (std::size_t k = 0; k < open.grid.nodes.size(); ++k)
                    out.vols[i][k] = smile.vol((open.grid.nodes[k] * std::sqrt(t1) + shift) / std::sqrt(t0));
            }
            return out;
        }
        /// The grid of the vegas to the nodes: 35 valuations a note.
        NoteSettings halved(NoteSettings s)
        {
            s.space_steps = std::max(16, s.space_steps / 2);
            s.time_steps = std::max(4, s.time_steps / 2);
            return s;
        }
    } // namespace

    Real AutocallNote::redemption(Real spot) const
    {
        return notional * (spot >= protection * initial ? 1.0 : spot / initial);
    }

    Real AutocallNote::recalled(std::size_t i) const
    {
        return notional * (1.0 + coupon * static_cast<Real>(past + i + 1));
    }

    struct NoteModel::Impl
    {
        AndreasenHugeSurface surface;
        NoteSettings settings;
    };

    NoteModel::NoteModel(const SmileNodeCurve &vols, const NoteSettings &settings)
    {
        vols.check();
        if (settings.space_steps < 16 || settings.time_steps < 4 || settings.levels < 3)
            fail("needs 16 cells, 4 time steps and 3 levels at least");
        std::vector<std::vector<SVISliceQuote>> quotes;
        const int n = static_cast<int>(std::lround((kLastQuote - kFirstQuote) / kQuoteStep));
        for (const Time t : vols.expiries)
        {
            const SmileNodes smile = vols.at(t);
            std::vector<SVISliceQuote> slice;
            const Real root = std::sqrt(t), money = quote_vega(0.0, smile.vol(0.0) * root);
            for (int i = 0; i <= n; ++i)
            {
                const Real x = kFirstQuote + kQuoteStep * i, vol = std::max(smile.vol(x), kLeastVol);
                slice.push_back({x * root, vol, quote_vega(x * root, vol * root) / money});
            }
            quotes.push_back(std::move(slice));
        }
        AndreasenHugeSettings fit;
        fit.max_nodes = settings.levels;
        fit.smoothing = settings.smoothing;
        fit.dx = 0.005;
        impl_ = std::make_unique<Impl>(Impl{calibrate_andreasen_huge(quotes, vols.expiries, fit), settings});
    }

    NoteModel::~NoteModel() = default;
    NoteModel::NoteModel(NoteModel &&) noexcept = default;
    NoteModel &NoteModel::operator=(NoteModel &&) noexcept = default;

    Real NoteModel::fit_error() const
    {
        Real worst = 0.0;
        for (const AndreasenHugeSlice &s : impl_->surface.slices())
            worst = std::max(worst, s.rmse);
        return worst;
    }

    Real NoteModel::value(const AutocallNote &note, Real spot, const NoteCurve &curve) const
    {
        pde::Grid1D grid;
        return value(note, spot, curve, grid);
    }

    Real NoteModel::value(const AutocallNote &note, Real spot, const NoteCurve &curve, pde::Grid1D &grid) const
    {
        check(note);
        const ForwardCurve forwards = forward_curve(spot, curve);
        const std::vector<Real> times = andreasen_huge_maturities(impl_->surface, forwards, 30);
        const AndreasenHugeRange range = andreasen_huge_grid_range(impl_->surface, forwards, times);
        const GridLocalVol vol =
            build_local_vol_grid(impl_->surface, forwards, range.k_min, range.k_max, 120, times);

        // Per unit of notional.
        AutocallNote unit = note;
        unit.notional = 1.0;
        pde::PdeProblem1D problem;
        problem.maturity = note.observations.back();
        problem.payoff = [&unit](Real s)
        { return unit.redemption(s); };
        problem.kinks = {note.protection * note.initial};
        pde::PdeKnockOut recall;
        recall.upper = note.recall * note.initial;
        recall.continuous = false;
        recall.dates = note.observations;
        for (std::size_t i = 0; i < note.observations.size(); ++i)
            recall.rebates.push_back(unit.recalled(i) * forwards.discount(note.observations[i]) /
                                     forwards.discount(problem.maturity));
        problem.knock_out = recall;
        pde::PdeSettings1D settings;
        settings.space_intervals = static_cast<std::size_t>(impl_->settings.space_steps);
        settings.time_steps = static_cast<std::size_t>(impl_->settings.time_steps);
        pde::PdeSolution1D solution = pde::solve_pde_1d(problem, pde::LocalVolPdeModel1D(forwards, vol), settings,
                                                        nullptr, grid.x.empty() ? nullptr : &grid);
        if (grid.x.empty())
            grid = std::move(solution.grid);
        return note.notional * solution.value;
    }

    Real fair_coupon(AutocallNote note, const NoteMarket &market, Real value, const NoteSettings &settings)
    {
        const NoteModel model(market.vols, settings);
        note.coupon = 0.0;
        const Real without = model.value(note, market.spot, market.curve);
        note.coupon = 0.1;
        const Real slope = (model.value(note, market.spot, market.curve) - without) / note.coupon;
        if (!(std::abs(slope) > 1e-6 * std::abs(note.notional)))
            fail(note.key + ": no recall can pay a coupon");
        return (value - without) / slope;
    }

    std::vector<NoteVolShift> note_vol_shift(const std::vector<AutocallNote> &notes, const NoteMarket &market,
                                             Real shift, const NoteSettings &settings)
    {
        if (!(shift > 0.0) || !std::isfinite(shift))
            fail("the shift of the vols must be > 0");
        const std::vector<std::vector<Real>> all(market.vols.vols.size(),
                                                 std::vector<Real>(market.vols.grid.nodes.size(), shift));
        const NoteSettings grid_settings = halved(settings);
        const NoteModel here(market.vols, grid_settings), up(moved(market.vols, all, 1.0), grid_settings),
            down(moved(market.vols, all, -1.0), grid_settings);
        std::vector<NoteVolShift> out;
        for (const AutocallNote &n : notes)
        {
            pde::Grid1D grid;
            const Real value = here.value(n, market.spot, market.curve, grid);
            const Real above = up.value(n, market.spot, market.curve, grid);
            const Real below = down.value(n, market.spot, market.curve, grid);
            out.push_back({(above - below) / (2.0 * shift), above - 2.0 * value + below});
        }
        return out;
    }

    std::vector<NoteExplain> explain_notes(const std::vector<AutocallNote> &notes, const NoteMarket &open,
                                           const NoteMarket &close, Time elapsed, const NoteSettings &settings)
    {
        if (!(elapsed > 0.0) || !std::isfinite(elapsed))
            fail("the close must come after the open");
        check(open.curve);
        check(close.curve);
        open.vols.check();
        close.vols.check();
        if (!(open.vols.grid == close.vols.grid) || open.vols.expiries != close.vols.expiries)
            fail("the nodes must be the same on the two dates");
        if (open.curve.times.size() != close.curve.times.size())
            fail("the curve must hold the same expiries on the two dates");
        for (std::size_t i = 0; i < open.curve.times.size(); ++i)
            if (std::abs(open.curve.times[i] - elapsed - close.curve.times[i]) > kSameInstant)
                fail("the curve must hold the same expiries on the two dates");
        // An observation of the close is not after it by a rounding.
        const auto observed_by = [](const AutocallNote &n, Time t)
        { return n.observations.front() <= t + kSameInstant; };
        bool event_day = false;
        for (const AutocallNote &n : notes)
        {
            check(n);
            if (!observed_by(n, elapsed))
                continue;
            event_day = true;
            if (std::abs(n.observations.front() - elapsed) > kSameInstant)
                fail(n.key + ": an observation falls between the two closes");
            if (n.observations.size() > 1 && n.observations[1] <= elapsed + kSameInstant)
                fail(n.key + ": two observations fall between the two closes");
        }

        const Real S0 = open.spot, S1 = close.spot, dS = S1 - S0;
        const NoteCurve &c0 = open.curve;
        const SmileNodeCurve &v0 = open.vols;
        const ForwardCurve f0 = forward_curve(S0, c0);

        // The nodes' move, less the one that keeps each strike's vol: cut as an
        // option's vol move is.
        const SmileNodeCurve still = held(v0, f0, forward_curve(S1, close.curve), elapsed);
        const std::vector<std::vector<Real>> roll = difference(v0, still), factors = difference(close.vols, v0),
                                             move = difference(close.vols, still);
        std::vector<std::vector<Real>> level = factors, skew = factors;
        for (std::size_t i = 0; i < v0.expiries.size(); ++i)
        {
            const SmileNodes a(v0.grid, v0.vols[i]), b(v0.grid, close.vols.vols[i]);
            for (std::size_t k = 0; k < v0.grid.nodes.size(); ++k)
            {
                level[i][k] = b.vol(0.0) - a.vol(0.0);
                skew[i][k] = (b.slope(0.0) - a.slope(0.0)) * v0.grid.nodes[k];
            }
        }
        Real largest = 0.0;
        for (const auto &row : move)
            for (const Real m : row)
                largest = std::max(largest, std::abs(m));
        const Real step = largest > 0.0 ? kLargestVolStep / largest : 0.0; // move -> its bump

        // Every surface a note is valued on, fitted once for all of them.
        const NoteModel base(v0, settings), after(close.vols, settings);
        const NoteSettings coarse = halved(settings); // the two sides of a node's difference share it
        const NoteModel coarse_base(v0, coarse);
        std::vector<std::vector<NoteModel>> nodes(v0.expiries.size());
        for (std::size_t i = 0; i < nodes.size(); ++i)
            for (std::size_t k = 0; k < v0.grid.nodes.size(); ++k)
            {
                SmileNodeCurve bumped = v0;
                bumped.vols[i][k] += kNodeStep;
                nodes[i].emplace_back(bumped, coarse);
            }
        const Real up = S0 * (1.0 + kSpotStep), down = S0 * (1.0 - kSpotStep);
        const SmileNodeCurve v_up = held(v0, f0, forward_curve(up, c0), 0.0),
                             v_down = held(v0, f0, forward_curve(down, c0), 0.0);
        const NoteModel spot_up(v_up, settings), spot_down(v_down, settings);
        const NoteModel vol_up(moved(v0, move, step), settings), vol_down(moved(v0, move, -step), settings);
        const NoteModel both_up(moved(v_up, move, step), settings), both_down(moved(v_down, move, -step), settings);
        std::optional<NoteModel> at_event;
        if (event_day)
            at_event.emplace(held(v0, f0, forward_curve(S1, aged(c0, elapsed)), elapsed), settings);

        std::vector<NoteExplain> out;
        for (const AutocallNote &n : notes)
        {
            NoteExplain e;
            e.key = n.key;
            // One grid a spot, and one for the nodes' differences.
            pde::Grid1D grid, grid_up, grid_down, grid_nodes;
            const Real value = base.value(n, S0, c0, grid);
            e.pnl.value_open = value;

            // The close: the observation first.
            const bool observed = observed_by(n, elapsed);
            AutocallNote left = aged(n, elapsed);
            if (observed)
            {
                if (S1 >= n.recall * n.initial)
                    e.cash = n.recalled(0);
                else if (n.observations.size() == 1)
                    e.cash = n.redemption(S1);
                e.ended = S1 >= n.recall * n.initial || n.observations.size() == 1;
                left.observations.erase(left.observations.begin());
                ++left.past;
            }
            e.pnl.value_close = e.ended ? e.cash : after.value(left, S1, close.curve);
            e.pnl.actual = e.pnl.value_close - value;

            // The nodes' gradient carries what holding the strikes' vols adds.
            const Real coarse_value = coarse_base.value(n, S0, c0, grid_nodes);
            for (const auto &row : nodes)
            {
                e.vega.emplace_back();
                for (const NoteModel &m : row)
                    e.vega.back().push_back((m.value(n, S0, c0, grid_nodes) - coarse_value) / kNodeStep);
            }
            const auto holding = [&](const NoteCurve &curve, Time by)
            { return product(e.vega, difference(held(v0, f0, forward_curve(S0, curve), by), v0)); };

            PnlTerms &t = e.pnl.terms;
            const Real v_su = spot_up.value(n, up, c0, grid_up), v_sd = spot_down.value(n, down, c0, grid_down);
            e.delta = (v_su - v_sd) / (up - down);
            e.gamma = (v_su - 2.0 * value + v_sd) / (S0 * kSpotStep * S0 * kSpotStep);
            t.delta = e.delta * dS;
            t.gamma = 0.5 * e.gamma * dS * dS;
            // Not across an observation, where the value has no slope in time.
            const Time dt = observed ? 0.5 * elapsed : elapsed;
            const NoteCurve later = aged(c0, dt);
            t.theta = (base.value(aged(n, dt), S0, later, grid) - value + holding(later, dt)) * elapsed / dt;
            t.vega_roll = product(e.vega, roll);
            t.vega_level = product(e.vega, level);
            t.vega_skew = product(e.vega, skew);
            t.vega_curvature = product(e.vega, factors) - t.vega_level - t.vega_skew;
            if (step > 0.0)
            {
                const Real v_vu = vol_up.value(n, S0, c0, grid), v_vd = vol_down.value(n, S0, c0, grid);
                t.volga = 0.5 * (v_vu - 2.0 * value + v_vd) / (step * step);
                const Real cross = 0.5 * (both_up.value(n, up, c0, grid_up) + both_down.value(n, down, c0, grid_down) - v_su - v_sd -
                                          v_vu - v_vd + 2.0 * value);
                t.vanna = cross / (S0 * kSpotStep * step) * dS;
            }
            // The curve's day, at fixed vols per strike.
            const auto along = [&](bool rate, Real times)
            {
                NoteCurve c = c0;
                for (std::size_t i = 0; i < c.times.size(); ++i)
                    (rate ? c.rates : c.dividends)[i] +=
                        times * (rate ? close.curve.rates[i] - c0.rates[i] : close.curve.dividends[i] - c0.dividends[i]);
                return base.value(n, S0, c, grid) + holding(c, 0.0);
            };
            t.rate = 0.5 * (along(true, 1.0) - along(true, -1.0));
            t.dividend = 0.5 * (along(false, 1.0) - along(false, -1.0));

            if (observed)
            {
                const Real seen = e.ended ? e.cash : at_event->value(left, S1, aged(c0, elapsed));
                e.event = seen - value - (e.ended ? t.total() : t.theta + t.delta + t.gamma);
            }
            e.pnl.explained = t.total() + e.event;
            e.pnl.unexplained = e.pnl.actual - e.pnl.explained;
            out.push_back(std::move(e));
        }
        return out;
    }
} // namespace quantModeling::book
