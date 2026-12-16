// Unbiased greeks of discontinuous payoffs by a boundary correction
// (Lakshtanov 2026, arXiv 2609.06137, Theorem 2 and §4), against the
// smoothing widths the library uses (`# eps:`, WP 26 §5) and the
// conditioned estimators it uses where it can (Glasserman-Staum knock-outs,
// lastStepDigital): issue #656, blueprint/wp/26-performance.md §30.
//
//   build/qm_boundary_correction_bench [paths=65536] [seeds=16]
//
//   QM_BENCH_ONLY=<substring>   only the cases (model/product) containing it
//   QM_BENCH_SKIP=<sigma>       the screening threshold sigma_skip (20, the
//                               paper's §3); "inf" screens nothing
//   QM_BENCH_THREADS=<n>        worker threads over the seeds (4)
//   QM_BENCH_REF_PATHS=<n>      paths of each reference (default 2^22
//                               digital, 2^24 up-and-out, 2^25 phoenix)
//   QM_BENCH_CORR_DIV=<k>       the corrections run on one path in k (1)
//   QM_BENCH_SCAN_DIV=<k>       the root scan on one more in k (4)
//   QM_BENCH_SCAN_STEP=<du>     the root scan's grid on [-8, 8] (0.5)
//   QM_BENCH_DEBUG_LINES=<n>    instead of the table: n lines of indicator
//                               0, the line integral's central difference in
//                               the spot (QM_BENCH_DEBUG_H, 0.5) against the
//                               root sum (how the Feller-broken failure shows)
//
// A study bench, CPU only, pseudo-random draws (mt19937_64), nothing of the
// production estimator changed. The models and the three payoffs are written
// here once, generic in the number type, so that the same code runs in double
// (prices, the jump's replays), in forward-mode duals (the pathwise greeks,
// utils/dual.hpp, which reproduces the CPU tape path by path) and on the CPU
// tape (aad::Number: the boundary directions, and a check that the duals'
// pathwise greeks are the tape's).
//
// Models, daily steps (dt = 1/252), r = 3 %, q = 1 %, spot 100, levels fixed
// (a product started on a past fixing of 100, as the site's delta):
//   bs      Black-Scholes, sigma 20 %, exact log-normal steps;
//   heston  v0 = theta = sigma^2 (sigma 20 %), kappa 1.5, xi 0.8, rho -0.7:
//           Feller broken (2 kappa theta / xi^2 = 0.19) as SPY's, log-Euler
//           with full truncation (the library's adjoint scheme);
//   heston-feller  the same with xi 0.3: Feller holds (1.33).
// The vega is d/d sigma: Black-Scholes' volatility, Heston's sqrt(v0) =
// sqrt(theta) moved together (a parallel shift).
//
// Products (the library's, api/app/product_library):
//   digital   pays 100 if S_T > 100, T = 1 (digital-call.qms);
//   upout     max(S_T - 100, 0) unless a daily close >= 130, T = 1
//             (up-and-out-call.qms, 252 knock-outs);
//   phoenix   phoenix-autocall.qms: notional 1000, autocall 100, coupon 5 %
//             with memory above 70, protection 60, semi-annual, T = 2
//             (504 steps, 8 indicators).
//
// Estimators of delta and vega, each on the same draws:
//   hard       the pathwise derivative of the hard payoff (zero jump term:
//              the bias the others remove);
//   eps x %    every indicator a clamped linear ramp of half-width x % of the
//              initial level (the fuzzy `if` of scripting/fuzzy_evaluator.hpp:
//              what the site runs under Heston / SLV for the three products,
//              and for the phoenix's coupon under every model);
//   cond       the library's conditioned writing: lastStepDigital (digital),
//              knockOutAbove (upout: Glasserman-Staum each close), and for the
//              phoenix knockOutAbove(autocall, redemption) + the coupon smoothed
//              at 1 % + lastStepDigital / lastStepPut at maturity
//              (greeks: knock-out-separate). Production under Black-Scholes
//              and local vol; withheld under Heston below Feller (the weight's
//              slope carries 1 / (sqrt(v) sqrt(dt)), WP 26 §26.4);
//   corr       Lakshtanov: the hard pathwise term plus, for each indicator i,
//              Delta_i F * phi(u_i*) / d_u g_i * d g_i / d theta at the root
//              Z_i* = u_i* v_i + w_i of g_i along the fixed direction v_i =
//              grad_Z g_i(0) / |grad_Z g_i(0)| (computed once, on the tape),
//              u_i* by Newton (forward-mode duals along v_i and the two
//              parameters), Delta_i F = F(Z* + e v) - F(Z* - e v) by two
//              forward replays of the whole path; indicators screened out when
//              |g_i| / |grad g_i(0)| > sigma_skip;
//   corr roots (Heston) the same with every root of g_i along the line: a
//              scan of [-8, 8] on a 0.5 grid, each sign change refined, the
//              weight with the signed d_u g (the Leibniz rule at each
//              crossing). Newton from the path's own u finds one root or none
//              where g is not monotone along v (rho < 0: pushing every z_s up
//              drains the variance, so ln S_T levels off).
//
// References: Black-Scholes digital in closed form (exact on daily steps);
// the others the central difference of the conditioned price (hard coupon) on
// common draws, spot +- 1 %, sigma +- 0.5 vol point, at QM_BENCH_REF_PATHS
// paths: smooth in the parameters, so its error is small, and it is printed.
//
// Metric (mirrors qm_gpu_fuzzy_eps_bench): delta bias = (mean - ref) / |ref|
// over all seeds x paths; noise = one 2^16-path run's standard error / |ref|
// (the per-path sd / 256); rmse = sqrt(bias^2 + noise^2). Equal cost: us/path
// is the estimator's own time on one thread given the draws (the draws cost
// the same for all and are timed apart), and "t(1 %)" the time one thread
// needs to bring the rmse to 1 % of the reference, N = var_path /
// (0.01^2 ref^2 - bias^2) paths times us/path ("-" when the bias alone
// exceeds 1 %).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/utils/dual.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

namespace qm = quantModeling;

namespace
{
    using qm::aad::Number;
    using qm::dual::Dual;
    using D2 = Dual<2>; // (spot, sigma)
    using D3 = Dual<3>; // (u along v, spot, sigma)

    constexpr double kInvSqrt2Pi = 0.39894228040143267794;
    double ncdf(double x)
    {
        return 0.5 * std::erfc(-x * 0.70710678118654752440);
    }
    double npdf(double x)
    {
        return kInvSqrt2Pi * std::exp(-0.5 * x * x);
    }

    double val(double x)
    {
        return x;
    }
    template <int N>
    double val(const Dual<N> &x)
    {
        return x.v;
    }
    double val(const Number &x)
    {
        return x.value();
    }

    template <class T>
    T sqrt_safe(const T &x)
    {
        using std::sqrt;
        if (val(x) <= 0.0)
            return T(0.0);
        return sqrt(x);
    }
    template <class T>
    T vmax0(const T &x)
    {
        if (val(x) <= 0.0)
            return T(0.0);
        return x;
    }
    template <class T>
    T ncdf_t(const T &x)
    {
        return qm::dual::normal_cdf(x);
    }
    template <>
    double ncdf_t(const double &x)
    {
        return ncdf(x);
    }
    /// Phi^-1(c) with dz = dc / phi(z).
    template <int N>
    Dual<N> inv_ncdf(const Dual<N> &c)
    {
        const double p = std::min(std::max(c.v, 1e-300), 1.0 - 1e-16);
        const double z = qm::inverse_normal_cdf(p);
        Dual<N> r(z);
        const double s = 1.0 / npdf(z);
        for (int i = 0; i < N; ++i)
            r.d[i] = c.d[i] * s;
        return r;
    }
    double inv_ncdf(double c)
    {
        return qm::inverse_normal_cdf(std::min(std::max(c, 1e-300), 1.0 - 1e-16));
    }
    /// The fuzzy `if`'s clamped linear ramp: the degree of x > 0 over +- h.
    template <class T>
    T ramp(const T &x, double h)
    {
        if (h <= 0.0)
            return T(val(x) > 0.0 ? 1.0 : 0.0);
        if (val(x) <= -h)
            return T(0.0);
        if (val(x) >= h)
            return T(1.0);
        return (x + h) * (0.5 / h);
    }

    double env_d(const char *k, double def)
    {
        const char *e = std::getenv(k);
        if (!e)
            return def;
        if (std::string(e) == "inf")
            return std::numeric_limits<double>::infinity();
        return std::atof(e);
    }

    // ------------------------------------------------------------- models
    struct Setup
    {
        bool heston = false;
        std::string model = "bs";
        double r = 0.03, q = 0.01, sigma = 0.2, kappa = 1.5, xi = 0.8, rho = -0.7;
        double T = 1.0;
        int n = 252;
        int per_step() const { return heston ? 2 : 1; }
        int dim() const { return n * per_step(); }
        double dt() const { return T / n; }
    };

    /// The step's log drift m and log sd s given the variance before it.
    template <class T>
    void moments(const Setup &s, const T &v, const T &sig, T &m, T &sd)
    {
        using std::sqrt;
        const double dt = s.dt();
        if (!s.heston)
        {
            m = (s.r - s.q - 0.5 * sig * sig) * dt;
            sd = sig * std::sqrt(dt);
            return;
        }
        T vp = vmax0(v);
        m = (s.r - s.q - 0.5 * vp) * dt;
        sd = sqrt_safe(vp) * std::sqrt(dt);
    }
    template <class T>
    void var_step(const Setup &s, T &v, const T &sig, const T &zs, const T &zp)
    {
        if (!s.heston)
            return;
        const double dt = s.dt();
        T vp = vmax0(v);
        T theta = sig * sig;
        v = v + s.kappa * (theta - vp) * dt +
            s.xi * sqrt_safe(vp) * std::sqrt(dt) * (s.rho * zs + std::sqrt(1.0 - s.rho * s.rho) * zp);
    }
    /// Log-spot x[0..upto] from draws Z (the first upto steps).
    template <class T>
    void log_path(const Setup &s, const T *Z, const T &s0, const T &sig, int upto, T *x)
    {
        using std::log;
        T lx = log(s0);
        T v = sig * sig;
        x[0] = lx;
        for (int k = 0; k < upto; ++k)
        {
            T m, sd;
            moments(s, v, sig, m, sd);
            const T &zs = Z[k * s.per_step()];
            lx = lx + m + sd * zs;
            if (s.heston)
                var_step(s, v, sig, zs, Z[2 * k + 1]);
            x[k + 1] = lx;
        }
    }

    // ------------------------------------------------------------- products
    enum class Kind
    {
        Digital,
        UpOut,
        Phoenix
    };
    struct Prod
    {
        Kind kind;
        Setup s;
        std::vector<int> ind_step;   // the step each indicator reads
        std::vector<double> ind_lnL; // its level, log
        std::vector<int> obs;        // phoenix: the observation steps
        std::string name;
    };

    constexpr double kS0 = 100.0;
    constexpr double kN = 1000.0, kCpn = 0.05, kA = 100.0, kC = 70.0, kP = 60.0; // phoenix
    constexpr double kK = 100.0, kB = 130.0, kPayout = 100.0;

    Prod make(Kind k, const std::string &model)
    {
        Prod p;
        p.kind = k;
        p.s.model = model;
        p.s.heston = model != "bs";
        if (model == "heston-feller")
            p.s.xi = 0.3; // 2 kappa theta / xi^2 = 1.33
        switch (k)
        {
            case Kind::Digital:
                p.name = "digital";
                p.s.T = 1.0;
                p.s.n = 252;
                p.ind_step = {252};
                p.ind_lnL = {std::log(kK)};
                break;
            case Kind::UpOut:
                p.name = "upout";
                p.s.T = 1.0;
                p.s.n = 252;
                for (int i = 1; i <= 252; ++i)
                {
                    p.ind_step.push_back(i);
                    p.ind_lnL.push_back(std::log(kB));
                }
                break;
            case Kind::Phoenix:
                p.name = "phoenix";
                p.s.T = 2.0;
                p.s.n = 504;
                p.obs = {126, 252, 378, 504};
                for (int j = 0; j < 3; ++j)
                {
                    p.ind_step.push_back(p.obs[j]);
                    p.ind_lnL.push_back(std::log(kA));
                    p.ind_step.push_back(p.obs[j]);
                    p.ind_lnL.push_back(std::log(kC));
                }
                p.ind_step.push_back(504);
                p.ind_lnL.push_back(std::log(kC));
                p.ind_step.push_back(504);
                p.ind_lnL.push_back(std::log(kP));
                break;
        }
        return p;
    }

    double disc(const Setup &s, int step)
    {
        return std::exp(-s.r * s.dt() * step);
    }

    /// The hard payoff on a log path x[0..n].
    template <class T>
    T payoff_hard(const Prod &p, const T *x)
    {
        using std::exp;
        const Setup &s = p.s;
        switch (p.kind)
        {
            case Kind::Digital:
                return T(val(x[s.n]) > std::log(kK) ? kPayout * disc(s, s.n) : 0.0);
            case Kind::UpOut:
            {
                const double lnB = std::log(kB);
                for (int k = 1; k <= s.n; ++k)
                    if (val(x[k]) >= lnB)
                        return T(0.0);
                if (val(x[s.n]) <= std::log(kK))
                    return T(0.0);
                return (exp(x[s.n]) - kK) * disc(s, s.n);
            }
            case Kind::Phoenix:
            {
                double pay = 0.0;
                int miss = 0;
                for (int j = 0; j < 3; ++j)
                {
                    const double xj = val(x[p.obs[j]]);
                    const double dj = disc(s, p.obs[j]);
                    if (xj >= std::log(kA))
                        return T(pay + kN * (1.0 + kCpn * (miss + 1)) * dj);
                    if (xj >= std::log(kC))
                    {
                        pay += kN * kCpn * (miss + 1) * dj;
                        miss = 0;
                    }
                    else
                        ++miss;
                }
                const double d4 = disc(s, s.n);
                const double x4 = val(x[s.n]);
                if (x4 >= std::log(kC))
                    return T(pay + kN * (1.0 + kCpn * (miss + 1)) * d4);
                if (x4 >= std::log(kP))
                    return T(pay + kN * d4);
                return pay + kN / kS0 * exp(x[s.n]) * d4;
            }
        }
        return T(0.0);
    }

    /// Every indicator a ramp of half-width h (fuzzy logic, as the site runs
    /// the three products under Heston / SLV).
    template <class T>
    T payoff_smooth(const Prod &p, const T *x, double h)
    {
        using std::exp;
        const Setup &s = p.s;
        switch (p.kind)
        {
            case Kind::Digital:
                return kPayout * disc(s, s.n) * ramp(T(exp(x[s.n]) - kK), h);
            case Kind::UpOut:
            {
                T alive(1.0);
                for (int k = 1; k <= s.n; ++k)
                {
                    T d = ramp(T(exp(x[k]) - kB), h);
                    if (val(d) != 0.0)
                        alive = alive * (1.0 - d);
                    if (val(alive) == 0.0)
                        return T(0.0);
                }
                T c = exp(x[s.n]) - kK;
                if (val(c) <= 0.0)
                    return T(0.0);
                return alive * c * disc(s, s.n);
            }
            case Kind::Phoenix:
            {
                T pay(0.0), alive(1.0), miss(0.0);
                for (int j = 0; j < 3; ++j)
                {
                    const double dj = disc(s, p.obs[j]);
                    T S = exp(x[p.obs[j]]);
                    T dA = ramp(T(S - kA), h);
                    pay = pay + alive * dA * (kN * dj) * (1.0 + kCpn * (miss + 1.0));
                    alive = alive * (1.0 - dA);
                    T dC = ramp(T(S - kC), h);
                    pay = pay + alive * dC * (kN * kCpn * dj) * (miss + 1.0);
                    miss = (1.0 - dC) * (miss + 1.0);
                }
                const double d4 = disc(s, s.n);
                T S = exp(x[s.n]);
                T dC = ramp(T(S - kC), h), dP = ramp(T(S - kP), h);
                T low = dP * kN + (1.0 - dP) * (kN / kS0) * S;
                return pay + alive * d4 * (dC * kN * (1.0 + kCpn * (miss + 1.0)) + (1.0 - dC) * low);
            }
        }
        return T(0.0);
    }

    /// One step into a knock-out above lnB, conditioned on survival
    /// (Glasserman-Staum, models/equity/knock_out.hpp): returns p, moves x
    /// (and v), and sets dead when p < 1e-14.
    template <class T>
    T cond_step(const Setup &s, T &x, T &v, const T &sig, double z, double zp, double lnB, bool &dead)
    {
        T m, sd;
        moments(s, v, sig, m, sd);
        if (val(sd) == 0.0)
        {
            if (val(x + m) >= lnB)
            {
                dead = true;
                return T(0.0);
            }
            x = x + m;
            var_step(s, v, sig, T(z), T(zp));
            return T(1.0);
        }
        T zu = (lnB - x - m) / sd;
        T pr = ncdf_t(zu);
        if (val(pr) < 1e-14)
        {
            dead = true;
            return T(0.0);
        }
        T zc = inv_ncdf(T(ncdf(z) * pr));
        x = x + m + sd * zc;
        var_step(s, v, sig, zc, T(zp));
        return pr;
    }

    /// The library's conditioned writing. coupon_h: the phoenix coupon's
    /// half-width (0 = hard, the references').
    template <class T>
    T price_cond(const Prod &p, const double *Z, const T &s0, const T &sig, double coupon_h)
    {
        using std::exp;
        using std::log;
        const Setup &s = p.s;
        const int ps = s.per_step();
        T x = log(s0), v = sig * sig;
        auto plain = [&](int k)
        {
            T m, sd;
            moments(s, v, sig, m, sd);
            T zs(Z[k * ps]);
            x = x + m + sd * zs;
            if (s.heston)
                var_step(s, v, sig, zs, T(Z[2 * k + 1]));
        };
        switch (p.kind)
        {
            case Kind::Digital:
            {
                for (int k = 0; k < s.n - 1; ++k)
                    plain(k);
                T m, sd;
                moments(s, v, sig, m, sd);
                const double d = kPayout * disc(s, s.n);
                if (val(sd) == 0.0)
                    return T(val(x + m) > std::log(kK) ? d : 0.0);
                return d * ncdf_t(T((x + m - std::log(kK)) / sd));
            }
            case Kind::UpOut:
            {
                T w(1.0);
                bool dead = false;
                for (int k = 0; k < s.n; ++k)
                {
                    T pr = cond_step(s, x, v, sig, Z[k * ps], s.heston ? Z[2 * k + 1] : 0.0, std::log(kB), dead);
                    if (dead)
                        return T(0.0);
                    w = w * pr;
                }
                T c = exp(x) - kK;
                if (val(c) <= 0.0)
                    return T(0.0);
                return w * c * disc(s, s.n);
            }
            case Kind::Phoenix:
            {
                T pay(0.0), w(1.0), miss(0.0);
                int k = 0;
                for (int j = 0; j < 3; ++j)
                {
                    for (; k < p.obs[j] - 1; ++k)
                        plain(k);
                    const double dj = disc(s, p.obs[j]);
                    T R = kN * (1.0 + kCpn * (miss + 1.0));
                    bool dead = false;
                    T pr = cond_step(s, x, v, sig, Z[k * ps], s.heston ? Z[2 * k + 1] : 0.0, std::log(kA), dead);
                    ++k;
                    if (dead)
                        return pay + w * R * dj;
                    pay = pay + R * dj * (w - w * pr);
                    w = w * pr;
                    T dC = ramp(T(exp(x) - kC), coupon_h);
                    pay = pay + w * dC * (kN * kCpn * dj) * (miss + 1.0);
                    miss = (1.0 - dC) * (miss + 1.0);
                }
                for (; k < s.n - 1; ++k)
                    plain(k);
                T m, sd;
                moments(s, v, sig, m, sd);
                const double d4 = disc(s, s.n);
                if (val(sd) == 0.0)
                {
                    // degenerate last step (v+ = 0): the hard maturity payoff
                    T xs = x + m;
                    T S = exp(xs);
                    T at;
                    if (val(xs) >= std::log(kC))
                        at = kN * (1.0 + kCpn * (miss + 1.0));
                    else if (val(xs) >= std::log(kP))
                        at = T(kN);
                    else
                        at = kN / kS0 * S;
                    return pay + w * d4 * at;
                }
                auto lsd = [&](double L)
                { return ncdf_t(T((x + m - std::log(L)) / sd)); };
                T dC = lsd(kC), dP = lsd(kP);
                T d2 = (x + m - std::log(kP)) / sd;
                T lsp = kP * ncdf_t(T(-1.0 * d2)) - exp(x + m + 0.5 * sd * sd) * ncdf_t(T(-1.0 * d2 - sd));
                T at = kN * (1.0 + kCpn * (miss + 1.0)) * dC + kN * (dP - dC) + kN / kS0 * (kP * (1.0 - dP) - lsp);
                return pay + w * d4 * at;
            }
        }
        return T(0.0);
    }

    // ------------------------------------------------------------- boundary
    /// The fixed direction of each indicator, grad_Z g_i(0) / |.|, from one
    /// reverse pass of the CPU tape per indicator (its norm kept for the
    /// screening).
    struct Directions
    {
        std::vector<std::vector<double>> v; // over the first dims_i coordinates
        std::vector<double> norm;
    };
    Directions directions(const Prod &p)
    {
        Directions out;
        const Setup &s = p.s;
        auto *tape = Number::tape;
        for (std::size_t i = 0; i < p.ind_step.size(); ++i)
        {
            const int step = p.ind_step[i];
            const int di = step * s.per_step();
            tape->rewind();
            std::vector<Number> Z(di);
            for (auto &z : Z)
                z = Number(0.0);
            Number s0(kS0), sig(p.s.sigma);
            std::vector<Number> x(step + 1);
            log_path(s, Z.data(), s0, sig, step, x.data());
            Number g = x[step] - p.ind_lnL[i];
            g.propagate_to_start();
            std::vector<double> v(di);
            double nn = 0.0;
            for (int k = 0; k < di; ++k)
            {
                v[k] = Z[k].adjoint();
                nn += v[k] * v[k];
            }
            nn = std::sqrt(nn);
            for (auto &a : v)
                a /= nn;
            out.v.push_back(std::move(v));
            out.norm.push_back(nn);
        }
        tape->clear();
        return out;
    }

    struct CorrStats
    {
        long screened = 0, solved = 0, failed = 0, tail = 0, iters = 0;
    };

    /// g_i(w + u v) and its derivatives in (u, spot, sigma).
    D3 g_along(const Prod &p, std::size_t i, const std::vector<double> &v, const std::vector<double> &Z, double u0,
               double u, std::vector<D3> &Zt, std::vector<D3> &x3)
    {
        const D3 s0 = D3::variable(kS0, 1), sig = D3::variable(p.s.sigma, 2);
        const D3 uu = D3::variable(u, 0);
        const int di = static_cast<int>(v.size());
        for (int k = 0; k < di; ++k)
            Zt[k] = D3(Z[k] - u0 * v[k]) + uu * v[k];
        log_path(p.s, Zt.data(), s0, sig, p.ind_step[i], x3.data());
        return x3[p.ind_step[i]] - p.ind_lnL[i];
    }
    double g_along_d(const Prod &p, std::size_t i, const std::vector<double> &v, const std::vector<double> &Z,
                     double u0, double u, std::vector<double> &Zr, std::vector<double> &xr)
    {
        const int di = static_cast<int>(v.size());
        for (int k = 0; k < di; ++k)
            Zr[k] = Z[k] + (u - u0) * v[k];
        log_path(p.s, Zr.data(), kS0, p.s.sigma, p.ind_step[i], xr.data());
        return xr[p.ind_step[i]] - p.ind_lnL[i];
    }
    /// The jump term at a root u of indicator i (signed d_u g: the Leibniz
    /// rule at every crossing of the line, Theorem 2's proof, step 3).
    void add_root(const Prod &p, std::size_t i, const std::vector<double> &v, const std::vector<double> &Z, double u0,
                  double u, const D3 &g, double &dd, double &dv, std::vector<double> &Zr, std::vector<double> &xr)
    {
        const Setup &s = p.s;
        const int di = static_cast<int>(v.size());
        const double e = 1e-7;
        double F[2];
        for (int side = 0; side < 2; ++side)
        {
            const double us = u + (side == 0 ? e : -e);
            for (int k = 0; k < s.dim(); ++k)
                Zr[k] = Z[k];
            for (int k = 0; k < di; ++k)
                Zr[k] = Z[k] + (us - u0) * v[k];
            log_path(s, Zr.data(), kS0, s.sigma, s.n, xr.data());
            F[side] = payoff_hard(p, xr.data());
        }
        const double jump = F[0] - F[1];
        if (jump == 0.0 || g.d[0] == 0.0)
            return;
        const double wgt = jump * npdf(u) / g.d[0];
        dd += wgt * g.d[1];
        dv += wgt * g.d[2];
    }

    /// Every root of g_i along the line in [-8, 8]: a scan on a 0.5 grid, each
    /// sign change refined by safeguarded Newton (bisection fallback).
    void boundary_terms_scan(const Prod &p, const Directions &dir, const std::vector<double> &Z,
                             const std::vector<double> &xhard, double skip, double &dd, double &dv, CorrStats &st,
                             std::vector<D3> &Zt, std::vector<D3> &x3, std::vector<double> &Zr,
                             std::vector<double> &xr)
    {
        for (std::size_t i = 0; i < p.ind_step.size(); ++i)
        {
            const auto &v = dir.v[i];
            const int di = static_cast<int>(v.size());
            const double g0 = xhard[p.ind_step[i]] - p.ind_lnL[i];
            if (std::fabs(g0) / dir.norm[i] > skip)
            {
                ++st.screened;
                continue;
            }
            double u0 = 0.0;
            for (int k = 0; k < di; ++k)
                u0 += v[k] * Z[k];
            static const double step = env_d("QM_BENCH_SCAN_STEP", 0.5);
            const double lo = -8.0;
            double ua = lo, ga = g_along_d(p, i, v, Z, u0, ua, Zr, xr);
            st.iters += 1;
            int roots = 0;
            for (double ub = lo + step; ub <= 8.0 + 1e-12; ub += step)
            {
                const double gb = g_along_d(p, i, v, Z, u0, ub, Zr, xr);
                st.iters += 1;
                if ((ga < 0.0) != (gb < 0.0))
                {
                    double a = ua, b = ub, fa = ga;
                    double u = 0.5 * (a + b);
                    D3 g(0.0);
                    bool ok = false;
                    for (int it = 0; it < 60; ++it)
                    {
                        ++st.iters;
                        g = g_along(p, i, v, Z, u0, u, Zt, x3);
                        if (std::fabs(g.v) < 1e-13)
                        {
                            ok = true;
                            break;
                        }
                        if ((g.v < 0.0) == (fa < 0.0))
                        {
                            a = u;
                            fa = g.v;
                        }
                        else
                            b = u;
                        double un = g.d[0] != 0.0 ? u - g.v / g.d[0] : 0.5 * (a + b);
                        if (!(un > std::min(a, b) && un < std::max(a, b)))
                            un = 0.5 * (a + b);
                        if (std::fabs(b - a) < 1e-14)
                        {
                            ok = true;
                            break;
                        }
                        u = un;
                    }
                    if (ok)
                    {
                        ++roots;
                        add_root(p, i, v, Z, u0, u, g, dd, dv, Zr, xr);
                    }
                    else
                        ++st.failed;
                }
                ua = ub;
                ga = gb;
            }
            st.solved += roots;
            if (roots > 1)
                st.tail += roots - 1; // reused: the extra roots
        }
    }

    /// Lakshtanov's boundary terms of one path, added to (delta, vega).
    void boundary_terms(const Prod &p, const Directions &dir, const std::vector<double> &Z,
                        const std::vector<double> &xhard, double skip, double &dd, double &dv, CorrStats &st,
                        std::vector<D3> &Zt, std::vector<D3> &x3, std::vector<double> &Zr, std::vector<double> &xr)
    {
        const Setup &s = p.s;
        const D3 s0 = D3::variable(kS0, 1), sig = D3::variable(s.sigma, 2);
        for (std::size_t i = 0; i < p.ind_step.size(); ++i)
        {
            const int step = p.ind_step[i];
            const auto &v = dir.v[i];
            const int di = static_cast<int>(v.size());
            const double g0 = xhard[step] - p.ind_lnL[i];
            if (std::fabs(g0) / dir.norm[i] > skip)
            {
                ++st.screened;
                continue;
            }
            double u0 = 0.0;
            for (int k = 0; k < di; ++k)
                u0 += v[k] * Z[k];
            // Newton on g(w + u v) = 0
            double u = u0, gu = 0.0, gs = 0.0, gv = 0.0;
            bool ok = false;
            for (int it = 0; it < 40; ++it)
            {
                ++st.iters;
                const D3 uu = D3::variable(u, 0);
                for (int k = 0; k < di; ++k)
                    Zt[k] = D3(Z[k] - u0 * v[k]) + uu * v[k];
                log_path(s, Zt.data(), s0, sig, step, x3.data());
                const D3 g = x3[step] - p.ind_lnL[i];
                gu = g.d[0];
                gs = g.d[1];
                gv = g.d[2];
                if (std::fabs(g.v) < 1e-13)
                {
                    ok = true;
                    break;
                }
                if (!(gu > 0.0))
                    break;
                double du = -g.v / gu;
                du = std::max(-2.0, std::min(2.0, du));
                u += du;
                if (std::fabs(u) > 12.0)
                    break;
            }
            if (!ok)
            {
                if (std::fabs(u) > 12.0)
                    ++st.tail;
                else
                    ++st.failed;
                continue;
            }
            if (!(gu > 0.0))
            {
                ++st.failed;
                continue;
            }
            ++st.solved;
            // the jump: two forward replays of the whole path
            const double e = 1e-7;
            double F[2];
            for (int side = 0; side < 2; ++side)
            {
                const double us = u + (side == 0 ? e : -e);
                for (int k = 0; k < s.dim(); ++k)
                    Zr[k] = Z[k];
                for (int k = 0; k < di; ++k)
                    Zr[k] = Z[k] + (us - u0) * v[k];
                log_path(s, Zr.data(), kS0, s.sigma, s.n, xr.data());
                F[side] = payoff_hard(p, xr.data());
            }
            const double jump = F[0] - F[1];
            if (jump == 0.0)
                continue;
            const double wgt = jump * npdf(u) / gu;
            dd += wgt * gs;
            dv += wgt * gv;
        }
    }

    // ------------------------------------------------------------- runs
    struct Est
    {
        std::string name;
        int kind; // 0 hard, 1 smooth, 2 cond, 3 corr (Newton), 4 corr (all roots)
        double h = 0.0;
        bool production = false;
        int div = 1; // evaluated on one path in div
    };
    struct Acc
    {
        double n = 0, sd = 0, sd2 = 0, sv = 0, sv2 = 0, sec = 0;
        void add(double d, double v)
        {
            n += 1;
            sd += d;
            sd2 += d * d;
            sv += v;
            sv2 += v * v;
        }
        void merge(const Acc &o)
        {
            n += o.n;
            sd += o.sd;
            sd2 += o.sd2;
            sv += o.sv;
            sv2 += o.sv2;
            sec += o.sec;
        }
    };

    void draws(std::mt19937_64 &rng, std::vector<double> &Z)
    {
        std::normal_distribution<double> nd;
        for (auto &z : Z)
            z = nd(rng);
    }

    /// The reference (delta, vega): CRN central differences of the
    /// conditioned price (hard coupon), and their standard errors.
    void reference(const Prod &p, long paths, int threads, double out[4])
    {
        if (p.kind == Kind::Digital && !p.s.heston)
        {
            const double T = p.s.T, sg = p.s.sigma;
            const double d1 = (std::log(kS0 / kK) + (p.s.r - p.s.q + 0.5 * sg * sg) * T) / (sg * std::sqrt(T));
            const double d2 = d1 - sg * std::sqrt(T);
            const double df = std::exp(-p.s.r * T) * kPayout;
            out[0] = df * npdf(d2) / (kS0 * sg * std::sqrt(T));
            out[1] = -df * npdf(d2) * d1 / sg;
            out[2] = out[3] = 0.0;
            return;
        }
        const double hs = 0.01 * kS0, hv = 0.005;
        std::mutex mu;
        Acc tot;
        std::vector<std::thread> pool;
        std::atomic<long> next{0};
        const long chunk = 4096;
        for (int t = 0; t < threads; ++t)
            pool.emplace_back([&, t]
                              {
                Acc a;
                std::vector<double> Z(p.s.dim());
                long c;
                while ((c = next.fetch_add(1)) * chunk < paths)
                {
                    std::mt19937_64 rng(0x5eed0000ULL + static_cast<unsigned long long>(c));
                    for (long i = 0; i < chunk; ++i)
                    {
                        draws(rng, Z);
                        const double sg = p.s.sigma;
                        const double up = price_cond<double>(p, Z.data(), kS0 + hs, sg, 0.0);
                        const double dn = price_cond<double>(p, Z.data(), kS0 - hs, sg, 0.0);
                        const double vu = price_cond<double>(p, Z.data(), kS0, sg + hv, 0.0);
                        const double vd = price_cond<double>(p, Z.data(), kS0, sg - hv, 0.0);
                        a.add((up - dn) / (2 * hs), (vu - vd) / (2 * hv));
                    }
                }
                std::lock_guard<std::mutex> l(mu);
                tot.merge(a); });
        for (auto &th : pool)
            th.join();
        const double md = tot.sd / tot.n, mv = tot.sv / tot.n;
        out[0] = md;
        out[1] = mv;
        out[2] = std::sqrt(std::max(0.0, tot.sd2 / tot.n - md * md) / tot.n);
        out[3] = std::sqrt(std::max(0.0, tot.sv2 / tot.n - mv * mv) / tot.n);
    }

    /// The pathwise greeks of the hard payoff on the tape and in duals agree.
    double tape_check(const Prod &p)
    {
        std::mt19937_64 rng(7);
        std::vector<double> Z(p.s.dim());
        double worst = 0.0;
        auto *tape = Number::tape;
        for (int i = 0; i < 50; ++i)
        {
            draws(rng, Z);
            std::vector<D2> Zd(Z.begin(), Z.end()), xd(p.s.n + 1);
            const D2 s0 = D2::variable(kS0, 0), sig = D2::variable(p.s.sigma, 1);
            log_path(p.s, Zd.data(), s0, sig, p.s.n, xd.data());
            const D2 F = payoff_hard(p, xd.data());
            tape->rewind();
            std::vector<Number> Zn(Z.size());
            for (std::size_t k = 0; k < Z.size(); ++k)
                Zn[k] = Number(Z[k]);
            Number ns0(kS0), nsig(p.s.sigma);
            std::vector<Number> xn(p.s.n + 1);
            log_path(p.s, Zn.data(), ns0, nsig, p.s.n, xn.data());
            Number Fn = payoff_hard(p, xn.data());
            Fn.propagate_to_start();
            worst = std::max({worst, std::fabs(F.d[0] - ns0.adjoint()), std::fabs(F.d[1] - nsig.adjoint())});
        }
        tape->clear();
        return worst;
    }

    /// Debug (QM_BENCH_DEBUG_LINES=n): for n lines of indicator 0, the 1-D
    /// integral of F along u differentiated by a central difference in the
    /// spot, against the root sum the scan estimator adds.
    void debug_lines(const Prod &p, int n)
    {
        const Directions dir = directions(p);
        const auto &v = dir.v[0];
        std::mt19937_64 rng(99);
        std::vector<double> Z(p.s.dim()), Zr(p.s.dim()), xr(p.s.n + 1), xh(p.s.n + 1);
        std::vector<D3> Zt(p.s.dim()), x3(p.s.n + 1);
        double sfd = 0, sfm = 0;
        for (int l = 0; l < n; ++l)
        {
            draws(rng, Z);
            double u0 = 0.0;
            for (std::size_t k = 0; k < v.size(); ++k)
                u0 += v[k] * Z[k];
            auto integral = [&](double s0)
            {
                const int m = 16000;
                double acc = 0.0;
                for (int j = 0; j < m; ++j)
                {
                    const double u = -8.0 + 16.0 * (j + 0.5) / m;
                    for (int k = 0; k < p.s.dim(); ++k)
                        Zr[k] = Z[k];
                    for (std::size_t k = 0; k < v.size(); ++k)
                        Zr[k] = Z[k] + (u - u0) * v[k];
                    log_path(p.s, Zr.data(), s0, p.s.sigma, p.s.n, xr.data());
                    acc += payoff_hard(p, xr.data()) * npdf(u) * 16.0 / m;
                }
                return acc;
            };
            const double h = env_d("QM_BENCH_DEBUG_H", 0.5);
            const double fd = (integral(kS0 + h) - integral(kS0 - h)) / (2 * h);
            double dd = 0, dv = 0;
            CorrStats st;
            log_path(p.s, Z.data(), kS0, p.s.sigma, p.s.n, xh.data());
            boundary_terms_scan(p, dir, Z, xh, 1e300, dd, dv, st, Zt, x3, Zr, xr);
            sfd += fd;
            sfm += dd;
            std::printf("line %2d: d/dS0 of the line integral %.6f, root sum %.6f, roots %ld\n", l, fd, dd, st.solved);
        }
        std::printf("mean: fd %.6f, formula %.6f\n", sfd / n, sfm / n);
    }

    void run_case(const Prod &p, long paths, int seeds, int threads, double skip, long ref_paths)
    {
        if (const int dl = static_cast<int>(env_d("QM_BENCH_DEBUG_LINES", 0)); dl > 0)
        {
            debug_lines(p, dl);
            return;
        }
        std::printf("\n=== %s / %s: %d steps, %d dims, %zu indicators ===\n", p.s.model.c_str(),
                    p.name.c_str(), p.s.n, p.s.dim(), p.ind_step.size());
        std::printf("tape check: |dual - tape| pathwise greeks, 50 paths: %.2e\n", tape_check(p));
        double ref[4];
        auto t0 = std::chrono::steady_clock::now();
        reference(p, ref_paths, threads, ref);
        std::printf("reference: delta %.6f +- %.6f (%.3f %%), vega %.4f +- %.4f (%.3f %%) [%.1f s]\n", ref[0], ref[2],
                    100 * ref[2] / std::fabs(ref[0]), ref[1], ref[3], 100 * ref[3] / std::fabs(ref[1]),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        const Directions dir = directions(p);

        std::vector<Est> ests;
        ests.push_back({"hard pathwise", 0});
        const double prod_eps = p.kind == Kind::Digital ? 0.03 : 0.01;
        for (double e : {0.001, 0.003, 0.01, 0.03})
            ests.push_back({"eps " + std::to_string(e * 100).substr(0, 3) + " %", 1, e * kS0,
                            e == prod_eps && p.s.model == "heston"});
        ests.push_back({"conditioned", 2, 0.01 * kS0, p.s.model != "heston"});
        const int cdiv = static_cast<int>(env_d("QM_BENCH_CORR_DIV", 1));
        ests.push_back({"corr Newton", 3, 0.0, false, cdiv});
        if (p.s.heston)
            ests.push_back({"corr roots", 4, 0.0, false, cdiv * static_cast<int>(env_d("QM_BENCH_SCAN_DIV", 4))});

        std::vector<Acc> acc(ests.size());
        std::vector<CorrStats> cst(ests.size());
        double draw_sec = 0.0;
        std::mutex mu;
        std::atomic<int> next{0};
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; ++t)
            pool.emplace_back([&]
                              {
                std::vector<Acc> a(ests.size());
                std::vector<CorrStats> cs(ests.size());
                double dsec = 0.0;
                const Setup &s = p.s;
                std::vector<double> Z(s.dim()), xh(s.n + 1), Zr(s.dim()), xr(s.n + 1);
                std::vector<D2> Zd(s.dim()), xd(s.n + 1);
                std::vector<D3> Zt(s.dim()), x3(s.n + 1);
                const D2 s0 = D2::variable(kS0, 0), sig = D2::variable(s.sigma, 1);
                const int block = 64;
                std::vector<std::vector<double>> Zb(block, std::vector<double>(s.dim()));
                int sd;
                while ((sd = next.fetch_add(1)) < seeds)
                {
                    std::mt19937_64 rng(1000003ULL * static_cast<unsigned long long>(sd + 1));
                    for (long b = 0; b < paths; b += block)
                    {
                        auto c0 = std::chrono::steady_clock::now();
                        for (auto &zb : Zb)
                            draws(rng, zb);
                        dsec += std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count();
                        for (std::size_t e = 0; e < ests.size(); ++e)
                        {
                            auto c1 = std::chrono::steady_clock::now();
                            for (int i = 0; i < block; ++i)
                            {
                                if ((b + i) % ests[e].div != 0)
                                    continue;
                                const std::vector<double> &Zi = Zb[i];
                                double dd = 0, dv = 0;
                                if (ests[e].kind == 2)
                                {
                                    const D2 P = price_cond(p, Zi.data(), s0, sig, ests[e].h);
                                    dd = P.d[0];
                                    dv = P.d[1];
                                }
                                else
                                {
                                    for (int k = 0; k < s.dim(); ++k)
                                        Zd[k] = D2(Zi[k]);
                                    log_path(s, Zd.data(), s0, sig, s.n, xd.data());
                                    const D2 F = ests[e].kind == 1 ? payoff_smooth(p, xd.data(), ests[e].h)
                                                                   : payoff_hard(p, xd.data());
                                    dd = F.d[0];
                                    dv = F.d[1];
                                    if (ests[e].kind >= 3)
                                    {
                                        for (int k = 0; k <= s.n; ++k)
                                            xh[k] = xd[k].v;
                                        if (ests[e].kind == 3)
                                            boundary_terms(p, dir, Zi, xh, skip, dd, dv, cs[e], Zt, x3, Zr, xr);
                                        else
                                            boundary_terms_scan(p, dir, Zi, xh, skip, dd, dv, cs[e], Zt, x3, Zr, xr);
                                    }
                                }
                                a[e].add(dd, dv);
                            }
                            a[e].sec += std::chrono::duration<double>(std::chrono::steady_clock::now() - c1).count();
                        }
                    }
                }
                std::lock_guard<std::mutex> l(mu);
                for (std::size_t e = 0; e < ests.size(); ++e)
                    acc[e].merge(a[e]);
                for (std::size_t e = 0; e < ests.size(); ++e)
                {
                    cst[e].screened += cs[e].screened;
                    cst[e].solved += cs[e].solved;
                    cst[e].failed += cs[e].failed;
                    cst[e].tail += cs[e].tail;
                    cst[e].iters += cs[e].iters;
                }
                draw_sec += dsec; });
        for (auto &th : pool)
            th.join();

        const double ntot = acc[0].n;
        std::printf("draws: %.2f us/path (the same for every estimator, not counted below)\n",
                    1e6 * draw_sec / ntot);
        for (std::size_t e = 0; e < ests.size(); ++e)
        {
            const CorrStats &c = cst[e];
            const double n = acc[e].n;
            if (ests[e].kind == 3)
                std::printf("corr Newton (%.0f paths): sigma_skip %g; per path %.2f indicators solved, %.2f screened, "
                            "%.3f no root found (Newton stopped or d_u g <= 0), %.3f root in the tail (|u| > 12); "
                            "%.2f g evaluations per indicator\n",
                            n, skip, c.solved / n, c.screened / n, c.failed / n, c.tail / n,
                            c.iters / std::max(1.0, double(c.solved + c.failed + c.tail)));
            if (ests[e].kind == 4)
                std::printf("corr roots (%.0f paths): per path %.2f roots, of which %.3f beyond the first of an "
                            "indicator, %.2f screened, %.4f unrefined; %.0f g evaluations per path\n",
                            n, c.solved / n, c.tail / n, c.screened / n, c.failed / n, c.iters / n);
        }
        std::printf("%-15s | %8s %6s %8s %8s | %8s %6s %8s %8s | %9s | %10s %10s\n", "estimator", "d bias%", "+-",
                    "d se%", "d rmse%", "v bias%", "+-", "v se%", "v rmse%", "us/path", "t(1%) d", "t(1%) v");
        for (std::size_t e = 0; e < ests.size(); ++e)
        {
            const Acc &a = acc[e];
            const double md = a.sd / a.n, mv = a.sv / a.n;
            const double vard = std::max(0.0, a.sd2 / a.n - md * md), varv = std::max(0.0, a.sv2 / a.n - mv * mv);
            const double bd = (md - ref[0]) / std::fabs(ref[0]), bv = (mv - ref[1]) / std::fabs(ref[1]);
            const double sed = std::sqrt(vard / 65536.0) / std::fabs(ref[0]),
                         sev = std::sqrt(varv / 65536.0) / std::fabs(ref[1]);
            const double us = 1e6 * a.sec / a.n;
            auto t1 = [&](double bias, double var, double r)
            {
                const double room = 1e-4 * r * r - bias * bias * r * r;
                if (room <= 0)
                    return std::string("-");
                const double n = var / room;
                char buf[32];
                std::snprintf(buf, sizeof buf, "%.3g s", n * us * 1e-6);
                return std::string(buf);
            };
            // the bias's own error: the run's and the reference's
            const double ebd = std::hypot(std::sqrt(vard / a.n), ref[2]) / std::fabs(ref[0]);
            const double ebv = std::hypot(std::sqrt(varv / a.n), ref[3]) / std::fabs(ref[1]);
            std::printf("%-15s | %+8.2f %6.2f %8.2f %8.2f | %+8.2f %6.2f %8.2f %8.2f | %9.2f | %10s %10s%s\n",
                        ests[e].name.c_str(), 100 * bd, 100 * ebd, 100 * sed, 100 * std::hypot(bd, sed), 100 * bv,
                        100 * ebv, 100 * sev, 100 * std::hypot(bv, sev), us, t1(bd, vard, ref[0]).c_str(),
                        t1(bv, varv, ref[1]).c_str(), ests[e].production ? "  <- production" : "");
        }
        std::fflush(stdout);
    }
} // namespace

int main(int argc, char **argv)
{
    const long paths = argc > 1 ? std::atol(argv[1]) : 65536;
    const int seeds = argc > 2 ? std::atoi(argv[2]) : 16;
    const int threads = static_cast<int>(env_d("QM_BENCH_THREADS", 4));
    const double skip = env_d("QM_BENCH_SKIP", 20.0);
    const long ref_env = static_cast<long>(env_d("QM_BENCH_REF_PATHS", 0));
    const char *only = std::getenv("QM_BENCH_ONLY");
    std::printf("qm_boundary_correction_bench: %ld paths x %d seeds, %d threads, sigma_skip %g, reference paths %ld "
                "(0: 2^22 digital, 2^24 upout, 2^25 phoenix)\n",
                paths, seeds, threads, skip, ref_env);
    for (const char *model : {"bs", "heston", "heston-feller"})
        for (Kind k : {Kind::Digital, Kind::UpOut, Kind::Phoenix})
        {
            const Prod p = make(k, model);
            const std::string id = std::string(model) + "/" + p.name;
            const long ref_paths = ref_env > 0 ? ref_env : (k == Kind::Digital ? 1L << 22 : k == Kind::UpOut ? 1L << 24
                                                                                                             : 1L << 25);
            if (only && id.find(only) == std::string::npos)
                continue;
            run_case(p, paths, seeds, threads, skip, ref_paths);
        }
    return 0;
}
