// Issue #374, lead 1: numerical smoothing (Bayer, Ben Hammouda & Tempone,
// arxiv-2111.01874 for QMC, arxiv-2003.05708 for MLMC) against the hard
// payoff and against the library's conditioned knock-outs (#369, Glasserman &
// Staum one-step survival; #370 L3 for the autocall), on the library's two
// products with indicators at dates:
//
//   ko       the up-and-out call K = 100, B = 130 on daily closes, one year
//            (level 0: 252 daily steps; WP 26 §26.4's bench case);
//   phoenix  the phoenix autocall on 100: autocall 100, coupon 70 with memory,
//            protection 60, two years, semi-annual (level 0: monthly steps;
//            WP 26 §26.6's bench case);
//   digital  pays 100 above K = 100 in a year (level 0: 252 daily steps; the
//            conditioned estimator is lastStepDigital).
//
// A study prototype, not production: nothing here enters the estimators of
// the library (the precision rule, WP 26 §3). It reuses the library's local
// vol lookup (mc::local_vol_bilinear / local_vol_with_slope on the skewed
// 5 x 3 surface of qm_mlmc_conditional_bench), its Brownian bridge and its
// Sobol sequence, and writes the three estimators side by side so that they
// run on the same draws.
//
// The smoothing direction is the global one: y = W_T / sqrt(T), the Brownian
// bridge's first coordinate (arxiv-2003.05708 §2.2, eq. 2.6), of the spot's
// own Brownian motion -- under Heston the spot's Brownian motion orthogonal to
// the variance's, W_S = rho W_v + sqrt(1 - rho^2) W_perp. Given the bridge's
// other coordinates, every date's spot is increasing in y, so each threshold
// of the payoff has one root; the hard payoff is integrated over y between
// the roots (Gauss-Legendre per piece, arxiv-2111.01874 Remark 2.5):
//   - local vol: the roots by a safeguarded Newton on the path and its
//     tangent in y, the pieces by M Gauss-Legendre nodes, each a whole path;
//   - Black-Scholes and Heston (Euler, full truncation): ln S_t is affine in
//     y, so the roots and the integrals are closed forms (no extra path).
//
// Experiments (each prints its own table):
//   mlmc  <ko|phoenix|digital> <euler|before> <paths/level> <finest level>
//         local vol, i.i.d. draws, fixed levels: V_l, |E Y_l|, kurtosis and
//         the time per sample of hard / #369 (#370 L3) / smoothed, beta,
//         alpha and the multilevel cost (sum sqrt(V_l C_l))^2.
//   rqmc  <bs|lv|heston> <ko|phoenix|digital> <level> <log2 max points>
//         32 digitally shifted Sobol replicates through the Brownian bridge,
//         as the library's MLQMC: the variance of the replicate mean against
//         the points, and its slope.
//   mlqmc <ko|phoenix|digital> <euler|before> <points/replicate> <finest level>
//         local vol, levels 0..L at a fixed point count, 32 replicates: the
//         level variances N Var[mean] and the multilevel QMC cost.
//   bias  <ko|phoenix|digital> <paths> local vol, level 0: the smoothing's own error
//         (Gauss-Legendre nodes M, Newton tolerance) against M = 64.
//   check <bs|lv|heston> <product> <paths>
//         level 0, i.i.d.: the paired differences conditioned - hard and
//         smoothed - hard, both of mean 0 (unbiasedness).
//   delta <bs|heston> <ko|phoenix|digital> <paths>
//         level 0, common-random-number bump of S0 (1e-4 relative) of each
//         estimator: mean, variance, kurtosis of the delta estimator.
//
// QM_NS_NODES (default 8) and QM_NS_TOL (default 1e-10) set the smoothing's
// quadrature and root tolerance; QM_NS_ADAPTIVE (default 1 but for ko) takes
// a piece whose two Gauss nodes agree as constant; QM_NS_THREADS (default 5)
// the threads. Results and reading: WP 26, "§ #374 lead 1".

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/utils/brownian_bridge.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/sobol.hpp"

namespace qm = quantModeling;

namespace
{
    constexpr double kInvSqrt2 = 0.70710678118654752440;
    constexpr double kYMax = 12.0; // |y| beyond: Gaussian mass < 2e-33

    double ncdf(double x)
    {
        return 0.5 * std::erfc(-x * kInvSqrt2);
    }

    int env_int(const char *name, int fallback)
    {
        const char *v = std::getenv(name);
        return v ? std::atoi(v) : fallback;
    }
    double env_double(const char *name, double fallback)
    {
        const char *v = std::getenv(name);
        return v ? std::atof(v) : fallback;
    }

    // ------------------------------------------------------------------ rules
    struct GaussLegendre
    {
        std::vector<double> x, w;
        explicit GaussLegendre(int n)
            : x(n), w(n)
        {
            for (int i = 0; i < n; ++i)
            {
                double z = std::cos(std::numbers::pi * (i + 0.75) / (n + 0.5)), d = 0.0;
                for (int it = 0; it < 100; ++it)
                {
                    double p0 = 1.0, p1 = z;
                    for (int k = 2; k <= n; ++k)
                    {
                        const double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
                        p0 = p1, p1 = p2;
                    }
                    d = n * (z * p1 - p0) / (z * z - 1.0);
                    const double step = p1 / d;
                    z -= step;
                    if (std::fabs(step) < 1e-16)
                        break;
                }
                x[i] = z, w[i] = 2.0 / ((1.0 - z * z) * d * d);
            }
        }
    };

    // ------------------------------------------------------------------ model
    enum class Kind
    {
        BS,
        LV,
        Heston
    };

    struct Model
    {
        Kind kind = Kind::LV;
        double s0 = 100.0, r = 0.05, q = 0.02;
        double sigma = 0.2; // Black-Scholes
        // local vol: qm_mlmc_conditional_bench's skewed 5 x 3 surface
        std::vector<double> K{50.0, 80.0, 100.0, 120.0, 200.0}, Tg{0.0, 0.5, 2.0};
        std::vector<double> sig{0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24, 0.22,
                                0.16, 0.15, 0.14, 0.10, 0.10, 0.10};
        std::vector<double> slopes;
        qm::mc::GridView<double> g;
        // Heston below Feller: 2 kappa theta / xi^2 = 0.19 (SPY's fits: 0.18)
        double v0 = 0.04, kappa = 1.5, theta = 0.04, xi = 0.8, rho = -0.7;
        bool milstein_before_dates = false; // local vol, WP 26 §26.5

        void init()
        {
            g = qm::mc::GridView<double>{K.data(), static_cast<int>(K.size()), Tg.data(),
                                         static_cast<int>(Tg.size()), sig.data()};
            slopes = g.node_slopes();
            g.slope = slopes.data();
        }
        int factors() const { return kind == Kind::Heston ? 2 : 1; }
    };

    // ---------------------------------------------------------------- product
    enum class Product
    {
        KO,
        Phoenix,
        Digital
    };
    struct ProductSpec
    {
        Product p;
        double T;
        int n0;     // level-0 steps
        int ndates; // dates, equally spaced, the last at T
    };
    ProductSpec spec_of(Product p)
    {
        if (p == Product::Digital) // pays 100 above K = 100 in a year, daily steps
            return ProductSpec{p, 1.0, 252, 1};
        return p == Product::KO ? ProductSpec{p, 1.0, 252, 252} : ProductSpec{p, 2.0, 24, 4};
    }
    constexpr double kStrike = 100.0, kBarrier = 130.0;
    constexpr double kAutocall = 100.0, kCoupon = 70.0, kProtect = 60.0, kNotional = 1000.0, kRate = 0.05;

    // ------------------------------------------------------------------- grid
    // One path's draws on one time grid: the spot's Brownian increments with
    // the bridge's first coordinate removed (dB), d W / d y per step (e), and
    // the variance factor's increments (Heston).
    struct Grid
    {
        int n = 0, stride = 1, ndates = 0;
        double dt = 0.0, T = 0.0, e = 0.0;
        std::vector<double> dB, dWv;
        double t_date(int d) const { return (d + 1) * stride * dt; }
    };

    void coarsen(const Grid &f, Grid &c)
    {
        c.n = f.n / 2, c.stride = f.stride / 2, c.ndates = f.ndates;
        c.dt = 2.0 * f.dt, c.T = f.T, c.e = 2.0 * f.e;
        c.dB.resize(c.n);
        for (int k = 0; k < c.n; ++k)
            c.dB[k] = f.dB[2 * k] + f.dB[2 * k + 1];
        c.dWv.resize(f.dWv.empty() ? 0 : c.n);
        for (int k = 0; k < static_cast<int>(c.dWv.size()); ++k)
            c.dWv[k] = f.dWv[2 * k] + f.dWv[2 * k + 1];
    }

    // The point (importance order, factor-interleaved as BridgedGaussians) to
    // the grid's increments and y.
    struct Bridger
    {
        qm::BrownianBridge bridge;
        std::vector<double> z, w;
        explicit Bridger(const std::vector<double> &times)
            : bridge(times), z(times.size()), w(times.size()) {}
        // factor f's Brownian path from the point, coordinate 0 of factor 0
        // replaced by 0 when `drop_first`.
        void increments(const double *point, int factors, int f, bool drop_first, std::vector<double> &out)
        {
            const std::size_t n = z.size();
            for (std::size_t i = 0; i < n; ++i)
                z[i] = point[i * factors + f];
            if (drop_first)
                z[0] = 0.0;
            bridge.transform(z, w);
            out.resize(n);
            double prev = 0.0;
            for (std::size_t s = 0; s < n; ++s)
                out[s] = w[s] - prev, prev = w[s];
        }
    };

    // --------------------------------------------------------- local vol path
    struct Counter
    {
        double steps = 0.0;   // plain steps
        double tangent = 0.0; // steps with the tangent in y
    };

    // ln S at dates 0..last of the local-vol path at smoothing coordinate y,
    // and d ln S / d y when `tangent`. Log-Euler, or Milstein on the steps
    // that reach no date (milstein_before_dates). The tangent ignores the
    // lookup's second derivative in the Milstein term (Newton stays
    // safeguarded).
    void lv_dates(const Model &m, const Grid &gr, double y, int last, bool tangent, double *lnS, double *dlnS,
                  Counter &cnt, double log_s0)
    {
        const double sdt = std::sqrt(gr.dt), isdt = 1.0 / sdt, dz = gr.e * isdt;
        double L = log_s0, dL = 0.0;
        qm::mc::GridHint hint;
        const int nsteps = (last + 1) * gr.stride;
        for (int k = 0; k < nsteps; ++k)
        {
            const double t = (k + 1) * gr.dt;
            const double z = (gr.dB[k] + y * gr.e) * isdt;
            const bool date = (k + 1) % gr.stride == 0;
            const bool mil = m.milstein_before_dates && !date;
            const double S = std::exp(L);
            double sig, slope = 0.0;
            if (tangent || mil)
                sig = qm::mc::local_vol_with_slope(m.g, S, t, slope);
            else
                sig = qm::mc::local_vol_bilinear(m.g, S, t, &hint);
            double inc = (m.r - m.q - 0.5 * sig * sig) * gr.dt + sig * sdt * z;
            if (mil)
                inc += 0.5 * sig * S * slope * gr.dt * (z * z - 1.0);
            if (tangent)
            {
                const double dS = S * dL, dsig = slope * dS;
                double dinc = -sig * dsig * gr.dt + dsig * sdt * z + sig * sdt * dz;
                if (mil)
                    dinc += 0.5 * gr.dt * ((dsig * S + sig * dS) * slope * (z * z - 1.0) + sig * S * slope * 2.0 * z * dz);
                dL += dinc;
            }
            L += inc;
            if (date)
            {
                const int d = (k + 1) / gr.stride - 1;
                lnS[d] = L;
                if (tangent)
                    dlnS[d] = dL;
            }
        }
        (tangent ? cnt.tangent : cnt.steps) += nsteps;
    }

    // ------------------------------------------------------ affine models
    // Black-Scholes and Heston (Euler, full truncation, the spot on
    // rho W_v + sqrt(1 - rho^2) W_perp): ln S at date d is A[d] + c[d] y.
    void affine_dates(const Model &m, const Grid &gr, double *A, double *c, double log_s0)
    {
        double a = log_s0, cc = 0.0, v = m.v0;
        const double rb = std::sqrt(1.0 - m.rho * m.rho);
        for (int k = 0; k < gr.n; ++k)
        {
            if (m.kind == Kind::BS)
            {
                a += (m.r - m.q - 0.5 * m.sigma * m.sigma) * gr.dt + m.sigma * gr.dB[k];
                cc += m.sigma * gr.e;
            }
            else
            {
                const double vp = std::max(v, 0.0), sv = std::sqrt(vp);
                a += (m.r - m.q - 0.5 * vp) * gr.dt + sv * (m.rho * gr.dWv[k] + rb * gr.dB[k]);
                cc += sv * rb * gr.e;
                v += m.kappa * (m.theta - vp) * gr.dt + m.xi * sv * gr.dWv[k];
            }
            if ((k + 1) % gr.stride == 0)
            {
                const int d = (k + 1) / gr.stride - 1;
                A[d] = a, c[d] = cc;
            }
        }
    }

    // -------------------------------------------------------------- payoffs
    double ko_payoff(const Model &m, const Grid &gr, const double *lnS)
    {
        const double lb = std::log(kBarrier);
        for (int d = 0; d < gr.ndates; ++d)
            if (lnS[d] >= lb)
                return 0.0;
        return std::exp(-m.r * gr.T) * std::max(std::exp(lnS[gr.ndates - 1]) - kStrike, 0.0);
    }

    // The phoenix's discounted payoff as const + coef * S_T (coef is nonzero
    // only below the protection).
    void phoenix_parts(const Model &m, const Grid &gr, const double *lnS, double &cst, double &coef)
    {
        int miss = 0;
        cst = 0.0, coef = 0.0;
        if (gr.ndates == 1) // the digital
        {
            cst = lnS[0] > std::log(kStrike) ? std::exp(-m.r * gr.T) * 100.0 : 0.0;
            return;
        }
        for (int d = 0; d < gr.ndates - 1; ++d)
        {
            const double S = std::exp(lnS[d]), df = std::exp(-m.r * gr.t_date(d));
            if (S >= kAutocall)
            {
                cst += df * kNotional * (1.0 + kRate * (miss + 1));
                return;
            }
            if (S >= kCoupon)
                cst += df * kNotional * kRate * (miss + 1), miss = 0;
            else
                ++miss;
        }
        const double S = std::exp(lnS[gr.ndates - 1]), df = std::exp(-m.r * gr.T);
        if (S >= kCoupon)
            cst += df * kNotional * (1.0 + kRate * (miss + 1));
        else if (S < kProtect)
            coef += df * kNotional / 100.0;
        else
            cst += df * kNotional;
    }
    double phoenix_payoff(const Model &m, const Grid &gr, const double *lnS)
    {
        double cst, coef;
        phoenix_parts(m, gr, lnS, cst, coef);
        return cst + coef * std::exp(lnS[gr.ndates - 1]);
    }
    double payoff(Product p, const Model &m, const Grid &gr, const double *lnS)
    {
        return p == Product::KO ? ko_payoff(m, gr, lnS) : phoenix_payoff(m, gr, lnS);
    }

    // ----------------------------------------------------------------- hard
    struct Work
    {
        std::vector<double> lnS, dlnS, A, c, A2, roots;
        Counter cnt;
        void size(int nd)
        {
            lnS.resize(nd), dlnS.resize(nd), A.resize(nd), c.resize(nd), A2.resize(nd);
        }
    };

    double hard(Product p, const Model &m, const Grid &gr, double y, Work &w, double s0_bump = 1.0)
    {
        if (m.kind == Kind::LV)
        {
            lv_dates(m, gr, y, gr.ndates - 1, false, w.lnS.data(), nullptr, w.cnt, std::log(m.s0 * s0_bump));
        }
        else
        {
            affine_dates(m, gr, w.A.data(), w.c.data(), std::log(m.s0 * s0_bump));
            for (int d = 0; d < gr.ndates; ++d)
                w.lnS[d] = w.A[d] + w.c[d] * y;
            w.cnt.steps += gr.n;
        }
        return payoff(p, m, gr, w.lnS.data());
    }

    // --------------------------------------------- #369 / #370 L3 (conditioned)
    // The draw z of a lognormal step ln S' = ln S + mean + sd z conditioned
    // on ln S' < ln level (mc::condition_on_survival's upper side, with the
    // library's tails); returns the survival probability p.
    double condition_below(double du, double &z)
    {
        const double p = ncdf(du);
        if (!(p > 1e-14))
            return 0.0;
        const double u = ncdf(z), uc = ncdf(-z);
        if (u <= 0.5)
            z = qm::inverse_normal_cdf(u * p);
        else
            z = -qm::inverse_normal_cdf(ncdf(-du) + uc * p);
        return p;
    }

    double black_put(double F, double K, double sd)
    {
        if (!(sd > 0.0))
            return std::max(K - F, 0.0);
        const double d1 = (std::log(F / K) + 0.5 * sd * sd) / sd;
        return K * ncdf(-(d1 - sd)) - F * ncdf(-d1);
    }

    // The step's lognormal parameters and the model's state. Local vol reads
    // sigma(S, t_end) (local_vol_step's), Heston its variance before the step.
    struct Stepper
    {
        const Model &m;
        double v;
        explicit Stepper(const Model &m_)
            : m(m_), v(m_.v0) {}
        // mean and sd of the step's log (the spot's own draw z only).
        void params(const Grid &gr, int k, double L, double dt, double &mean, double &sd, double &sig, double &slope,
                    bool want_slope)
        {
            slope = 0.0;
            if (m.kind == Kind::LV)
            {
                const double S = std::exp(L), t = (k + 1) * dt;
                sig = want_slope ? qm::mc::local_vol_with_slope(m.g, S, t, slope) : qm::mc::local_vol_bilinear(m.g, S, t);
                mean = (m.r - m.q - 0.5 * sig * sig) * dt, sd = sig * std::sqrt(dt);
            }
            else if (m.kind == Kind::BS)
            {
                sig = m.sigma;
                mean = (m.r - m.q - 0.5 * sig * sig) * dt, sd = sig * std::sqrt(dt);
            }
            else
            {
                const double vp = std::max(v, 0.0), sv = std::sqrt(vp);
                sig = sv;
                mean = (m.r - m.q - 0.5 * vp) * dt + sv * m.rho * gr.dWv[k];
                sd = sv * std::sqrt(1.0 - m.rho * m.rho) * std::sqrt(dt);
            }
        }
        void advance(const Grid &gr, int k, double dt)
        {
            if (m.kind != Kind::Heston)
                return;
            const double vp = std::max(v, 0.0);
            v += m.kappa * (m.theta - vp) * dt + m.xi * std::sqrt(vp) * gr.dWv[k];
        }
    };

    // The step to a date conditioned below `level`, or with the fine
    // path's first half-step a already taken (coarse path conditioned on the
    // fine one, WP 26 §26.1; local vol only). Returns p; L moves.
    double conditioned_step(double &L, double mean, double sd, double z_rest, double level_log, double share_done,
                            double a)
    {
        // share_done = w = 0 on the fine path; 1/2 on the coarse one.
        const double rest = 1.0 - share_done;
        const double Ls = L + mean * share_done + sd * a; // S_start
        const double mr = mean * rest, sr = sd * std::sqrt(rest);
        double z = z_rest;
        double p;
        if (sr > 1e-300)
            p = condition_below((level_log - Ls - mr) / sr, z);
        else
            p = Ls + mr < level_log ? 1.0 : 0.0, z = 0.0;
        L = Ls + mr + sr * z;
        return p;
    }

    // The library's knock-out estimator of the daily up-and-out (#369) and
    // of the phoenix (#370 L3: the autocall a knock-out with the redemption
    // as rebate, the coupon a comparison on the surviving weight, the last
    // date in closed form), on the fine path, or on the coarse path
    // conditioned on the fine one (`fine` non-null).
    double conditioned(Product p, const Model &m, const Grid &gr, const Grid *fine, double y, Work &w,
                       double s0_bump = 1.0)
    {
        Stepper st(m);
        double L = std::log(m.s0 * s0_bump), weight = 1.0, total = 0.0;
        int miss = 0;
        const double isdt = 1.0 / std::sqrt(gr.dt);
        const double fisdt = fine ? 1.0 / std::sqrt(fine->dt) : 0.0;
        const double lb = std::log(kBarrier), la = std::log(kAutocall);
        for (int k = 0; k < gr.n; ++k)
        {
            const bool date = (k + 1) % gr.stride == 0;
            const int d = (k + 1) / gr.stride - 1;
            const bool mil = m.kind == Kind::LV && m.milstein_before_dates && !date;
            double mean, sd, sig, slope;
            st.params(gr, k, L, gr.dt, mean, sd, sig, slope, mil);
            double z, z1 = 0.0, z2 = 0.0;
            if (fine)
            {
                z1 = (fine->dB[2 * k] + y * fine->e) * fisdt;
                z2 = (fine->dB[2 * k + 1] + y * fine->e) * fisdt;
                z = (z1 + z2) * kInvSqrt2;
            }
            else
                z = (gr.dB[k] + y * gr.e) * isdt;
            // on the conditioned coarse path, the date's step after the fine
            // half-step a = sqrt(1/2) z1, its rest drawn from z2
            const double share = fine ? 0.5 : 0.0, a = fine ? kInvSqrt2 * z1 : 0.0;
            const double z_rest = fine ? z2 : z;
            if (!date)
            {
                double inc = mean + sd * z;
                if (mil)
                    inc += 0.5 * sig * std::exp(L) * slope * gr.dt * (z * z - 1.0);
                L += inc;
            }
            else if (p == Product::KO)
            {
                const double pr = conditioned_step(L, mean, sd, z_rest, lb, share, a);
                weight *= pr;
                if (weight == 0.0)
                    break;
            }
            else if (d < gr.ndates - 1)
            {
                const double df = std::exp(-m.r * gr.t_date(d));
                const double R = kNotional * (1.0 + kRate * (miss + 1));
                const double pr = conditioned_step(L, mean, sd, z_rest, la, share, a);
                total += df * R * weight * (1.0 - pr);
                weight *= pr;
                if (weight == 0.0)
                    break;
                if (std::exp(L) >= kCoupon)
                    total += df * weight * kNotional * kRate * (miss + 1), miss = 0;
                else
                    ++miss;
            }
            else if (p == Product::Digital) // lastStepDigital (WP 27 §14.17), coarse conditioned
            {
                const double rest = 1.0 - share;
                const double Ls = L + mean * share + sd * a, mr = mean * rest, sr = sd * std::sqrt(rest);
                const double lk = std::log(kStrike);
                total += std::exp(-m.r * gr.T) * 100.0 *
                         (sr > 1e-300 ? ncdf((Ls + mr - lk) / sr) : (Ls + mr > lk ? 1.0 : 0.0));
            }
            else // the phoenix's last date in closed form over its step
            {
                const double rest = 1.0 - share;
                const double Ls = L + mean * share + sd * a, mr = mean * rest, sr = sd * std::sqrt(rest);
                const auto digital = [&](double K)
                { return sr > 1e-300 ? ncdf((Ls + mr - std::log(K)) / sr) : (Ls + mr > std::log(K) ? 1.0 : 0.0); };
                const double D70 = digital(kCoupon), D60 = digital(kProtect);
                const double P60 = black_put(std::exp(Ls + mr + 0.5 * sr * sr), kProtect, sr);
                total += std::exp(-m.r * gr.T) * weight *
                         (kNotional * (1.0 + kRate * (miss + 1)) * D70 + kNotional * (D60 - D70) +
                          kNotional / 100.0 * (kProtect * (1.0 - D60) - P60));
            }
            st.advance(gr, k, gr.dt);
        }
        w.cnt.steps += gr.n;
        if (p == Product::KO)
            return std::exp(-m.r * gr.T) * weight * std::max(std::exp(L) - kStrike, 0.0);
        return total;
    }

    // ------------------------------------------------------ numerical smoothing
    struct Smoothing
    {
        GaussLegendre rule, two{2};
        double tol;
        bool adaptive; ///< a piece whose two Gauss nodes agree is taken as constant
        Smoothing(int nodes, double tol_, bool adaptive_ = false)
            : rule(nodes), tol(tol_), adaptive(adaptive_) {}
    };

    // Safeguarded Newton on an increasing h over [-kYMax, kYMax].
    template <class H>
    double newton(H h, double guess, double tol)
    {
        double lo = -kYMax, hi = kYMax;
        double y = std::clamp(std::isfinite(guess) ? guess : 0.0, lo, hi);
        for (int it = 0; it < 60; ++it)
        {
            double d;
            const double v = h(y, d);
            if (v < 0.0)
                lo = y;
            else
                hi = y;
            if (v == 0.0)
                return y;
            double next = d > 0.0 ? y - v / d : 0.5 * (lo + hi);
            if (!(next > lo && next < hi))
                next = 0.5 * (lo + hi);
            if (std::fabs(next - y) < tol)
                return next;
            if (hi - lo < tol)
                return 0.5 * (lo + hi);
            y = next;
        }
        return y;
    }

    // E[hard payoff | the bridge's other coordinates]: the integral over y.
    double smoothed(Product p, const Model &m, const Grid &gr, const Smoothing &sm, Work &w, double s0_bump = 1.0)
    {
        const int nd = gr.ndates, last = nd - 1;
        const double ls0 = std::log(m.s0 * s0_bump);
        // thresholds (date, log level) of the payoff's indicators
        struct Th
        {
            int d;
            double ll;
        };
        std::array<Th, 8> ths{};
        int nth = 0;
        if (p == Product::Digital)
            ths[nth++] = {last, std::log(kStrike)};
        if (p == Product::Phoenix)
            for (int d = 0; d < nd; ++d)
            {
                if (d < last)
                    ths[nth++] = {d, std::log(kAutocall)};
                ths[nth++] = {d, std::log(kCoupon)};
                if (d == last)
                    ths[nth++] = {d, std::log(kProtect)};
            }

        if (m.kind != Kind::LV) // affine: closed forms
        {
            affine_dates(m, gr, w.A.data(), w.c.data(), ls0);
            w.cnt.steps += gr.n;
            const double AT = w.A[last], cT = w.c[last];
            if (p == Product::KO)
            {
                double yB = kYMax;
                for (int d = 0; d < nd; ++d)
                    if (w.c[d] > 0.0)
                        yB = std::min(yB, (std::log(kBarrier) - w.A[d]) / w.c[d]);
                    else if (w.A[d] >= std::log(kBarrier))
                        yB = -kYMax;
                const double yK = cT > 0.0 ? (std::log(kStrike) - AT) / cT : (AT > std::log(kStrike) ? -kYMax : kYMax);
                const double a = std::max(yK, -kYMax), b = std::min(yB, kYMax);
                if (!(a < b))
                    return 0.0;
                return std::exp(-m.r * gr.T) * (std::exp(AT + 0.5 * cT * cT) * (ncdf(b - cT) - ncdf(a - cT)) -
                                                kStrike * (ncdf(b) - ncdf(a)));
            }
            w.roots.clear();
            for (int i = 0; i < nth; ++i)
                if (w.c[ths[i].d] > 0.0)
                    w.roots.push_back(std::clamp((ths[i].ll - w.A[ths[i].d]) / w.c[ths[i].d], -kYMax, kYMax));
            w.roots.push_back(-kYMax), w.roots.push_back(kYMax);
            std::sort(w.roots.begin(), w.roots.end());
            double sum = 0.0;
            for (std::size_t i = 0; i + 1 < w.roots.size(); ++i)
            {
                const double a = w.roots[i], b = w.roots[i + 1];
                if (!(b - a > 1e-14))
                    continue;
                const double ym = 0.5 * (a + b);
                for (int d = 0; d < nd; ++d)
                    w.lnS[d] = w.A[d] + w.c[d] * ym;
                double cst, coef;
                phoenix_parts(m, gr, w.lnS.data(), cst, coef);
                sum += cst * (ncdf(b) - ncdf(a));
                if (coef != 0.0)
                    sum += coef * std::exp(AT + 0.5 * cT * cT) * (ncdf(b - cT) - ncdf(a - cT));
            }
            return sum;
        }

        // local vol: roots by Newton on the path, pieces by Gauss-Legendre
        const Model &mb = m;
        lv_dates(mb, gr, 0.0, last, true, w.lnS.data(), w.dlnS.data(), w.cnt, ls0);
        const auto guess = [&](int d, double ll)
        { return w.dlnS[d] > 0.0 ? (ll - w.lnS[d]) / w.dlnS[d] : 0.0; };
        w.roots.clear();
        if (p == Product::KO)
        {
            const double lk = std::log(kStrike), lb = std::log(kBarrier);
            const double gK = guess(last, lk);
            double gB = kYMax;
            for (int d = 0; d < nd; ++d)
                gB = std::min(gB, guess(d, lb));
            std::vector<double> &lnS = w.lnS, &dlnS = w.dlnS;
            const double yK = newton(
                [&](double y, double &dv)
                {
                    lv_dates(mb, gr, y, last, true, lnS.data(), dlnS.data(), w.cnt, ls0);
                    dv = dlnS[last];
                    return lnS[last] - lk;
                },
                gK, sm.tol);
            const double yB = newton(
                [&](double y, double &dv)
                {
                    lv_dates(mb, gr, y, last, true, lnS.data(), dlnS.data(), w.cnt, ls0);
                    int arg = 0;
                    for (int d = 1; d < nd; ++d)
                        if (lnS[d] > lnS[arg])
                            arg = d;
                    dv = dlnS[arg];
                    return lnS[arg] - lb;
                },
                gB, sm.tol);
            // it pays only between its strike root and its barrier root
            const double a = std::max(yK, -kYMax), b = std::min(yB, kYMax);
            if (!(a < b))
                return 0.0;
            w.roots.push_back(a), w.roots.push_back(b);
        }
        else
        {
            std::vector<double> g0(nth);
            for (int i = 0; i < nth; ++i)
                g0[i] = guess(ths[i].d, ths[i].ll);
            for (int i = 0; i < nth; ++i)
            {
                const int d = ths[i].d;
                const double ll = ths[i].ll;
                w.roots.push_back(newton(
                    [&](double y, double &dv)
                    {
                        lv_dates(mb, gr, y, d, true, w.lnS.data(), w.dlnS.data(), w.cnt, ls0);
                        dv = w.dlnS[d];
                        return w.lnS[d] - ll;
                    },
                    g0[i], sm.tol));
            }
        }
        w.roots.push_back(-kYMax), w.roots.push_back(kYMax);
        std::sort(w.roots.begin(), w.roots.end());
        double sum = 0.0;
        const int M = static_cast<int>(sm.rule.x.size());
        for (std::size_t i = 0; i + 1 < w.roots.size(); ++i)
        {
            const double a = w.roots[i], b = w.roots[i + 1];
            if (!(b - a > 1e-14))
                continue;
            if (p == Product::KO && !(a == w.roots[1] && b == w.roots[2]))
                continue;
            // Gauss-Legendre in the Gaussian measure, u = N(y) (in 1 - u on
            // the upper half, for its tail's precision): a constant piece
            // is exact whatever M, and the semi-infinite pieces need no
            // Laguerre rule (arxiv-2111.01874 uses one there).
            const bool upper = a >= 0.0;
            const double ua = upper ? ncdf(-b) : ncdf(a), ub = upper ? ncdf(-a) : ncdf(b);
            const double half = 0.5 * (ub - ua), mid = 0.5 * (ua + ub);
            const auto node = [&](double xj)
            {
                const double u = mid + half * xj;
                const double y = upper ? -qm::inverse_normal_cdf(u) : qm::inverse_normal_cdf(u);
                lv_dates(mb, gr, y, last, false, w.lnS.data(), nullptr, w.cnt, ls0);
                return payoff(p, mb, gr, w.lnS.data());
            };
            double s = 0.0;
            bool done = false;
            if (sm.adaptive && M > 2)
            {
                // the payoffs of the library's products are constant on most
                // pieces (the autocall's coupons): two nodes that agree to
                // the last digits make the piece constant, exact in u
                const double g0 = node(sm.two.x[0]), g1 = node(sm.two.x[1]);
                if (std::fabs(g0 - g1) <= 1e-13 * std::max(1.0, std::fabs(g0)))
                    s = 2.0 * g0, done = true;
            }
            for (int j = 0; !done && j < M; ++j)
                s += sm.rule.w[j] * node(sm.rule.x[j]);
            sum += half * s;
        }
        return sum;
    }

    // --------------------------------------------------------------- drivers
    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, time = 0;
        void add(double x)
        {
            n += 1, s1 += x, s2 += x * x, s3 += x * x * x, s4 += x * x * x * x;
        }
        void merge(const Moments &o)
        {
            n += o.n, s1 += o.s1, s2 += o.s2, s3 += o.s3, s4 += o.s4, time += o.time;
        }
        double mean() const { return s1 / n; }
        double var() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
        double kurt() const
        {
            const double m = mean(), v = s2 / n - m * m;
            const double c4 = s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m;
            return v > 0 ? c4 / (v * v) : 0.0;
        }
    };

    constexpr int kEst = 3;
    const char *kNames[kEst] = {"hard", "conditioned (#369 / #370 L3)", "smoothed (numerical smoothing)"};

    // The level's fine grid from a point (or i.i.d. draws laid out the same).
    struct Level
    {
        const Model &m;
        ProductSpec ps;
        int l;
        Grid fine, coarse;
        std::vector<double> times;
        explicit Level(const Model &m_, ProductSpec ps_, int l_)
            : m(m_), ps(ps_), l(l_)
        {
            fine.n = ps.n0 << l, fine.ndates = ps.ndates, fine.stride = fine.n / ps.ndates;
            fine.T = ps.T, fine.dt = ps.T / fine.n, fine.e = fine.dt / std::sqrt(ps.T);
            for (int k = 0; k < fine.n; ++k)
                times.push_back((k + 1) * fine.dt);
        }
        int dim() const { return fine.n * m.factors(); }
    };

    // One sample of every estimator: Y_l = P_l - P_{l-1} (P_0 on level 0).
    void sample(Product p, const Level &lv, Grid &fine, Grid &coarse, double y, const Smoothing &sm, Work &w,
                double out[kEst], double times[kEst])
    {
        const bool corr = lv.l > 0;
        if (corr)
            coarsen(fine, coarse);
        for (int e = 0; e < kEst; ++e)
        {
            const auto t0 = std::chrono::steady_clock::now();
            double f = 0.0, c = 0.0;
            if (e == 0)
            {
                f = hard(p, lv.m, fine, y, w);
                if (corr)
                    c = hard(p, lv.m, coarse, y, w);
            }
            else if (e == 1)
            {
                f = conditioned(p, lv.m, fine, nullptr, y, w);
                if (corr)
                    c = conditioned(p, lv.m, coarse, &fine, y, w);
            }
            else
            {
                f = smoothed(p, lv.m, fine, sm, w);
                if (corr)
                    c = smoothed(p, lv.m, coarse, sm, w);
            }
            out[e] = f - c;
            times[e] = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        }
    }

    // Fill `fine` (and y) from a point of dimension lv.dim().
    void from_point(const Level &lv, Bridger &br, const double *point, Grid &fine, double &y)
    {
        br.increments(point, lv.m.factors(), 0, true, fine.dB);
        y = point[0];
        if (lv.m.kind == Kind::Heston)
            br.increments(point, 2, 1, false, fine.dWv);
    }

    double slope(const std::vector<double> &x, const std::vector<double> &yv)
    {
        double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            if (!(yv[i] > 0.0))
                continue;
            const double a = x[i], b = std::log2(yv[i]);
            n += 1, sx += a, sy += b, sxx += a * a, sxy += a * b;
        }
        return n < 2 ? 0.0 : (n * sxy - sx * sy) / (n * sxx - sx * sx);
    }

    int threads()
    {
        return std::max(1, env_int("QM_NS_THREADS", 5));
    }

    Model make_model(const std::string &name)
    {
        Model m;
        m.kind = name == "bs" ? Kind::BS : name == "heston" ? Kind::Heston
                                                            : Kind::LV;
        m.init();
        return m;
    }
    Product product_of(const std::string &s)
    {
        return s == "phoenix" ? Product::Phoenix : s == "digital" ? Product::Digital
                                                                  : Product::KO;
    }
    const char *product_name(Product p)
    {
        return p == Product::KO ? "up-and-out daily" : p == Product::Phoenix ? "phoenix"
                                                                             : "digital K=100 (pays 100)";
    }

    // ------------------------------------------------------------------ mlmc
    int run_mlmc(Product p, bool before, long long N, int L)
    {
        Model m = make_model("lv");
        m.milstein_before_dates = before;
        const Smoothing sm(env_int("QM_NS_NODES", 8), env_double("QM_NS_TOL", 1e-10), env_int("QM_NS_ADAPTIVE", p != Product::KO) != 0);
        std::printf("MLMC, local vol (skewed 5x3), %s, %s, %lld i.i.d. paths a level, GL nodes %zu, Newton tol %.0e\n",
                    product_name(p),
                    before ? "Milstein before dates" : "log-Euler", N, sm.rule.x.size(), sm.tol);
        std::vector<std::array<Moments, kEst>> res(L + 1);
        std::vector<std::array<double, 2>> steps(L + 1);
        for (int l = 0; l <= L; ++l)
        {
            const Level lv(m, spec_of(p), l);
            const int T = threads();
            std::vector<std::array<Moments, kEst>> part(T);
            std::vector<Counter> cnts(T);
            std::vector<std::thread> pool;
            for (int t = 0; t < T; ++t)
                pool.emplace_back(
                    [&, t]
                    {
                        Bridger br(lv.times);
                        Grid fine = lv.fine, coarse;
                        Work w;
                        w.size(lv.ps.ndates);
                        std::vector<double> point(lv.dim());
                        double out[kEst], tm[kEst];
                        for (long long i = t; i < N; i += T)
                        {
                            Pcg32 rng(1000 + l, static_cast<uint64_t>(i));
                            for (double &x : point)
                                x = qm::inverse_normal_cdf(uniform01(rng));
                            double y;
                            from_point(lv, br, point.data(), fine, y);
                            sample(p, lv, fine, coarse, y, sm, w, out, tm);
                            for (int e = 0; e < kEst; ++e)
                                part[t][e].add(out[e]), part[t][e].time += tm[e];
                        }
                        cnts[t] = w.cnt;
                    });
            for (auto &th : pool)
                th.join();
            for (int t = 0; t < T; ++t)
                for (int e = 0; e < kEst; ++e)
                    res[l][e].merge(part[t][e]);
            double st = 0, tg = 0;
            for (const Counter &c : cnts)
                st += c.steps, tg += c.tangent;
            steps[l] = {st / N, tg / N};
            std::fprintf(stderr, "level %d done\n", l);
        }
        for (int e = 0; e < kEst; ++e)
        {
            std::vector<double> x, v, a;
            double price = 0, var = 0, cost = 0;
            std::printf("\n%s\n  %-5s %12s %12s %10s %14s\n", kNames[e], "level", "V_l", "|E Y_l|", "kurtosis",
                        "time/sample us");
            for (int l = 0; l <= L; ++l)
            {
                const Moments &r = res[l][e];
                const double C = r.time / r.n;
                price += r.mean(), var += r.var() / r.n, cost += std::sqrt(r.var() * C);
                if (l > 0)
                    x.push_back(l), v.push_back(r.var()), a.push_back(std::fabs(r.mean()));
                std::printf("  %-5d %12.4e %12.4e %10.1f %14.2f\n", l, r.var(), std::fabs(r.mean()), r.kurt(), C * 1e6);
            }
            std::printf("  value %.5f +- %.5f   beta %.2f   alpha %.2f   MLMC cost (sum sqrt(V C))^2 = %.4e s\n", price,
                        std::sqrt(var), -slope(x, v), -slope(x, a), cost * cost);
        }
        std::printf("\nsteps per sample (all estimators, plain / with tangent):");
        for (int l = 0; l <= L; ++l)
            std::printf("  L%d %.0f / %.0f", l, steps[l][0], steps[l][1]);
        std::printf("\n");
        return 0;
    }

    // ------------------------------------------------------------- rqmc tools
    // R replicates x N points of level l; calls f(rep, point, out[kEst]).
    struct RqmcAcc
    {
        std::vector<std::array<double, kEst>> sum; // per replicate
        std::vector<std::array<double, kEst>> time;
    };

    void rqmc_level(const Model &m, Product p, int l, int log2N, int R, const Smoothing &sm,
                    std::vector<std::vector<std::array<double, kEst>>> &means_at, // [check][rep][est]
                    std::array<double, kEst> &time_per_sample)
    {
        const Level lv(m, spec_of(p), l);
        const long long N = 1LL << log2N;
        means_at.assign(log2N + 1, std::vector<std::array<double, kEst>>(R));
        std::vector<std::array<double, kEst>> tsum(R);
        std::atomic<int> next{0};
        const int T = threads();
        std::vector<std::thread> pool;
        for (int t = 0; t < T; ++t)
            pool.emplace_back(
                [&]
                {
                    Bridger br(lv.times);
                    Grid fine = lv.fine, coarse;
                    Work w;
                    w.size(lv.ps.ndates);
                    std::vector<double> u(lv.dim()), point(lv.dim());
                    double out[kEst], tm[kEst];
                    for (int r; (r = next++) < R;)
                    {
                        qm::SobolSequence seq(lv.dim(), 7919ULL * (r + 1) + 104729ULL * l);
                        std::array<double, kEst> s{}, ts{};
                        for (long long i = 0; i < N; ++i)
                        {
                            seq.next_uniform(u);
                            for (int d = 0; d < lv.dim(); ++d)
                                point[d] = qm::inverse_normal_cdf(u[d]);
                            double y;
                            from_point(lv, br, point.data(), fine, y);
                            sample(p, lv, fine, coarse, y, sm, w, out, tm);
                            for (int e = 0; e < kEst; ++e)
                                s[e] += out[e], ts[e] += tm[e];
                            const long long n = i + 1;
                            if ((n & (n - 1)) == 0)
                            {
                                const int c = std::countr_zero(static_cast<unsigned long long>(n));
                                for (int e = 0; e < kEst; ++e)
                                    means_at[c][r][e] = s[e] / n;
                            }
                        }
                        tsum[r] = ts;
                    }
                });
        for (auto &th : pool)
            th.join();
        for (int e = 0; e < kEst; ++e)
        {
            double t = 0;
            for (int r = 0; r < R; ++r)
                t += tsum[r][e];
            time_per_sample[e] = t / (static_cast<double>(R) * N);
        }
    }

    void mean_var(const std::vector<std::array<double, kEst>> &reps, int e, double &mean, double &var)
    {
        const double R = reps.size();
        mean = 0;
        for (const auto &r : reps)
            mean += r[e];
        mean /= R;
        var = 0;
        for (const auto &r : reps)
            var += (r[e] - mean) * (r[e] - mean);
        var /= (R - 1); // the variance of one replicate's mean
    }

    int run_rqmc(const std::string &model, Product p, int l, int log2N)
    {
        Model m = make_model(model);
        const Smoothing sm(env_int("QM_NS_NODES", 8), env_double("QM_NS_TOL", 1e-10), env_int("QM_NS_ADAPTIVE", p != Product::KO) != 0);
        const int R = 32;
        std::vector<std::vector<std::array<double, kEst>>> at;
        std::array<double, kEst> tps{};
        rqmc_level(m, p, l, log2N, R, sm, at, tps);
        std::printf("RQMC, %s, %s, level %d, %d digitally shifted Sobol replicates (Brownian bridge)\n", model.c_str(),
                    product_name(p), l, R);
        std::printf("  Var[replicate mean] against the points N per replicate\n  %-8s", "N");
        for (int e = 0; e < kEst; ++e)
            std::printf(" %16s", e == 0 ? "hard" : e == 1 ? "conditioned"
                                                          : "smoothed");
        std::printf("\n");
        std::array<std::vector<double>, kEst> vs;
        std::vector<double> xs;
        std::array<double, kEst> means{};
        for (int c = 0; c <= log2N; ++c)
        {
            std::printf("  %-8lld", 1LL << c);
            for (int e = 0; e < kEst; ++e)
            {
                double mn, v;
                mean_var(at[c], e, mn, v);
                std::printf(" %16.4e", v);
                if (c >= 4)
                    vs[e].push_back(v);
                if (c == log2N)
                    means[e] = mn;
            }
            if (c >= 4)
                xs.push_back(c);
            std::printf("\n");
        }
        for (int e = 0; e < kEst; ++e)
        {
            double mn, v;
            mean_var(at[log2N], e, mn, v);
            std::printf("  %-30s mean %.6f +- %.6f   variance slope in N (N >= 16) %.2f   time/sample %.2f us"
                        "   time x Var at N=%lld: %.3e\n",
                        kNames[e], mn, std::sqrt(v / R), slope(xs, vs[e]), tps[e] * 1e6, 1LL << log2N,
                        tps[e] * (1LL << log2N) * v);
        }
        return 0;
    }

    int run_mlqmc(Product p, bool before, int log2N, int L)
    {
        Model m = make_model("lv");
        m.milstein_before_dates = before;
        const Smoothing sm(env_int("QM_NS_NODES", 8), env_double("QM_NS_TOL", 1e-10), env_int("QM_NS_ADAPTIVE", p != Product::KO) != 0);
        const int R = 32;
        const long long N = 1LL << log2N;
        std::printf("MLQMC, local vol (skewed 5x3), %s, %s, %d replicates x %lld points a level\n",
                    product_name(p), before ? "Milstein before dates" : "log-Euler", R,
                    N);
        std::vector<std::array<double, kEst>> V(L + 1), C(L + 1), E(L + 1);
        for (int l = 0; l <= L; ++l)
        {
            std::vector<std::vector<std::array<double, kEst>>> at;
            std::array<double, kEst> tps{};
            rqmc_level(m, p, l, log2N, R, sm, at, tps);
            for (int e = 0; e < kEst; ++e)
            {
                double mn, v;
                mean_var(at[log2N], e, mn, v);
                V[l][e] = v * N, C[l][e] = tps[e], E[l][e] = mn;
            }
            std::fprintf(stderr, "level %d done\n", l);
        }
        for (int e = 0; e < kEst; ++e)
        {
            std::printf("\n%s\n  %-5s %12s %12s %14s\n", kNames[e], "level", "N Var", "|E Y_l|", "time/sample us");
            double cost = 0, price = 0;
            std::vector<double> x, v;
            for (int l = 0; l <= L; ++l)
            {
                std::printf("  %-5d %12.4e %12.4e %14.2f\n", l, V[l][e], std::fabs(E[l][e]), C[l][e] * 1e6);
                cost += std::sqrt(V[l][e] * C[l][e]), price += E[l][e];
                if (l > 0)
                    x.push_back(l), v.push_back(V[l][e]);
            }
            std::printf("  value %.5f   beta (QMC) %.2f   cost (sum sqrt(N Var C))^2 = %.4e s\n", price, -slope(x, v),
                        cost * cost);
        }
        return 0;
    }

    // ------------------------------------------------------------------ bias
    int run_bias(Product p, long long N)
    {
        Model m = make_model("lv");
        const std::vector<int> Ms{2, 4, 8, 16};
        const std::vector<double> tols{1e-4, 1e-6, 1e-10};
        const Smoothing ref(64, 1e-13);
        const Level lv(m, spec_of(p), 0);
        const int T = threads();
        const int nv = static_cast<int>(Ms.size() + tols.size()) + 1;
        std::vector<std::vector<Moments>> part(T, std::vector<Moments>(nv + 2));
        std::vector<std::vector<double>> evals(T, std::vector<double>(nv + 1));
        std::vector<std::thread> pool;
        for (int t = 0; t < T; ++t)
            pool.emplace_back(
                [&, t]
                {
                    Bridger br(lv.times);
                    Grid fine = lv.fine;
                    Work w;
                    w.size(lv.ps.ndates);
                    std::vector<double> point(lv.dim());
                    std::vector<Smoothing> sms;
                    for (int M : Ms)
                        sms.emplace_back(M, 1e-10);
                    for (double tol : tols)
                        sms.emplace_back(8, tol);
                    sms.emplace_back(8, 1e-10, true);
                    for (long long i = t; i < N; i += T)
                    {
                        Pcg32 rng(77, static_cast<uint64_t>(i));
                        for (double &x : point)
                            x = qm::inverse_normal_cdf(uniform01(rng));
                        double y;
                        from_point(lv, br, point.data(), fine, y);
                        const double r0 = smoothed(p, m, fine, ref, w);
                        for (int k = 0; k < nv; ++k)
                        {
                            const double s0 = w.cnt.steps + w.cnt.tangent;
                            part[t][k].add(smoothed(p, m, fine, sms[k], w) - r0);
                            evals[t][k] += (w.cnt.steps + w.cnt.tangent - s0) / fine.n;
                        }
                        part[t][nv].add(r0);
                        part[t][nv + 1].add(hard(p, m, fine, y, w));
                    }
                });
        for (auto &th : pool)
            th.join();
        std::vector<Moments> tot(nv + 2);
        std::vector<double> ev(nv, 0.0);
        for (int t = 0; t < T; ++t)
            for (int k = 0; k < nv + 2; ++k)
            {
                tot[k].merge(part[t][k]);
                if (k < nv)
                    ev[k] += evals[t][k];
            }
        std::printf("Smoothing's own error, local vol, %s, level 0, %lld paths; reference: 64 nodes, Newton 1e-13\n",
                    product_name(p), N);
        std::printf("  reference price %.6f +- %.6f; hard on the same paths %.6f +- %.6f\n", tot[nv].mean(),
                    std::sqrt(tot[nv].var() / N), tot[nv + 1].mean(), std::sqrt(tot[nv + 1].var() / N));
        for (int k = 0; k < nv; ++k)
        {
            const bool isM = k < static_cast<int>(Ms.size());
            std::printf("  %-22s mean error %+.3e +- %.1e   max-free rms %.3e   path evals/sample %.1f\n",
                        isM           ? ("nodes " + std::to_string(Ms[k]) + ", tol 1e-10").c_str()
                        : k == nv - 1 ? "nodes 8 adaptive"
                                      : ("nodes 8, tol " + std::to_string(tols[k - Ms.size()])).c_str(),
                        tot[k].mean(), std::sqrt(tot[k].var() / N), std::sqrt(tot[k].s2 / N), ev[k] / N);
        }
        return 0;
    }

    // ----------------------------------------------------------------- check
    // The paired differences conditioned - hard and smoothed - hard on the
    // same i.i.d. draws, level 0: both have mean 0 exactly (a conditional
    // expectation of the hard payoff), up to the smoothing's own error.
    int run_check(const std::string &model, Product p, long long N)
    {
        Model m = make_model(model);
        const Smoothing sm(env_int("QM_NS_NODES", 8), env_double("QM_NS_TOL", 1e-10),
                           env_int("QM_NS_ADAPTIVE", p != Product::KO) != 0);
        const Level lv(m, spec_of(p), 0);
        const int T = threads();
        std::vector<std::array<Moments, 3>> part(T);
        std::vector<std::thread> pool;
        for (int t = 0; t < T; ++t)
            pool.emplace_back(
                [&, t]
                {
                    Bridger br(lv.times);
                    Grid fine = lv.fine;
                    Work w;
                    w.size(lv.ps.ndates);
                    std::vector<double> point(lv.dim());
                    for (long long i = t; i < N; i += T)
                    {
                        Pcg32 rng(31337, static_cast<uint64_t>(i));
                        for (double &x : point)
                            x = qm::inverse_normal_cdf(uniform01(rng));
                        double y;
                        from_point(lv, br, point.data(), fine, y);
                        const double h = hard(p, m, fine, y, w);
                        part[t][0].add(h);
                        part[t][1].add(conditioned(p, m, fine, nullptr, y, w) - h);
                        part[t][2].add(smoothed(p, m, fine, sm, w) - h);
                    }
                });
        for (auto &th : pool)
            th.join();
        std::array<Moments, 3> tot;
        for (int t = 0; t < T; ++t)
            for (int k = 0; k < 3; ++k)
                tot[k].merge(part[t][k]);
        std::printf("Unbiasedness, %s, %s, level 0, %lld i.i.d. paths: hard %.6f +- %.6f\n", model.c_str(),
                    product_name(p), N, tot[0].mean(), std::sqrt(tot[0].var() / N));
        std::printf("  conditioned - hard %+.6f +- %.6f   smoothed - hard %+.6f +- %.6f\n", tot[1].mean(),
                    std::sqrt(tot[1].var() / N), tot[2].mean(), std::sqrt(tot[2].var() / N));
        return 0;
    }

    // ----------------------------------------------------------------- delta
    int run_delta(const std::string &model, Product p, long long N)
    {
        Model m = make_model(model);
        const Smoothing sm(env_int("QM_NS_NODES", 8), env_double("QM_NS_TOL", 1e-10), env_int("QM_NS_ADAPTIVE", p != Product::KO) != 0);
        const double eps = 1e-4;
        const Level lv(m, spec_of(p), 0);
        const int T = threads();
        std::vector<std::array<Moments, kEst>> part(T);
        std::vector<std::array<double, kEst>> biggest(T);
        std::vector<std::thread> pool;
        for (int t = 0; t < T; ++t)
            pool.emplace_back(
                [&, t]
                {
                    Bridger br(lv.times);
                    Grid fine = lv.fine;
                    Work w;
                    w.size(lv.ps.ndates);
                    std::vector<double> point(lv.dim());
                    for (long long i = t; i < N; i += T)
                    {
                        Pcg32 rng(4242, static_cast<uint64_t>(i));
                        for (double &x : point)
                            x = qm::inverse_normal_cdf(uniform01(rng));
                        double y;
                        from_point(lv, br, point.data(), fine, y);
                        for (int e = 0; e < kEst; ++e)
                        {
                            const auto price = [&](double bump)
                            {
                                if (e == 0)
                                    return hard(p, m, fine, y, w, bump);
                                if (e == 1)
                                    return conditioned(p, m, fine, nullptr, y, w, bump);
                                return smoothed(p, m, fine, sm, w, bump);
                            };
                            const double d = (price(1.0 + eps) - price(1.0 - eps)) / (2.0 * eps * m.s0);
                            part[t][e].add(d);
                            biggest[t][e] = std::max(biggest[t][e], d * d);
                        }
                    }
                });
        for (auto &th : pool)
            th.join();
        std::printf("Delta by a common-random-number bump of S0 (%.0e relative), %s, %s, level 0 (%d steps), %lld paths\n",
                    eps, model.c_str(), product_name(p), lv.fine.n, N);
        for (int e = 0; e < kEst; ++e)
        {
            Moments tot;
            double big = 0;
            for (int t = 0; t < T; ++t)
                tot.merge(part[t][e]), big = std::max(big, biggest[t][e]);
            std::printf("  %-30s delta %.5f +- %.5f   variance %.4e   kurtosis %.1f   largest d^2 / sum d^2 %.3f\n",
                        kNames[e], tot.mean(), std::sqrt(tot.var() / N), tot.var(), tot.kurt(), big / tot.s2);
        }
        return 0;
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string exp = argc > 1 ? argv[1] : "mlmc";
    const auto arg = [&](int i, const char *fallback)
    { return std::string(argc > i ? argv[i] : fallback); };
    if (exp == "mlmc")
        return run_mlmc(product_of(arg(2, "ko")), arg(3, "euler") == "before", std::atoll(arg(4, "20000").c_str()),
                        std::atoi(arg(5, "4").c_str()));
    if (exp == "rqmc")
        return run_rqmc(arg(2, "lv"), product_of(arg(3, "ko")), std::atoi(arg(4, "0").c_str()),
                        std::atoi(arg(5, "12").c_str()));
    if (exp == "mlqmc")
        return run_mlqmc(product_of(arg(2, "ko")), arg(3, "euler") == "before", std::atoi(arg(4, "12").c_str()),
                         std::atoi(arg(5, "4").c_str()));
    if (exp == "bias")
        return run_bias(product_of(arg(2, "ko")), std::atoll(arg(3, "20000").c_str()));
    if (exp == "check")
        return run_check(arg(2, "heston"), product_of(arg(3, "phoenix")), std::atoll(arg(4, "200000").c_str()));
    if (exp == "delta")
        return run_delta(arg(2, "heston"), product_of(arg(3, "ko")), std::atoll(arg(4, "100000").c_str()));
    std::fprintf(stderr, "unknown experiment %s\n", exp.c_str());
    return 1;
}
