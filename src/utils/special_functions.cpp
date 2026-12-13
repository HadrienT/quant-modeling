#include "quantModeling/utils/special_functions.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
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
        void chi2_side_and_pdf(Real x, Real k, Real lambda, bool upper, Real sd_cut, Real &side, Real &pdf)
        {
            const Real y = 0.5 * x, m = 0.5 * lambda, a0 = 0.5 * k;
            const Real spread = sd_cut * std::sqrt(m) + 30.0;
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

            // G(a) along the window, from its own largest term (a near y)
            // both ways, G(a + 1) = G(a) y / (a + 1), so that what underflows
            // is negligible next to that term. Anchored at the Poisson mode
            // instead, G underflowed to 0 over the whole window when x is far
            // in the lower tail (x ~ 1e-120 at k = 0.2, #605).
            const auto a_of = [&](std::size_t i)
            { return a0 + static_cast<Real>(j_lo + static_cast<long>(i)); };
            std::vector<Real> G(n);
            const Real ig = std::clamp(std::floor(y - a0) - static_cast<Real>(j_lo), Real(0.0),
                                       static_cast<Real>(n - 1));
            const std::size_t ia = static_cast<std::size_t>(ig);
            G[ia] = gamma_prefactor(a_of(ia), y) / a_of(ia);
            for (std::size_t i = ia; i-- > 0;)
                G[i] = G[i + 1] * a_of(i + 1) / y;
            for (std::size_t i = ia + 1; i < n; ++i)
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

        // The Poisson window must hold the weights that matter at this tail:
        // 14 sd (e^-98) for |z| up to 8, wider beyond (#605's quadratures).
        const Real sd_cut = std::max(Real(14.0), 1.5 * std::abs(z) + 4.0);
        const Real log_target = std::log(target);
        // Newton on the log of the side solved for, which a power-law lower
        // tail (CDF ~ x^(k/2) as x -> 0, a quantile of 1e-120 at k = 0.2 and
        // z = -7) and an exponential upper tail both make nearly linear: in
        // ln x below the median, in x above it.
        Real lo = 0.0, hi = INFINITY;
        for (int it = 0; it < 300; ++it)
        {
            Real value = 0.0, pdf = 0.0;
            chi2_side_and_pdf(x, k, lambda, upper, sd_cut, value, pdf);
            const Real res = value > 0.0 ? std::log(value) - log_target : -INFINITY;
            // ln(value) carries a rounding of a few eps times |ln target|
            // (245 at z = -22): below that the residual is noise.
            if (std::abs(res) <= 8e-16 * std::max(Real(1.0), std::abs(log_target)))
                return x;
            if (upper ? res > 0.0 : res < 0.0) // x is left of the root
                lo = x;
            else
                hi = x;
            Real next = NAN;
            if (std::isfinite(res) && pdf > 0.0)
            {
                if (upper)
                {
                    const Real step = res * value / pdf;
                    if (std::abs(step) <= 1e-14 * x)
                        return x + step;
                    next = x + step;
                }
                else
                {
                    const Real du = -res * value / (x * pdf);
                    if (std::abs(du) <= 1e-14)
                        return x * std::exp(du);
                    next = x * std::exp(std::clamp(du, Real(-50.0), Real(50.0)));
                }
            }
            // Outside the bracket (or no usable step): bisect, geometrically
            // below the median; double up while the root is not bracketed.
            if (!(next > lo && next < hi))
            {
                if (std::isinf(hi))
                    next = 2.0 * x + 1.0;
                else if (!upper && lo == 0.0)
                    next = 1e-3 * hi;
                else
                    next = upper ? 0.5 * (lo + hi) : std::sqrt(lo) * std::sqrt(hi); // lo hi underflows near 1e-188
            }
            if (std::isfinite(hi) && hi - lo <= 1e-15 * hi)
                return 0.5 * (lo + hi);
            if (next == x) // no representable progress: a quantile among the subnormals (z < -24, k < 1)
                return x;
            x = next;
        }
        throw PricingError("noncentral chi-square quantile: no convergence at z = " + std::to_string(z) +
                           ", k = " + std::to_string(k) + ", lambda = " + std::to_string(lambda));
    }

    Real log_bessel_i_scaled(Real nu, Real x)
    {
        if (!(nu > -1.0) || !(x > 0.0) || !std::isfinite(x))
            throw InvalidInput("log_bessel_i_scaled: need nu > -1 and a finite x > 0");
        const Real mu = 4.0 * nu * nu;
        if (x >= mu + 50.0)
        {
            // sqrt(2 pi x) e^-x I_nu(x) = sum_k (-1)^k a_k / x^k,
            // a_k = prod_{j <= k} (mu - (2j - 1)^2) / (k! 8^k). The terms fall
            // by at least 1/8 a step until k ~ 2x; stop once below rounding.
            Real term = 1.0, sum = 1.0;
            for (int k = 1; k < 400; ++k)
            {
                const Real odd = 2.0 * k - 1.0;
                term *= -(mu - odd * odd) / (8.0 * k * x);
                sum += term;
                if (std::abs(term) <= 1e-17 * std::abs(sum))
                    break;
            }
            return std::log(sum) - 0.5 * std::log(2.0 * 3.141592653589793238462643383279502884 * x);
        }
        // t_k = y^k / (k! Gamma(nu + k + 1)), y = x^2 / 4, peaks at the largest
        // k with k (k + nu) <= y.
        const Real y = 0.25 * x * x, log_y = std::log(y);
        const Real peak = std::floor(0.5 * (-nu + std::sqrt(nu * nu + 4.0 * y)));
        const Real k0 = std::max(Real(0.0), peak);
        const Real log_t0 = k0 * log_y - std::lgamma(k0 + 1.0) - std::lgamma(nu + k0 + 1.0);
        Real sum = 1.0, term = 1.0;
        for (Real k = k0; k < k0 + 1e7; k += 1.0) // upwards: t_{k+1} = t_k y / ((k + 1)(k + 1 + nu))
        {
            term *= y / ((k + 1.0) * (k + 1.0 + nu));
            sum += term;
            if (term <= 1e-18 * sum)
                break;
        }
        term = 1.0;
        for (Real k = k0; k > 0.0; k -= 1.0) // downwards: t_{k-1} = t_k k (k + nu) / y
        {
            term *= k * (k + nu) / y;
            sum += term;
            if (term <= 1e-18 * sum)
                break;
        }
        return nu * std::log(0.5 * x) + log_t0 + std::log(sum) - x;
    }

    namespace
    {
        /// Hankel's sum sqrt(2 pi x) e^-x I_nu(x) (x >= 4 nu^2 + 50).
        Real hankel_sum(Real mu, Real x)
        {
            Real term = 1.0, sum = 1.0;
            for (int k = 1; k < 400; ++k)
            {
                const Real odd = 2.0 * k - 1.0;
                term *= -(mu - odd * odd) / (8.0 * k * x);
                sum += term;
                if (std::abs(term) <= 1e-17 * std::abs(sum))
                    break;
            }
            return sum;
        }
    } // namespace

    Real log_bessel_i_ratio(Real nu, Real x, Real l)
    {
        if (!(nu > -1.0) || !(x > 0.0) || !std::isfinite(x) || !std::isfinite(l))
            throw InvalidInput("log_bessel_i_ratio: need nu > -1, a finite x > 0 and a finite l");
        if (l == 0.0)
            return 0.0;
        const Real x_hi = x * std::exp(l);
        if (std::abs(l) > 0.1)
            return log_bessel_i_scaled(nu, x_hi) - log_bessel_i_scaled(nu, x) + (x_hi - x);
        const Real mu = 4.0 * nu * nu;
        if (std::min(x, x_hi) >= mu + 50.0)
            return -0.5 * l + std::log(hankel_sum(mu, x_hi) / hankel_sum(mu, x)) + x * std::expm1(l);
        // Series at y = x^2 / 4, terms c_k relative to the largest, c_k0 = 1;
        // at x e^l each term is c_k e^(2 k l).
        const Real y = 0.25 * x * x, two_l = 2.0 * l;
        const Real k0 = std::max(Real(0.0), std::floor(0.5 * (-nu + std::sqrt(nu * nu + 4.0 * y))));
        Real sum = 1.0, moved = 0.0, c = 1.0; // sum c_k and sum c_k expm1(2 (k - k0) l)
        for (Real j = 1.0; j < 1e7; j += 1.0)
        {
            const Real k = k0 + j - 1.0;
            c *= y / ((k + 1.0) * (k + 1.0 + nu));
            const Real m = std::expm1(two_l * j);
            sum += c;
            moved += c * m;
            if (c * std::max(Real(1.0), 1.0 + m) <= 1e-18 * sum)
                break;
        }
        c = 1.0;
        for (Real k = k0; k > 0.0; k -= 1.0)
        {
            c *= k * (k + nu) / y;
            const Real m = std::expm1(two_l * (k - 1.0 - k0));
            sum += c;
            moved += c * m;
            if (c * std::max(Real(1.0), 1.0 + m) <= 1e-18 * sum)
                break;
        }
        return nu * l + k0 * two_l + std::log1p(moved / sum);
    }

} // namespace quantModeling
