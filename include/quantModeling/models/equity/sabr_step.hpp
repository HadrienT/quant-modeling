#ifndef QM_MODELS_EQUITY_SABR_STEP_HPP
#define QM_MODELS_EQUITY_SABR_STEP_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/cev_transition.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <cmath>
#include <type_traits>

/**
 * @file sabr_step.hpp
 * @brief One step of SABRSimModel's exact scheme, host and device (issue #600).
 *
 * The CPU model (models/equity/sabr_sim_model.hpp, whose comment derives the
 * scheme) and the GPU path kernel (src/gpu/sabr.cu) call this same code:
 * the vol's exact lognormal step through its mid-step bridge, the
 * integrated variance, then the forward conditional on the vol path: half
 * the correlation shift, the absorbed squared-Bessel quantile
 * (models/equity/cev_transition.hpp), the other half (Strang splitting,
 * issue #601), each half absorbed when its path touches 0 (issue #690),
 * which it does exactly when the vol's Brownian bridge meets a line
 * (issue #718). Templated on the number type like
 * path_steps.hpp: double on both sides, aad::Number on the CPU only.
 *
 * The integrated variance int alpha^2 dt has one home,
 * sabr_integrated_variance below: a change of its quadrature (issue #601)
 * goes there and reaches both devices, and the CPU/GPU agreement test
 * (tests/gpu/testGpuSabr.cpp) checks that they still follow the same path.
 */
namespace quantModeling::sabr_detail
{
    /// What a step needs beyond the state: from (rho, nu, beta), once per path.
    template <class T>
    struct StepConstants
    {
        T rho, nu;
        T rho_bar2;      ///< 1 - rho^2
        T index;         ///< the Bessel index (2 - delta) / 2 of the forward's step
        Real beta;       ///< a structural constant, not a risk factor
        bool orthogonal; ///< rho_bar2 > 0: some noise is left for the forward
    };

    template <class T>
    QM_HOST_DEVICE StepConstants<T> step_constants(const T &rho, const T &nu, Real beta)
    {
        StepConstants<T> c{rho, nu, 1.0 - rho * rho, T(0.0), beta, false};
        c.orthogonal = mc::value_of(c.rho_bar2) > 0.0;
        if (c.orthogonal && beta < 1.0)
            c.index = 0.5 + beta / (2.0 * (1.0 - beta) * c.rho_bar2);
        return c;
    }

    /// (e^x - 1) / x, by its series near 0 (where the difference cancels).
    template <class T>
    QM_HOST_DEVICE T exprel(const T &x)
    {
        using std::exp;
        const double xd = mc::value_of(x);
        if ((xd < 0.0 ? -xd : xd) < 0.05)
            return 1.0 + x * (1.0 / 2.0 +
                              x * (1.0 / 6.0 +
                                   x * (1.0 / 24.0 +
                                        x * (1.0 / 120.0 +
                                             x * (1.0 / 720.0 +
                                                  x * (1.0 / 5040.0 + x * (1.0 / 40320.0 + x / 362880.0)))))));
        return (exp(x) - 1.0) / x;
    }

    /// int alpha^2 dt over one step, given the vol at its start, middle
    /// and end: the one quadrature of the scheme (see the file comment).
    /// For beta < 1 the Bessel step is the split's middle operator, alpha
    /// frozen at mid-step: the mid-point rule, the closest of the three
    /// tried on BENCHOP-SLV set II (Simpson's rule and the trapezoid are 1.6
    /// and 3 times as far off at 1/2; issue #601, the numbers in
    /// sabr_sim_model.hpp's class comment). beta = 1, lognormal given the
    /// vol path and not split, takes Simpson's rule.
    template <class T>
    QM_HOST_DEVICE T sabr_integrated_variance(const T &alpha, const T &alpha_mid, const T &alpha_next, double dt,
                                              Real beta)
    {
        if (beta == 1.0)
            return (alpha * alpha + 4.0 * alpha_mid * alpha_mid + alpha_next * alpha_next) * (dt / 6.0);
        return alpha_mid * alpha_mid * dt;
    }

    /// -log(1 - e) / e, by its series near 0 (where the quotient cancels).
    template <class T>
    QM_HOST_DEVICE T neg_log1m_over(const T &e)
    {
        using std::log;
        const double ed = mc::value_of(e);
        if ((ed < 0.0 ? -ed : ed) < 0.05)
            return 1.0 + e * (1.0 / 2.0 +
                              e * (1.0 / 3.0 +
                                   e * (1.0 / 4.0 +
                                        e * (1.0 / 5.0 +
                                             e * (1.0 / 6.0 +
                                                  e * (1.0 / 7.0 + e * (1.0 / 8.0 + e * (1.0 / 9.0 + e / 10.0))))))));
        return -log(1.0 - e) / e;
    }

    /// One half of the correlation shift: the shift itself, rho (alpha_b -
    /// alpha_a) / nu, and the vol at the half's two ends.
    template <class T>
    struct ShiftHalf
    {
        T shift, alpha_a, alpha_b;
    };

    /// The probability that the correlation shift's path touched 0 over a
    /// half step of length h, from Y_a > 0 to Y_b = Y_a + shift > 0 (issue
    /// #718). Given the vol path the shift's path is Y_t = Y_a + rho (alpha_t
    /// - alpha_a) / nu, a function of the vol alone: it touches 0 exactly
    /// when alpha_t reaches alpha_a - nu Y_a / rho, that is when W2(t) -
    /// W2(a) meets the line l(t) = l_a + nu (t - a) / 2 (ln alpha_t = ln
    /// alpha_a + nu (W2(t) - W2(a)) - nu^2 (t - a) / 2). The vol's path
    /// between its two known points is a Brownian bridge, and a Brownian
    /// bridge meets a line with the probability it meets a level, exp(-2 l_a
    /// l_b / h), l_a and l_b the line's distances to the bridge's two ends
    /// (kbase arxiv-1906.11002 eq. 2.4, Gerstner, Harrach & Roth 2019;
    /// beaglehole-et-al-1997-going-extremes-correcting-simulation: the
    /// bridge minus the line is again a Brownian bridge). In the vol, those
    /// distances are L_a = ln(1 - e_a) / nu with e_a = nu Y_a / (rho
    /// alpha_a), and likewise L_b at the half's end (Y_b, alpha_b): p =
    /// exp(-2 L_a L_b / h), L = -Y / (rho alpha) (-ln(1 - e) / e). The
    /// barrier is out of reach when rho > 0 and e_a >= 1 (the vol would
    /// have to fall to 0), and nothing moves at rho = 0. As nu -> 0, L ->
    /// -Y / (rho alpha) and p -> exp(-2 Y_a Y_b / (rho^2 alpha^2 h)), the
    /// bridge of a Brownian shift: issue #690's form, which froze the vol
    /// over the half step and so left the absorbed mass of Antonov-Spector's
    /// table 10 7.7e-4 short at 1/5, an error of first order in the step.
    template <class T>
    QM_HOST_DEVICE T shift_crossing(const T &ya, const T &yb, const ShiftHalf<T> &half, const T &rho, const T &nu,
                                    double h)
    {
        using std::exp;
        const double r = mc::value_of(rho);
        if (!(r != 0.0) || !(h > 0.0))
            return T(0.0);
        // Out of reach of a double: -ln(1 - e) / e >= 1 / (1 + |e|) when rho
        // < 0 and >= 1 when rho > 0, so L_a L_b >= Y_a Y_b / ((|rho| alpha_a
        // + nu Y_a)(|rho| alpha_b + nu Y_b)) (the nu terms for rho < 0
        // only); past exp(-750) the probability is 0 in double, and the
        // logarithms are not taken (the same bits as taking them).
        const double ar = r < 0.0 ? -r : r, n = r < 0.0 ? mc::value_of(nu) : 0.0;
        const double ya_d = mc::value_of(ya), yb_d = mc::value_of(yb);
        const double bound = ya_d * yb_d /
                             ((ar * mc::value_of(half.alpha_a) + n * ya_d) * (ar * mc::value_of(half.alpha_b) + n * yb_d));
        if (2.0 * bound > 750.0 * h)
            return T(0.0);
        const T ea = nu * ya / (rho * half.alpha_a), eb = nu * yb / (rho * half.alpha_b);
        if (!(ea < 1.0) || !(eb < 1.0)) // rho > 0: the vol would have to reach 0
            return T(0.0);
        const T La = -ya / (rho * half.alpha_a) * neg_log1m_over(ea);
        const T Lb = -yb / (rho * half.alpha_b) * neg_log1m_over(eb);
        const T p = exp(-2.0 * La * Lb / h);
        return p < 1.0 ? p : T(1.0);
    }

    /// One step of the forward, F > 0, given the vol step: the first half
    /// of the correlated shift of Y = F^(1-beta) / (1-beta), the Bessel
    /// process on the clock (1 - rho^2) I, then the second half (Strang
    /// splitting, sabr_sim_model.hpp's class comment). F = 0 is absorbing,
    /// including when either half of the shift takes Y below 0, or when
    /// its path touched 0 in between (issue #690): `pending` carries in the
    /// probability that the previous step's second half touched 0, and out
    /// this step's. Both are decided on this step's own draw z, before the
    /// Bessel step: its uniform Phi(z) below p = 1 - (1 - pending)(1 -
    /// first half's) absorbs, and above it is mapped back onto (0, 1),
    /// (Phi(z) - p) / (1 - p), the Bessel step's draw. Exact in law, no
    /// extra draw, and still monotone in z (absorbed draws at the bottom,
    /// where the Bessel quantile starts at its own atom at 0).
    template <class T>
    QM_HOST_DEVICE T forward_step(const StepConstants<T> &c, const T &F, const ShiftHalf<T> &half1,
                                  const ShiftHalf<T> &half2, double h, const T &I, double z, T &pending)
    {
        using std::erfc;
        using std::exp;
        using std::pow;
        using std::sqrt;
        const Real beta = c.beta;
        if (beta == 1.0) // lognormal given the vol path: no splitting at all
        {
            const T shift = half1.shift + half2.shift;
            return c.orthogonal ? T(F * exp(shift - 0.5 * I + sqrt(c.rho_bar2 * I) * z)) : T(F * exp(shift - 0.5 * I));
        }
        const Real b1 = 1.0 - beta;
        const T Y0 = pow(F, b1) / b1;
        T Y = Y0 + half1.shift;
        if (!(Y > 0.0)) // the correlated part alone took it to 0
            return T(0.0);
        // The probability that the shift's path touched 0, carried over
        // from the previous step's second half and from this first half.
        const T p = 1.0 - (1.0 - pending) * (1.0 - shift_crossing(Y0, Y, half1, c.rho, c.nu, h));
        pending = T(0.0);
        const double pd = mc::value_of(p);
        // z's uniform Phi(z) (or its complement above 0, where Phi(z) loses
        // digits) and, past the absorbed share p, the Bessel step's draw.
        // p is exactly 0 away from 0 (the exponential underflows): z as is.
        double zb = z;
        if (pd > 0.0)
        {
            const bool upper = z > 0.0;
            const double tail = 0.5 * erfc((upper ? z : -z) / 1.4142135623730950488);
            if (upper ? tail >= 1.0 - pd : tail <= pd)
                return T(0.0);
            zb = upper ? -inverse_normal_cdf(tail / (1.0 - pd)) : inverse_normal_cdf((tail - pd) / (1.0 - pd));
        }
        if (!c.orthogonal) // |rho| = 1: no noise left, the drift's ODE d(Y^2) = -2c alpha^2 dt
        {
            const T X = Y * Y - beta / b1 * I;
            if (!(X > 0.0))
                return T(0.0);
            Y = sqrt(X);
        }
        else
        {
            const T tau = c.rho_bar2 * I;
            const T u = Y * Y / (2.0 * tau);
            if constexpr (std::is_same_v<T, double>)
            {
                const double s = absorbed_besq_quantile_value(u, c.index, zb);
                if (!(s > 0.0))
                    return 0.0;
                Y = sqrt(2.0 * tau * s);
            }
            else // the AAD tape: exact value, exact first derivatives (implicit function theorem)
            {
                const BesselQuantile q = absorbed_besq_quantile(mc::value_of(u), mc::value_of(c.index), zb, true);
                if (!(q.s > 0.0))
                    return T(0.0);
                T s = q.s + q.ds_du * (u - mc::value_of(u)) + q.ds_dnu * (c.index - mc::value_of(c.index));
                if (pd > 0.0)
                {
                    // zb's move with p: dzb/dp = -(1 - Phi(zb)) / ((1 - p) phi(zb)).
                    const double phi_b = exp(-0.5 * zb * zb) * 0.39894228040143267794;
                    const double dzb_dp = -0.5 * erfc(zb / 1.4142135623730950488) / ((1.0 - pd) * phi_b);
                    s = s + (q.ds_dz * dzb_dp) * (p - pd);
                }
                Y = sqrt(2.0 * tau * s);
            }
        }
        const T Y_end = Y + half2.shift;
        if (!(Y_end > 0.0))
            return T(0.0);
        pending = shift_crossing(Y, Y_end, half2, c.rho, c.nu, h);
        return pow(b1 * Y_end, 1.0 / b1);
    }

    /// One step of (F, alpha) over dt on the forward's orthogonal gaussian
    /// z_f, the vol's increment z_v over the step and its Brownian bridge
    /// z_m at mid-step. F = 0 is absorbing. `pending` is the path's third
    /// state, 0 at its start: the probability that the last step's second
    /// half shift touched 0, which the next step decides (forward_step), or
    /// decide_pending at a date the path is observed.
    template <class T>
    QM_HOST_DEVICE void step(const StepConstants<T> &c, T &F, T &alpha, T &pending, double dt, double z_f, double z_v,
                             double z_m)
    {
        using std::exp;
        using std::sqrt;
        const double sqdt = sqrt(dt);
        // exact lognormal updates, dalpha/alpha = nu dW2 with constant nu,
        // to mid-step (W2 at dt/2 given W2 at dt: the bridge, variance dt/4)
        // and on to the step's end; each half's dalpha / nu = alpha (e^x -
        // 1) / nu, finite as nu -> 0.
        const double W = sqdt * z_v, W_mid = 0.5 * W + 0.5 * sqdt * z_m;
        const T w1 = W_mid - 0.25 * c.nu * dt, w2 = (W - W_mid) - 0.25 * c.nu * dt;
        const T x1 = c.nu * w1, x2 = c.nu * w2;
        const T alpha_mid = alpha * exp(x1);
        const T alpha_next = alpha_mid * exp(x2);
        const T I = sabr_integrated_variance(alpha, alpha_mid, alpha_next, dt, c.beta);
        if (F > 0.0)
            F = forward_step(c, F, ShiftHalf<T>{T(c.rho * alpha * w1 * exprel(x1)), alpha, alpha_mid},
                             ShiftHalf<T>{T(c.rho * alpha_mid * w2 * exprel(x2)), alpha_mid, alpha_next}, 0.5 * dt, I, z_f,
                             pending);
        alpha = alpha_next;
    }

    /// At a date the path is observed: decide the last half shift's chance
    /// of having touched 0 (`pending`, otherwise decided by the next step's
    /// z_f) on the step's fourth draw z_e, so that the observed forward is
    /// absorbed with its exact probability (issue #718; before, 1.1e-5 of
    /// the mass at 1/50 on Antonov-Spector's table 10 was left alive at the
    /// last date, an error of first order in the step). Unlike the next
    /// step's draw, this decision is not continuous in the parameters: a
    /// path it absorbs jumps from F to 0. F is then within a few sqrt(rho^2
    /// alpha^2 dt / 2) of 0 in the Bessel variable (else `pending`
    /// underflows), so the pathwise derivatives leave out a term of the
    /// order of that F times the chance's own derivative, on 1e-5 of the
    /// paths at 1/50.
    template <class T>
    QM_HOST_DEVICE void decide_pending(T &F, T &pending, double z_e)
    {
        using std::erfc;
        const double pd = mc::value_of(pending);
        pending = T(0.0);
        if (pd > 0.0 && F > 0.0 && 0.5 * erfc(-z_e / 1.4142135623730950488) < pd)
            F = T(0.0);
    }

    /// The lognormal-equivalent instantaneous vol alpha F^(beta - 1): d ln F
    /// = alpha F^(beta - 1) dW1; F = 0 is absorbing, no vol left.
    template <class T>
    QM_HOST_DEVICE T inst_vol(const T &F, const T &alpha, Real beta)
    {
        using std::pow;
        return F > 0.0 ? T(alpha * pow(F, beta - 1.0)) : T(0.0);
    }
} // namespace quantModeling::sabr_detail

#endif // QM_MODELS_EQUITY_SABR_STEP_HPP
