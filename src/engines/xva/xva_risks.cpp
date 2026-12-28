#include "quantModeling/engines/xva/exposure_engine.hpp"

#include "adjoint_support.hpp"
#include "path_adjustments.hpp"
#include "regression_adjoint.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/aad/tape.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/utils/accumulators.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <map>
#include <memory>
#include <numeric>
#include <string>

// Lot X8 of blueprint/wp/23-xva.md (§14.13): the adjoint of the exposure
// engine. One generic code, instantiated on the differentiable number for
// the risks and on double for the values they are checked against.

namespace quantModeling::aad
{
    /// A rounded amount does not move with what it rounds: a constant
    /// (risk/collateral_path.hpp finds this overload by its argument).
    inline Number round_to_multiple(const Number &x, double unit)
    {
        return Number(std::round(x.value() / unit) * unit);
    }
} // namespace quantModeling::aad

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        using namespace xva_adjoint;

        /// The inputs the adjustments are differentiated to.
        template <class T>
        struct Params
        {
            std::vector<T> zero;
            T a, sigma;
            std::vector<T> hazard_c, hazard_i;
            T lgd_c, lgd_i, spread_b, spread_l;
            std::vector<T> extra; ///< add_extra_inputs()

            /// Every input in the order of XvaRisks::factors.
            std::vector<const T *> all() const
            {
                std::vector<const T *> out;
                for (const T &z : zero)
                    out.push_back(&z);
                out.push_back(&a);
                out.push_back(&sigma);
                for (const T &h : hazard_c)
                    out.push_back(&h);
                for (const T &h : hazard_i)
                    out.push_back(&h);
                for (const T *x : {&lgd_c, &lgd_i, &spread_b, &spread_l})
                    out.push_back(x);
                for (const T &x : extra)
                    out.push_back(&x);
                return out;
            }

            /// The same inputs in another number type, as constants or leaves.
            template <class U>
            Params<U> as() const
            {
                Params<U> q;
                for (const T &z : zero)
                    q.zero.emplace_back(z);
                q.a = U(a);
                q.sigma = U(sigma);
                for (const T &h : hazard_c)
                    q.hazard_c.emplace_back(h);
                for (const T &h : hazard_i)
                    q.hazard_i.emplace_back(h);
                q.lgd_c = U(lgd_c);
                q.lgd_i = U(lgd_i);
                q.spread_b = U(spread_b);
                q.spread_l = U(spread_l);
                for (const T &x : extra)
                    q.extra.emplace_back(x);
                return q;
            }
        };

        /// An option with several exercise dates, valued by regression until it
        /// is exercised.
        struct Callable
        {
            std::size_t trade;
            FittedValue fit;
            RegressionSlopes slopes;
            /// Per right, the half-width of its ramp.
            std::vector<Real> widths;
        };

        /// True for a trade that is a sum of bonds at every date.
        bool is_linear(const xva::ProgramTrade &trade)
        {
            return trade.expiry < 0 && trade.exercise_begin == trade.exercise_end;
        }

        /// What does not depend on the inputs.
        struct Fixed
        {
            xva::ExposureProgram program;
            std::vector<Time> times;
            /// The pillars of the curve; empty for a flat curve, whose one
            /// input is its rate.
            std::vector<Time> pillar_times;
            bool flat_forward = true;
            std::vector<Time> hazard_times_c, hazard_times_i;
            bool collateralised = false;
            /// Its `reporting` is always filled; the rest only under a CSA.
            CollateralPlan plan;
            std::vector<Real> widths;
            std::uint64_t seed = 0;
            std::vector<Callable> callables;
            /// Initial margin, capital, hazards that follow the value.
            PathAdjustments adjustments;
            /// Per trade, its index among the options whose SA-CCR delta is
            /// the path's, or -1.
            std::vector<int> capital_option;

            bool flows() const { return collateralised && (plan.needs_cashflows() || adjustments.margin); }

            /// XvaValues::smoothing_widths.
            std::vector<Real> all_widths() const
            {
                std::vector<Real> out = widths;
                for (const Callable &c : callables)
                    out.insert(out.end(), c.widths.begin(), c.widths.end());
                return out;
            }

            /**
             * The trades that are not options, netted: at each date, the
             * cash flows of one maturity of all of them are one term,
             * (Σ quantity × amount) × exp(-G x), since G depends on the two
             * dates alone. A book of swaps pays on a few dozen dates, so the
             * netting set has a few dozen terms a date where its trades have
             * hundreds: that many fewer exponentials, and a tape that many
             * times shorter.
             */
            struct NettedTerm
            {
                /// The terms of the program that are netted, and their quantities.
                std::vector<std::pair<int, Real>> parts;
            };
            std::vector<NettedTerm> netted;
            /// netted_begin[i] .. netted_begin[i + 1]: the terms of date i.
            std::vector<int> netted_begin;
            /// The trades that are not options.
            std::vector<std::size_t> linear_trades;

            void net()
            {
                netted.clear();
                netted_begin.assign(1, 0);
                linear_trades.clear();
                for (std::size_t k = 0; k < program.trades.size(); ++k)
                    if (is_linear(program.trades[k]))
                        linear_trades.push_back(k);
                for (std::size_t i = 0; i < times.size(); ++i)
                {
                    std::map<Time, std::size_t> by_maturity;
                    for (const std::size_t k : linear_trades)
                    {
                        const xva::ProgramTrade &trade = program.trades[k];
                        const xva::ProgramDate &date =
                            program.date_records[static_cast<std::size_t>(trade.date_begin) + i];
                        for (int j = date.exp_begin; j < date.exp_end; ++j)
                        {
                            const Time maturity = program.exp_sources[static_cast<std::size_t>(j)].to;
                            const auto [it, added] = by_maturity.emplace(maturity, netted.size());
                            if (added)
                                netted.emplace_back();
                            netted[it->second].parts.emplace_back(j, trade.quantity);
                        }
                    }
                    netted_begin.push_back(static_cast<int>(netted.size()));
                }
            }
        };

        /// The curve and the model as functions of the inputs: the formulas of
        /// DiscountCurve::discount and HullWhiteCurveModel, in T.
        template <class T>
        class Model
        {
          public:
            Model(const Fixed &fixed, const Params<T> &params)
                : f_(fixed), p_(params)
            {
                for (std::size_t k = 0; k < f_.pillar_times.size(); ++k)
                    log_df_.push_back(T(-p_.zero[k] * f_.pillar_times[k]));
            }

            /// ln P(0, t).
            T log_discount(Time t)
            {
                if (t <= 0.0)
                    return T(0.0);
                const auto found = cache_.find(t);
                if (found != cache_.end())
                    return found->second;
                const T l = compute_log_discount(t);
                cache_.emplace(t, l);
                return l;
            }

            T G(Time t, Time maturity) const
            {
                return T(-expm1_of(T(-p_.a * (maturity - t))) / p_.a);
            }

            T y(Time t) const
            {
                return T(p_.sigma * p_.sigma * (-expm1_of(T(-2.0 * p_.a * t))) / (2.0 * p_.a));
            }

            struct Transition
            {
                T decay, drift, variance;
            };

            Transition transition(Time s, Time t, Time numeraire_maturity) const
            {
                const auto tr = xva_adjoint::hull_white_transition(p_.a, p_.sigma, s, t, numeraire_maturity);
                return {tr.decay, tr.drift, tr.variance};
            }

          private:
            T compute_log_discount(Time t) const
            {
                return xva_adjoint::curve_log_discount(f_.pillar_times, f_.flat_forward, p_.zero, log_df_, t);
            }

            const Fixed &f_;
            const Params<T> &p_;
            std::vector<T> log_df_;
            std::map<Time, T> cache_;
        };

        /// Everything the paths read, as functions of the inputs: recorded
        /// before the mark in a differentiable run.
        template <class T>
        struct Setup : ProgramSetup<T>
        {
            xva::BasicStateDynamics<T> dynamics;
            /// The netted terms of Fixed::netted, as amount × exp(-G x).
            std::vector<xva::BasicProgramExp<T>> netted;
            /// Per output, the weight of each reporting date.
            std::array<std::vector<T>, kXvaOutputs> weights;
            T held_today;
            /// Per Fixed::callables: its regressions' coefficients.
            std::vector<std::vector<T>> fitted;
            AdjustmentSetup<T> adjustments; ///< when the run has some
        };

        /// The coefficients of the trades and the dynamics: what a path of the
        /// pilot reads as well.
        template <class T>
        void build_terms(const Fixed &f, Model<T> &m, Setup<T> &s)
        {
            using std::exp;
            using std::sqrt;
            const xva::ExposureProgram &prog = f.program;
            // y(t) is asked for at every grid date, many times over.
            std::map<Time, T> y_cache;
            const auto y = [&](Time t)
            {
                const auto found = y_cache.find(t);
                if (found != y_cache.end())
                    return found->second;
                const T v = m.y(t);
                y_cache.emplace(t, v);
                return v;
            };
            const auto bond = [&](const xva::BondSource &b)
            {
                const T G = m.G(b.from, b.to);
                return xva::BasicProgramExp<T>{
                    T(b.raw * exp(m.log_discount(b.to) - m.log_discount(b.from) - 0.5 * G * G * y(b.from))), G};
            };

            // The terms of the options are kept one by one (an option is its
            // underlying only on the paths that exercise); those of the other
            // trades are only ever read netted, below.
            s.exps.resize(prog.exps.size());
            for (const xva::ProgramTrade &trade : prog.trades)
            {
                if (trade.expiry < 0)
                    continue;
                for (std::size_t i = 0; i < f.times.size(); ++i)
                {
                    const xva::ProgramDate &date = prog.date_records[static_cast<std::size_t>(trade.date_begin) + i];
                    for (int j = date.exp_begin; j < date.exp_end; ++j)
                        s.exps[static_cast<std::size_t>(j)] = bond(prog.exp_sources[static_cast<std::size_t>(j)]);
                }
            }
            // What the exercises enter into, from their dates on. The swaps of
            // the later dates are parts of the earlier ones' and share their
            // bonds, up to the amount.
            std::map<std::pair<Time, Time>, xva::BasicProgramExp<T>> units;
            for (const Callable &c : f.callables)
            {
                const xva::ProgramTrade &trade = prog.trades[c.trade];
                for (int k = trade.exercise_begin; k < trade.exercise_end; ++k)
                {
                    const xva::ProgramExercise &e = prog.exercises[static_cast<std::size_t>(k)];
                    const xva::ProgramTrade &entered = prog.entered[static_cast<std::size_t>(e.entered)];
                    const std::size_t end = trade.cash_settled != 0 ? static_cast<std::size_t>(e.date) + 1 : f.times.size();
                    for (std::size_t i = static_cast<std::size_t>(e.date); i < end; ++i)
                    {
                        const xva::ProgramDate &date =
                            prog.date_records[static_cast<std::size_t>(entered.date_begin) + i];
                        for (int j = date.exp_begin; j < date.exp_end; ++j)
                        {
                            const xva::BondSource &b = prog.exp_sources[static_cast<std::size_t>(j)];
                            auto at = units.find({b.from, b.to});
                            if (at == units.end())
                                at = units.emplace(std::pair{b.from, b.to}, bond({1.0, b.from, b.to})).first;
                            s.exps[static_cast<std::size_t>(j)] = {T(b.raw * at->second.amount), at->second.G};
                        }
                    }
                }
            }
            s.netted.reserve(f.netted.size());
            for (const Fixed::NettedTerm &term : f.netted)
            {
                // Its parts are cash flows of one date seen from one date:
                // they share their discounting, and add up before it.
                xva::BondSource net = prog.exp_sources[static_cast<std::size_t>(term.parts.front().first)];
                net.raw = 0.0;
                for (const auto &[j, quantity] : term.parts)
                    net.raw += quantity * prog.exp_sources[static_cast<std::size_t>(j)].raw;
                s.netted.push_back(bond(net));
            }
            s.coupons.reserve(prog.coupons.size());
            for (std::size_t j = 0; j < prog.coupons.size(); ++j)
            {
                const xva::CouponSource &c = prog.coupon_sources[j];
                const T g = m.G(c.start, c.end);
                s.coupons.push_back({T(c.beta * exp(m.log_discount(c.start) - m.log_discount(c.end) +
                                                    0.5 * g * g * y(c.start))),
                                     g, prog.coupons[j].constant, prog.coupons[j].scale, prog.coupons[j].fixing});
            }
            s.accrued.reserve(prog.accrued.size());
            for (std::size_t j = 0; j < prog.accrued.size(); ++j)
            {
                const xva::BasicProgramExp<T> b = bond(prog.accrued_sources[j]);
                s.accrued.push_back({b.amount, b.G, prog.accrued[j].coupon});
            }
            s.option_dates.reserve(prog.option_dates.size());
            for (const xva::OptionDateSource &o : prog.option_date_sources)
                s.option_dates.push_back(program_option_date<T>(m, o.from, o.expiry));
            s.option_bonds.reserve(prog.option_bonds.size());
            for (const xva::OptionBondSource &b : prog.option_bond_sources)
                s.option_bonds.push_back(
                    {T(b.raw * exp(m.log_discount(b.to) - m.log_discount(b.expiry))), m.G(b.expiry, b.to)});

            // The state under the T*-forward measure, and the discount weight
            // P(0, t) exp(G x + G² y / 2), G = G(t, T*).
            const std::size_t n = f.times.size();
            const Time horizon = f.times.back();
            Time previous = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Time t = f.times[i];
                const auto tr = m.transition(previous, t, horizon);
                const T G = m.G(t, horizon);
                s.dynamics.decay.push_back(tr.decay);
                s.dynamics.drift.push_back(tr.drift);
                s.dynamics.sd.push_back(T(sqrt(tr.variance)));
                s.dynamics.weight_scale.push_back(T(exp(m.log_discount(t) + 0.5 * G * G * y(t))));
                s.dynamics.weight_G.push_back(G);
                previous = t;
            }
        }

        template <class T>
        void build(const Fixed &f, const Params<T> &p, Setup<T> &s)
        {
            using std::exp;
            Model<T> m(f, p);
            build_terms(f, m, s);
            for (const Callable &c : f.callables)
                s.fitted.push_back(c.slopes.template coefficients<T>());

            push_default_and_funding_weights<T>(f, p, s);

            // The collateral held today: the call on today's value.
            s.held_today = T(0.0);
            T value(0.0);
            if (f.collateralised)
            {
                value = program_value_today(f.program, s, m);
                for (const Callable &c : f.callables)
                    value += f.program.trades[c.trade].quantity * c.slopes.template value_today<T>(p.all());
                s.held_today =
                    balance_after_call(T(0.0), variation_margin_required(value, f.plan.terms), f.plan.terms);
            }
            if (!f.adjustments.any())
                return;
            if (f.adjustments.options > 0)
                for (const xva::BondSource &b : f.program.annuity_sources)
                {
                    const T G = m.G(b.from, b.to);
                    s.annuity_exps.push_back(
                        {T(b.raw * exp(m.log_discount(b.to) - m.log_discount(b.from) - 0.5 * G * G * m.y(b.from))), G});
                }
            build_adjustments(f.adjustments, f, p, [&m](Time t)
                              { return m.log_discount(t); }, value, s.adjustments);
        }

        CollateralPlanView view_of(const Fixed &f)
        {
            CollateralPlanView v = view(f.plan);
            v.dates = static_cast<int>(f.times.size());
            return v;
        }

        template <class T>
        struct Workspace
        {
            std::vector<T> state, value, flow, held;
            PathRows<T> rows; ///< of the adjustments that read more than these
            AdjustmentRows<T> amounts;
            explicit Workspace(const Fixed &f)
                : state(f.times.size()), value(f.times.size()), flow(f.times.size()), held(f.times.size())
            {
                if (f.adjustments.any())
                    rows.resize(f.adjustments);
            }
        };

        /**
         * An option with several exercise dates on one path, added to the
         * value (and to the cash flows) of the netting set. On each date the
         * holder exercises when the entered trade is worth more than waiting,
         * max(C, 0); the indicator is a ramp over [-width, width] of the
         * difference. Within it the path holds both: what it exercised into,
         * in that proportion, and the option for the rest.
         */
        template <class T>
        void add_callable(const Fixed &f, const Setup<T> &s, std::size_t c, const xva::BasicProgramView<T> &view,
                          bool flows, Workspace<T> &ws)
        {
            const Callable &callable = f.callables[c];
            const xva::ProgramTrade &trade = f.program.trades[callable.trade];
            const std::vector<T> &fitted = s.fitted[c];
            const Real q = trade.quantity;
            const int n = static_cast<int>(f.times.size());
            const T *state = ws.state.data();
            const auto waiting = [&](int i)
            {
                return xva::program_positive(
                    callable.fit.value(static_cast<std::size_t>(i), state + i, fitted.data()));
            };
            T alive(1.0); // the part of the option still held
            int i = 0;
            for (int k = trade.exercise_begin; k < trade.exercise_end; ++k)
            {
                const xva::ProgramExercise &e = f.program.exercises[static_cast<std::size_t>(k)];
                const xva::ProgramTrade &entered = f.program.entered[static_cast<std::size_t>(e.entered)];
                for (; i < e.date; ++i)
                    ws.value[i] += q * alive * waiting(i);
                const T exercise = xva::program_linear_value(view, entered, e.date, state);
                const T hold = waiting(e.date);
                const T gain = exercise - hold;
                const Real width = callable.widths[static_cast<std::size_t>(k - trade.exercise_begin)];
                const Real v = value_of(gain);
                const bool whole = width > 0.0 ? v >= width : v >= 0.0 && value_of(exercise) > 0.0;
                const bool none = !whole && (!(width > 0.0) || v <= -width);
                ++i;
                if (none)
                {
                    ws.value[e.date] += q * alive * hold;
                    continue;
                }
                const T part = whole ? alive : T(alive * (0.5 + gain / (2.0 * width)));
                if (trade.cash_settled != 0)
                {
                    if (flows)
                        ws.flow[e.date] += q * part * exercise;
                }
                else
                {
                    ws.value[e.date] += q * part * exercise;
                    for (int j = e.date + 1; j < n; ++j)
                    {
                        ws.value[j] += q * part * xva::program_linear_value(view, entered, j, state);
                        if (flows)
                            ws.flow[j] += q * part * xva::program_linear_cashflow(view, entered, j, state);
                    }
                }
                if (whole)
                    return;
                alive = alive - part;
                ws.value[e.date] += q * alive * hold;
            }
        }

        /// One path of the pilot, for regression_slopes(): the paths of
        /// HullWhiteExposureEngine::draw_pilot and the targets of the fit.
        struct PilotReplay
        {
            const Fixed &f;
            const Callable &callable;
            Real dispersion;

            template <class T>
            struct Space
            {
                std::vector<T> state, phi;
                std::vector<Real> normal;
            };
            template <class T>
            Space<T> workspace() const
            {
                return {std::vector<T>(f.times.size()), {}, std::vector<Real>(f.times.size() + 1)};
            }

            template <class T>
            void operator()(const Setup<T> &s, Space<T> &ws, std::size_t path, std::uint8_t *memo, bool decide,
                            Score<T> &score, std::vector<Real> *normal,
                            const std::vector<std::size_t> &normal_begin) const
            {
                using std::exp;
                const xva::BasicProgramView<T> view = s.view(f.program);
                const xva::ProgramTrade &trade = f.program.trades[callable.trade];
                const std::size_t n = f.times.size();
                PhiloxGaussianSource gaussian(~f.seed, path);
                T x(dispersion * gaussian.next());
                for (std::size_t i = 0; i < n; ++i)
                {
                    x = s.dynamics.decay[i] * x + s.dynamics.drift[i] + s.dynamics.sd[i] * gaussian.next();
                    ws.state[i] = x;
                }
                const auto deflator = [&](std::size_t i)
                { return T(s.dynamics.weight_scale[i] * exp(s.dynamics.weight_G[i] * ws.state[i])); };

                T held(0.0); // deflated, of the exercise after date i
                bool any = false;
                int next = trade.exercise_end;
                const std::size_t last = static_cast<std::size_t>(f.program.exercises[static_cast<std::size_t>(next - 1)].date);
                for (std::size_t i = last + 1; i-- > 0;)
                {
                    if (decide)
                        memo[i] = callable.fit.fitted(i)
                                      ? static_cast<std::uint8_t>(callable.fit.bucket(i, value_of(ws.state[i])) -
                                                                  callable.fit.bucket_begin[i])
                                      : std::uint8_t{0};
                    if (callable.fit.fitted(i))
                        add_to_score(callable.fit, callable.fit.bucket_begin[i] + (memo[i] & kBucket), &ws.state[i],
                                     any ? T(held / deflator(i)) : T(0.0), score, ws.phi, normal, normal_begin);
                    const xva::ProgramExercise &e = f.program.exercises[static_cast<std::size_t>(std::max(next - 1, trade.exercise_begin))];
                    if (next == trade.exercise_begin || static_cast<std::size_t>(e.date) != i)
                        continue;
                    --next;
                    if (!decide && (memo[i] & kExercised) == 0)
                        continue;
                    const T exercise = xva::program_linear_value(view, f.program.entered[static_cast<std::size_t>(e.entered)],
                                                                 e.date, ws.state.data());
                    if (decide)
                    {
                        const Real v = value_of(exercise), state = value_of(ws.state[i]);
                        if (!(v > 0.0 && v >= callable.fit.value(i, &state, callable.fit.beta.data())))
                            continue;
                        memo[i] |= kExercised;
                    }
                    held = exercise * deflator(i);
                    any = true;
                }
                score.today += held;
            }
        };

        /// One path: its state, the value of the netting set at every date,
        /// its cash flows when they are read, and the collateral.
        template <class T>
        void simulate_path(const Fixed &f, const Setup<T> &s, std::uint64_t path, Workspace<T> &ws)
        {
            using std::exp;
            const xva::ExposureProgram &prog = f.program;
            const xva::BasicProgramView<T> view = s.view(prog);
            const int n = static_cast<int>(f.times.size());
            const bool flows = f.flows();
            const auto capital_option = [&f](std::size_t k)
            { return f.adjustments.options > 0 ? f.capital_option[k] : -1; };

            // The draws of the pricing engine: Φ⁻¹(Philox(seed, path, i)).
            PhiloxGaussianSource gaussian(f.seed, path);
            for (int i = 0; i < n; ++i)
            {
                const Real z = gaussian.next();
                if (i == 0)
                    ws.state[0] = s.dynamics.drift[0] + s.dynamics.sd[0] * z;
                else
                    ws.state[i] = s.dynamics.decay[i] * ws.state[i - 1] + s.dynamics.drift[i] + s.dynamics.sd[i] * z;
                ws.value[i] = T(0.0);
                if (flows)
                    ws.flow[i] = T(0.0);
            }
            const T *state = ws.state.data();

            // The trades that are not options, netted: a few terms a date,
            // four of them to a node of the tape.
            for (int i = 0; i < n; ++i)
            {
                const xva::BasicProgramExp<T> *t = s.netted.data() + f.netted_begin[static_cast<std::size_t>(i)];
                const xva::BasicProgramExp<T> *const end =
                    s.netted.data() + f.netted_begin[static_cast<std::size_t>(i) + 1];
                const T &x = state[i];
                for (; t + 4 <= end; t += 4)
                    ws.value[i] += t[0].amount * exp(-t[0].G * x) + t[1].amount * exp(-t[1].G * x) +
                                   t[2].amount * exp(-t[2].G * x) + t[3].amount * exp(-t[3].G * x);
                for (; t < end; ++t)
                    ws.value[i] += t->amount * exp(-t->G * x);
            }
            for (const std::size_t k : f.linear_trades)
            {
                // What is left of them: the coupons fixed and not yet paid,
                // and their cash flows.
                const xva::ProgramTrade &trade = prog.trades[k];
                const Real q = trade.quantity;
                for (int i = 0; i < n; ++i)
                {
                    const xva::ProgramDate &date = prog.date_records[static_cast<std::size_t>(trade.date_begin + i)];
                    for (int j = date.accrued_begin; j < date.accrued_end; ++j)
                        ws.value[i] += q * xva::program_coupon(view.coupons[view.accrued[j].coupon], state) *
                                       view.accrued[j].amount * exp(-view.accrued[j].G * state[i]);
                    if (flows)
                        ws.flow[i] += q * xva::program_linear_cashflow(view, trade, i, state);
                }
            }

            for (std::size_t k = 0; k < prog.trades.size(); ++k)
            {
                const xva::ProgramTrade &trade = prog.trades[k];
                const Real q = trade.quantity;
                const int e = trade.expiry;
                if (e < 0) // a sum of bonds, above, or a callable, below
                    continue;
                for (int i = 0; i < e; ++i)
                    ws.value[i] += q * xva::program_option_value(view, trade, i, state);
                // At the expiry the option becomes its underlying or nothing.
                // The indicator is a ramp over [-width, width] of the
                // underlying's value: outside it nothing changes.
                const T at_expiry = xva::program_linear_value(view, trade, e, state);
                const Real width = f.widths[k];
                const Real v = value_of(at_expiry);
                const int option = capital_option(k);
                T *const exercised = option < 0 ? nullptr : &ws.rows.exercised[static_cast<std::size_t>(option)];
                if (option >= 0)
                {
                    *exercised = T(0.0);
                    for (int i = 0; i < e; ++i)
                        ws.rows.underlying[static_cast<std::size_t>(option) * f.times.size() +
                                           static_cast<std::size_t>(i)] =
                            xva::program_underlying_price(view, trade, i, state);
                }
                if (width > 0.0 ? v <= -width : !(v > 0.0))
                    continue;
                if (!(width > 0.0) || v >= width)
                {
                    if (exercised != nullptr)
                        *exercised = T(1.0);
                    ws.value[e] += q * at_expiry;
                    for (int i = e + 1; i < n; ++i)
                    {
                        ws.value[i] += q * xva::program_linear_value(view, trade, i, state);
                        if (flows)
                            ws.flow[i] += q * xva::program_linear_cashflow(view, trade, i, state);
                    }
                    continue;
                }
                const T gate = 0.5 + at_expiry / (2.0 * width);
                if (exercised != nullptr)
                    *exercised = gate;
                ws.value[e] += q * gate * at_expiry;
                for (int i = e + 1; i < n; ++i)
                {
                    ws.value[i] += q * gate * xva::program_linear_value(view, trade, i, state);
                    if (flows)
                        ws.flow[i] += q * gate * xva::program_linear_cashflow(view, trade, i, state);
                }
            }

            for (std::size_t c = 0; c < f.callables.size(); ++c)
                add_callable(f, s, c, view, flows, ws);

            if (f.collateralised)
                collateral_balances(view_of(f), ws.value.data(), ws.held.data(), s.held_today);
        }

        /// The discount weight of date i, D(t_i) in the simulation's measure.
        template <class T>
        T discount_weight(const Setup<T> &s, const Workspace<T> &ws, std::size_t i)
        {
            using std::exp;
            return s.dynamics.weight_scale[i] * exp(s.dynamics.weight_G[i] * ws.state[i]);
        }

        /// The exposure of the simulated path at reporting date r, before any
        /// initial margin.
        template <class T>
        T exposure_at(const Fixed &f, const Setup<T> &s, const CollateralPlanView &plan, const Workspace<T> &ws,
                      std::size_t r)
        {
            if (!f.collateralised)
                return ws.value[static_cast<std::size_t>(f.plan.reporting[r])];
            return collateralised_value(plan, static_cast<int>(r), ws.value.data(), ws.flow.data(), ws.held.data(),
                                        s.held_today);
        }

        /// The simulated path as path_adjustments.hpp reads it.
        template <class T>
        void fill_rows(const Fixed &f, const Setup<T> &s, const Workspace<T> &ws, PathRows<T> &rows)
        {
            const CollateralPlanView plan = view_of(f);
            for (std::size_t i = 0; i < f.times.size(); ++i)
            {
                rows.value[i] = ws.value[i];
                if (f.flows())
                    rows.flow[i] = ws.flow[i];
                rows.weight[i] = discount_weight(s, ws, i);
            }
            for (std::size_t r = 0; r < f.plan.reporting.size(); ++r)
                rows.exposure[r] = exposure_at(f, s, plan, ws, r);
        }

        /// The adjustments of one path.
        template <class T>
        void evaluate_path(const Fixed &f, const Setup<T> &s, std::uint64_t path, Workspace<T> &ws,
                           std::array<T, kXvaOutputs> &out)
        {
            simulate_path(f, s, path, ws);
            if (f.adjustments.any())
            {
                fill_rows(f, s, ws, ws.rows);
                evaluate_adjustments(f.adjustments, s.adjustments, ws.rows, ws.amounts, out);
                return;
            }
            const CollateralPlanView plan = view_of(f);
            for (T &o : out)
                o = T(0.0);
            for (std::size_t r = 0; r < f.plan.reporting.size(); ++r)
            {
                const T v = discount_weight(s, ws, static_cast<std::size_t>(f.plan.reporting[r])) *
                            exposure_at(f, s, plan, ws, r);
                accumulate_outputs(v, r, s.weights, out);
            }
        }

        /// Solves what the adjustments hold, on the paths [first, first + count).
        void solve(Fixed &f, const Params<Real> &p, const ExposureSimulationSettings &settings,
                   const XvaRiskInputs &inputs, std::size_t first, std::size_t count, ThreadPool *pool)
        {
            if (!f.adjustments.solved())
                return;
            Setup<Real> setup;
            build(f, p, setup);
            Model<Real> m(f, p);
            SolveInputs in{inputs, first, count, settings.memory_limit_bytes, {}};
            for (const Time t : f.times)
                in.discount.push_back(std::exp(m.log_discount(t)));
            solve_adjustments(
                f.adjustments, in,
                [&]
                {
                    Setup<Real> now;
                    build(f, p, now);
                    return now.adjustments;
                },
                [&]() -> PathReader
                {
                    auto ws = std::make_shared<Workspace<Real>>(f);
                    return [&f, &setup, ws](std::size_t path, PathRows<Real> &rows)
                    {
                        simulate_path(f, setup, path, *ws);
                        fill_rows(f, setup, *ws, rows);
                        rows.underlying = ws->rows.underlying;
                        rows.exercised = ws->rows.exercised;
                    };
                },
                pool);
        }

    } // namespace

    struct HullWhiteExposureEngine::RiskRun
    {
        Fixed fixed;
        Params<Real> params;
        std::vector<XvaRiskFactor> factors;
        std::vector<Time> tenors;
        std::vector<std::string> labels;
        std::shared_ptr<HeldRegressions> kept;
        double fit_seconds = 0.0;
    };

    void HullWhiteExposureEngine::prepare_risk_run(ExposureSimulationSettings &settings,
                                                   const XvaRiskInputs &inputs, RiskRun &run, bool slopes,
                                                   ThreadPool *pool)
    {
        if (trades_.empty())
            throw InvalidInput("exposure engine: no trade");
        if (settings.jump_at_default)
            throw InvalidInput("xVA risks: the sensitivities do not cover a jump at default");
        if (settings.historical)
            throw InvalidInput("xVA risks: adjustments are prices and need the pricing measure");
        if (!(inputs.lgd_counterparty >= 0.0 && inputs.lgd_counterparty <= 1.0) ||
            !(inputs.lgd_own >= 0.0 && inputs.lgd_own <= 1.0))
            throw InvalidInput("xVA risks: loss given default must be in [0, 1]");
        if (!std::isfinite(inputs.borrowing_spread) || !std::isfinite(inputs.lending_spread))
            throw InvalidInput("xVA risks: the funding spreads must be finite");
        if (!(inputs.exercise_smoothing >= 0.0))
            throw InvalidInput("xVA risks: the exercise smoothing must be >= 0");
        const DiscountCurve &curve = model_.discount();
        const DiscountCurve &projection = model_.projection();
        if (curve.pillar_times() != projection.pillar_times() ||
            curve.pillar_discount_factors() != projection.pillar_discount_factors() ||
            curve.discount(1.0) != projection.discount(1.0))
            throw InvalidInput("xVA risks: the sensitivities are computed under one curve; this "
                               "model has a projection curve of its own");
        if (inputs.csa)
        {
            inputs.csa->validate();
            settings.grid.margin_period_of_risk = inputs.csa->margin_period_of_risk;
        }

        Fixed &f = run.fixed;
        ExposurePaths head;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            if (trades_[k].value->needs_range())
                throw InvalidInput("xVA risks: trade " + std::to_string(k) +
                                   " is tabulated on nodes of the state, which are not differentiated; add its "
                                   "regression instead, make_future_value(bermudan, model, AmcSettings{})");
            if (trades_[k].value->needs_pilot() && !trades_[k].value->has_program())
                throw InvalidInput("xVA risks: trade " + std::to_string(k) +
                                   " is valued by a regression of its cash flows; its sensitivities are not "
                                   "computed");
        }
        const Dynamics dynamics = prepare(settings, head);
        const auto fitting = std::chrono::steady_clock::now();
        const std::size_t pilot = fit_regressions(settings, dynamics, head.times, 0);
        if (pilot > 0)
            run.fit_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - fitting).count();
        f.times = head.times;
        f.seed = settings.seed;
        Real value_today = 0.0;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            if (!trades_[k].value->compile(f.program))
                throw InvalidInput("xVA risks: trade " + std::to_string(k) +
                                   " has no formula on a path; its sensitivities are not computed");
            xva::ProgramTrade &trade = f.program.trades.back();
            trade.quantity = trades_[k].quantity;
            if (trade.exercise_begin < trade.exercise_end)
            {
                Callable c;
                c.trade = k;
                for (std::size_t i = 0; i < f.times.size(); ++i)
                {
                    const xva::ProgramContinuation &at =
                        f.program.continuations[static_cast<std::size_t>(trade.continuation_begin) + i];
                    c.fit.add(f.program.buckets, at.bucket_begin, at.buckets);
                }
                f.callables.push_back(std::move(c));
            }
            value_today += trades_[k].quantity * trades_[k].value->value_today();
        }

        f.net();

        f.collateralised = inputs.csa.has_value();
        if (inputs.csa)
            f.plan = collateral_plan(f.times, *inputs.csa, value_today, inputs.cashflows);
        else
        {
            f.plan.reporting.resize(f.times.size());
            std::iota(f.plan.reporting.begin(), f.plan.reporting.end(), 0);
        }

        // The inputs, in the order they are reported in.
        Params<Real> &p = run.params;
        const auto add = [&run](XvaRiskFactor factor, Time tenor, std::string label)
        {
            run.factors.push_back(factor);
            run.tenors.push_back(tenor);
            run.labels.push_back(std::move(label));
        };
        f.pillar_times = curve.pillar_times();
        f.flat_forward = curve.extrapolation() == CurveExtrapolation::FlatForward;
        if (f.pillar_times.empty())
        {
            p.zero.push_back(-std::log(curve.discount(1.0)));
            add(XvaRiskFactor::ZeroRate, 0.0, "zero rate, flat curve");
        }
        else
            for (std::size_t k = 0; k < f.pillar_times.size(); ++k)
            {
                p.zero.push_back(-std::log(curve.pillar_discount_factors()[k]) / f.pillar_times[k]);
                add(XvaRiskFactor::ZeroRate, f.pillar_times[k], "zero rate " + years(f.pillar_times[k]));
            }
        p.a = model_.mean_reversion();
        p.sigma = model_.sigma();
        add(XvaRiskFactor::MeanReversion, 0.0, "Hull-White mean reversion");
        add(XvaRiskFactor::Sigma, 0.0, "Hull-White volatility");
        add_credit_and_funding(add, inputs, f, p);
        int options = 0;
        std::vector<Time> expiries;
        for (const xva::ProgramTrade &trade : f.program.trades)
        {
            f.capital_option.push_back(trade.expiry >= 0 && trade.annuity_begin >= 0 ? options++ : -1);
            expiries.push_back(trade.expiry >= 0 ? f.times[static_cast<std::size_t>(trade.expiry)] : 0.0);
        }
        f.adjustments = plan_adjustments(inputs, f.times, f.plan, f.capital_option, expiries);
        add_extra_inputs(add, inputs, f.adjustments, p.extra);

        // How the fitted values move with the curve and the model: the pilot
        // again, in the inputs before the credit ones.
        if (!f.callables.empty())
        {
            const std::size_t market = p.zero.size() + 2;
            const HeldRegressions *held = inputs.regressions.get();
            if (held != nullptr && held->trades.size() != f.callables.size())
                throw InvalidInput("xVA risks: the regressions held are another netting set's");
            if (inputs.keep_regressions)
            {
                run.kept = std::make_shared<HeldRegressions>();
                run.kept->trades.resize(f.callables.size());
            }
            for (std::size_t c = 0; c < f.callables.size(); ++c)
            {
                Callable &callable = f.callables[c];
                if (held != nullptr)
                {
                    const HeldRegression &from = held->trades[c];
                    if (from.fit.dates() != f.times.size() || from.memo.size() != pilot * f.times.size())
                        throw InvalidInput("xVA risks: the regressions held are another run's");
                    callable.fit = from.fit;
                }
                callable.slopes.beta = callable.fit.beta;
                callable.slopes.today = trades_[callable.trade].value->value_today();
            }
            if (slopes || held != nullptr || run.kept != nullptr)
            {
                Setup<Real> base;
                {
                    Model<Real> m(f, p);
                    build_terms(f, m, base);
                }
                // A set-up in this number type takes nine times the memory of
                // `base`, over a hundred megabytes for twenty Bermudans of 30
                // years on a margin period's dates: one at a time, and no more
                // than a quarter of the limit.
                const std::size_t needed = base.exps.size() * sizeof(xva::BasicProgramExp<Direction>);
                if (slopes && needed > settings.memory_limit_bytes / 4)
                    throw InvalidInput("xVA risks: differentiating the regressions of these trades needs " +
                                       std::to_string(needed >> 20) + " MiB, which exceeds the memory limit; "
                                                                      "split the netting set, or remove some trades with early exercise");
                std::vector<Setup<Direction>> tangents(slopes ? 1 : 0);
                for (std::size_t first = 0; first == 0 || (slopes && first < market); first += kDirections)
                {
                    std::vector<std::size_t> moving;
                    if (slopes)
                    {
                        Params<Direction> q = p.as<Direction>();
                        const std::vector<const Direction *> leaves = q.all();
                        for (std::size_t j = first; j < std::min(market, first + kDirections); ++j)
                        {
                            const_cast<Direction *>(leaves[j])->d[j - first] = 1.0;
                            moving.push_back(j);
                        }
                        tangents[0] = {};
                        Model<Direction> m(f, q);
                        build_terms(f, m, tangents[0]);
                    }
                    for (std::size_t c = 0; c < f.callables.size(); ++c)
                    {
                        Callable &callable = f.callables[c];
                        const Real today = trades_[callable.trade].value->value_today();
                        RegressionSlopes part = regression_slopes(
                            callable.fit, today, moving, pilot, base, tangents,
                            PilotReplay{f, callable, pilot_dispersion_}, pool, held != nullptr ? &held->trades[c] : nullptr,
                            run.kept && first == 0 ? &run.kept->trades[c] : nullptr);
                        if (first == 0)
                            callable.slopes = std::move(part);
                        else
                            callable.slopes.append(part);
                    }
                }
            }
        }

        // The ramp of each option: a fraction of the standard deviation of
        // its underlying's value at the expiry, |dV/dx| sd(x) at the mean
        // state.
        const std::size_t K = f.program.trades.size();
        std::size_t rights = 0;
        for (Callable &c : f.callables)
        {
            const xva::ProgramTrade &trade = f.program.trades[c.trade];
            c.widths.assign(static_cast<std::size_t>(trade.exercise_end - trade.exercise_begin), 0.0);
            rights += c.widths.size();
        }
        if (!inputs.smoothing_widths.empty())
        {
            if (inputs.smoothing_widths.size() != K + rights)
                throw InvalidInput("xVA risks: one smoothing width per trade is needed, then one per exercise "
                                   "date of those that have several");
            auto from = inputs.smoothing_widths.begin();
            f.widths.assign(from, from + static_cast<std::ptrdiff_t>(K));
            from += static_cast<std::ptrdiff_t>(K);
            for (Callable &c : f.callables)
                for (Real &w : c.widths)
                    w = *from++;
            return;
        }
        f.widths.assign(K, 0.0);
        if (!(inputs.exercise_smoothing > 0.0))
            return;
        Setup<Real> setup;
        build(f, p, setup);
        std::vector<Real> mean(f.times.size()), sd(f.times.size());
        Real mu = 0.0, variance = 0.0;
        for (std::size_t i = 0; i < f.times.size(); ++i)
        {
            mu = setup.dynamics.decay[i] * mu + setup.dynamics.drift[i];
            variance = setup.dynamics.decay[i] * setup.dynamics.decay[i] * variance +
                       setup.dynamics.sd[i] * setup.dynamics.sd[i];
            mean[i] = mu;
            sd[i] = std::sqrt(variance);
        }
        for (std::size_t k = 0; k < K; ++k)
        {
            const xva::ProgramTrade &trade = f.program.trades[k];
            if (trade.expiry < 0)
                continue;
            const std::size_t e = static_cast<std::size_t>(trade.expiry);
            const xva::ProgramDate &date = f.program.date_records[static_cast<std::size_t>(trade.date_begin) + e];
            Real slope = 0.0;
            for (int j = date.exp_begin; j < date.exp_end; ++j)
            {
                const auto &b = setup.exps[static_cast<std::size_t>(j)];
                slope -= b.G * b.amount * std::exp(-b.G * mean[e]);
            }
            f.widths[k] = inputs.exercise_smoothing * std::abs(slope) * sd[e];
        }
        for (Callable &c : f.callables)
        {
            const xva::ProgramTrade &trade = f.program.trades[c.trade];
            const xva::ProgramView view = setup.view(f.program);
            std::vector<Real> state(f.times.size());
            for (std::size_t k = 0; k < c.widths.size(); ++k)
            {
                const xva::ProgramExercise &e =
                    f.program.exercises[static_cast<std::size_t>(trade.exercise_begin) + k];
                const std::size_t i = static_cast<std::size_t>(e.date);
                const xva::ProgramTrade &entered = f.program.entered[static_cast<std::size_t>(e.entered)];
                const auto gain = [&](Real x)
                {
                    state[i] = x;
                    return xva::program_linear_value(view, entered, e.date, state.data()) -
                           std::max(c.fit.value(i, &x, c.slopes.beta.data()), 0.0);
                };
                c.widths[k] = ramp_width(gain, mean[i], sd[i], inputs.exercise_smoothing);
            }
        }
    }

    XvaValues HullWhiteExposureEngine::xva_values(ExposureSimulationSettings settings,
                                                  const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        const auto started = std::chrono::steady_clock::now();
        prepare_risk_run(settings, inputs, run, false, pool);
        const double prepared = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        solve(run.fixed, run.params, settings, inputs, 0, settings.paths, pool);
        const Fixed &f = run.fixed;
        Setup<Real> setup;
        build(f, run.params, setup);

        XvaValues result = xva_values_over_batches(
            settings.paths, pool, [&f]
            { return Workspace<Real>(f); },
            [&](Workspace<Real> &ws, std::size_t path, std::array<Real, kXvaOutputs> &out)
            { evaluate_path(f, setup, path, ws, out); });
        result.smoothing_widths = f.all_widths();
        result.regressions = run.kept;
        result.fit_seconds = run.fit_seconds;
        result.replay_seconds = f.callables.empty() ? 0.0 : prepared - run.fit_seconds;
        return result;
    }

    XvaRisks HullWhiteExposureEngine::xva_risks(ExposureSimulationSettings settings,
                                                const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        const auto started = std::chrono::steady_clock::now();
        prepare_risk_run(settings, inputs, run, inputs.move_regressions, pool);
        const double prepared = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        solve(run.fixed, run.params, settings, inputs, 0, settings.paths, pool);
        const Fixed &f = run.fixed;
        const auto adjoint = [&](std::size_t paths)
        {
            return xva_risks_over_batches<Params<Number>, Setup<Number>>(
                paths, pool, run.params.all(),
                [&](Params<Number> &q, Setup<Number> &setup)
                {
                    // The inputs are the leaves, in the order of Params::all();
                    // the set-up is recorded once, before the mark.
                    q = run.params.as<Number>();
                    build(f, q, setup);
                    return std::make_unique<Workspace<Number>>(f);
                },
                [&f](const Setup<Number> &setup, std::size_t path, Workspace<Number> &ws,
                     std::array<Number, kXvaOutputs> &out)
                { evaluate_path(f, setup, path, ws, out); },
                [&f](const Setup<Number> &setup, std::size_t output, Real *risks)
                {
                    for (std::size_t c = 0; c < f.callables.size(); ++c)
                        f.callables[c].slopes.chain([&](std::size_t j)
                                                    { return const_cast<Number &>(setup.fitted[c][j]).adjoint(output); },
                                                    risks);
                },
                f.adjustments.outputs());
        };
        XvaRisks result = adjoint(settings.paths);
        result.smoothing_widths = f.all_widths();
        result.regressions = run.kept;
        result.fit_seconds = run.fit_seconds;
        result.replay_seconds = f.callables.empty() ? 0.0 : prepared - run.fit_seconds;
        result.factors = run.factors;
        result.tenors = run.tenors;
        result.labels = run.labels;
        add_noise_of_solving(
            run.fixed.adjustments, result,
            [&](std::size_t first, std::size_t count)
            { solve(run.fixed, run.params, settings, inputs, first, count, pool); }, adjoint);
        return result;
    }

} // namespace quantModeling
