#ifndef QM_MODELS_EQUITY_SABR_STEP_HPP
#define QM_MODELS_EQUITY_SABR_STEP_HPP

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/cev_transition.hpp"
#include "quantModeling/models/equity/path_steps.hpp"

#include <cmath>
#include <type_traits>

/**
 * @file sabr_step.hpp
 * @brief One step of SABRSimModel's exact scheme, host and device (issue #600).
 *
 * The CPU model (models/equity/sabr_sim_model.hpp, whose comment derives the
 * scheme) and the GPU path kernel (src/gpu/sabr.cu) call this same code:
 * the vol's exact lognormal step, the integrated variance, then the forward
 * conditional on the vol path by the absorbed squared-Bessel quantile
 * (models/equity/cev_transition.hpp). Templated on the number type like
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

    /// int alpha^2 dt over one step, from the vol at its two ends: the
    /// trapezoid. The one quadrature of the scheme (see the file comment).
    template <class T>
    QM_HOST_DEVICE T sabr_integrated_variance(const T &alpha, const T &alpha_next, double dt)
    {
        return 0.5 * (alpha * alpha + alpha_next * alpha_next) * dt;
    }

    /// One step of the forward, F > 0, given the vol step: the shift
    /// rho dalpha / nu of Y = F^(1-beta) / (1-beta), then the Bessel process
    /// on the clock (1 - rho^2) I (sabr_sim_model.hpp's class comment).
    template <class T>
    QM_HOST_DEVICE T forward_step(const StepConstants<T> &c, const T &F, const T &shift, const T &I, double z)
    {
        using std::exp;
        using std::pow;
        using std::sqrt;
        const Real beta = c.beta;
        if (beta == 1.0) // lognormal given the vol path
            return c.orthogonal ? T(F * exp(shift - 0.5 * I + sqrt(c.rho_bar2 * I) * z)) : T(F * exp(shift - 0.5 * I));
        const Real b1 = 1.0 - beta;
        const T Y = pow(F, b1) / b1 + shift;
        if (!(Y > 0.0)) // the correlated part alone took it to 0
            return T(0.0);
        if (!c.orthogonal) // |rho| = 1: no noise left, the drift's ODE d(Y^2) = -2c alpha^2 dt
        {
            const T X = Y * Y - beta / b1 * I;
            return X > 0.0 ? T(pow(b1 * b1 * X, 0.5 / b1)) : T(0.0);
        }
        const T tau = c.rho_bar2 * I;
        const T u = Y * Y / (2.0 * tau);
        if constexpr (std::is_same_v<T, double>)
        {
            const double s = absorbed_besq_quantile_value(u, c.index, z);
            if (!(s > 0.0))
                return 0.0;
            return pow(b1 * b1 * 2.0 * tau * s, 0.5 / b1);
        }
        else // the AAD tape: exact value, exact first derivatives (implicit function theorem)
        {
            const BesselQuantile q = absorbed_besq_quantile(mc::value_of(u), mc::value_of(c.index), z, true);
            if (!(q.s > 0.0))
                return T(0.0);
            const T s = q.s + q.ds_du * (u - mc::value_of(u)) + q.ds_dnu * (c.index - mc::value_of(c.index));
            return pow(b1 * b1 * 2.0 * tau * s, 0.5 / b1);
        }
    }

    /// One step of (F, alpha) over dt on the forward's orthogonal gaussian
    /// z_f and the vol's z_v. F = 0 is absorbing.
    template <class T>
    QM_HOST_DEVICE void step(const StepConstants<T> &c, T &F, T &alpha, double dt, double z_f, double z_v)
    {
        using std::exp;
        using std::sqrt;
        const double sqdt = sqrt(dt);
        // exact lognormal update: dalpha/alpha = nu dW2, constant nu;
        // dalpha / nu = alpha (e^x - 1) / nu, finite as nu -> 0.
        const T w = sqdt * z_v - 0.5 * c.nu * dt;
        const T x = c.nu * w;
        const T alpha_next = alpha * exp(x);
        const T dalpha_over_nu = alpha * w * exprel(x);
        const T I = sabr_integrated_variance(alpha, alpha_next, dt);
        if (F > 0.0)
            F = forward_step(c, F, T(c.rho * dalpha_over_nu), I, z_f);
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
