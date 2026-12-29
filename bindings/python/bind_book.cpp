// Python bindings, book valuation (#566): value_book and replay_book for an
// execution service calling the wheel in process with plain data
// (docs/book_valuation.md). Every number of the request may be a string
// (a decimal) or a number; the answer's numbers are floats.

#include "common.hpp"

#include "quantModeling/market/smile_factors.hpp"
#include "quantModeling/market/smile_nodes.hpp"
#include "quantModeling/pricers/book_valuation.hpp"
#include "quantModeling/pricers/autocall_note.hpp"
#include "quantModeling/pricers/pnl_explain.hpp"

#include <charconv>
#include <cmath>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace py = pybind11;

#ifndef QM_BUILD_SHA
#define QM_BUILD_SHA "unknown"
#endif

namespace
{
    namespace bk = quantModeling::book;
    using quantModeling::Real;

    [[noreturn]] void bad(const std::string &what)
    {
        throw py::value_error("value_book: " + what);
    }

    Real num(const py::handle &h, const std::string &what)
    {
        if (h.is_none())
            bad(what + " is missing");
        if (py::isinstance<py::bool_>(h))
            bad(what + " must be a number, not a boolean");
        if (py::isinstance<py::str>(h))
        {
            const std::string s = h.cast<std::string>();
            double v = 0.0;
            const char *first = s.data(), *last = s.data() + s.size();
            const auto [ptr, ec] = std::from_chars(first, last, v);
            if (ec != std::errc() || ptr != last || s.empty())
                bad(what + " is not a decimal: '" + s + "'");
            if (!std::isfinite(v))
                bad(what + " must be finite");
            return v;
        }
        try
        {
            const double v = h.cast<double>();
            if (!std::isfinite(v))
                bad(what + " must be finite");
            return v;
        }
        catch (const py::cast_error &)
        {
            bad(what + " must be a number or a decimal string");
        }
    }

    std::string str(const py::handle &h, const std::string &what)
    {
        if (h.is_none() || !py::isinstance<py::str>(h))
            bad(what + " must be a string");
        return h.cast<std::string>();
    }

    py::object get(const py::dict &d, const char *key)
    {
        if (!d.contains(key))
            return py::none();
        return py::reinterpret_borrow<py::object>(d[key]);
    }

    py::dict as_dict(const py::handle &h, const std::string &what)
    {
        if (h.is_none())
            return py::dict();
        if (!py::isinstance<py::dict>(h))
            bad(what + " must be a mapping");
        return py::reinterpret_borrow<py::dict>(h);
    }

    /// A time on a curve or a surface: a number is in years, a date
    /// (YYYY-MM-DD) is that day's New York close.
    Real time_of(const py::handle &h, double t0, const std::string &what, const char *clock = "PM")
    {
        if (py::isinstance<py::str>(h))
        {
            const std::string s = h.cast<std::string>();
            if (s.size() == 10 && s[4] == '-' && s[7] == '-')
                return bk::year_fraction(t0, bk::new_york_seconds(s, clock));
        }
        return num(h, what);
    }

    std::vector<Real> nums(const py::handle &h, const std::string &what)
    {
        std::vector<Real> out;
        if (h.is_none())
            return out;
        for (const auto &x : h)
            out.push_back(num(x, what));
        return out;
    }

    void read_rates(const py::dict &m, double t0, bk::Underlying &u, const std::string &who)
    {
        if (!get(m, "rate").is_none())
        {
            u.rate = num(m["rate"], who + " rate");
            u.rate_times.clear();
            u.zero_rates.clear();
        }
        if (!get(m, "rate_curve").is_none())
        {
            const py::dict c = as_dict(m["rate_curve"], who + " rate_curve");
            const py::object times = !get(c, "times").is_none() ? get(c, "times") : get(c, "dates");
            u.rate_times.clear();
            for (const auto &t : times)
                u.rate_times.push_back(time_of(t, t0, who + " rate_curve time"));
            u.zero_rates = nums(get(c, "zero_rates"), who + " zero rate");
        }
    }

    /// In strict mode (#658), a field the wheel would otherwise default is
    /// required: its absence raises with its name instead of a plausible but
    /// wrong valuation.
    void require(bool strict, const py::object &value, const std::string &what)
    {
        if (strict && value.is_none())
            bad(what + " is missing (strict mode: no default is substituted)");
    }

    bool has_rates(const py::dict &m)
    {
        return !get(m, "rate").is_none() || !get(m, "rate_curve").is_none();
    }

    /// `shocks`: the caller uses the grid, so strict mode requires it.
    bk::Request parse(const py::dict &req, double &t0, bool shocks = true)
    {
        bk::Request r;
        const py::object strict_flag = get(req, "strict");
        if (!strict_flag.is_none() && !py::isinstance<py::bool_>(strict_flag))
            bad("strict must be true or false");
        const bool strict = !strict_flag.is_none() && strict_flag.cast<bool>();
        t0 = bk::utc_seconds(str(get(req, "as_of"), "as_of"));
        const py::dict market = as_dict(get(req, "market"), "market");
        const py::dict per = as_dict(get(market, "underlyings"), "market.underlyings");

        bk::Underlying common;
        read_rates(market, t0, common, "market");
        for (const auto &[k, price] : as_dict(get(req, "underlyings"), "underlyings"))
        {
            bk::Underlying u = common;
            u.key = py::str(k).cast<std::string>();
            const std::string who = "underlying " + u.key;
            u.spot = num(price, who + " price");
            const py::dict m = as_dict(get(per, u.key.c_str()), who);
            if (strict && !has_rates(market) && !has_rates(m))
                bad(who + " rate or rate_curve is missing (strict mode: give it per underlying or in market)");
            read_rates(m, t0, u, who);
            require(strict, get(m, "dividend_yield"), who + " dividend_yield");
            if (!get(m, "dividend_yield").is_none())
                u.dividend_yield = num(m["dividend_yield"], who + " dividend_yield");
            const py::object divs = get(m, "dividends");
            for (const auto &d : divs.is_none() ? py::list() : py::list(divs))
            {
                const py::dict dd = as_dict(d, who + " dividend");
                bk::CashDividend cd;
                // The spot drops at the open of the ex-date.
                cd.time = !get(dd, "ex_date").is_none() ? time_of(dd["ex_date"], t0, who + " ex_date", "AM")
                                                        : num(get(dd, "time"), who + " dividend time");
                cd.amount = num(get(dd, "amount"), who + " dividend amount");
                if (cd.time > 0.0) // paid already: in the spot
                    u.dividends.push_back(cd);
            }
            if (!get(m, "vol").is_none())
                u.vol = num(m["vol"], who + " vol");
            if (!get(m, "vol_surface").is_none())
            {
                const py::dict s = as_dict(m["vol_surface"], who + " vol_surface");
                for (const auto &t : get(s, "expiries"))
                    u.vol_expiries.push_back(time_of(t, t0, who + " surface expiry"));
                u.vol_strikes = nums(get(s, "strikes"), who + " surface strike");
                for (const auto &row : get(s, "vols"))
                    for (const auto &v : row)
                        u.vols.push_back(num(v, who + " surface vol"));
            }
            r.underlyings.push_back(std::move(u));
        }

        const py::object positions = get(req, "positions");
        for (const auto &ph : positions.is_none() ? py::list() : py::list(positions))
        {
            const py::dict p = as_dict(ph, "position");
            bk::Position pos;
            pos.key = str(get(p, "key"), "position key");
            const std::string who = "position " + pos.key;
            pos.underlying = str(get(p, "underlying"), who + " underlying");
            const std::string kind = get(p, "instrument").is_none() ? "option" : str(p["instrument"], who + " instrument");
            if (kind == "future")
                pos.kind = bk::PositionKind::Future;
            else if (kind != "option")
                bad(who + ": instrument is 'option' or 'future'");
            if (!get(p, "expiry_time").is_none())
                pos.expiry = bk::year_fraction(t0, bk::utc_seconds(str(p["expiry_time"], who + " expiry_time")));
            else
            {
                require(strict, get(p, "settlement_time"), who + " settlement_time");
                const std::string clock =
                    get(p, "settlement_time").is_none() ? "PM" : str(p["settlement_time"], who + " settlement_time");
                pos.expiry = bk::year_fraction(t0, bk::new_york_seconds(str(get(p, "expiry"), who + " expiry"), clock));
            }
            if (!get(p, "settlement_type").is_none())
            {
                const std::string st = str(p["settlement_type"], who + " settlement_type");
                if (st != "cash" && st != "physical")
                    bad(who + ": settlement_type is 'cash' or 'physical'");
            }
            require(strict, get(p, "multiplier"), who + " multiplier");
            pos.multiplier = get(p, "multiplier").is_none() ? 1.0 : num(p["multiplier"], who + " multiplier");
            pos.quantity = num(get(p, "quantity"), who + " quantity");
            if (pos.kind == bk::PositionKind::Option)
            {
                const std::string right = str(get(p, "right"), who + " right");
                if (right != "C" && right != "P")
                    bad(who + ": right is 'C' or 'P'");
                pos.is_call = right == "C";
                pos.strike = num(get(p, "strike"), who + " strike");
                require(strict, get(p, "exercise_style"), who + " exercise_style");
                const std::string style =
                    get(p, "exercise_style").is_none() ? "european" : str(p["exercise_style"], who + " exercise_style");
                if (style != "european" && style != "american")
                    bad(who + ": exercise_style is 'european' or 'american'");
                pos.american = style == "american";
                if (!get(p, "mark").is_none())
                    pos.mark = num(p["mark"], who + " mark");
                if (!get(p, "vol").is_none())
                    pos.vol = num(p["vol"], who + " vol");
            }
            r.positions.push_back(std::move(pos));
        }

        require(strict && shocks, get(req, "grid"), "grid");
        const py::dict grid = as_dict(get(req, "grid"), "grid");
        if (strict && shocks)
        {
            require(strict, get(grid, "spot_shocks"), "grid spot_shocks");
            require(strict, get(grid, "vol_shocks"), "grid vol_shocks");
        }
        r.grid_spot_shocks = grid.contains("spot_shocks")
                                 ? nums(grid["spot_shocks"], "grid spot shock")
                                 : std::vector<Real>{-0.2, -0.1, -0.05, -0.02, -0.01, 0.0, 0.01, 0.02, 0.05, 0.1, 0.2};
        r.grid_vol_shocks =
            grid.contains("vol_shocks") ? nums(grid["vol_shocks"], "grid vol shock") : std::vector<Real>{-0.05, 0.0, 0.05, 0.1};

        const py::object scenarios = get(req, "scenarios");
        for (const auto &sh : scenarios.is_none() ? py::list() : py::list(scenarios))
        {
            const py::dict s = as_dict(sh, "scenario");
            bk::Scenario sc;
            sc.name = str(get(s, "name"), "scenario name");
            const std::string who = "scenario " + sc.name;
            if (!get(s, "spot_shock").is_none())
                sc.spot_shock = num(s["spot_shock"], who + " spot_shock");
            if (!get(s, "vol_shock").is_none())
                sc.vol_shock = num(s["vol_shock"], who + " vol_shock");
            for (const auto &[k, v] : as_dict(get(s, "spot_shocks"), who + " spot_shocks"))
                sc.spot_shocks[py::str(k).cast<std::string>()] = num(v, who + " spot shock");
            for (const auto &[k, v] : as_dict(get(s, "vol_shocks"), who + " vol_shocks"))
                sc.vol_shocks[py::str(k).cast<std::string>()] = num(v, who + " vol shock");
            r.scenarios.push_back(std::move(sc));
        }

        if (!get(req, "threads").is_none())
            r.settings.threads = req["threads"].cast<int>();
        const py::dict pde = as_dict(get(req, "pde"), "pde");
        if (pde.contains("space_steps"))
            r.settings.pde_space_steps = pde["space_steps"].cast<int>();
        if (pde.contains("time_steps"))
            r.settings.pde_time_steps = pde["time_steps"].cast<int>();
        return r;
    }

    py::dict dollars(const bk::DollarRisk &d, bool shares = true)
    {
        py::dict o;
        o["value"] = d.value;
        if (shares)
        {
            o["delta_shares"] = d.delta_shares;
            o["gamma_shares_1pct"] = d.gamma_shares_1pct;
        }
        o["delta_dollars"] = d.delta_dollars;
        o["gamma_dollars_1pct"] = d.gamma_dollars_1pct;
        o["vega_dollars"] = d.vega_dollars;
        o["theta_dollars"] = d.theta_dollars;
        return o;
    }

    py::list nested(const std::vector<Real> &flat, std::size_t nv)
    {
        py::list rows;
        for (std::size_t i = 0; nv > 0 && i < flat.size() / nv; ++i)
        {
            py::list row;
            for (std::size_t j = 0; j < nv; ++j)
                row.append(flat[i * nv + j]);
            rows.append(row);
        }
        return rows;
    }

    py::dict value_book_py(const py::dict &request)
    {
        double t0 = 0.0;
        const bk::Request req = parse(request, t0);
        bk::Result res;
        {
            py::gil_scoped_release release;
            res = bk::value_book(req);
        }
        const std::size_t nv = req.grid_vol_shocks.size();

        py::dict positions;
        for (const bk::PositionResult &p : res.positions)
        {
            py::dict o;
            o["underlying"] = p.underlying;
            o["method"] = p.method;
            o["diagnostics"] = p.diagnostics;
            o["time_to_expiry"] = p.time_to_expiry;
            o["rate"] = p.rate;
            o["forward"] = p.forward;
            o["price"] = p.price;
            o["implied_vol"] = p.implied_vol;
            o["vol_source"] = p.vol_source;
            o["delta"] = p.delta;
            o["gamma"] = p.gamma;
            o["vega"] = p.vega;
            o["theta"] = p.theta;
            o["discretisation_bias"] = p.discretisation_bias ? py::object(py::float_(*p.discretisation_bias))
                                                             : py::object(py::none());
            o["dollars"] = dollars(p.dollars);
            o["grid_prices"] = nested(p.grid_prices, nv);
            o["grid_pnl"] = nested(p.grid_pnl, nv);
            py::dict sc;
            for (std::size_t k = 0; k < req.scenarios.size(); ++k)
                sc[py::str(req.scenarios[k].name)] = p.scenario_pnl[k];
            o["scenarios"] = sc;
            positions[py::str(p.key)] = o;
        }

        py::dict underlyings;
        for (const bk::AggregateResult &a : res.underlyings)
        {
            py::dict o = dollars(a.dollars);
            o["spot"] = a.spot;
            o["grid_pnl"] = nested(a.grid_pnl, nv);
            py::dict sc;
            for (std::size_t k = 0; k < req.scenarios.size(); ++k)
                sc[py::str(req.scenarios[k].name)] = a.scenario_pnl[k];
            o["scenarios"] = sc;
            // The market inputs actually used (#658), for the caller to check
            // against what it sent.
            for (const bk::Underlying &u : req.underlyings)
                if (u.key == a.key)
                {
                    py::dict used;
                    if (u.rate_times.empty())
                        used["rate"] = u.rate;
                    else
                    {
                        py::dict curve;
                        curve["times"] = u.rate_times;
                        curve["zero_rates"] = u.zero_rates;
                        used["rate_curve"] = curve;
                    }
                    used["dividend_yield"] = u.dividend_yield;
                    used["dividend_count"] = u.dividends.size();
                    o["market_used"] = used;
                }
            underlyings[py::str(a.key)] = o;
        }

        py::dict scenarios;
        for (std::size_t k = 0; k < req.scenarios.size(); ++k)
            scenarios[py::str(req.scenarios[k].name)] = res.total.scenario_pnl[k];

        py::dict grid;
        grid["spot_shocks"] = req.grid_spot_shocks;
        grid["vol_shocks"] = req.grid_vol_shocks;
        grid["pnl"] = nested(res.total.grid_pnl, nv);

        const std::string canonical = bk::canonical_request(req);
        py::dict build;
        build["build_sha"] = std::string(QM_BUILD_SHA);
        build["library"] = "quantmodeling";

        py::dict replay;
        replay["build_sha"] = std::string(QM_BUILD_SHA);
        replay["digest"] = bk::fnv1a64_hex(canonical);
        replay["canonical_request"] = canonical;
        replay["request"] = py::module_::import("copy").attr("deepcopy")(request);

        py::dict out;
        out["positions"] = positions;
        out["underlyings"] = underlyings;
        out["total"] = dollars(res.total.dollars, false);
        out["scenarios"] = scenarios;
        out["grid"] = grid;
        out["build_info"] = build;
        out["replay"] = replay;
        return out;
    }

    py::dict replay_book_py(const py::dict &record)
    {
        if (!record.contains("request") || !record.contains("digest"))
            bad("a replay record holds 'request' and 'digest' (the 'replay' entry of an answer)");
        py::dict out = value_book_py(py::reinterpret_borrow<py::dict>(record["request"]));
        py::dict check;
        const std::string digest = out["replay"]["digest"].cast<std::string>();
        check["digest_matches"] = digest == record["digest"].cast<std::string>();
        check["same_build"] =
            record.contains("build_sha") && record["build_sha"].cast<std::string>() == std::string(QM_BUILD_SHA);
        out["replay_check"] = check;
        return out;
    }

    // ── P&L explain (blueprint/wp/40-exotic-desk.md) ─────────────────────

    quantModeling::SmileNodeGrid read_grid(const py::handle &nodes, const py::handle &range, const std::string &who)
    {
        quantModeling::SmileNodeGrid grid;
        if (!nodes.is_none())
            grid.nodes = nums(nodes, who + " node");
        if (!range.is_none())
        {
            const std::vector<Real> ends = nums(range, who + " range");
            if (ends.size() != 2)
                bad(who + " range is [lowest, highest]");
            grid.lowest = ends[0];
            grid.highest = ends[1];
        }
        return grid;
    }

    /// As smile_node_curve or smile_factor_curve returned it: the first has nodes.
    bk::VolFactors read_factors(const py::handle &h, double t0, const std::string &who)
    {
        const py::dict d = as_dict(h, who);
        const py::object expiries = get(d, "expiries");
        if (expiries.is_none())
            bad(who + " expiries is missing");
        std::vector<quantModeling::Time> times;
        for (const auto &t : expiries)
            times.push_back(time_of(t, t0, who + " expiry"));
        if (d.contains("nodes"))
        {
            quantModeling::SmileNodeCurve c;
            c.grid = read_grid(get(d, "nodes"), get(d, "range"), who);
            c.expiries = times;
            const py::object rows = get(d, "vols");
            if (rows.is_none())
                bad(who + " vols is missing");
            for (const auto &row : rows)
                c.vols.push_back(nums(row, who + " vol"));
            return c;
        }
        quantModeling::SmileFactorCurve c;
        c.expiries = times;
        const std::vector<Real> level = nums(get(d, "level"), who + " level"), skew = nums(get(d, "skew"), who + " skew"),
                                curvature = nums(get(d, "curvature"), who + " curvature");
        if (level.size() != c.expiries.size() || skew.size() != level.size() || curvature.size() != level.size())
            bad(who + " needs one level, skew and curvature per expiry");
        for (std::size_t i = 0; i < level.size(); ++i)
            c.factors.push_back({level[i], skew[i], curvature[i]});
        return c;
    }

    py::dict smile_factor_curve_py(const py::iterable &slices, const std::vector<double> &pillars)
    {
        quantModeling::SmileFactorCurve c;
        for (const auto &h : slices)
        {
            const py::dict s = as_dict(h, "slice");
            const Real t = num(get(s, "expiry"), "slice expiry");
            c.expiries.push_back(t);
            c.factors.push_back(quantModeling::fit_smile_factors(nums(get(s, "strikes"), "slice strike"),
                                                                 nums(get(s, "vols"), "slice vol"),
                                                                 num(get(s, "forward"), "slice forward"), t));
        }
        c.check();
        if (!pillars.empty())
            c = c.on(pillars);
        std::vector<Real> level, skew, curvature;
        for (const quantModeling::SmileFactors &f : c.factors)
        {
            level.push_back(f.level);
            skew.push_back(f.skew);
            curvature.push_back(f.curvature);
        }
        py::dict out;
        out["expiries"] = c.expiries;
        out["level"] = level;
        out["skew"] = skew;
        out["curvature"] = curvature;
        return out;
    }

    py::dict smile_node_curve_py(const py::iterable &slices, const std::vector<double> &pillars, const py::object &nodes,
                                 const py::object &range)
    {
        quantModeling::SmileNodeCurve c;
        c.grid = read_grid(nodes, range, "smile_node_curve");
        for (const auto &h : slices)
        {
            const py::dict s = as_dict(h, "slice");
            const Real t = num(get(s, "expiry"), "slice expiry");
            c.expiries.push_back(t);
            c.vols.push_back(quantModeling::fit_smile_nodes(nums(get(s, "strikes"), "slice strike"),
                                                            nums(get(s, "vols"), "slice vol"),
                                                            num(get(s, "forward"), "slice forward"), t, c.grid)
                                 .vols());
        }
        c.check();
        if (!pillars.empty())
            c = c.on(pillars);
        py::dict out;
        out["expiries"] = c.expiries;
        out["nodes"] = c.grid.nodes;
        out["range"] = std::vector<Real>{c.grid.lowest, c.grid.highest};
        out["vols"] = c.vols;
        return out;
    }

    py::dict explain_dict(const bk::PnlExplain &p)
    {
        py::dict terms;
        terms["theta"] = p.terms.theta;
        terms["delta"] = p.terms.delta;
        terms["gamma"] = p.terms.gamma;
        terms["vega_roll"] = p.terms.vega_roll;
        terms["vega_level"] = p.terms.vega_level;
        terms["vega_skew"] = p.terms.vega_skew;
        terms["vega_curvature"] = p.terms.vega_curvature;
        terms["vanna"] = p.terms.vanna;
        terms["volga"] = p.terms.volga;
        terms["rate"] = p.terms.rate;
        terms["dividend"] = p.terms.dividend;
        py::dict o;
        o["value_open"] = p.value_open;
        o["value_close"] = p.value_close;
        o["actual"] = p.actual;
        o["terms"] = terms;
        o["explained"] = p.explained;
        o["unexplained"] = p.unexplained;
        o["unexplained_marks"] = p.unexplained_marks;
        return o;
    }

    py::dict explain_book_py(const py::dict &request)
    {
        bk::ExplainRequest r;
        double t0 = 0.0, t1 = 0.0;
        r.open = parse(as_dict(get(request, "open"), "open"), t0, false);
        r.close = parse(as_dict(get(request, "close"), "close"), t1, false);
        r.elapsed = bk::year_fraction(t0, t1);
        for (const auto &[k, v] : as_dict(get(request, "vol_factors"), "vol_factors"))
        {
            const std::string key = py::str(k).cast<std::string>();
            const py::dict d = as_dict(v, "vol_factors " + key);
            r.open_factors[key] = read_factors(get(d, "open"), t0, "vol_factors " + key + " open");
            r.close_factors[key] = read_factors(get(d, "close"), t1, "vol_factors " + key + " close");
        }
        bk::ExplainResult res;
        {
            py::gil_scoped_release release;
            res = bk::explain_pnl(r);
        }
        py::dict positions;
        for (const bk::PositionExplain &p : res.positions)
        {
            py::dict o = explain_dict(p.pnl);
            o["underlying"] = p.underlying;
            o["vol_open"] = p.vol_open;
            o["vol_close"] = p.vol_close;
            o["factor_vol_move"] = p.factor_vol_move;
            positions[py::str(p.key)] = o;
        }
        py::dict underlyings;
        for (const bk::UnderlyingExplain &u : res.underlyings)
        {
            py::dict o = explain_dict(u.pnl);
            o["spot_move"] = u.spot_move;
            o["dividends_paid"] = u.dividends_paid;
            underlyings[py::str(u.key)] = o;
        }
        py::dict build;
        build["build_sha"] = std::string(QM_BUILD_SHA);
        build["library"] = "quantmodeling";
        py::dict out;
        out["elapsed"] = r.elapsed;
        out["positions"] = positions;
        out["underlyings"] = underlyings;
        out["total"] = explain_dict(res.total);
        out["build_info"] = build;
        return out;
    }

    bk::AutocallNote read_note(const py::handle &h)
    {
        const py::dict d = as_dict(h, "note");
        bk::AutocallNote n;
        n.key = get(d, "key").is_none() ? "note" : py::str(get(d, "key")).cast<std::string>();
        const std::string who = "note " + n.key;
        n.initial = num(get(d, "initial"), who + " initial");
        const auto maybe = [&](const char *name, Real &into)
        {
            if (!get(d, name).is_none())
                into = num(get(d, name), who + " " + name);
        };
        maybe("recall", n.recall);
        maybe("protection", n.protection);
        maybe("coupon", n.coupon);
        maybe("notional", n.notional);
        n.observations = nums(get(d, "observations"), who + " observation");
        if (!get(d, "past").is_none())
            n.past = get(d, "past").cast<std::size_t>();
        return n;
    }

    std::vector<bk::AutocallNote> read_notes(const py::iterable &notes)
    {
        std::vector<bk::AutocallNote> out;
        for (const auto &h : notes)
            out.push_back(read_note(h));
        return out;
    }

    bk::NoteMarket read_note_market(const py::handle &h, const std::string &who)
    {
        const py::dict d = as_dict(h, who);
        const py::dict c = as_dict(get(d, "curve"), who + " curve");
        const bk::VolFactors vols = read_factors(get(d, "vols"), 0.0, who + " vols");
        if (!std::holds_alternative<quantModeling::SmileNodeCurve>(vols))
            bad(who + " vols are those of smile_node_curve");
        return {num(get(d, "spot"), who + " spot"),
                {nums(get(c, "times"), who + " curve time"), nums(get(c, "rates"), who + " rate"),
                 nums(get(c, "dividends"), who + " dividend yield")},
                std::get<quantModeling::SmileNodeCurve>(vols)};
    }

    bk::NoteSettings note_settings(int space_steps, int time_steps)
    {
        bk::NoteSettings s;
        s.space_steps = space_steps;
        s.time_steps = time_steps;
        return s;
    }

    py::dict value_notes_py(const py::iterable &notes, const py::dict &market, int space_steps, int time_steps)
    {
        const std::vector<bk::AutocallNote> ns = read_notes(notes);
        const bk::NoteMarket m = read_note_market(market, "market");
        py::dict values;
        const bk::NoteModel model(m.vols, note_settings(space_steps, time_steps));
        for (const bk::AutocallNote &n : ns)
            values[py::str(n.key)] = model.value(n, m.spot, m.curve);
        py::dict out;
        out["values"] = values;
        out["fit_error"] = model.fit_error();
        return out;
    }

    double note_fair_coupon_py(const py::dict &note, const py::dict &market, double value, int space_steps, int time_steps)
    {
        return bk::fair_coupon(read_note(note), read_note_market(market, "market"), value,
                               note_settings(space_steps, time_steps));
    }

    py::dict note_vol_shift_py(const py::iterable &notes, const py::dict &market, double shift, int space_steps,
                               int time_steps)
    {
        const std::vector<bk::AutocallNote> ns = read_notes(notes);
        const std::vector<bk::NoteVolShift> res =
            bk::note_vol_shift(ns, read_note_market(market, "market"), shift, note_settings(space_steps, time_steps));
        py::dict out;
        for (std::size_t i = 0; i < ns.size(); ++i)
        {
            py::dict one;
            one["vega"] = res[i].vega;
            one["bend"] = res[i].bend;
            out[py::str(ns[i].key)] = one;
        }
        return out;
    }

    py::dict explain_notes_py(const py::iterable &notes, const py::dict &open, const py::dict &close, double elapsed,
                              int space_steps, int time_steps)
    {
        const std::vector<bk::AutocallNote> ns = read_notes(notes);
        const bk::NoteMarket m0 = read_note_market(open, "open"), m1 = read_note_market(close, "close");
        std::vector<bk::NoteExplain> res;
        {
            py::gil_scoped_release release;
            res = bk::explain_notes(ns, m0, m1, elapsed, note_settings(space_steps, time_steps));
        }
        py::dict out;
        for (const bk::NoteExplain &e : res)
        {
            py::dict o = explain_dict(e.pnl);
            o["event"] = e.event;
            o["cash"] = e.cash;
            o["ended"] = e.ended;
            o["delta"] = e.delta;
            o["gamma"] = e.gamma;
            o["vega"] = e.vega;
            out[py::str(e.key)] = o;
        }
        return out;
    }
} // namespace

void register_book(py::module_ &m)
{
    m.def("value_book", &value_book_py, py::arg("request"),
          "Value a book of equity options and futures (#566, docs/book_valuation.md): per position the mark, "
          "implied vol, method and greeks (per unit and in dollars), a spot x vol grid and named scenarios, "
          "summed per underlying and for the book, with a replay record. Deterministic whatever 'threads'.");
    m.def("replay_book", &replay_book_py, py::arg("record"),
          "Re-run the 'replay' record of a value_book answer: the same numbers bit for bit on the same build; "
          "'replay_check' says whether the build and the request's digest match.");
    m.def("smile_factor_curve", &smile_factor_curve_py, py::arg("slices"),
          py::arg("pillars") = std::vector<double>{},
          "A vol surface reduced to a level, a skew and a curvature per maturity (blueprint/wp/40-exotic-desk.md): "
          "slices [{expiry (years), forward, strikes, vols}], each fitted by least squares with "
          "vol = level + skew x + curvature x^2, x = ln(K / F) / sqrt(T), then read at the `pillars` (years; none: "
          "the slices' own expiries). Returns {expiries, level, skew, curvature}, as explain_book takes them.");
    m.def("smile_node_curve", &smile_node_curve_py, py::arg("slices"), py::arg("pillars") = std::vector<double>{},
          py::arg("nodes") = py::none(), py::arg("range") = py::none(),
          "A vol surface reduced to the vols of the smile at a few fixed moneynesses per maturity "
          "(blueprint/wp/40-exotic-desk.md, sections 11 and 12): slices as for smile_factor_curve, each fitted by a "
          "natural cubic spline of x = ln(K / F) / sqrt(T) through `nodes` (none: -1, -0.6, -0.35, -0.15, 0, 0.15, "
          "0.35) on the quotes with x in `range` (none: -1.5 to 0.8), then read at the `pillars`. Returns {expiries, "
          "nodes, range, vols: one row an expiry}, which explain_book takes in place of smile_factor_curve's.");
    m.def("explain_book", &explain_book_py, py::arg("request"),
          "The P&L of a book held still from one close to the next, explained by the sensitivities of the first and "
          "the moves of the risk factors (blueprint/wp/40-exotic-desk.md). request: 'open' and 'close', two value_book "
          "requests on the same positions, and 'vol_factors' {underlying: {open, close}}, each as smile_factor_curve "
          "or smile_node_curve returns it, both of the same kind and on the same pillars. Returns, per position, per underlying and in total, the actual P&L, its "
          "terms, their sum and what is left unexplained.");
    m.def("value_notes", &value_notes_py, py::arg("notes"), py::arg("market"), py::arg("space_steps") = 400,
          py::arg("time_steps") = 200,
          "Autocallable notes valued by the 1D PDE on the local vol that reprices a surface of smile nodes "
          "(blueprint/wp/40-exotic-desk.md, section 13). A note: {key, initial (the spot of the issue), coupon (of the "
          "notional, per period elapsed), past (observations gone by), observations (years to those left), recall = 1, "
          "protection = 0.7, notional = 100}. market: {spot, curve: {times, rates, dividends}, vols: as smile_node_curve "
          "returns it}. Returns {values: {key: value}, fit_error: rms, in vol, of the worst expiry}.");
    m.def("note_fair_coupon", &note_fair_coupon_py, py::arg("note"), py::arg("market"), py::arg("value"),
          py::arg("space_steps") = 400, py::arg("time_steps") = 200,
          "The coupon that gives an autocallable note this value.");
    m.def("note_vol_shift", &note_vol_shift_py, py::arg("notes"), py::arg("market"), py::arg("shift") = 0.001,
          py::arg("space_steps") = 400, py::arg("time_steps") = 200,
          "The check of explain_notes' vegas: per note, the vega to every node vol `shift` higher and lower together, "
          "which theirs add up to, and the bend, the two values less twice the one in between; on the grid of those "
          "vegas. Either is off when the fit of the local vol jumps.");
    m.def("explain_notes", &explain_notes_py, py::arg("notes"), py::arg("open"), py::arg("close"), py::arg("elapsed"),
          py::arg("space_steps") = 400, py::arg("time_steps") = 200,
          "The P&L of autocallable notes between two closes `elapsed` years apart, in the terms of explain_book plus "
          "'event', what an observation adds to them; with the cash paid, whether the note ended, and at the open its "
          "delta and gamma at a fixed vol per strike and its vega to each node, [pillar][node]. Markets as in "
          "value_notes; the close's curve holds the open's expiries.");
}
