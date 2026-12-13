#include "quantModeling/pricers/book_valuation.hpp"

#include "quantModeling/core/date.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <exception>
#include <thread>
#include <utility>

namespace quantModeling::book
{
    namespace
    {
        [[noreturn]] void fail(const std::string &what)
        {
            throw InvalidInput("value_book: " + what);
        }

        Real interp_linear(const std::vector<Time> &xs, const std::vector<Real> &ys, Real x)
        {
            if (x <= xs.front())
                return ys.front();
            if (x >= xs.back())
                return ys.back();
            const auto it = std::upper_bound(xs.begin(), xs.end(), x);
            const std::size_t i = static_cast<std::size_t>(it - xs.begin());
            const Real w = (x - xs[i - 1]) / (xs[i] - xs[i - 1]);
            return ys[i - 1] + w * (ys[i] - ys[i - 1]);
        }

        Real zero_rate(const Underlying &u, Time t)
        {
            return u.rate_times.empty() ? u.rate : interp_linear(u.rate_times, u.zero_rates, t);
        }

        /// The surface's implied vol at (K, t): linear in K on each expiry,
        /// flat beyond; linear in total variance between expiries, flat vol
        /// before the first and after the last.
        Real surface_vol(const Underlying &u, Real K, Time t)
        {
            const std::size_t nk = u.vol_strikes.size();
            const auto slice = [&](std::size_t e)
            {
                const std::vector<Real> row(u.vols.begin() + static_cast<std::ptrdiff_t>(e * nk),
                                            u.vols.begin() + static_cast<std::ptrdiff_t>((e + 1) * nk));
                return interp_linear(u.vol_strikes, row, K);
            };
            const auto &te = u.vol_expiries;
            if (t <= te.front())
                return slice(0);
            if (t >= te.back())
                return slice(te.size() - 1);
            const auto it = std::upper_bound(te.begin(), te.end(), t);
            const std::size_t e = static_cast<std::size_t>(it - te.begin());
            const Real s0 = slice(e - 1), s1 = slice(e);
            const Real w0 = s0 * s0 * te[e - 1], w1 = s1 * s1 * te[e];
            const Real w = w0 + (t - te[e - 1]) / (te[e] - te[e - 1]) * (w1 - w0);
            return std::sqrt(std::max(w, Real(0.0)) / t);
        }

        void check_underlying(const Underlying &u)
        {
            const std::string who = "underlying " + u.key + ": ";
            if (!(u.spot > 0.0) || !std::isfinite(u.spot))
                fail(who + "the spot must be finite and > 0");
            if (u.rate_times.size() != u.zero_rates.size())
                fail(who + "one zero rate per rate time");
            for (std::size_t i = 0; i < u.rate_times.size(); ++i)
                if (!(u.rate_times[i] > (i ? u.rate_times[i - 1] : 0.0)) || !std::isfinite(u.zero_rates[i]))
                    fail(who + "rate times must be > 0 and increasing, the zero rates finite");
            if (!std::isfinite(u.rate) || !std::isfinite(u.dividend_yield))
                fail(who + "the rate and the dividend yield must be finite");
            for (std::size_t i = 0; i < u.dividends.size(); ++i)
                if (!(u.dividends[i].amount >= 0.0) || !std::isfinite(u.dividends[i].time) ||
                    (i > 0 && !(u.dividends[i].time > u.dividends[i - 1].time)))
                    fail(who + "dividends must have amounts >= 0 and increasing times");
            if (!u.vols.empty() || !u.vol_expiries.empty() || !u.vol_strikes.empty())
            {
                if (u.vol_expiries.empty() || u.vol_strikes.empty() ||
                    u.vols.size() != u.vol_expiries.size() * u.vol_strikes.size())
                    fail(who + "the vol surface must be expiries x strikes");
                for (std::size_t i = 0; i < u.vol_expiries.size(); ++i)
                    if (!(u.vol_expiries[i] > (i ? u.vol_expiries[i - 1] : 0.0)))
                        fail(who + "surface expiries must be > 0 and increasing");
                for (std::size_t i = 1; i < u.vol_strikes.size(); ++i)
                    if (!(u.vol_strikes[i] > u.vol_strikes[i - 1]))
                        fail(who + "surface strikes must be increasing");
                for (Real v : u.vols)
                    if (!(v > 0.0) || !std::isfinite(v))
                        fail(who + "surface vols must be finite and > 0");
            }
            else if (!(u.vol >= 0.0) || !std::isfinite(u.vol))
                fail(who + "the flat vol must be finite and >= 0");
        }

        /// What one valuation of a position returns, per unit.
        struct Valued
        {
            Real price = 0.0, delta = 0.0, gamma = 0.0, vega = 0.0, theta = 0.0; // vega per unit vol, theta per year
            std::optional<Real> bias;
            std::string diagnostics;
        };

        /// One position's pricer, fixed at the valuation's inputs; the spot and
        /// the vol are the arguments, so that the grid and the implied-vol
        /// search reuse it.
        class PositionPricer
        {
          public:
            PositionPricer(const Position &p, const Underlying &u, const Settings &s)
                : p_(p), u_(u), s_(s)
            {
                T_ = p.expiry;
                r_ = zero_rate(u, T_);
                q_ = u.dividend_yield;
                for (const CashDividend &d : u.dividends)
                    if (d.time > 0.0 && d.time < T_ && d.amount > 0.0)
                    {
                        div_t_.push_back(d.time);
                        div_d_.push_back(d.amount);
                    }
                if (p.kind == PositionKind::Future)
                    method_ = "forward";
                else if (!div_t_.empty())
                    method_ = "pde_cash_dividends";
                else
                    method_ = p.american ? "american_alo" : "black_scholes_analytic";
            }

            const std::string &method() const { return method_; }
            Real rate() const { return r_; }

            Real forward(Real S) const
            {
                if (div_t_.empty())
                    return S * std::exp((r_ - q_) * T_);
                return cash_dividend_forward_curve(S, r_, q_, div_t_, div_d_, T_).forward(T_);
            }

            Valued value(Real S, Real vol, bool greeks) const
            {
                Valued v;
                if (p_.kind == PositionKind::Future)
                {
                    // A future under deterministic rates is the forward:
                    // F = e^{mu T} (S - sum D_i e^{-mu t_i}), mu = r - q.
                    const Real mu = r_ - q_;
                    v.price = forward(S);
                    v.delta = std::exp(mu * T_);
                    v.theta = -mu * S * std::exp(mu * T_); // dividend dates fixed in calendar time
                    v.diagnostics = "cost-of-carry forward";
                    return v;
                }
                PricingResult res;
                if (method_ == "pde_cash_dividends")
                {
                    PdeLocalVolInput in;
                    in.spot = S;
                    in.rate = r_;
                    in.dividend = q_;
                    in.vol = vol;
                    in.is_call = p_.is_call;
                    in.strike = p_.strike;
                    in.maturity = T_;
                    in.exercise = p_.american ? "american" : "european";
                    in.space_steps = s_.pde_space_steps;
                    in.time_steps = s_.pde_time_steps;
                    in.compute_greeks = greeks;
                    in.cash_dividend_times = div_t_;
                    in.cash_dividend_amounts = div_d_;
                    res = price_pde_local_vol(in);
                    v.bias = res.discretisation_bias;
                }
                else if (p_.american)
                {
                    AmericanVanillaBSInput in{S, p_.strike, T_, r_, q_, vol, p_.is_call};
                    res = default_registry().price({InstrumentKind::EquityAmericanVanillaOption,
                                                    ModelKind::BlackScholes, EngineKind::Analytic, PricingInput{in}});
                }
                else
                {
                    VanillaBSInput in{S, p_.strike, T_, r_, q_, vol, p_.is_call};
                    res = default_registry().price({InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes,
                                                    EngineKind::Analytic, PricingInput{in}});
                }
                v.price = res.npv;
                if (!std::isfinite(v.price))
                    fail("position " + p_.key + ": the pricer returned a non-finite price (" + res.diagnostics + ")");
                v.delta = res.greeks.delta.value_or(0.0);
                v.gamma = res.greeks.gamma.value_or(0.0);
                v.vega = res.greeks.vega.value_or(0.0);
                v.theta = res.greeks.theta.value_or(0.0);
                v.diagnostics = res.diagnostics;
                return v;
            }

            /// The vol that reprices `mark` (Brent on [kMinVol, 5]).
            Real implied_vol(Real mark) const
            {
                const Real S = u_.spot;
                const auto f = [&](Real vol)
                { return value(S, vol, false).price - mark; };
                Real a = kMinVol, b = 5.0;
                Real fa = f(a), fb = f(b);
                const Real tol = 1e-12 * std::max(Real(1.0), std::abs(mark));
                if (std::abs(fa) <= tol)
                    return a;
                if (fa > 0.0 || fb < 0.0)
                {
                    char buf[160];
                    std::snprintf(buf, sizeof buf, "position %s: the mark %.10g is outside the model's range [%.10g, %.10g]",
                                  p_.key.c_str(), mark, fa + mark, fb + mark);
                    fail(buf);
                }
                // Brent (1973), as in Numerical Recipes' zbrent.
                Real c = b, fc = fb, d = b - a, e = d;
                for (int it = 0; it < 200; ++it)
                {
                    if ((fb > 0.0 && fc > 0.0) || (fb < 0.0 && fc < 0.0))
                    {
                        c = a;
                        fc = fa;
                        e = d = b - a;
                    }
                    if (std::abs(fc) < std::abs(fb))
                    {
                        a = b;
                        b = c;
                        c = a;
                        fa = fb;
                        fb = fc;
                        fc = fa;
                    }
                    const Real tol1 = 2.0 * 1e-16 * std::abs(b) + 0.5e-13;
                    const Real xm = 0.5 * (c - b);
                    if (std::abs(xm) <= tol1 || std::abs(fb) <= tol)
                        return b;
                    if (std::abs(e) >= tol1 && std::abs(fa) > std::abs(fb))
                    {
                        const Real s = fb / fa;
                        Real pp, qq;
                        if (a == c)
                        {
                            pp = 2.0 * xm * s;
                            qq = 1.0 - s;
                        }
                        else
                        {
                            const Real q0 = fa / fc, r0 = fb / fc;
                            pp = s * (2.0 * xm * q0 * (q0 - r0) - (b - a) * (r0 - 1.0));
                            qq = (q0 - 1.0) * (r0 - 1.0) * (s - 1.0);
                        }
                        if (pp > 0.0)
                            qq = -qq;
                        pp = std::abs(pp);
                        if (2.0 * pp < std::min(3.0 * xm * qq - std::abs(tol1 * qq), std::abs(e * qq)))
                        {
                            e = d;
                            d = pp / qq;
                        }
                        else
                        {
                            d = xm;
                            e = d;
                        }
                    }
                    else
                    {
                        d = xm;
                        e = d;
                    }
                    a = b;
                    fa = fb;
                    b += std::abs(d) > tol1 ? d : (xm > 0.0 ? tol1 : -tol1);
                    fb = f(b);
                }
                fail("position " + p_.key + ": the implied vol search did not converge");
            }

          private:
            const Position &p_;
            const Underlying &u_;
            const Settings &s_;
            Time T_ = 0.0;
            Real r_ = 0.0, q_ = 0.0;
            std::vector<Time> div_t_;
            std::vector<Real> div_d_;
            std::string method_;
        };

        Real shock_of(const std::map<std::string, Real> &by_underlying, const std::string &key, Real common)
        {
            const auto it = by_underlying.find(key);
            return it == by_underlying.end() ? common : it->second;
        }

        DollarRisk dollars_of(const PositionResult &r, Real S, Real units)
        {
            DollarRisk d;
            d.value = r.price * units;
            d.delta_shares = r.delta * units;
            d.delta_dollars = d.delta_shares * S;
            d.gamma_shares_1pct = r.gamma * units * 0.01 * S;
            d.gamma_dollars_1pct = d.gamma_shares_1pct * S;
            d.vega_dollars = r.vega * units;
            d.theta_dollars = r.theta * units;
            return d;
        }

        void add(DollarRisk &into, const DollarRisk &d)
        {
            into.value += d.value;
            into.delta_shares += d.delta_shares;
            into.delta_dollars += d.delta_dollars;
            into.gamma_shares_1pct += d.gamma_shares_1pct;
            into.gamma_dollars_1pct += d.gamma_dollars_1pct;
            into.vega_dollars += d.vega_dollars;
            into.theta_dollars += d.theta_dollars;
        }

        void add(std::vector<Real> &into, const std::vector<Real> &v)
        {
            for (std::size_t i = 0; i < v.size(); ++i)
                into[i] += v[i];
        }

        PositionResult value_position(const Request &req, const Position &p, const Underlying &u)
        {
            const std::string who = "position " + p.key + ": ";
            if (!(p.expiry > 0.0) || !std::isfinite(p.expiry))
                fail(who + "has expired (time to expiry must be > 0)");
            if (!std::isfinite(p.quantity) || !(p.multiplier > 0.0) || !std::isfinite(p.multiplier))
                fail(who + "the quantity must be finite and the multiplier > 0");
            if (p.kind == PositionKind::Option && (!(p.strike > 0.0) || !std::isfinite(p.strike)))
                fail(who + "the strike must be finite and > 0");

            const PositionPricer pricer(p, u, req.settings);
            PositionResult r;
            r.key = p.key;
            r.underlying = p.underlying;
            r.method = pricer.method();
            r.time_to_expiry = p.expiry;
            r.rate = pricer.rate();
            r.forward = pricer.forward(u.spot);

            Real vol = 0.0;
            if (p.kind == PositionKind::Future)
                r.vol_source = "none";
            else if (p.vol)
            {
                vol = *p.vol;
                r.vol_source = "given";
            }
            else if (p.mark)
            {
                if (!(*p.mark > 0.0) || !std::isfinite(*p.mark))
                    fail(who + "the mark must be finite and > 0");
                vol = pricer.implied_vol(*p.mark);
                r.vol_source = "mark";
            }
            else if (!u.vols.empty())
            {
                vol = surface_vol(u, p.strike, p.expiry);
                r.vol_source = "surface";
            }
            else if (u.vol > 0.0)
            {
                vol = u.vol;
                r.vol_source = "flat";
            }
            else
                fail(who + "no vol: give a mark, a vol, or a surface or flat vol for " + u.key);
            if (p.kind == PositionKind::Option && (!(vol >= kMinVol) || !std::isfinite(vol)))
                fail(who + "the vol must be finite and >= kMinVol (0.001)");

            const Valued base = pricer.value(u.spot, vol, true);
            r.price = base.price;
            r.implied_vol = vol;
            r.delta = base.delta;
            r.gamma = base.gamma;
            r.vega = base.vega * 0.01;
            r.theta = base.theta / 365.0;
            r.discretisation_bias = base.bias;
            r.diagnostics = base.diagnostics;
            const Real units = p.quantity * p.multiplier;
            r.dollars = dollars_of(r, u.spot, units);

            const auto reprice = [&](Real ds, Real dv)
            {
                const Real S = u.spot * (1.0 + ds);
                if (!(S > 0.0))
                    fail(who + "a spot shock takes the spot to <= 0");
                return pricer.value(S, std::max(vol + dv, kMinVol), false).price;
            };
            for (Real ds : req.grid_spot_shocks)
                for (Real dv : req.grid_vol_shocks)
                {
                    const Real v = reprice(ds, dv);
                    r.grid_prices.push_back(v);
                    r.grid_pnl.push_back((v - r.price) * units);
                }
            for (const Scenario &sc : req.scenarios)
            {
                const Real v = reprice(shock_of(sc.spot_shocks, u.key, sc.spot_shock),
                                       shock_of(sc.vol_shocks, u.key, sc.vol_shock));
                r.scenario_prices.push_back(v);
                r.scenario_pnl.push_back((v - r.price) * units);
            }
            return r;
        }

        // ── canonical JSON ───────────────────────────────────────────────
        void put_num(std::string &out, Real x)
        {
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.17g", x);
            out += buf;
        }
        void put_str(std::string &out, const std::string &s)
        {
            out += '"';
            for (char c : s)
            {
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                    out += c;
                }
                else if (static_cast<unsigned char>(c) < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buf;
                }
                else
                    out += c;
            }
            out += '"';
        }
        void put_nums(std::string &out, const std::vector<Real> &v)
        {
            out += '[';
            for (std::size_t i = 0; i < v.size(); ++i)
            {
                if (i)
                    out += ',';
                put_num(out, v[i]);
            }
            out += ']';
        }
        void put_map(std::string &out, const std::map<std::string, Real> &m)
        {
            out += '{';
            bool first = true;
            for (const auto &[k, v] : m)
            {
                if (!first)
                    out += ',';
                first = false;
                put_str(out, k);
                out += ':';
                put_num(out, v);
            }
            out += '}';
        }
    } // namespace

    Result value_book(const Request &req)
    {
        std::map<std::string, std::size_t> by_key;
        for (std::size_t i = 0; i < req.underlyings.size(); ++i)
        {
            check_underlying(req.underlyings[i]);
            if (!by_key.emplace(req.underlyings[i].key, i).second)
                fail("underlying " + req.underlyings[i].key + " is given twice");
        }
        {
            std::map<std::string, int> seen;
            for (const Position &p : req.positions)
            {
                if (++seen[p.key] > 1)
                    fail("position " + p.key + " is given twice");
                if (!by_key.count(p.underlying))
                    fail("position " + p.key + ": no market for its underlying " + p.underlying);
            }
            std::map<std::string, int> names;
            for (const Scenario &s : req.scenarios)
                if (++names[s.name] > 1)
                    fail("scenario " + s.name + " is given twice");
        }
        if (req.settings.pde_space_steps < 16 || req.settings.pde_time_steps < 4)
            fail("needs pde_space_steps >= 16 and pde_time_steps >= 4");

        // Each position on its own, in any thread; the sums below in order.
        const std::size_t n = req.positions.size();
        Result out;
        out.positions.resize(n);
        std::vector<std::exception_ptr> errors(n);
        std::atomic<std::size_t> next{0};
        const auto work = [&]
        {
            for (std::size_t i = next++; i < n; i = next++)
            {
                try
                {
                    const Position &p = req.positions[i];
                    out.positions[i] = value_position(req, p, req.underlyings[by_key.at(p.underlying)]);
                }
                catch (...)
                {
                    errors[i] = std::current_exception();
                }
            }
        };
        const std::size_t threads =
            std::min<std::size_t>(static_cast<std::size_t>(std::max(1, req.settings.threads)), std::max<std::size_t>(n, 1));
        if (threads <= 1)
            work();
        else
        {
            std::vector<std::thread> pool;
            pool.reserve(threads);
            for (std::size_t t = 0; t < threads; ++t)
                pool.emplace_back(work);
            for (std::thread &t : pool)
                t.join();
        }
        for (const std::exception_ptr &e : errors) // the first failure in the book's order
            if (e)
                std::rethrow_exception(e);

        const std::size_t ng = req.grid_spot_shocks.size() * req.grid_vol_shocks.size();
        const std::size_t ns = req.scenarios.size();
        const auto empty = [&](const std::string &key, Real spot)
        {
            AggregateResult a;
            a.key = key;
            a.spot = spot;
            a.grid_pnl.assign(ng, 0.0);
            a.scenario_pnl.assign(ns, 0.0);
            return a;
        };
        std::map<std::string, AggregateResult> per;
        for (const auto &[key, i] : by_key)
            per.emplace(key, empty(key, req.underlyings[i].spot));
        out.total = empty("", 0.0);
        for (const PositionResult &r : out.positions)
        {
            AggregateResult &a = per.at(r.underlying);
            add(a.dollars, r.dollars);
            add(a.grid_pnl, r.grid_pnl);
            add(a.scenario_pnl, r.scenario_pnl);
        }
        // The book: the underlyings' sums in key order.
        for (auto &[key, a] : per)
        {
            add(out.total.dollars, a.dollars);
            add(out.total.grid_pnl, a.grid_pnl);
            add(out.total.scenario_pnl, a.scenario_pnl);
            out.underlyings.push_back(std::move(a));
        }
        return out;
    }

    std::string canonical_request(const Request &req)
    {
        std::string o = "{\"underlyings\":[";
        for (std::size_t i = 0; i < req.underlyings.size(); ++i)
        {
            const Underlying &u = req.underlyings[i];
            if (i)
                o += ',';
            o += "{\"key\":";
            put_str(o, u.key);
            o += ",\"spot\":";
            put_num(o, u.spot);
            o += ",\"rate\":";
            put_num(o, u.rate);
            o += ",\"rate_times\":";
            put_nums(o, u.rate_times);
            o += ",\"zero_rates\":";
            put_nums(o, u.zero_rates);
            o += ",\"dividend_yield\":";
            put_num(o, u.dividend_yield);
            o += ",\"dividends\":[";
            for (std::size_t j = 0; j < u.dividends.size(); ++j)
            {
                if (j)
                    o += ',';
                o += '[';
                put_num(o, u.dividends[j].time);
                o += ',';
                put_num(o, u.dividends[j].amount);
                o += ']';
            }
            o += "],\"vol\":";
            put_num(o, u.vol);
            o += ",\"vol_expiries\":";
            put_nums(o, u.vol_expiries);
            o += ",\"vol_strikes\":";
            put_nums(o, u.vol_strikes);
            o += ",\"vols\":";
            put_nums(o, u.vols);
            o += '}';
        }
        o += "],\"positions\":[";
        for (std::size_t i = 0; i < req.positions.size(); ++i)
        {
            const Position &p = req.positions[i];
            if (i)
                o += ',';
            o += "{\"key\":";
            put_str(o, p.key);
            o += ",\"underlying\":";
            put_str(o, p.underlying);
            o += p.kind == PositionKind::Future ? ",\"kind\":\"future\"" : ",\"kind\":\"option\"";
            o += p.is_call ? ",\"right\":\"C\"" : ",\"right\":\"P\"";
            o += ",\"strike\":";
            put_num(o, p.strike);
            o += ",\"expiry\":";
            put_num(o, p.expiry);
            o += p.american ? ",\"american\":true" : ",\"american\":false";
            o += ",\"multiplier\":";
            put_num(o, p.multiplier);
            o += ",\"quantity\":";
            put_num(o, p.quantity);
            o += ",\"mark\":";
            if (p.mark)
                put_num(o, *p.mark);
            else
                o += "null";
            o += ",\"vol\":";
            if (p.vol)
                put_num(o, *p.vol);
            else
                o += "null";
            o += '}';
        }
        o += "],\"grid_spot_shocks\":";
        put_nums(o, req.grid_spot_shocks);
        o += ",\"grid_vol_shocks\":";
        put_nums(o, req.grid_vol_shocks);
        o += ",\"scenarios\":[";
        for (std::size_t i = 0; i < req.scenarios.size(); ++i)
        {
            const Scenario &s = req.scenarios[i];
            if (i)
                o += ',';
            o += "{\"name\":";
            put_str(o, s.name);
            o += ",\"spot_shock\":";
            put_num(o, s.spot_shock);
            o += ",\"vol_shock\":";
            put_num(o, s.vol_shock);
            o += ",\"spot_shocks\":";
            put_map(o, s.spot_shocks);
            o += ",\"vol_shocks\":";
            put_map(o, s.vol_shocks);
            o += '}';
        }
        // threads is left out: it does not change the numbers.
        o += "],\"pde_space_steps\":" + std::to_string(req.settings.pde_space_steps) +
             ",\"pde_time_steps\":" + std::to_string(req.settings.pde_time_steps) + "}";
        return o;
    }

    std::string fnv1a64_hex(std::string_view text)
    {
        std::uint64_t h = 14695981039346656037ull;
        for (unsigned char c : text)
        {
            h ^= c;
            h *= 1099511628211ull;
        }
        char buf[20];
        std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
        return buf;
    }

    namespace
    {
        int digits(const std::string &s, std::size_t pos, std::size_t n, const std::string &what)
        {
            if (pos + n > s.size())
                fail("malformed " + what + ": " + s);
            int v = 0;
            for (std::size_t i = pos; i < pos + n; ++i)
            {
                if (s[i] < '0' || s[i] > '9')
                    fail("malformed " + what + ": " + s);
                v = 10 * v + (s[i] - '0');
            }
            return v;
        }

        double day_seconds(const Date &d)
        {
            return 86400.0 * static_cast<double>(d.serial());
        }
    } // namespace

    double utc_seconds(const std::string &iso)
    {
        if (iso.size() < 16 || iso[10] != 'T' || iso[13] != ':')
            fail("malformed instant (YYYY-MM-DDTHH:MM[:SS]Z expected): " + iso);
        const Date d = Date::from_iso(iso.substr(0, 10));
        const int hh = digits(iso, 11, 2, "instant"), mm = digits(iso, 14, 2, "instant");
        std::size_t pos = 16;
        double sec = 0.0;
        if (pos < iso.size() && iso[pos] == ':')
        {
            sec = digits(iso, pos + 1, 2, "instant");
            pos += 3;
            if (pos < iso.size() && iso[pos] == '.')
            {
                double scale = 0.1;
                ++pos;
                while (pos < iso.size() && iso[pos] >= '0' && iso[pos] <= '9')
                {
                    sec += scale * (iso[pos] - '0');
                    scale *= 0.1;
                    ++pos;
                }
            }
        }
        double offset = 0.0;
        if (pos < iso.size() && iso[pos] == 'Z' && pos + 1 == iso.size())
            offset = 0.0;
        else if (pos + 6 == iso.size() && (iso[pos] == '+' || iso[pos] == '-') && iso[pos + 3] == ':')
        {
            offset = 3600.0 * digits(iso, pos + 1, 2, "instant") + 60.0 * digits(iso, pos + 4, 2, "instant");
            if (iso[pos] == '-')
                offset = -offset;
        }
        else
            fail("an instant needs its offset, Z or +HH:MM: " + iso);
        if (hh > 23 || mm > 59 || sec >= 61.0)
            fail("malformed instant: " + iso);
        return day_seconds(d) + 3600.0 * hh + 60.0 * mm + sec - offset;
    }

    double new_york_seconds(const std::string &date, const std::string &time)
    {
        const Date d = Date::from_iso(date);
        int hh = 0, mm = 0;
        if (time == "AM")
            hh = 9, mm = 30;
        else if (time == "PM")
            hh = 16, mm = 0;
        else if (time.size() == 5 && time[2] == ':')
        {
            hh = digits(time, 0, 2, "time");
            mm = digits(time, 3, 2, "time");
            if (hh > 23 || mm > 59)
                fail("malformed time: " + time);
        }
        else
            fail("a settlement time is AM, PM or HH:MM (New York): " + time);
        // US Eastern: EDT (UTC-4) from the second Sunday of March to the first
        // Sunday of November (Energy Policy Act of 2005, from 2007), EST
        // (UTC-5) otherwise. The switch is at 02:00, which no settlement time
        // falls on.
        const Date dst_start = Date::nth_weekday(d.year(), Month::March, Weekday::Sunday, 2);
        const Date dst_end = Date::nth_weekday(d.year(), Month::November, Weekday::Sunday, 1);
        const bool dst = d >= dst_start && d < dst_end;
        const double offset_hours = dst ? -4.0 : -5.0;
        return day_seconds(d) + 3600.0 * hh + 60.0 * mm - 3600.0 * offset_hours;
    }

} // namespace quantModeling::book
