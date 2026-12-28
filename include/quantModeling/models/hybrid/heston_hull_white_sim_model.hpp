#ifndef QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP
#define QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP

#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp" // detail::gauss_legendre
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    namespace detail
    {
        /**
         * The two corrections of the Heston-Hull-White step's cross terms,
         * functions of the variance V at a step's start, for one step length
         * dt (issue 616). M(V) = E[int_0^dt sqrt(v_u) du | V] / dt is exact
         * (heston_expected_sqrt_variance, integrated by Gauss-Legendre in w,
         * u = dt w^2, so that the sqrt(u) of a start at 0 is smooth); QE's
         * draw V'(z_v) gives the rest in closed form:
         *
         *  - copula = xi M dt / ((1 + kappa dt / 2) sqrt(dt) E[V' z_v]): the
         *    spot reads int sqrt(v) dW_v as (1 + kappa dt / 2) V' / xi plus
         *    what z_v does not move (Andersen's K_2, rho's part), so its
         *    covariance with dW_v, which must be int sqrt(v) du, is (1 +
         *    kappa dt / 2) E[V' z_v] sqrt(dt) / xi through QE's monotone map
         *    z_v -> V' -- 2ab on the quadratic branch, (1/beta)
         *    int_{Phi^-1(p)}^inf phi(z)^2 / Phi(-z) dz (Stein's lemma) on the
         *    exponential one. Near V = 0 the map overstates it by up to 40 %
         *    (on BENCHOP-SLV problem 3's variance); with xi -> 0 the factor
         *    is 1 + O((kappa dt)^2). V' then has covariance xi M dt / (1 +
         *    kappa dt / 2) with dW_v, xi int e^{-kappa (dt - u)} sqrt(v) du to
         *    O(dt^2), as it should.
         *  - trapezoid = M / E[(sqrt(V) + sqrt(V')) / 2]: the trapezoid of
         *    int sqrt(v) / dt is biased low near 0 (sqrt is concave there),
         *    E sqrt(V') = sqrt(a) (b (2 Phi(b) - 1) + 2 phi(b)) on the
         *    quadratic branch and (1 - p) sqrt(pi / beta) / 2 on the
         *    exponential one.
         *
         * Both are tabulated on log(1 + s / s0), s = sqrt(V) / (xi sqrt(dt)),
         * s0 = 0.03, 256 cells up to s = 100, linearly interpolated, except
         * across QE's switch of branch: where psi = s2 / m^2 crosses psi_c
         * (once, psi falling in V; only when xi^2 / (2 kappa theta) > psi_c)
         * the law of V' changes with its first two moments kept, so E[V' z_v]
         * and E sqrt(V') jump: the table keeps both branches' factors at the
         * switch, and the cell that holds it interpolates between a node and
         * the limit on s's side. Both choices measured 2026-12-17 against
         * the step itself (QE's map integrated by quadrature, in
         * testHestonHullWhite's CouplingTableMatchesTheOneStepMomentsOfQe):
         * on log(1 + s) with the switch interpolated, the factors erred by
         * up to 1.7 % (copula, at the switch) and 5.3 % (trapezoid, s < 0.02,
         * where it falls from 1.9 to 1.2) on BENCHOP-SLV problem 3, 4.4 % at
         * xi = 0.5, kappa = 1.5 and 38 % at xi = 2; now 0.023 %, 0.014 %,
         * 0.006 % and 0.27 %, for the same build time. Prices hardly felt
         * it: on the same paths a 10-year put near 32 (xi = 1 and 2) moved by
         * 0.001 at most at dt <= 0.3125, 0.005 at dt = 2.5, the states near 0
         * weighing little.
         *
         * Past s = 100 (V far above xi^2 dt, where v moves by its drift and
         * its noise is a 1/s^2 correction) both come in closed form from the
         * mean path m(u) = theta + (V - theta) e^{-kappa u} instead:
         *   int_0^dt sqrt(m(u)) du = sqrt(theta) dt + (2/kappa) (sqrt(V) - sqrt(m(dt))
         *                            + sqrt(theta) ln((sqrt(m(dt)) + sqrt(theta)) / (sqrt(V) + sqrt(theta)))),
         * E sqrt(V') ~ sqrt(m(dt)), and E[V' z_v] ~ sqrt(s2 dt) (QE's
         * quadratic branch at b >> 1), s2 QE's variance of V'. At V = theta
         * the trapezoid factor is then exactly 1: with xi -> 0 the step stays
         * the exact Black-Scholes-Hull-White one.
         */
        struct HhwCouplingTable
        {
            static constexpr std::size_t kPoints = 256;
            static constexpr double kSMax = 100.0;
            static constexpr double kS0 = 0.03; ///< the grid's scale in s: cells graded towards 0
            static constexpr std::size_t kNoJump = static_cast<std::size_t>(-1);
            double inv_scale = 0.0; ///< 1 / (xi sqrt(dt))
            double kappa = 0.0, theta = 0.0, dt = 0.0, ekt = 0.0;
            double jump_s = -1.0;                             ///< s at QE's switch of branch, or -1 (none on the table)
            double jump_pos = 0.0;                            ///< its position on the grid
            std::size_t jump_cell = kNoJump;                  ///< the cell that holds it
            std::array<double, 2> jump_below{}, jump_above{}; ///< (copula, trapezoid)'s limits at it

            /// A point's position on the grid, log(1 + s / s0) in cell widths.
            static double grid_pos(double s)
            {
                return std::log1p(s / kS0) / std::log1p(kSMax / kS0) * static_cast<double>(kPoints);
            }
            std::array<double, kPoints + 1> copula{}, trapezoid{};

            /// The two factors past the table, from the mean path (see above).
            void drift_factors(double v, double &copula_out, double &trapezoid_out) const
            {
                const double sv = std::sqrt(v), st = std::sqrt(theta);
                const double m1 = theta + (v - theta) * ekt, w1 = std::sqrt(m1);
                const double integral = st * dt + (2.0 / kappa) * (sv - w1 + st * std::log((w1 + st) / (sv + st)));
                trapezoid_out = integral / (0.5 * dt * (sv + w1));
                const double one_m = 1.0 - ekt;
                // E[V' z_v] sqrt(dt) / xi = sqrt(s2 dt) / xi, s2 / xi^2 below.
                const double s2_xi2 = v * ekt * one_m / kappa + theta * one_m * one_m / (2.0 * kappa);
                copula_out = integral / ((1.0 + 0.5 * kappa * dt) * std::sqrt(s2_xi2 * dt));
            }

            void lookup(double v, double &copula_out, double &trapezoid_out) const
            {
                v = std::max(v, 0.0);
                const double s = std::sqrt(v) * inv_scale;
                if (!(s <= kSMax))
                    return drift_factors(v, copula_out, trapezoid_out);
                const double pos = grid_pos(s);
                const std::size_t i = std::min(static_cast<std::size_t>(pos), kPoints - 1);
                if (i == jump_cell) // never across the switch: to its limit on s's side
                {
                    const double x0 = static_cast<double>(i), x1 = x0 + 1.0;
                    const auto line = [](double xa, double ya, double xb, double yb, double x)
                    { return xb > xa ? ya + (x - xa) / (xb - xa) * (yb - ya) : ya; };
                    if (pos < jump_pos)
                    {
                        copula_out = line(x0, copula[i], jump_pos, jump_below[0], pos);
                        trapezoid_out = line(x0, trapezoid[i], jump_pos, jump_below[1], pos);
                    }
                    else
                    {
                        copula_out = line(jump_pos, jump_above[0], x1, copula[i + 1], pos);
                        trapezoid_out = line(jump_pos, jump_above[1], x1, trapezoid[i + 1], pos);
                    }
                    return;
                }
                const double f = pos - static_cast<double>(i);
                copula_out = copula[i] + f * (copula[i + 1] - copula[i]);
                trapezoid_out = trapezoid[i] + f * (trapezoid[i + 1] - trapezoid[i]);
            }

            /// The law QE draws V' from: Auto its own choice at V, or the
            /// branch asked for (the limits at the switch, a slope's bumps).
            enum class Branch
            {
                Auto,
                Quadratic,
                Exponential
            };

            /// 20-point Gauss-Legendre.
            template <class F>
            static double gl(F f, double lo, double hi)
            {
                static constexpr std::array<double, 10> gx{
                    0.0765265211334973, 0.2277858511416451, 0.3737060887154195, 0.5108670019508271,
                    0.6360536807265150, 0.7463319064601508, 0.8391169718222188, 0.9122344282513259,
                    0.9639719272779138, 0.9931285991850949};
                static constexpr std::array<double, 10> gw{
                    0.1527533871307258, 0.1491729864726037, 0.1420961093183820, 0.1316886384491766,
                    0.1181945319615184, 0.1019301198172404, 0.0832767415767048, 0.0626720483341091,
                    0.0406014298003869, 0.0176140071391521};
                const double m = 0.5 * (lo + hi), r = 0.5 * (hi - lo);
                double acc = 0.0;
                for (std::size_t i = 0; i < gx.size(); ++i)
                    acc += gw[i] * (f(m - r * gx[i]) + f(m + r * gx[i]));
                return r * acc;
            }

            /// s at QE's switch of branch, -1 when every V is on the
            /// quadratic one. psi(V) = s2 / m^2 falls in V (its derivative is
            /// -xi^2 ekt^2 (1 - ekt) V / (kappa m^3)), from xi^2 / (2 kappa
            /// theta) at V = 0, so it crosses psi_c once at most; found by
            /// bisection.
            static double switch_s(const mc::HestonParamsT<double> &h, double dt)
            {
                const double k = h.kappa, th = h.theta, xi = h.xi;
                const double ekt = std::exp(-k * dt), one_m = 1.0 - ekt;
                const auto psi_of = [&](double V)
                {
                    const double m = th + (V - th) * ekt;
                    return (V * xi * xi * ekt * one_m / k + th * xi * xi * one_m * one_m / (2.0 * k)) / (m * m);
                };
                if (!(psi_of(0.0) > mc::qe_psi_c()))
                    return -1.0;
                double lo = 0.0, hi = th;
                while (psi_of(hi) > mc::qe_psi_c())
                    hi *= 2.0;
                for (int it = 0; it < 200 && hi - lo > 1e-15 * hi; ++it)
                {
                    const double mid = 0.5 * (lo + hi);
                    (psi_of(mid) > mc::qe_psi_c() ? lo : hi) = mid;
                }
                return std::sqrt(hi) / (xi * std::sqrt(dt));
            }

            /// The two factors at sqrt(V) = sv.
            static void factors(const mc::HestonParamsT<double> &h, double dt, double sv, Branch branch,
                                double &copula_out, double &trapezoid_out)
            {
                constexpr double inv_sqrt2pi = 0.39894228040143267794;
                const double k = h.kappa, th = h.theta, xi = h.xi;
                const double ekt = std::exp(-k * dt), one_m = 1.0 - ekt;
                const double V = sv * sv;
                // M dt = int_0^dt E sqrt(v_u) du, u = dt w^2.
                const double M = gl([&](double w)
                                    { return 2.0 * w * heston_expected_sqrt_variance(V, k, th, xi, dt * w * w); },
                                    0.0, 1.0);
                // QE's moments (path_steps.hpp's qe_variance_step).
                const double m = th + (V - th) * ekt;
                const double s2 = V * xi * xi * ekt * one_m / k + th * xi * xi * one_m * one_m / (2.0 * k);
                const double psi = s2 / (m * m);
                double cov_z = 0.0, mean_sqrt = 0.0;
                if (branch == Branch::Quadratic || (branch == Branch::Auto && psi <= mc::qe_psi_c()))
                {
                    const double inv = 1.0 / psi;
                    const double b2 = 2.0 * inv - 1.0 + std::sqrt(2.0 * inv) * std::sqrt(2.0 * inv - 1.0);
                    const double a = m / (1.0 + b2), b = std::sqrt(b2);
                    cov_z = 2.0 * a * b;
                    mean_sqrt = std::sqrt(a) * (b * std::erf(b / std::sqrt(2.0)) +
                                                2.0 * inv_sqrt2pi * std::exp(-0.5 * b2));
                }
                else
                {
                    const double p = (psi - 1.0) / (psi + 1.0);
                    const double beta = (1.0 - p) / m;
                    const double zp = inverse_normal_cdf(p);
                    // int_{zp}^inf phi(z)^2 / Phi(-z) dz, on panels of width 1.
                    const auto g = [&](double z)
                    { return std::exp(-z * z - std::log(0.5 * std::erfc(z / std::sqrt(2.0)))) *
                             inv_sqrt2pi * inv_sqrt2pi; };
                    double hp = 0.0;
                    for (int q = 0; q < 12; ++q)
                        hp += gl(g, zp + q, zp + q + 1.0);
                    cov_z = hp / beta;
                    mean_sqrt = (1.0 - p) * 0.5 * std::sqrt(3.14159265358979323846 / beta);
                }
                copula_out = cov_z > 0.0 ? xi * M * std::sqrt(dt) / ((1.0 + 0.5 * k * dt) * cov_z) : 1.0;
                const double trap = 0.5 * (sv + mean_sqrt);
                trapezoid_out = trap > 0.0 ? M / trap : 1.0;
            }

            /// sqrt(V) at node j: log(1 + s / s0) on a uniform grid.
            static double node_sv(double scale, std::size_t j)
            {
                return scale * kS0 *
                       std::expm1(std::log1p(kSMax / kS0) * static_cast<double>(j) / static_cast<double>(kPoints));
            }

            static HhwCouplingTable build(const mc::HestonParamsT<double> &h, double dt)
            {
                const double scale = h.xi * std::sqrt(dt);
                HhwCouplingTable tab;
                tab.inv_scale = 1.0 / scale;
                tab.kappa = h.kappa;
                tab.theta = h.theta;
                tab.dt = dt;
                tab.ekt = std::exp(-h.kappa * dt);
                const double s_c = switch_s(h, dt);
                if (s_c >= 0.0 && s_c < kSMax)
                {
                    tab.jump_s = s_c;
                    tab.jump_pos = grid_pos(s_c);
                    tab.jump_cell = std::min(static_cast<std::size_t>(tab.jump_pos), kPoints - 1);
                }
                for (std::size_t j = 0; j <= kPoints; ++j)
                    factors(h, dt, node_sv(scale, j), Branch::Auto, tab.copula[j], tab.trapezoid[j]);
                if (tab.jump_cell != kNoJump)
                {
                    const double sv = tab.jump_s * scale; // below it psi > psi_c: the exponential branch
                    factors(h, dt, sv, Branch::Exponential, tab.jump_below[0], tab.jump_below[1]);
                    factors(h, dt, sv, Branch::Quadratic, tab.jump_above[0], tab.jump_above[1]);
                }
                return tab;
            }
        };

        /**
         * The process's coupling tables, shared by every model, clone and
         * call with the same (kappa, theta, xi, dt) (issue 667): each worker
         * thread inits its own clone, and a table costs ~10 ms, so the
         * tables were rebuilt per thread and per pricing (16 threads: ~0.16 s
         * a pricing; the rho_{S,r} sensitivity reprices 40 times). A table is
         * a pure function of its key, so sharing it changes no number. The
         * cache is cleared when it holds kMaxTables, which bounds it to ~4 MB.
         */
        inline std::shared_ptr<const HhwCouplingTable> shared_coupling_table(const mc::HestonParamsT<double> &h,
                                                                             double dt)
        {
            using Key = std::tuple<double, double, double, double>;
            static constexpr std::size_t kMaxTables = 1024;
            static std::mutex mutex;
            static std::map<Key, std::shared_ptr<const HhwCouplingTable>> cache;
            const Key key{h.kappa, h.theta, h.xi, dt};
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (const auto it = cache.find(key); it != cache.end())
                    return it->second;
            }
            // Built outside the lock: two threads may build the same table
            // once each, the same bits either way.
            auto table = std::make_shared<const HhwCouplingTable>(HhwCouplingTable::build(h, dt));
            std::lock_guard<std::mutex> lock(mutex);
            if (cache.size() >= kMaxTables)
                cache.clear();
            return cache.try_emplace(key, std::move(table)).first->second;
        }

        /**
         * The rates' part of a Heston-Hull-White step s -> t at sigma_r = 1:
         * x(t) = decay x(s) + sigma^2 mean_x + sigma (x_w z_w + x_x z_x) and
         * int_s^t x = G x(s) + sigma^2 mean_I + sigma (i_w z_w + i_x z_x +
         * i_i z_I), z_w the rate's Brownian increment over sqrt(t - s). S:
         * double, or a dual number to differentiate the moments in a.
         */
        template <class S>
        struct HhwRateMoments
        {
            S decay{1.0}, G{0.0}, mean_x{0.0}, mean_I{0.0};
            S x_w{0.0}, x_x{0.0}, i_w{0.0}, i_x{0.0}, i_i{0.0};
        };

        template <class S>
        HhwRateMoments<S> hhw_rate_moments(const S &a, Time s, Time t)
        {
            using std::exp;
            using std::expm1;
            using std::sqrt;
            const auto y_unit = [&](double v) -> S
            { return -expm1(-2.0 * a * v) / (2.0 * a); };
            const auto G = [&](double v) -> S
            { return -expm1(-a * (t - v)) / a; };
            const auto E = [&](double v) -> S
            { return exp(-a * (t - v)); };
            const auto root = [](const S &x) -> S
            { return x > 0.0 ? S(sqrt(x)) : S(0.0); };
            HhwRateMoments<S> m;
            m.decay = E(s);
            m.G = G(s);
            m.mean_x = gauss_legendre([&](double v) -> S
                                      { return E(v) * y_unit(v); }, s, t);
            m.mean_I = gauss_legendre([&](double v) -> S
                                      { return y_unit(v) * G(v); }, s, t);
            // Covariance of (dW_r, x(t) - E, int x - E), factored with dW_r
            // first: x and int x given the Brownian increment.
            const S Cwi = gauss_legendre(G, s, t);
            const S Cxx = gauss_legendre([&](double v) -> S
                                         { return E(v) * E(v); }, s, t);
            const S Cxi = gauss_legendre([&](double v) -> S
                                         { return E(v) * G(v); }, s, t);
            const S Cii = gauss_legendre([&](double v) -> S
                                         { return G(v) * G(v); }, s, t);
            const double l00 = std::sqrt(t - s);
            m.x_w = m.G / l00;
            m.i_w = Cwi / l00;
            m.x_x = root(Cxx - m.x_w * m.x_w);
            m.i_x = m.x_x > 0.0 ? S((Cxi - m.i_w * m.x_w) / m.x_x) : S(0.0);
            m.i_i = root(Cii - m.i_w * m.i_w - m.i_x * m.i_x);
            return m;
        }
    } // namespace detail

    /// The three correlations of Heston-Hull-White: equity-variance (Heston's
    /// rho), equity-short rate and variance-short rate.
    struct HestonHullWhiteCorrelations
    {
        Real spot_variance = 0.0; ///< rho_{S,v}
        Real spot_rate = 0.0;     ///< rho_{S,r}
        Real variance_rate = 0.0; ///< rho_{v,r}
    };

    /**
     * @brief Heston stochastic volatility under curve-fitted Hull-White
     *        rates, for scripts (issue #519; Grzelak & Oosterlee, "On the
     *        Heston model with stochastic interest rates", SIAM J. Financial
     *        Math. 2, 2011, eq. 2.1, with the full correlation matrix):
     *
     *   dS / S = (r − q) dt + √v dW_S
     *   dv     = κ (θ − v) dt + ξ √v dW_v
     *   r(t)   = f(0, t) + x(t),  dx = (y(t) − a x) dt + σ_r dW_r  (HullWhiteCurveModel)
     *   d⟨W_S, W_v⟩ = ρ_{S,v} dt,  d⟨W_S, W_r⟩ = ρ_{S,r} dt,  d⟨W_v, W_r⟩ = ρ_{v,r} dt
     *
     * under the risk-neutral measure, numeraire B(t) = exp(∫ r) = exp(∫ x) / P(0, t).
     *
     * One step s → t (at most max_dt; the product's dates are steps' ends)
     * draws five normals (z_v, z_r⊥, z_⊥, z_x, z_I):
     *
     *  - The rates, exactly. (ΔW_r, x(t), ∫_s^t x) is Gaussian given x(s);
     *    its 3 × 3 covariance (moments by Gauss-Legendre at init, as
     *    HullWhiteEquitySimModel's) is factored with ΔW_r first, and
     *    ΔW_r / √dt = c z_v + √(1 − c²) z_r⊥ is a standard normal whatever
     *    c, as long as c depends on the past only: the short rate and its
     *    integral have the exact Hull-White law, on any grid, and today's
     *    curve is repriced. c = ρ_{v,r} × the copula correction below.
     *  - The variance by Andersen's QE (path_steps.hpp's qe_variance_step,
     *    J. Comput. Finance 11(3), 2008), driven by z_v. Its draw is
     *    moment-matched, not exact: QE's own error.
     *  - The equity: ln S' = ln S + ∫_s^t r − q dt + Andersen's martingale-
     *    corrected log-step at r = 0, its part correlated with v read from
     *    V' − V, its independent part, of variance K₃V + K₄V', split along
     *    W_S = ρ_{S,v} W_v + β W_r⊥ + γ W_⊥, β = (ρ_{S,r} − ρ_{S,v} ρ_{v,r}) /
     *    √(1 − ρ_{v,r}²), γ² = 1 − ρ_{S,v}² − β² (the correlation matrix
     *    must be positive semi-definite), as below.
     *
     * Exact parts: ∫ r enters the spot and the numeraire identically, so
     * S / B = S0 e^{−qt} × a product of steps whose conditional mean is one
     * -- given (V, V'), the spot's independent part is a Gaussian independent
     * of the variance draw, of Andersen's variance, so his correction K₀*
     * holds for the drawn law of V' -- the discounted spot is a martingale on
     * the grid (deflated_spot_mean), except on a step where the correction's
     * condition fails (ρ_{S,v} > 0 and a long step, as in heston_qe.cpp).
     * Zero-coupon bonds, df() and the numeraire are exact. With ξ → 0
     * (v ≡ θ = v0) and ρ_{S,v} = 0 the step is the exact Black-Scholes-Hull-
     * White one on any grid: the equity's covariance with x(t) and ∫x flows
     * through ΔW_r. With ρ_{S,v} ≠ 0 Andersen's trapezoid for ∫v, read
     * through (V' − V) / ξ, leaves an O((κ dt)²) error a step even then. With
     * σ_r → 0 it is Heston by QE.
     *
     * The two cross terms (issue 616). Near v = 0 -- the steps that start
     * below ~ξ² dt, most of them when Feller's condition is badly violated
     * -- both were off by O(1) of their size, ξ √dt × dt, so their error
     * summed to O(√dt): on BENCHOP-SLV problem 3's parameters (2κθ/ξ² =
     * 0.04) with ρ_{S,r} = −0.5, ρ_{v,r} = 0.5 the at-the-money call moved
     * by 0.072, 0.070, 0.048, 0.030 per halving of dt from 0.625 (a log-log
     * slope of 0.3). Each is now made exact in its mean given V, which is
     * what a first-order weak scheme needs (the rest is O(dt²) a step);
     * detail::HhwCouplingTable tabulates both corrections per step length.
     *  - The variance-rates coupling: the covariance of V' with ΔW_r must be
     *    ρ_{v,r} ξ E[∫√v du | V]. QE's monotone map z_v → V' coupled through
     *    z_v gives ρ_{v,r} √dt E[V' z_v] instead (2ab√dt to first order on
     *    the quadratic branch, 40 % too much at V = 0); c rescales ρ_{v,r} by
     *    their ratio.
     *  - The equity-rates cross term: the spot's independent part, given
     *    (V, V'),
     *      β ∫√v dW_r⊥ + γ ∫√v dW_⊥ ≈ √dt (L z_r⊥ + √((1 − ρ_{S,v}²) m₂ − L²) z_⊥),
     *    m₂ = (V + V')/2 Andersen's trapezoid of ∫v / dt; its covariance with
     *    ΔW_r, L √(1 − c²) dt, must be β √(1 − ρ_{v,r}²) ∫√v du, so
     *    L = β √(1 − ρ_{v,r}²) m₁ / √(1 − c²) with m₁ the trapezoid
     *    (√V + √V')/2 scaled to the exact mean of ∫√v / dt given V (the
     *    trapezoid alone is biased low by up to 30 % near 0, √ being concave
     *    there). L² is capped at (1 − ρ_{S,v}²) m₂, which keeps the total
     *    variance, hence the martingale correction. A guard: the plain
     *    trapezoids satisfy m₁² ≤ m₂ (Cauchy-Schwarz), and the factor (up
     *    to 1.9 near 0) breaks it only where V and V' are both near 0; on
     *    BENCHOP-SLV problem 3 at ρ_{S,v} = 0, ρ_{S,r} = −0.5, ρ_{v,r} = 0.5
     *    (β = −0.58, the case it would weigh most on) it bound on none of
     *    8e9 steps (issue 722).
     * The ratio also carries the (1 + κ dt / 2) through which the spot reads
     * ∫√v dW_v from (V' − V) / ξ. With the corrections the error of the
     * at-the-money put against dt = 1/32 is 0.209, 0.125, 0.060, 0.027 at
     * dt = 2.5, 1.25, 0.625, 0.3125 (2^22 paths): a log-log slope of 0.99,
     * first order (testHestonHullWhite.cpp); at dt = 0.625 the error fell
     * from ~0.28 to 0.06. At ρ_{S,v} = 0 (issue 722) the successive level
     * differences are 0.0179, 0.0117, 0.0061, 0.0021 from dt = 0.3125 to
     * 0.039 (Rao-Blackwellised coupled levels, conditional_terminal_law):
     * first order too. With ρ_{S,r} = ρ_{v,r} = 0
     * there is no cross term, no table, and only QE's own error remains
     * (BENCHOP-SLV problem 3, reproduced within the noise).
     *
     * A carry term structure (issue 635), as HullWhiteEquitySimModel's:
     * `carry`, when given, is C(t) = exp(−∫_0^t q_c), a deterministic
     * dividend-and-repo curve on top of the scalar q. ln S loses
     * −(ln C(t) − ln C(s)) on each step, so S / B = S0 e^{−qt} C(t) × the
     * same martingale, and a forward read at t is S e^{−q (m − t)} C(m) /
     * C(t) / P(t, m | x). Without a curve the model is the flat-q one, bit
     * for bit.
     *
     * Prices only (T = Real): the adjoint risks are
     * HestonHullWhiteAadModel's (heston_hull_white_aad_model.hpp, #749),
     * the same path on the tape. On the GPU (#751) the step
     * is the IR's (scripting/ir_path.cpp), on the coefficients and coupling
     * tables this model computed (describe_device).
     */
    class HestonHullWhiteSimModel final : public ISimulationModel<Real>
    {
      public:
        HestonHullWhiteSimModel(Real s0, Real q, const mc::HestonParamsT<double> &heston, HullWhiteCurveModel rates,
                                HestonHullWhiteCorrelations corr, Time max_dt = 1.0 / 52.0,
                                std::optional<DiscountCurve> carry = std::nullopt)
            : s0_(s0), q_(q), heston_(heston), rates_(std::move(rates)), max_dt_(max_dt), carry_(std::move(carry))
        {
            if (!(s0_ > 0.0))
                throw InvalidInput("heston_hull_white: the spot must be > 0");
            if (!(heston_.v0 >= 0.0))
                throw InvalidInput("heston_hull_white: v0 must be >= 0");
            if (!(heston_.kappa > 0.0) || !(heston_.theta > 0.0) || !(heston_.xi > 0.0))
                throw InvalidInput("heston_hull_white: kappa, theta and xi must be > 0");
            if (!(max_dt_ > 0.0))
                throw InvalidInput("heston_hull_white: max_dt must be > 0");
            const Real rsv = corr.spot_variance, rsr = corr.spot_rate, rvr = corr.variance_rate;
            for (const Real c : {rsv, rsr, rvr})
                if (!(c >= -1.0 && c <= 1.0))
                    throw InvalidInput("heston_hull_white: every correlation must lie in [-1, 1]");
            heston_.rho = rsv;
            constexpr double tol = 1e-12;
            s_vr_ = std::sqrt(std::max(0.0, 1.0 - rvr * rvr));
            double beta = 0.0;
            if (s_vr_ > tol)
                beta = (rsr - rsv * rvr) / s_vr_;
            else if (std::abs(rsr - rsv * rvr) > tol)
                throw InvalidInput("heston_hull_white: with |rho_{v,r}| = 1, rho_{S,r} must equal "
                                   "rho_{S,v} rho_{v,r}");
            const double gamma2 = 1.0 - rsv * rsv - beta * beta;
            if (gamma2 < -tol)
                throw InvalidInput("heston_hull_white: the correlation matrix of (S, v, r) is not positive "
                                   "semi-definite");
            rho_vr_ = rvr;
            beta_ = beta;
        }

        const HullWhiteCurveModel &rates() const { return rates_; }

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            refuse_bridge_survivals(defline, "HestonHullWhiteSimModel"); // lastStep*: the simulated payoff
            refuse_knock_outs(defline, "HestonHullWhiteSimModel");
            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            sim_timeline_ = add_monitoring_steps(timeline_, max_dt_);
            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            today_event_ = !timeline_.empty() && timeline_.front() <= TIMELINE_EPS;

            const Real a = rates_.mean_reversion(), sr = rates_.sigma();
            steps_.clear();
            steps_.reserve(sim_timeline_.size());
            tables_.clear();
            table_of_dt_.clear();
            Time s = 0.0;
            for (const Time t : sim_timeline_)
            {
                Step st;
                st.dt = t - s;
                st.sqdt = std::sqrt(st.dt);
                st.log_p = std::log(rates_.discount().discount(t));
                st.log_c = log_carry(t);
                st.y = sr * sr * (-std::expm1(-2.0 * a * t) / (2.0 * a));
                const detail::HhwRateMoments<double> m = detail::hhw_rate_moments(a, s, t);
                st.decay = m.decay;
                st.G_step = m.G;
                st.mean_x = sr * sr * m.mean_x;
                st.mean_I = sr * sr * m.mean_I;
                st.x_w = sr * m.x_w;
                st.x_x = sr * m.x_x;
                st.i_w = sr * m.i_w;
                st.i_x = sr * m.i_x;
                st.i_i = sr * m.i_i;
                // The cross terms' corrections (detail::HhwCouplingTable), one
                // table per distinct step length, when a cross term exists.
                // Equal steps computed as t - s differ in their last bits;
                // a table (~10 ms each) is shared by the step lengths within
                // 1e-10 relative of its own, whose factors are smooth in dt
                // (issue 667: one table per rounding of a 3-year grid cost
                // ~1.5 s per pricing).
                if (rho_vr_ != 0.0 || beta_ != 0.0)
                {
                    constexpr double kSameDt = 1e-10;
                    auto it = table_of_dt_.lower_bound(st.dt * (1.0 - kSameDt));
                    if (it == table_of_dt_.end() || it->first > st.dt * (1.0 + kSameDt))
                    {
                        it = table_of_dt_.emplace(st.dt, tables_.size()).first;
                        tables_.push_back(detail::shared_coupling_table(heston_, st.dt));
                    }
                    st.table = it->second;
                }
                steps_.push_back(st);
                s = t;
            }
            // The maturities each event's df() and forwards read: log P(0, m) and G(t, m).
            events_.assign(timeline_.size(), {});
            for (std::size_t e = 0; e < timeline_.size(); ++e)
            {
                const Time t = timeline_[e];
                for (const Time m : defline_[e].discount_mats)
                    events_[e].discounts.push_back({log_discount(m), rates_.G(t, m)});
                for (const Time m : defline_[e].forward_mats)
                    events_[e].forwards.push_back({log_discount(m), rates_.G(t, m), log_carry(m) - log_carry(t)});
            }
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return kDraws * sim_timeline_.size(); }

        bool stochastic_vol() const override { return true; }

        /// Brownian increments: the variance's, the rate's part independent
        /// of it, the spot's own; then x and ∫x given the rate's increment.
        BrownianLayout brownian_layout() const override { return BrownianLayout{sim_timeline_, 3, kDraws}; }

        void generate_path(std::span<const double> gaussians, Scenario<Real> &path) const override
        {
            if (today_event_)
                write_event(0, 0.0, s0_, heston_.v0, 0.0, 0.0, 0.0, 0.0, path);
            double x = 0.0, I = 0.0, log_s = 0.0, v = heston_.v0, log_p_prev = 0.0, log_c_prev = 0.0;
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                const Step &st = steps_[k];
                const double *z = gaussians.data() + kDraws * k;
                const double z_v = z[0], z_rp = z[1], z_o = z[2], z_x = z[3], z_i = z[4];
                const VarianceStep vs = variance_step(st, v, z_v);
                const double z_w = vs.c * z_v + vs.s_r * z_rp;
                const double I_step = x * st.G_step + st.mean_I + st.i_w * z_w + st.i_x * z_x + st.i_i * z_i;
                x = x * st.decay + st.mean_x + st.x_w * z_w + st.x_x * z_x;
                I += I_step;
                log_s += (log_p_prev - st.log_p) + I_step + vs.mean + st.sqdt * (vs.load * z_rp + vs.own * z_o);
                log_p_prev = st.log_p;
                if (carry_) // −∫_s^t q_c: deterministic, exact on the grid
                    log_s += st.log_c - log_c_prev;
                log_c_prev = st.log_c;

                const std::ptrdiff_t e = event_index_of_step_[k];
                if (e >= 0)
                    write_event(static_cast<std::size_t>(e), sim_timeline_[k], s0_ * std::exp(log_s), v, x, I,
                                st.log_p, st.y, path);
            }
        }

        /**
         * The law at the grid's last date given the variance's draws only
         * (issue 722). Given z_v on every step, the scheme's other draws
         * enter linearly: Y = ln(S_T / (S0 B_T)) and Z = −∫_0^T r are jointly
         * Gaussian, with the moments below (exact for the scheme, by a
         * 3 × 3 covariance recursion on (Y, Z, x)), and 1 / B_T = P(0, T) e^Z.
         * An option on S_T paid at T is then a Margrabe exchange of
         * lognormals given the variance path: a Rao-Blackwellised estimator
         * of the scheme's own price (see conditional_option), whose noise is
         * the variance path's alone, and whose coupled levels (the coarse
         * draw the normalised sum of two fine ones) measure the weak order
         * at a fraction of the paths a full simulation needs. For tests
         * and benchmarks; pricing goes through generate_path.
         */
        struct ConditionalLaw
        {
            double mean_y = 0.0, var_y = 0.0, mean_z = 0.0, var_z = 0.0, cov_yz = 0.0;
            double discount = 1.0; ///< P(0, T)
            /// The variance path's own: V_T and Andersen's trapezoid of ∫_0^T v,
            /// whose expectations are known (QE matches E[V'] exactly), as
            /// control variates.
            double variance = 0.0, integrated_variance = 0.0;
        };

        /// variance_draws: one z_v per step of sim_timeline() (after init).
        ConditionalLaw conditional_terminal_law(std::span<const double> variance_draws) const
        {
            if (variance_draws.size() != steps_.size())
                throw InvalidInput("heston_hull_white: conditional_terminal_law needs one draw per step");
            double x = 0.0, v = heston_.v0;
            ConditionalLaw law;
            double C[3][3] = {}; // covariance of the Gaussian parts of (Y, Z, x)
            double log_c_prev = 0.0;
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                const Step &st = steps_[k];
                const double z_v = variance_draws[k];
                const double v_start = v;
                const VarianceStep vs = variance_step(st, v, z_v);
                law.integrated_variance += 0.5 * (v_start + v) * st.dt;
                // The means: z_v's parts of ΔW_r, x's past mean.
                law.mean_z -= x * st.G_step + st.mean_I + st.i_w * vs.c * z_v;
                x = x * st.decay + st.mean_x + st.x_w * vs.c * z_v;
                law.mean_y += vs.mean + (st.log_c - log_c_prev);
                log_c_prev = st.log_c;
                // (Y, Z, x) <- A (Y, Z, x) + B (z_r⊥, z_x, z_I, z_⊥).
                const double A[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, -st.G_step}, {0.0, 0.0, st.decay}};
                const double B[3][4] = {{st.sqdt * vs.load, 0.0, 0.0, st.sqdt * vs.own},
                                        {-st.i_w * vs.s_r, -st.i_x, -st.i_i, 0.0},
                                        {st.x_w * vs.s_r, st.x_x, 0.0, 0.0}};
                double next[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                    {
                        double acc = 0.0;
                        for (int a = 0; a < 3; ++a)
                            for (int b = 0; b < 3; ++b)
                                acc += A[i][a] * C[a][b] * A[j][b];
                        for (int e = 0; e < 4; ++e)
                            acc += B[i][e] * B[j][e];
                        next[i][j] = acc;
                    }
                std::copy(&next[0][0], &next[0][0] + 9, &C[0][0]);
            }
            law.var_y = C[0][0];
            law.var_z = C[1][1];
            law.cov_yz = C[0][1];
            law.discount = steps_.empty() ? 1.0 : std::exp(steps_.back().log_p);
            law.variance = v;
            return law;
        }

        /// E[(φ (S_T − K))^+ / B_T | variance draws], φ = +1 call, −1 put:
        /// Margrabe on (S0 e^Y, K P e^Z).
        Real conditional_option(std::span<const double> variance_draws, Real strike, bool call) const
        {
            return conditional_option(conditional_terminal_law(variance_draws), strike, call);
        }

        /// The same from a law conditional_terminal_law returned.
        Real conditional_option(const ConditionalLaw &law, Real strike, bool call) const
        {
            const double fs = std::log(s0_) + law.mean_y + 0.5 * law.var_y; // ln E[S_T / B_T | ·]
            const double fk = std::log(strike * law.discount) + law.mean_z + 0.5 * law.var_z;
            const double s2 = std::max(law.var_y + law.var_z - 2.0 * law.cov_yz, 0.0);
            const double phi = call ? 1.0 : -1.0;
            if (s2 <= 0.0)
                return std::max(phi * (std::exp(fs) - std::exp(fk)), 0.0);
            const double sd = std::sqrt(s2);
            const double d1 = (fs - fk + 0.5 * s2) / sd, d2 = d1 - sd;
            const auto N = [](double z)
            { return 0.5 * std::erfc(-z * 0.70710678118654752440); };
            return phi * (std::exp(fs) * N(phi * d1) - std::exp(fk) * N(phi * d2));
        }

        /// The step's coefficients, the coupling tables and the dates' bond
        /// exponents, for the kernels generated from the IR (#751).
        bool describe_device(DeviceModel &d) const override
        {
            if (today_event_)
                return false;
            using Table = detail::HhwCouplingTable;
            using C = DeviceModel::HhwStep;
            d = DeviceModel{};
            d.kind = DeviceModel::Kind::HestonHullWhite;
            d.q = q_;
            d.s0 = {s0_};
            d.heston = heston_;
            d.variance_scheme = mc::VarianceScheme::QE;
            d.factors = d.stride = static_cast<int>(kDraws);
            d.t = sim_timeline_;
            d.draws.assign(sim_timeline_.size(), 1);
            for (const std::ptrdiff_t e : event_index_of_step_)
                d.event.push_back(static_cast<int>(e));

            DeviceModel::HestonHullWhiteTables &h = d.hhw;
            h.rho_vr = rho_vr_;
            h.beta_svr = beta_ * s_vr_;
            constexpr std::size_t kRow = Table::kPoints + 1;
            for (const auto &table : tables_)
            {
                h.tables.insert(h.tables.end(), table->copula.begin(), table->copula.end());
                h.tables.insert(h.tables.end(), table->trapezoid.begin(), table->trapezoid.end());
            }
            if (tables_.empty()) // no cross term: both factors 1, and unused
                h.tables.assign(2 * kRow, 1.0);
            h.steps.assign(steps_.size() * C::kCols, 0.0);
            double log_p_prev = 0.0, log_c_prev = 0.0;
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                const Step &st = steps_[k];
                Real *row = h.steps.data() + k * C::kCols;
                row[C::Dt] = st.dt, row[C::SqrtDt] = st.sqdt;
                row[C::Ekt] = std::exp(-heston_.kappa * st.dt);
                row[C::Drift] = (log_p_prev - st.log_p) + (st.log_c - log_c_prev);
                log_p_prev = st.log_p, log_c_prev = st.log_c;
                row[C::Decay] = st.decay, row[C::G] = st.G_step;
                row[C::MeanX] = st.mean_x, row[C::MeanI] = st.mean_I;
                row[C::Xw] = st.x_w, row[C::Xx] = st.x_x;
                row[C::Iw] = st.i_w, row[C::Ix] = st.i_x, row[C::Ii] = st.i_i;
                row[C::JumpCell] = -1.0;
                if (st.table == kNoTable)
                    continue;
                const Table &table = *tables_[st.table];
                row[C::InvScale] = table.inv_scale;
                row[C::Table] = static_cast<Real>(2 * kRow * st.table);
                if (table.jump_cell != Table::kNoJump)
                {
                    row[C::JumpCell] = static_cast<Real>(table.jump_cell);
                    row[C::JumpPos] = table.jump_pos;
                    row[C::BelowC] = table.jump_below[0], row[C::AboveC] = table.jump_above[0];
                    row[C::BelowT] = table.jump_below[1], row[C::AboveT] = table.jump_above[1];
                }
            }
            h.inv_discount.assign(timeline_.size(), 1.0);
            h.discounts.assign(timeline_.size(), {});
            h.forwards.assign(timeline_.size(), {});
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                if (event_index_of_step_[k] < 0)
                    continue;
                const auto e = static_cast<std::size_t>(event_index_of_step_[k]);
                const Step &st = steps_[k];
                h.inv_discount[e] = std::exp(-st.log_p);
                const auto exponent = [&](const Maturity &m) // ln P(t, m | x) at x = 0
                { return m.log_p - st.log_p - 0.5 * m.G * m.G * st.y; };
                for (const Maturity &m : events_[e].discounts)
                    h.discounts[e].insert(h.discounts[e].end(), {exponent(m), m.G});
                for (std::size_t i = 0; i < events_[e].forwards.size(); ++i)
                {
                    const Maturity &m = events_[e].forwards[i];
                    h.forwards[e].insert(
                        h.forwards[e].end(),
                        {m.log_c - q_ * (defline_[e].forward_mats[i] - sim_timeline_[k]) - exponent(m), m.G});
                }
            }
            return true;
        }

        std::unique_ptr<ISimulationModel<Real>> clone() const override
        {
            return std::make_unique<HestonHullWhiteSimModel>(*this);
        }

        /// S / B = S0 e^{−qt} C(t) × a martingale on the grid (see the class comment).
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset != 0)
                return false;
            mean = s0_ * std::exp(-q_ * t + log_carry(t));
            return true;
        }

        /// The QE step matches the variance's conditional mean (Andersen 2008, eq. 17).
        bool variance_reversion(Real &kappa, Real &theta) const override
        {
            kappa = heston_.kappa, theta = heston_.theta;
            return true;
        }

        const std::vector<Real *> &parameters() const override { return no_params_; }
        const std::vector<std::string> &parameter_labels() const override { return no_labels_; }

      private:
        static constexpr std::size_t kDraws = 5;
        static constexpr std::size_t kNoTable = static_cast<std::size_t>(-1);

        struct Step;
        /// What a step's variance draw decides (variance_step).
        struct VarianceStep
        {
            double c = 0.0, s_r = 1.0; ///< ΔW_r / √dt = c z_v + s_r z_r⊥
            double mean = 0.0;         ///< the log-spot's drift over the step, ∫ r aside
            double load = 0.0;         ///< the spot's loading on z_r⊥, times √dt
            double own = 0.0;          ///< and on z_⊥
        };

        /// One step of the variance from v (updated to V') on the draw z_v,
        /// and what it fixes of the other draws' coefficients: shared by
        /// generate_path and conditional_terminal_law.
        VarianceStep variance_step(const Step &st, double &v, double z_v) const
        {
            VarianceStep out;
            // ΔW_r / √dt = c z_v + s z_r⊥, c = ρ_{v,r} × the copula's
            // correction at V (a function of the past: ΔW_r stays an exact
            // standard normal, independent of the past).
            double copula = 1.0, trapezoid = 1.0;
            if (st.table != kNoTable)
                tables_[st.table]->lookup(v, copula, trapezoid);
            out.c = std::clamp(rho_vr_ * copula, -1.0, 1.0);
            out.s_r = std::sqrt(std::max(0.0, 1.0 - out.c * out.c));
            const double v_start = v;
            double sd = 0.0; // sd² = (1 − ρ_{S,v}²) dt m2, rebuilt below
            mc::qe_variance_step(heston_, 1.0, 0.0, q_, v, st.dt, z_v, out.mean, sd);
            // The spot's part independent of v, β ∫√v dW_r⊥ + γ ∫√v dW_⊥, given
            // (V, V'): Gaussian of variance (β² + γ²) m2 dt = sd², m2 = Andersen's
            // trapezoid of ∫v / dt, and of covariance β s_vr ∫√v du with ΔW_r,
            // m1 ≈ ∫√v / dt the trapezoid scaled to its exact mean given V.
            const double m2 = 0.5 * (v_start + v);
            const double m1 = trapezoid * 0.5 * (std::sqrt(v_start) + std::sqrt(v));
            const double total = (1.0 - heston_.rho * heston_.rho) * m2;
            double load = out.s_r > 0.0 ? beta_ * s_vr_ * m1 / out.s_r : 0.0; // on z_r⊥
            const bool capped = load * load > total;
            if (capped)
                load = std::copysign(std::sqrt(total), load);
            out.load = load;
            // At the cap nothing is left for z_⊥: exactly 0, where the root of
            // total - load^2's rounding would be 1e-8 of the loading.
            out.own = capped ? 0.0 : std::sqrt(std::max(0.0, total - load * load));
            return out;
        }

        struct Step
        {
            double dt = 0.0, sqdt = 0.0, log_p = 0.0, y = 0.0;
            double log_c = 0.0; ///< ln C(t), 0 without a carry curve
            double decay = 1.0, G_step = 0.0, mean_x = 0.0, mean_I = 0.0;
            double x_w = 0.0, x_x = 0.0, i_w = 0.0, i_x = 0.0, i_i = 0.0;
            std::size_t table = kNoTable; ///< into tables_, or none (no cross term)
        };
        struct Maturity
        {
            double log_p = 0.0; ///< log P(0, maturity)
            double G = 0.0;     ///< G(t, maturity)
            double log_c = 0.0; ///< ln C(maturity) − ln C(t): the carry to a forward's maturity
        };
        struct EventMats
        {
            std::vector<Maturity> discounts, forwards;
        };

        double log_discount(Time t) const { return t > 0.0 ? std::log(rates_.discount().discount(t)) : 0.0; }
        /// ln C(t) = −∫_0^t q_c, 0 without a carry curve.
        double log_carry(Time t) const { return carry_ && t > 0.0 ? std::log(carry_->discount(t)) : 0.0; }

        void write_event(std::size_t e, Time t, double S, double v, double x, double I, double log_p, double y,
                         Scenario<Real> &path) const
        {
            Sample<Real> &smp = path[e];
            const SampleDef &def = defline_[e];
            smp.spots.assign(1, S);
            smp.numeraire = std::exp(I - log_p);
            if (def.inst_vol)
                smp.inst_vol = std::sqrt(std::max(v, 0.0));
            // lastStep*(): no closed form over the last step here, so the
            // slot is the payoff of the simulated spot (as HullWhiteEquitySimModel).
            if (!def.monitors.empty())
                mc::fill_last_step(def, smp, S, 0.0);
            // P(t, m | x) = P(0, m) / P(0, t) exp(−G x − ½ G² y(t))
            const auto zcb = [&](const Maturity &m)
            { return std::exp(m.log_p - log_p - m.G * x - 0.5 * m.G * m.G * y); };
            const EventMats &mats = events_[e];
            smp.discounts.resize(mats.discounts.size());
            for (std::size_t k = 0; k < mats.discounts.size(); ++k)
                smp.discounts[k] = zcb(mats.discounts[k]);
            smp.forwards.resize(mats.forwards.size());
            for (std::size_t k = 0; k < mats.forwards.size(); ++k)
                smp.forwards[k] = carry_ ? S * std::exp(mats.forwards[k].log_c - q_ * (def.forward_mats[k] - t)) /
                                               zcb(mats.forwards[k])
                                         : S * std::exp(-q_ * (def.forward_mats[k] - t)) / zcb(mats.forwards[k]);
        }

        Real s0_, q_;
        mc::HestonParamsT<double> heston_;
        HullWhiteCurveModel rates_;
        Time max_dt_;
        std::optional<DiscountCurve> carry_;
        double rho_vr_ = 0.0, s_vr_ = 1.0; ///< ΔW_r = ρ_{v,r} z_v + s_vr z_r⊥
        double beta_ = 0.0;                ///< W_S = ρ_{S,v} W_v + β W_r⊥ + γ W_⊥

        TimeLine timeline_, sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        bool today_event_ = false;
        std::vector<Step> steps_;
        std::vector<std::shared_ptr<const detail::HhwCouplingTable>> tables_;
        std::map<double, std::size_t> table_of_dt_;
        std::vector<EventMats> events_;
        std::vector<Real *> no_params_;
        std::vector<std::string> no_labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP
