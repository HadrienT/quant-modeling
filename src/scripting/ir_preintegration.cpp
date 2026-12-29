#include "quantModeling/scripting/ir_preintegration.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace quantModeling::scripting::ir
{

    namespace
    {
        /// |y| beyond which nothing is integrated: Preintegrator::kMaxY.
        constexpr double kMaxY = 37.0;
        /// A root no path reaches, w(T) added or not.
        constexpr double kFar = 1e6;
        /// On a line, the |y| no path is run beyond: 2e-9 of the draws.
        constexpr double kReach = 6.0;
        /// The largest d ln S / dy between two roots, and beyond the last one.
        /// That one may be 6 from the draws, and a payoff that moves there runs
        /// on the line all the way (exp(6 c) times the level).
        constexpr double kMaxChord = 8.0, kMaxTangent = 1.0, kMaxMovingTangent = 0.25;
        /// How far from the last root its piece's nodes are taken.
        constexpr double kNodesWithin = 1.5;
        /// Plain walks per root before the differentiated one. SPY, a daily
        /// double no-touch, the derivative to rho: 5 % off with one, 0.15 %
        /// with two, nothing seen with three.
        constexpr int kWalks = 3;
        /// The longest last step. Where the walks have not reached the root
        /// the slope is any point's, 0 included, and dy* = -dx / slope with it.
        constexpr double kLastStep = 0.1;
        /// Two paths of a chord are further apart than this.
        constexpr double kMinChord = 1e-3;
        /// Two walks' roots closer than this are one.
        constexpr double kSameRoot = 1e-9;

        /// The event with its monitored quantities read off the date's spot
        /// (fill_hard_monitors): a knock-out 0 at or past its level, 1 before.
        Block hard_block(const Block &event)
        {
            Rebuilder r(event);
            for (std::int32_t k = 0; k < static_cast<std::int32_t>(event.code.size()); ++k)
            {
                const Inst &in = event.code[static_cast<std::size_t>(k)];
                if (in.op != Op::Surv)
                {
                    r.copy(k);
                    continue;
                }
                const StepMonitor &q = event.quantities.at(static_cast<std::size_t>(in.a));
                const std::int32_t S = r.b.value(Op::Spot, static_cast<std::int32_t>(q.asset));
                r.map[static_cast<std::size_t>(k)] =
                    q.kind == StepQuantity::KnockOut
                        ? r.b.value(Op::Not, r.b.value(q.above ? Op::Ge : Op::Le, S, r.b.constant(q.level)))
                        : simulated_quantity(r.b, q, S);
            }
            Block out = r.b.take();
            for (const Out &o : event.outs)
                out.outs.push_back({o.cls, o.index, o.tag, r[o.value], o.add});
            out.max_spot = std::max(event.max_spot, event.quantities.empty() ? -1 : 0);
            out.max_df = event.max_df;
            out.max_fwd = event.max_fwd;
            remove_dead_code(out);
            return out;
        }

        bool reads_spot(const Block &b)
        {
            return std::any_of(b.code.begin(), b.code.end(), [](const Inst &i)
                               { return i.op == Op::Spot || i.op == Op::Fwd; });
        }

        std::size_t barriers_of(const KnockOutSet &s)
        {
            return s.above.size() + s.below.size();
        }

        /// The original script's layout, whose rows and bound events the
        /// pieces read.
        PathLayout plain_layout(DeviceModel::Kind kind, int n_assets, const Script &script, bool risk, bool curve,
                                int pillars)
        {
            return path_layout(kind, n_assets, *script.preintegration->script, risk, false, false, false, curve,
                               pillars);
        }

        /// The columns of a piece's row: the active events' own rows one
        /// after the other, the starting variables, the levels' logs.
        struct PieceRow
        {
            int event_cols, vars0, levels0, cols;
            PieceRow(const Preintegration &p, const PathLayout &plain)
                : event_cols(plain.event_cols), vars0(static_cast<int>(p.active.size()) * event_cols), levels0(vars0 + plain.n_vars), cols(levels0 + static_cast<int>(p.plan.thresholds.size()))
            {
            }
        };
    } // namespace

    bool Preintegration::DateKind::operator==(const DateKind &o) const
    {
        return spot == o.spot && limits.size() == o.limits.size() &&
               std::equal(limits.begin(), limits.end(), o.limits.begin(), [](const Limit &a, const Limit &b)
                          { return a.from == b.from && a.into == b.into && a.above == b.above; });
    }

    std::string preintegration_unsupported(DeviceModel::Kind kind, int n_assets, bool on_line)
    {
        if (n_assets != 1)
            return "the analytic preintegration covers one underlying";
        if (on_line)
            return kind == DeviceModel::Kind::SLV ? "" : "the preintegration on a line is SLV's";
        if (kind != DeviceModel::Kind::BlackScholes && kind != DeviceModel::Kind::Heston)
            return "the kernels preintegrate under Black-Scholes and Heston only";
        return "";
    }

    namespace
    {
        /// The passes on a line, and their events; returns the script's
        /// event_block, the pieces' included.
        std::vector<std::int32_t> line_passes(Preintegration &p)
        {
            using Event = Preintegration::LineEvent;
            using Type = Event::Type;
            const std::size_t n_dates = p.n_dates();
            const int n_lanes = p.n_lanes(), n_limits = p.n_limits();

            // Per lane, its level at each date (0: none), the tightest of a side.
            std::vector<std::vector<double>> level(static_cast<std::size_t>(n_lanes), std::vector<double>(n_dates, 0.0));
            const auto above = [&](int j)
            { return j >= n_limits || p.limit_above[static_cast<std::size_t>(j)]; };
            const auto add = [&](int j, const SpotThreshold &t)
            {
                double &at = level[static_cast<std::size_t>(j)][t.event];
                at = at == 0.0 ? t.level : (above(j) ? std::min(at, t.level) : std::max(at, t.level));
            };
            std::vector<bool> filled(static_cast<std::size_t>(n_lanes), false);
            for (std::size_t s = 0; s < p.plan.knock_outs.size(); ++s)
                for (const bool side : {true, false})
                {
                    const int j = side ? p.set_above[s] : p.set_below[s];
                    if (j < 0 || filled[static_cast<std::size_t>(j)])
                        continue;
                    filled[static_cast<std::size_t>(j)] = true;
                    for (const SpotThreshold &t : side ? p.plan.knock_outs[s].above : p.plan.knock_outs[s].below)
                        add(j, t);
                }
            for (std::size_t t = 0; t < p.plan.thresholds.size(); ++t)
                add(n_limits + static_cast<int>(t), p.plan.thresholds[t]);
            std::vector<int> kept(n_dates, -1);
            for (std::size_t i = 0; i < p.active.size(); ++i)
                kept[p.active[i]] = p.kept[i];

            std::vector<std::int32_t> block;
            p.levels.clear();
            const auto event = [&](Event e, std::vector<double> levels)
            {
                const auto it = std::find(p.line_kinds.begin(), p.line_kinds.end(), e);
                block.push_back(static_cast<std::int32_t>(it - p.line_kinds.begin()));
                if (it == p.line_kinds.end())
                    p.line_kinds.push_back(std::move(e));
                p.levels.push_back(std::move(levels));
                return static_cast<int>(block.size()) - 1;
            };

            const auto levels_of = [&](Event e, std::size_t d, int lanes)
            {
                std::vector<double> levels;
                for (int j = 0; j < lanes; ++j)
                    if (const double at = level[static_cast<std::size_t>(j)][d]; at > 0.0)
                        e.lanes.push_back({j, above(j)}), levels.push_back(at);
                return event(std::move(e), std::move(levels));
            };
            Preintegration::LinePass drawn, guess;
            for (std::size_t d = 0; d < n_dates; ++d) // every date, so that the model's own steps can be read back
                drawn.at_date.push_back(levels_of({.type = Type::Drawn, .spot = kept[d]}, d, n_limits));
            drawn.end = event({.type = Type::DrawnEnd}, {});
            for (std::size_t d = 0; d < n_dates; ++d)
            {
                bool any = false;
                for (int j = 0; j < n_lanes; ++j)
                    any = any || level[static_cast<std::size_t>(j)][d] > 0.0;
                guess.at_date.push_back(any ? levels_of({.type = Type::Guess}, d, n_lanes) : -1);
            }
            guess.end = event({.type = Type::GuessEnd}, {});
            p.passes = {drawn, guess};
            for (int pass = 0; pass <= kWalks; ++pass)
                for (int j = 0; j < n_lanes; ++j)
                {
                    const bool differentiated = pass == kWalks;
                    Preintegration::LinePass walk;
                    walk.differentiated = differentiated;
                    for (std::size_t d = 0; d < n_dates; ++d)
                    {
                        const double at = level[static_cast<std::size_t>(j)][d];
                        const int spot = differentiated ? kept[d] : -1;
                        walk.at_date.push_back(at > 0.0 || spot >= 0
                                                   ? event({.type = Type::Walk, .above = above(j), .level = at > 0.0, .spot = spot},
                                                           at > 0.0 ? std::vector<double>{at} : std::vector<double>{})
                                                   : -1);
                    }
                    walk.end = event({.type = differentiated ? Type::Root : Type::WalkEnd, .lane = j, .above = above(j)}, {});
                    p.passes.push_back(std::move(walk));
                }
            // The hard payoff at the draws' own y, from the first pass's
            // spots where no parameter moves it between two roots.
            p.own_differentiated = !p.plan.constant_between_roots;
            Preintegration::LinePass own;
            own.differentiated = true;
            own.at_date.assign(n_dates, -1);
            if (p.own_differentiated)
                for (std::size_t d = 0; d < n_dates; ++d)
                    if (kept[d] >= 0)
                        own.at_date[d] = event({.type = Type::OwnWalk, .spot = kept[d]}, {});
            own.end = event({.type = Type::Own}, {});
            p.passes.push_back(std::move(own));
            for (int k = 0; k < p.n_pieces(); ++k)
                event({.type = Type::Piece}, {});
            return block;
        }
    } // namespace

    Script preintegrated_script(const Script &script, const SmoothingPlan &plan, std::string &why, bool on_line)
    {
        why.clear();
        if (script.empty())
            why = "the script is not compiled";
        else if (script.fuzzy)
            why = "a fuzzy script is smoothed already";
        else if (script.has_bridge || script.has_exercise || script.has_vol)
            why = "survivals between dates, early exercise and vol() are not preintegrated";
        else if (!plan.affine_payments && plan.linear_events.size() < 2)
            why = "the payoff is not affine in one date's spot between its levels: its quadrature runs on the CPU";
        if (!why.empty())
            return {};

        auto p = std::make_shared<Preintegration>();
        p->plan = plan;
        p->on_line = on_line;
        auto hard = std::make_shared<Script>(script);
        for (Block &b : hard->blocks)
            b = hard_block(b);
        hard->has_monitor = hard->has_last_step = hard->has_knock_out = false;
        p->script = hard;
        const std::size_t n_dates = script.n_events();

        // The running limits. The sets are nested, in date order: a side
        // with new barriers in a set takes a slot, which its first date
        // starts from the previous set's.
        p->levels.resize(n_dates);
        std::vector<Preintegration::DateKind> dates(n_dates);
        const auto add_side = [&](const std::vector<SpotThreshold> &all, std::size_t &seen, int &slot, bool above)
        {
            if (all.size() == seen)
                return;
            const int previous = slot;
            slot = p->n_limits();
            p->limit_above.push_back(above);
            bool first = true;
            for (; seen < all.size(); ++seen)
            {
                const SpotThreshold &t = all[seen];
                auto &limits = dates.at(t.event).limits;
                // several levels of a side on a date: the tightest
                const auto same = std::find_if(limits.begin(), limits.end(), [&](const Preintegration::Limit &l)
                                               { return l.into == slot; });
                if (same != limits.end())
                {
                    same->level = above ? std::min(same->level, t.level) : std::max(same->level, t.level);
                    continue;
                }
                limits.push_back({first && previous >= 0 ? previous : slot, slot, above, t.level});
                first = false;
            }
        };
        std::size_t seen_above = 0, seen_below = 0;
        int above = -1, below = -1;
        for (const KnockOutSet &s : plan.knock_outs)
        {
            add_side(s.above, seen_above, above, true);
            add_side(s.below, seen_below, below, false);
            p->set_above.push_back(above);
            p->set_below.push_back(below);
        }

        // The events a piece runs, the spots they read, and the set whose
        // limits weight them on entry: the barriers before the date, or, for
        // a date that pays no rebate, those up to it.
        const auto barriers_before = [&](std::size_t end)
        {
            std::size_t n = 0;
            if (!plan.knock_outs.empty())
                for (const auto *side : {&plan.knock_outs.back().above, &plan.knock_outs.back().below})
                    n += static_cast<std::size_t>(std::count_if(side->begin(), side->end(), [&](const SpotThreshold &t)
                                                                { return t.event < end; }));
            return n;
        };
        const auto set_of = [&](std::size_t n)
        {
            for (std::size_t s = 0; s < plan.knock_outs.size(); ++s)
                if (barriers_of(plan.knock_outs[s]) == n)
                    return static_cast<int>(s);
            return -1;
        };
        for (const std::size_t e : plan.active_events)
        {
            p->active.push_back(e);
            const std::size_t before = barriers_before(e);
            int set = before == 0 ? -1 : set_of(before);
            if (before > 0 && set < 0)
                set = set_of(barriers_before(e + 1));
            p->entry_set.push_back(set);
            const bool spot = reads_spot(hard->event(e));
            p->kept.push_back(spot ? p->n_kept : -1);
            if (spot)
                dates[e].spot = p->n_kept++;
        }
        const auto kept_event = [&](std::size_t e)
        {
            const auto it = std::find(p->active.begin(), p->active.end(), e);
            return it != p->active.end() && p->kept[static_cast<std::size_t>(it - p->active.begin())] >= 0;
        };
        for (const SpotThreshold &t : plan.thresholds)
            if (!kept_event(t.event))
            {
                why = "a level on a date whose spot no payment reads";
                return {};
            }

        // The integrated script's events.
        Script out;
        out.blocks = hard->blocks; // not run as they are: the script is not empty
        out.n_vars = script.n_vars;
        std::vector<double> terms;
        for (const std::size_t e : p->active)
            if (e < script.event_terms.size())
                terms.insert(terms.end(), script.event_terms[e].begin(), script.event_terms[e].end());
        if (on_line)
        {
            if (p->n_lanes() == 0 || p->n_lanes() > Preintegration::kMaxLanes)
            {
                why = p->n_lanes() == 0 ? "no level to integrate over"
                                        : "more levels than the paths a sample runs on a line";
                return {};
            }
            out.event_block = line_passes(*p);
            out.event_terms.resize(out.event_block.size());
            for (std::size_t e = 0; e < out.event_block.size(); ++e)
                if (const auto type = p->line_kinds[static_cast<std::size_t>(out.event_block[e])].type;
                    type == Preintegration::LineEvent::Type::Own || type == Preintegration::LineEvent::Type::Piece)
                    out.event_terms[e] = terms;
            out.preintegration = std::move(p);
            return out;
        }
        for (std::size_t e = 0; e < n_dates; ++e)
        {
            for (Preintegration::Limit &l : dates[e].limits)
                p->levels[e].push_back(std::exchange(l.level, 0.0));
            const auto it = std::find(p->kinds.begin(), p->kinds.end(), dates[e]);
            out.event_block.push_back(static_cast<std::int32_t>(it - p->kinds.begin()));
            if (it == p->kinds.end())
                p->kinds.push_back(dates[e]);
            out.event_terms.emplace_back();
        }
        for (int k = 0; k < p->n_pieces(); ++k)
        {
            out.event_block.push_back(static_cast<std::int32_t>(p->kinds.size()));
            out.event_terms.push_back(terms);
        }
        out.preintegration = std::move(p);
        return out;
    }

    DeviceModel with_piece_steps(DeviceModel m, const Script &script)
    {
        if (!script.preintegration || m.t.empty())
            throw InvalidInput("script IR: the pieces of a preintegrated payoff follow a path");
        if (script.preintegration->on_line)
        {
            const Preintegration &p = *script.preintegration;
            const DeviceModel base = m;
            m.t.clear(), m.draws.clear(), m.event.clear(), m.step_carry.clear();
            const auto extra = [&](int event)
            {
                m.t.push_back(base.t.back()), m.draws.push_back(0), m.event.push_back(event);
                if (!base.step_carry.empty())
                    m.step_carry.push_back(0.0);
            };
            for (const Preintegration::LinePass &pass : p.passes)
            {
                // The first pass adds up every draw's part of y; the others
                // stop at their last event.
                std::size_t n = &pass == p.passes.data() ? base.t.size() : 0;
                const auto at_step = [&](std::size_t s)
                { return base.event[s] < 0 ? -1 : pass.at_date.at(static_cast<std::size_t>(base.event[s])); };
                for (std::size_t s = 0; s < base.t.size(); ++s)
                {
                    if (!base.draws[s])
                        throw InvalidInput("script IR: a preintegrated payoff on a line needs a model that draws at every step");
                    if (at_step(s) >= 0)
                        n = std::max(n, s + 1);
                }
                for (std::size_t s = 0; s < n; ++s)
                {
                    m.t.push_back(base.t[s]), m.draws.push_back(static_cast<int>(s) + 1), m.event.push_back(at_step(s));
                    if (!base.step_carry.empty())
                        m.step_carry.push_back(base.step_carry[s]);
                }
                extra(pass.end);
            }
            for (int k = p.n_pieces(); k > 0; --k)
                extra(static_cast<int>(script.n_events()) - k);
            return m;
        }
        const int n_dates = static_cast<int>(script.preintegration->n_dates());
        for (int k = 0; k < script.preintegration->n_pieces(); ++k)
        {
            m.t.push_back(m.t.back());
            m.draws.push_back(0);
            m.event.push_back(n_dates + k);
            // the per-step tables, one row a step
            if (!m.drift.empty())
                m.drift.push_back(0.0);
            if (!m.vol_sqrt_dt.empty())
                m.vol_sqrt_dt.push_back(0.0);
            if (!m.step_carry.empty())
                m.step_carry.push_back(0.0);
        }
        return m;
    }

    std::vector<std::vector<Time>> with_piece_events(std::vector<std::vector<Time>> mats, const Script &script)
    {
        mats.resize(script.n_events());
        return mats;
    }

    PathLayout preintegrated_layout(DeviceModel::Kind kind, int n_assets, const Script &script, bool risk, bool curve,
                                    int pillars)
    {
        const Preintegration &p = *script.preintegration;
        const std::string why = preintegration_unsupported(kind, n_assets, p.on_line);
        if (!why.empty())
            throw InvalidInput("script IR: " + why);
        if (p.on_line && !risk)
            throw InvalidInput("script IR: under SLV the preintegration is the risks' alone");
        const PathLayout plain = plain_layout(kind, n_assets, script, risk, curve, pillars);
        PathLayout l = plain;
        l.preintegrated = true;
        l.on_line = p.on_line;
        l.n_model = plain.n_model + (p.on_line ? 1 : 2); // c, and w (on a line own_y())
        l.n_vars = 0;                                    // the pieces start the script's variables themselves
        l.n_integral = p.n_slots();
        l.dir_col = l.step_cols++;
        std::size_t date_cols = 1;
        for (const std::vector<double> &levels : p.levels)
            date_cols = std::max(date_cols, levels.size());
        l.event_cols = std::max(static_cast<int>(date_cols), PieceRow(p, plain).cols);
        return l;
    }

    namespace
    {
        Block init_block(const Preintegration &p, const PathLayout &l)
        {
            Builder b;
            const auto out = [&](int slot, std::int32_t v)
            { b.block().outs.push_back({Op::State, slot, kPrimal, v, false}); };
            const std::int32_t zero = b.constant(0.0);
            out(0, b.value(Op::Log, b.input(Op::Theta, l.th_spot)));
            if (l.th_heston >= 0)
                out(1, b.input(Op::Theta, l.th_heston));
            out(l.n_model - 2, zero);
            out(l.n_model - 1, zero);
            out(l.pay(), zero);
            const int s0 = l.integral0();
            out(s0 + Preintegration::kCut, b.constant(-kMaxY));
            for (int k = 0; k < p.n_limits(); ++k)
                out(s0 + Preintegration::limit(k), b.constant(p.limit_above[static_cast<std::size_t>(k)] ? kFar : -kFar));
            for (int i = 0; i < p.n_kept; ++i)
            {
                out(s0 + p.log_spot(i), zero);
                out(s0 + p.slope(i), zero);
            }
            return b.take();
        }

        /// (level - x) / c; out of reach where the spot does not move with y.
        std::int32_t root(Builder &b, std::int32_t level, std::int32_t x, std::int32_t c)
        {
            const std::int32_t zero = b.constant(0.0), gap = b.sub(level, x), moves = b.value(Op::Gt, c, zero);
            return b.select(moves, b.div(gap, b.select(moves, c, b.constant(1.0))),
                            b.select(b.value(Op::Gt, gap, zero), b.constant(kFar), b.constant(-kFar)));
        }

        // ── on a line ──────────────────────────────────────────────────────

        /// The next path's start, at the draws' own y plus `shift`.
        void start_path(Builder &b, const PathLayout &l, std::int32_t shift)
        {
            const auto out = [&](int slot, std::int32_t v)
            { b.block().outs.push_back({Op::State, slot, kPrimal, v, false}); };
            const int s0 = l.integral0();
            out(0, b.input(Op::Theta, l.th_spot));
            out(1, b.input(Op::Theta, l.th_heston));
            out(2, b.constant(0.0));
            out(s0 + Preintegration::kShift, shift);
            out(s0 + Preintegration::kGap, b.constant(-kFar));
            out(s0 + Preintegration::kGapSlope, b.constant(1.0));
        }

        Block line_init_block(const Preintegration &p, const PathLayout &l)
        {
            Builder b;
            const std::int32_t zero = b.constant(0.0);
            start_path(b, l, zero);
            const auto out = [&](int slot, std::int32_t v)
            { b.block().outs.push_back({Op::State, slot, kPrimal, v, false}); };
            const int s0 = l.integral0();
            out(l.own_y(), zero);
            out(l.pay(), zero);
            for (int k = 0; k < p.n_slots(); ++k)
                if (k < Preintegration::kShift || k > Preintegration::kGapSlope)
                {
                    const int lane = k - p.lane_y(0);
                    const bool guess = lane >= 0 && lane < p.n_lanes();
                    const bool above = guess && (lane >= p.n_limits() || p.limit_above[static_cast<std::size_t>(lane)]);
                    const int end = k - p.lane_below(0);
                    if (end >= 0 && end < 2 * p.n_lanes())
                    {
                        out(s0 + k, b.constant(end % 2 == 0 ? -kReach : kReach));
                        continue;
                    }
                    const int limit = k - p.own_alive(0);
                    if (limit >= 0 && limit < p.n_limits())
                    {
                        out(s0 + k, b.constant(1.0));
                        continue;
                    }
                    out(s0 + k, k == Preintegration::kCut ? b.constant(-kMaxY)
                                : guess                   ? b.constant(above ? kFar : -kFar)
                                                          : zero);
                }
            return b.take();
        }

        Block line_block(const Preintegration &p, const Preintegration::LineEvent &e, const PathLayout &l)
        {
            using Type = Preintegration::LineEvent::Type;
            Builder b;
            const int s0 = l.integral0();
            const auto slot = [&](int k)
            { return b.input(Op::State, s0 + k); };
            const auto held = [&](int k)
            { return b.value(Op::Hold, slot(k)); };
            const auto out = [&](int k, std::int32_t v)
            { b.block().outs.push_back({Op::State, s0 + k, kPrimal, v, false}); };
            const auto clamped = [&](std::int32_t y)
            { return b.value(Op::Max, b.constant(-kReach), b.value(Op::Min, b.constant(kReach), y)); };
            // The path's y, a Newton step from where it ran.
            const auto newton = [&](int lane, bool above, bool last)
            {
                const std::int32_t gap = slot(Preintegration::kGap);
                std::int32_t c = held(Preintegration::kGapSlope);
                // A slope that is not positive says nothing of the root: no
                // step, and no derivative.
                const std::int32_t moves = b.value(Op::Gt, c, b.constant(0.0));
                if (last)
                {
                    const std::int32_t far = b.value(Op::Hold, gap);
                    c = b.value(Op::Max, c, b.mul(b.constant(1.0 / kLastStep), b.value(Op::Max, far, b.neg(far))));
                }
                const std::int32_t step =
                    b.select(moves, b.div(gap, b.select(moves, c, b.constant(1.0))), b.constant(0.0));
                const std::int32_t y = held(p.lane_y(lane));
                return above ? b.sub(y, step) : b.add(y, step);
            };
            // The root's bracket once the path at y is `up`, over the level.
            const auto bracket = [&](int lane, std::int32_t y, std::int32_t up)
            {
                const std::int32_t lo = held(p.lane_below(lane)), hi = held(p.lane_below(lane) + 1);
                return std::pair{b.select(up, lo, y), b.select(up, y, hi)};
            };
            const auto up_at = [&](bool above)
            {
                const std::int32_t gap = held(Preintegration::kGap), zero = b.constant(0.0);
                return above ? b.value(Op::Ge, gap, zero) : b.value(Op::Le, gap, zero);
            };
            const auto over = [&](std::int32_t v, const std::pair<std::int32_t, std::int32_t> &ends)
            { return b.value(Op::Max, ends.first, b.value(Op::Min, ends.second, v)); };
            switch (e.type)
            {
                case Type::Drawn:
                {
                    const std::int32_t x = b.value(Op::Log, b.input(Op::State, 0));
                    for (std::size_t i = 0; i < e.lanes.size(); ++i)
                    {
                        const auto [k, above] = e.lanes[i];
                        out(p.own_alive(k), b.value(Op::And, slot(p.own_alive(k)),
                                                    b.value(above ? Op::Lt : Op::Gt, x,
                                                            b.input(Op::Data, static_cast<std::int32_t>(i)))));
                    }
                    if (e.spot >= 0)
                        out(p.own_spot(e.spot), x);
                    break;
                }
                case Type::DrawnEnd:
                {
                    const std::int32_t w = b.input(Op::State, l.own_y());
                    out(Preintegration::kOwn, w);
                    start_path(b, l, b.neg(w));
                    break;
                }
                case Type::Guess:
                {
                    const std::int32_t x = b.value(Op::Log, b.input(Op::State, 0)), c = b.input(Op::State, 2);
                    for (std::size_t i = 0; i < e.lanes.size(); ++i)
                    {
                        const auto [lane, above] = e.lanes[i];
                        out(p.lane_y(lane), b.value(above ? Op::Min : Op::Max, slot(p.lane_y(lane)),
                                                    root(b, b.input(Op::Data, static_cast<std::int32_t>(i)), x, c)));
                    }
                    break;
                }
                case Type::GuessEnd:
                {
                    const std::int32_t w = held(Preintegration::kOwn), zero = b.constant(0.0);
                    for (int j = 0; j < p.n_lanes(); ++j)
                    {
                        const std::int32_t y = clamped(slot(p.lane_y(j)));
                        out(p.lane_y(j), y);
                        // Whether the path at 0 is over the level: its guess says so.
                        const bool above = j >= p.n_limits() || p.limit_above[static_cast<std::size_t>(j)];
                        const auto ends = bracket(j, zero, b.value(above ? Op::Le : Op::Lt, slot(p.lane_y(j)), zero));
                        out(p.lane_below(j), ends.first);
                        out(p.lane_below(j) + 1, ends.second);
                        if (j == 0)
                            start_path(b, l, b.sub(y, w));
                    }
                    break;
                }
                case Type::Walk:
                {
                    const std::int32_t x = b.value(Op::Log, b.input(Op::State, 0));
                    const std::int32_t c = b.value(Op::Hold, b.input(Op::State, 2));
                    if (e.level)
                    {
                        const std::int32_t level = b.input(Op::Data, 0), before = slot(Preintegration::kGap);
                        const std::int32_t gap = e.above ? b.sub(x, level) : b.sub(level, x);
                        const std::int32_t past = b.value(Op::Gt, gap, before);
                        out(Preintegration::kGap, b.select(past, gap, before));
                        out(Preintegration::kGapSlope, b.select(past, c, held(Preintegration::kGapSlope)));
                    }
                    if (e.spot >= 0)
                    {
                        out(p.pass_spot(e.spot), x);
                        out(p.pass_spot(e.spot) + 1, c);
                    }
                    break;
                }
                case Type::WalkEnd:
                {
                    // Newton, kept between the paths already run: where
                    // ln S jumps over the level it would go back and forth.
                    const auto ends = bracket(e.lane, held(p.lane_y(e.lane)), up_at(e.above));
                    const std::int32_t step = b.value(Op::Hold, newton(e.lane, e.above, false));
                    const std::int32_t reach = b.constant(kReach), low = b.constant(-kReach);
                    const std::int32_t both = b.value(Op::And, b.value(Op::Gt, ends.first, low),
                                                      b.value(Op::Lt, ends.second, reach));
                    const std::int32_t inside = b.value(Op::And, b.value(Op::Ge, step, ends.first),
                                                        b.value(Op::Le, step, ends.second));
                    const std::int32_t y =
                        b.select(inside, step,
                                 b.select(both, b.mul(b.constant(0.5), b.add(ends.first, ends.second)), over(step, ends)));
                    out(p.lane_below(e.lane), ends.first);
                    out(p.lane_below(e.lane) + 1, ends.second);
                    out(p.lane_y(e.lane), y);
                    const int next = (e.lane + 1) % p.n_lanes();
                    start_path(b, l, b.sub(next == e.lane ? y : held(p.lane_y(next)), held(Preintegration::kOwn)));
                    break;
                }
                case Type::Root:
                {
                    // The last step's derivatives, its value in the bracket.
                    const std::int32_t y = newton(e.lane, e.above, true), at = b.value(Op::Hold, y);
                    // No root within kReach: none.
                    const std::int32_t ran = held(p.lane_y(e.lane)), reach = b.constant(kReach), low = b.constant(-kReach);
                    const std::int32_t cut =
                        b.add(y, b.sub(over(at, bracket(e.lane, ran, up_at(e.above))), at));
                    out(p.lane_cut(e.lane),
                        b.select(b.value(Op::Le, ran, low), b.constant(-kFar),
                                 b.select(b.value(Op::Ge, ran, reach), b.constant(kFar), cut)));
                    for (int i = 0; i < p.n_kept; ++i)
                    {
                        out(p.line_spot(e.lane, i), slot(p.pass_spot(i)));
                        out(p.line_spot(e.lane, i) + 1, held(p.pass_spot(i) + 1));
                    }
                    if (e.lane + 1 < p.n_lanes())
                        start_path(b, l, b.sub(held(p.lane_y(e.lane + 1)), held(Preintegration::kOwn)));
                    else if (p.own_differentiated)
                        start_path(b, l, b.constant(0.0));
                    break;
                }
                case Type::OwnWalk:
                    out(p.own_spot(e.spot), b.value(Op::Log, b.input(Op::State, 0)));
                    break;
                default:
                    throw InvalidInput("script IR: a payoff's event is not a pass's");
            }
            Block done = b.take();
            remove_dead_code(done);
            return done;
        }

        Block date_block(const Preintegration &p, const Preintegration::DateKind &kind, const PathLayout &l)
        {
            Builder b;
            const int s0 = l.integral0();
            const std::int32_t x = b.input(Op::State, 0), c = b.input(Op::State, l.n_model - 2);
            const auto out = [&](int slot, std::int32_t v)
            { b.block().outs.push_back({Op::State, s0 + slot, kPrimal, v, false}); };
            for (std::size_t i = 0; i < kind.limits.size(); ++i)
            {
                const Preintegration::Limit &k = kind.limits[i];
                const std::int32_t y = root(b, b.input(Op::Data, static_cast<std::int32_t>(i)), x, c);
                const std::int32_t before = b.input(Op::State, s0 + Preintegration::limit(k.from));
                out(Preintegration::limit(k.into), b.value(k.above ? Op::Min : Op::Max, before, y));
            }
            if (kind.spot >= 0)
            {
                out(p.log_spot(kind.spot), x);
                out(p.slope(kind.spot), c);
            }
            Block done = b.take();
            remove_dead_code(done);
            return done;
        }

        /// One piece: from the previous root to the next.
        class PieceWriter
        {
          public:
            PieceWriter(const Script &script, const PathLayout &l, const PathLayout &plain)
                : p_(*script.preintegration), l_(l), plain_(plain), row_(p_, plain)
            {
                int terms = 0;
                for (const std::size_t e : p_.active)
                {
                    events_.push_back(bind_event(p_.script->event(e), plain));
                    terms0_.push_back(terms);
                    terms += e < p_.script->event_terms.size() ? static_cast<int>(p_.script->event_terms[e].size()) : 0;
                }
            }

            /// The hard payoff at the draws' own y (on a line).
            Block write_own()
            {
                const int s0 = l_.integral0();
                zero_ = b_.constant(0.0), one_ = b_.constant(1.0);
                for (std::size_t s = 0; s < p_.plan.knock_outs.size(); ++s)
                {
                    std::int32_t inside = one_;
                    for (const int k : {p_.set_above[s], p_.set_below[s]})
                        if (k >= 0)
                        {
                            const std::int32_t alive = b_.input(Op::State, s0 + p_.own_alive(k));
                            inside = inside == one_ ? alive : b_.value(Op::And, inside, alive);
                        }
                    alive_.push_back(b_.value(Op::Hold, inside));
                }
                std::vector<std::int32_t> spots;
                for (int i = 0; i < p_.n_kept; ++i)
                {
                    const std::int32_t x = b_.input(Op::State, s0 + p_.own_spot(i));
                    spots.push_back(b_.value(Op::Exp, p_.own_differentiated ? x : b_.value(Op::Hold, x)));
                }
                const std::int32_t pay = b_.add(b_.input(Op::State, l_.pay()), payoff(spots));
                Block out = b_.take();
                out.outs.push_back({Op::State, l_.pay(), kPrimal, pay, false});
                remove_dead_code(out);
                return out;
            }

            Block write()
            {
                const int s0 = l_.integral0();
                const auto slot = [&](int k)
                { return b_.input(Op::State, s0 + k); };
                zero_ = b_.constant(0.0), one_ = b_.constant(1.0);
                // The draws' own y: no parameter moves it.
                const std::int32_t w = b_.value(
                    Op::Hold, b_.input(Op::State, p_.on_line ? s0 + Preintegration::kOwn : l_.n_model - 1));
                std::vector<std::int32_t> limits, roots;
                if (p_.on_line)
                {
                    for (int j = 0; j < p_.n_lanes(); ++j)
                        roots.push_back(slot(p_.lane_cut(j)));
                    // A set contains the ones before it, so it is hit no
                    // later: two walks that left the same root by a hair do
                    // not open a piece where only the smaller set is hit. The
                    // same root is the first walk's: which of the two is lower
                    // is a rounding's choice, and their derivatives differ by
                    // the walks' own error.
                    const std::int32_t hair = b_.constant(kSameRoot);
                    for (std::size_t s = 1; s < p_.plan.knock_outs.size(); ++s)
                        for (const auto *side : {&p_.set_above, &p_.set_below})
                            if (const int k = (*side)[s], j = (*side)[s - 1]; k >= 0 && j >= 0 && k != j)
                            {
                                const std::int32_t first = roots[static_cast<std::size_t>(j)];
                                std::int32_t &y = roots[static_cast<std::size_t>(k)];
                                const std::int32_t sooner = side == &p_.set_above
                                                                ? b_.value(Op::Lt, y, b_.sub(first, hair))
                                                                : b_.value(Op::Gt, y, b_.add(first, hair));
                                y = b_.select(sooner, y, first);
                            }
                    limits.assign(roots.begin(), roots.begin() + p_.n_limits());
                }
                else
                {
                    for (int k = 0; k < p_.n_limits(); ++k)
                        limits.push_back(b_.add(slot(Preintegration::limit(k)), w));
                    roots = limits;
                    for (int i = 0; i < p_.n_kept; ++i)
                    {
                        slope_.push_back(slot(p_.slope(i)));
                        log_spot_.push_back(b_.sub(slot(p_.log_spot(i)), b_.mul(slope_.back(), w)));
                    }
                    for (std::size_t t = 0; t < p_.plan.thresholds.size(); ++t)
                    {
                        const int i = kept_of(p_.plan.thresholds[t].event);
                        roots.push_back(b_.add(root(b_, b_.input(Op::Data, row_.levels0 + static_cast<int>(t)),
                                                    slot(p_.log_spot(i)), slot(p_.slope(i))),
                                               w));
                    }
                }
                lo_ = slot(Preintegration::kCut);
                hi_ = b_.constant(kMaxY);
                std::vector<std::int32_t> at_right; // on a line: where the right end's path ran, its spots
                if (p_.on_line)
                {
                    at_right.push_back(zero_);
                    for (int i = 0; i < 2 * p_.n_kept; ++i)
                        at_right.push_back(zero_);
                }
                for (std::size_t j = 0; j < roots.size(); ++j)
                {
                    const std::int32_t y = roots[j];
                    const std::int32_t next = b_.value(Op::And, b_.value(Op::Gt, y, lo_), b_.value(Op::Lt, y, hi_));
                    hi_ = b_.select(next, y, hi_);
                    for (std::size_t i = 0; i < at_right.size(); ++i)
                        at_right[i] = b_.select(next,
                                                slot(i == 0 ? p_.lane_y(static_cast<int>(j))
                                                            : p_.line_spot(static_cast<int>(j), 0) + static_cast<int>(i) - 1),
                                                at_right[i]);
                }
                if (p_.on_line)
                    chords(s0, at_right);

                // Where each knock-out set has not been hit.
                for (std::size_t s = 0; s < p_.plan.knock_outs.size(); ++s)
                {
                    std::int32_t inside = one_;
                    if (const int k = p_.set_above[s]; k >= 0)
                        inside = b_.value(Op::Le, hi_, limits[static_cast<std::size_t>(k)]);
                    if (const int k = p_.set_below[s]; k >= 0)
                    {
                        const std::int32_t up = b_.value(Op::Ge, lo_, limits[static_cast<std::size_t>(k)]);
                        inside = p_.set_above[s] >= 0 ? b_.value(Op::And, inside, up) : up;
                    }
                    alive_.push_back(inside);
                }
                std::int32_t run = b_.value(Op::Gt, hi_, lo_);
                if (p_.plan.zero_once_knocked_out && !alive_.empty())
                    run = b_.value(Op::And, run, alive_.front());

                const std::int32_t before = b_.input(Op::State, l_.pay());
                const std::int32_t head = b_.raw(Op::If, run);
                b_.open_scope();
                const std::int32_t paid = b_.add(before, integral(w));
                b_.close_scope();
                const std::int32_t mid = b_.raw(Op::Else, head);
                const std::int32_t end = b_.raw(Op::EndIf, head);
                b_.at(mid).c = end;
                b_.at(head).b = mid;
                b_.at(head).c = end;
                const std::int32_t pay = b_.raw(Op::Phi, paid, before, head);

                Block out = b_.take();
                out.outs.push_back({Op::State, l_.pay(), kPrimal, pay, false});
                out.outs.push_back({Op::State, s0 + Preintegration::kCut, kPrimal, hi_, false});
                for (std::size_t i = 0; i < at_right.size(); ++i)
                    out.outs.push_back({Op::State, s0 + (i == 0 ? Preintegration::kCutAt : p_.cut_spot(0) + static_cast<int>(i) - 1),
                                        kPrimal, at_right[i], false});
                remove_dead_code(out);
                return out;
            }

          private:
            int kept_of(std::size_t event) const
            {
                return p_.kept[static_cast<std::size_t>(std::find(p_.active.begin(), p_.active.end(), event) -
                                                        p_.active.begin())];
            }

            /// On a line, ln S at the kept dates over the piece: the chord
            /// between its ends' paths, or the tangent at its only end;
            /// without any root, the draws' own spots.
            void chords(int s0, const std::vector<std::int32_t> &at_right)
            {
                if (p_.n_kept == 0)
                    return;
                const auto hold = [&](std::int32_t x)
                { return b_.value(Op::Hold, x); };
                const std::int32_t has_left = b_.value(Op::Gt, lo_, b_.constant(-kMaxY));
                const std::int32_t has_right = b_.value(Op::Lt, hi_, b_.constant(kMaxY));
                const std::int32_t left = hold(b_.input(Op::State, s0 + Preintegration::kCutAt)), right = hold(at_right[0]);
                const std::int32_t width = b_.sub(right, left);
                const std::int32_t chord = b_.value(Op::And, b_.value(Op::And, has_left, has_right),
                                                    b_.value(Op::Gt, width, b_.constant(kMinChord)));
                const std::int32_t over = b_.select(chord, width, one_);
                const std::int32_t at = b_.select(has_left, left, b_.select(has_right, right, zero_));
                for (int i = 0; i < p_.n_kept; ++i)
                {
                    const std::int32_t x0 = b_.input(Op::State, s0 + p_.cut_spot(i));
                    const std::int32_t c0 = hold(b_.input(Op::State, s0 + p_.cut_spot(i) + 1));
                    const std::int32_t x1 = at_right[static_cast<std::size_t>(1 + 2 * i)];
                    const std::int32_t c1 = hold(at_right[static_cast<std::size_t>(2 + 2 * i)]);
                    // The slope is bounded: the integral's exp(c^2 / 2) is not
                    // to be made by a tangent, or by two paths a jump apart.
                    const auto within = [&](std::int32_t c, double most)
                    { return b_.value(Op::Max, b_.constant(-most), b_.value(Op::Min, b_.constant(most), c)); };
                    const std::int32_t tangent = b_.select(has_left, c0, b_.select(has_right, c1, zero_));
                    const std::int32_t c = b_.select(chord, within(b_.div(b_.sub(x1, x0), over), kMaxChord),
                                                     within(tangent, p_.plan.constant_between_roots ? kMaxTangent : kMaxMovingTangent));
                    const std::int32_t x =
                        b_.select(has_left, x0, b_.select(has_right, x1, b_.input(Op::State, s0 + p_.own_spot(i))));
                    slope_.push_back(c);
                    log_spot_.push_back(b_.sub(x, b_.mul(c, at)));
                }
            }

            /// N(hi - shift) - N(lo - shift), from the tail where it is precise.
            std::int32_t mass(std::int32_t shift)
            {
                const std::int32_t right = b_.value(Op::Gt, lo_, shift);
                const std::int32_t a = b_.sub(lo_, shift), c = b_.sub(hi_, shift);
                const std::int32_t from = b_.select(right, b_.neg(c), a), to = b_.select(right, b_.neg(a), c);
                return b_.sub(b_.value(Op::Ncdf, to), b_.value(Op::Ncdf, from));
            }

            std::int32_t spot_at(int i, std::int32_t y)
            {
                return b_.value(Op::Exp, b_.add(log_spot_[static_cast<std::size_t>(i)],
                                                b_.mul(slope_[static_cast<std::size_t>(i)], y)));
            }
            std::vector<std::int32_t> spots_at(std::int32_t y)
            {
                std::vector<std::int32_t> out;
                for (int i = 0; i < p_.n_kept; ++i)
                    out.push_back(spot_at(i, y));
                return out;
            }

            /// The script's payoff where the kept dates' spots are `spots`.
            std::int32_t payoff(const std::vector<std::int32_t> &spots)
            {
                std::vector<std::int32_t> vars;
                for (int v = 0; v < plain_.n_vars; ++v)
                    vars.push_back(b_.input(Op::Data, row_.vars0 + v));
                std::int32_t pay = zero_;
                for (std::size_t i = 0; i < events_.size(); ++i)
                {
                    if (const auto weight = p_.plan.weight_variable; weight >= 0 && !p_.plan.knock_outs.empty())
                        vars.at(static_cast<std::size_t>(weight)) =
                            p_.entry_set[i] >= 0 ? alive_[static_cast<std::size_t>(p_.entry_set[i])] : one_;
                    const std::int32_t S = p_.kept[i] >= 0 ? spots[static_cast<std::size_t>(p_.kept[i])] : zero_;
                    run_event(i, S, vars, pay);
                }
                return pay;
            }

            /// The bound event i copied here, its inputs replaced.
            void run_event(std::size_t i, std::int32_t S, std::vector<std::int32_t> &vars, std::int32_t &pay)
            {
                const Block &event = events_[i];
                Rebuilder r(event);
                r.b = std::move(b_);
                for (std::int32_t k = 0; k < static_cast<std::int32_t>(event.code.size()); ++k)
                {
                    const Inst &in = event.code[static_cast<std::size_t>(k)];
                    std::int32_t &id = r.map[static_cast<std::size_t>(k)];
                    if (in.op == Op::State)
                    {
                        if (in.a == 0)
                            id = S;
                        else if (in.a == plain_.pay())
                            id = pay;
                        else if (in.a >= plain_.var0() && in.a < plain_.pay())
                            id = vars[static_cast<std::size_t>(in.a - plain_.var0())];
                        else
                            throw InvalidInput("script IR: a preintegrated event reads the model's variance");
                    }
                    else if (in.op == Op::Data)
                        id = r.b.input(Op::Data, static_cast<int>(i) * row_.event_cols + in.a);
                    else if (in.op == Op::Param)
                        id = r.b.value(Op::Param, terms0_[i] + in.a);
                    else
                        r.copy(k);
                }
                for (const Out &o : event.outs)
                    if (o.index == plain_.pay())
                        pay = r[o.value];
                    else
                        vars.at(static_cast<std::size_t>(o.index - plain_.var0())) = r[o.value];
                b_ = std::move(r.b);
            }

            /// The payoff's integral over the piece (Preintegrator's
            /// add_affine_piece and add_linear_piece). On a line, less the
            /// integrand at the draws' own y `w` where the piece holds it:
            /// the function integrated, not the script on the chord at w,
            /// which may be past a level the nodes are not.
            std::int32_t integral(std::int32_t w)
            {
                std::int32_t at_own = zero_;
                const auto less_own = [&](std::int32_t whole)
                {
                    if (!p_.on_line)
                        return whole;
                    const std::int32_t here = b_.value(Op::And, b_.value(Op::Ge, w, lo_), b_.value(Op::Lt, w, hi_));
                    return b_.sub(whole, b_.select(here, at_own, zero_));
                };
                const auto max = [&](std::int32_t x, std::int32_t y)
                { return b_.value(Op::Max, x, y); };
                const auto min = [&](std::int32_t x, std::int32_t y)
                { return b_.value(Op::Min, x, y); };
                const std::int32_t six = b_.constant(6.0);
                std::int32_t from = max(lo_, min(b_.neg(six), b_.sub(hi_, one_)));
                std::int32_t to = min(hi_, max(six, b_.add(lo_, one_)));
                if (p_.on_line)
                {
                    // Beyond the last root, near it: far from it the tangent
                    // may be past a level that no path reaches, and the
                    // integrand would then jump at the root where the payoff
                    // does not. Any two nodes give the same line.
                    const std::int32_t near = b_.constant(kNodesWithin);
                    const std::int32_t has_left = b_.value(Op::Gt, lo_, b_.constant(-kMaxY));
                    const std::int32_t has_right = b_.value(Op::Lt, hi_, b_.constant(kMaxY));
                    from = b_.select(has_left, lo_, b_.select(has_right, b_.sub(hi_, near), from));
                    to = b_.select(has_right, hi_, b_.select(has_left, b_.add(lo_, near), to));
                }
                const auto node = [&](double at)
                { return b_.value(Op::Hold, b_.add(from, b_.mul(b_.constant(at), b_.sub(to, from)))); };
                const std::int32_t m = mass(zero_);
                if (p_.plan.affine_payments && p_.plan.constant_between_roots)
                {
                    at_own = payoff(spots_at(node(0.5)));
                    return less_own(b_.mul(at_own, m));
                }

                std::vector<std::int32_t> spots = spots_at(node(0.25));
                const std::vector<std::int32_t> second = spots_at(node(0.75));
                std::int32_t value = payoff(spots);
                std::int32_t sum = b_.mul(value, m);
                at_own = value;
                // the integral of (S(e) - s1) / (s2 - s1), times what the
                // payoff gains from s1 to s2
                const auto add = [&](std::size_t event, std::int32_t next, std::int32_t s1)
                {
                    const int i = kept_of(event);
                    const std::int32_t s2 = second[static_cast<std::size_t>(i)];
                    const std::int32_t c = slope_[static_cast<std::size_t>(i)];
                    const std::int32_t forward =
                        b_.value(Op::Exp, b_.add(log_spot_[static_cast<std::size_t>(i)],
                                                 b_.mul(b_.mul(b_.constant(0.5), c), c)));
                    // On a line two walks may leave one root apart by a
                    // rounding, which the quotient below would then be; and
                    // the slope may be negative.
                    const auto beyond = [&](std::int32_t a, std::int32_t s)
                    { return b_.value(Op::Gt, a, p_.on_line ? b_.mul(b_.constant(1.0 + 1e-8), s) : s); };
                    const std::int32_t moves =
                        p_.on_line ? b_.value(Op::Or, beyond(s2, s1), beyond(s1, s2)) : beyond(s2, s1);
                    const std::int32_t share = b_.div(b_.sub(b_.mul(forward, mass(c)), b_.mul(s1, m)),
                                                      b_.select(moves, b_.sub(s2, s1), one_));
                    const std::int32_t gain = b_.sub(next, value);
                    sum = b_.add(sum, b_.select(moves, b_.mul(gain, share), zero_));
                    if (p_.on_line)
                        at_own = b_.add(at_own, b_.select(moves,
                                                          b_.mul(gain, b_.div(b_.sub(spot_at(i, w), s1),
                                                                              b_.select(moves, b_.sub(s2, s1), one_))),
                                                          zero_));
                    value = next;
                };
                if (p_.plan.affine_payments)
                {
                    const std::int32_t s1 = spots[static_cast<std::size_t>(kept_of(p_.plan.linear_event))];
                    add(p_.plan.linear_event, payoff(second), s1);
                    return less_own(sum);
                }
                for (const std::size_t e : p_.plan.linear_events)
                {
                    const auto i = static_cast<std::size_t>(kept_of(e));
                    const std::int32_t s1 = std::exchange(spots[i], second[i]); // and it stays
                    add(e, payoff(spots), s1);
                }
                return less_own(sum);
            }

            const Preintegration &p_;
            const PathLayout &l_, &plain_;
            PieceRow row_;
            std::vector<Block> events_;
            std::vector<int> terms0_;
            Builder b_;
            std::int32_t zero_ = -1, one_ = -1, lo_ = -1, hi_ = -1;
            std::vector<std::int32_t> log_spot_, slope_, alive_;
        };
    } // namespace

    void preintegrated_blocks(const Script &script, PathProgram &program, bool curve, int pillars)
    {
        const PathLayout &l = program.layout;
        const Preintegration &p = *script.preintegration;
        if (p.on_line)
        {
            const PathLayout plain = plain_layout(l.kind, l.n_assets, script, l.risk, curve, pillars);
            program.init = line_init_block(p, l);
            for (const Preintegration::LineEvent &kind : p.line_kinds)
                program.events.push_back(kind.type == Preintegration::LineEvent::Type::Piece ? PieceWriter(script, l, plain).write()
                                         : kind.type == Preintegration::LineEvent::Type::Own ? PieceWriter(script, l, plain).write_own()
                                                                                             : line_block(p, kind, l));
            return;
        }
        program.init = init_block(p, l);
        for (const Preintegration::DateKind &kind : p.kinds)
            program.events.push_back(date_block(p, kind, l));
        const PathLayout plain = plain_layout(l.kind, l.n_assets, script, l.risk, curve, pillars);
        program.events.push_back(PieceWriter(script, l, plain).write());
    }

    PathData preintegrated_data(const PathLayout &l, const DeviceModel &model, const Script &script,
                                const std::vector<std::vector<Time>> &discount_mats, const std::vector<Real> &baseline)
    {
        const Preintegration &p = *script.preintegration;
        const PathLayout plain = plain_layout(l.kind, l.n_assets, script, l.risk, l.curve, l.n_pillars);
        // The path without its pieces' steps.
        DeviceModel m = model;
        const auto n_dates = static_cast<int>(p.n_dates());
        if (p.on_line) // the first pass has every step, and the dates' own events
        {
            const auto end = std::find(m.event.begin(), m.event.end(), p.passes.front().end) - m.event.begin();
            m.t.resize(static_cast<std::size_t>(end)), m.event.resize(static_cast<std::size_t>(end));
            m.draws.assign(static_cast<std::size_t>(end), 1);
        }
        while (!m.event.empty() && m.event.back() >= n_dates)
        {
            m.t.pop_back();
            m.draws.pop_back();
            m.event.pop_back();
        }
        if (!m.step_carry.empty())
            m.step_carry.resize(m.t.size());
        if (p.on_line ? m.t.size() == model.t.size() : m.t.size() + static_cast<std::size_t>(p.n_pieces()) != model.t.size())
            throw InvalidInput("script IR: a preintegrated payoff needs the model's with_piece_steps()");
        std::vector<std::vector<Time>> mats = discount_mats;
        mats.resize(p.n_dates());
        const PathData base = path_data(plain, m, *p.script, mats, baseline);

        PathData d;
        d.theta = base.theta;
        d.baseline = {0.0}; // the init block reads none
        Time horizon = 0.0, t_prev = 0.0;
        for (std::size_t s = 0; s < m.t.size(); ++s)
            if (m.draws[s])
                horizon = m.t[s];
        if (!(horizon > 0.0))
            throw InvalidInput("script IR: a preintegrated payoff needs a path that draws");
        const auto from = static_cast<std::size_t>(plain.step_cols), cols = static_cast<std::size_t>(l.step_cols);
        d.step_rows.assign(model.t.size() * cols, 0.0);
        for (std::size_t s = 0; s < m.t.size(); ++s)
        {
            double *row = d.step_rows.data() + s * cols;
            std::copy_n(base.step_rows.data() + s * from, from, row);
            row[l.dir_col] = m.draws[s] ? std::sqrt((m.t[s] - t_prev) / horizon) : 0.0;
            t_prev = m.t[s];
        }
        if (p.on_line) // the other passes run the same steps
        {
            for (std::size_t s = m.t.size(); s < model.t.size(); ++s)
                if (model.draws[s])
                    std::copy_n(d.step_rows.data() + static_cast<std::size_t>(model.draws[s] - 1) * cols, cols,
                                d.step_rows.data() + s * cols);
            const auto last_held = std::find_if(p.passes.begin(), p.passes.end(), [](const Preintegration::LinePass &pass)
                                                { return pass.differentiated; }) -
                                   1;
            d.first_differentiated_step =
                static_cast<int>(std::find(model.event.begin(), model.event.end(), last_held->end) - model.event.begin());
        }

        const PieceRow piece(p, plain);
        const auto ecols = static_cast<std::size_t>(l.event_cols), from_cols = static_cast<std::size_t>(plain.event_cols);
        d.event_rows.assign(script.n_events() * ecols, 0.0);
        for (std::size_t e = 0; e < p.levels.size(); ++e)
            for (std::size_t i = 0; i < p.levels[e].size(); ++i)
                d.event_rows[e * ecols + i] = std::log(p.levels[e][i]);
        std::vector<double> row(ecols, 0.0);
        for (std::size_t i = 0; i < p.active.size(); ++i)
            std::copy_n(base.event_rows.data() + p.active[i] * from_cols, from_cols, row.data() + i * from_cols);
        std::copy(base.baseline.begin(), base.baseline.end(), row.begin() + piece.vars0);
        for (std::size_t t = 0; t < p.plan.thresholds.size(); ++t)
            row[static_cast<std::size_t>(piece.levels0) + t] = std::log(p.plan.thresholds[t].level);
        for (std::size_t e = p.on_line ? static_cast<std::size_t>(p.passes.back().end) : p.n_dates(); e < script.n_events(); ++e)
            std::copy(row.begin(), row.end(), d.event_rows.begin() + static_cast<std::ptrdiff_t>(e * ecols));

        // The pieces share their terms.
        d.terms = {0.0};
        d.terms.insert(d.terms.end(), script.event_terms.back().begin(), script.event_terms.back().end());
        d.term_begin.assign(script.n_events(), 1);
        d.terms.push_back(0.0); // term_begin names an entry even without terms
        return d;
    }

} // namespace quantModeling::scripting::ir
