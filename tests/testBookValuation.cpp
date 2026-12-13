// Book valuation for an execution service (#566): marks, implied vols,
// greeks, a spot x vol grid and scenarios over a book of European and
// American options and futures. Properties: the grid at zero shock is the
// mark; the greeks are the grid's finite differences; put-call parity on the
// European legs; theta is the price's change over a day; the sums add up;
// the numbers are the same bit for bit whatever the thread count.
#include <gtest/gtest.h>

#include "quantModeling/pricers/book_valuation.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <cstring>
#include <string>
#include <vector>

namespace quantModeling::book
{
    namespace
    {
        Underlying index_market()
        {
            Underlying u;
            u.key = "SPX";
            u.spot = 6000.0;
            u.rate = 0.04;
            u.dividend_yield = 0.013;
            u.vol = 0.18;
            return u;
        }

        Underlying stock_market()
        {
            Underlying u;
            u.key = "XYZ";
            u.spot = 100.0;
            u.rate_times = {0.25, 1.0, 2.0};
            u.zero_rates = {0.043, 0.041, 0.039};
            u.dividends = {{0.15, 0.8}, {0.40, 0.8}, {0.65, 0.85}, {0.90, 0.85}};
            u.vol_expiries = {0.25, 0.5, 1.0};
            u.vol_strikes = {80.0, 100.0, 120.0};
            u.vols = {0.32, 0.28, 0.26, 0.30, 0.27, 0.25, 0.29, 0.26, 0.245};
            return u;
        }

        Position option(std::string key, std::string und, bool call, Real K, Time T, bool american, Real qty,
                        Real mult = 100.0)
        {
            Position p;
            p.key = std::move(key);
            p.underlying = std::move(und);
            p.is_call = call;
            p.strike = K;
            p.expiry = T;
            p.american = american;
            p.quantity = qty;
            p.multiplier = mult;
            return p;
        }

        Position future(std::string key, std::string und, Time T, Real qty, Real mult)
        {
            Position p;
            p.key = std::move(key);
            p.underlying = std::move(und);
            p.kind = PositionKind::Future;
            p.expiry = T;
            p.quantity = qty;
            p.multiplier = mult;
            return p;
        }

        Request mixed_book()
        {
            Request r;
            r.underlyings = {index_market(), stock_market()};
            r.positions = {
                option("spx_c", "SPX", true, 6100.0, 0.08, false, -3.0),
                option("spx_p", "SPX", false, 5800.0, 0.08, false, 5.0),
                option("spx_c_long", "SPX", true, 6000.0, 0.6, false, 1.0),
                future("es", "SPX", 0.25, 2.0, 50.0),
                option("xyz_am_c", "XYZ", true, 95.0, 0.5, true, -10.0),
                option("xyz_am_p", "XYZ", false, 105.0, 0.7, true, 4.0),
                option("xyz_eu_c", "XYZ", true, 100.0, 0.5, false, 2.0),
                future("xyz_f", "XYZ", 0.5, -1.0, 100.0),
            };
            Underlying etf;
            etf.key = "ETF";
            etf.spot = 50.0;
            etf.rate = 0.04;
            etf.dividend_yield = 0.02;
            etf.vol = 0.22;
            r.underlyings.push_back(etf);
            r.positions.push_back(option("etf_am_p", "ETF", false, 52.0, 0.4, true, 7.0));
            r.grid_spot_shocks = {-0.1, -0.02, 0.0, 0.02, 0.1};
            r.grid_vol_shocks = {-0.05, 0.0, 0.05};
            r.scenarios = {{"crash", -0.2, 0.15, {}, {}}, {"rally", 0.05, -0.03, {{"XYZ", 0.08}}, {}}};
            r.settings.pde_space_steps = 400;
            r.settings.pde_time_steps = 200;
            return r;
        }

        PositionResult find(const Result &res, const std::string &key)
        {
            for (const auto &p : res.positions)
                if (p.key == key)
                    return p;
            throw std::runtime_error("no position " + key);
        }
    } // namespace

    TEST(BookValuation, MethodsFollowThePositions)
    {
        const Result res = value_book(mixed_book());
        EXPECT_EQ(find(res, "spx_c").method, "black_scholes_analytic");
        EXPECT_EQ(find(res, "es").method, "forward");
        EXPECT_EQ(find(res, "xyz_am_c").method, "pde_cash_dividends");
        EXPECT_EQ(find(res, "xyz_eu_c").method, "pde_cash_dividends");
        EXPECT_EQ(find(res, "etf_am_p").method, "american_alo");
        EXPECT_EQ(find(res, "xyz_am_c").vol_source, "surface");
        EXPECT_EQ(find(res, "spx_c").vol_source, "flat");
        for (const auto &p : res.positions)
        {
            EXPECT_TRUE(std::isfinite(p.price) && std::isfinite(p.delta) && std::isfinite(p.gamma) &&
                        std::isfinite(p.vega) && std::isfinite(p.theta))
                << p.key;
        }
    }

    TEST(BookValuation, GridAtZeroShockIsTheMark)
    {
        const Request req = mixed_book();
        const Result res = value_book(req);
        const std::size_t nv = req.grid_vol_shocks.size();
        const std::size_t zero = 2 * nv + 1; // spot shock 0, vol shock 0
        for (const auto &p : res.positions)
        {
            EXPECT_EQ(p.grid_prices[zero], p.price) << p.key;
            EXPECT_EQ(p.grid_pnl[zero], 0.0) << p.key;
        }
        for (const auto &u : res.underlyings)
            EXPECT_EQ(u.grid_pnl[zero], 0.0) << u.key;
    }

    // Delta, gamma and vega against central differences of the grid itself.
    // The closed forms: relative spot steps of 1e-4, vol steps of 1e-4. The
    // PDE: delta from +-0.3 %, gamma from +-1 %, vol +-0.1 point. An
    // American's price on a grid is smooth in the spot only beyond the cell
    // scale (at +-0.1 % its second difference is off by up to 6 % at 400
    // cells; at +-1 % by 2e-4, the h^2 truncation then dominating delta).
    TEST(BookValuation, GreeksAreTheGridsFiniteDifferences)
    {
        for (const bool pde_run : {false, true})
        {
            Request req = mixed_book();
            const Real h = pde_run ? 3e-3 : 1e-4, H = pde_run ? 1e-2 : 1e-4, dv = pde_run ? 1e-3 : 1e-4;
            req.grid_spot_shocks = {-H, -h, 0.0, h, H};
            req.grid_vol_shocks = {-dv, 0.0, dv};
            req.scenarios.clear();
            const Result res = value_book(req);
            for (const auto &p : res.positions)
            {
                const bool pde = p.method == "pde_cash_dividends";
                if (pde != pde_run)
                    continue;
                const Real S = p.underlying == "SPX" ? 6000.0 : p.underlying == "XYZ" ? 100.0
                                                                                      : 50.0;
                const auto g = [&](int i, int j)
                { return p.grid_prices[static_cast<std::size_t>(3 * i + j)]; };
                const Real fd_delta = (g(3, 1) - g(1, 1)) / (2.0 * h * S);
                const Real fd_gamma = (g(4, 1) - 2.0 * g(2, 1) + g(0, 1)) / (H * S * H * S);
                const Real fd_vega = (g(2, 2) - g(2, 0)) / (2.0 * dv) * 0.01;
                // The PDE's delta and gamma are read off its grid at the spot
                // node, its vega is a +-1 point bump.
                const Real tol_d = pde ? 3e-5 : 2e-7, tol_g = pde ? 5e-4 : 1e-5, tol_v = pde ? 5e-4 : 1e-6;
                EXPECT_NEAR(p.delta, fd_delta, tol_d) << p.key;
                if (p.method != "forward")
                {
                    EXPECT_NEAR(p.gamma, fd_gamma, tol_g * std::abs(fd_gamma)) << p.key;
                    EXPECT_NEAR(p.vega, fd_vega, tol_v * std::abs(fd_vega)) << p.key;
                }
            }
        }
    }

    // Theta (per calendar day) against the price one day later at the same
    // spot and vol, the ex-dates as fixed calendar dates.
    TEST(BookValuation, ThetaIsTheDaysDecay)
    {
        const Request req = mixed_book();
        const Real eps = 1e-3 / 365.0; // a thousandth of a day, central
        const auto shifted = [&](Real dt)
        {
            Request r = req;
            r.grid_spot_shocks.clear();
            r.scenarios.clear();
            for (Position &p : r.positions)
            {
                p.expiry -= dt;
                p.vol = 0.0; // set below from the base implied vol
            }
            for (Underlying &u : r.underlyings)
                for (CashDividend &d : u.dividends)
                    d.time -= dt;
            return r;
        };
        const Result base = value_book(req);
        Request up = shifted(eps), dn = shifted(-eps);
        for (std::size_t i = 0; i < req.positions.size(); ++i)
        {
            const PositionResult &b = base.positions[i];
            up.positions[i].vol = dn.positions[i].vol = b.implied_vol;
            // Hold each position's rate: a market of its own with a flat rate.
            for (Request *r : {&up, &dn})
            {
                Underlying u = *std::find_if(r->underlyings.begin(), r->underlyings.end(), [&](const Underlying &x)
                                             { return x.key == req.positions[i].underlying; });
                u.key = "pos" + std::to_string(i);
                u.rate_times.clear();
                u.zero_rates.clear();
                u.rate = b.rate;
                r->underlyings.push_back(u);
                r->positions[i].underlying = u.key;
            }
        }
        const Result ru = value_book(up), rd = value_book(dn);
        for (std::size_t i = 0; i < req.positions.size(); ++i)
        {
            const PositionResult &b = base.positions[i];
            if (b.method == "pde_cash_dividends")
                continue; // a day's shift moves the PDE's time grid: checked against the closed forms only
            const Real fd = (ru.positions[i].price - rd.positions[i].price) / (2.0 * eps) / 365.0;
            EXPECT_NEAR(b.theta, fd, 1e-6 * std::max(1.0, std::abs(fd))) << b.key;
        }
    }

    TEST(BookValuation, PutCallParityOnEuropeanLegs)
    {
        for (const char *und : {"SPX", "XYZ"})
        {
            Request req = mixed_book();
            const bool spx = std::string(und) == "SPX";
            const Real K = spx ? 6050.0 : 98.0;
            const Time T = spx ? 0.3 : 0.8;
            req.positions = {option("c", und, true, K, T, false, 1.0), option("p", und, false, K, T, false, 1.0)};
            req.positions[1].vol = req.positions[0].vol = 0.23;
            const Result res = value_book(req);
            const auto c = find(res, "c");
            const auto p = find(res, "p");
            const Real parity = std::exp(-c.rate * T) * (c.forward - K);
            EXPECT_NEAR(c.price - p.price, parity, 1e-9 * (spx ? 6000.0 : 100.0)) << und;
            if (spx) // the closed form's deltas: e^{-qT}
            {
                EXPECT_NEAR(c.delta - p.delta, std::exp(-0.013 * T), 1e-12);
            }
        }
    }

    TEST(BookValuation, AggregatesAddUpAndUseTheDollarConventions)
    {
        const Request req = mixed_book();
        const Result res = value_book(req);
        for (const auto &p : res.positions)
        {
            const Position &pos = *std::find_if(req.positions.begin(), req.positions.end(), [&](const Position &x)
                                                { return x.key == p.key; });
            const Underlying &u = *std::find_if(req.underlyings.begin(), req.underlyings.end(),
                                                [&](const Underlying &x)
                                                { return x.key == pos.underlying; });
            const Real units = pos.quantity * pos.multiplier;
            EXPECT_DOUBLE_EQ(p.dollars.delta_dollars, p.delta * units * u.spot);
            EXPECT_DOUBLE_EQ(p.dollars.gamma_shares_1pct, p.gamma * units * 0.01 * u.spot);
            EXPECT_DOUBLE_EQ(p.dollars.vega_dollars, p.vega * units);
            EXPECT_DOUBLE_EQ(p.dollars.theta_dollars, p.theta * units);
        }
        DollarRisk total;
        std::vector<Real> scen(req.scenarios.size(), 0.0);
        for (const auto &u : res.underlyings)
        {
            DollarRisk s;
            std::vector<Real> grid(u.grid_pnl.size(), 0.0);
            for (const auto &p : res.positions)
                if (p.underlying == u.key)
                {
                    s.delta_shares += p.dollars.delta_shares;
                    s.vega_dollars += p.dollars.vega_dollars;
                    for (std::size_t k = 0; k < grid.size(); ++k)
                        grid[k] += p.grid_pnl[k];
                }
            EXPECT_NEAR(u.dollars.delta_shares, s.delta_shares, 1e-9 * (1.0 + std::abs(s.delta_shares)));
            EXPECT_NEAR(u.dollars.vega_dollars, s.vega_dollars, 1e-9 * (1.0 + std::abs(s.vega_dollars)));
            for (std::size_t k = 0; k < grid.size(); ++k)
                EXPECT_NEAR(u.grid_pnl[k], grid[k], 1e-9 * (1.0 + std::abs(grid[k])));
            total.delta_dollars += u.dollars.delta_dollars;
            for (std::size_t k = 0; k < scen.size(); ++k)
                scen[k] += u.scenario_pnl[k];
        }
        EXPECT_DOUBLE_EQ(res.total.dollars.delta_dollars, total.delta_dollars);
        for (std::size_t k = 0; k < scen.size(); ++k)
            EXPECT_DOUBLE_EQ(res.total.scenario_pnl[k], scen[k]);
        // The per-underlying override: XYZ rallies 8 %, the others 5 %.
        const auto f = find(res, "xyz_f");
        const Real F1 = value_book([&]
                                   {
                                       Request r = req;
                                       r.underlyings[1].spot *= 1.08;
                                       return r; }())
                            .positions[7]
                            .price;
        EXPECT_NEAR(f.scenario_pnl[1], (F1 - f.price) * -100.0, 1e-9);
    }

    // The same numbers, bit for bit, on 1, 3 and 8 threads.
    TEST(BookValuation, DeterministicWhateverTheThreads)
    {
        Request req = mixed_book();
        for (int k = 0; k < 3; ++k) // a larger book: 27 positions
            for (std::size_t i = 0; i < 9; ++i)
            {
                Position p = req.positions[i];
                p.key += "_" + std::to_string(k);
                p.strike *= p.kind == PositionKind::Option ? 1.0 + 0.01 * (k + 1) : 1.0;
                req.positions.push_back(p);
            }
        std::vector<Result> runs;
        for (int t : {1, 3, 8})
        {
            req.settings.threads = t;
            runs.push_back(value_book(req));
        }
        const auto same = [](Real a, Real b)
        { return std::memcmp(&a, &b, sizeof(Real)) == 0; };
        for (std::size_t r = 1; r < runs.size(); ++r)
        {
            ASSERT_EQ(runs[r].positions.size(), runs[0].positions.size());
            for (std::size_t i = 0; i < runs[0].positions.size(); ++i)
            {
                const auto &a = runs[0].positions[i], &b = runs[r].positions[i];
                EXPECT_TRUE(same(a.price, b.price) && same(a.delta, b.delta) && same(a.gamma, b.gamma) &&
                            same(a.vega, b.vega) && same(a.theta, b.theta) && same(a.implied_vol, b.implied_vol))
                    << a.key;
                for (std::size_t k = 0; k < a.grid_prices.size(); ++k)
                    EXPECT_TRUE(same(a.grid_prices[k], b.grid_prices[k])) << a.key;
            }
            for (std::size_t k = 0; k < runs[0].total.grid_pnl.size(); ++k)
                EXPECT_TRUE(same(runs[0].total.grid_pnl[k], runs[r].total.grid_pnl[k]));
            EXPECT_TRUE(same(runs[0].total.dollars.vega_dollars, runs[r].total.dollars.vega_dollars));
        }
    }

    // A mark gives back the vol that produced it, with each pricer.
    TEST(BookValuation, ImpliedVolFromTheMark)
    {
        Request req = mixed_book();
        req.grid_spot_shocks.clear();
        req.scenarios.clear();
        for (Position &p : req.positions)
            p.vol = 0.2345;
        const Result truth = value_book(req);
        for (std::size_t i = 0; i < req.positions.size(); ++i)
        {
            req.positions[i].vol.reset();
            req.positions[i].mark = truth.positions[i].price;
        }
        const Result res = value_book(req);
        for (std::size_t i = 0; i < req.positions.size(); ++i)
        {
            const auto &p = res.positions[i];
            if (p.method == "forward")
                continue;
            EXPECT_EQ(p.vol_source, "mark");
            EXPECT_NEAR(p.implied_vol, 0.2345, 1e-9) << p.key;
            EXPECT_NEAR(p.price, *req.positions[i].mark, 1e-10 * std::max(1.0, p.price)) << p.key;
        }
        // A mark below the option's floor has no vol: the book is refused.
        req.positions[0].mark = 0.0;
        req.positions[1].mark = -1.0;
        EXPECT_THROW(value_book(req), InvalidInput);
    }

    TEST(BookValuation, SurfaceReadsItsNodesAndTotalVarianceBetween)
    {
        Request req = mixed_book();
        req.grid_spot_shocks.clear();
        req.scenarios.clear();
        req.positions = {option("a", "XYZ", true, 100.0, 0.5, false, 1.0),
                         option("b", "XYZ", true, 110.0, 0.75, false, 1.0),
                         option("c", "XYZ", true, 70.0, 2.0, false, 1.0)};
        const Result res = value_book(req);
        EXPECT_DOUBLE_EQ(res.positions[0].implied_vol, 0.27);
        const Real s05 = 0.5 * (0.27 + 0.25), s10 = 0.5 * (0.26 + 0.245);
        const Real w = 0.5 * (s05 * s05 * 0.5 + s10 * s10 * 1.0);
        EXPECT_NEAR(res.positions[1].implied_vol, std::sqrt(w / 0.75), 1e-15);
        EXPECT_DOUBLE_EQ(res.positions[2].implied_vol, 0.29);
    }

    TEST(BookValuation, RefusesWhatItCannotValue)
    {
        Request req = mixed_book();
        req.positions[0].expiry = 0.0;
        EXPECT_THROW(value_book(req), InvalidInput);
        req = mixed_book();
        req.positions[0].underlying = "NOPE";
        EXPECT_THROW(value_book(req), InvalidInput);
        req = mixed_book();
        req.positions[1].key = req.positions[0].key;
        EXPECT_THROW(value_book(req), InvalidInput);
        req = mixed_book();
        req.underlyings[0].vol = 0.0;
        EXPECT_THROW(value_book(req), InvalidInput);
    }

    TEST(BookValuation, CanonicalRequestIdentifiesTheInputs)
    {
        const Request a = mixed_book();
        Request b = a;
        b.settings.threads = 8;
        EXPECT_EQ(canonical_request(a), canonical_request(b));
        EXPECT_EQ(fnv1a64_hex(canonical_request(a)), fnv1a64_hex(canonical_request(b)));
        b.positions[3].quantity = std::nextafter(b.positions[3].quantity, 1e9);
        EXPECT_NE(fnv1a64_hex(canonical_request(a)), fnv1a64_hex(canonical_request(b)));
        EXPECT_EQ(fnv1a64_hex(""), "cbf29ce484222325");
        EXPECT_EQ(fnv1a64_hex("a"), "af63dc4c8601ec8c");
    }

    TEST(BookDates, NewYorkSettlementAndUtcInstants)
    {
        // Winter (EST, UTC-5) and summer (EDT, UTC-4), and the switch days.
        EXPECT_EQ(new_york_seconds("2026-12-18", "PM"), utc_seconds("2026-12-18T21:00:00Z"));
        EXPECT_EQ(new_york_seconds("2026-07-17", "AM"), utc_seconds("2026-07-17T13:30:00Z"));
        EXPECT_EQ(new_york_seconds("2026-03-08", "PM"), utc_seconds("2026-03-08T20:00:00Z")); // 2nd Sunday of March
        EXPECT_EQ(new_york_seconds("2026-03-07", "PM"), utc_seconds("2026-03-07T21:00:00Z"));
        EXPECT_EQ(new_york_seconds("2026-11-01", "AM"), utc_seconds("2026-11-01T14:30:00Z")); // 1st Sunday of November
        EXPECT_EQ(new_york_seconds("2026-10-31", "15:15"), utc_seconds("2026-10-31T19:15:00Z"));
        EXPECT_EQ(utc_seconds("2026-12-13T10:00:00+01:00"), utc_seconds("2026-12-13T09:00:00Z"));
        EXPECT_DOUBLE_EQ(utc_seconds("2026-12-13T09:00:00.5Z") - utc_seconds("2026-12-13T09:00:00Z"), 0.5);
        EXPECT_DOUBLE_EQ(year_fraction(utc_seconds("2026-01-01T00:00Z"), utc_seconds("2027-01-01T00:00Z")), 1.0);
        EXPECT_THROW(utc_seconds("2026-12-13 09:00"), InvalidInput);
        EXPECT_THROW(utc_seconds("2026-12-13T09:00:00"), InvalidInput); // no offset
        EXPECT_THROW(new_york_seconds("2026-12-18", "noon"), InvalidInput);
    }

} // namespace quantModeling::book
