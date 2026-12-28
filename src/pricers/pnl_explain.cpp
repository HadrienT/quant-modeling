#include "quantModeling/pricers/pnl_explain.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <type_traits>
#include <utility>
#include <variant>

namespace quantModeling::book
{
    namespace
    {
        // Steps of the central differences for what value_book does not return:
        // vanna, volga and the two rate sensitivities.
        constexpr Real kSpotStep = 0.005; // relative
        constexpr Real kVolStep = 0.005;
        constexpr Real kRateStep = 1e-4;
        // Two instants closer than this are the same (a second is 3e-8 year).
        constexpr Time kSameInstant = 1e-7;
        // Below this distance to value_book's vol floor there is no room for a
        // step down.
        constexpr Real kLeastVolStep = 1e-4;

        [[noreturn]] void fail(const std::string &what)
        {
            throw InvalidInput("explain_pnl: " + what);
        }

        Request without_shocks(const Request &r, const Settings &settings)
        {
            Request out = r;
            out.grid_spot_shocks.clear();
            out.grid_vol_shocks.clear();
            out.scenarios.clear();
            out.settings = settings;
            return out;
        }

        void check_same_position(const Position &a, const Position &b, Time elapsed)
        {
            const std::string who = "position " + a.key + ": ";
            if (a.underlying != b.underlying || a.kind != b.kind || a.quantity != b.quantity ||
                a.multiplier != b.multiplier ||
                (a.kind == PositionKind::Option &&
                 (a.is_call != b.is_call || a.strike != b.strike || a.american != b.american)))
                fail(who + "it is not the same contract and quantity on the two dates (the book is held still)");
            if (!(b.expiry > 0.0))
                fail(who + "it expires by the close: explain its settlement apart");
            if (std::abs(a.expiry - elapsed - b.expiry) > kSameInstant)
                fail(who + "its times to expiry on the two dates do not differ by the time elapsed");
        }

        const VolFactors &factors_of(const std::map<std::string, VolFactors> &by_key, const std::string &key,
                                     const char *date)
        {
            const auto it = by_key.find(key);
            if (it == by_key.end())
                fail("underlying " + key + " has options and no vol factors at the " + date);
            std::visit([](const auto &c)
                       { c.check(); },
                       it->second);
            return it->second;
        }

        /// The move of the vol at one strike, as the factors see it.
        struct VolMove
        {
            Real roll = 0.0; ///< the strike sliding along the open's smile
            Real level = 0.0, skew = 0.0, curvature = 0.0;
        };

        /// Between moneyness x0 at expiry t0, on the open's surface, and x1 at
        /// t1 on the close's.
        VolMove vol_move(const SmileFactorCurve &open, const SmileFactorCurve &close, Real x0, Time t0, Real x1, Time t1)
        {
            const SmileFactors before = open.at(t0); // the open's factors, the open's expiry
            const SmileFactors rolled = open.at(t1); // the open's factors, the close's expiry
            const SmileFactors after = close.at(t1);
            return {rolled.vol(x1) - before.vol(x0), after.level - rolled.level, (after.skew - rolled.skew) * x1,
                    (after.curvature - rolled.curvature) * x1 * x1};
        }

        VolMove vol_move(const SmileNodeCurve &open, const SmileNodeCurve &close, Real x0, Time t0, Real x1, Time t1)
        {
            const SmileNodes before = open.at(t0), rolled = open.at(t1), after = close.at(t1);
            const Real move = after.vol(x1) - rolled.vol(x1), level = after.vol(0.0) - rolled.vol(0.0),
                       skew = (after.slope(0.0) - rolled.slope(0.0)) * x1;
            return {rolled.vol(x1) - before.vol(x0), level, skew, move - level - skew};
        }

        VolMove vol_move(const VolFactors &open, const VolFactors &close, const std::string &underlying, Real x0,
                         Time t0, Real x1, Time t1)
        {
            if (open.index() != close.index())
                fail("underlying " + underlying + ": the vol factors must be of the same kind on the two dates");
            return std::visit(
                [&](const auto &c0)
                {
                    const auto &c1 = std::get<std::decay_t<decltype(c0)>>(close);
                    if (c0.expiries != c1.expiries)
                        fail("underlying " + underlying +
                             ": the vol factors must be on the same pillars on the two dates");
                    if constexpr (std::is_same_v<std::decay_t<decltype(c0)>, SmileNodeCurve>)
                        if (!(c0.grid == c1.grid))
                            fail("underlying " + underlying +
                                 ": the vol factors must be on the same nodes on the two dates");
                    return vol_move(c0, c1, x0, t0, x1, t1);
                },
                open);
        }

        /// The dividends of the open that went ex by the close.
        Real dividends_paid(const Underlying &u, Time elapsed)
        {
            Real paid = 0.0;
            for (const CashDividend &d : u.dividends)
                if (d.time > 0.0 && d.time <= elapsed)
                    paid += d.amount;
            return paid;
        }

        /// The open's schedule as the close knows it: what was paid by then, and
        /// the close's own dividends on the open's clock. The same as the open's
        /// when nothing was announced or revised in between.
        std::vector<CashDividend> known_at_close(const Underlying &open, const Underlying &close, Time elapsed)
        {
            std::vector<CashDividend> out;
            for (const CashDividend &d : open.dividends)
                if (d.time <= elapsed)
                    out.push_back(d);
            for (const CashDividend &d : close.dividends)
                if (d.time > 0.0)
                    out.push_back({d.time + elapsed, d.amount});
            return out;
        }

        bool same_schedule(const std::vector<CashDividend> &a, const std::vector<CashDividend> &b)
        {
            if (a.size() != b.size())
                return false;
            for (std::size_t i = 0; i < a.size(); ++i)
                if (std::abs(a[i].time - b[i].time) > kSameInstant || a[i].amount != b[i].amount)
                    return false;
            return true;
        }

        /// The dollar sensitivities of a position at the open, per unit of
        /// each variable (a vol or a rate of 1, a year).
        struct Sensitivities
        {
            Real theta = 0.0, delta = 0.0, gamma = 0.0;
            Real vega = 0.0, vanna = 0.0, volga = 0.0;
            Real rho = 0.0, dividend_rho = 0.0;
            /// The change of value, at the open, of a revised dividend schedule.
            Real revised_dividends = 0.0;

            Real vol_terms(Real dS, Real dvol) const
            {
                return dvol * (vega + vanna * dS + 0.5 * volga * dvol);
            }
        };

        /// The scenarios the open is valued under.
        enum Shock : std::size_t
        {
            UpUp,
            UpDown,
            DownUp,
            DownDown,
            VolUp,
            VolDown
        };

        /// `base` is the open valued with the six shocks as its scenarios.
        std::vector<Sensitivities> sensitivities(const Request &open, const Result &base,
                                                 const std::map<std::string, const Underlying *> &open_market,
                                                 const std::map<std::string, const Underlying *> &close_market,
                                                 Time elapsed)
        {
            const std::size_t n = open.positions.size();
            // The vols are fixed at what the marks imply: a bumped rate must
            // not be absorbed by a new implied vol.
            Request fixed = open;
            fixed.scenarios.clear();
            for (std::size_t i = 0; i < n; ++i)
                if (fixed.positions[i].kind == PositionKind::Option)
                {
                    fixed.positions[i].mark.reset();
                    fixed.positions[i].vol = base.positions[i].implied_vol;
                }
            const auto bumped = [&](Real rate, Real dividend)
            {
                Request r = fixed;
                for (Underlying &u : r.underlyings)
                {
                    u.rate += rate;
                    for (Real &z : u.zero_rates)
                        z += rate;
                    u.dividend_yield += dividend;
                }
                return value_book(r);
            };
            const Result rate_up = bumped(kRateStep, 0.0), rate_down = bumped(-kRateStep, 0.0);
            const Result div_up = bumped(0.0, kRateStep), div_down = bumped(0.0, -kRateStep);

            std::vector<Sensitivities> out(n);
            Request revised = fixed;
            bool any_revised = false;
            for (Underlying &u : revised.underlyings)
            {
                const auto it = close_market.find(u.key);
                if (it == close_market.end())
                    continue; // no position on it, or value_book would have refused
                std::vector<CashDividend> known = known_at_close(u, *it->second, elapsed);
                if (same_schedule(u.dividends, known))
                    continue;
                u.dividends = std::move(known);
                any_revised = true;
            }
            if (any_revised)
            {
                const Result before = value_book(fixed), after = value_book(revised);
                for (std::size_t i = 0; i < n; ++i)
                    out[i].revised_dividends = (after.positions[i].price - before.positions[i].price) *
                                               open.positions[i].quantity * open.positions[i].multiplier;
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                const PositionResult &p = base.positions[i];
                const Real units = open.positions[i].quantity * open.positions[i].multiplier;
                Sensitivities &s = out[i];
                s.theta = p.theta * 365.0 * units;
                s.delta = p.delta * units;
                s.gamma = p.gamma * units;
                s.rho = (rate_up.positions[i].price - rate_down.positions[i].price) / (2.0 * kRateStep) * units;
                s.dividend_rho = (div_up.positions[i].price - div_down.positions[i].price) / (2.0 * kRateStep) * units;
                if (open.positions[i].kind == PositionKind::Future)
                    continue;
                const std::vector<Real> &v = p.scenario_prices;
                // value_book floors a shocked vol: near the floor the step
                // down is shorter.
                const Real up = kVolStep, down = p.implied_vol - std::max(p.implied_vol - kVolStep, kMinVol);
                // At the floor the mark is the exercise value (a deep American
                // put): the position has no vol sensitivity.
                if (down < kLeastVolStep)
                    continue;
                const Real dS = 2.0 * kSpotStep * open_market.at(p.underlying)->spot;
                s.vega = p.vega * 100.0 * units;
                s.vanna = ((v[UpUp] - v[UpDown]) - (v[DownUp] - v[DownDown])) / (dS * (up + down)) * units;
                s.volga = 2.0 * ((v[VolUp] - p.price) / up - (p.price - v[VolDown]) / down) / (up + down) * units;
            }
            return out;
        }

        void add(PnlExplain &into, const PnlExplain &p)
        {
            into.value_open += p.value_open;
            into.value_close += p.value_close;
            into.actual += p.actual;
            into.terms += p.terms;
            into.unexplained_marks += p.unexplained_marks;
        }

        void finish(PnlExplain &p)
        {
            p.explained = p.terms.total();
            p.unexplained = p.actual - p.explained;
        }
    } // namespace

    Real PnlTerms::total() const
    {
        return theta + delta + gamma + vega_roll + vega_level + vega_skew + vega_curvature + vanna + volga + rate +
               dividend;
    }

    PnlTerms &PnlTerms::operator+=(const PnlTerms &o)
    {
        theta += o.theta;
        delta += o.delta;
        gamma += o.gamma;
        vega_roll += o.vega_roll;
        vega_level += o.vega_level;
        vega_skew += o.vega_skew;
        vega_curvature += o.vega_curvature;
        vanna += o.vanna;
        volga += o.volga;
        rate += o.rate;
        dividend += o.dividend;
        return *this;
    }

    ExplainResult explain_pnl(const ExplainRequest &request)
    {
        if (!(request.elapsed > 0.0) || !std::isfinite(request.elapsed))
            fail("the close must come after the open");

        // The close, its positions put in the open's order.
        Request open = without_shocks(request.open, request.open.settings);
        Request close = without_shocks(request.close, request.open.settings);
        const std::size_t n = open.positions.size();
        {
            std::map<std::string, const Position *> by_key;
            for (const Position &p : close.positions)
                if (!by_key.emplace(p.key, &p).second)
                    fail("position " + p.key + " is given twice at the close");
            if (by_key.size() != n)
                fail("the two dates do not hold the same number of positions");
            std::vector<Position> ordered;
            for (const Position &p : open.positions)
            {
                const auto it = by_key.find(p.key);
                if (it == by_key.end())
                    fail("position " + p.key + " is missing at the close");
                check_same_position(p, *it->second, request.elapsed);
                ordered.push_back(*it->second);
            }
            close.positions = std::move(ordered);
        }

        // In the order of the enum Shock.
        const auto shock = [](const char *name, Real spot, Real vol)
        {
            Scenario s;
            s.name = name;
            s.spot_shock = spot;
            s.vol_shock = vol;
            return s;
        };
        open.scenarios = {shock("up_up", kSpotStep, kVolStep), shock("up_down", kSpotStep, -kVolStep),
                          shock("down_up", -kSpotStep, kVolStep), shock("down_down", -kSpotStep, -kVolStep),
                          shock("vol_up", 0.0, kVolStep), shock("vol_down", 0.0, -kVolStep)};
        const Result at_open = value_book(open);
        const Result at_close = value_book(close);

        std::map<std::string, const Underlying *> open_market, close_market;
        for (const Underlying &u : open.underlyings)
            open_market[u.key] = &u;
        for (const Underlying &u : close.underlyings)
            close_market[u.key] = &u;
        const std::vector<Sensitivities> sens = sensitivities(open, at_open, open_market, close_market, request.elapsed);

        std::map<std::string, UnderlyingExplain> per;
        ExplainResult out;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Position &p = open.positions[i];
            const Underlying &u0 = *open_market.at(p.underlying), &u1 = *close_market.at(p.underlying);
            const PositionResult &r0 = at_open.positions[i], &r1 = at_close.positions[i];
            const Sensitivities &s = sens[i];

            UnderlyingExplain &sum = per[p.underlying];
            sum.key = p.underlying;
            sum.spot_move = u1.spot - u0.spot;
            sum.dividends_paid = dividends_paid(u0, request.elapsed);
            const Real dS = sum.spot_move + sum.dividends_paid;

            PositionExplain e;
            e.key = p.key;
            e.underlying = p.underlying;
            e.pnl.value_open = r0.dollars.value;
            e.pnl.value_close = r1.dollars.value;
            e.pnl.actual = (r1.price - r0.price) * p.quantity * p.multiplier;
            PnlTerms &t = e.pnl.terms;
            t.theta = s.theta * request.elapsed;
            t.delta = s.delta * dS;
            t.gamma = 0.5 * s.gamma * dS * dS;
            t.rate = s.rho * (r1.rate - r0.rate);
            t.dividend = s.dividend_rho * (u1.dividend_yield - u0.dividend_yield) + s.revised_dividends;
            if (p.kind == PositionKind::Option)
            {
                const VolFactors &c0 = factors_of(request.open_factors, p.underlying, "open");
                const VolFactors &c1 = factors_of(request.close_factors, p.underlying, "close");
                const Real x0 = smile_moneyness(p.strike, r0.forward, r0.time_to_expiry);
                const Real x1 = smile_moneyness(p.strike, r1.forward, r1.time_to_expiry);
                const auto [roll, level, skew, curvature] =
                    vol_move(c0, c1, p.underlying, x0, r0.time_to_expiry, x1, r1.time_to_expiry);
                const Real move = roll + level + skew + curvature;
                t.vega_roll = s.vega * roll;
                t.vega_level = s.vega * level;
                t.vega_skew = s.vega * skew;
                t.vega_curvature = s.vega * curvature;
                t.vanna = s.vanna * dS * move;
                t.volga = 0.5 * s.volga * move * move;
                e.vol_open = r0.implied_vol;
                e.vol_close = r1.implied_vol;
                e.factor_vol_move = move;
                e.pnl.unexplained_marks = s.vol_terms(dS, e.vol_close - e.vol_open) - s.vol_terms(dS, move);
            }
            finish(e.pnl);
            add(sum.pnl, e.pnl);
            out.positions.push_back(std::move(e));
        }
        for (auto &[key, sum] : per)
        {
            finish(sum.pnl);
            add(out.total, sum.pnl);
            out.underlyings.push_back(sum);
        }
        finish(out.total);
        return out;
    }
} // namespace quantModeling::book
