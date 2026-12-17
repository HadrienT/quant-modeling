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
 * issue #601), each half absorbed when its path touches 0 (its Brownian
 * bridge, issue #690). Templated on the number type like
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

    /// The probability that the correlation shift's path, a Brownian
    /// motion of variance `var` over the piece (alpha frozen) from Y_a > 0
    /// to Y_b > 0, touched 0 in between: exp(-2 Y_a Y_b / var), that of a
    /// Brownian bridge (issue #690). 0 when nothing moves (rho = 0).
    template <class T>
    QM_HOST_DEVICE T shift_crossing(const T &ya, const T &yb, const T &var)
    {
        using std::exp;
        if (!(var > 0.0))
            return T(0.0);
        return exp(-2.0 * ya * yb / var);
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
    QM_HOST_DEVICE T forward_step(const StepConstants<T> &c, const T &F, const T &shift1, const T &shift2, const T &I,
                                  double z, T &pending)
    {
        using std::erfc;
        using std::exp;
        using std::pow;
        using std::sqrt;
        const Real beta = c.beta;
        if (beta == 1.0) // lognormal given the vol path: no splitting at all
        {
            const T shift = shift1 + shift2;
            return c.orthogonal ? T(F * exp(shift - 0.5 * I + sqrt(c.rho_bar2 * I) * z)) : T(F * exp(shift - 0.5 * I));
        }
        const Real b1 = 1.0 - beta;
        const T Y0 = pow(F, b1) / b1;
        T Y = Y0 + shift1;
        if (!(Y > 0.0)) // the correlated part alone took it to 0
            return T(0.0);
        // The shift's path over each half step, a Brownian motion of
        // variance rho^2 I / 2 given the vol path (the Bessel step's
        // mid-point clock): the probability it touched 0, carried over
        // from the previous step's second half and from this first half.
        const T half_var = 0.5 * c.rho * c.rho * I;
        const T p = 1.0 - (1.0 - pending) * (1.0 - shift_crossing(Y0, Y, half_var));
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
        const T Y_end = Y + shift2;
        if (!(Y_end > 0.0))
            return T(0.0);
        pending = shift_crossing(Y, Y_end, half_var);
        return pow(b1 * Y_end, 1.0 / b1);
    }

    /// One step of (F, alpha) over dt on the forward's orthogonal gaussian
    /// z_f, the vol's increment z_v over the step and its Brownian bridge
    /// z_m at mid-step. F = 0 is absorbing. `pending` is the path's third
    /// state, 0 at its start: the probability that the last step's second
    /// half shift touched 0, which the next step decides (forward_step).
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
            F = forward_step(c, F, T(c.rho * alpha * w1 * exprel(x1)), T(c.rho * alpha_mid * w2 * exprel(x2)), I, z_f,
                             pending);
        alpha = alpha_next;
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
