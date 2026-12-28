/**
 * @file chebyshev_exposure_study.cpp
 * @brief Issue #374, lead 7 (first half): replacing the pricer called along an exposure
 *        profile by a Chebyshev interpolant of the value in the state, date by date.
 *
 * Sources: Gass, Glau, Mahlstedt & Mair, "Chebyshev interpolation for parametric option
 * pricing" (arXiv 1505.04648), Theorem 2.2 / Corollary 2.3 (error C rho^-N) and Remark 5.1
 * (noise at the nodes); Glau, Mahlstedt & Poetz, "The Dynamic Chebyshev method"
 * (arXiv 1806.05579), Algorithm 1; Glau, Pachon & Poetz (arXiv 1912.01280), §3.5, on the
 * domain and its splitting.
 *
 * What it measures, always on simulated states and against a reference:
 *   slices  decay of the interpolation error with the number of nodes on one date: European,
 *           Bermudan continuation, American, up-and-out barrier, near maturity, with and
 *           without splitting the domain; the domain's width and extrapolation
 *   lv      a one-year Bermudan put under local vol, monthly profile: interpolants built from
 *           n library PDE solves a date, against one PDE solve a date, one backward sweep for
 *           all dates, the bucketed regression at the exposure engine's defaults, and direct
 *           revaluation
 *   heston  a one-year European put in (S, v) by COS: 2D interpolants against direct
 *           revaluation, regression and one 2D PDE solve a date
 *   hw      the Hull-White Bermudan swaption in the library's own exposure engine: today's
 *           regression, interpolants from lattice calls, and the dynamic Chebyshev recursion,
 *           each a FutureValue on the same paths
 *   noise   nodes priced by Monte Carlo: what the interpolant does to their noise
 *
 * Costs: pricer calls first, CPU time of this thread (CLOCK_THREAD_CPUTIME_ID) second.
 *
 * Build and run (one thread):
 *   g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off -Iinclude \
 *       -I/usr/include/eigen3 benchmarks/chebyshev_exposure_study.cpp \
 *       build/libquantModeling.a -lpthread -o chebyshev_exposure_study
 *   ./chebyshev_exposure_study [slices|lv|heston|hw|hwfast|noise]...     (all by default)
 */

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/market/curve_bootstrap.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <ctime>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    using Fn = std::function<Real(Real)>;
    using Vec = std::vector<Real>;

    Real cpu_seconds()
    {
        timespec ts{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
        return static_cast<Real>(ts.tv_sec) + 1e-9 * static_cast<Real>(ts.tv_nsec);
    }

    Real norm_cdf(Real x)
    {
        return 0.5 * std::erfc(-x / std::numbers::sqrt2);
    }

    // ── Interpolants ─────────────────────────────────────────────────────────

    /// Node k of n on [lo, hi]: the Chebyshev points cos(pi k / (n - 1)), ends included.
    Real cheb_node(std::size_t k, std::size_t n, Real lo, Real hi)
    {
        const Real z = std::cos(std::numbers::pi * static_cast<Real>(k) / static_cast<Real>(n - 1));
        return 0.5 * (lo + hi) + 0.5 * (hi - lo) * z;
    }

    /// Values at the n nodes to the coefficients c_j of sum_j c_j T_j (1505.04648, §2.1).
    Vec cheb_coefficients(const Vec &v)
    {
        const std::size_t n = v.size(), N = n - 1;
        Vec c(n, 0.0);
        for (std::size_t j = 0; j < n; ++j)
        {
            Real s = 0.0;
            for (std::size_t k = 0; k < n; ++k)
                s += ((k == 0 || k == N) ? 0.5 : 1.0) * v[k] *
                     std::cos(std::numbers::pi * static_cast<Real>((j * k) % (2 * N)) / static_cast<Real>(N));
            c[j] = s * ((j == 0 || j == N) ? 1.0 : 2.0) / static_cast<Real>(N);
        }
        return c;
    }

    Real clenshaw(const Real *c, std::size_t n, Real z)
    {
        Real b1 = 0.0, b2 = 0.0;
        for (std::size_t j = n - 1; j > 0; --j)
        {
            const Real b0 = c[j] + 2.0 * z * b1 - b2;
            b2 = b1;
            b1 = b0;
        }
        return c[0] + z * b1 - b2;
    }

    /// One Chebyshev interpolant on [lo, hi]; linear beyond unless `raw`.
    struct Cheb
    {
        Real lo = 0.0, hi = 1.0;
        Vec c, d; // the value's coefficients, the slope's (in x)
        bool raw = false;

        Cheb() = default;
        Cheb(Real a, Real b, std::size_t n, const Fn &f)
            : lo(a), hi(b)
        {
            Vec v(n);
            for (std::size_t k = 0; k < n; ++k)
                v[k] = f(cheb_node(k, n, a, b));
            set(v);
        }
        void set(const Vec &v)
        {
            c = cheb_coefficients(v);
            const std::size_t n = c.size();
            d.assign(n, 0.0);
            for (std::size_t j = n - 1; j-- > 0;)
                d[j] = (j + 2 < n ? d[j + 2] : 0.0) + 2.0 * static_cast<Real>(j + 1) * c[j + 1];
            d[0] *= 0.5;
            for (Real &x : d)
                x *= 2.0 / (hi - lo);
        }
        Real z(Real x) const { return (2.0 * x - lo - hi) / (hi - lo); }
        Real slope(Real x) const { return clenshaw(d.data(), d.size(), std::clamp(z(x), -1.0, 1.0)); }
        Real operator()(Real x) const
        {
            if (raw || (x >= lo && x <= hi))
                return clenshaw(c.data(), c.size(), z(x));
            const Real e = x < lo ? lo : hi;
            return clenshaw(c.data(), c.size(), z(e)) + slope(e) * (x - e);
        }
    };

    /// Natural cubic spline on any increasing nodes, linear beyond the ends -- in x, or in
    /// S = e^x for a PDE slice, whose own boundary condition that is.
    struct Spline
    {
        Vec x, y, m;
        bool linear_in_spot = false;
        Spline() = default;
        Spline(Vec xs, Vec ys)
            : x(std::move(xs)), y(std::move(ys)), m(x.size(), 0.0)
        {
            const std::size_t n = x.size();
            Vec cp(n, 0.0), dp(n, 0.0);
            for (std::size_t i = 1; i + 1 < n; ++i)
            {
                const Real h0 = x[i] - x[i - 1], h1 = x[i + 1] - x[i];
                const Real r = 6.0 * ((y[i + 1] - y[i]) / h1 - (y[i] - y[i - 1]) / h0);
                const Real q = 2.0 * (h0 + h1) - h0 * cp[i - 1];
                cp[i] = h1 / q;
                dp[i] = (r - h0 * dp[i - 1]) / q;
            }
            for (std::size_t i = n - 1; i-- > 1;)
                m[i] = dp[i] - cp[i] * m[i + 1];
        }
        std::size_t cell(Real t) const
        {
            const auto it = std::upper_bound(x.begin() + 1, x.end() - 1, t);
            return static_cast<std::size_t>(it - x.begin()) - 1;
        }
        Real operator()(Real t) const
        {
            if (t < x.front() || t > x.back())
            {
                const Real e = t < x.front() ? x.front() : x.back(), v = t < x.front() ? y.front() : y.back();
                return v + slope(e) * (linear_in_spot ? std::exp(t - e) - 1.0 : t - e);
            }
            const std::size_t i = cell(t);
            const Real h = x[i + 1] - x[i], a = (x[i + 1] - t) / h, b = 1.0 - a;
            return a * y[i] + b * y[i + 1] + ((a * a * a - a) * m[i] + (b * b * b - b) * m[i + 1]) * h * h / 6.0;
        }
        Real slope(Real t) const
        {
            const std::size_t i = cell(t);
            const Real h = x[i + 1] - x[i], a = std::clamp((x[i + 1] - t) / h, 0.0, 1.0), b = 1.0 - a;
            const Real out = linear_in_spot ? std::exp(t - std::clamp(t, x.front(), x.back())) : 1.0;
            return out * ((y[i + 1] - y[i]) / h + ((3.0 * b * b - 1.0) * m[i + 1] - (3.0 * a * a - 1.0) * m[i]) * h / 6.0);
        }
    };

    struct Gap
    {
        Real max = 0.0, sq = 0.0;
        std::size_t n = 0;
        void add(Real e)
        {
            max = std::max(max, std::abs(e));
            sq += e * e;
            ++n;
        }
        Real rms() const { return std::sqrt(sq / static_cast<Real>(std::max<std::size_t>(n, 1))); }
    };

    // ── The local-vol market ─────────────────────────────────────────────────

    constexpr Real kS0 = 100.0, kK = 100.0, kRate = 0.03, kDiv = 0.01, kT = 1.0, kBarrier = 130.0;
    constexpr Real kLgd = 0.6, kHazard = 0.02;

    /// sigma(K, T) = 0.20 - 0.10 ln(K / 100) (1 + 0.5 e^{-2T}) + 0.02 T, in [0.05, 0.6], on the
    /// calendar moved by t0.
    GridLocalVol local_vol(Time t0)
    {
        Vec K, T, s;
        for (int i = -20; i <= 20; ++i)
            K.push_back(100.0 * std::exp(0.06 * i));
        for (int j = 0; j <= 8; ++j)
            T.push_back(0.25 * j);
        for (Real k : K)
            for (Real t : T)
                s.push_back(std::clamp(0.20 - 0.10 * std::log(k / 100.0) * (1.0 + 0.5 * std::exp(-2.0 * t)) + 0.02 * t,
                                       0.05, 0.6));
        for (Real &t : T)
            t -= t0;
        return GridLocalVol(K, T, s);
    }

    Real put(Real S)
    {
        return std::max(kK - S, 0.0);
    }

    pde::PdeSettings1D pde_settings(std::size_t cells)
    {
        pde::PdeSettings1D s;
        s.space_intervals = cells;
        s.time_steps = cells / 2;
        return s;
    }

    enum class Product
    {
        European,
        Bermudan, ///< exercise on `dates`; the value is the continuation
        American,
        UpOutCall
    };

    std::size_t g_solves = 0;
    std::size_t g_evals = 0; // of the recursion's integrand

    pde::PdeProblem1D problem(Product p, Time t, const Vec &dates)
    {
        pde::PdeProblem1D out;
        out.maturity = kT - t;
        out.kinks = {kK};
        out.payoff = p == Product::UpOutCall ? Fn([](Real S)
                                                  { return std::max(S - kK, 0.0); })
                                             : Fn(put);
        if (p == Product::American)
            out.exercise = pde::PdeExercise{put, true, {}};
        if (p == Product::Bermudan)
        {
            pde::PdeExercise ex{put, false, {}};
            for (Time d : dates)
                if (d > t + 1e-9 && d < kT - 1e-9)
                    ex.dates.push_back(d - t);
            if (!ex.dates.empty())
                out.exercise = ex;
        }
        if (p == Product::UpOutCall)
        {
            pde::PdeKnockOut ko;
            ko.upper = kBarrier;
            out.knock_out = ko;
        }
        return out;
    }

    /// One call of the library's pricer: the product seen from t at spot S.
    pde::PdeSolution1D solve(Product p, Time t, Real S, const Vec &dates, std::size_t cells)
    {
        ++g_solves;
        const GridLocalVol vol = local_vol(t);
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(S, kRate, kDiv), vol);
        return pde::solve_pde_1d(problem(p, t, dates), model, pde_settings(cells));
    }

    /// That solve's whole grid at t, read by a cubic spline in ln S.
    Spline slice(Product p, Time t, Real S, const Vec &dates, std::size_t cells)
    {
        const auto sol = solve(p, t, S, dates, cells);
        const Real df = std::exp(-kRate * (kT - t));
        Vec x = sol.grid.x, v = sol.u;
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            x[i] += std::log(S);
            v[i] *= df;
        }
        Spline out(x, v);
        out.linear_in_spot = true;
        return out;
    }

    /// One backward sweep for the Bermudan put: the solve is cut at the exposure dates (all
    /// exercise dates), on one grid in ln(S / F(t)), and the values are kept at each.
    std::vector<Spline> sweep(const Vec &dates, std::size_t cells)
    {
        std::vector<Spline> out(dates.size());
        pde::Grid1D grid;
        Vec above; // values of the option at the date after, nodes of `grid`
        const auto n = dates.size();
        const Real carry = kRate - kDiv;
        for (std::size_t i = n; i-- > 0;)
        {
            const Time t = dates[i], next = i + 1 < n ? dates[i + 1] : kT;
            const Real F = kS0 * std::exp(carry * t), Fn1 = kS0 * std::exp(carry * next);
            const GridLocalVol vol = local_vol(t);
            const pde::LocalVolPdeModel1D model(ForwardCurve::flat(F, kRate, kDiv), vol);
            pde::PdeSettings1D s = pde_settings(cells);
            pde::PdeProblem1D pb;
            pb.maturity = next - t;
            if (i + 1 == n)
            {
                pb.payoff = put;
                pb.kinks = {kK};
                // The grid the full-life solve would take.
                const GridLocalVol vol0 = local_vol(0.0);
                const pde::LocalVolPdeModel1D m0(ForwardCurve::flat(kS0, kRate, kDiv), vol0);
                const Real sd = m0.reference_vol(kT);
                const Real k = std::log(kK / (kS0 * std::exp(carry * kT)));
                grid = pde::make_sinh_grid(std::min(k, 0.0) - 6.0 * sd, std::max(k, 0.0) + 6.0 * sd, k, sd, cells, 0.0);
            }
            else
            {
                std::size_t hint = 0;
                pb.payoff = [&, hint](Real S) mutable
                {
                    const Real x = std::log(S / Fn1);
                    while (hint + 1 < grid.x.size() && std::abs(grid.x[hint + 1] - x) <= std::abs(grid.x[hint] - x))
                        ++hint;
                    while (hint > 0 && std::abs(grid.x[hint - 1] - x) < std::abs(grid.x[hint] - x))
                        --hint;
                    return above[hint];
                };
            }
            // The steps the library's Bermudan solve gives an interval after an exercise date.
            s.time_steps = std::max<std::size_t>(s.min_steps_per_exercise_interval,
                                                 static_cast<std::size_t>(std::lround(
                                                     std::max(s.exercise_steps_per_cell * static_cast<Real>(cells),
                                                              static_cast<Real>(cells / 2) * (next - t) / kT))));
            const auto sol = pde::solve_pde_1d(pb, model, s, nullptr, &grid);
            const Real df = std::exp(-kRate * (next - t));
            Vec x = grid.x, v = sol.u;
            above.resize(v.size());
            for (std::size_t j = 0; j < x.size(); ++j)
            {
                v[j] *= df;
                x[j] += std::log(F);
                above[j] = std::max(v[j], put(std::exp(x[j])));
            }
            out[i] = Spline(x, v);
            out[i].linear_in_spot = true;
        }
        ++g_solves;
        return out;
    }

    /// ln S at `dates` (row by path), log-Euler under the local vol, `per_year` steps a year.
    Vec lv_paths(std::size_t paths, const Vec &dates, std::uint64_t seed, int per_year = 252)
    {
        const GridLocalVol vol = local_vol(0.0);
        std::mt19937_64 rng(seed);
        std::normal_distribution<Real> gauss;
        Vec out(paths * dates.size());
        for (std::size_t p = 0; p < paths; ++p)
        {
            Real x = std::log(kS0), t = 0.0;
            for (std::size_t i = 0; i < dates.size(); ++i)
            {
                const auto m = std::max(1L, std::lround((dates[i] - t) * per_year));
                const Real dt = (dates[i] - t) / static_cast<Real>(m);
                for (long k = 0; k < m; ++k)
                {
                    const Real s = vol.value(std::exp(x), t + dt * static_cast<Real>(k));
                    x += (kRate - kDiv - 0.5 * s * s) * dt + s * std::sqrt(dt) * gauss(rng);
                }
                t = dates[i];
                out[p * dates.size() + i] = x;
            }
        }
        return out;
    }

    Vec column(const Vec &m, std::size_t cols, std::size_t j)
    {
        Vec out(m.size() / cols);
        for (std::size_t p = 0; p < out.size(); ++p)
            out[p] = m[p * cols + j];
        return out;
    }

    std::pair<Real, Real> range(const Vec &v)
    {
        const auto [a, b] = std::minmax_element(v.begin(), v.end());
        const Real pad = 1e-3 * (*b - *a);
        return {*a - pad, *b + pad};
    }

    // ── 1. One date: decay, kinks, domain ────────────────────────────────────

    void run_slices()
    {
        std::printf("\n== slices: interpolation error on 20 000 simulated states, in %% of the option's value today ==\n");
        std::printf("   node values read off a 3200-cell PDE solve (no pricer error): the interpolation alone\n");
        const std::size_t N = 20000;
        Vec monthly;
        for (int i = 1; i < 12; ++i)
            monthly.push_back(i / 12.0);
        const Vec dates{0.5, kT - 1.0 / 52.0, kT - 1.0 / 252.0};
        const Vec X = lv_paths(N, dates, 11);
        const std::size_t cells = 3200;

        struct Case
        {
            std::string name;
            Product p;
            std::size_t date;
            int split; // 0 none, 1 at the strike, 2 at the exercise boundary, 3 domain ends at the barrier
        };
        const std::vector<Case> cases{{"European put, 6 months left", Product::European, 0, 0},
                                      {"Bermudan continuation, 6 months left", Product::Bermudan, 0, 0},
                                      {"American put, 6 months left", Product::American, 0, 0},
                                      {"  same, split at the exercise boundary", Product::American, 0, 2},
                                      {"up-and-out call, 6 months left, through the barrier", Product::UpOutCall, 0, 0},
                                      {"  same, domain ending at the barrier", Product::UpOutCall, 0, 3},
                                      {"European put, 1 week left", Product::European, 1, 0},
                                      {"  same, split at the strike", Product::European, 1, 1},
                                      {"European put, 1 day left", Product::European, 2, 0},
                                      {"  same, split at the strike", Product::European, 2, 1}};
        const std::vector<std::size_t> nodes{4, 6, 8, 12, 16, 24, 32, 48, 64};
        std::printf("%-54s", "max error, nodes in all:");
        for (auto n : nodes)
            std::printf("%9zu", n);
        std::printf("\n");
        for (const Case &c : cases)
        {
            const Time t = dates[c.date];
            const Vec x = column(X, dates.size(), c.date);
            const Real v0 = solve(c.p, 0.0, kS0, monthly, 800).value;
            const Real anchor = c.p == Product::UpOutCall ? 100.0 : std::exp(x[0]);
            const Spline ref = slice(c.p, t, anchor, monthly, cells);
            const Spline ref2 = slice(c.p, t, anchor, monthly, cells / 2);
            const bool ko = c.p == Product::UpOutCall;
            const Real b = std::log(kBarrier);
            const Fn f = [&](Real y)
            { return ko && y >= b ? 0.0 : ref(y); };
            auto [lo, hi] = range(x);
            Real cut = std::numeric_limits<Real>::quiet_NaN();
            if (c.split == 1)
                cut = std::log(kK);
            if (c.split == 2)
            {
                // V - (K - S) grows like (y - y*)^2 off the boundary: its square root is a
                // line, whose zero is y*.
                Real y1 = 0.0, y2 = 0.0;
                for (Real y = lo; y < hi; y += 1e-5)
                {
                    const Real e = ref(y) - put(std::exp(y));
                    if (y1 == 0.0 && e > 1e-3)
                        y1 = y;
                    if (e > 4e-3)
                    {
                        y2 = y;
                        break;
                    }
                }
                const Real q1 = std::sqrt(ref(y1) - put(std::exp(y1))), q2 = std::sqrt(ref(y2) - put(std::exp(y2)));
                cut = y1 - q1 * (y2 - y1) / (q2 - q1);
            }
            if (c.split == 3)
                hi = b;
            Gap floor;
            for (Real y : x)
                if (!(ko && y >= b))
                    floor.add(ref(y) - ref2(y));
            std::printf("%-54s", c.name.c_str());
            Vec rms;
            for (std::size_t n : nodes)
            {
                std::function<Real(Real)> g;
                if (c.split == 1)
                {
                    const Cheb left(lo, cut, n / 2, f), right(cut, hi, n / 2, f);
                    g = [=](Real y)
                    { return y < cut ? left(y) : right(y); };
                }
                else if (c.split == 2)
                {
                    const Cheb right(cut, hi, n, f); // below, exercised: K - S, exact
                    g = [=](Real y)
                    { return y < cut ? put(std::exp(y)) : right(y); };
                }
                else
                {
                    const Cheb whole(lo, hi, n, f);
                    g = [=](Real y)
                    { return c.split == 3 && y >= b ? 0.0 : whole(y); };
                }
                Gap e;
                for (Real y : x)
                    e.add(g(y) - f(y));
                std::printf("%9.1e", 100.0 * e.max / v0);
                rms.push_back(100.0 * e.rms() / v0);
            }
            std::printf("\n%-54s", "    rms");
            for (Real r : rms)
                std::printf("%9.1e", r);
            std::printf("\n    value today %.4f, domain S in [%.1f, %.1f]", v0, std::exp(lo), std::exp(hi));
            if (!std::isnan(cut))
                std::printf(", cut at %.2f", std::exp(cut));
            std::printf(", 3200- against 1600-cell PDE: max %.1e %%\n", 100.0 * floor.max / v0);
        }

        // The domain: mean +- k sd of ln S instead of the states' own range.
        std::printf("\n  domain [m - k sd, m + k sd] of ln S, European put 6 months left, 16 nodes, error in %% of value today\n");
        std::printf("  %4s %10s %14s %14s %14s\n", "k", "outside", "max, inside", "max, polynomial", "max, linear");
        const Vec x = column(X, dates.size(), 0);
        const Spline ref = slice(Product::European, 0.5, 100.0, monthly, cells);
        const Real v0 = solve(Product::European, 0.0, kS0, monthly, 800).value;
        Real m = 0.0, s2 = 0.0;
        for (Real y : x)
            m += y / static_cast<Real>(N);
        for (Real y : x)
            s2 += (y - m) * (y - m) / static_cast<Real>(N);
        for (Real k : {2.0, 3.0, 4.0, 5.0, 6.0, 8.0})
        {
            const Real sd = std::sqrt(s2);
            Cheb g(m - k * sd, m + k * sd, 16, ref);
            Gap in, lin, raw;
            for (Real y : x)
            {
                const bool outside = y < g.lo || y > g.hi;
                g.raw = false;
                (outside ? lin : in).add(g(y) - ref(y));
                g.raw = true;
                if (outside)
                    raw.add(g(y) - ref(y));
            }
            std::printf("  %4.0f %10zu %14.1e %14.1e %14.1e\n", k, lin.n, 100.0 * in.max / v0, 100.0 * raw.max / v0,
                        100.0 * lin.max / v0);
        }
    }

    // ── 2. A Bermudan put under local vol ────────────────────────────────────

    struct Profile
    {
        Vec ee, pfe; // discounted EE, PFE 97.5 %
        Real cva = 0.0;
    };

    /// The profile of a value function per date on the paths: exercised paths are worth 0.
    /// `exercise` false for a European.
    Profile profile(const std::vector<Vec> &cont, const Vec &X, const Vec &dates, bool exercise)
    {
        const std::size_t D = dates.size(), N = cont[0].size();
        Profile out;
        std::vector<char> alive(N, 1);
        Real survival = 1.0;
        for (std::size_t i = 0; i < D; ++i)
        {
            Vec e(N, 0.0);
            Real sum = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                if (!alive[p])
                    continue;
                const Real c = std::max(cont[i][p], 0.0);
                const Real g = exercise ? put(std::exp(X[p * D + i])) : 0.0;
                if (exercise && g > 0.0 && g >= c)
                {
                    alive[p] = 0;
                    continue;
                }
                e[p] = c;
                sum += c;
            }
            const Real df = std::exp(-kRate * dates[i]);
            out.ee.push_back(df * sum / static_cast<Real>(N));
            const auto q = static_cast<std::ptrdiff_t>(std::floor(0.975 * static_cast<Real>(N)));
            std::nth_element(e.begin(), e.begin() + q, e.end());
            out.pfe.push_back(e[static_cast<std::size_t>(q)]);
            const Real s = std::exp(-kHazard * dates[i]);
            out.cva += kLgd * (survival - s) * out.ee.back();
            survival = s;
        }
        return out;
    }

    struct Errors
    {
        Real max = 0.0, rms = 0.0, ee = 0.0, pfe = 0.0, cva = 0.0;
    };

    /// Every error in % of `v0`, the CVA's in % of itself.
    Errors compare(const std::vector<Vec> &cont, const std::vector<Vec> &ref, const Vec &X, const Vec &dates,
                   bool exercise, Real v0)
    {
        const Profile a = profile(cont, X, dates, exercise), b = profile(ref, X, dates, exercise);
        const std::size_t D = dates.size(), N = ref[0].size();
        Gap g;
        for (std::size_t p = 0; p < N; ++p)
            for (std::size_t i = 0; i < D; ++i)
            {
                const Real h = exercise ? put(std::exp(X[p * D + i])) : 0.0;
                g.add(cont[i][p] - ref[i][p]);
                if (exercise && h > 0.0 && h >= ref[i][p])
                    break; // exercised
            }
        Errors e;
        e.max = 100.0 * g.max / v0;
        e.rms = 100.0 * g.rms() / v0;
        for (std::size_t i = 0; i < D; ++i)
        {
            e.ee = std::max(e.ee, 100.0 * std::abs(a.ee[i] - b.ee[i]) / v0);
            e.pfe = std::max(e.pfe, 100.0 * std::abs(a.pfe[i] - b.pfe[i]) / v0);
        }
        e.cva = 100.0 * std::abs(a.cva / b.cva - 1.0);
        return e;
    }

    /// `f(i, x)` on every state, and its CPU time per evaluation in ns.
    std::vector<Vec> evaluate(const std::function<Vec(std::size_t, const Vec &)> &f, const Vec &X, std::size_t D, Real &ns)
    {
        std::vector<Vec> out;
        Real cpu = 0.0;
        for (std::size_t i = 0; i < D; ++i)
        {
            const Vec x = column(X, D, i);
            const Real t0 = cpu_seconds();
            out.push_back(f(i, x));
            cpu += cpu_seconds() - t0;
        }
        ns = 1e9 * cpu / static_cast<Real>(X.size());
        return out;
    }

    template <class F>
    Vec values_at(const F &f, const Vec &x)
    {
        Vec v(x.size());
        for (std::size_t p = 0; p < x.size(); ++p)
            v[p] = f(x[p]);
        return v;
    }

    template <class F>
    Real delta_rms(const std::vector<F> &f, const std::vector<Spline> &ref, const Vec &X)
    {
        // Delta = V_x / S, on every tenth path; the slope of a regression by a difference of
        // 1e-4 that stays inside the state's bucket, exact otherwise.
        const std::size_t D = ref.size();
        Gap g;
        for (std::size_t p = 0; p * D < X.size(); p += 10)
            for (std::size_t i = 0; i < D; ++i)
            {
                const Real x = X[p * D + i];
                Real s = 0.0;
                if constexpr (std::is_same_v<F, BucketedRegression>)
                {
                    Real u = x + 1e-4, d = x - 1e-4;
                    for (Real edge : f[i].edges())
                    {
                        if (edge > x && edge <= u)
                            u = x;
                        if (edge <= x && edge > d)
                            d = x;
                    }
                    s = (f[i](&u) - f[i](&d)) / (u - d);
                }
                else
                    s = f[i].slope(x);
                g.add((s - ref[i].slope(x)) / std::exp(x));
            }
        return g.rms();
    }

    void row(const char *name, const Errors &e, Real delta, Real solves, Real build, Real ns)
    {
        std::printf("%-34s %8.1e %8.1e %8.1e %8.1e %8.1e %8.1e %9.0f %10.4f %7.0f\n", name, e.max, e.rms, e.ee, e.pfe, e.cva,
                    delta, solves, build, ns);
    }

    void run_lv()
    {
        std::printf("\n== lv: one-year Bermudan put (monthly) under local vol, 11 exposure dates, 20 000 paths ==\n");
        Vec dates;
        for (int i = 1; i < 12; ++i)
            dates.push_back(i / 12.0);
        const std::size_t D = dates.size(), N = 20000, cells = 800;
        const Vec X = lv_paths(N, dates, 2026);

        const auto ref = sweep(dates, 3200);
        const auto ref2 = sweep(dates, 1600);
        const Real v0 = solve(Product::Bermudan, 0.0, kS0, dates, 3200).value;
        Real ns = 0.0;
        const auto R = evaluate([&](std::size_t i, const Vec &x)
                                { return values_at(ref[i], x); }, X, D, ns);
        const auto R2 = evaluate([&](std::size_t i, const Vec &x)
                                 { return values_at(ref2[i], x); }, X, D, ns);
        const Profile pr = profile(R, X, dates, true);
        std::printf("value today %.5f, CVA %.5f, EE* ", v0, pr.cva);
        for (Real e : pr.ee)
            std::printf("%.3f ", e);
        std::printf("\nPFE97.5 ");
        for (Real e : pr.pfe)
            std::printf("%.2f ", e);
        std::printf("\n");

        // Direct revaluation by the library's own call, on a subset: the reference's check and
        // the unit cost.
        {
            Gap g, fine;
            const std::size_t sub = 24;
            g_solves = 0;
            const Real t0 = cpu_seconds();
            for (std::size_t p = 0; p < sub; ++p)
                for (std::size_t i = 0; i < D; ++i)
                    g.add(solve(Product::Bermudan, dates[i], std::exp(X[p * D + i]), dates, cells).value -
                          ref[i](X[p * D + i]));
            const Real unit = (cpu_seconds() - t0) / static_cast<Real>(g_solves);
            for (std::size_t p = 0; p < 6; ++p)
                for (std::size_t i = 0; i < D; ++i)
                    fine.add(solve(Product::Bermudan, dates[i], std::exp(X[p * D + i]), dates, 3200).value -
                             ref[i](X[p * D + i]));
            std::printf("reference (one 3200-cell sweep) against direct solves: 800 cells max %.1e %% rms %.1e %%; 3200 cells "
                        "max %.1e %% (of value today)\n",
                        100.0 * g.max / v0, 100.0 * g.rms() / v0, 100.0 * fine.max / v0);
            std::printf("one direct 800-cell solve: %.2f ms; all %zu states: %zu solves, %.0f s (extrapolated)\n", 1e3 * unit,
                        N * D, N * D, unit * static_cast<Real>(N * D));
        }
        std::printf("%-34s %8s %8s %8s %8s %8s %8s %9s %10s %7s\n", "method (errors in % of value today)", "V max", "V rms",
                    "EE max", "PFE max", "CVA(%)", "delta", "solves", "build s", "ns/eval");
        row("reference, 1600-cell sweep", compare(R2, R, X, dates, true, v0), delta_rms(ref2, ref, X), 1, 0.0, ns);

        for (std::size_t n : {std::size_t{4}, std::size_t{6}, std::size_t{8}, std::size_t{12}, std::size_t{16}, std::size_t{24},
                              std::size_t{32}})
        {
            g_solves = 0;
            const Real t0 = cpu_seconds();
            std::vector<Cheb> f;
            for (std::size_t i = 0; i < D; ++i)
            {
                const auto [lo, hi] = range(column(X, D, i));
                f.emplace_back(lo, hi, n, [&](Real x)
                               { return solve(Product::Bermudan, dates[i], std::exp(x), dates, cells).value; });
            }
            const Real build = cpu_seconds() - t0;
            const auto V = evaluate([&](std::size_t i, const Vec &x)
                                    { return values_at(f[i], x); }, X, D, ns);
            row(("Chebyshev, n = " + std::to_string(n) + " a date").c_str(), compare(V, R, X, dates, true, v0),
                delta_rms(f, ref, X), static_cast<Real>(g_solves), build, ns);
            std::fflush(stdout);
        }
        for (std::size_t c : {std::size_t{100}, std::size_t{200}, std::size_t{400}, cells})
        {
            g_solves = 0;
            Real t0 = cpu_seconds();
            std::vector<Spline> f;
            for (std::size_t i = 0; i < D; ++i)
                f.push_back(slice(Product::Bermudan, dates[i], std::exp(column(X, D, i)[0]), dates, c));
            Real build = cpu_seconds() - t0;
            auto V = evaluate([&](std::size_t i, const Vec &x)
                              { return values_at(f[i], x); }, X, D, ns);
            row(("one solve a date, " + std::to_string(c) + " cells").c_str(), compare(V, R, X, dates, true, v0),
                delta_rms(f, ref, X), static_cast<Real>(g_solves), build, ns);
            g_solves = 0;
            t0 = cpu_seconds();
            f = sweep(dates, c);
            build = cpu_seconds() - t0;
            V = evaluate([&](std::size_t i, const Vec &x)
                         { return values_at(f[i], x); }, X, D, ns);
            row(("one sweep in all, " + std::to_string(c) + " cells").c_str(), compare(V, R, X, dates, true, v0),
                delta_rms(f, ref, X), static_cast<Real>(g_solves), build, ns);
        }

        // The exposure engine's regression: Longstaff & Schwartz on a separate pilot, 4 buckets
        // of degree 2, 4 pilot paths per main path (HullWhiteBermudanValue::fit).
        for (std::size_t pilot : {std::size_t{80000}, std::size_t{200000}})
        {
            const int seeds = 8;
            Errors m;
            Real dm = 0.0, draw = 0.0, fit = 0.0, nsr = 0.0;
            for (int s = 0; s < seeds; ++s)
            {
                Real t0 = cpu_seconds();
                Vec with_T = dates;
                with_T.push_back(kT);
                const Vec P = lv_paths(pilot, with_T, 9000 + static_cast<std::uint64_t>(s));
                draw += cpu_seconds() - t0;
                t0 = cpu_seconds();
                Vec held(pilot), rows(pilot);
                for (std::size_t p = 0; p < pilot; ++p)
                    held[p] = put(std::exp(P[p * (D + 1) + D]));
                std::vector<BucketedRegression> f(D);
                const auto settings = resolved(RegressionSettings{});
                for (std::size_t i = D; i-- > 0;)
                {
                    const Real df = std::exp(-kRate * ((i + 1 < D ? dates[i + 1] : kT) - dates[i]));
                    for (std::size_t p = 0; p < pilot; ++p)
                    {
                        rows[p] = P[p * (D + 1) + i];
                        held[p] *= df;
                    }
                    f[i] = BucketedRegression::fit(rows, 1, held, settings);
                    for (std::size_t p = 0; p < pilot; ++p)
                    {
                        const Real g = put(std::exp(rows[p]));
                        if (g > 0.0 && g >= f[i](&rows[p]))
                            held[p] = g;
                    }
                }
                fit += cpu_seconds() - t0;
                const auto V = evaluate([&](std::size_t i, const Vec &x)
                                        { return values_at([&](Real y)
                                                           { return f[i](&y); }, x); }, X, D, ns);
                nsr += ns;
                const Errors e = compare(V, R, X, dates, true, v0);
                m.max += e.max * e.max;
                m.rms += e.rms * e.rms;
                m.ee += e.ee * e.ee;
                m.pfe += e.pfe * e.pfe;
                m.cva += e.cva * e.cva;
                const Real d = delta_rms(f, ref, X);
                dm += d * d;
            }
            for (Real *q : {&m.max, &m.rms, &m.ee, &m.pfe, &m.cva, &dm})
                *q = std::sqrt(*q / seeds);
            row(("regression, " + std::to_string(pilot / 1000) + "k pilot (rms, 8 runs)").c_str(), m, dm, 0, (draw + fit) / seeds,
                nsr / seeds);
            std::printf("    of which the fit alone %.3f s, the pilot's %.0f M path-steps %.3f s\n", fit / seeds,
                        252e-6 * static_cast<Real>(pilot), draw / seeds);
        }
    }

    // ── 3. Heston, two state variables ───────────────────────────────────────

    struct Cheb2
    {
        Real xlo = 0, xhi = 1, vlo = 0, vhi = 1;
        std::size_t nx = 0, nv = 0;
        Vec c; // c[j * nx + i] T_i(x) T_j(v)
        Real operator()(Real x, Real v) const
        {
            const Real zx = std::clamp((2.0 * x - xlo - xhi) / (xhi - xlo), -1.0, 1.0);
            const Real zv = std::clamp((2.0 * v - vlo - vhi) / (vhi - vlo), -1.0, 1.0);
            Real b1 = 0.0, b2 = 0.0;
            for (std::size_t j = nv - 1; j > 0; --j)
            {
                const Real b0 = clenshaw(&c[j * nx], nx, zx) + 2.0 * zv * b1 - b2;
                b2 = b1;
                b1 = b0;
            }
            return clenshaw(c.data(), nx, zx) + zv * b1 - b2;
        }
    };

    /// `value(v, xs)`: the prices at one variance for several x.
    Cheb2 fit2(Real xlo, Real xhi, Real vlo, Real vhi, std::size_t nx, std::size_t nv,
               const std::function<Vec(Real, const Vec &)> &value)
    {
        Cheb2 f{xlo, xhi, vlo, vhi, nx, nv, Vec(nx * nv)};
        Vec xs(nx);
        for (std::size_t i = 0; i < nx; ++i)
            xs[i] = cheb_node(i, nx, xlo, xhi);
        std::vector<Vec> rows;
        for (std::size_t j = 0; j < nv; ++j)
            rows.push_back(cheb_coefficients(value(std::max(cheb_node(j, nv, vlo, vhi), 0.0), xs)));
        for (std::size_t i = 0; i < nx; ++i)
        {
            Vec col(nv);
            for (std::size_t j = 0; j < nv; ++j)
                col[j] = rows[j][i];
            col = cheb_coefficients(col);
            for (std::size_t j = 0; j < nv; ++j)
                f.c[j * nx + i] = col[j];
        }
        return f;
    }

    void run_heston()
    {
        HestonParams h;
        h.v0 = 0.04;
        h.kappa = 2.0;
        h.theta = 0.045;
        h.xi = 0.6;
        h.rho = -0.7;
        std::printf("\n== heston: one-year European put, state (S, v), kappa 2, theta 0.045, xi 0.6, rho -0.7 (Feller ratio %.2f), "
                    "11 monthly dates, 20 000 paths ==\n",
                    2.0 * h.kappa * h.theta / (h.xi * h.xi));
        Vec dates;
        for (int i = 1; i < 12; ++i)
            dates.push_back(i / 12.0);
        const std::size_t D = dates.size(), N = 20000;
        // Full-truncation Euler, daily: only the states' plausibility matters here, every
        // method is compared on the same ones.
        const auto draw = [&](std::size_t paths, std::uint64_t seed, Vec &X, Vec &W, Vec *payoff)
        {
            std::mt19937_64 rng(seed);
            std::normal_distribution<Real> gauss;
            X.resize(paths * D);
            W.resize(paths * D);
            const Real dt = 1.0 / 252.0, sq = std::sqrt(dt), rb = std::sqrt(1.0 - h.rho * h.rho);
            for (std::size_t p = 0; p < paths; ++p)
            {
                Real x = std::log(kS0), v = h.v0;
                for (int k = 1; k <= 252; ++k)
                {
                    const Real vp = std::max(v, 0.0), s = std::sqrt(vp), a = gauss(rng), b = gauss(rng);
                    x += (kRate - kDiv - 0.5 * vp) * dt + s * sq * (h.rho * a + rb * b);
                    v += h.kappa * (h.theta - vp) * dt + h.xi * s * sq * a;
                    if (k % 21 == 0 && k < 252)
                    {
                        const auto i = static_cast<std::size_t>(k / 21 - 1);
                        X[p * D + i] = x;
                        W[p * D + i] = std::max(v, 0.0);
                    }
                }
                if (payoff != nullptr)
                    (*payoff)[p] = put(std::exp(x));
            }
        };
        Vec X, W;
        draw(N, 2026, X, W, nullptr);

        // Puts at spots e^{x} from one call per variance: homogeneity, P(S, K) = S/S' P(S', K S'/S).
        const auto cos_row = [&](Time tau, Real v, const Vec &xs)
        {
            HestonParams q = h;
            q.v0 = v;
            const Real F = 100.0 * std::exp((kRate - kDiv) * tau);
            Vec K;
            for (Real x : xs)
                K.push_back(kK * 100.0 * std::exp(-x));
            Vec out = heston_cos_prices(F, K, tau, std::exp(-kRate * tau), q, false);
            for (std::size_t i = 0; i < xs.size(); ++i)
                out[i] *= std::exp(xs[i]) / 100.0;
            return out;
        };
        const Real v0 = heston_cos_price(100.0 * std::exp(kRate - kDiv), kK, kT, std::exp(-kRate), h, false);

        std::vector<Vec> R(D, Vec(N));
        const Real t0 = cpu_seconds();
        for (std::size_t p = 0; p < N; ++p)
            for (std::size_t i = 0; i < D; ++i)
            {
                HestonParams q = h;
                q.v0 = W[p * D + i];
                const Real tau = kT - dates[i];
                R[i][p] = heston_cos_price(std::exp(X[p * D + i] + (kRate - kDiv) * tau), kK, tau, std::exp(-kRate * tau), q,
                                           false);
            }
        const Real direct = cpu_seconds() - t0;
        const Profile pr = profile(R, X, dates, false);
        std::printf("value today %.5f, CVA %.5f; direct revaluation of the %zu states by COS: %.2f s, %.1f us each\n", v0, pr.cva,
                    N * D, direct, 1e6 * direct / static_cast<Real>(N * D));
        std::printf("%-38s %8s %8s %8s %8s %8s %9s %10s %7s %10s\n", "method (errors in % of value today)", "V max", "V rms",
                    "EE max", "PFE max", "CVA(%)", "calls", "build s", "ns/eval", "total s");
        const auto line = [&](const std::string &name, const std::vector<Vec> &V, std::size_t calls, Real build, Real ev)
        {
            const Errors e = compare(V, R, X, dates, false, v0);
            std::printf("%-38s %8.1e %8.1e %8.1e %8.1e %8.1e %9zu %10.4f %7.0f %10.4f\n", name.c_str(), e.max, e.rms, e.ee, e.pfe,
                        e.cva, calls, build, 1e9 * ev / static_cast<Real>(N * D), build + ev);
        };
        for (const auto &[nx, nv] : std::vector<std::pair<std::size_t, std::size_t>>{
                 {6, 4}, {8, 6}, {12, 8}, {16, 10}, {24, 12}, {32, 16}, {48, 24}})
        {
            Real build = 0.0, ev = 0.0;
            std::vector<Vec> V(D, Vec(N));
            for (std::size_t i = 0; i < D; ++i)
            {
                const Vec x = column(X, D, i), v = column(W, D, i);
                Real s = cpu_seconds();
                const auto [xlo, xhi] = range(x);
                const Cheb2 f = fit2(xlo, xhi, 0.0, *std::max_element(v.begin(), v.end()), nx, nv, [&](Real w, const Vec &xs)
                                     { return cos_row(kT - dates[i], w, xs); });
                build += cpu_seconds() - s;
                s = cpu_seconds();
                for (std::size_t p = 0; p < N; ++p)
                    V[i][p] = f(x[p], v[p]);
                ev += cpu_seconds() - s;
            }
            line("Chebyshev " + std::to_string(nx) + " x " + std::to_string(nv), V, nv * D, build, ev);
        }
        // Split in S where the forward is the strike, nx nodes on the two sides together.
        for (const auto &[nx, nv] : std::vector<std::pair<std::size_t, std::size_t>>{{12, 8}, {16, 10}, {24, 12}, {32, 16}, {48, 24}})
        {
            Real build = 0.0, ev = 0.0;
            std::vector<Vec> V(D, Vec(N));
            for (std::size_t i = 0; i < D; ++i)
            {
                const Vec x = column(X, D, i), v = column(W, D, i);
                Real s = cpu_seconds();
                const auto [xlo, xhi] = range(x);
                const Real cut = std::log(kK) - (kRate - kDiv) * (kT - dates[i]), vhi = *std::max_element(v.begin(), v.end());
                const auto price = [&](Real w, const Vec &xs)
                { return cos_row(kT - dates[i], w, xs); };
                const Cheb2 f = fit2(xlo, cut, 0.0, vhi, nx / 2, nv, price), g = fit2(cut, xhi, 0.0, vhi, nx / 2, nv, price);
                build += cpu_seconds() - s;
                s = cpu_seconds();
                for (std::size_t p = 0; p < N; ++p)
                    V[i][p] = (x[p] < cut ? f : g)(x[p], v[p]);
                ev += cpu_seconds() - s;
            }
            line("Chebyshev, split, 2 x " + std::to_string(nx / 2) + " x " + std::to_string(nv), V, 2 * nv * D, build, ev);
        }
        // Direct revaluation written for this use: Heston's characteristic function is
        // exp(C_k + D_k v), so C and D are computed once a date and each state costs its series.
        {
            Real build = 0.0, ev = 0.0;
            std::vector<Vec> V(D, Vec(N));
            for (std::size_t i = 0; i < D; ++i)
            {
                const Vec v = column(W, D, i);
                Real s = cpu_seconds();
                const Real tau = kT - dates[i], step = 1e-4;
                const auto phi_at = [&](Real u, Real w)
                {
                    HestonParams q = h;
                    q.v0 = w;
                    return heston_log_return_characteristic_function(u, tau, q);
                };
                // The range of the largest variance, the terms of the smallest: both cover all.
                const auto grid_of = [&](Real w)
                { return cos_grid([&](Real u)
                                  { return phi_at(u, w); }); };
                COSGrid g = grid_of(*std::max_element(v.begin(), v.end()));
                const COSGrid g0 = grid_of(0.0);
                g.n_terms = std::max(g.n_terms, static_cast<std::size_t>(std::ceil(
                                                    static_cast<Real>(g0.n_terms) * g.half_width / g0.half_width)));
                std::vector<std::complex<Real>> C(g.n_terms), B(g.n_terms), phi(g.n_terms);
                for (std::size_t k = 0; k < g.n_terms; ++k)
                {
                    const auto a = phi_at(g.omega(k), 0.0);
                    C[k] = a;
                    B[k] = std::abs(a) > 0.0 ? std::log(phi_at(g.omega(k), step) / a) / step : 0.0;
                }
                build += cpu_seconds() - s;
                s = cpu_seconds();
                for (std::size_t p = 0; p < N; ++p)
                {
                    for (std::size_t k = 0; k < g.n_terms; ++k)
                        phi[k] = C[k] * std::exp(B[k] * v[p]);
                    V[i][p] = cos_prices(g, phi, std::exp(X[p * D + i] + (kRate - kDiv) * tau), {kK}, std::exp(-kRate * tau),
                                         false)[0];
                }
                ev += cpu_seconds() - s;
                if (i == 0 || i + 1 == D)
                    std::printf("    (affine direct, date %zu: %zu terms)\n", i, g.n_terms);
            }
            line("direct, C and D shared by a date", V, D, build, ev);
        }
        // One 2D PDE solve a date, read by splines in x on the six v-lines around the state,
        // then Lagrange in v.
        for (std::size_t c : {std::size_t{100}, std::size_t{200}})
        {
            Real build = 0.0, ev = 0.0;
            std::vector<Vec> V(D, Vec(N));
            for (std::size_t i = 0; i < D; ++i)
            {
                Real s = cpu_seconds();
                pde::PdeModel2D model;
                model.curve = ForwardCurve::flat(100.0, kRate, kDiv);
                model.heston = h;
                pde::PdeSettings2D set;
                set.x_intervals = c;
                set.v_intervals = c / 2;
                set.time_steps = c / 2;
                // Wide enough for every state, high variances included: 6, the default, is meant
                // for the solve's own spot (its corners were 50 % of the value today off).
                set.domain_stddevs = 15.0;
                const auto sol = pde::solve_pde_2d(problem(Product::European, dates[i], {}), model, set);
                const std::size_t nx = sol.xgrid.size(), nv = sol.vgrid.size();
                const Real df = std::exp(-kRate * (kT - dates[i]));
                Vec gx = sol.xgrid.x;
                for (Real &y : gx)
                    y += std::log(100.0);
                std::vector<Spline> lines;
                for (std::size_t j = 0; j < nv; ++j)
                {
                    Vec u(sol.u.begin() + static_cast<std::ptrdiff_t>(nx * j),
                          sol.u.begin() + static_cast<std::ptrdiff_t>(nx * (j + 1)));
                    for (Real &y : u)
                        y *= df;
                    lines.emplace_back(gx, u);
                    lines.back().linear_in_spot = true;
                }
                build += cpu_seconds() - s;
                s = cpu_seconds();
                const Vec &gv = sol.vgrid.x;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real x = X[p * D + i], v = W[p * D + i];
                    auto j = static_cast<std::size_t>(std::upper_bound(gv.begin(), gv.end(), v) - gv.begin());
                    j = std::min(j < 2 ? 0 : j - 2, nv - 4);
                    Real sum = 0.0;
                    for (std::size_t a = j; a < j + 4; ++a)
                    {
                        Real w = 1.0;
                        for (std::size_t b = j; b < j + 4; ++b)
                            if (b != a)
                                w *= (v - gv[b]) / (gv[a] - gv[b]);
                        sum += w * lines[a](x);
                    }
                    V[i][p] = sum;
                }
                ev += cpu_seconds() - s;
            }
            line("one 2D PDE a date, " + std::to_string(c) + " x " + std::to_string(c / 2) + " x " + std::to_string(c / 2), V, D,
                 build, ev);
        }
        // Regression on (ln S, v), the library's defaults.
        for (int s = 0; s < 4; ++s)
        {
            const std::size_t pilot = 80000;
            Real t1 = cpu_seconds();
            Vec PX, PW, pay(pilot);
            draw(pilot, 9000 + static_cast<std::uint64_t>(s), PX, PW, &pay);
            std::vector<Vec> V(D, Vec(N));
            Vec rows(2 * pilot), target(pilot);
            std::vector<BucketedRegression> f;
            for (std::size_t i = 0; i < D; ++i)
            {
                const Real df = std::exp(-kRate * (kT - dates[i]));
                for (std::size_t p = 0; p < pilot; ++p)
                {
                    rows[2 * p] = PX[p * D + i];
                    rows[2 * p + 1] = PW[p * D + i];
                    target[p] = df * pay[p];
                }
                f.push_back(BucketedRegression::fit(rows, 2, target, resolved(RegressionSettings{})));
            }
            const Real build = cpu_seconds() - t1;
            t1 = cpu_seconds();
            for (std::size_t i = 0; i < D; ++i)
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real y[2] = {X[p * D + i], W[p * D + i]};
                    V[i][p] = f[i](y);
                }
            line("regression, 80k pilot, seed " + std::to_string(s), V, 0, build, cpu_seconds() - t1);
        }
    }

    // ── 4. The Hull-White Bermudan swaption, in the library's exposure engine ─

    /// 32-point Gauss-Legendre nodes on (-1, 1), by Newton.
    struct Legendre
    {
        Vec x, w;
        explicit Legendre(std::size_t n)
            : x(n), w(n)
        {
            for (std::size_t i = 0; i < n; ++i)
            {
                Real z = std::cos(std::numbers::pi * (static_cast<Real>(i) + 0.75) / (static_cast<Real>(n) + 0.5)), dp = 1.0;
                for (int it = 0; it < 100; ++it)
                {
                    Real p0 = 1.0, p1 = z;
                    for (std::size_t k = 2; k <= n; ++k)
                    {
                        const auto kk = static_cast<Real>(k);
                        const Real p2 = ((2.0 * kk - 1.0) * z * p1 - (kk - 1.0) * p0) / kk;
                        p0 = p1;
                        p1 = p2;
                    }
                    dp = static_cast<Real>(n) * (z * p1 - p0) / (z * z - 1.0);
                    const Real dz = p1 / dp;
                    z -= dz;
                    if (std::abs(dz) < 1e-15)
                        break;
                }
                x[i] = z;
                w[i] = 2.0 / ((1.0 - z * z) * dp * dp);
            }
        }
    };

    struct HwMethod
    {
        enum Kind
        {
            Dynamic,       ///< the backward recursion on Chebyshev nodes
            DynamicSplit,  ///< two pieces, cut at the next exercise boundary
            DynamicSpline, ///< the same recursion on a cubic spline, evenly spaced nodes
            DynamicGraded  ///< the same, the nodes drawn to the next exercise boundary
        } kind = Dynamic;
        std::size_t n = 16;
        Real k_sd = 5.0;
        bool lattice_calls = false; ///< node values from hull_white_bermudan_swaption instead
    };

    /// The holder's swaption seen from (t, x): the library's lattice on the curves of that
    /// state (Hull-White restarts from them with the same a and sigma).
    Real lattice_value(const BermudanSwaption &b, const HullWhiteCurveModel &m, Time t, Real x)
    {
        Vec T, d, f;
        Vec all = b.exercise_times;
        for (const auto &leg : {b.swap.fixed_leg, b.swap.floating_leg})
            for (const CouponPeriod &c : leg)
                all.insert(all.end(), {c.start, c.end});
        std::sort(all.begin(), all.end());
        const Real basis0 = m.projection().discount(t) / m.discount().discount(t);
        for (Time u : all)
            if (u > t + 1e-9 && (T.empty() || u - t > T.back() + 1e-9))
            {
                T.push_back(u - t);
                d.push_back(m.zcb(t, u, x));
                f.push_back(d.back() * m.projection().discount(u) / m.discount().discount(u) / basis0);
            }
        const HullWhiteCurveModel seen(m.mean_reversion(), m.sigma(), DiscountCurve(T, d, CurveExtrapolation::FlatForward),
                                       DiscountCurve(T, f, CurveExtrapolation::FlatForward));
        std::vector<Time> ex;
        for (Time e : b.exercise_times)
            if (e > t + 1e-9)
                ex.push_back(e - t);
        InterestRateSwap s = b.swap.tail_from(ex.front() + t);
        for (auto *leg : {&s.fixed_leg, &s.floating_leg})
            for (CouponPeriod &c : *leg)
            {
                c.start -= t;
                c.end -= t;
                c.payment -= t;
            }
        return hull_white_bermudan_swaption({s, ex}, seen);
    }

    /// HullWhiteBermudanValue (physical settlement) with its continuation computed backward on
    /// nodes instead of regressed on a pilot: a FutureValue like any other.
    class NodeBermudan final : public FutureValue
    {
      public:
        NodeBermudan(const BermudanSwaption &b, const HullWhiteCurveModel &m, HwMethod method, Real *build_seconds)
            : b_(b), m_(m), how_(method), build_(build_seconds)
        {
            for (Time e : b.exercise_times)
                tails_.push_back(quantModeling::make_future_value(b.swap.tail_from(e), m));
        }
        std::vector<Time> event_times() const override
        {
            std::vector<Time> t = b_.exercise_times;
            for (const auto &s : tails_)
            {
                const auto e = s->event_times();
                t.insert(t.end(), e.begin(), e.end());
            }
            return t;
        }
        Time maturity() const override { return b_.swap.maturity(); }
        Real value_today() const override { return today_; }

        void bind(const std::vector<Time> &grid) override
        {
            grid_ = grid;
            index_.clear();
            for (std::size_t k = 0; k < tails_.size(); ++k)
            {
                tails_[k]->bind(grid);
                index_.push_back(static_cast<std::size_t>(
                    std::lower_bound(grid.begin(), grid.end(), b_.exercise_times[k] - 1e-10) - grid.begin()));
            }
            const Real t0 = cpu_seconds();
            build();
            if (build_ != nullptr)
                *build_ = cpu_seconds() - t0;
        }

        Real continuation(std::size_t i, Real x) const
        {
            return i < dates_.size() ? std::max(raw(i, x), 0.0) * m_.zcb(grid_[i], maturity(), x) : 0.0;
        }
        std::size_t last() const { return dates_.size(); }

        Real value(std::size_t i, const Real *s) const override
        {
            const std::size_t k = exercised(i, s);
            return k < tails_.size() ? tails_[k]->value(i, s) : continuation(i, s[i]);
        }
        std::size_t regime(std::size_t i, const Real *s) const override
        {
            const std::size_t k = exercised(i, s);
            return k < tails_.size() ? 1 + k : 0;
        }
        Real cashflow(std::size_t i, const Real *s) const override
        {
            const std::size_t k = exercised(i, s);
            return k < tails_.size() && index_[k] < i ? tails_[k]->cashflow(i, s) : 0.0;
        }
        void evaluate_path(const Real *s, std::size_t n, Real *v, Real *cf, Workspace *) const override
        {
            const std::size_t k = exercised(n - 1, s);
            for (std::size_t i = 0; i < n; ++i)
            {
                const bool done = k < tails_.size() && index_[k] <= i;
                v[i] = done ? tails_[k]->value(i, s) : continuation(i, s[i]);
                if (cf != nullptr)
                    cf[i] = done && index_[k] < i ? tails_[k]->cashflow(i, s) : 0.0;
            }
        }

      private:
        /// The deflated continuation C(t_i, x) / P(t_i, T_N | x).
        struct Date
        {
            Real cut = std::numeric_limits<Real>::infinity();
            /// Where the continuation bends most: the next exercise boundary carried back to
            /// this date. The day before an exercise the bend is one day's move wide, and an
            /// integral that ignores it is wrong by 0.3 % of the value.
            Real bend = std::numeric_limits<Real>::infinity();
            Cheb left, right;
            Spline spline;
        };
        Real raw(std::size_t i, Real x) const
        {
            const Date &d = dates_[i];
            if (how_.kind == HwMethod::DynamicSpline || how_.kind == HwMethod::DynamicGraded)
                return d.spline(x);
            return x <= d.cut ? d.left(x) : d.right(x);
        }
        std::size_t exercised(std::size_t i, const Real *s) const
        {
            for (std::size_t k = 0; k < tails_.size() && index_[k] <= i; ++k)
            {
                const std::size_t e = index_[k];
                const Real h = tails_[k]->value(e, s);
                if (h > 0.0 && h >= continuation(e, s[e]))
                    return k;
            }
            return tails_.size();
        }

        void build()
        {
            static const Legendre gl(32);
            const Time TN = maturity();
            const std::size_t D = index_.back(); // nothing is held from the last exercise on
            dates_.assign(D, {});
            std::vector<BondCashflow> bonds;
            Real kink = std::numeric_limits<Real>::quiet_NaN(); // the next exercise boundary
            std::size_t next_k = tails_.size();
            for (std::size_t i = D + 1; i-- > 0;)
            {
                // At t_{i} (i = D: the last exercise date) the option is max(h, C_i) on an
                // exercise date, C_i otherwise.
                const bool ex = next_k > 0 && index_[next_k - 1] == i;
                if (i < D)
                    make_date(i, gl, kink, bonds, next_k < tails_.size() && index_[next_k] == i + 1,
                              b_.exercise_times[next_k]);
                if (ex)
                {
                    --next_k;
                    bonds = swap_as_bonds(b_.swap, b_.exercise_times[next_k], m_);
                    kink = boundary(i, bonds);
                }
            }
            // Today: one more step to x = 0.
            today_ = expectation(0.0, 0.0, 0, gl, kink, bonds, next_k < tails_.size() && index_[next_k] == 0) *
                     m_.discount().discount(TN);
        }

        Real exercise_value(Time t, const std::vector<BondCashflow> &bonds, Real x) const
        {
            Real h = 0.0;
            for (const BondCashflow &c : bonds)
                h += c.amount * m_.zcb(t, c.time, x);
            return h / m_.zcb(t, maturity(), x);
        }

        /// Where the holder starts to exercise at t_i.
        Real boundary(std::size_t i, const std::vector<BondCashflow> &bonds) const
        {
            const auto g = [&](Real x)
            { return exercise_value(grid_[i], bonds, x) - (i < dates_.size() ? std::max(raw(i, x), 0.0) : 0.0); };
            Real a = -0.25, b = 0.25;
            const bool up = g(b) > 0.0;
            for (int it = 0; it < 60; ++it)
            {
                const Real c = 0.5 * (a + b);
                ((g(c) > 0.0) == up ? b : a) = c;
            }
            return 0.5 * (a + b);
        }

        /// E[deflated option at t_j | x(t) = x], split at the kink of an exercise date.
        Real expectation(Time t, Real x, std::size_t j, const Legendre &gl, Real kink, const std::vector<BondCashflow> &bonds,
                         bool ex) const
        {
            const auto tr = m_.transition(t, grid_[j], maturity());
            const Real mean = tr.decay * x + tr.drift, sd = std::sqrt(tr.variance);
            const Real a = mean - 7.5 * sd, b = mean + 7.5 * sd;
            Vec cuts{a};
            const Date *next = j < dates_.size() ? &dates_[j] : nullptr;
            Vec inner{next ? next->cut : a, next ? next->bend : a, ex ? kink : a};
            std::sort(inner.begin(), inner.end());
            for (Real c : inner)
                if (c > cuts.back() && c < b)
                    cuts.push_back(c);
            cuts.push_back(b);
            Real sum = 0.0;
            g_evals += (cuts.size() - 1) * gl.x.size();
            for (std::size_t q = 0; q + 1 < cuts.size(); ++q)
            {
                const Real h = 0.5 * (cuts[q + 1] - cuts[q]), c = 0.5 * (cuts[q + 1] + cuts[q]);
                for (std::size_t g = 0; g < gl.x.size(); ++g)
                {
                    const Real y = c + h * gl.x[g], u = (y - mean) / sd;
                    const Real density = std::exp(-0.5 * u * u);
                    Real v = j < dates_.size() ? std::max(raw(j, y), 0.0) : 0.0;
                    if (ex)
                        v = std::max(v, exercise_value(grid_[j], bonds, y));
                    sum += h * gl.w[g] * density * v;
                }
            }
            return sum / (sd * std::sqrt(2.0 * std::numbers::pi));
        }

        void make_date(std::size_t i, const Legendre &gl, Real kink, const std::vector<BondCashflow> &bonds, bool ex,
                       Time exercise_time)
        {
            const auto law = m_.transition(0.0, grid_[i], maturity());
            const Real sd = std::sqrt(law.variance), lo = law.drift - how_.k_sd * sd, hi = law.drift + how_.k_sd * sd;
            const Fn f = [&](Real x)
            {
                return how_.lattice_calls ? lattice_value(b_, m_, grid_[i], x) / m_.zcb(grid_[i], maturity(), x)
                                          : expectation(grid_[i], x, i + 1, gl, kink, bonds, ex);
            };
            Date &d = dates_[i];
            const auto to_exercise = m_.transition(grid_[i], exercise_time, maturity());
            d.bend = (kink - to_exercise.drift) / to_exercise.decay;
            if (how_.kind == HwMethod::DynamicSpline || how_.kind == HwMethod::DynamicGraded)
            {
                // Graded: x = c + w sinh(u), u uniform, w the state's standard deviation from here
                // to the exercise date, which is the width of the bend at c.
                const bool graded = how_.kind == HwMethod::DynamicGraded;
                const Real w = std::sqrt(to_exercise.variance), c = std::clamp(d.bend, lo, hi);
                const Real u0 = std::asinh((lo - c) / w), u1 = std::asinh((hi - c) / w);
                Vec x(how_.n), v(how_.n);
                for (std::size_t k = 0; k < how_.n; ++k)
                {
                    const Real share = static_cast<Real>(k) / static_cast<Real>(how_.n - 1);
                    x[k] = graded ? c + w * std::sinh(u0 + (u1 - u0) * share) : lo + (hi - lo) * share;
                    v[k] = f(x[k]);
                }
                d.spline = Spline(x, v);
                return;
            }
            if (how_.kind == HwMethod::DynamicSplit && kink > lo + 0.05 * (hi - lo) && kink < hi - 0.05 * (hi - lo))
            {
                d.cut = kink;
                d.left = Cheb(lo, kink, how_.n / 2, f);
                d.right = Cheb(kink, hi, how_.n / 2, f);
                return;
            }
            d.left = Cheb(lo, hi, how_.n, f);
        }

        BermudanSwaption b_;
        const HullWhiteCurveModel &m_;
        HwMethod how_;
        Real *build_;
        std::vector<std::unique_ptr<FutureValue>> tails_;
        std::vector<Time> grid_;
        std::vector<std::size_t> index_;
        std::vector<Date> dates_;
        Real today_ = 0.0;
    };

    /// `lattice_calls`: the interpolants of the lattice pricer and the 200k pilot too (minutes).
    void run_hw(bool lattice_calls)
    {
        std::printf("\n== hw: 10-year payer Bermudan swaption (exercise years 1 to 9), Hull-White a = 3 %%, sigma = 1 %%, in "
                    "HullWhiteExposureEngine ==\n");
        std::vector<ParRateQuote> q;
        for (const auto &[T, r] : std::vector<std::pair<Time, Real>>{
                 {1.0, 0.0400}, {2.0, 0.0385}, {3.0, 0.0378}, {5.0, 0.0375}, {7.0, 0.0380}, {10.0, 0.0390}, {15.0, 0.0400}})
            q.push_back(make_ois_quote(T, r));
        const DiscountCurve curve = bootstrap_curve({{0.25, 0.0410}, {0.5, 0.0405}}, q);
        const HullWhiteCurveModel model(0.03, 0.01, curve);
        const Real par = value_swap(make_swap(1.0, 9.0, 0.0), MultiCurve{curve, curve}).par_rate;
        std::vector<Time> ex;
        for (int y = 1; y <= 9; ++y)
            ex.push_back(y);
        const BermudanSwaption bermudan(make_swap(1.0, 9.0, par, 1, 4, 100.0, true), ex);
        const Real lattice = hull_white_bermudan_swaption(bermudan, model);
        const std::size_t paths = 20000;
        const int seeds = 8;

        // The reference: the recursion on a wide, graded 801-node spline; its checks.
        const HwMethod reference{HwMethod::DynamicGraded, 801, 8.0, false};
        {
            HullWhiteExposureEngine e(model);
            const auto grid = [&]
            {
                e.add(bermudan);
                return e.grid();
            }();
            NodeBermudan ref(bermudan, model, reference, nullptr);
            NodeBermudan ref2(bermudan, model, {HwMethod::DynamicGraded, 1601, 8.0, false}, nullptr);
            ref.bind(grid);
            ref2.bind(grid);
            std::printf("%zu dates, %zu before the last exercise. Value today: lattice %.6f, reference %.6f (1601 nodes %.6f)\n",
                        grid.size(), ref.last(), lattice, ref.value_today(), ref2.value_today());
            // One exercise date: the closed form at any state.
            const BermudanSwaption once(bermudan.swap.tail_from(5.0), {5.0});
            const HullWhiteExerciseRegion region = hull_white_exercise_region(Swaption(once.swap, 5.0), model);
            NodeBermudan eur(once, model, reference, nullptr);
            eur.bind(grid);
            Gap closed, direct, self;
            std::mt19937_64 rng(5);
            std::normal_distribution<Real> gauss;
            for (std::size_t i = 0; i < eur.last(); ++i)
                for (int s = 0; s < 50; ++s)
                {
                    const auto law = model.transition(0.0, grid[i], 10.0);
                    const Real x = law.drift + std::sqrt(law.variance) * gauss(rng);
                    closed.add(eur.continuation(i, x) - hull_white_european_swaption(region, model, grid[i], x));
                }
            const Real t0 = cpu_seconds();
            for (std::size_t i = 0; i < ref.last(); ++i)
                for (int s = 0; s < 4; ++s)
                {
                    const auto law = model.transition(0.0, grid[i], 10.0);
                    const Real x = law.drift + std::sqrt(law.variance) * gauss(rng);
                    direct.add(ref.continuation(i, x) - lattice_value(bermudan, model, grid[i], x));
                    self.add(ref.continuation(i, x) - ref2.continuation(i, x));
                }
            const Real unit = (cpu_seconds() - t0) / static_cast<Real>(direct.n);
            std::printf("reference against: closed form (one exercise, %zu states) max %.1e; lattice calls (%zu states) max %.1e; "
                        "1601 nodes max %.1e  (%% of value today)\n",
                        closed.n, 100.0 * closed.max / lattice, direct.n, 100.0 * direct.max / lattice, 100.0 * self.max / lattice);
            std::printf("one lattice call %.2f ms: direct revaluation of %zu paths x %zu dates %.0f s (extrapolated)\n", 1e3 * unit,
                        paths, ref.last(), unit * static_cast<Real>(paths * ref.last()));
        }

        struct Entry
        {
            std::string name;
            std::unique_ptr<HwMethod> how; // null: the library's regression
            std::size_t pilot = 0;
            int runs = 1;
        };
        std::vector<Entry> entries;
        entries.push_back({"regression, engine default (80k)", nullptr, 0, seeds});
        if (lattice_calls)
            entries.push_back({"regression, 200k pilot", nullptr, 200000, seeds});
        for (std::size_t n : {std::size_t{8}, std::size_t{16}, std::size_t{32}})
            if (lattice_calls)
                entries.push_back({"Chebyshev, " + std::to_string(n) + " lattice calls a date",
                                   std::make_unique<HwMethod>(HwMethod{HwMethod::Dynamic, n, 5.0, true}), 0, 1});
        for (std::size_t n : {std::size_t{4}, std::size_t{8}, std::size_t{12}, std::size_t{16}, std::size_t{24}, std::size_t{32},
                              std::size_t{48}, std::size_t{64}})
            entries.push_back({"dynamic Chebyshev, n = " + std::to_string(n),
                               std::make_unique<HwMethod>(HwMethod{HwMethod::Dynamic, n, 5.0, false}), 0, 1});
        for (std::size_t n : {std::size_t{8}, std::size_t{16}, std::size_t{24}, std::size_t{32}, std::size_t{48}})
            entries.push_back({"dynamic Chebyshev, split, 2 x " + std::to_string(n / 2),
                               std::make_unique<HwMethod>(HwMethod{HwMethod::DynamicSplit, n, 5.0, false}), 0, 1});
        for (std::size_t n : {std::size_t{16}, std::size_t{32}, std::size_t{64}, std::size_t{128}, std::size_t{256}})
            entries.push_back({"same recursion, spline, n = " + std::to_string(n),
                               std::make_unique<HwMethod>(HwMethod{HwMethod::DynamicSpline, n, 5.0, false}), 0, 1});
        for (std::size_t n : {std::size_t{16}, std::size_t{24}, std::size_t{32}, std::size_t{48}, std::size_t{64}, std::size_t{128}})
            entries.push_back({"same recursion, graded spline, n = " + std::to_string(n),
                               std::make_unique<HwMethod>(HwMethod{HwMethod::DynamicGraded, n, 5.0, false}), 0, 1});
        for (Real k : {2.0, 3.0, 4.0, 6.0, 8.0})
            entries.push_back({"dynamic Chebyshev, n = 32, domain " + std::to_string(static_cast<int>(k)) + " sd",
                               std::make_unique<HwMethod>(HwMethod{HwMethod::Dynamic, 32, k, false}), 0, 1});

        // The engine without any option: what the paths and the exercised swaps cost anyway.
        std::printf("%-40s %8s %8s %8s %8s %8s %8s %8s %9s %9s %9s\n", "method (errors in % of value today)", "V max", "V rms", "EE max",
                    "PFE max", "CVA(%)", "today", "flips %", "integr.", "build s", "engine s");
        for (const Entry &en : entries)
        {
            Errors m;
            std::size_t evals = 0;
            Real build = 0.0, engine_cpu = 0.0, today = 0.0, flips = 0.0, ee_mc = 0.0, cva_mc = 0.0;
            for (int s = 0; s < en.runs; ++s)
            {
                ExposureSimulationSettings set;
                set.paths = paths;
                set.seed = 2026 + static_cast<std::uint64_t>(s);
                set.pilot_paths = en.pilot;
                Real b = 0.0;
                const auto make = [&]() -> std::unique_ptr<FutureValue>
                {
                    if (en.how)
                        return std::make_unique<NodeBermudan>(bermudan, model, *en.how, &b);
                    return quantModeling::make_future_value(bermudan, model);
                };
                {
                    // Alone, for the time and the integrand's evaluations.
                    g_evals = 0;
                    HullWhiteExposureEngine e(model);
                    e.add(make());
                    const Real t0 = cpu_seconds();
                    const ExposurePaths cube = e.simulate(set);
                    const Real whole = cpu_seconds() - t0;
                    engine_cpu += whole;
                    today = cube.trade_values_today[0];
                    evals = g_evals;
                    if (!en.how)
                    {
                        // The regression's build: simulate() again finds the fits done.
                        const Real t1 = cpu_seconds();
                        const ExposurePaths again = e.simulate(set);
                        b = whole - (cpu_seconds() - t1);
                    }
                    build += b;
                }
                HullWhiteExposureEngine e(model);
                auto tested = make();
                auto oracle = std::make_unique<NodeBermudan>(bermudan, model, reference, nullptr);
                const FutureValue *ta = tested.get(), *tr = oracle.get();
                e.add(std::move(tested));
                e.add(std::move(oracle));
                const ExposurePaths cube = e.simulate(set);
                const ExposureStatistics a = exposure_statistics(cube, {0}, 0.975), r = exposure_statistics(cube, {1}, 0.975);
                // The state is read back from the path's deflator, P(0, T*) / P(t, T* | x). A path
                // the two rules exercise on different dates holds different things: counted apart.
                Gap g;
                std::size_t flipped = 0;
                const std::size_t dates = cube.dates();
                Vec x_path(dates, 0.0);
                for (std::size_t p = 0; p < paths; ++p)
                {
                    for (std::size_t i = 0; i < dates; ++i)
                    {
                        const Time t = cube.times[i];
                        const Real G = model.G(t, bermudan.swap.maturity());
                        if (G > 1e-8)
                            x_path[i] = (std::log(cube.discount_weight[p * dates + i] / cube.discount[i]) -
                                         0.5 * G * G * model.y(t)) /
                                        G;
                    }
                    if (ta->regime(dates - 1, x_path.data()) != tr->regime(dates - 1, x_path.data()))
                    {
                        ++flipped;
                        continue;
                    }
                    for (std::size_t i = 0; i < dates; ++i)
                        g.add(cube.trade_values[0][p * dates + i] - cube.trade_values[1][p * dates + i]);
                }
                flips += 100.0 * static_cast<Real>(flipped) / static_cast<Real>(paths);
                Errors x;
                Real ca = 0.0, cr = 0.0, sv = 1.0;
                Real worst_mc = 0.0;
                for (std::size_t i = 0; i < a.times.size(); ++i)
                {
                    x.ee = std::max(x.ee, std::abs(a.discounted_ee[i] - r.discounted_ee[i]));
                    x.pfe = std::max(x.pfe, std::abs(a.pfe[i] - r.pfe[i]));
                    worst_mc = std::max(worst_mc, r.discounted_ee_error[i]);
                    const Real sn = std::exp(-kHazard * a.times[i]);
                    ca += (sv - sn) * a.discounted_ee[i];
                    cr += (sv - sn) * r.discounted_ee[i];
                    sv = sn;
                }
                const Real u = 100.0 / lattice;
                m.max += u * u * g.max * g.max;
                m.rms += u * u * g.rms() * g.rms();
                m.ee += u * u * x.ee * x.ee;
                m.pfe += u * u * x.pfe * x.pfe;
                m.cva += 1e4 * (ca / cr - 1.0) * (ca / cr - 1.0);
                ee_mc = u * worst_mc;
                cva_mc = kLgd * cr;
            }
            const auto runs = static_cast<Real>(en.runs);
            std::printf("%-40s %8.1e %8.1e %8.1e %8.1e %8.1e %8.1e %8.3f %9zu %9.4f %9.3f\n", en.name.c_str(), std::sqrt(m.max / runs),
                        std::sqrt(m.rms / runs), std::sqrt(m.ee / runs), std::sqrt(m.pfe / runs), std::sqrt(m.cva / runs),
                        100.0 * std::abs(today / lattice - 1.0), flips / runs, evals, build / runs, engine_cpu / runs);
            if (&en == &entries.front())
                std::printf("    (Monte-Carlo error of EE itself at 20 000 paths: up to %.2f %% of value today; CVA %.4f on 100)\n",
                            ee_mc, cva_mc);
            std::fflush(stdout);
        }
    }

    // ── 5. Nodes priced by Monte Carlo ───────────────────────────────────────

    void run_noise()
    {
        std::printf("\n== noise: Black-Scholes put, 6 months left of 1 year, vol 20 %%, node values by Monte Carlo, 65 536 inner paths in all, "
                    "400 repetitions ==\n");
        const Real tau = 0.5, sig = 0.2, sd = sig * std::sqrt(0.5), mu = (kRate - kDiv - 0.5 * sig * sig) * tau;
        const Real df = std::exp(-kRate * tau);
        const auto exact = [&](Real x)
        {
            const Real F = std::exp(x + (kRate - kDiv) * tau), s = sig * std::sqrt(tau);
            const Real d1 = std::log(F / kK) / s + 0.5 * s;
            return df * (kK * norm_cdf(s - d1) - F * norm_cdf(-d1));
        };
        std::mt19937_64 rng(77);
        std::normal_distribution<Real> gauss;
        const std::size_t budget = 65536, states = 2000;
        const int reps = 400;
        const Real m = std::log(kS0) + mu;
        Vec x(states);
        for (Real &y : x)
            y = m + sd * gauss(rng);
        const Real lo = m - 4.0 * sd, hi = m + 4.0 * sd;
        const Real v0 = exact(m);
        std::printf("errors in %% of the value at the median state (%.4f), rms over repetitions; sup over the domain on 401 points\n", v0);
        std::printf("%-28s %10s %12s %12s %12s %12s %12s\n", "method", "Lebesgue", "node rms", "noise rms", "noise sup", "sup/node max",
                    "bias rms");
        for (std::size_t n : {std::size_t{8}, std::size_t{16}, std::size_t{32}})
            for (const bool crn : {false, true})
            {
                // Lebesgue constant on 2 001 points, from the cardinal functions.
                std::vector<Cheb> card;
                for (std::size_t k = 0; k < n; ++k)
                {
                    Vec e(n, 0.0);
                    e[k] = 1.0;
                    Cheb c;
                    c.lo = lo;
                    c.hi = hi;
                    c.set(e);
                    card.push_back(c);
                }
                Real lebesgue = 0.0;
                for (int i = 0; i <= 2000; ++i)
                {
                    Real s = 0.0;
                    for (const Cheb &c : card)
                        s += std::abs(c(lo + (hi - lo) * i / 2000.0));
                    lebesgue = std::max(lebesgue, s);
                }
                const std::size_t M = budget / n;
                const Cheb clean(lo, hi, n, exact);
                Real node_sq = 0.0, noise_sq = 0.0, sup_sq = 0.0, worst_ratio = 0.0, bias_sq = 0.0;
                for (Real y : x)
                    bias_sq += std::pow(clean(y) - exact(y), 2) / static_cast<Real>(states);
                Vec z(M);
                for (int r = 0; r < reps; ++r)
                {
                    Vec e(n);
                    Real node_max = 0.0;
                    for (std::size_t k = 0; k < n; ++k)
                    {
                        if (!crn || k == 0)
                            for (Real &g : z)
                                g = gauss(rng);
                        const Real a = cheb_node(k, n, lo, hi) + mu;
                        Real s = 0.0;
                        for (Real g : z)
                            s += put(std::exp(a + sd * g));
                        e[k] = df * s / static_cast<Real>(M) - exact(a - mu);
                        node_sq += e[k] * e[k] / static_cast<Real>(n);
                        node_max = std::max(node_max, std::abs(e[k]));
                    }
                    Cheb c;
                    c.lo = lo;
                    c.hi = hi;
                    c.set(e);
                    for (Real y : x)
                        noise_sq += c(y) * c(y) / static_cast<Real>(states);
                    Real sup = 0.0;
                    for (int i = 0; i <= 400; ++i)
                        sup = std::max(sup, std::abs(c(lo + (hi - lo) * i / 400.0)));
                    sup_sq += sup * sup;
                    worst_ratio = std::max(worst_ratio, sup / node_max);
                }
                const Real u = 100.0 / v0;
                std::printf("%-28s %10.2f %12.3f %12.3f %12.3f %12.2f %12.4f\n",
                            ("Chebyshev " + std::to_string(n) + (crn ? ", common draws" : ", independent")).c_str(), lebesgue,
                            u * std::sqrt(node_sq / reps), u * std::sqrt(noise_sq / reps), u * std::sqrt(sup_sq / reps), worst_ratio,
                            u * std::sqrt(bias_sq));
            }
        // The regression on the same number of paths: one payoff per state.
        Real err = 0.0;
        for (int r = 0; r < 100; ++r)
        {
            Vec rows(budget), t(budget);
            for (std::size_t p = 0; p < budget; ++p)
            {
                rows[p] = m + sd * gauss(rng);
                t[p] = df * put(std::exp(rows[p] + mu + sd * gauss(rng)));
            }
            const auto f = BucketedRegression::fit(rows, 1, t, resolved(RegressionSettings{}));
            for (Real y : x)
                err += std::pow(f(&y) - exact(y), 2) / static_cast<Real>(states);
        }
        std::printf("%-28s %10s %12s %12.3f   (noise and bias together, 100 repetitions)\n", "regression, 65 536 paths", "", "",
                    100.0 / v0 * std::sqrt(err / 100.0));
    }
} // namespace

int main(int argc, char **argv)
{
    std::vector<std::string> what(argv + 1, argv + argc);
    const auto wants = [&](const char *name)
    { return what.empty() || std::find(what.begin(), what.end(), name) != what.end(); };
    if (wants("slices"))
        run_slices();
    if (wants("lv"))
        run_lv();
    if (wants("heston"))
        run_heston();
    if (wants("hw"))
        run_hw(true);
    else if (wants("hwfast"))
        run_hw(false);
    if (wants("noise"))
        run_noise();
    return 0;
}
