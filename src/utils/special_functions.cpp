#include "quantModeling/utils/special_functions.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr int kMaxIterations = 100000;

        /// log(1 + t) - t, by its series where the two cancel.
        Real log1pmx(Real t)
        {
            if (std::abs(t) > 0.5)
                return std::log1p(t) - t;
            Real term = t, sum = 0.0; // the n = 1 term of log(1 + t); n >= 2 below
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

        /// ln Gamma(a) - [(a - 1/2) ln a - a + ln(2 pi) / 2], Stirling's series,
        /// to double precision for a >= 10.
        Real stirling_remainder(Real a)
        {
            const Real ia = 1.0 / a, ia2 = ia * ia;
            return ia * (1.0 / 12.0 +
                         ia2 * (-1.0 / 360.0 +
                                ia2 * (1.0 / 1260.0 +
                                       ia2 * (-1.0 / 1680.0 +
                                              ia2 * (1.0 / 1188.0 + ia2 * (-691.0 / 360360.0 + ia2 / 156.0))))));
        }

        /// e^{a ln x - x - ln Gamma(a)}, the common prefactor. Written directly,
        /// its exponent cancels terms of size a ln a and loses eps a ln a of
        /// relative precision (1e-13 at a = 120); for a >= 10 it is
        /// a (log(1 + t) - t) + ln(a / 2 pi) / 2 - Stirling's remainder, with
        /// t = (x - a) / a, where nothing large cancels.
        Real gamma_prefactor(Real a, Real x)
        {
            if (a < 10.0)
                return std::exp(a * std::log(x) - x - std::lgamma(a));
            constexpr Real two_pi = 6.283185307179586476925286766559;
            return std::exp(a * log1pmx((x - a) / a) + 0.5 * std::log(a / two_pi) - stirling_remainder(a));
        }

        /// P(a, x) by its series, accurate for x < a + 1.
        Real gamma_p_series(Real a, Real x)
        {
            Real term = 1.0 / a, sum = term;
            for (int n = 1; n < kMaxIterations; ++n)
            {
                term *= x / (a + n);
                sum += term;
                if (std::abs(term) < 1e-17 * std::abs(sum))
                    return sum * gamma_prefactor(a, x);
            }
            throw PricingError("regularized_gamma_p: series did not converge");
        }

        /// Q(a, x) by Legendre's continued fraction (modified Lentz),
        /// accurate for x >= a + 1.
        Real gamma_q_fraction(Real a, Real x)
        {
            constexpr Real tiny = 1e-300;
            Real b = x + 1.0 - a, c = 1.0 / tiny, d = 1.0 / b, h = d;
            for (int n = 1; n < kMaxIterations; ++n)
            {
                const Real an = -n * (n - a);
                b += 2.0;
                d = an * d + b;
                if (std::abs(d) < tiny)
                    d = tiny;
                c = b + an / c;
                if (std::abs(c) < tiny)
                    c = tiny;
                d = 1.0 / d;
                const Real delta = d * c;
                h *= delta;
                if (std::abs(delta - 1.0) < 1e-16)
                    return h * gamma_prefactor(a, x);
            }
            throw PricingError("regularized_gamma_q: continued fraction did not converge");
        }

        void check_gamma_arguments(Real a, Real x)
        {
            if (!(a > 0.0) || !(x >= 0.0))
                throw InvalidInput("regularized gamma: need a > 0 and x >= 0");
        }

        /// sum_j Pois(j; lambda/2) f(k/2 + j), from the mode outwards.
        ///
        /// The weights come by recurrence from w(mode) = 1 (w(j-1) = w(j) j/m,
        /// w(j+1) = w(j) m/(j+1)) and the sum is divided by their own total:
        /// e^{j ln m - m - ln j!} written directly loses eps * m of relative
        /// precision, 7e-14 at lambda = 400, and the weights then no longer
        /// add up to one. Each direction stops once the weight and the term
        /// are negligible and the terms have started to fall: in a far tail
        /// of the CDF the small j dominate, so the weight alone is no guide.
        template <class F>
        Real poisson_mixture(Real k, Real lambda, F f)
        {
            if (!(k > 0.0) || !(lambda >= 0.0))
                throw InvalidInput("noncentral chi-square: need k > 0 and lambda >= 0");
            const Real m = 0.5 * lambda;
            if (m == 0.0)
                return f(0.5 * k);
            constexpr Real eps = 1e-17;
            const long mode = static_cast<long>(std::floor(m));
            Real weights = 1.0;
            Real sum = f(0.5 * k + static_cast<Real>(mode));
            const auto negligible = [&](Real w, Real term, Real previous)
            { return w == 0.0 || (w <= eps * weights && term <= eps * sum && term <= previous); };

            Real w = 1.0, previous = sum;
            for (long j = mode - 1; j >= 0; --j)
            {
                w *= static_cast<Real>(j + 1) / m;
                const Real term = w * f(0.5 * k + static_cast<Real>(j));
                weights += w;
                sum += term;
                if (negligible(w, term, previous))
                    break;
                previous = term;
            }
            w = 1.0;
            previous = sum;
            for (long j = mode + 1;; ++j)
            {
                w *= m / static_cast<Real>(j);
                const Real term = w * f(0.5 * k + static_cast<Real>(j));
                weights += w;
                sum += term;
                if (negligible(w, term, previous))
                    break;
                previous = term;
            }
            return sum / weights;
        }
    } // namespace

    Real regularized_gamma_p(Real a, Real x)
    {
        check_gamma_arguments(a, x);
        if (x == 0.0)
            return 0.0;
        return x < a + 1.0 ? gamma_p_series(a, x) : 1.0 - gamma_q_fraction(a, x);
    }

    Real regularized_gamma_q(Real a, Real x)
    {
        check_gamma_arguments(a, x);
        if (x == 0.0)
            return 1.0;
        return x < a + 1.0 ? 1.0 - gamma_p_series(a, x) : gamma_q_fraction(a, x);
    }

    Real noncentral_chi2_cdf(Real x, Real k, Real lambda)
    {
        if (x <= 0.0)
            return 0.0;
        return poisson_mixture(k, lambda, [x](Real a)
                               { return regularized_gamma_p(a, 0.5 * x); });
    }

    Real noncentral_chi2_ccdf(Real x, Real k, Real lambda)
    {
        if (x <= 0.0)
            return 1.0;
        return poisson_mixture(k, lambda, [x](Real a)
                               { return regularized_gamma_q(a, 0.5 * x); });
    }

    Real noncentral_chi2_pdf(Real x, Real k, Real lambda)
    {
        if (!(x > 0.0))
            return 0.0;
        // The Gamma(a) density at x/2 is gamma_prefactor(a, x/2) / (x/2), and
        // the chi-square's is half of it.
        return poisson_mixture(k, lambda, [x](Real a)
                               { return gamma_prefactor(a, 0.5 * x); }) /
               x;
    }

    namespace
    {
        /// CDF (or, `upper`, complementary CDF) and density of the
        /// non-central chi-square at x > 0 in one pass, for the quantile's
        /// Newton steps (#517). The Poisson weights span the mode +- 14 sd
        /// (the rest weighs under e^-98), and the regularized gammas of the
        /// window come by recurrence from one evaluation at an end:
        /// Q(a + 1, y) = Q(a, y) + G(a) upwards and P(a, y) = P(a + 1, y) + G(a)
        /// downwards, G(a) = y^a e^-y / Gamma(a + 1), both sums of positive
        /// terms. noncentral_chi2_cdf evaluates each gamma afresh, which costs
        /// a thousand incomplete gammas at the noncentrality of a one-day CIR
        /// step.
        void chi2_side_and_pdf(Real x, Real k, Real lambda, bool upper, Real &side, Real &pdf)
        {
            const Real y = 0.5 * x, m = 0.5 * lambda, a0 = 0.5 * k;
            const Real spread = 14.0 * std::sqrt(m) + 30.0;
            const long mode = static_cast<long>(std::floor(m));
            const long j_lo = std::max(0L, static_cast<long>(std::floor(m - spread)));
            const long j_hi = static_cast<long>(std::ceil(m + spread));
            const std::size_t n = static_cast<std::size_t>(j_hi - j_lo + 1);

            // Poisson weights, relative to the mode's, by recurrence.
            std::vector<Real> w(n);
            const std::size_t im = static_cast<std::size_t>(std::max(mode, j_lo) - j_lo);
            w[im] = 1.0;
            for (std::size_t i = im; i-- > 0;)
                w[i] = w[i + 1] * static_cast<Real>(j_lo + static_cast<long>(i) + 1) / m;
            for (std::size_t i = im + 1; i < n; ++i)
                w[i] = w[i - 1] * m / static_cast<Real>(j_lo + static_cast<long>(i));
            Real weights = 0.0;
            for (Real v : w)
                weights += v;

            // G(a) along the window, from the mode both ways, where the
            // weights that matter lie: G(a + 1) = G(a) y / (a + 1).
            const auto a_of = [&](std::size_t i)
            { return a0 + static_cast<Real>(j_lo + static_cast<long>(i)); };
            std::vector<Real> G(n);
            G[im] = gamma_prefactor(a_of(im), y) / a_of(im);
            for (std::size_t i = im; i-- > 0;)
                G[i] = G[i + 1] * a_of(i + 1) / y;
            for (std::size_t i = im + 1; i < n; ++i)
                G[i] = G[i - 1] * y / a_of(i);

            Real sum = 0.0, dens = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                dens += w[i] * G[i] * a_of(i) / y;
            if (upper)
            {
                Real Q = regularized_gamma_q(a0 + static_cast<Real>(j_lo), y);
                for (std::size_t i = 0; i < n; ++i)
                {
                    sum += w[i] * Q;
                    Q += G[i];
                }
            }
            else
            {
                Real P = regularized_gamma_p(a0 + static_cast<Real>(j_hi), y);
                for (std::size_t i = n; i-- > 0;)
                {
                    sum += w[i] * P;
                    if (i > 0)
                        P += G[i - 1];
                }
            }
            side = sum / weights;
            pdf = 0.5 * dens / weights; // the chi-square's density is half the gamma's at x / 2
        }
    } // namespace

    Real noncentral_chi2_quantile_from_normal(Real z, Real k, Real lambda)
    {
        if (!(k > 0.0) || !(lambda >= 0.0))
            throw InvalidInput("noncentral chi-square quantile: need k > 0 and lambda >= 0");
        if (!std::isfinite(z))
            return z > 0.0 ? INFINITY : 0.0;
        const bool upper = z > 0.0;
        // The target probability on the side being solved, to full relative precision.
        const Real target = norm_cdf(upper ? -z : z);

        // Patnaik: c chi2(nu), c = (k + 2 lambda) / (k + lambda), nu = (k + lambda)^2 / (k + 2 lambda);
        // Wilson-Hilferty for chi2(nu).
        const Real c = (k + 2.0 * lambda) / (k + lambda), nu = (k + lambda) * (k + lambda) / (k + 2.0 * lambda);
        const Real h = 2.0 / (9.0 * nu), w = 1.0 - h + z * std::sqrt(h);
        Real x = c * nu * std::max(w * w * w, Real(1e-6));

        Real lo = 0.0, hi = INFINITY;
        for (int it = 0; it < 200; ++it)
        {
            Real value = 0.0, pdf = 0.0;
            chi2_side_and_pdf(x, k, lambda, upper, value, pdf);
            const Real f = value - target; // decreasing in x on the upper side, increasing below
            if (f == 0.0)
                return x;
            if (upper ? f > 0.0 : f < 0.0) // x is left of the root
                lo = x;
            else
                hi = x;
            const Real step = pdf > 0.0 ? (upper ? f : -f) / pdf : NAN;
            // Newton is done once its step is below what the CDF's own
            // rounding (about 1e-13 of the probability in a far tail) can resolve.
            if (std::abs(step) <= 1e-14 * x)
                return x + step;
            Real next = x + step;
            // Outside the bracket, or a leap where the density is tiny: bisect,
            // or double up while the root is not bracketed yet.
            if (!(next >= lo && next <= hi) || (std::isinf(hi) && next > 2.0 * x + 1.0))
                next = std::isinf(hi) ? 2.0 * x + 1.0 : 0.5 * (lo + hi);
            if (std::isfinite(hi) && hi - lo <= 1e-15 * hi)
                return 0.5 * (lo + hi);
            x = next;
        }
        throw PricingError("noncentral chi-square quantile: no convergence");
    }

} // namespace quantModeling
