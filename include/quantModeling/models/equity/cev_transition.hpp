#ifndef QM_MODELS_EQUITY_CEV_TRANSITION_HPP
#define QM_MODELS_EQUITY_CEV_TRANSITION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/special_functions.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

/**
 * @file cev_transition.hpp
 * @brief The exact transition of a squared Bessel process absorbed at 0, by
 *        inversion of its distribution function (issue #499).
 *
 * A CEV forward dF = sigma F^beta dW (beta < 1), absorbed at 0, is a Bessel
 * process in Y = F^(1-beta) / (1-beta) and a squared Bessel process in
 * X = Y^2 (Schroder 1989; Jeanblanc, Yor & Chesney 2009, ch. 6). Over a
 * clock tau, with u = X_0 / (2 tau), s = X_tau / (2 tau) and the index
 * nu = (2 - delta) / 2 > 0 of the dimension delta < 2, the law of s is an
 * atom Q(nu, u) at 0 (the absorbed paths, Q the regularised upper
 * incomplete gamma function) and, on s > 0, the density
 *
 *   g(s) = e^(-u-s) (u/s)^(nu/2) I_nu(2 sqrt(u s))
 *        = sum_{n>=0} w_n t_n(s),  w_n = e^-u u^(n+nu) / Gamma(n+nu+1),  t_n(s) = e^-s s^n / n!,
 *
 * so that P(s' > s) = sum_k t_k(s) W_k, W_k = sum_{n>=k} w_n, and
 * P(0 < s' <= s) = sum_k t_k(s) V_k, V_k = sum_{n<k} w_n: the mixture
 * behind Schroder's CEV price (tests/support/sabr_oracle.hpp), here read as
 * a law. Chen, Oosterlee & van der Weide (2012) sample the same law.
 *
 * absorbed_besq_quantile(u, nu, z) returns the s whose distribution function
 * is Phi(z): one gaussian per step and a monotone map, so that a Sobol
 * point, a Brownian bridge and the multilevel engine's summed increments
 * keep their meaning. The distribution function is evaluated to rounding in
 * one of two ways:
 *
 *  - u < kAsymptoticU (or nu^2 too large for the expansion below): the
 *    sums above, over the weights w_n that matter (from their mode
 *    outwards, normalised by their total P(nu, u)) and the Poisson terms
 *    t_k that matter, by recurrences: one exp per evaluation, one
 *    incomplete gamma per call (the atom);
 *  - u large: in y = sqrt(s), the density is (1/sqrt(pi)) e^(-(y'-y)^2)
 *    (y/y')^(nu-1/2) H(2 y y'), H the Hankel expansion of sqrt(2 pi z)
 *    e^-z I_nu(z) (Abramowitz & Stegun 9.7.1), expanded in powers of
 *    y' - y and integrated term by term against the gaussian: Gil, Segura &
 *    Temme (2014) compute the Marcum Q function the same way for large
 *    arguments. What it leaves out, the atom at 0 and the mass of y' < 0,
 *    is of order e^-u, 4e-18 at the switch. Draws beyond |z| = sqrt(u)/2
 *    (y' too far from y for the expansion) take the mixture.
 *
 * Newton's iteration, safeguarded by bisection, solves for y' = sqrt(s),
 * from the gaussian quantile plus the Bessel drift (3 to 4 evaluations); the
 * lower half (z <= 0) works on the distribution function and the upper half
 * on its complement, so that neither tail loses digits. It stops after a
 * step of at most 1e-8 (relative to max(y, 1)), the error left being at
 * rounding: a fixed rule, so the same inputs give the same bits.
 *
 * Accuracy, against the library's non-central chi-square (summed from
 * incomplete gammas) for |z| <= 5.5: the probability of the returned s is
 * Phi(z) to 1e-11 in z. Beyond (probabilities below 4e-8), the windows'
 * cut at 1e-18 of their mass limits it to an absolute 1e-18. Cost, one
 * call: 0.3 to 0.7 us for u >= 400, 1.5 to 3 us for u between 5 and 70
 * (the server under load).
 *
 * Derivatives (for the AAD tape): ds/du and ds/dnu at the solution, by the
 * implicit function theorem, ds/dtheta = -(dC/dtheta) / g, with closed forms
 * of dC/du and dC/dnu (in each evaluator below). An absorbed draw has zero
 * derivatives: its s stays 0 under a small move of u or nu, and the atom's
 * edge moves continuously (the distribution function has no jump at 0+), so
 * the pathwise derivative has no missing term.
 */
namespace quantModeling
{
    struct BesselQuantile
    {
        Real s = 0.0;      ///< X_tau / (2 tau); 0 when absorbed
        Real ds_du = 0.0;  ///< d s / d u at fixed z and nu
        Real ds_dnu = 0.0; ///< d s / d nu at fixed z and u
    };

    namespace cev_detail
    {
        constexpr Real kSqrtPi = 1.772453850905516027298167483341145183;
        constexpr Real kLnSqrt2Pi = 0.918938533204672741780329736405617640;
        constexpr Real kSqrt2 = 1.414213562373095048801688724209698079;

        /// From this u on, the large-argument expansion (if nu^2 allows it).
        constexpr Real kAsymptoticU = 40.0;
        constexpr Real kEps = 1e-18; ///< a term below kEps times the sum is dropped

        /// log(1 + t) - t, by its series where the two cancel.
        inline Real log1pmx(Real t)
        {
            if (std::abs(t) > 0.5)
                return std::log1p(t) - t;
            Real term = t, sum = 0.0;
            for (int n = 2; n < 200; ++n)
            {
                term *= -t;
                const Real add = term / n;
                sum += add;
                if (std::abs(add) <= 1e-17 * std::abs(sum))
                    break;
            }
            return sum;
        }

        /// ln Gamma(a) - [(a - 1/2) ln a - a + ln(2 pi) / 2], a >= 10.
        inline Real stirling_remainder(Real a)
        {
            const Real ia = 1.0 / a, ia2 = ia * ia;
            return ia * (1.0 / 12.0 +
                         ia2 * (-1.0 / 360.0 +
                                ia2 * (1.0 / 1260.0 +
                                       ia2 * (-1.0 / 1680.0 +
                                              ia2 * (1.0 / 1188.0 + ia2 * (-691.0 / 360360.0 + ia2 / 156.0))))));
        }

        /// ln t_n(s) = ln(e^-s s^n / n!), n >= 0, s > 0, without the
        /// cancellation of n ln s against ln n! for large n.
        inline Real log_poisson(Real n, Real s)
        {
            if (n < 10.0)
                return n * std::log(s) - s - std::lgamma(n + 1.0);
            return n * log1pmx((s - n) / n) - 0.5 * std::log(n) - kLnSqrt2Pi - stirling_remainder(n);
        }

        /// The digamma function, x > 0: recurrence up to 10, then the
        /// asymptotic series.
        inline Real digamma(Real x)
        {
            Real shift = 0.0;
            while (x < 10.0)
            {
                shift -= 1.0 / x;
                x += 1.0;
            }
            const Real ix2 = 1.0 / (x * x);
            return shift + std::log(x) - 0.5 / x -
                   ix2 * (1.0 / 12.0 - ix2 * (1.0 / 120.0 - ix2 * (1.0 / 252.0 - ix2 * (1.0 / 240.0 - ix2 / 132.0))));
        }

        /// Per-thread scratch: a model's clone runs on one thread.
        struct Scratch
        {
            std::vector<Real> w, V, W, D, t, down, up, r, r_y, r_nu, mom, recip;

            /// 1 / k for k < n (recip[0] unused): the Poisson recurrences
            /// multiply instead of dividing.
            const Real *reciprocals(std::size_t n)
            {
                if (recip.size() < n)
                {
                    const std::size_t from = std::max<std::size_t>(recip.size(), 1);
                    recip.resize(std::max(n, 2 * recip.size()), 0.0);
                    for (std::size_t k = from; k < recip.size(); ++k)
                        recip[k] = 1.0 / static_cast<Real>(k);
                }
                return recip.data();
            }
        };
        inline Scratch &scratch()
        {
            thread_local Scratch s;
            return s;
        }

        /// The law of s by the mixture (small u).
        class Mixture
        {
          public:
            Real u, nu, p0, survival; // survival = 1 - p0 = P(nu, u)
            long n_lo = 0, n_hi = 0;  // the weights' window

            Mixture(Real u_, Real nu_, bool want_derivatives, Scratch &sc)
                : u(u_), nu(nu_), sc_(sc)
            {
                // One incomplete gamma, on its small side; the other side by
                // difference (the library's own split).
                if (u < nu + 1.0)
                {
                    survival = regularized_gamma_p(nu, u);
                    p0 = 1.0 - survival;
                }
                else
                {
                    p0 = regularized_gamma_q(nu, u);
                    survival = 1.0 - p0;
                }
                // w_{n+1} / w_n = u / (n + nu + 1): the mode is the first n
                // where it falls below 1. Relative weights, then normalised.
                const long mode = std::max(0L, static_cast<long>(std::ceil(u - nu - 1.0)));
                std::vector<Real> &down = sc_.down, &up = sc_.up;
                down.clear();
                up.clear();
                Real total = 1.0, wv = 1.0;
                const Real inv_u = 1.0 / u;
                for (long n = mode; n > 0; --n)
                {
                    wv *= (static_cast<Real>(n) + nu) * inv_u; // w_{n-1} / w_n
                    if (wv < kEps * total)
                        break;
                    total += wv;
                    down.push_back(wv);
                }
                wv = 1.0;
                for (long n = mode;; ++n)
                {
                    wv *= u / (static_cast<Real>(n) + nu + 1.0); // w_{n+1} / w_n
                    if (wv < kEps * total)
                        break;
                    total += wv;
                    up.push_back(wv);
                }
                n_lo = mode - static_cast<long>(down.size());
                n_hi = mode + static_cast<long>(up.size());
                const std::size_t m = down.size() + 1 + up.size(), im = down.size();
                std::vector<Real> &w = sc_.w;
                w.resize(m);
                const Real scale = survival / total;
                w[im] = scale;
                for (std::size_t i = 0; i < down.size(); ++i)
                    w[im - 1 - i] = down[i] * scale;
                for (std::size_t i = 0; i < up.size(); ++i)
                    w[im + 1 + i] = up[i] * scale;
                // V_k = sum_{n<k} w_n and W_k = sum_{n>=k} w_n, k = n_lo..n_hi+1,
                // each summed from its own small end.
                sc_.V.resize(m + 1);
                sc_.W.resize(m + 1);
                sc_.V[0] = 0.0;
                for (std::size_t i = 0; i < m; ++i)
                    sc_.V[i + 1] = sc_.V[i] + w[i];
                sc_.W[m] = 0.0;
                for (std::size_t i = m; i-- > 0;)
                    sc_.W[i] = sc_.W[i + 1] + w[i];
                if (want_derivatives)
                {
                    // D_k = sum_{n>=k} w_n (ln u - psi(n + nu + 1)): dC/dnu
                    // = -sum_k t_k D_k, since dw_n/dnu = w_n (ln u - psi).
                    sc_.D.assign(m + 1, 0.0);
                    const Real lu = std::log(u);
                    Real psi = digamma(static_cast<Real>(n_hi) + nu + 1.0);
                    for (std::size_t i = m; i-- > 0;)
                    {
                        sc_.D[i] = sc_.D[i + 1] + w[i] * (lu - psi);
                        psi -= 1.0 / (static_cast<Real>(n_lo + static_cast<long>(i)) + nu); // psi(x - 1)
                    }
                }
            }

            /// lower: P(0 < s' <= s) = sum_k t_k V_k; upper: P(s' > s) =
            /// sum_k t_k W_k; and the density g(s) = sum_n w_n t_n.
            void evaluate(Real s, bool lower, Real &value, Real &density)
            {
                fill_window(s);
                const std::vector<Real> &t = sc_.t, &w = sc_.w;
                const std::vector<Real> &c = lower ? sc_.V : sc_.W;
                const std::size_t m = w.size();
                value = t[m] * c[m];
                density = 0.0;
                for (std::size_t i = 0; i < m; ++i)
                {
                    value += t[i] * c[i];
                    density += w[i] * t[i];
                }
                // Outside the window the coefficient is constant: 0, or the
                // total, on k > n_hi + 1 (lower) or k < n_lo (upper).
                value += survival * (lower ? tail_up(s) : tail_down(s));
                s_ = s;
            }

            /// dC/du = -sum_{n>=-1} w_n t_{n+1} (w_-1 = w_0 nu / u) and
            /// dC/dnu = -sum_k t_k D_k, at the s of the last evaluate.
            void derivatives(Real &dC_du, Real &dC_dnu) const
            {
                const std::vector<Real> &t = sc_.t, &w = sc_.w;
                const std::size_t m = w.size();
                dC_du = 0.0;
                dC_dnu = 0.0;
                for (std::size_t i = 0; i < m; ++i)
                    dC_du -= w[i] * t[i + 1];
                if (n_lo == 0)
                    dC_du -= w[0] * nu / u * t[0];
                for (std::size_t i = 0; i <= m; ++i)
                    dC_dnu -= t[i] * sc_.D[i];
                dC_dnu -= tail_down(s_) * sc_.D[0]; // k < n_lo: D_k = D_{n_lo}
            }

          private:
            Scratch &sc_;
            Real s_ = 0.0; ///< the s of the last evaluate

            /// t_k(s), k = n_lo..n_hi+1, from the k nearest the Poisson mode
            /// outwards: each recurrence then runs downhill and an underflow
            /// at the far end of the window loses nothing.
            void fill_window(Real s)
            {
                std::vector<Real> &t = sc_.t;
                const long top = n_hi + 1;
                t.resize(static_cast<std::size_t>(top - n_lo + 1));
                const Real *inv = sc_.reciprocals(static_cast<std::size_t>(top) + 1) + n_lo; // inv[i] = 1 / (n_lo + i)
                const long c = std::clamp(static_cast<long>(std::floor(s)), n_lo, top);
                const std::size_t ic = static_cast<std::size_t>(c - n_lo);
                const Real inv_s = 1.0 / s;
                t[ic] = std::exp(log_poisson(static_cast<Real>(c), s));
                for (std::size_t i = ic; i + 1 < t.size(); ++i)
                    t[i + 1] = t[i] * s * inv[i + 1];
                for (std::size_t i = ic; i > 0; --i)
                    t[i - 1] = t[i] * static_cast<Real>(n_lo + static_cast<long>(i)) * inv_s;
            }

            /// sum_{k > n_hi + 1} t_k(s).
            Real tail_up(Real s) const
            {
                const long k0 = n_hi + 2;
                if (s > static_cast<Real>(k0)) // the Poisson mode is past the window
                    return regularized_gamma_p(static_cast<Real>(k0), s);
                Real tk = sc_.t.back(), sum = 0.0;
                for (long k = k0;; ++k)
                {
                    tk *= s / static_cast<Real>(k);
                    sum += tk;
                    if (tk <= kEps * sum || tk == 0.0)
                        return sum;
                }
            }

            /// sum_{k < n_lo} t_k(s).
            Real tail_down(Real s) const
            {
                if (n_lo == 0)
                    return 0.0;
                if (s < static_cast<Real>(n_lo - 1)) // the Poisson mode is below the window
                    return regularized_gamma_q(static_cast<Real>(n_lo), s);
                Real tk = sc_.t.front(), sum = 0.0;
                for (long k = n_lo; k > 0; --k)
                {
                    tk *= static_cast<Real>(k) / s; // t_{k-1}
                    sum += tk;
                    if (tk <= kEps * sum || tk == 0.0)
                        break;
                }
                return sum;
            }
        };

        /// The law of y' = sqrt(s) for large u, in w = y' - y: density
        /// e^(-w^2) sum_j r_j w^j / sqrt(pi).
        class Asymptotic
        {
          public:
            Real y, nu;

            Asymptotic(Real u, Real nu_, bool want_derivatives, Scratch &sc)
                : y(std::sqrt(u)), nu(nu_), sc_(sc)
            {
                // Hankel: H(z) = sum_k (-1)^k a_k z^-k, a_k = prod_{i<=k}
                // (4 nu^2 - (2i-1)^2) / (8 i). At z = 2 y y' = 2u (1 + eps),
                // eps = w / y: b_k = (-1)^k a_k (2u)^-k and, with m = nu - 1/2,
                // R(w) = (1 + eps)^-m H = sum_k b_k (1 + eps)^-(m + k).
                constexpr int kMaxK = 64, kMaxJ = 96;
                Real b[kMaxK], db[kMaxK]; // b_k and d b_k / d nu
                int K = 0;
                {
                    Real a = 1.0, da = 0.0, pw = 1.0; // a_k, d a_k / d nu, (-1 / 2u)^k
                    const Real step = -0.5 / u;
                    for (int k = 0; k < kMaxK; ++k)
                    {
                        b[k] = a * pw;
                        db[k] = da * pw;
                        K = k + 1;
                        const Real size = std::abs(b[k]) + (want_derivatives ? std::abs(db[k]) : 0.0);
                        if (k > 0 && size < 1e-19)
                            break;
                        const Real f = 4.0 * nu * nu - (2.0 * k + 1.0) * (2.0 * k + 1.0);
                        da = (da * f + a * 8.0 * nu) / (8.0 * (k + 1));
                        a = a * f / (8.0 * (k + 1));
                        pw *= step;
                    }
                }
                // (1 + eps)^-p = sum_j (-1)^j (p)_j / j! eps^j, so
                // r_j = (-1)^j y^-j / j! sum_k b_k (m + k)_j. The integrals
                // against the gaussian grow as Gamma((j+1)/2): the series is
                // cut where the k = 0 row times that falls below 1e-19, plus a
                // margin for the rows k >= 1 (smaller by (nu^2 / 2u)^k).
                static const auto half_gamma = []
                {
                    std::vector<Real> g(kMaxJ); // Gamma((j + 1) / 2)
                    for (int j = 0; j < kMaxJ; ++j)
                        g[static_cast<std::size_t>(j)] = std::tgamma(0.5 * (j + 1.0));
                    return g;
                }();
                const Real m = nu - 0.5;
                // The series is asymptotic: past j ~ 2u its terms grow again
                // (their floor is e^-u), so it also stops where they turn.
                int J = kMaxJ;
                {
                    Real poch = 1.0, scale = 1.0, previous = 1.0;
                    for (int j = 0; j < kMaxJ; ++j)
                    {
                        // |(m)_j| <= (|m| + 1)_j bounds the rows k >= 1 too, up to b_k
                        const Real size = std::abs(scale) * poch * half_gamma[static_cast<std::size_t>(j)];
                        if (j >= 8 && ((size < 1e-19 && previous < 1e-19) || size > previous))
                        {
                            J = j;
                            break;
                        }
                        previous = size;
                        poch *= std::abs(m) + 1.0 + j;
                        scale *= -1.0 / (y * (j + 1.0));
                    }
                }
                std::vector<Real> &r = sc_.r, &r_y = sc_.r_y, &r_nu = sc_.r_nu;
                Real scales[kMaxJ]; // (-1)^j y^-j / j!
                {
                    const Real *inv = sc_.reciprocals(static_cast<std::size_t>(J) + 1);
                    const Real minus_inv_y = -1.0 / y;
                    scales[0] = 1.0;
                    for (int j = 1; j < J; ++j)
                        scales[j] = scales[j - 1] * minus_inv_y * inv[j];
                }
                r.assign(static_cast<std::size_t>(J), 0.0);
                r_y.assign(want_derivatives ? static_cast<std::size_t>(J) : 0, 0.0);
                r_nu.assign(want_derivatives ? static_cast<std::size_t>(J) : 0, 0.0);
                for (int k = 0; k < K; ++k)
                {
                    const Real p = m + k;
                    Real poch = b[k]; // b_k (p)_j
                    if (!want_derivatives)
                        for (int j = 0; j < J; ++j)
                        {
                            r[static_cast<std::size_t>(j)] += scales[j] * poch;
                            poch *= p + j;
                        }
                    else
                    {
                        const Real inv_y = 1.0 / y;
                        Real raw = 1.0, draw = 0.0; // (p)_j and d (p)_j / dp
                        for (int j = 0; j < J; ++j)
                        {
                            const std::size_t jj = static_cast<std::size_t>(j);
                            const Real c = scales[j] * b[k] * raw;
                            r[jj] += c;
                            r_y[jj] -= (j + 2.0 * k) * inv_y * c;
                            r_nu[jj] += scales[j] * (db[k] * raw + b[k] * draw);
                            draw = draw * (p + j) + raw;
                            raw *= p + j;
                        }
                    }
                }
                sc_.mom.assign(static_cast<std::size_t>(J), 0.0);
            }

            /// lower: P(y' <= y + w); upper: P(y' > y + w); and the density
            /// in y' at y + w.
            void evaluate(Real w, bool lower, Real &value, Real &density)
            {
                // M_j = int_{-inf}^w e^(-v^2) v^j dv / sqrt(pi) (lower) or the
                // integral over (w, inf) (upper), by the recurrence
                // M_j = -/+ w^(j-1) e^(-w^2) / (2 sqrt(pi)) + (j-1)/2 M_{j-2},
                // whose terms share a sign on each side (no cancellation).
                std::vector<Real> &mom = sc_.mom;
                const std::vector<Real> &r = sc_.r;
                const std::size_t J = mom.size();
                const Real g = std::exp(-w * w) / kSqrtPi, e = (lower ? -0.5 : 0.5) * g;
                mom[0] = 0.5 * std::erfc(lower ? -w : w);
                if (J > 1)
                    mom[1] = e;
                Real pw = w;
                for (std::size_t j = 2; j < J; ++j)
                {
                    mom[j] = pw * e + 0.5 * static_cast<Real>(j - 1) * mom[j - 2];
                    pw *= w;
                }
                value = 0.0;
                Real poly = 0.0;
                for (std::size_t j = J; j-- > 0;)
                {
                    value += r[j] * mom[j];
                    poly = poly * w + r[j];
                }
                density = g * poly;
            }

            /// dC/dy and dC/dnu at fixed y' = y + w, the moments and the
            /// density of the last evaluate (same `lower`).
            void derivatives(bool lower, Real density, Real &dC_dy, Real &dC_dnu) const
            {
                // Lower: C = sum r_j M_j(y' - y), so dC/dy = sum r_y_j M_j -
                // density. Upper: C = 1 - sum r_j N_j(y' - y), dN_j/dw = -w^j
                // e^(-w^2) / sqrt(pi), so dC/dy = -sum r_y_j N_j - density.
                Real sy = 0.0, snu = 0.0;
                for (std::size_t j = sc_.mom.size(); j-- > 0;)
                {
                    sy += sc_.r_y[j] * sc_.mom[j];
                    snu += sc_.r_nu[j] * sc_.mom[j];
                }
                dC_dy = (lower ? sy : -sy) - density;
                dC_dnu = lower ? snu : -snu;
            }

          private:
            Scratch &sc_;
        };

        /// Safeguarded Newton on an increasing f with derivative fp, from x,
        /// inside (lo, hi): bisection when a step leaves the bracket (or
        /// doubling while hi is open). It stops after a Newton step of at most
        /// 1e-8 scale: the convergence is quadratic, so the error left is
        /// O(1e-16 scale), rounding. A fixed rule: the same inputs give the
        /// same bits.
        template <class F>
        Real solve(F &&f, Real x, Real lo, Real hi, Real scale)
        {
            for (int it = 0; it < 200; ++it)
            {
                Real value = 0.0, slope = 0.0;
                f(x, value, slope);
                if (value < 0.0)
                    lo = x;
                else if (value > 0.0)
                    hi = x;
                else
                    return x;
                const Real newton = slope > 0.0 ? x - value / slope : std::numeric_limits<Real>::quiet_NaN();
                const Real step = std::abs(newton - x);
                // Kept inside the bracket, or once at the stopping size (the
                // bracket may have closed on it by rounding).
                if (step <= 1e-8 * scale)
                    return newton;
                x = newton >= lo && newton <= hi ? newton
                    : std::isfinite(hi)          ? 0.5 * (lo + hi)
                                                 : lo + 2.0 * (std::abs(lo) + scale);
            }
            return x;
        }
    } // namespace cev_detail

    /**
     * @brief The quantile of s = X_tau / (2 tau) at the probability Phi(z),
     *        for a squared Bessel process of index nu = (2 - delta) / 2 > 0
     *        absorbed at 0 and started at u = X_0 / (2 tau) > 0.
     *
     * With want_derivatives, also ds/du and ds/dnu at fixed z (implicit
     * function theorem).
     */
    inline BesselQuantile absorbed_besq_quantile(Real u, Real nu, Real z, bool want_derivatives)
    {
        using namespace cev_detail;
        BesselQuantile out;
        if (!(u > 0.0))
            return out;
        Scratch &sc = scratch();
        const bool lower = z <= 0.0;
        const Real target = 0.5 * std::erfc((lower ? -z : z) / kSqrt2); // Phi(z), or Phi(-z) above
        const Real y = std::sqrt(u);

        // The expansion is in (y' - y) / y: kept to |z| <= y / 2, where that
        // ratio stays below about 0.35 (its truncation then stays at
        // rounding); the far tails go to the mixture.
        if (u >= kAsymptoticU && u >= 4.0 * nu * nu && std::abs(z) <= 0.5 * y)
        {
            Asymptotic a(u, nu, want_derivatives, sc);
            Real value = 0.0, density = 0.0;
            // In w = y' - y, from the gaussian's quantile plus the Bessel
            // drift (1 - 2 nu) / (4 y).
            const Real w = solve(
                [&](Real x, Real &f, Real &fp)
                {
                    a.evaluate(x, lower, value, density);
                    f = lower ? value - target : target - value;
                    fp = density;
                },
                z / kSqrt2 + (1.0 - 2.0 * nu) / (4.0 * y), -y, std::numeric_limits<Real>::infinity(), 1.0);
            const Real yp = y + w;
            out.s = yp * yp;
            if (want_derivatives)
            {
                a.evaluate(w, lower, value, density);
                Real dC_dy = 0.0, dC_dnu = 0.0;
                a.derivatives(lower, density, dC_dy, dC_dnu);
                // C(y'; y, nu) = Phi(z): dy'/dtheta = -C_theta / density;
                // s = y'^2, u = y^2.
                out.ds_du = yp / y * (-dC_dy / density);
                out.ds_dnu = 2.0 * yp * (-dC_dnu / density);
            }
            return out;
        }

        Mixture mix(u, nu, want_derivatives, sc);
        // Absorbed: Phi(z) <= Q(nu, u), the atom at 0.
        if (lower ? target <= mix.p0 : mix.survival <= target)
            return out;
        const Real goal = lower ? target - mix.p0 : target; // the continuous part's share
        Real value = 0.0, density = 0.0;
        const Real start = std::max(y + z / kSqrt2 + (1.0 - 2.0 * nu) / (4.0 * std::max(y, 1.0)), 0.25 * y + 0.1);
        const Real yp = solve(
            [&](Real x, Real &f, Real &fp)
            {
                mix.evaluate(x * x, lower, value, density);
                f = lower ? value - goal : goal - value;
                fp = 2.0 * x * density;
            },
            start, 0.0, std::numeric_limits<Real>::infinity(), std::max(y, 1.0));
        out.s = yp * yp;
        if (want_derivatives)
        {
            mix.evaluate(out.s, lower, value, density);
            Real dC_du = 0.0, dC_dnu = 0.0;
            mix.derivatives(dC_du, dC_dnu);
            out.ds_du = -dC_du / density;
            out.ds_dnu = -dC_dnu / density;
        }
        return out;
    }
} // namespace quantModeling

#endif // QM_MODELS_EQUITY_CEV_TRANSITION_HPP
