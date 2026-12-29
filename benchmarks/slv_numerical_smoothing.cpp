// Issue #747, SLV: numerical smoothing along the spot's own Brownian motion
// W_perp under Heston times a leverage L(S, t), on SPY's frozen market, for
// the price, the delta and the gamma of a digital, a daily up-and-out call and
// a daily double no-touch. The prototype; its adjoint is in the library since
// (engines/mc/line_preintegration.hpp, mode `library`).
//
//     qm_slv_numerical_smoothing <mode> <fixture> [key=value...]
//
// modes:
//   check   the path code against SLVSimModel::generate_path; the roots'
//           derivatives against bumps of the roots; the roots against a scan
//   price   Sobol RQMC: price, error, microseconds a path, variance x time
//   delta   the same for the delta per 1 % of the spot, against the thresholds
//           smoothed over a width (the site's greeks run); and the smoothed
//           delta against a bump of the smoothed price
//   gamma   the +-1 % bump of each delta
//   library the library's own runs of the same products (simulate,
//           simulate_aad on the smoothed thresholds), values and times; with
//           reps <= 16, that many seeds of the adjoint, the smoothed
//           thresholds against ScriptSettings::preintegration
//   tune    nodes and root tolerance
//   program the generated kernels' program (scripting/ir_preintegration.hpp),
//           run on the CPU, less the tape's risks on the same paths: `reps`
//           seeds of `paths` paths
//   gpu     that program on one card: the greeks run's delta, its error over
//           `reps` seeds of `paths` paths and its time, against the
//           thresholds smoothed over the site's width
//   bump    the delta with no smoothing and no preintegration: central
//           differences of the hard price, +-1 % and +-0.5 % of the spot, on
//           common draws (Euler, `reps` seeds of `paths` Sobol points)
// keys: paths [4096] (points a replicate) reps [64] seed [1] tol [1e-6]
// nodes [4] audit [1] particles [50000] cache [file of the leverage] only [one
// product: digital, up-and-out, no-touch]
//
// The scheme is the library's Euler step (mc::slv_step, the leverage corrected
// for the step's covariance, #672), one step at most 1/504, the two gaussians
// of a step read as W_perp's and W_v's:
//
//   z_spot = rho z_v + rho_perp z_perp,  z_indep = rho_perp z_v - rho z_perp.
//
// Given the W_v's, the variance path is fixed; z_perp = z_B + y d with
// d_k = sqrt(dt_k / T), y ~ N(0, 1), and
//
//   F_k = 1 + S dL/dS (g + rho_perp a z_perp - 2 L b),  a = sqrt(v+ dt),
//   b = v+ dt / 2,  g = rho a z_v,
//   dx/dx0 <- F dx/dx0,   dx/dy <- F dx/dy + L rho_perp a d.
//
// Price, given (z_B, W_v): the payoff integrated over y between its roots, as
// engines/mc/numerical_smoothing.hpp. Delta, by Leibniz: a barrier's root y*
// moves by -(dx/dx0) / (dx/dy) at the date that knocks out, times the density
// and the payoff's jump, plus the integral of the pathwise derivative.

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/brownian_bridge.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/sobol.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace quantModeling;
using aad::Number;

namespace
{
    const char *const kStart = "2026-12-04";
    std::map<std::string, std::string> kv{{"paths", "4096"}, {"reps", "64"}, {"seed", "1"}, {"tol", "1e-6"}, {"nodes", "4"}, {"audit", "1"}, {"particles", "50000"}, {"cache", ""}, {"only", ""}};
    int integer(const char *k)
    {
        return std::stoi(kv[k]);
    }
    double seconds(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    // ── the products ───────────────────────────────────────────────────────

    struct Product
    {
        std::string name;
        double up = 0, dn = 0;    ///< daily knock-outs, 0: none
        double strike = 0;        ///< the digital's or the call's
        bool digital = false;     ///< 100 above the strike, else 0
        std::vector<double> eps;  ///< smoothing widths, fractions of the spot
        std::string today, fuzzy; ///< scripts: conditioned; digital's ramp
    };
    std::string number(double x)
    {
        char b[40];
        std::snprintf(b, sizeof b, "%.17g", x);
        return b;
    }
    std::vector<Product> products(double s0)
    {
        const std::string k = number(s0), hi = number(1.3 * s0), l = number(0.85 * s0), h = number(1.15 * s0);
        const std::string uo = "    knockOutAbove(" + hi + ")\n";
        const std::string dnt = "    knockOutBelow(" + l + ")\n    knockOutAbove(" + h + ")\n";
        std::vector<Product> out;
        out.push_back({"digital", 0, 0, s0, true, {0.03}, "2027-12-06\n    pays 100 * lastStepDigital(" + k + ")\n", "2027-12-06\n    pays 100 * smooth(spot() - " + k + ", EPS)\n"});
        out.push_back({"up-and-out", 1.3 * s0, 0, s0, false, {0.01}, "schedule(2026-12-07, 2027-12-03, 1D, US, F)\n" + uo + "2027-12-06\n" + uo + "    pays max(spot() - " + k + ", 0)\n", ""});
        out.push_back({"no-touch", 1.15 * s0, 0.85 * s0, 0, false, {0.01, 0.005}, "schedule(2026-12-07, 2027-06-03, 1D, US, F)\n" + dnt + "2027-06-04\n" + dnt + "    pays 100\n", ""});
        return out;
    }
    template <class T>
    ScriptedProduct<T> script(const Product &p, double eps) ///< 0: today's writing
    {
        const ValuationContext ctx{Date::from_iso(kStart)};
        ScriptSettings s;
        s.preintegration = eps == 0;
        std::string text = p.today;
        if (eps > 0)
        {
            s.fuzzy = s.knock_outs_as_thresholds = true;
            s.default_eps = eps;
            if (p.digital)
                text = p.fuzzy, text.replace(text.find("EPS"), 3, number(eps));
        }
        return ScriptedProduct<T>(text, ctx, s);
    }

    // ── the path ───────────────────────────────────────────────────────────

    struct Step
    {
        double t, dt, sdt, mu; ///< mu: the step's drift (r - q) dt
        int col;               ///< the leverage's time column
        bool event;
    };
    constexpr double kMaxY = 8.0; ///< a mass of 1e-15 beyond
    double cdf(double x)
    {
        return 0.5 * std::erfc(-x * 0.70710678118654752440);
    }
    double pdf(double x)
    {
        return 0.39894228040143267794 * std::exp(-0.5 * x * x);
    }

    struct Value
    {
        double price = 0, delta = 0; ///< delta: dP / d ln S0
    };

    class Rig
    {
      public:
        const Product &p;
        SLVSimModel<Real> model;
        std::vector<Step> steps;
        mc::HestonParamsT<double> h;
        std::vector<double> K, lev; ///< lev[col * nK + i]
        int nK;
        double x0, df, rho_perp;
        std::vector<double> d; ///< W_perp's direction
        // the draws, and the variance path they make
        std::vector<double> zp, zv, zb, a, b, g, e;
        double y0 = 0;
        // the last walk
        double x_end = 0, tx_end = 0;
        long long walks = 0, tangents = 0, samples = 0, mismatches = 0;
        double tol = 1e-6;
        int nodes = 4;
        double audit = 1.0;

        Rig(const Product &product, const SLVSimModel<Real> &m)
            : p(product), model(m)
        {
            const ScriptedProduct<Real> s = script<Real>(p, 0.0);
            model.init(s.timeline(), hard(s.defline()));
            DeviceModel dm;
            if (!model.describe_device(dm))
                throw std::runtime_error("no device description");
            h = dm.heston;
            K = dm.K, nK = static_cast<int>(K.size());
            const int nT = static_cast<int>(dm.T_grid.size());
            for (int j = 0; j < nT; ++j)
                for (int i = 0; i < nK; ++i)
                    lev.push_back(dm.grid[static_cast<std::size_t>(i * nT + j)]);
            double prev = 0;
            const double T = dm.t.back();
            for (std::size_t k = 0; k < dm.t.size(); ++k)
            {
                Step st;
                st.t = dm.t[k], st.dt = st.t - prev, st.sdt = std::sqrt(st.dt);
                st.mu = ((dm.step_carry.empty() ? 0.0 : dm.step_carry[k]) + dm.r - dm.q) * st.dt;
                const double tc = std::clamp(st.t, dm.T_grid.front(), dm.T_grid.back());
                const int j = mc::lower_index(dm.T_grid.data(), nT, tc);
                st.col = (j > 0 ? j - 1 : 0) * nK;
                st.event = dm.event[k] >= 0;
                steps.push_back(st);
                d.push_back(std::sqrt(st.dt / T));
                prev = st.t;
            }
            x0 = std::log(dm.s0[0]);
            rho_perp = std::sqrt(1.0 - h.rho * h.rho);
            const std::size_t n = steps.size();
            for (auto *v : {&zp, &zv, &zb, &a, &b, &g, &e})
                v->assign(n, 0.0);
            df = dm.curve ? dm.curve->discount(T) : std::exp(-dm.r * T);
        }
        static std::vector<SampleDef> hard(std::vector<SampleDef> def)
        {
            for (SampleDef &s : def)
                s.monitors.clear();
            return def;
        }
        std::size_t n() const { return steps.size(); }

        /// z: (z_perp, z_v) a step, in time order.
        void set_draws(const double *z)
        {
            y0 = 0;
            for (std::size_t k = 0; k < n(); ++k)
                zp[k] = z[2 * k], zv[k] = z[2 * k + 1], y0 += d[k] * zp[k];
            double v = h.v0;
            for (std::size_t k = 0; k < n(); ++k)
            {
                zb[k] = zp[k] - y0 * d[k];
                const Step &s = steps[k];
                const double vp = std::max(v, mc::variance_floor()), sq = std::sqrt(vp);
                a[k] = sq * s.sdt, b[k] = 0.5 * vp * s.dt, g[k] = h.rho * a[k] * zv[k];
                e[k] = covariance(v, s.dt);
                v = v + h.kappa * (h.theta - vp) * s.dt + h.xi * sq * (s.sdt * zv[k]); // the library's operations
            }
        }
        /// slv_corrected_leverage's e over the leverage's slope times S.
        double covariance(double v, double dt) const
        {
            const double vq = std::max(v, 0.0), m = h.theta + (vq - h.theta) * std::exp(-h.kappa * dt);
            const double vbar = std::max(0.5 * (vq + m), 1e-14);
            return 2.0 * h.rho * h.xi * (0.5 * vq * dt + h.kappa * (h.theta - vq) * (dt * dt / 6.0)) / vbar;
        }
        /// The step's leverage and S dL/dS inside the cell.
        double leverage(const Step &s, double x, double cov, int &hint, double *slope) const
        {
            const double S = std::exp(x);
            const double Sc = std::clamp(S, K.front(), K.back());
            int i1 = std::min(mc::lower_index_from(K.data(), nK, Sc, hint), nK - 1);
            if (i1 == 0)
                i1 = 1;
            const double *c = lev.data() + s.col + i1;
            double raw = (c[0] - c[-1]) / (K[i1] - K[i1 - 1]);
            const double l = c[-1] + (Sc - K[i1 - 1]) * raw, L = std::max(l, 1e-4);
            if (Sc != S || !(l > 1e-4))
                raw = 0.0;
            const double sS = raw * S, one = 1.0 + sS * cov;
            const double root = std::sqrt(std::max(one, 1e-4));
            if (slope)
                *slope = sS * root + (one > 1e-4 ? L * 0.5 * sS * cov / root : 0.0);
            return L * root;
        }

        /// The path at y from ln S0 = x: at(ln S, dx/dx0, dx/dy) at each
        /// event until it returns false.
        template <bool Ty, bool Tx, class At>
        void walk(double x, double y, At &&at)
        {
            double tx = 1.0, ty = 0.0;
            int hint = nK / 2;
            const double *zz = zb.data();
            for (std::size_t k = 0; k < n(); ++k)
            {
                const Step &s = steps[k];
                const double shock = g[k] + rho_perp * a[k] * (zz[k] + y * d[k]);
                double sl = 0.0;
                const double L = leverage(s, x, e[k], hint, Ty || Tx ? &sl : nullptr);
                if constexpr (Ty || Tx)
                {
                    const double F = 1.0 + sl * (shock - 2.0 * L * b[k]);
                    if constexpr (Tx)
                        tx *= F;
                    if constexpr (Ty)
                        ty = ty * F + L * rho_perp * a[k] * d[k];
                }
                x += s.mu - L * L * b[k] + L * shock;
                if (s.event && !at(x, tx, ty))
                    break;
            }
            x_end = x, tx_end = tx;
            (Ty || Tx ? tangents : walks) += 1;
        }

        // ── the estimators ─────────────────────────────────────────────────

        double payoff(double x) const
        {
            if (p.digital)
                return x > std::log(p.strike) ? 100.0 : 0.0;
            return p.strike > 0 ? std::max(std::exp(x) - p.strike, 0.0) : 100.0;
        }
        Value hard_at(double x, double y)
        {
            const double up = p.up > 0 ? std::log(p.up) : 1e300, dn = p.dn > 0 ? std::log(p.dn) : -1e300;
            bool alive = true;
            walk<false, false>(x, y, [&](double xx, double, double)
                               { return alive = alive && xx < up && xx > dn; });
            return {alive ? payoff(x_end) : 0.0, 0.0};
        }

        /// The site's greeks run: each threshold a ramp of half-width eps.
        template <bool Greek>
        Value fuzzy(double x, double eps)
        {
            double alive = 1.0, dalive = 0.0;
            const auto ramp = [&](double u, double du)
            {
                const double w = std::clamp(u, 0.0, 1.0);
                dalive = dalive * w + alive * (w == u ? du : 0.0), alive *= w;
            };
            walk<false, Greek>(x, y0, [&](double xx, double tx, double)
                               {
                                   if (p.up <= 0 && p.dn <= 0)
                                       return true;
                                   const double S = std::exp(xx);
                                   if (p.up > 0)
                                       ramp((p.up - S + eps) / (2 * eps), -S * tx / (2 * eps));
                                   if (p.dn > 0)
                                       ramp((S - p.dn + eps) / (2 * eps), S * tx / (2 * eps));
                                   return alive > 0.0 || dalive != 0.0; });
            const double S = std::exp(x_end);
            double f = 100.0, df_ = 0.0;
            if (p.digital)
            {
                const double u = (S - p.strike + eps) / (2 * eps), w = std::clamp(u, 0.0, 1.0);
                f = 100.0 * w, df_ = w == u ? 100.0 * S * tx_end / (2 * eps) : 0.0;
            }
            else if (p.strike > 0)
                f = std::max(S - p.strike, 0.0), df_ = S > p.strike ? S * tx_end : 0.0;
            return {alive * f, alive * df_ + dalive * f};
        }

        /// Today's price run: knock-outs and the digital's last step
        /// conditioned; Euler, or QE as the site.
        double conditioned(bool qe)
        {
            double S = std::exp(x0), v = h.v0, weight = 1.0;
            mc::KnockOutCorridor c;
            c.slot = 0;
            if (p.up > 0)
                c.hi = p.up;
            if (p.dn > 0)
                c.lo = p.dn;
            int hint = nK / 2;
            for (std::size_t k = 0; k < n(); ++k)
            {
                const Step &s = steps[k];
                const double x = std::log(S), L = leverage(s, x, covariance(v, s.dt), hint, nullptr);
                double mean, sd, z, vp = std::max(v, mc::variance_floor());
                if (qe)
                    mc::qe_variance_step(h, L, s.mu / s.dt, 0.0, v, s.dt, zv[k], mean, sd), z = zp[k];
                else
                    mean = s.mu - 0.5 * L * L * vp * s.dt, sd = L * std::sqrt(vp) * s.sdt, z = h.rho * zv[k] + rho_perp * zp[k];
                if (p.digital && k + 1 == n())
                    return 100.0 * cdf((x + mean - std::log(p.strike)) / sd);
                if (s.event && !p.digital)
                {
                    weight *= mc::condition_on_survival(c, x, mean, sd, z);
                    if (weight == 0.0)
                        return 0.0;
                }
                S *= std::exp(mean + sd * z);
                if (!qe)
                {
                    const double zi = rho_perp * zv[k] - h.rho * zp[k];
                    v += h.kappa * (h.theta - vp) * s.dt + h.xi * std::sqrt(vp) * s.sdt * (h.rho * z + rho_perp * zi);
                }
            }
            return weight * payoff(std::log(S));
        }

        struct Root
        {
            double y = 0, move = 0; ///< dy / dx0
            double x_end = 0;       ///< ln S(T) there
            bool in = false;        ///< inside (-kMaxY, kMaxY)
        };
        /// side: 1 the upper barriers, -1 the lower ones, 0 the strike.
        Root root(double x, int side, double guess)
        {
            const double level = std::log(side > 0 ? p.up : side < 0 ? p.dn
                                                                     : p.strike);
            Root r;
            double lo = -kMaxY, hi = kMaxY, y = std::clamp(guess, lo, hi);
            bool lo_tried = false, hi_tried = false;
            for (int it = 0; it < 60; ++it)
            {
                double worst = -1e300, tx = 0, ty = 0;
                const double sign = side < 0 ? -1.0 : 1.0;
                walk<true, true>(x, y, [&](double xx, double a_, double b_)
                                 {
                                     const double v = sign * (xx - level);
                                     if (side == 0 || v > worst)
                                         worst = v, tx = a_, ty = b_;
                                     return true; });
                const double v = sign * worst; // increasing in y
                if (v < 0 && y >= kMaxY)
                {
                    r.y = kMaxY;
                    return r;
                }
                if (v > 0 && y <= -kMaxY)
                {
                    r.y = -kMaxY;
                    return r;
                }
                if (v < 0)
                    lo = y, lo_tried = true;
                else
                    hi = y, hi_tried = true;
                const double newton = ty > 0 ? y - v / ty : (v < 0 ? kMaxY : -kMaxY);
                if ((ty > 0 && std::fabs(newton - y) < tol) || hi - lo < 1e-10)
                {
                    r = {ty > 0 ? newton : y, -tx / ty, x_end, true};
                    return r;
                }
                if (newton > lo && newton < hi)
                    y = newton;
                else if (newton >= hi && !hi_tried)
                    y = hi;
                else if (newton <= lo && !lo_tried)
                    y = lo;
                else
                    y = 0.5 * (lo + hi);
            }
            r = {y, 0, x_end, false};
            return r;
        }

        std::vector<double> gx, gw, gb;
        void rule()
        {
            if (static_cast<int>(gx.size()) == nodes)
                return;
            gx.resize(static_cast<std::size_t>(nodes)), gw = gx;
            gauss_legendre_rule(nodes, gx.data(), gw.data());
            gb.assign(gx.size(), 1.0);
            for (std::size_t i = 0; i < gx.size(); ++i)
                for (std::size_t j = 0; j < gx.size(); ++j)
                    if (i != j)
                        gb[i] /= gx[i] - gx[j];
        }

        /// The smoothed sample and its derivative.
        template <bool Greek>
        Value smoothed(double x)
        {
            rule();
            ++samples;
            // Newton's first steps, off the path at y = 0.
            double up = kMaxY, dn = -kMaxY, at_k = 0;
            const double lu = p.up > 0 ? std::log(p.up) : 0, ld = p.dn > 0 ? std::log(p.dn) : 0;
            double x_last = 0, ty_last = 1;
            walk<true, false>(x, 0.0, [&](double xx, double, double ty)
                              {
                                  if (p.up > 0)
                                      up = std::min(up, (lu - xx) / ty);
                                  if (p.dn > 0)
                                      dn = std::max(dn, (ld - xx) / ty);
                                  x_last = xx, ty_last = ty;
                                  return true; });
            Value out;
            Root hi{kMaxY, 0, 0, false}, lo{-kMaxY, 0, 0, false};
            if (p.up > 0)
                hi = root(x, 1, up);
            if (p.dn > 0 && hi.y > -kMaxY)
                lo = root(x, -1, dn);
            if (p.strike > 0 && hi.y > -kMaxY)
            {
                at_k = (std::log(p.strike) - x_last) / ty_last;
                lo = root(x, 0, at_k);
            }
            const bool alive = hi.y > lo.y;
            if (!p.digital && p.strike > 0) // the call: a corner at the strike
            {
                double q = 0, dq = 0;
                if (alive)
                {
                    const double ua = cdf(lo.y), ub = cdf(hi.y), va = cdf(-hi.y), vb = cdf(-lo.y);
                    const double half = 0.5 * (ub - ua);
                    const bool own = y0 > lo.y && y0 < hi.y;
                    const double u0 = own ? (cdf(y0) - 0.5 * (ua + ub)) / half : 0.0;
                    double num = 0, dnum = 0, den = 0, sum = 0, dsum = 0;
                    for (std::size_t j = 0; j < gx.size(); ++j)
                    {
                        const double u = 0.5 * (ua + ub) + half * gx[j], v = 0.5 * (va + vb) - half * gx[j];
                        const double y = u < 0.5 ? inverse_normal_cdf(u) : -inverse_normal_cdf(v);
                        walk<false, Greek>(x, y, [](double, double, double)
                                           { return true; });
                        const double S = std::exp(x_end), f = S - p.strike, df_ = S * tx_end;
                        sum += gw[j] * f, dsum += gw[j] * df_;
                        const double c = gb[j] / (u0 - gx[j]);
                        num += c * f, dnum += c * df_, den += c;
                    }
                    out.price = half * sum, out.delta = half * dsum;
                    if (own)
                        q = num / den, dq = dnum / den;
                    if (hi.in)
                        out.delta += pdf(hi.y) * hi.move * (std::exp(hi.x_end) - p.strike);
                }
                // the hard payoff at the path's own y, less the polynomial
                bool live = true;
                walk<false, Greek>(x, y0, [&](double xx, double, double)
                                   { return live = live && xx < lu; });
                const double S = std::exp(x_end);
                live = live && S > p.strike;
                mismatches += live != (alive && y0 > lo.y && y0 < hi.y);
                out.price += (live ? S - p.strike : 0.0) - q;
                out.delta += (live ? S * tx_end : 0.0) - dq;
                return out;
            }
            if (alive)
            {
                out.price = 100.0 * (p.digital ? cdf(-lo.y) : hi.y < 0 ? cdf(hi.y) - cdf(lo.y)
                                                                       : cdf(-lo.y) - cdf(-hi.y));
                if (hi.in)
                    out.delta += 100.0 * pdf(hi.y) * hi.move;
                if (lo.in)
                    out.delta -= 100.0 * pdf(lo.y) * lo.move;
            }
            // 0 unless a root was missed: one path in 1 / audit, scaled.
            if (audit >= 1.0 || std::fmod(std::fabs(zv[0]) * 7919.0, 1.0) < audit)
            {
                const double correction = hard_at(x, y0).price - (alive && y0 > lo.y && y0 < hi.y ? 100.0 : 0.0);
                mismatches += correction != 0.0;
                out.price += correction / std::min(audit, 1.0);
            }
            return out;
        }
    };

    // ── runs ───────────────────────────────────────────────────────────────

    /// Replicate means of several estimators on the same scrambled Sobol
    /// points, W_perp and W_v bridged; `us`: microseconds a path, the draws
    /// and the variance path (`us_draws`) apart.
    struct Runs
    {
        std::vector<std::vector<Value>> mean; ///< [estimator][replicate]
        std::vector<double> us;
        double us_draws = 0;
    };
    using Estimator = std::function<Value(Rig &)>;
    Runs run(Rig &rig, const std::vector<Estimator> &est)
    {
        const int reps = integer("reps"), paths = integer("paths");
        Runs out;
        out.mean.assign(est.size(), std::vector<Value>(static_cast<std::size_t>(reps)));
        out.us.assign(est.size(), 0.0);
        const std::size_t dim = 2 * rig.n();
        const BrownianLayout layout = rig.model.brownian_layout();
        BridgedGaussians bridge(layout.times, 2, 2);
        const int block = 64;
        std::vector<double> point(dim), z(dim * block);
        for (int r = 0; r < reps; ++r)
        {
            SobolSequence sobol(static_cast<int>(dim), (static_cast<std::uint64_t>(integer("seed")) << 32) | static_cast<std::uint64_t>(r));
            std::vector<Value> sum(est.size());
            for (int first = 0; first < paths; first += block)
            {
                auto t0 = std::chrono::steady_clock::now();
                for (int i = 0; i < block; ++i)
                {
                    sobol.next_gaussian(point);
                    bridge.map(point, std::span<double>(z.data() + dim * static_cast<std::size_t>(i), dim));
                }
                for (int i = 0; i < block; ++i)
                    rig.set_draws(z.data() + dim * static_cast<std::size_t>(i));
                const double draws = seconds(t0);
                out.us_draws += draws;
                for (std::size_t m = 0; m < est.size(); ++m)
                {
                    t0 = std::chrono::steady_clock::now();
                    for (int i = 0; i < block; ++i)
                    {
                        rig.set_draws(z.data() + dim * static_cast<std::size_t>(i));
                        const Value v = est[m](rig);
                        sum[m].price += v.price, sum[m].delta += v.delta;
                    }
                    out.us[m] += seconds(t0);
                }
            }
            for (std::size_t m = 0; m < est.size(); ++m)
                out.mean[m][static_cast<std::size_t>(r)] = {rig.df * sum[m].price / paths, rig.df * sum[m].delta / paths};
        }
        const double total = static_cast<double>(reps) * paths;
        out.us_draws *= 1e6 / total;
        for (double &u : out.us)
            u *= 1e6 / total;
        return out;
    }
    struct Stat
    {
        double mean = 0, var = 0, se = 0;
    };
    template <class F>
    Stat stat(std::size_t n, F &&f)
    {
        Stat s;
        for (std::size_t i = 0; i < n; ++i)
            s.mean += f(i) / static_cast<double>(n);
        for (std::size_t i = 0; i < n; ++i)
            s.var += (f(i) - s.mean) * (f(i) - s.mean) / static_cast<double>(n - 1);
        s.se = std::sqrt(s.var / static_cast<double>(n));
        return s;
    }

    /// Rows against the reference `ref` (an estimator's index). `site`: one
    /// run's error at the site's 65,536 points (16 replicates of 4,096).
    template <class F>
    void table(const Rig &rig, const Runs &r, const std::vector<std::string> &names, std::size_t base, std::size_t ref, F &&f)
    {
        const std::size_t n = r.mean[0].size();
        const auto us = [&](std::size_t m)
        { return r.us_draws + r.us[m]; };
        const double vt = stat(n, [&](std::size_t i)
                               { return f(r.mean[base][i]); })
                              .var *
                          us(base);
        std::printf("%-11s %-24s %11s %9s %9s %18s %8s %9s %9s\n", rig.p.name.c_str(), "", "value", "se", "run se", "less the reference",
                    "us", "var gain", "var*time");
        for (std::size_t m = 0; m < names.size(); ++m)
        {
            const Stat s = stat(n, [&](std::size_t i)
                                { return f(r.mean[m][i]); });
            const Stat gap = stat(n, [&](std::size_t i)
                                  { return f(r.mean[m][i]) - f(r.mean[ref][i]); });
            const double run_se = std::sqrt(s.var * integer("paths") / 65536.0);
            std::printf("            %-24s %11.5f %9.5f %9.5f %9.5f+-%7.5f %8.1f %9.2f %9.2f\n", names[m].c_str(), s.mean, s.se, run_se,
                        gap.mean, gap.se, us(m), stat(n, [&](std::size_t i)
                                                      { return f(r.mean[base][i]); })
                                                         .var /
                                                     s.var,
                        vt / (s.var * us(m)));
        }
    }

    double per_percent(const Value &v)
    {
        return 0.01 * v.delta;
    }

    void price(Rig &rig)
    {
        const Runs r = run(rig, {[](Rig &g)
                                 { return Value{g.conditioned(true)}; },
                                 [](Rig &g)
                                 { return Value{g.conditioned(false)}; },
                                 [](Rig &g)
                                 { return g.hard_at(g.x0, g.y0); },
                                 [](Rig &g)
                                 { return g.smoothed<false>(g.x0); }});
        table(rig, r, {"today, QE", "today, Euler", "hard, Euler", "smoothed, Euler"}, 1, 3, [](const Value &v)
              { return v.price; });
        std::printf("            draws and variance path %.1f us, walks a sample %.1f + %.1f with tangents, missed %lld of %lld\n", r.us_draws,
                    static_cast<double>(rig.walks) / rig.samples, static_cast<double>(rig.tangents) / rig.samples, rig.mismatches,
                    rig.samples);
    }

    void delta(Rig &rig)
    {
        std::vector<Estimator> est;
        std::vector<std::string> names;
        for (const double w : rig.p.eps)
        {
            est.push_back([w](Rig &g)
                          { return g.fuzzy<true>(g.x0, w * std::exp(g.x0)); });
            names.push_back("width " + number(w).substr(0, 5));
        }
        const std::size_t ref = est.size();
        est.push_back([](Rig &g)
                      { return g.smoothed<true>(g.x0); });
        names.push_back("smoothed");
        for (const double bump : {0.01, 0.0025, 0.001}) // of the smoothed price, common draws
        {
            est.push_back([bump](Rig &g)
                          {
                              const double u = g.smoothed<false>(g.x0 + bump).price, l = g.smoothed<false>(g.x0 - bump).price;
                              return Value{0.0, (u - l) / (2 * bump)}; });
            names.push_back("bump " + number(bump).substr(0, 6) + " of its price");
        }
        const Runs r = run(rig, est);
        table(rig, r, names, 0, ref, per_percent);
    }

    /// Gamma for a 1 % move: d (S0 / 100 dP/dS) scaled, Gamma S0^2 / 10^4.
    void gamma(Rig &rig)
    {
        const auto bumped = [](auto &&delta_at)
        {
            return [delta_at](Rig &g)
            {
                const double up = std::log(1.01), dn = std::log(0.99);
                const double u = delta_at(g, g.x0 + up) / 1.01, l = delta_at(g, g.x0 + dn) / 0.99; // S0 dP/dS
                return Value{0.0, 0.01 * (u - l) / 0.02};
            };
        };
        std::vector<Estimator> est;
        std::vector<std::string> names;
        for (const double w : rig.p.eps)
        {
            est.push_back(bumped([w](Rig &g, double x)
                                 { return g.fuzzy<true>(x, w * std::exp(g.x0)).delta; }));
            names.push_back("width " + number(w).substr(0, 5));
        }
        est.push_back(bumped([](Rig &g, double x)
                             { return g.smoothed<true>(x).delta; }));
        names.push_back("smoothed");
        const Runs r = run(rig, est);
        table(rig, r, names, 0, est.size() - 1, per_percent);
    }

    void check(Rig &rig)
    {
        const std::size_t dim = 2 * rig.n();
        std::vector<double> z(dim), lib(dim);
        SobolSequence sobol(static_cast<int>(dim), 99);
        const ScriptedProduct<Real> s = script<Real>(rig.p, 0.0);
        Scenario<Real> path;
        allocate_scenario(path, s.defline(), 1);
        double worst = 0, worst_move = 0, worst_edge = 0;
        long long roots = 0, crossings = 0, extra = 0, scanned = 0, down = 0;
        for (int i = 0; i < 400; ++i)
        {
            sobol.next_gaussian(z);
            for (std::size_t k = 0; k < rig.n(); ++k)
            {
                lib[2 * k] = rig.h.rho * z[2 * k + 1] + rig.rho_perp * z[2 * k];
                lib[2 * k + 1] = rig.rho_perp * z[2 * k + 1] - rig.h.rho * z[2 * k];
                // W_v's draw as the library adds it up again: its last bit
                // matters, sqrt(v+) near the floor magnifies it by 1e5.
                z[2 * k + 1] = rig.h.rho * lib[2 * k] + rig.rho_perp * lib[2 * k + 1];
            }
            rig.set_draws(z.data());
            rig.model.generate_path(lib, path);
            std::size_t ev = 0;
            rig.walk<false, false>(rig.x0, rig.y0, [&](double x, double, double)
                                   {
                                       worst = std::max(worst, std::fabs(std::exp(x) / path[ev++].spots[0] - 1.0));
                                       return true; });
            // the roots against a scan of y, and how often a path goes down in y
            const int side[2] = {rig.p.up > 0 ? 1 : 0, rig.p.dn > 0 ? -1 : 0};
            for (int j = 0; j < (rig.p.dn > 0 ? 2 : 1); ++j)
            {
                const auto r = rig.root(rig.x0, side[j], 0.0);
                if (!r.in || std::fabs(r.y) > 4)
                    continue;
                ++roots;
                const double h = 1e-7;
                const double fd = (rig.root(rig.x0 + h, side[j], r.y).y - rig.root(rig.x0 - h, side[j], r.y).y) / (2 * h);
                const double err = std::fabs(fd / r.move - 1.0);
                worst_move = std::max(worst_move, err);
                worst_edge += err > 1e-3; // a leverage node between the two
                const double level = std::log(side[j] > 0 ? rig.p.up : side[j] < 0 ? rig.p.dn
                                                                                   : rig.p.strike);
                bool before = false;
                double prev = -1e300;
                for (int m = 0; m <= 800; ++m)
                {
                    double w = -1e300;
                    const double sign = side[j] < 0 ? -1.0 : 1.0;
                    rig.walk<false, false>(rig.x0, -4.0 + 0.01 * m, [&](double x, double, double)
                                           {
                                               w = side[j] == 0 ? sign * (x - level) : std::max(w, sign * (x - level));
                                               return true; });
                    const double v = sign * w;
                    down += m > 0 && v < prev, ++scanned;
                    if (m > 0 && (v > 0) != before)
                        ++crossings;
                    before = v > 0, prev = v;
                }
            }
        }
        extra = crossings - roots;
        std::printf("%-11s steps %zu; worst relative gap to generate_path's spots %.1e; %lld roots: dy*/dx0 against a bump of the root, worst "
                    "%.1e, above 1e-3 on %.0f;\n            sign changes in a scan of 800 y's: %lld more than roots; the function goes down on "
                    "%lld of %lld scan steps\n",
                    rig.p.name.c_str(), rig.n(), worst, roots, worst_move, worst_edge, extra, down, scanned);
    }

    void tune(Rig &rig)
    {
        std::vector<Estimator> est;
        std::vector<std::string> names;
        const bool call = rig.p.strike > 0 && !rig.p.digital;
        for (const auto &[tol, nodes, audit] : std::vector<std::tuple<double, int, double>>{{1e-9, 8, 1}, {1e-6, 8, 1}, {1e-3, 8, 1}, {1e-2, 8, 1}, {1e-3, 4, 1}, {1e-3, 2, 1}, {1e-3, 1, 1}, {1e-3, 1, 0.125}})
        {
            if (!call && nodes < 8 && audit == 1)
                continue;
            if (call && audit < 1)
                continue;
            est.push_back([tol = tol, nodes = nodes, audit = audit](Rig &g)
                          {
                              g.tol = tol, g.nodes = nodes, g.audit = audit;
                              return g.smoothed<true>(g.x0); });
            char b[60];
            std::snprintf(b, sizeof b, "tol %.0e nodes %d a %.2f", tol, nodes, audit);
            names.push_back(b);
        }
        const Runs r = run(rig, est);
        std::printf("price\n");
        table(rig, r, names, 0, 0, [](const Value &v)
              { return v.price; });
        std::printf("delta\n");
        table(rig, r, names, 0, 0, per_percent);
    }

    void library(const Product &p, const SLVSimModel<Real> &m, const SLVSimModel<Number> &mn, double s0)
    {
        for (const bool qe : {true, false})
        {
            SLVSimModel<Real> model = m;
            model.set_variance_scheme(qe ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
            PricingSettings ps;
            ps.mc_paths = 65536, ps.mc_seed = integer("seed");
            ps.mc_sampler = SamplerKind::Sobol, ps.mc_rng = RngKind::Philox, ps.mc_device = ComputeDevice::Cpu;
            const auto t0 = std::chrono::steady_clock::now();
            const SimulationMCResult r = simulate<Real>(script<Real>(p, 0.0), model, ps);
            std::printf("%-11s simulate, today, %-5s     price %10.5f +- %8.5f   %7.1f us a path\n", p.name.c_str(), qe ? "QE" : "Euler",
                        r.values[0], r.std_errors[0], seconds(t0) * 1e6 / 65536);
        }
        for (const bool gamma : {false, true})
        {
            // The library's adjoint, the site's width against the
            // preintegration (ScriptSettings::preintegration), on the seeds
            // seed .. seed + reps - 1; gamma by the adjoint bumped +-1 %.
            if (integer("reps") > 16)
                break;
            std::vector<double> widths = p.eps;
            widths.push_back(0.0);
            std::vector<std::vector<double>> value(widths.size());
            std::vector<double> var(widths.size(), 0.0), us(widths.size(), 0.0);
            std::string note;
            for (int k = 0; k < integer("reps"); ++k)
                for (std::size_t j = 0; j < widths.size(); ++j)
                {
                    const ScriptedProduct<Number> s = script<Number>(p, widths[j] * s0);
                    const auto t0 = std::chrono::steady_clock::now();
                    std::vector<std::vector<Real>> batches[2];
                    const std::vector<double> at = gamma ? std::vector<double>{1.01, 0.99} : std::vector<double>{1.0};
                    for (std::size_t i = 0; i < at.size(); ++i)
                    {
                        SLVSimModel<Number> model = mn;
                        *model.parameters()[0] = Number(s0 * at[i]);
                        note = simulate_aad(s, model, 65536, static_cast<std::uint64_t>(integer("seed") + k), first_aad_payoff,
                                            RngKind::Philox, SamplerKind::Sobol, &batches[i])
                                   .diagnostics;
                    }
                    us[j] += seconds(t0) * 1e6 / 65536 / integer("reps");
                    const Stat d = stat(batches[0].size(), [&](std::size_t b)
                                        { return gamma ? (batches[0][b][0] - batches[1][b][0]) / 0.02 * 1e-4 * s0
                                                       : 0.01 * s0 * batches[0][b][0]; });
                    value[j].push_back(d.mean), var[j] += d.se * d.se / integer("reps");
                }
            for (std::size_t j = 0; j < widths.size(); ++j)
            {
                const std::size_t n = value[j].size(), ref = widths.size() - 1;
                const Stat v = stat(n, [&](std::size_t i)
                                    { return value[j][i]; }),
                           gap = stat(n, [&](std::size_t i)
                                      { return value[j][i] - value[ref][i]; });
                std::printf("%-11s %s %-14s %10.5f +- %8.5f  a run's error %8.5f  gap %9.5f +- %8.5f  %7.1f us a path  var gain %8.1f  "
                            "var*time %8.1f\n",
                            p.name.c_str(), gamma ? "gamma" : "delta", widths[j] > 0 ? ("width " + number(widths[j]).substr(0, 5)).c_str() : "preintegrated",
                            v.mean, v.se, std::sqrt(var[j]), gap.mean, gap.se, us[j], var[0] / var[j], var[0] * us[0] / (var[j] * us[j]));
            }
            std::printf("            [%s]\n", note.c_str());
        }
        if (integer("reps") <= 16)
            return;
        for (const double w : p.eps)
        {
            SLVSimModel<Number> model = mn;
            const ScriptedProduct<Number> s = script<Number>(p, w * s0);
            const auto t0 = std::chrono::steady_clock::now();
            const AADSimulResults r = simulate_aad(s, model, 65536, static_cast<std::uint64_t>(integer("seed")), first_aad_payoff,
                                                   RngKind::Philox, SamplerKind::Sobol);
            std::printf("%-11s simulate_aad, width %.3f delta %10.5f +- %8.5f   %7.1f us a path, %zu risks\n", p.name.c_str(), w,
                        0.01 * s0 * r.risks[0], 0.01 * s0 * r.risk_std_errors[0], seconds(t0) * 1e6 / 65536, r.risks.size());
        }
    }

    /// The products above, and an autocall: roots two knock-out sets share, a
    /// redemption that moves with the spot.
    std::vector<Product> program_products(double s0)
    {
        std::vector<Product> out = products(s0);
        const std::string call = number(1.03 * s0), barrier = number(0.85 * s0), unit = number(0.01 * s0);
        Product autocall;
        autocall.name = "autocall", autocall.eps = {0.01};
        autocall.today = "2027-06-04\n    miss = 0\n    knockOutAbove(" + call + ", 104)\n    if spot() > " + barrier +
                         " then pays 4 else miss = 1 endIf\n2027-12-06\n    if spot() > " + barrier +
                         " then pays 104 + 4 * miss else pays spot() / " + unit + " endIf\n";
        out.push_back(std::move(autocall));
        return out;
    }

    void program(const Product &p, const SLVSimModel<Real> &m, const SLVSimModel<Number> &mn, double s0)
    {
        const ScriptedProduct<Real> r = script<Real>(p, 0.0);
        const ScriptedProduct<Number> t = script<Number>(p, 0.0);
        const std::vector<std::string> names{"price", "delta", "rho", "leverage"};
        std::vector<std::vector<double>> tape(4), gap(4);
        for (int k = 0; k < integer("reps"); ++k)
        {
            const auto seed = static_cast<std::uint64_t>(integer("seed") + k);
            const auto n = static_cast<std::size_t>(integer("paths"));
            SLVSimModel<Real> model = m;
            SLVSimModel<Number> taped = mn;
            std::string why;
            const auto a = simulate_script_aad_ir(r, model, n, seed, why);
            if (!a)
                throw std::runtime_error(why);
            const AADSimulResults b = simulate_aad(t, taped, n, seed, first_aad_payoff, RngKind::Philox);
            const auto figures = [&](const AADSimulResults &x)
            {
                std::vector<double> f{x.price, 0.01 * s0 * x.risks[0], 0.0, 0.0};
                for (std::size_t j = 0; j < x.risks.size(); ++j)
                    if (x.risk_labels[j] == "rho")
                        f[2] = x.risks[j];
                    else if (x.risk_labels[j].starts_with("leverage"))
                        f[3] += x.risks[j];
                return f;
            };
            const std::vector<double> x = figures(*a), y = figures(b);
            for (std::size_t i = 0; i < 4; ++i)
                tape[i].push_back(y[i]), gap[i].push_back(x[i] - y[i]);
        }
        for (std::size_t i = 0; i < 4; ++i)
        {
            const Stat v = stat(tape[i].size(), [&](std::size_t k)
                                { return tape[i][k]; }),
                       g = stat(gap[i].size(), [&](std::size_t k)
                                { return gap[i][k]; });
            std::printf("%-11s %-8s tape %10.5f +- %8.5f   program less tape %9.5f +- %8.5f\n", p.name.c_str(),
                        names[i].c_str(), v.mean, v.se, g.mean, g.se);
        }
    }

    void bump(const Product &p, const SLVSimModel<Real> &m, double s0)
    {
        const ScriptedProduct<Real> s = script<Real>(p, 0.0); // simulate() prices the hard script under SLV
        for (const double h : {0.01, 0.005})
        {
            std::vector<double> value;
            for (int k = 0; k < integer("reps"); ++k)
            {
                double price[2];
                for (const int side : {0, 1})
                {
                    SLVSimModel<Real> model = m;
                    model.set_variance_scheme(mc::VarianceScheme::Euler);
                    *model.parameters()[0] = s0 * (side == 0 ? 1.0 + h : 1.0 - h);
                    PricingSettings ps;
                    ps.mc_paths = integer("paths"), ps.mc_seed = integer("seed") + k;
                    ps.mc_sampler = SamplerKind::Sobol, ps.mc_rng = RngKind::Philox, ps.mc_device = ComputeDevice::Cpu;
                    price[side] = simulate<Real>(s, model, ps).values[0];
                }
                value.push_back(0.01 * (price[0] - price[1]) / (2.0 * h));
            }
            const Stat v = stat(value.size(), [&](std::size_t k)
                                { return value[k]; });
            std::printf("%-11s hard price +-%.1f %%  delta %10.5f +- %8.5f\n", p.name.c_str(), 100.0 * h, v.mean, v.se);
        }
    }

    void on_gpu(const Product &p, const SLVSimModel<Real> &m, double s0)
    {
        std::vector<double> widths{p.eps.back(), 0.0};
        std::vector<std::vector<double>> value(2);
        std::vector<double> var(2, 0.0), best(2, 1e9);
        for (int k = -1; k < integer("reps"); ++k) // the first compiles, or reads the cache
            for (std::size_t j = 0; j < 2; ++j)
            {
                const ScriptedProduct<Real> s = script<Real>(p, widths[j] * s0);
                SLVSimModel<Real> model = m;
                std::string why;
                const auto t0 = std::chrono::steady_clock::now();
                const auto r = simulate_script_aad_gpu(s, model, static_cast<std::size_t>(integer("paths")),
                                                       static_cast<std::uint64_t>(integer("seed") + k), why, SamplerKind::Sobol, 1);
                const double ms = 1e3 * seconds(t0);
                if (!r)
                    throw std::runtime_error(why);
                if (k < 0)
                    continue;
                best[j] = std::min(best[j], ms);
                value[j].push_back(0.01 * s0 * r->risks[0]);
                const double e = 0.01 * s0 * r->risk_std_errors[0];
                var[j] += e * e / integer("reps");
            }
        for (std::size_t j = 0; j < 2; ++j)
        {
            const Stat v = stat(value[j].size(), [&](std::size_t k)
                                { return value[j][k]; });
            std::printf("%-11s %-14s delta %10.5f +- %8.5f   a run's error %8.5f   %8.2f ms   var*time %6.1f\n", p.name.c_str(),
                        j == 0 ? ("width " + number(widths[0]).substr(0, 5)).c_str() : "preintegrated", v.mean, v.se,
                        std::sqrt(var[j]), best[j], var[0] * best[0] / (var[j] * best[j]));
        }
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3)
    {
        std::fprintf(stderr, "see the header comment\n");
        return 2;
    }
    const std::string mode = argv[1];
    for (int i = 3; i < argc; ++i)
    {
        const std::string s = argv[i];
        const auto eq = s.find('=');
        if (eq == std::string::npos || !kv.count(s.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s\n", argv[i]);
            return 2;
        }
        kv[s.substr(0, eq)] = s.substr(eq + 1);
    }
    const qm_bench::Market m = qm_bench::read_fixture(argv[2]);
    SLVCalibrationSettings cal;
    cal.n_particles = std::stoul(kv["particles"]);
    cal.max_dt = 1.0 / 504;
    cal.estimator = SLVConditionalEstimator::exact_gaussian;
    const HestonParams &h = m.heston;
    const auto t0 = std::chrono::steady_clock::now();
    SLVLeverageGrid g;
    if (std::ifstream in(kv["cache"], std::ios::binary); !kv["cache"].empty() && in)
    {
        for (auto *v : {&g.K_grid, &g.T_grid, &g.leverage})
        {
            std::size_t n = 0;
            in.read(reinterpret_cast<char *>(&n), sizeof n);
            v->resize(n);
            in.read(reinterpret_cast<char *>(v->data()), static_cast<std::streamsize>(n * sizeof(double)));
        }
    }
    else
    {
        g = calibrate_slv_leverage(m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc, cal, &*m.curve);
        if (!kv["cache"].empty())
        {
            std::ofstream o(kv["cache"], std::ios::binary);
            for (const auto *v : {&g.K_grid, &g.T_grid, &g.leverage})
            {
                const std::size_t n = v->size();
                o.write(reinterpret_cast<const char *>(&n), sizeof n);
                o.write(reinterpret_cast<const char *>(v->data()), static_cast<std::streamsize>(n * sizeof(double)));
            }
        }
    }
    std::printf("%s, spot %.2f, leverage %zu x %zu (%.0f s); %s, %s points x %s replicates, seed %s, tol %s, %s nodes\n", m.name.c_str(),
                m.spot, g.K_grid.size(), g.T_grid.size(), seconds(t0), mode.c_str(), kv["paths"].c_str(), kv["reps"].c_str(),
                kv["seed"].c_str(), kv["tol"].c_str(), kv["nodes"].c_str());
    SLVSimModel<Real> slv{m.spot, 0.0, 0.0, h.v0, h.kappa, h.theta, h.xi, h.rho, g.K_grid, g.T_grid, g.leverage, 1.0 / 504};
    slv.set_forward_curve(*m.curve);
    const bool generated = mode == "program" || mode == "gpu" || mode == "bump";
    const auto list = generated ? program_products(m.spot) : products(m.spot);
    for (const Product &p : list)
    {
        if (!kv["only"].empty() && kv["only"] != p.name)
            continue;
        if (mode == "gpu")
        {
            on_gpu(p, slv, m.spot);
            continue;
        }
        if (mode == "bump")
        {
            bump(p, slv, m.spot);
            continue;
        }
        if (mode == "library" || mode == "program")
        {
            SLVSimModel<Number> mn{Number(m.spot), Number(0.0), Number(0.0), Number(h.v0), Number(h.kappa), Number(h.theta), Number(h.xi),
                                   Number(h.rho), g.K_grid, g.T_grid, std::vector<Number>(g.leverage.begin(), g.leverage.end()), 1.0 / 504};
            mn.set_forward_curve(*m.curve);
            if (mode == "program")
                program(p, slv, mn, m.spot);
            else
                library(p, slv, mn, m.spot);
            continue;
        }
        Rig rig(p, slv);
        rig.tol = std::stod(kv["tol"]), rig.nodes = integer("nodes"), rig.audit = std::stod(kv["audit"]);
        const std::map<std::string, void (*)(Rig &)> modes{{"check", check}, {"price", price}, {"delta", delta}, {"gamma", gamma}, {"tune", tune}};
        if (!modes.count(mode))
            return 2;
        modes.at(mode)(rig);
    }
    return 0;
}
