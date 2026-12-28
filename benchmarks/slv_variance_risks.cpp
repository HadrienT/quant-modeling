// Issue #908: the risks to v0, kappa, theta, xi and rho under SLV, the leverage
// held, against a finite-difference reference. On a frozen market, on the CPU.
//
//   qm_slv_variance_risks_bench [key=value...]
//     product [cliquet|athena|athena-smooth, cliquet]   the library's defaults,
//             started on the valuation date; athena-smooth: the greeks run's
//             thresholds, +- 5 % of the initial level
//     model [slv|heston, slv]     heston: a leverage of 1
//     run [pde|mc, pde]
//     market [benchmarks/data/slv_spy_2026-12-04.txt] threads [4]
//     v0 kappa theta xi rho       default: the market file's fit
//   pde: nx [400] nv [100] steps [120] (a year, plus the leverage's breaks)
//        refs [36] (levels of a quarter's first fixing) bump [0.02]
//        bump: half of it, absolute, for rho; the mc run's own are 0.1 of each
//        parameter and 0.1 for rho, so bump=0.1 and, for rho, 0.2 compare alike
//   mc:  scheme [qe|euler, qe] steps [504] paths [65536] seeds [8] first [1]
//        the library's own bumps (variance_parameter_risks_crn), 10 %
//
// The PDE is written here, apart from the library's: x = ln(S / F(t)), a sinh
// grid around the money, modified Craig-Sneyd (in 't Hout & Foulon, "ADI finite
// difference schemes for option pricing in the Heston model with correlation",
// Int. J. Numer. Anal. Model. 7(2), 2010), four implicit quarter steps after
// each date. It shares with the library the leverage (calibrated as the site's)
// and nothing else. The cliquet is a sum of four quarterly payoffs of S / S_ref:
// under a leverage each quarter depends on S_ref, so it is solved for `refs`
// levels of it, each on a grid centred on that level, and the values at
// S = S_ref, a function of (S_ref, v), are carried back to today.

#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace qm = quantModeling;
using Vec = std::vector<double>;

namespace
{
    /// The natural cubic spline through (x, y), flat outside.
    struct Spline
    {
        Vec x, y, m;
        Spline(Vec x_, Vec y_)
            : x(std::move(x_)), y(std::move(y_)), m(x.size(), 0.0)
        {
            const std::size_t n = x.size();
            Vec c(n, 0.0), d(n, 0.0);
            for (std::size_t i = 1; i + 1 < n; ++i)
            {
                const double a = x[i] - x[i - 1], b = x[i + 1] - x[i];
                const double r = 6.0 * ((y[i + 1] - y[i]) / b - (y[i] - y[i - 1]) / a);
                const double w = 2.0 * (a + b) - a * c[i - 1];
                c[i] = b / w, d[i] = (r - a * d[i - 1]) / w;
            }
            for (std::size_t i = n - 1; i-- > 1;)
                m[i] = d[i] - c[i] * m[i + 1];
        }
        double operator()(double t) const
        {
            t = std::clamp(t, x.front(), x.back());
            const std::size_t i = std::clamp<std::size_t>(
                static_cast<std::size_t>(std::upper_bound(x.begin(), x.end(), t) - x.begin()), 1, x.size() - 1);
            const double h = x[i] - x[i - 1], a = (x[i] - t) / h, b = 1.0 - a;
            return a * y[i - 1] + b * y[i] + ((a * a * a - a) * m[i - 1] + (b * b * b - b) * m[i]) * h * h / 6.0;
        }
    };

    struct World
    {
        qm::ForwardCurve curve;
        qm::HestonParams h;
        const qm::SLVLeverageGrid *lev = nullptr; ///< none: 1

        /// L at time t (a staircase in t, linear in S), floored as the paths read it.
        double leverage(std::size_t col, double S) const
        {
            const auto &K = lev->K_grid;
            const std::size_t nT = lev->T_grid.size();
            S = std::clamp(S, K.front(), K.back());
            const std::size_t i = std::clamp<std::size_t>(
                static_cast<std::size_t>(std::upper_bound(K.begin(), K.end(), S) - K.begin()), 1, K.size() - 1);
            const double w = (S - K[i - 1]) / (K[i] - K[i - 1]);
            return std::max((1.0 - w) * lev->leverage[(i - 1) * nT + col] + w * lev->leverage[i * nT + col], 1e-4);
        }
        std::size_t column(double t) const
        {
            const auto &T = lev->T_grid;
            const auto j = static_cast<std::size_t>(std::lower_bound(T.begin(), T.end(), t) - T.begin());
            return std::min(j, T.size() - 1) - (j > 0 ? 1 : 0);
        }
    };

    /// Values on (v, x), v-major.
    struct Solver
    {
        const World &w;
        double centre; ///< the grid's x = 0 is ln(S / F) = centre
        double max_dt;
        Vec x, v;
        std::size_t nx, nv;
        Vec d1l, d1d, d1u, d2l, d2d, d2u; ///< x: first and second differences
        Vec e1l, e1d, e1u, gl, gd, gu;    ///< v: first difference, generator

        Solver(const World &world, double c, double half_width, double conc, std::size_t n_x, std::size_t n_v,
               double dt)
            : w(world), centre(c), max_dt(dt), nx(n_x + 1), nv(n_v + 1)
        {
            const double top = std::asinh(half_width / conc);
            for (std::size_t i = 0; i < nx; ++i)
                x.push_back(conc * std::sinh(top * (2.0 * static_cast<double>(i) / static_cast<double>(n_x) - 1.0)));
            const double v_max = 5.0, vc = v_max / 10000.0, vt = std::asinh(v_max / vc);
            for (std::size_t j = 0; j < nv; ++j)
                v.push_back(vc * std::sinh(vt * static_cast<double>(j) / static_cast<double>(n_v)));
            for (Vec *a : {&d1l, &d1d, &d1u, &d2l, &d2d, &d2u})
                a->assign(nx, 0.0);
            for (std::size_t i = 1; i + 1 < nx; ++i)
                stencil(x, i, d1l[i], d1d[i], d1u[i], d2l[i], d2d[i], d2u[i]);
            for (Vec *a : {&e1l, &e1d, &e1u, &gl, &gd, &gu})
                a->assign(nv, 0.0);
            const auto &h = w.h;
            for (std::size_t j = 1; j + 1 < nv; ++j)
            {
                double a, b, c2;
                stencil(v, j, e1l[j], e1d[j], e1u[j], a, b, c2);
                const double mu = h.kappa * (h.theta - v[j]), s = 0.5 * h.xi * h.xi * v[j];
                gl[j] = mu * e1l[j] + s * a, gd[j] = mu * e1d[j] + s * b, gu[j] = mu * e1u[j] + s * c2;
            }
            gu[0] = h.kappa * h.theta / (v[1] - v[0]), gd[0] = -gu[0]; // the PDE itself at v = 0
            const double k = v[nv - 1] - v[nv - 2];
            gl[nv - 1] = h.xi * h.xi * v[nv - 1] / (k * k), gd[nv - 1] = -gl[nv - 1]; // no slope at the top
        }

        static void stencil(const Vec &g, std::size_t i, double &al, double &ad, double &au, double &bl, double &bd,
                            double &bu)
        {
            const double m = g[i] - g[i - 1], p = g[i + 1] - g[i];
            al = -p / (m * (m + p)), ad = (p - m) / (m * p), au = m / (p * (m + p));
            bl = 2.0 / (m * (m + p)), bd = -2.0 / (m * p), bu = 2.0 / (p * (m + p));
        }

        /// The mean of f over node i's cell.
        double cell(std::size_t i, const std::function<double(double)> &f) const
        {
            const double a = i ? 0.5 * (x[i - 1] + x[i]) : x[i], b = i + 1 < nx ? 0.5 * (x[i] + x[i + 1]) : x[i];
            double s = 0.0;
            for (int k = 0; k < 64; ++k)
                s += f(centre + a + (b - a) * (k + 0.5) / 64.0);
            return s / 64.0;
        }

        void step(Vec &u, double t1, double t0, bool implicit) const
        {
            const double dt = t1 - t0, tm = 0.5 * (t0 + t1), th = (implicit ? 1.0 : 1.0 / 3.0) * dt;
            const std::size_t n = nx * nv;
            Vec L(nx, 1.0);
            if (w.lev)
            {
                const std::size_t col = w.column(tm);
                const double F = w.curve.forward(tm);
                for (std::size_t i = 0; i < nx; ++i)
                    L[i] = w.leverage(col, F * std::exp(centre + x[i]));
            }
            const auto a0 = [&](const Vec &f)
            {
                Vec g(n, 0.0), out(n, 0.0);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 1; i + 1 < nx; ++i)
                        g[j * nx + i] = d1l[i] * f[j * nx + i - 1] + d1d[i] * f[j * nx + i] + d1u[i] * f[j * nx + i + 1];
                for (std::size_t j = 1; j + 1 < nv; ++j)
                    for (std::size_t i = 1; i + 1 < nx; ++i)
                        out[j * nx + i] = w.h.rho * w.h.xi * v[j] * L[i] *
                                          (e1l[j] * g[(j - 1) * nx + i] + e1d[j] * g[j * nx + i] + e1u[j] * g[(j + 1) * nx + i]);
                return out;
            };
            const auto a1 = [&](const Vec &f)
            {
                Vec out(n, 0.0);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 1; i + 1 < nx; ++i)
                        out[j * nx + i] = 0.5 * L[i] * L[i] * v[j] *
                                          ((d2l[i] - d1l[i]) * f[j * nx + i - 1] + (d2d[i] - d1d[i]) * f[j * nx + i] +
                                           (d2u[i] - d1u[i]) * f[j * nx + i + 1]);
                return out;
            };
            const auto a2 = [&](const Vec &f)
            {
                Vec out(n);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                        out[j * nx + i] = gd[j] * f[j * nx + i] + (j ? gl[j] * f[(j - 1) * nx + i] : 0.0) +
                                          (j + 1 < nv ? gu[j] * f[(j + 1) * nx + i] : 0.0);
                return out;
            };
            const auto sweep = [&](Vec y, const Vec &f1, const Vec &f2)
            {
                Vec c(nx), cv(nv);
                for (std::size_t j = 0; j < nv; ++j) // along x
                {
                    double *r = &y[j * nx];
                    for (std::size_t i = 0; i < nx; ++i)
                        r[i] -= th * f1[j * nx + i];
                    c[0] = 0.0;
                    for (std::size_t i = 1; i + 1 < nx; ++i)
                    {
                        const double s = -th * 0.5 * L[i] * L[i] * v[j];
                        const double lo = s * (d2l[i] - d1l[i]), m = 1.0 / (1.0 + s * (d2d[i] - d1d[i]) - lo * c[i - 1]);
                        c[i] = s * (d2u[i] - d1u[i]) * m;
                        r[i] = (r[i] - lo * r[i - 1]) * m;
                    }
                    for (std::size_t i = nx - 1; i-- > 1;)
                        r[i] -= c[i] * r[i + 1];
                }
                for (std::size_t k = 0; k < n; ++k)
                    y[k] -= th * f2[k];
                for (std::size_t j = 0; j < nv; ++j) // along v
                {
                    const double lo = -th * gl[j], m = 1.0 / (1.0 - th * gd[j] - (j ? lo * cv[j - 1] : 0.0));
                    cv[j] = -th * gu[j] * m;
                    for (std::size_t i = 0; i < nx; ++i)
                        y[j * nx + i] = (y[j * nx + i] - (j ? lo * y[(j - 1) * nx + i] : 0.0)) * m;
                }
                for (std::size_t j = nv - 1; j-- > 0;)
                    for (std::size_t i = 0; i < nx; ++i)
                        y[j * nx + i] -= cv[j] * y[(j + 1) * nx + i];
                return y;
            };
            const Vec f0 = a0(u), f1 = a1(u), f2 = a2(u);
            Vec y0 = u;
            for (std::size_t k = 0; k < n; ++k)
                y0[k] += dt * (f0[k] + f1[k] + f2[k]);
            Vec y = sweep(y0, f1, f2);
            if (!implicit)
            {
                const Vec g0 = a0(y), g1 = a1(y), g2 = a2(y);
                for (std::size_t k = 0; k < n; ++k)
                    y0[k] += th * (g0[k] - f0[k]) +
                             (0.5 * dt - th) * ((g0[k] + g1[k] + g2[k]) - (f0[k] + f1[k] + f2[k]));
                y = sweep(std::move(y0), f1, f2);
            }
            const double df = w.curve.discount(t1) / w.curve.discount(t0);
            for (std::size_t k = 0; k < n; ++k)
                u[k] = y[k] * df;
        }

        /// From t1 back to t0, landing on the leverage's breaks.
        void back(Vec &u, double t0, double t1) const
        {
            Vec pts{t0, t1};
            if (w.lev)
                for (const double t : w.lev->T_grid)
                    if (t > t0 + 1e-9 && t < t1 - 1e-9)
                        pts.push_back(t);
            std::sort(pts.begin(), pts.end());
            bool first = true;
            for (std::size_t k = pts.size() - 1; k > 0; --k)
            {
                const int m = std::max(static_cast<int>(std::ceil((pts[k] - pts[k - 1]) / max_dt - 1e-9)), 1);
                const double h = (pts[k] - pts[k - 1]) / m;
                for (int s = 0; s < m; ++s)
                {
                    const double b = pts[k] - s * h;
                    if (first)
                        for (int q = 0; q < 4; ++q)
                            step(u, b - 0.25 * q * h, b - 0.25 * (q + 1) * h, true);
                    else
                        step(u, b, b - h, false);
                    first = false;
                }
            }
        }

        Vec column_at(const Vec &u, std::size_t i) const
        {
            Vec c(nv);
            for (std::size_t j = 0; j < nv; ++j)
                c[j] = u[j * nx + i];
            return c;
        }
        Vec row(const Vec &u, std::size_t j) const
        {
            return Vec(u.begin() + static_cast<std::ptrdiff_t>(j * nx), u.begin() + static_cast<std::ptrdiff_t>((j + 1) * nx));
        }
    };

    struct Grid
    {
        std::size_t nx, nv, refs;
        double dt;
    };

    double cliquet(const World &w, const Vec &dates, const Grid &g)
    {
        Solver carry(w, 0.0, 1.5, 0.3, g.nx, g.nv, g.dt);
        const std::size_t mid = g.nx / 2;
        Vec W(carry.nx * carry.nv, 0.0);
        for (std::size_t k = dates.size(); k-- > 0;)
        {
            const double t0 = k ? dates[k - 1] : 0.0, t1 = dates[k];
            const double ratio = w.curve.forward(t1) / w.curve.forward(t0);
            // every return is paid at the last date
            const double paid = 1000.0 * w.curve.discount(dates.back()) / w.curve.discount(t1);
            Vec levels{0.0};
            if (k)
            {
                levels.clear();
                for (std::size_t m = 0; m < g.refs; ++m)
                    levels.push_back(-0.75 + 1.15 * static_cast<double>(m) / static_cast<double>(g.refs - 1));
            }
            std::vector<Vec> at(levels.size());
            for (std::size_t m = 0; m < levels.size(); ++m)
            {
                const Solver s(w, levels[m], 1.2, 0.04, g.nx, g.nv, g.dt);
                Vec u(s.nx * s.nv);
                for (std::size_t i = 0; i < s.nx; ++i)
                {
                    const double p = s.cell(i, [&](double y)
                                            { return paid * std::clamp(std::exp(y - levels[m]) * ratio - 1.0, 0.0, 0.03); });
                    for (std::size_t j = 0; j < s.nv; ++j)
                        u[j * s.nx + i] = p;
                }
                s.back(u, t0, t1);
                at[m] = s.column_at(u, mid);
            }
            if (k + 1 < dates.size())
                carry.back(W, t0, t1);
            for (std::size_t j = 0; j < carry.nv; ++j)
            {
                if (!k)
                {
                    W[j * carry.nx + mid] += at[0][j];
                    continue;
                }
                Vec y;
                for (const Vec &a : at)
                    y.push_back(a[j]);
                const Spline f(levels, y);
                for (std::size_t i = 0; i < carry.nx; ++i)
                    W[j * carry.nx + i] += f(carry.x[i]);
            }
        }
        return Spline(carry.v, carry.column_at(W, mid))(w.h.v0);
    }

    double athena(const World &w, const Vec &dates, const Grid &g, double eps)
    {
        const Solver s(w, 0.0, 2.5, 0.3, g.nx, g.nv, g.dt);
        const double S0 = w.curve.forward(0.0);
        const auto above = [&](double gap)
        { return eps > 0.0 ? std::clamp((gap + eps) / (2.0 * eps), 0.0, 1.0) : (gap >= 0.0 ? 1.0 : 0.0); };
        Vec u(s.nx * s.nv, 0.0);
        for (std::size_t k = dates.size(); k-- > 0;)
        {
            const double F = w.curve.forward(dates[k]) / S0, paid = 1000.0 * (1.0 + 0.08 * static_cast<double>(k + 1));
            Vec next(u.size());
            for (std::size_t j = 0; j < s.nv; ++j)
            {
                const Spline after(s.x, s.row(u, j));
                for (std::size_t i = 0; i < s.nx; ++i)
                    next[j * s.nx + i] =
                        s.cell(i, [&](double y)
                               {
                                   const double p = std::exp(y) * F, called = above(p - 1.0), kept = above(p - 0.6);
                                   const double rest = k + 1 == dates.size() ? 1000.0 * (kept + (1.0 - kept) * p) : after(y);
                                   return called * paid + (1.0 - called) * rest; });
            }
            u = std::move(next);
            s.back(u, k ? dates[k - 1] : 0.0, dates[k]);
        }
        return Spline(s.v, s.column_at(u, g.nx / 2))(w.h.v0);
    }

    const char *const kCliquet = "2026-12-04\n    ref = spot()\n    total = 0\n"
                                 "2027-03-05  2027-06-05  2027-09-03\n"
                                 "    total = total + min(max(spot() / ref - 1, 0), 0.03)\n    ref = spot()\n"
                                 "2027-12-04\n    total = total + min(max(spot() / ref - 1, 0), 0.03)\n"
                                 "    pays 1000 * total\n";
    const char *const kAthena =
        "2026-12-04\n    s0 = spot()\n    alive = 1\n"
        "2027-12-04\n    if spot() >= s0 then\n        pays 1080\n        alive = 0\n    endIf\n"
        "2028-12-04\n    if spot() >= s0 then\n        pays alive * 1160\n        alive = 0\n    endIf\n"
        "2029-12-04\n    if spot() >= s0 then\n        pays alive * 1240\n    else\n"
        "        if spot() < 0.6 * s0 then pays alive * 1000 * spot() / s0 else pays alive * 1000 endIf\n    endIf\n";

    struct Param
    {
        const char *name;
        double qm::HestonParams::*field;
    };
    const std::array<Param, 5> kParams{{{"v0", &qm::HestonParams::v0},
                                        {"kappa", &qm::HestonParams::kappa},
                                        {"theta", &qm::HestonParams::theta},
                                        {"xi", &qm::HestonParams::xi},
                                        {"rho", &qm::HestonParams::rho}}};
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::map<std::string, std::string> kv{
        {"product", "cliquet"}, {"model", "slv"}, {"run", "pde"}, {"market", "benchmarks/data/slv_spy_2026-12-04.txt"}, {"threads", "4"}, {"v0", ""}, {"kappa", ""}, {"theta", ""}, {"xi", ""}, {"rho", ""}, {"nx", "400"}, {"nv", "100"}, {"steps", ""}, {"refs", "36"}, {"bump", "0.02"}, {"scheme", "qe"}, {"paths", "65536"}, {"seeds", "8"}, {"first", "1"}};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const std::size_t eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s (see the header comment)\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    const bool cliq = kv["product"] == "cliquet", smooth = kv["product"] == "athena-smooth", slv = kv["model"] == "slv";
    if (!cliq && !smooth && kv["product"] != "athena")
        return std::fprintf(stderr, "unknown product\n"), 2;
    const auto m = qm_bench::read_fixture(kv["market"]);
    qm::HestonParams h = m.heston;
    for (const Param &p : kParams)
        if (!kv[p.name].empty())
            h.*p.field = std::stod(kv[p.name]);

    // The site's calibration (stochastic_vol._calibrate): 400 x 200 a year,
    // one corrector pass, every other spot kept.
    std::optional<qm::SLVLeverageGrid> lev;
    if (slv)
    {
        qm::SLVPdeCalibrationSettings cal;
        cal.x_intervals = 400, cal.steps_per_year = 200, cal.x_concentration = 0.5, cal.corrector_iterations = 1;
        const auto fine = qm::calibrate_slv_leverage_pde(m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc,
                                                         cal, &*m.curve);
        lev = fine;
        lev->K_grid.clear(), lev->leverage.clear();
        const std::size_t nT = fine.T_grid.size(), nK = fine.K_grid.size();
        for (std::size_t i = 0; i < nK; i += (i + 2 < nK || i + 1 == nK) ? 2 : 1)
        {
            lev->K_grid.push_back(fine.K_grid[i]);
            for (std::size_t j = 0; j < nT; ++j)
                lev->leverage.push_back(fine.leverage[i * nT + j]);
        }
    }
    const int threads = std::stoi(kv["threads"]);
    std::printf("%s %s, %s: v0 %.6g kappa %.6g theta %.6g xi %.6g rho %.6g (2 kappa theta / xi^2 = %.2f)\n",
                m.name.c_str(), kv["product"].c_str(), kv["model"].c_str(), h.v0, h.kappa, h.theta, h.xi, h.rho,
                2.0 * h.kappa * h.theta / (h.xi * h.xi));
    if (kv["run"] == "pde")
    {
        const std::string steps = kv["steps"].empty() ? "120" : kv["steps"];
        const Grid g{std::stoul(kv["nx"]), std::stoul(kv["nv"]), std::stoul(kv["refs"]), 1.0 / std::stod(steps)};
        const Vec dates = cliq ? Vec{91 / 365.0, 183 / 365.0, 273 / 365.0, 1.0} : Vec{1.0, 731 / 365.0, 1096 / 365.0};
        const double rel = std::stod(kv["bump"]);
        const auto bump = [&](std::size_t p)
        { return kParams[p].field == &qm::HestonParams::rho ? 0.5 * rel : rel * std::fabs(h.*kParams[p].field); };
        Vec price(11);
        std::atomic<std::size_t> next{0};
        std::vector<std::thread> pool;
        for (int k = 0; k < threads; ++k)
            pool.emplace_back([&]
                              {
                for (std::size_t i; (i = next++) < price.size();)
                {
                    World w{*m.curve, h, lev ? &*lev : nullptr};
                    if (i)
                        w.h.*kParams[(i - 1) / 2].field += (i % 2 ? 1.0 : -1.0) * bump((i - 1) / 2);
                    price[i] = cliq ? cliquet(w, dates, g) : athena(w, dates, g, smooth ? 0.05 : 0.0);
                } });
        for (auto &t : pool)
            t.join();
        std::printf("pde %zu x %zu, %s steps a year, %zu levels: price %.5f\n", g.nx, g.nv, steps.c_str(), g.refs, price[0]);
        for (std::size_t p = 0; p < 5; ++p)
            std::printf("  %-6s %12.4f\n", kParams[p].name, (price[1 + 2 * p] - price[2 + 2 * p]) / (2.0 * bump(p)));
        return 0;
    }
    const int steps = kv["steps"].empty() ? 504 : std::stoi(kv["steps"]), seeds = std::stoi(kv["seeds"]);
    qm::scripting::ScriptModelSpec spec;
    spec.model = kv["model"];
    spec.spot = m.spot;
    spec.forward_curve = m.curve;
    spec.heston = h;
    spec.max_dt = 1.0 / steps;
    spec.variance_scheme = kv["scheme"] == "qe" ? qm::mc::VarianceScheme::QE : qm::mc::VarianceScheme::Euler;
    if (lev)
        spec.K_grid = lev->K_grid, spec.T_grid = lev->T_grid, spec.leverage_flat = lev->leverage;
    qm::ScriptSettings set;
    set.fuzzy = smooth;
    set.default_eps = smooth ? 0.05 * m.spot : 0.0;
    const qm::Date start = qm::Date::from_iso("2026-12-04");
    const qm::ScriptedProduct<qm::Real> product(cliq ? kCliquet : kAthena, qm::ValuationContext{start}, set, {{start, {m.spot}}});
    qm::ThreadPool pool;
    if (threads > 1)
        pool.start(static_cast<std::size_t>(threads - 1));
    std::array<double, 5> s1{}, s2{}, rep{};
    for (int k = 0; k < seeds; ++k)
    {
        qm::PricingSettings ps;
        ps.mc_paths = std::stoi(kv["paths"]);
        ps.mc_seed = std::stoi(kv["first"]) + k;
        ps.mc_device = qm::ComputeDevice::Cpu;
        std::string why;
        const auto r = qm::variance_parameter_risks_crn(product, spec, ps, &pool, why);
        if (!r)
            return std::fprintf(stderr, "%s\n", why.c_str()), 1;
        for (std::size_t p = 0; p < 5; ++p)
            s1[p] += r->values[p], s2[p] += r->values[p] * r->values[p], rep[p] += r->std_errors[p] * r->std_errors[p];
    }
    std::printf("mc %s, %d steps a year, %s paths, %d seeds: mean, its error, deviation between seeds, reported error\n",
                kv["scheme"].c_str(), steps, kv["paths"].c_str(), seeds);
    for (std::size_t p = 0; p < 5; ++p)
    {
        const double mean = s1[p] / seeds, sd = seeds > 1 ? std::sqrt(std::max(s2[p] / seeds - mean * mean, 0.0) * seeds / (seeds - 1)) : 0.0;
        std::printf("  %-6s %12.4f %9.4f %9.4f %9.4f\n", kParams[p].name, mean, sd / std::sqrt(seeds), sd,
                    std::sqrt(rep[p] / seeds));
    }
    return 0;
}
