#include "quantModeling/engines/analytic/heston_cos.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <sstream>
#include <vector>

namespace quantModeling
{

    namespace
    {

        using C = std::complex<Real>;

        /// Cosine series coefficients chi_k(c,d) and psi_k(c,d) of e^y and 1
        /// respectively, on [c,d] subset [a,b] -- Fang & Oosterlee eqs (22)-(23).
        Real chi_k(std::size_t k, Real c, Real d, Real a, Real b)
        {
            const Real kpi_ba = static_cast<Real>(k) * std::numbers::pi_v<Real> / (b - a);
            const Real cos_d = std::cos(kpi_ba * (d - a));
            const Real cos_c = std::cos(kpi_ba * (c - a));
            const Real sin_d = std::sin(kpi_ba * (d - a));
            const Real sin_c = std::sin(kpi_ba * (c - a));
            return (cos_d * std::exp(d) - cos_c * std::exp(c) + kpi_ba * sin_d * std::exp(d) -
                    kpi_ba * sin_c * std::exp(c)) /
                   (1.0 + kpi_ba * kpi_ba);
        }

        Real psi_k(std::size_t k, Real c, Real d, Real a, Real b)
        {
            if (k == 0)
                return d - c;
            const Real kpi_ba = static_cast<Real>(k) * std::numbers::pi_v<Real> / (b - a);
            return (std::sin(kpi_ba * (d - a)) - std::sin(kpi_ba * (c - a))) / kpi_ba;
        }

        /// Payoff series coefficients U_k for a put (Fang & Oosterlee eq 29,
        /// K factored out -- multiplied in by the caller). The put pays on
        /// y = ln(S_T/K) <= 0, so the payoff is integrated over the part of
        /// [a,b] below zero: [a,0] when the range contains the strike, all of
        /// [a,b] when it lies below it, nothing when it lies above it. Far
        /// from the money next to the width of the distribution (a short
        /// maturity, a low variance) the range does not contain the strike,
        /// and integrating over [a,0] regardless is not the option's price.
        Real put_u_k(std::size_t k, Real a, Real b)
        {
            const Real d = std::clamp(Real(0.0), a, b);
            return (2.0 / (b - a)) * (-chi_k(k, a, d, a, b) + psi_k(k, a, d, a, b));
        }

        /// First two cumulants of the log-return, estimated by central finite
        /// differences of log(phi(u)) at u=0 -- see heston_cos_price's doc
        /// comment for why this is preferred over Fang & Oosterlee's
        /// closed-form Heston cumulant table.
        struct Cumulants
        {
            Real c1, c2, c4;
        };

        /// c1 and c2 by central differences at step h; c4, the fourth
        /// derivative of log(phi) at 0 (i^4 = 1), by the five-point stencil
        /// at a step scaled to the distribution, 0.02 / sqrt(c2): a step of
        /// 1e-4 divides rounding by h^4. On SPY-like parameters c4 agrees to
        /// 0.2 % for steps from 1e-3 to 5e-2, and only sets the range's width.
        Cumulants estimate_cumulants(const LogReturnCharacteristicFunction &phi, Real h)
        {
            const auto g = [&](Real u)
            { return std::log(phi(u)); };
            const C g_plus = g(h), g_minus = g(-h);

            const C i(0.0, 1.0);
            const Real c1 = (-i * (g_plus - g_minus) / (2.0 * h)).real();
            const Real c2 = (-(g_plus + g_minus) / (h * h)).real(); // g(0) = log(phi(0)) = 0 exactly

            const Real h4 = 0.02 / std::sqrt(std::max(c2, Real(1e-12)));
            const C g1p = g(h4), g1m = g(-h4), g2p = g(2.0 * h4), g2m = g(-2.0 * h4);
            const Real c4 = ((g2p - 4.0 * g1p - 4.0 * g1m + g2m) / (h4 * h4 * h4 * h4)).real();
            return {c1, c2, c4};
        }

        std::vector<C> on_the_grid(const LogReturnCharacteristicFunction &phi_of, const COSGrid &grid)
        {
            std::vector<C> phi(grid.n_terms);
            for (std::size_t k = 0; k < grid.n_terms; ++k)
                phi[k] = phi_of(grid.omega(k));
            return phi;
        }

    } // namespace

    Real heston_cos_price(
        Real forward, Real strike, Real ttm, Real discount_factor,
        const HestonParams &params, bool is_call,
        const HestonCOSSettings &settings)
    {
        return heston_cos_prices(forward, {strike}, ttm, discount_factor, params,
                                 is_call, settings)
            .front();
    }

    std::vector<Real> heston_cos_prices(
        Real forward, const std::vector<Real> &strikes, Real ttm,
        Real discount_factor, const HestonParams &params, bool is_call,
        const HestonCOSSettings &settings)
    {
        const auto phi_of = [&](Real u)
        { return heston_log_return_characteristic_function(u, ttm, params); };
        const COSGrid grid = cos_grid(phi_of, settings);
        const std::vector<C> phi = on_the_grid(phi_of, grid);
        if (const Real left = cos_truncation_error(grid, phi); ttm > 0.0 && !(left <= one_bp_at_the_money(ttm)))
        {
            std::ostringstream m;
            m << "Heston, COS: no price, ";
            if (std::isfinite(left))
                m << "the series has not converged after " << grid.n_terms << " terms: the rest is worth up to "
                  << left / one_bp_at_the_money(ttm) << " bp of implied vol at the money";
            else
                m << "the characteristic function is not finite";
            m << " (T = " << ttm << ", v0 = " << params.v0
              << ", kappa = " << params.kappa << ", theta = " << params.theta << ", xi = " << params.xi << ", rho = " << params.rho
              << ")";
            throw COSSeriesNotConverged(m.str());
        }
        return cos_prices(grid, phi, forward, strikes, discount_factor, is_call);
    }

    Real COSGrid::omega(std::size_t k) const
    {
        return static_cast<Real>(k) * std::numbers::pi_v<Real> / (2.0 * half_width);
    }

    COSGrid cos_grid(const LogReturnCharacteristicFunction &phi_of, const HestonCOSSettings &settings)
    {
        const auto [c1, c2, c4] = estimate_cumulants(phi_of, settings.cumulant_step);
        COSGrid grid;
        grid.c1 = c1;
        grid.half_width =
            settings.truncation_L * std::sqrt(std::max(c2, Real(1e-12)) + std::sqrt(std::max(c4, Real(0.0))));
        // The number of terms: n_terms, doubled while the series' last term
        // is still above tail_tolerance (#471).
        grid.n_terms = std::max<std::size_t>(settings.n_terms, 2);
        while (grid.n_terms < settings.max_terms)
        {
            const Real omega = grid.omega(grid.n_terms);
            if (std::abs(phi_of(omega)) / (omega * omega) <=
                settings.tail_tolerance)
                break;
            grid.n_terms = std::min(2 * grid.n_terms, settings.max_terms);
        }
        return grid;
    }

    Real cos_truncation_error(const COSGrid &grid, const std::vector<C> &phi)
    {
        if (phi.size() < 2)
            throw InvalidInput("cos_truncation_error: at least 2 terms");
        const std::size_t last = phi.size() - 1;
        const Real m = std::abs(phi[last]), half = std::abs(phi[last / 2]);
        if (!std::isfinite(m) || !std::isfinite(half))
            return std::numeric_limits<Real>::infinity();
        if (m == 0.0)
            return 0.0;
        const Real u = grid.omega(last);
        const Real decay = (u / (u - grid.omega(last / 2))) * std::log(half / m); // l U
        return m / (std::numbers::pi_v<Real> * u) / std::max(decay, Real(1.0));
    }

    std::vector<Real> cos_prices(const LogReturnCharacteristicFunction &phi_of, Real forward,
                                 const std::vector<Real> &strikes, Real discount_factor, bool is_call,
                                 const HestonCOSSettings &settings)
    {
        const COSGrid grid = cos_grid(phi_of, settings);
        return cos_prices(grid, on_the_grid(phi_of, grid), forward, strikes, discount_factor, is_call);
    }

    std::vector<Real> cos_unfloored_puts(const COSGrid &grid, const std::vector<C> &phi, Real forward,
                                         const std::vector<Real> &strikes, Real discount_factor)
    {
        if (phi.size() != grid.n_terms)
            throw InvalidInput("cos_prices: one value of phi per term of the grid");
        // For x = ln(F/K): a = x + c1 - half_width and b = x + c1 + half_width,
        // so b - a and x - a are the same for every strike.
        const Real c1 = grid.c1, half_width = grid.half_width;
        const std::size_t n_terms = grid.n_terms;
        const Real width = 2.0 * half_width;
        const Real x_minus_a = half_width - c1;

        // phi(omega_k) * exp(i omega_k (x - a)): strike-independent.
        std::vector<Real> phi_rotated(n_terms);
        for (std::size_t k = 0; k < n_terms; ++k)
            phi_rotated[k] = (phi[k] * std::exp(C(0.0, grid.omega(k) * x_minus_a))).real();

        std::vector<Real> puts;
        puts.reserve(strikes.size());
        for (const Real strike : strikes)
        {
            const Real x = std::log(forward / strike);
            const Real a = x + c1 - half_width;
            const Real b = a + width;

            Real sum = 0.0;
            for (std::size_t k = 0; k < n_terms; ++k)
            {
                const Real term = phi_rotated[k] * put_u_k(k, a, b);
                sum += (k == 0 ? 0.5 : 1.0) * term; // the cosine series' k=0 term is weighted by one-half
            }
            puts.push_back(discount_factor * strike * sum);
        }
        return puts;
    }

    Real one_bp_at_the_money(Real ttm)
    {
        return 1e-4 * std::sqrt(ttm / (2.0 * std::numbers::pi_v<Real>));
    }

    std::size_t first_put_outside_its_bounds(const std::vector<Real> &puts, Real forward, const std::vector<Real> &strikes,
                                             Real ttm, Real discount_factor)
    {
        const Real margin = one_bp_at_the_money(ttm);
        for (std::size_t j = 0; j < puts.size(); ++j)
        {
            const Real unit = discount_factor * strikes[j];
            if (!(puts[j] >= discount_factor * std::max(strikes[j] - forward, Real(0.0)) - margin * unit &&
                  puts[j] <= (1.0 + margin) * unit))
                return j;
        }
        return puts.size();
    }

    std::vector<Real> cos_prices_from_puts(std::vector<Real> puts, Real forward, const std::vector<Real> &strikes,
                                           Real discount_factor, bool is_call)
    {
        for (std::size_t j = 0; j < puts.size(); ++j)
        {
            const Real put_price = puts[j], strike = strikes[j];
            const Real price = is_call ? put_price + discount_factor * (forward - strike) : put_price;
            // The intrinsic value is the no-arbitrage floor: the truncated
            // series can land a hair below it (below zero out of the money,
            // below the forward's distance to the strike in the money).
            const Real intrinsic = discount_factor * std::max(is_call ? forward - strike : strike - forward, Real(0.0));
            puts[j] = std::max(price, intrinsic);
        }
        return puts;
    }

    std::vector<Real> cos_prices(const COSGrid &grid, const std::vector<C> &phi, Real forward,
                                 const std::vector<Real> &strikes, Real discount_factor, bool is_call)
    {
        return cos_prices_from_puts(cos_unfloored_puts(grid, phi, forward, strikes, discount_factor), forward, strikes,
                                    discount_factor, is_call);
    }

} // namespace quantModeling
