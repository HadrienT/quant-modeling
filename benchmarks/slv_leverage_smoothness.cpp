// Issue #374, lead 8a: is a C1 leverage in the strike worth it? The SLV
// leverage is read linear by pieces in the strike and as a staircase in time
// (mc::leverage_staircase); its slope jumps at every node, which is why an
// exact (pathwise) second order through it is refused (src/scripting/ir_ad.cpp,
// tangent(): GridLevAccum). This bench reads the site's own leverage -- the
// forward Fokker-Planck PDE's (calibrate_slv_leverage_pde with the settings of
// api/app/stochastic_vol.py: 400 spot cells, concentration 0.5, 200 steps a
// year, power 2, one corrector pass, every second spot node kept) on the
// frozen SPY market of #454 -- in four ways, the time staircase kept:
//
//   lin   linear in the strike, the library's convention (201 nodes)
//   her   the C1 cubic Hermite of mc::GridView::strike_hermite (same nodes)
//   spl   a natural C2 cubic spline (same nodes; Cozma, Mariapragassam &
//         Reisinger, arXiv 1701.06001, section 3.4: "cubic splines in spot
//         and piecewise constant in time", flat outside)
//   all   linear on all the nodes of the PDE's grid
//
//     slv_leverage_smoothness <fixture> <experiment> [key=value...]
//
//   check    the bench's own lookups against the library's
//   rough    the leverage's roughness: slope jumps of lin, L'' of her and spl
//   reprice  every quoted option of the surface: Monte Carlo on common draws
//            (paired differences between readings; paths, dt, seed), then the
//            forward PDE with the leverage fixed (no noise)
//   greeks   T, dt, paths, seed, delta: gamma, and two vannas (v0, and a relative
//            shift of the whole leverage), exact pathwise second order against
//            the common-random-number bump of the pathwise first order;
//            variance, kurtosis, the largest path's share, Hill's tail index
//            and the variance's growth with the paths. heston=1: L = 1.
//   pde      T, delta (0: the hard call): the 2D backward PDE's gamma and vannas (the
//            reference); fine=0 leaves the 800 x 200 x 200 grid out
//   cost     the lookup's thread CPU time, two nodes against four
//
// The payoff's own kink. A call has no pathwise gamma. Two smoothings, both
// exact:
//   g      the payoff g(S) = E[(S e^{delta Z - delta^2/2} - K)^+] = S N(d1) - K N(d2), a call
//          on the spot times an independent lognormal of width delta. Every
//          method (paths, bumps, PDE) prices this same payoff: no bias
//          between them, and the payoff's second derivative is bounded, so
//          that a large variance is the path's.
//   last   the conditional expectation of the hard call over the last Euler
//          step (the library's lastStepCall): Black's formula on the step's
//          own standard deviation L sqrt(v+ dt).
//
// Second order by hand. x = ln S less the forward's carry; a step is
//   x' = x - y^2 dt / 2 + y sqrt(dt) z,   y = m(x, v) sqrt(v+),
// with m the leverage held over the step (step=held: L(S); step=corr: the
// library's slv_step_leverage, L sqrt(1 + 2 L' S rho xi w), #672, the site's).
// Tangents to ln S0 (p) and to w = v0 or eps (L -> (1 + eps) L):
//   x'_p  = x_p + A y_p,             A = -y dt + sqrt(dt) z
//   x'_pw = x_pw + A y_pw - dt y_p y_w
//   y_p = m_x x_p s,  y_pp = (m_xx x_p^2 + m_x x_pp) s, ...
// "naive": the same on lin with L'' = 0 inside the cells, what lifting the
// refusal without 8a would compute.
//
// One thread. CPU times are the thread's (CLOCK_THREAD_CPUTIME_ID).

#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/volatility.hpp"
#include "quantModeling/utils/rng.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <queue>
#include <string>
#include <vector>

using namespace quantModeling;
using qm_bench::Market;
using qm_bench::Slice;

namespace
{
    double cpu_seconds()
    {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
    }

    double Phi(double x)
    {
        return 0.5 * std::erfc(-x / std::numbers::sqrt2);
    }
    double phi(double x)
    {
        return std::exp(-0.5 * x * x) / std::sqrt(2.0 * std::numbers::pi);
    }

    // ---- the leverage's readings ------------------------------------------

    enum Mode
    {
        LIN,
        HER,
        SPL,
        ALL,
        N_MODES
    };
    const char *mode_name[] = {"lin", "her", "spl", "all"};

    /// One reading of one leverage grid: in cell i of column j,
    /// L(S) = c0 + u (c1 + u (c2 + u c3)), u = S - K_i, flat outside.
    struct Lev
    {
        std::vector<double> K, T, L; ///< L K-major, as the library's
        std::vector<double> c;       ///< [j][i][4]
        std::size_t nK() const { return K.size(); }
        std::size_t nT() const { return T.size(); }
        mc::GridView<double> view() const
        {
            mc::GridView<double> g;
            g.K = K.data();
            g.nK = static_cast<int>(K.size());
            g.T_grid = T.data();
            g.nT = static_cast<int>(T.size());
            g.v = L.data();
            return g;
        }
        /// The column mc::leverage_staircase reads at time t.
        std::size_t column(double t) const
        {
            const double tc = std::clamp(t, T.front(), T.back());
            const int j = mc::lower_index(T.data(), static_cast<int>(T.size()), tc);
            return static_cast<std::size_t>(j > 0 ? j - 1 : 0);
        }
    };

    Lev make_reading(const std::vector<double> &K, const std::vector<double> &T, const std::vector<double> &L, Mode mode)
    {
        Lev r{K, T, L, {}};
        const std::size_t nK = K.size(), nT = T.size();
        r.c.resize(nT * (nK - 1) * 4);
        const auto g = r.view();
        std::vector<double> m(nK), y(nK);
        for (std::size_t j = 0; j < nT; ++j)
        {
            for (std::size_t i = 0; i < nK; ++i)
                y[i] = L[i * nT + j];
            if (mode == HER)
                for (std::size_t i = 0; i < nK; ++i)
                {
                    double a, b, cc;
                    g.node_slope(static_cast<int>(i), a, b, cc);
                    m[i] = b * y[i] + (i > 0 ? a * y[i - 1] : 0.0) + (i + 1 < nK ? cc * y[i + 1] : 0.0);
                }
            if (mode == SPL) // natural spline: M'' by the tridiagonal, then the slopes
            {
                std::vector<double> d(nK, 0.0), cp(nK, 0.0), M(nK, 0.0);
                for (std::size_t i = 1; i + 1 < nK; ++i)
                {
                    const double h0 = K[i] - K[i - 1], h1 = K[i + 1] - K[i];
                    const double rhs = 6.0 * ((y[i + 1] - y[i]) / h1 - (y[i] - y[i - 1]) / h0);
                    const double den = 2.0 * (h0 + h1) - h0 * cp[i - 1];
                    cp[i] = h1 / den;
                    d[i] = (rhs - h0 * d[i - 1]) / den;
                }
                for (std::size_t i = nK - 1; i-- > 1;)
                    M[i] = d[i] - cp[i] * M[i + 1];
                for (std::size_t i = 0; i + 1 < nK; ++i)
                {
                    const double h = K[i + 1] - K[i];
                    m[i] = (y[i + 1] - y[i]) / h - h * (2.0 * M[i] + M[i + 1]) / 6.0;
                }
                const double h = K[nK - 1] - K[nK - 2];
                m[nK - 1] = (y[nK - 1] - y[nK - 2]) / h + h * (M[nK - 2] + 2.0 * M[nK - 1]) / 6.0;
            }
            for (std::size_t i = 0; i + 1 < nK; ++i)
            {
                double *q = &r.c[(j * (nK - 1) + i) * 4];
                const double h = K[i + 1] - K[i], s = (y[i + 1] - y[i]) / h;
                q[0] = y[i];
                if (mode == LIN || mode == ALL)
                    q[1] = s, q[2] = q[3] = 0.0;
                else
                {
                    q[1] = m[i];
                    q[2] = (3.0 * s - 2.0 * m[i] - m[i + 1]) / h;
                    q[3] = (m[i] + m[i + 1] - 2.0 * s) / (h * h);
                }
            }
        }
        return r;
    }

    /// L and its derivatives in ln S.
    struct Jet
    {
        double l = 1.0, l1 = 0.0, l2 = 0.0, l3 = 0.0;
    };

    /// order: how many derivatives.
    template <int order>
    Jet read_lev(const Lev &g, std::size_t col, double S, int &hint)
    {
        Jet r;
        const std::size_t nK = g.K.size();
        const double Sc = std::clamp(S, g.K.front(), g.K.back());
        int i0, i1;
        mc::bracket(g.K.data(), static_cast<int>(nK), Sc, i0, i1, &hint);
        const double *q = &g.c[(col * (nK - 1) + static_cast<std::size_t>(i0)) * 4];
        const double u = Sc - g.K[static_cast<std::size_t>(i0)];
        const double L = q[0] + u * (q[1] + u * (q[2] + u * q[3]));
        if (L <= 1e-4) // the library's floor
        {
            r.l = 1e-4;
            return r;
        }
        r.l = L;
        if constexpr (order >= 1)
            if (Sc == S)
            {
                const double d1 = q[1] + u * (2.0 * q[2] + 3.0 * u * q[3]);
                r.l1 = S * d1;
                if constexpr (order >= 2)
                {
                    const double d2 = 2.0 * q[2] + 6.0 * u * q[3];
                    r.l2 = S * S * d2 + S * d1;
                    if constexpr (order >= 3)
                        r.l3 = S * S * S * 6.0 * q[3] + 3.0 * S * S * d2 + S * d1;
                }
            }
        return r;
    }

    struct Readings
    {
        std::array<Lev, N_MODES> lev;
        double clamped = 0.0;
    };

    /// The site's calibration (api/app/stochastic_vol.py), read four ways.
    Readings site_leverage(const Market &m)
    {
        SLVPdeCalibrationSettings cs;
        cs.x_intervals = 400;
        cs.x_concentration = 0.5;
        cs.steps_per_year = 200.0;
        cs.corrector_iterations = 1;
        const double t0 = cpu_seconds();
        const SLVLeverageGrid g =
            calibrate_slv_leverage_pde(m.spot, m.rate, m.dividend, m.heston, m.K_grid, m.T_grid, m.sigma_loc, cs,
                                       &*m.curve);
        const std::size_t nT = g.T_grid.size();
        std::vector<double> K2, L2;
        for (std::size_t i = 0; i < g.K_grid.size(); i += 2) // keep_every_nth_spot, stride 2
        {
            K2.push_back(g.K_grid[i]);
            L2.insert(L2.end(), g.leverage.begin() + static_cast<std::ptrdiff_t>(i * nT),
                      g.leverage.begin() + static_cast<std::ptrdiff_t>((i + 1) * nT));
        }
        if (g.K_grid.size() % 2 == 0) // the last node always kept
        {
            K2.push_back(g.K_grid.back());
            L2.insert(L2.end(), g.leverage.end() - static_cast<std::ptrdiff_t>(nT), g.leverage.end());
        }
        Readings r;
        r.clamped = g.clamped_mass;
        r.lev[LIN] = make_reading(K2, g.T_grid, L2, LIN);
        r.lev[HER] = make_reading(K2, g.T_grid, L2, HER);
        r.lev[SPL] = make_reading(K2, g.T_grid, L2, SPL);
        r.lev[ALL] = make_reading(g.K_grid, g.T_grid, g.leverage, ALL);
        std::printf("leverage: %zu nodes (%zu kept) x %zu columns, clamped mass %.5f, %.1f s of CPU\n", g.K_grid.size(),
                    K2.size(), nT, r.clamped, cpu_seconds() - t0);
        const auto up = std::upper_bound(K2.begin(), K2.end(), m.spot);
        std::printf("the spot %.4f sits in the kept cell [%.4f, %.4f]\n", m.spot, *(up - 1), *up);
        return r;
    }

    // ---- statistics ----------------------------------------------------------

    /// Mean, variance, kurtosis, the largest sample's share of the sum of
    /// squares, Hill's index on the 500 largest |x|, the variance at powers of 4.
    struct Stat
    {
        double n = 0, m1 = 0, m2 = 0, m3 = 0, m4 = 0, ss = 0, big = 0;
        std::vector<double> growth;
        double next = 4096;
        std::priority_queue<double, std::vector<double>, std::greater<>> top;
        void add(double x)
        {
            const double n0 = n;
            n += 1;
            const double d = x - m1, dn = d / n, dn2 = dn * dn, t = d * dn * n0;
            m1 += dn;
            m4 += t * dn2 * (n * n - 3 * n + 3) + 6 * dn2 * m2 - 4 * dn * m3;
            m3 += t * dn * (n - 2) - 3 * dn * m2;
            m2 += t;
            ss += x * x;
            big = std::max(big, x * x);
            const double a = std::abs(x);
            if (top.size() < 501)
                top.push(a);
            else if (a > top.top())
                top.pop(), top.push(a);
            if (n == next)
            {
                growth.push_back(var());
                next *= 4;
            }
        }
        double var() const { return m2 / (n - 1); }
        double se() const { return std::sqrt(var() / n); }
        double kurt() const { return n * m4 / (m2 * m2); }
        double share() const { return big / ss; }
        double hill() const
        {
            auto q = top;
            if (q.size() < 501 || !(q.top() > 0))
                return NAN;
            const double x0 = q.top();
            q.pop();
            double s = 0;
            while (!q.empty())
                s += std::log(q.top() / x0), q.pop();
            return 500.0 / s;
        }
    };

    // ---- time grids -------------------------------------------------------------

    struct Steps
    {
        std::vector<double> t0, dt, F0; ///< F0: F(t0) / S0
    };

    /// Steps of at most dt, landing on `dates` (SLVSimModel's timeline).
    Steps make_steps(const Market &m, const std::vector<double> &dates, double dt)
    {
        Steps s;
        double t = 0.0;
        for (double d : dates)
        {
            const int n = std::max(1, static_cast<int>(std::ceil((d - t) / dt - 1e-9)));
            const double h = (d - t) / n;
            for (int i = 0; i < n; ++i)
            {
                s.t0.push_back(t + i * h);
                s.dt.push_back(h);
                s.F0.push_back(m.forward(t + i * h) / m.spot);
            }
            t = d;
        }
        return s;
    }

    struct Quote
    {
        double T, K, F, df, z, iv, price, vega;
        bool call;
        std::size_t date;
    };

    /// slv_repricing.cpp's options: out of the money, inside the quoted band.
    std::vector<Quote> quotes_of(const Market &m, std::vector<double> &dates)
    {
        std::vector<Quote> out;
        for (const Slice &s : m.slices)
        {
            if (s.ttm < 0.05 || s.ttm > m.T_grid.back())
                continue;
            const double F = m.forward(s.ttm), df = m.discount(s.ttm), atm = m.implied_vol(0.0, &s);
            bool any = false;
            for (double z : {-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0})
            {
                const double k = z * atm * std::sqrt(s.ttm);
                if (k < s.k_lo || k > s.k_hi)
                    continue;
                Quote q{s.ttm, F * std::exp(k), F, df, z, m.implied_vol(k, &s), 0, 0, k >= 0, dates.size()};
                const double c = black76_call_price(F, q.K, q.T, q.iv, df);
                q.price = q.call ? c : c - df * (F - q.K);
                q.vega = black76_vega(F, q.K, q.T, q.iv, df);
                out.push_back(q);
                any = true;
            }
            if (any)
                dates.push_back(s.ttm);
        }
        return out;
    }

    // ---- experiments -----------------------------------------------------------

    void check(const Market &m, const Readings &r)
    {
        Pcg32 rng(11, 1);
        double e0 = 0, e1 = 0, h0 = 0, h1 = 0, h2 = 0, h3 = 0;
        for (int k = 0; k < 200000; ++k)
        {
            const double S = m.spot * std::exp(0.5 * (uniform01(rng) - 0.55)), t = 4.0 * uniform01(rng);
            int a = -1, b = -1;
            const Lev &l = r.lev[LIN], &h = r.lev[HER];
            const Jet jl = read_lev<1>(l, l.column(t), S, a);
            e0 = std::max(e0, std::abs(jl.l - mc::leverage_staircase(l.view(), S, t)));
            e1 = std::max(e1, std::abs(jl.l1 / S - mc::leverage_staircase_slope(l.view(), S, t)) * S);
            const std::size_t c = h.column(t);
            const Jet jh = read_lev<3>(h, c, S, b);
            int id[4];
            double w[4], dw[4], d2[4], d3[4], L = 0, L1 = 0, L2 = 0, L3 = 0;
            h.view().strike_hermite(S, id, w, dw);
            h.view().strike_hermite_curvature(S, id, d2);
            h.view().strike_hermite_third(S, id, d3);
            for (int i = 0; i < 4; ++i)
            {
                const double y = h.view().at(id[i], static_cast<int>(c));
                L += w[i] * y, L1 += dw[i] * y, L2 += d2[i] * y, L3 += d3[i] * y;
            }
            h0 = std::max(h0, std::abs(jh.l - L));
            h1 = std::max(h1, std::abs(jh.l1 - S * L1));
            h2 = std::max(h2, std::abs(jh.l2 - S * S * L2 - S * L1) / (1 + std::abs(jh.l2)));
            h3 = std::max(h3, std::abs(jh.l3 - S * S * S * L3 - 3 * S * S * L2 - S * L1) / (1 + std::abs(jh.l3)));
        }
        std::printf("check, 200,000 random (S, t): largest gap to the library's lookups\n"
                    "  lin: L %.1e, S dL/dS %.1e (mc::leverage_staircase, _slope)\n"
                    "  her: L %.1e, S L' %.1e, second %.1e, third %.1e relative (strike_hermite and its derivatives)\n",
                    e0, e1, h0, h1, h2, h3);
    }

    void rough(const Market &m, const Readings &r)
    {
        std::printf("\nroughness per column, over the nodes within two local standard deviations of the forward:\n"
                    "ln K spacing at the spot, range of L, S L', rms second difference of L across nodes,\n"
                    "slope jump of lin in ln K (rms, max), L_xx = d2 L / d(ln S)^2 of her and spl (rms, max) and the\n"
                    "jump of her's L_xx at the nodes (rms), and how often L_xx of her changes sign from cell to cell\n"
                    "(a smooth L changes it a few times, noise at every other cell)\n");
        std::printf("%6s %5s %7s | %5s %5s %8s | %8s | %7s %7s | %7s %7s | %7s %7s | %8s | %5s\n", "t", "nodes", "dlnK",
                    "Lmin", "Lmax", "max|L_x|", "rms D2", "jump", "max", "her", "max", "spl", "max", "her jmp", "signs");
        const Lev &l = r.lev[LIN], &h = r.lev[HER], &sp = r.lev[SPL];
        for (double t : {0.02, 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 4.0})
        {
            const std::size_t c = l.column(t);
            const Slice *near = &m.slices.front();
            for (const Slice &s : m.slices)
                if (std::abs(s.ttm - t) < std::abs(near->ttm - t))
                    near = &s;
            const double F = m.forward(t), w = 2.0 * m.implied_vol(0.0, near) * std::sqrt(t);
            double lo = 1e9, hi = 0, mx1 = 0, s2 = 0, sj = 0, mj = 0, sh = 0, mh = 0, ss = 0, ms = 0, hj = 0;
            int n = 0, signs = 0, ncell = 0, prev = 0;
            double dl = 0;
            for (std::size_t i = 1; i + 1 < l.nK(); ++i)
            {
                const double K = l.K[i];
                if (std::abs(std::log(K / F)) > w)
                    continue;
                const double y0 = l.L[(i - 1) * l.nT() + c], y1 = l.L[i * l.nT() + c], y2 = l.L[(i + 1) * l.nT() + c];
                lo = std::min(lo, y1), hi = std::max(hi, y1);
                const double g0 = K * (y1 - y0) / (K - l.K[i - 1]), g1 = K * (y2 - y1) / (l.K[i + 1] - K);
                mx1 = std::max({mx1, std::abs(g0), std::abs(g1)});
                s2 += (y2 - 2 * y1 + y0) * (y2 - 2 * y1 + y0);
                sj += (g1 - g0) * (g1 - g0), mj = std::max(mj, std::abs(g1 - g0));
                if (K <= m.spot && m.spot < l.K[i + 1])
                    dl = std::log(l.K[i + 1] / K);
                ++n;
                int a = -1;
                const double lh = read_lev<2>(h, c, K * (1 - 1e-12), a).l2, rh = read_lev<2>(h, c, K * (1 + 1e-12), a).l2;
                hj += (rh - lh) * (rh - lh);
                for (int k = 0; k < 8; ++k)
                {
                    const double S = K + (l.K[i + 1] - K) * (k + 0.5) / 8.0;
                    const double a2 = read_lev<2>(h, c, S, a).l2, b2 = read_lev<2>(sp, c, S, a).l2;
                    sh += a2 * a2, mh = std::max(mh, std::abs(a2));
                    ss += b2 * b2, ms = std::max(ms, std::abs(b2));
                    ++ncell;
                }
                const double mid = y2 - 2 * y1 + y0;
                const int sg = mid > 0 ? 1 : -1;
                signs += prev != 0 && sg != prev;
                prev = sg;
            }
            if (n == 0)
                continue;
            std::printf("%6.2f %5d %7.4f | %5.2f %5.2f %8.2f | %8.5f | %7.2f %7.2f | %7.1f %7.1f | %7.1f %7.1f | %8.1f | %2d/%d\n",
                        t, n, dl, lo, hi, mx1, std::sqrt(s2 / n), std::sqrt(sj / n), mj, std::sqrt(sh / ncell), mh,
                        std::sqrt(ss / ncell), ms, std::sqrt(hj / n), signs, n - 1);
        }
    }

    void reprice(const Market &m, const Readings &r, std::size_t paths, double dt, std::uint64_t seed, int fwd_nx,
                 bool pde_part)
    {
        std::vector<double> dates;
        const std::vector<Quote> qs = quotes_of(m, dates);
        const Steps st = make_steps(m, dates, dt);
        const std::size_t ns = st.dt.size(), nq = qs.size();
        const HestonParams &H = m.heston;
        const mc::HestonParamsT<double> h{H.v0, H.kappa, H.theta, H.xi, H.rho};
        // The staircase column of each step, read at its end as SLVSimModel does.
        std::vector<std::size_t> col(ns);
        for (std::size_t i = 0; i < ns; ++i)
            col[i] = r.lev[LIN].column(st.t0[i] + st.dt[i]);
        // [scheme][mode]: scheme 0 the site's (QE, corrected leverage), 1 full-truncation Euler, held leverage.
        std::vector<Stat> value(2 * N_MODES * nq), diff(2 * N_MODES * nq);
        Pcg32 rng(seed, 3);
        NormalBoxMuller normal;
        const double c0 = cpu_seconds(), xi = h.xi, rho = h.rho, rb = std::sqrt(1 - rho * rho);
        for (std::size_t p = 0; p < paths; ++p)
        {
            double x[2][N_MODES], v[2] = {h.v0, h.v0}, pay[2][N_MODES] = {};
            int hint[2][N_MODES];
            for (int s = 0; s < 2; ++s)
                for (int k = 0; k < N_MODES; ++k)
                    x[s][k] = std::log(m.spot), hint[s][k] = -1;
            std::size_t q = 0, d = 0;
            for (std::size_t i = 0; i < ns; ++i)
            {
                const double zv = normal(rng), zs = normal(rng), h_ = st.dt[i], sq = std::sqrt(h_);
                double vq = v[0];
                for (int k = 0; k < N_MODES; ++k)
                {
                    const double S = st.F0[i] * std::exp(x[0][k]);
                    const Jet j = read_lev<1>(r.lev[static_cast<std::size_t>(k)], col[i], S, hint[0][k]);
                    const double L = mc::slv_corrected_leverage(j.l, j.l1, 1.0, v[0], h.kappa, h.theta, h.xi, h.rho, h_);
                    double mean, sd;
                    vq = v[0];
                    mc::qe_variance_step(h, L, 0.0, 0.0, vq, h_, zv, mean, sd);
                    x[0][k] += mean + sd * zs;
                }
                v[0] = vq;
                const double vp = std::max(v[1], 1e-10), sv = std::sqrt(vp), zx = rho * zv + rb * zs;
                for (int k = 0; k < N_MODES; ++k)
                {
                    const double S = st.F0[i] * std::exp(x[1][k]);
                    const double y = read_lev<0>(r.lev[static_cast<std::size_t>(k)], col[i], S, hint[1][k]).l * sv;
                    x[1][k] += -0.5 * y * y * h_ + y * sq * zx;
                }
                v[1] += h.kappa * (h.theta - vp) * h_ + xi * sv * sq * zv;
                if (d < dates.size() && std::abs(st.t0[i] + h_ - dates[d]) < 1e-12)
                {
                    for (; q < nq && qs[q].date == d; ++q)
                    {
                        const Quote &o = qs[q];
                        for (int s = 0; s < 2; ++s)
                            for (int k = 0; k < N_MODES; ++k)
                            {
                                const double S = o.F / m.spot * std::exp(x[s][k]);
                                pay[s][k] = o.df * std::max(o.call ? S - o.K : o.K - S, 0.0) / o.vega * 1e4;
                                const std::size_t id = static_cast<std::size_t>(s * N_MODES + k) * nq + q;
                                value[id].add(pay[s][k]);
                                diff[id].add(pay[s][k] - pay[s][LIN]);
                            }
                    }
                    ++d;
                }
            }
            if ((p + 1) % (paths / 4) == 0)
                std::fprintf(stderr, "reprice %zu / %zu, %.0f s\n", p + 1, paths, cpu_seconds() - c0);
        }
        std::printf("\nrepricing, Monte Carlo: %zu paths, dt %.5f, %zu steps a path, seed %llu, %.0f s of CPU; implied-vol bp\n"
                    "(standard error); qe: the site's step (QE, corrected leverage); eu: Euler, held leverage\n",
                    paths, dt, ns, static_cast<unsigned long long>(seed), cpu_seconds() - c0);
        std::printf("%6s %5s %6s | %14s | %14s %14s %14s | %14s | %14s\n", "T", "z", "iv %", "qe lin - surf", "qe her - lin",
                    "qe spl - lin", "qe all - lin", "eu lin - surf", "eu her - lin");
        double rms[8] = {}, worst[8] = {}, noise[8] = {};
        for (std::size_t q = 0; q < nq; ++q)
        {
            const Quote &o = qs[q];
            const auto at = [&](std::vector<Stat> &a, int s, int k) -> Stat &
            { return a[static_cast<std::size_t>(s * N_MODES + k) * nq + q]; };
            const double target = o.price / o.vega * 1e4;
            const Stat *cells[] = {&at(value, 0, LIN), &at(diff, 0, HER), &at(diff, 0, SPL), &at(diff, 0, ALL),
                                   &at(value, 1, LIN), &at(diff, 1, HER)};
            std::printf("%6.3f %+5.1f %6.2f |", o.T, o.z, 100 * o.iv);
            for (int k = 0; k < 6; ++k)
            {
                const double e = cells[k]->m1 - (k == 0 || k == 4 ? target : 0.0);
                rms[k] += e * e, worst[k] = std::max(worst[k], std::abs(e)), noise[k] += cells[k]->se() * cells[k]->se();
                std::printf(k == 0 || k == 4 ? " %+7.1f (%4.1f)" : " %+6.2f (%5.3f)", e, cells[k]->se());
                std::printf(k == 0 || k == 3 || k == 4 ? " |" : "");
            }
            std::printf("\n");
        }
        const char *names[] = {"qe lin - surf", "qe her - lin", "qe spl - lin", "qe all - lin", "eu lin - surf", "eu her - lin"};
        for (int k = 0; k < 6; ++k)
            std::printf("  %-14s rms %7.3f  worst %7.3f bp  (rms standard error %.3f), %zu options\n", names[k],
                        std::sqrt(rms[k] / static_cast<double>(nq)), worst[k], std::sqrt(noise[k] / static_cast<double>(nq)), nq);
        if (!pde_part)
            return;

        std::printf("\nrepricing, forward PDE with the leverage fixed (%d x %d cells, 400 steps a year, at least 200): bp\n",
                    fwd_nx, fwd_nx / 4);
        std::printf("%6s %5s | %8s | %8s %8s %8s\n", "T", "z", "lin-surf", "her-lin", "spl-lin", "all-lin");
        double rp[4] = {}, wp[4] = {};
        for (std::size_t d = 0; d < dates.size(); ++d)
        {
            std::vector<std::array<double, 4>> px(nq);
            for (int k = 0; k < N_MODES; ++k)
            {
                pde::PdeModel2D pm;
                pm.curve = *m.curve;
                pm.heston = H;
                const Lev *lv = &r.lev[static_cast<std::size_t>(k)];
                pm.leverage = [lv](Time t, const std::vector<Real> &S, std::vector<Real> &out)
                {
                    const std::size_t c = lv->column(t);
                    int hint = -1;
                    for (std::size_t i = 0; i < S.size(); ++i)
                        out[i] = read_lev<0>(*lv, c, S[i], hint).l;
                };
                pde::SlvPdeSettings ss;
                ss.x_intervals = static_cast<std::size_t>(fwd_nx);
                ss.v_intervals = static_cast<std::size_t>(fwd_nx / 4);
                ss.x_concentration = 0.5;
                ss.time_steps = static_cast<std::size_t>(std::max(200.0, std::ceil(400 * dates[d])));
                ss.time_power = 2.0;
                const pde::SlvPdeCalibration f = pde::solve_forward_2d(pm, dates[d], nullptr, ss);
                const std::size_t nx = f.xgrid.size(), nv = f.vgrid.size();
                std::vector<double> px_mass(nx, 0.0);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                        px_mass[i] += f.p[i + nx * j];
                for (std::size_t q = 0; q < nq; ++q)
                    if (qs[q].date == d)
                    {
                        // The call's mass at the nodes, quadratic correction in the strike's cell left out: common to all readings.
                        double s = 0;
                        for (std::size_t i = 0; i < nx; ++i)
                        {
                            const double S = qs[q].F * std::exp(f.xgrid.x[i]);
                            s += px_mass[i] * std::max(qs[q].call ? S - qs[q].K : qs[q].K - S, 0.0);
                        }
                        px[q][static_cast<std::size_t>(k)] = qs[q].df * s / qs[q].vega * 1e4;
                    }
            }
            for (std::size_t q = 0; q < nq; ++q)
                if (qs[q].date == d)
                {
                    const double e[4] = {px[q][0] - qs[q].price / qs[q].vega * 1e4, px[q][1] - px[q][0], px[q][2] - px[q][0],
                                         px[q][3] - px[q][0]};
                    std::printf("%6.3f %+5.1f | %+8.2f | %+8.3f %+8.3f %+8.3f\n", qs[q].T, qs[q].z, e[0], e[1], e[2], e[3]);
                    for (int k = 0; k < 4; ++k)
                        rp[k] += e[k] * e[k], wp[k] = std::max(wp[k], std::abs(e[k]));
                }
            std::fflush(stdout);
        }
        const char *pn[] = {"lin - surf", "her - lin", "spl - lin", "all - lin"};
        for (int k = 0; k < 4; ++k)
            std::printf("  %-10s rms %7.3f  worst %7.3f bp\n", pn[k], std::sqrt(rp[k] / static_cast<double>(nq)), wp[k]);
    }

    /// The smooth payoff g and its derivatives in x = ln S.
    struct Pay
    {
        double g, gx, gxx;
    };
    Pay smooth_call(double S, double K, double w)
    {
        const double d1 = std::log(S / K) / w + 0.5 * w, a = S * Phi(d1);
        return {a - K * Phi(d1 - w), a, a + S * phi(d1) / w};
    }

    /// A path's spot side: value, tangents to ln S0 (p), v0 (n), eps (e),
    /// and the second-order pp, pn, pe.
    struct Side
    {
        double x = 0, p = 1, n = 0, e = 0, pp = 0, pn = 0, pe = 0;
        double y_last = 0; ///< the last step's vol, and its tangents, for the last-step expectation
        double yp = 0, ypp = 0, x_prev = 0, p_prev = 1, pp_prev = 0;
        int hint = -1;
    };

    struct Kernel
    {
        const Lev *lev;
        bool one;  ///< Heston: L = 1
        bool corr; ///< the site's corrected leverage
        double kappa, theta, xi, rho;
    };

    /// One Euler step of the spot side. order 1: p, n, e; 2: all.
    template <int order>
    void advance(const Kernel &k, Side &s, std::size_t col, double F0, double v, double vn, double dt, double sq, double z)
    {
        Jet m;
        if (!k.one)
            m = read_lev<(order == 2 ? 3 : 2)>(*k.lev, col, F0 * std::exp(s.x), s.hint);
        if (k.corr && !k.one)
        {
            const double vq = std::max(v, 0.0), ekt = std::exp(-k.kappa * dt), mm = k.theta + (vq - k.theta) * ekt;
            const double vb = std::max(0.5 * (vq + mm), 1e-14);
            const double w = (0.5 * vq * dt + k.kappa * (k.theta - vq) * dt * dt / 6.0) / vb;
            const double a = 2.0 * k.rho * k.xi * w, e = a * m.l1;
            Jet c;
            if (1.0 + e > 1e-4)
            {
                const double q = std::sqrt(1.0 + e), q1 = 0.5 * a * m.l2 / q;
                const double q2 = 0.5 * a * m.l3 / q - q1 * q1 / q;
                c.l = m.l * q;
                c.l1 = m.l1 * q + m.l * q1;
                c.l2 = m.l2 * q + 2 * m.l1 * q1 + m.l * q2;
            }
            else
                c.l = 0.01 * m.l, c.l1 = 0.01 * m.l1, c.l2 = 0.01 * m.l2;
            m = c;
        }
        const bool free = v > 1e-10;
        const double vp = free ? v : 1e-10, r = std::sqrt(vp), rn = free ? 0.5 * vn / r : 0.0;
        const double y = m.l * r, A = -y * dt + sq * z;
        const double yp = m.l1 * s.p * r, yn = m.l1 * s.n * r + m.l * rn, ye = m.l1 * s.e * r + y;
        if constexpr (order == 2)
        {
            const double ypp = (m.l2 * s.p * s.p + m.l1 * s.pp) * r;
            const double ypn = (m.l2 * s.p * s.n + m.l1 * s.pn) * r + m.l1 * s.p * rn;
            const double ype = (m.l2 * s.p * s.e + m.l1 * s.pe) * r + yp;
            s.x_prev = s.x, s.p_prev = s.p, s.pp_prev = s.pp;
            s.y_last = y, s.yp = yp, s.ypp = ypp;
            s.pp += A * ypp - dt * yp * yp;
            s.pn += A * ypn - dt * yp * yn;
            s.pe += A * ype - dt * yp * ye;
        }
        s.x += -0.5 * y * y * dt + y * sq * z;
        s.p += A * yp, s.n += A * yn, s.e += A * ye;
    }

    void greeks(const Market &m, const Readings *r, double T, double dt, std::size_t paths, std::uint64_t seed, double width,
                bool heston)
    {
        const Steps st = make_steps(m, {T}, dt);
        const std::size_t ns = st.dt.size();
        const HestonParams &H = m.heston;
        const double FT = m.forward(T), R = FT / m.spot, df = m.discount(T), S0 = m.spot, x0 = std::log(S0);
        const double hs = 0.01, hf = 0.001, hv = 0.1 * H.v0;
        std::vector<std::size_t> col(ns, 0);
        if (!heston)
            for (std::size_t i = 0; i < ns; ++i)
                col[i] = r->lev[LIN].column(st.t0[i] + st.dt[i]);

        // The kernels: held and corrected step, each on lin / her / spl.
        std::vector<Kernel> ker;
        std::vector<std::string> kname;
        if (heston)
            ker.push_back({nullptr, true, false, H.kappa, H.theta, H.xi, H.rho}), kname.push_back("L=1");
        else
            for (int c = 0; c < 2; ++c)
                for (int k : {LIN, HER, SPL})
                {
                    ker.push_back({&r->lev[static_cast<std::size_t>(k)], false, c == 1, H.kappa, H.theta, H.xi, H.rho});
                    kname.push_back(std::string(c ? "corr " : "held ") + mode_name[k]);
                }
        const std::size_t nk = ker.size();
        const std::vector<double> mny = {0.95, 1.0, 1.05};
        enum Est
        {
            G_EXACT,
            G_LAST,
            G_BUMP,
            G_FINE,
            G_GAP, ///< exact - fine bump, paired
            DELTA,
            VE_EXACT,
            VE_BUMP,
            VE_GAP,
            VN_EXACT,
            VN_BUMP,  ///< the pathwise v0-derivative, spot +-1 %
            VN_CROSS, ///< the pathwise delta, v0 +-10 % (the library's #311 bump)
            N_EST
        };
        const char *en[] = {"gamma exact, g", "gamma exact, last step", "gamma bump 1%, g", "gamma bump 0.1%, g",
                            "  exact - bump 0.1%", "delta pathwise, g", "vanna eps exact", "vanna eps bump 1%",
                            "  exact - bump 1%", "vanna v0 exact", "vanna v0: dV/dv0, S0 1%", "vanna v0: delta, v0 10%"};
        std::vector<Stat> stat(nk * mny.size() * N_EST), pair(mny.size() * 4);
        double cpu2 = 0, cpu1 = 0;
        std::vector<double> z1(ns), v_path(ns), vn_path(ns), vup(ns), vdn(ns);
        Pcg32 rng(seed, 5);
        NormalBoxMuller normal;
        const double rb = std::sqrt(1 - H.rho * H.rho), c0 = cpu_seconds();
        double floored = 0, max_vn = 0;
        for (std::size_t p = 0; p < paths; ++p)
        {
            double v = H.v0, vn = 1.0, va = H.v0 + hv, vb = H.v0 - hv;
            const auto stepv = [&](double &w, double z, double h)
            {
                const double wp = std::max(w, 1e-10);
                w += H.kappa * (H.theta - wp) * h + H.xi * std::sqrt(wp * h) * z;
            };
            for (std::size_t i = 0; i < ns; ++i)
            {
                const double a = normal(rng), b = normal(rng), h = st.dt[i];
                z1[i] = a;
                v_path[i] = v, vn_path[i] = vn, vup[i] = va, vdn[i] = vb;
                const double zv = H.rho * a + rb * b;
                const bool fr = v > 1e-10;
                floored += !fr;
                if (fr)
                    vn += -H.kappa * vn * h + H.xi * 0.5 * vn / std::sqrt(v) * std::sqrt(h) * zv;
                max_vn = std::max(max_vn, std::abs(vn));
                stepv(v, zv, h), stepv(va, zv, h), stepv(vb, zv, h);
            }
            double first[3][3] = {};
            for (std::size_t k = 0; k < nk; ++k)
            {
                Side s, up, dn, fu, fd, nu, nd;
                s.x = nu.x = nd.x = x0;
                up.x = x0 + std::log1p(hs), dn.x = x0 + std::log1p(-hs);
                fu.x = x0 + std::log1p(hf), fd.x = x0 + std::log1p(-hf);
                const bool timed = k == 0 && p % 64 == 0;
                double c = timed ? cpu_seconds() : 0.0;
                for (std::size_t i = 0; i < ns; ++i)
                    advance<2>(ker[k], s, col[i], st.F0[i], v_path[i], vn_path[i], st.dt[i], std::sqrt(st.dt[i]), z1[i]);
                if (timed)
                {
                    const double c1 = cpu_seconds();
                    cpu2 += c1 - c;
                    c = c1;
                }
                for (std::size_t i = 0; i < ns; ++i)
                {
                    const double sq = std::sqrt(st.dt[i]);
                    advance<1>(ker[k], up, col[i], st.F0[i], v_path[i], vn_path[i], st.dt[i], sq, z1[i]);
                    advance<1>(ker[k], dn, col[i], st.F0[i], v_path[i], vn_path[i], st.dt[i], sq, z1[i]);
                }
                if (timed)
                    cpu1 += cpu_seconds() - c;
                for (std::size_t i = 0; i < ns; ++i)
                {
                    const double sq = std::sqrt(st.dt[i]);
                    advance<1>(ker[k], fu, col[i], st.F0[i], v_path[i], vn_path[i], st.dt[i], sq, z1[i]);
                    advance<1>(ker[k], fd, col[i], st.F0[i], v_path[i], vn_path[i], st.dt[i], sq, z1[i]);
                    advance<1>(ker[k], nu, col[i], st.F0[i], vup[i], 0.0, st.dt[i], sq, z1[i]);
                    advance<1>(ker[k], nd, col[i], st.F0[i], vdn[i], 0.0, st.dt[i], sq, z1[i]);
                }
                for (std::size_t q = 0; q < mny.size(); ++q)
                {
                    const double K = mny[q] * FT;
                    const auto gx = [&](const Side &a)
                    { return df * smooth_call(R * std::exp(a.x), K, width).gx; };
                    const Pay g = smooth_call(R * std::exp(s.x), K, width);
                    double e[N_EST];
                    const double Vp = df * g.gx * s.p;
                    e[DELTA] = Vp / S0;
                    e[G_EXACT] = (df * (g.gxx * s.p * s.p + g.gx * s.pp) - Vp) / (S0 * S0);
                    // The last step's expectation: Black on f = S before it, sd = y sqrt(dt).
                    {
                        const double sq = std::sqrt(st.dt.back()), sd = s.y_last * sq, f = R * std::exp(s.x_prev);
                        const double d1 = std::log(f / K) / sd + 0.5 * sd, d2 = d1 - sd, ph = f * phi(d1);
                        const double Cx = f * Phi(d1), Cy = ph * sq;
                        double pp = (Cx + ph / sd) * s.p_prev * s.p_prev + Cx * s.pp_prev;
                        if (s.yp != 0.0 || s.ypp != 0.0)
                            pp += 2.0 * (-ph * sq * d2 / sd) * s.p_prev * s.yp + ph * d1 * d2 / sd * sq * sq * s.yp * s.yp +
                                  Cy * s.ypp;
                        e[G_LAST] = (df * pp - df * (Cx * s.p_prev + Cy * s.yp)) / (S0 * S0);
                    }
                    const double Su = S0 * (1 + hs), Sd = S0 * (1 - hs), Fu = S0 * (1 + hf), Fd = S0 * (1 - hf);
                    const double gu = gx(up), gd = gx(dn);
                    e[G_BUMP] = (gu * up.p / Su - gd * dn.p / Sd) / (2 * hs * S0);
                    e[G_FINE] = (gx(fu) * fu.p / Fu - gx(fd) * fd.p / Fd) / (2 * hf * S0);
                    e[G_GAP] = e[G_EXACT] - e[G_FINE];
                    e[VE_EXACT] = df * (g.gxx * s.p * s.e + g.gx * s.pe) / S0;
                    e[VE_BUMP] = (gu * up.e - gd * dn.e) / (2 * hs * S0);
                    e[VE_GAP] = e[VE_EXACT] - e[VE_BUMP];
                    e[VN_EXACT] = df * (g.gxx * s.p * s.n + g.gx * s.pn) / S0;
                    e[VN_BUMP] = (gu * up.n - gd * dn.n) / (2 * hs * S0);
                    e[VN_CROSS] = (gx(nu) * nu.p - gx(nd) * nd.p) / (2 * hv * S0);
                    for (int a = 0; a < N_EST; ++a)
                        stat[(k * mny.size() + q) * N_EST + static_cast<std::size_t>(a)].add(e[a]);
                    if (!heston && k < 3)
                        first[k][q] = e[G_EXACT];
                    if (!heston && k == 1)
                        pair[q * 4 + 0].add(first[1][q] - first[0][q]);
                }
            }
            if ((p + 1) % (paths / 4) == 0)
                std::fprintf(stderr, "greeks %zu / %zu, %.0f s\n", p + 1, paths, cpu_seconds() - c0);
        }
        const double samples = std::ceil(static_cast<double>(paths) / 64.0);
        const double t2 = cpu2 / samples / static_cast<double>(ns) * 1e9, t1 = cpu1 / samples / static_cast<double>(ns) * 1e9;
        std::printf("\ngreeks%s: T %.3f, dt 1/%.0f (%zu steps), %zu paths, seed %llu, payoff width %.3f; %.0f s of CPU\n"
                    "variance at the floor on %.2f %% of the steps, largest |dv/dv0| %.2e\n"
                    "CPU a path-step: exact second order (one path) %.1f ns, the 1 %% bump (two first-order paths) %.1f ns\n",
                    heston ? " (Heston, L = 1)" : "", T, 1.0 / st.dt[0], ns, paths, static_cast<unsigned long long>(seed), width,
                    cpu_seconds() - c0, 100.0 * floored / static_cast<double>(paths * ns), max_vn, t2, t1);
        std::printf("%-9s %5s %-24s %12s %10s %10s %9s %7s %6s  variance at 4^6, 4^7, ... paths\n", "step", "K/F", "estimator",
                    "mean", "se", "variance", "kurtosis", "top %", "Hill");
        for (std::size_t k = 0; k < nk; ++k)
            for (std::size_t q = 0; q < mny.size(); ++q)
                for (int a = 0; a < N_EST; ++a)
                {
                    const Stat &s = stat[(k * mny.size() + q) * N_EST + static_cast<std::size_t>(a)];
                    std::printf("%-9s %5.2f %-24s %+12.6g %10.2e %10.3e %9.1f %7.2f %6.2f ", kname[k].c_str(), mny[q], en[a], s.m1,
                                s.se(), s.var(), s.kurt(), 100 * s.share(), s.hill());
                    for (double g : s.growth)
                        std::printf(" %.2e", g);
                    std::printf("\n");
                }
        if (!heston)
            for (std::size_t q = 0; q < mny.size(); ++q)
                std::printf("paired, held, K/F %.2f: gamma exact her - naive lin %+.3e (%.1e), %+.2f %% of her\n", mny[q],
                            pair[q * 4].m1, pair[q * 4].se(),
                            100 * pair[q * 4].m1 / stat[(1 * mny.size() + q) * N_EST + G_EXACT].m1);
    }

    void pde_reference(const Market &m, const Readings *r, double T, double width, bool heston, bool fine)
    {
        std::printf("\n2D backward PDE, payoff g (width %.3f), T %.3f%s: gamma off the grid; by bump (spot +-0.5 %%); vanna eps and\n"
                    "v0 by a central difference in the spot (+-0.5 %%) of dV/deps (+-1 %%) and dV/dv0\n",
                    width, T, heston ? ", Heston" : "");
        std::printf("%5s %5s %15s | %11s %12s %12s %12s %12s\n", "read", "K/F", "grid", "price", "gamma", "gamma bump",
                    "vanna eps", "vanna v0");
        const std::array<std::array<std::size_t, 3>, 2> grids{{{400, 100, 100}, {800, 200, 200}}};
        for (int k : {LIN, HER, SPL})
        {
            if (heston && k != LIN)
                break;
            for (double q : {0.95, 1.0, 1.05})
                for (const auto &g : grids)
                {
                    if (g[0] > 400 && !fine)
                        continue;
                    const auto solve = [&](double bump, double eps)
                    {
                        pde::PdeModel2D pm;
                        std::vector<Time> ts = m.curve->pillar_times();
                        std::vector<Real> fs, ds;
                        for (Time t : ts)
                            fs.push_back(m.forward(t) * (1 + bump)), ds.push_back(m.discount(t));
                        pm.curve = ForwardCurve::from_pillars(m.spot * (1 + bump), ts, fs, ds);
                        pm.heston = m.heston;
                        if (!heston)
                        {
                            const Lev *lv = &r->lev[static_cast<std::size_t>(k)];
                            pm.breaks = lv->T;
                            pm.leverage = [lv, eps](Time t, const std::vector<Real> &S, std::vector<Real> &out)
                            {
                                const std::size_t c = lv->column(t);
                                int hint = -1;
                                for (std::size_t i = 0; i < S.size(); ++i)
                                    out[i] = (1 + eps) * read_lev<0>(*lv, c, S[i], hint).l;
                            };
                        }
                        else if (eps != 0.0)
                            pm.leverage = [eps](Time, const std::vector<Real> &S, std::vector<Real> &out)
                            { std::fill_n(out.begin(), S.size(), 1 + eps); };
                        pde::PdeProblem1D pb;
                        pb.maturity = T;
                        const double K = q * m.forward(T);
                        if (width > 0.0)
                            pb.payoff = [K, width](Real S)
                            { return S > 0 ? smooth_call(S, K, width).g : 0.0; };
                        else // the hard call, what `last` estimates
                        {
                            pb.payoff = [K](Real S)
                            { return std::max(S - K, 0.0); };
                            pb.kinks = {K};
                        }
                        pde::PdeSettings2D s;
                        s.x_intervals = g[0], s.v_intervals = g[1], s.time_steps = g[2];
                        s.x_concentration = 0.5;
                        return pde::solve_pde_2d(pb, pm, s);
                    };
                    const double b = 0.005, h = b * m.spot;
                    const auto o = solve(0, 0), u = solve(b, 0), d = solve(-b, 0);
                    const double e = 0.01;
                    const double ve = (solve(b, e).value - solve(b, -e).value - solve(-b, e).value + solve(-b, -e).value) /
                                      (4 * h * e);
                    std::printf("%5s %5.2f %5zu x%4zu x%4zu | %11.5f %12.6g %12.6g %12.6g %12.6g\n", heston ? "L=1" : mode_name[k],
                                q, g[0], g[1], g[2], o.value, o.gamma, (u.delta - d.delta) / (2 * h), ve,
                                (u.dv0 - d.dv0) / (2 * h));
                    std::fflush(stdout);
                }
        }
    }

    void cost(const Market &m, const Readings &r)
    {
        // Spots a path visits: a random walk of daily-ish moves, so that the hint works as on a path.
        const std::size_t n = 1 << 14;
        std::vector<double> S(n), t(n);
        Pcg32 rng(3, 9);
        NormalBoxMuller nrm;
        double x = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            if (i % 126 == 0)
                x = 0;
            x += 0.15 / std::sqrt(504.0) * nrm(rng);
            S[i] = m.spot * std::exp(x);
            t[i] = static_cast<double>(i % 126 + 1) / 504.0;
        }
        const Lev &l = r.lev[LIN];
        const auto g = l.view();
        const std::vector<double> slopes = l.view().node_slopes();
        auto gs = g;
        gs.slope = slopes.data();
        const mc::HestonParamsT<double> h{m.heston.v0, m.heston.kappa, m.heston.theta, m.heston.xi, m.heston.rho};
        volatile double sink = 0;
        const auto run = [&](auto f)
        {
            double best = 1e9;
            for (int rep = 0; rep < 60; ++rep)
            {
                mc::GridHint hint;
                double s = 0;
                const double c = cpu_seconds();
                for (std::size_t i = 0; i < n; ++i)
                    s += f(S[i], t[i], hint);
                best = std::min(best, cpu_seconds() - c);
                sink = sink + s;
            }
            return best / static_cast<double>(n) * 1e9;
        };
        const auto hermite = [&](const mc::GridView<double> &v, double s, double tt, mc::GridHint &hint, bool slope)
        {
            int id[4];
            double w[4], dw[4];
            v.strike_hermite(s, id, w, slope ? dw : nullptr, &hint.k);
            const int j = mc::lower_index_from(v.T_grid, v.nT, std::clamp(tt, v.T_grid[0], v.T_grid[v.nT - 1]), hint.t);
            const int c = j > 0 ? j - 1 : 0;
            double L = 0, L1 = 0;
            for (int i = 0; i < 4; ++i)
            {
                const double y = v.at(id[i], c);
                L += w[i] * y;
                if (slope)
                    L1 += dw[i] * y;
            }
            return std::max(L, 1e-4) + L1;
        };
        const auto linear_slope = [&](double s, double tt, mc::GridHint &hint) // one search, as the IR's leverage_cell
        {
            int a, b;
            const double w = g.strike_weight(s, a, b, &hint.k);
            const int j = mc::lower_index_from(g.T_grid, g.nT, std::clamp(tt, g.T_grid[0], g.T_grid[g.nT - 1]), hint.t);
            const int c = j > 0 ? j - 1 : 0;
            const double y0 = g.at(a, c), y1 = g.at(b, c);
            return std::max((1 - w) * y0 + w * y1, 1e-4) + (y1 - y0) / (g.K[b] - g.K[a]);
        };
        std::printf("\ncost, thread CPU ns a lookup (best of 60 passes over %zu lookups along paths, hinted searches):\n", n);
        const double a = run([&](double s, double tt, mc::GridHint &q)
                             { return mc::leverage_staircase(g, s, tt, &q); });
        const double b = run([&](double s, double tt, mc::GridHint &q)
                             { return hermite(g, s, tt, q, false); });
        const double b2 = run([&](double s, double tt, mc::GridHint &q)
                              { return hermite(gs, s, tt, q, false); });
        const double c = run(linear_slope);
        const double d = run([&](double s, double tt, mc::GridHint &q)
                             { return hermite(g, s, tt, q, true); });
        const double d2 = run([&](double s, double tt, mc::GridHint &q)
                              { return hermite(gs, s, tt, q, true); });
        const auto step = [&](auto lookup)
        {
            double v = h.v0;
            return run([&, v](double s, double tt, mc::GridHint &q) mutable
                       {
                double mean, sd, vv = 0.02 + 0.5 * v;
                mc::qe_variance_step(h, lookup(s, tt, q), 0.0, 0.0, vv, 1.0 / 504.0, 0.3, mean, sd);
                return std::exp(mean + sd * 0.2); });
        };
        const double e = step(linear_slope), f = step([&](double s, double tt, mc::GridHint &q)
                                                      { return hermite(gs, s, tt, q, true); });
        std::printf("  value:           linear, 2 nodes %.2f;  Hermite, 4 nodes %.2f (slope table %.2f)\n"
                    "  value and slope: linear %.2f;  Hermite %.2f (slope table %.2f)\n"
                    "  a QE step on it (value and slope, no draw): linear %.2f, Hermite with the table %.2f: %+.0f %%\n",
                    a, b, b2, c, d, d2, e, f, 100 * (f / e - 1));
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "slv_leverage_smoothness <fixture> <check|rough|reprice|greeks|pde|cost> [key=value...]\n");
        return 2;
    }
    std::map<std::string, std::string> kv{{"T", "0.25"}, {"dt", "0.001984126984126984"}, {"paths", "65536"}, {"seed", "7"}, {"delta", "0.02"}, {"heston", "0"}, {"fwd_nx", "400"}, {"fine", "1"}, {"fwd", "1"}};
    for (int i = 3; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    const Market m = qm_bench::read_fixture(argv[1]);
    const std::string what = argv[2];
    const double T = std::stod(kv["T"]), dt = std::stod(kv["dt"]), width = std::stod(kv["delta"]);
    const auto paths = static_cast<std::size_t>(std::stoul(kv["paths"]));
    const std::uint64_t seed = std::stoull(kv["seed"]);
    const bool heston = kv["heston"] != "0";
    std::printf("%s: spot %.2f, v0 %.4f kappa %.3f theta %.4f xi %.3f rho %.3f, Feller ratio %.3f\n", m.name.c_str(), m.spot,
                m.heston.v0, m.heston.kappa, m.heston.theta, m.heston.xi, m.heston.rho,
                2 * m.heston.kappa * m.heston.theta / (m.heston.xi * m.heston.xi));
    Readings r;
    if (!heston)
        r = site_leverage(m);
    if (what == "check")
        check(m, r);
    else if (what == "rough")
        rough(m, r);
    else if (what == "reprice")
        reprice(m, r, paths, dt, seed, std::stoi(kv["fwd_nx"]), kv["fwd"] != "0");
    else if (what == "greeks")
        greeks(m, &r, T, dt, paths, seed, width, heston);
    else if (what == "pde")
        pde_reference(m, &r, T, width, heston, kv["fine"] != "0");
    else if (what == "cost")
        cost(m, r);
    else
        return 2;
    return 0;
}
