#include "quantModeling/models/equity/sabr.hpp"

#include "quantModeling/engines/analytic/lets_be_rational.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace quantModeling
{

    Real sabr_implied_vol(Real forward, Real strike, Real ttm, const SABRParams &p) noexcept
    {
        const Real F = forward, K = strike, T = ttm;
        const Real alpha = p.alpha, beta = p.beta, rho = p.rho, nu = p.nu;
        const Real one_minus_beta = 1.0 - beta;

        const Real log_FK = std::log(F / K);
        const Real FK_pow_half = std::pow(F * K, one_minus_beta / 2.0);

        const Real log_FK2 = log_FK * log_FK;
        const Real series_correction =
            1.0 + (one_minus_beta * one_minus_beta / 24.0) * log_FK2 +
            (one_minus_beta * one_minus_beta * one_minus_beta * one_minus_beta / 1920.0) * log_FK2 * log_FK2;

        const Real prefactor = alpha / (FK_pow_half * series_correction);

        const Real time_correction =
            1.0 + ((one_minus_beta * one_minus_beta / 24.0) * (alpha * alpha) / std::pow(F * K, one_minus_beta) +
                   0.25 * rho * beta * nu * alpha / FK_pow_half + ((2.0 - 3.0 * rho * rho) / 24.0) * nu * nu) *
                      T;

        // z is exactly 0 not only at K == F but also whenever nu == 0 (no
        // vol-of-vol), for every strike -- x(z) is then 0 too, so z/x(z) is a
        // removable 0/0 singularity that a K==F check alone does not catch.
        // x(z) = z - rho*z^2/2 + O(z^3) near 0, so z/x(z) -> 1 + rho*z/2.
        const Real z = (nu / alpha) * FK_pow_half * log_FK;
        Real z_over_x;
        if (std::fabs(z) < 1e-8)
        {
            z_over_x = 1.0 + 0.5 * rho * z;
        }
        else
        {
            const Real sqrt_term = std::sqrt(1.0 - 2.0 * rho * z + z * z);
            const Real x_of_z = std::log((sqrt_term + z - rho) / (1.0 - rho));
            z_over_x = z / x_of_z;
        }

        return prefactor * z_over_x * time_correction;
    }

    Real black76_call_price(Real forward, Real strike, Real ttm, Real vol, Real discount_factor) noexcept
    {
        if (vol <= 0.0 || ttm <= 0.0)
            return discount_factor * std::max(forward - strike, Real(0.0));
        return discount_factor * lets_be_rational::black(forward, strike, vol, ttm, 1.0);
    }

    Real black76_vega(Real forward, Real strike, Real ttm, Real vol, Real discount_factor) noexcept
    {
        if (vol <= 0.0 || ttm <= 0.0)
            return 0.0;
        const Real vol_sqrt_t = vol * std::sqrt(ttm);
        const Real d1 = (std::log(forward / strike) + 0.5 * vol * vol * ttm) / vol_sqrt_t;
        return discount_factor * forward * std::sqrt(ttm) * norm_pdf(d1);
    }

    Real black76_implied_vol(Real price, Real forward, Real strike, Real ttm, Real discount_factor) noexcept
    {
        if (!(discount_factor > 0.0))
            return std::numeric_limits<Real>::quiet_NaN();
        return lets_be_rational::implied_volatility(price / discount_factor, forward, strike, ttm, 1.0);
    }

} // namespace quantModeling
