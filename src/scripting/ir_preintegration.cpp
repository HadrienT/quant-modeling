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

    std::string preintegration_unsupported(DeviceModel::Kind kind, int n_assets)
    {
        if (n_assets != 1)
            return "the analytic preintegration covers one underlying";
        if (kind != DeviceModel::Kind::BlackScholes && kind != DeviceModel::Kind::Heston)
            return "the kernels preintegrate under Black-Scholes and Heston only";
        return "";
    }

    Script preintegrated_script(const Script &script, const SmoothingPlan &plan, std::string &why)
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
        const std::string why = preintegration_unsupported(kind, n_assets);
        if (!why.empty())
            throw InvalidInput("script IR: " + why);
        const Preintegration &p = *script.preintegration;
        const PathLayout plain = plain_layout(kind, n_assets, script, risk, curve, pillars);
        PathLayout l = plain;
        l.preintegrated = true;
        l.n_model = plain.n_model + 2; // c and w
        l.n_vars = 0;                  // the pieces start the script's variables themselves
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

            Block write()
            {
                const int s0 = l_.integral0();
                const auto slot = [&](int k)
                { return b_.input(Op::State, s0 + k); };
                zero_ = b_.constant(0.0), one_ = b_.constant(1.0);
                // The draws' own y: no parameter moves it.
                const std::int32_t w = b_.value(Op::Hold, b_.input(Op::State, l_.n_model - 1));
                std::vector<std::int32_t> limits, roots;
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
                lo_ = slot(Preintegration::kCut);
                hi_ = b_.constant(kMaxY);
                for (const std::int32_t y : roots)
                    hi_ = b_.select(b_.value(Op::And, b_.value(Op::Gt, y, lo_), b_.value(Op::Lt, y, hi_)), y, hi_);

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
                const std::int32_t paid = b_.add(before, integral());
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
                remove_dead_code(out);
                return out;
            }

          private:
            int kept_of(std::size_t event) const
            {
                return p_.kept[static_cast<std::size_t>(std::find(p_.active.begin(), p_.active.end(), event) -
                                                        p_.active.begin())];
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
            /// add_affine_piece and add_linear_piece).
            std::int32_t integral()
            {
                const auto max = [&](std::int32_t x, std::int32_t y)
                { return b_.value(Op::Max, x, y); };
                const auto min = [&](std::int32_t x, std::int32_t y)
                { return b_.value(Op::Min, x, y); };
                const std::int32_t six = b_.constant(6.0);
                const std::int32_t from = max(lo_, min(b_.neg(six), b_.sub(hi_, one_)));
                const std::int32_t to = min(hi_, max(six, b_.add(lo_, one_)));
                const auto node = [&](double at)
                { return b_.value(Op::Hold, b_.add(from, b_.mul(b_.constant(at), b_.sub(to, from)))); };
                const std::int32_t m = mass(zero_);
                if (p_.plan.affine_payments && p_.plan.constant_between_roots)
                    return b_.mul(payoff(spots_at(node(0.5))), m);

                std::vector<std::int32_t> spots = spots_at(node(0.25));
                const std::vector<std::int32_t> second = spots_at(node(0.75));
                std::int32_t value = payoff(spots);
                std::int32_t sum = b_.mul(value, m);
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
                    const std::int32_t moves = b_.value(Op::Gt, s2, s1);
                    const std::int32_t share = b_.div(b_.sub(b_.mul(forward, mass(c)), b_.mul(s1, m)),
                                                      b_.select(moves, b_.sub(s2, s1), one_));
                    sum = b_.add(sum, b_.select(moves, b_.mul(b_.sub(next, value), share), zero_));
                    value = next;
                };
                if (p_.plan.affine_payments)
                {
                    const std::int32_t s1 = spots[static_cast<std::size_t>(kept_of(p_.plan.linear_event))];
                    add(p_.plan.linear_event, payoff(second), s1);
                    return sum;
                }
                for (const std::size_t e : p_.plan.linear_events)
                {
                    const auto i = static_cast<std::size_t>(kept_of(e));
                    const std::int32_t s1 = std::exchange(spots[i], second[i]); // and it stays
                    add(e, payoff(spots), s1);
                }
                return sum;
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
        while (!m.event.empty() && m.event.back() >= n_dates)
        {
            m.t.pop_back();
            m.draws.pop_back();
            m.event.pop_back();
        }
        if (!m.step_carry.empty())
            m.step_carry.resize(m.t.size());
        if (m.t.size() + static_cast<std::size_t>(p.n_pieces()) != model.t.size())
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

        const PieceRow piece(p, plain);
        const auto ecols = static_cast<std::size_t>(l.event_cols), from_cols = static_cast<std::size_t>(plain.event_cols);
        d.event_rows.assign(script.n_events() * ecols, 0.0);
        for (std::size_t e = 0; e < p.n_dates(); ++e)
            for (std::size_t i = 0; i < p.levels[e].size(); ++i)
                d.event_rows[e * ecols + i] = std::log(p.levels[e][i]);
        std::vector<double> row(ecols, 0.0);
        for (std::size_t i = 0; i < p.active.size(); ++i)
            std::copy_n(base.event_rows.data() + p.active[i] * from_cols, from_cols, row.data() + i * from_cols);
        std::copy(base.baseline.begin(), base.baseline.end(), row.begin() + piece.vars0);
        for (std::size_t t = 0; t < p.plan.thresholds.size(); ++t)
            row[static_cast<std::size_t>(piece.levels0) + t] = std::log(p.plan.thresholds[t].level);
        for (std::size_t e = p.n_dates(); e < script.n_events(); ++e)
            std::copy(row.begin(), row.end(), d.event_rows.begin() + static_cast<std::ptrdiff_t>(e * ecols));

        // The pieces share their terms.
        d.terms = {0.0};
        d.terms.insert(d.terms.end(), script.event_terms.back().begin(), script.event_terms.back().end());
        d.term_begin.assign(script.n_events(), 1);
        d.terms.push_back(0.0); // term_begin names an entry even without terms
        return d;
    }

} // namespace quantModeling::scripting::ir
