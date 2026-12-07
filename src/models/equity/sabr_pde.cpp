#include "quantModeling/models/equity/sabr_pde.hpp"

#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    namespace
    {

        Real gamma_of_K(Real K, Real f, Real beta) noexcept
        {
            if (std::fabs(K - f) < 1e-10 * std::max(f, Real(1.0)))
                return beta * std::pow(f, beta - 1.0); // K -> f limit
            return (std::pow(K, beta) - std::pow(f, beta)) / (K - f);
        }

        Real y_of_K(Real K, Real f, Real beta) noexcept
        {
            const Real one_minus_beta = 1.0 - beta;
            if (std::fabs(one_minus_beta) < 1e-10)
                return std::log(K / f); // beta -> 1 limit
            return (std::pow(K, one_minus_beta) - std::pow(f, one_minus_beta)) / one_minus_beta;
        }

        Real D_of_K(Real K, Real f, const SABRParams &p) noexcept
        {
            const Real y = y_of_K(K, f, p.beta);
            const Real inside = p.alpha * p.alpha + 2.0 * p.alpha * p.rho * p.nu * y + p.nu * p.nu * y * y;
            return std::sqrt(std::max(inside, Real(0.0))) * std::pow(K, p.beta);
        }

        /// sigma^2(T, K) = D(K)^2 * E(T, K) -- the PDE's diffusion coefficient.
        Real diffusion_coefficient_squared(Real T, Real K, Real f, const SABRParams &p) noexcept
        {
            const Real D = D_of_K(K, f, p);
            const Real E = std::exp(p.rho * p.nu * p.alpha * gamma_of_K(K, f, p.beta) * T);
            return D * D * E;
        }

        /// SABR's effective local vol (Hagan et al. 2014) in lognormal
        /// terms: dF = D(F) sqrt(E(t, F)) dW, so sigma(F, t) = D sqrt(E) / F.
        struct SabrEffectiveVol final : public IVolatility
        {
            SabrEffectiveVol(Real f, const SABRParams &p)
                : f_(f), p_(p) {}
            Real value(Real S, Real t) const noexcept override
            {
                const Real s = std::max(S, Real(1e-12));
                return std::sqrt(diffusion_coefficient_squared(t, s, f_, p_)) / s;
            }

          private:
            Real f_;
            SABRParams p_;
        };

    } // namespace

    SABRPDEResult sabr_arbitrage_free_prices(
        Real forward, Real ttm, const SABRParams &params,
        const std::vector<Real> &strikes, const SABRPDESettings &settings)
    {
        SABRPDEResult result;
        result.strikes = strikes;
        result.call_prices.assign(strikes.size(), 0.0);
        if (strikes.empty() || ttm <= 0.0)
            return result;

        Real k_lo = forward, k_hi = forward;
        for (const Real K : strikes)
        {
            k_lo = std::min(k_lo, K);
            k_hi = std::max(k_hi, K);
        }
        // A local-vol-scale margin around the strikes, as before: the
        // boundary nodes absorb what reaches them (the conservative flux of
        // Hagan et al. 2014), so they must lie where the density is small.
        const Real vol_scale = params.alpha * std::pow(forward, params.beta) * std::sqrt(ttm);
        const Real margin = settings.grid_std_devs * std::max(vol_scale, Real(1e-6));
        const Real K_min = std::max(Real(1e-4) * forward, std::min(k_lo, forward) - margin);
        const Real K_max = std::max(k_hi, forward) + margin;

        const SabrEffectiveVol vol(forward, params);
        const pde::LocalVolPdeModel1D model(ForwardCurve::flat(forward, 0.0, 0.0), vol);
        pde::PdeForwardSettings fs;
        fs.space_intervals = std::max(settings.n_space, std::size_t(8)) - 1;
        fs.time_steps = std::max(settings.n_time, std::size_t(1));
        fs.rannacher_steps = settings.n_rannacher_steps / 2; // each is two half steps
        const Real x_lo = std::log(K_min / forward), x_hi = std::log(K_max / forward);
        fs.domain = std::make_pair(x_lo, x_hi);
        // Concentrated at the forward, on the scale of the strikes' spread.
        fs.alpha = std::max(Real(0.05), 0.25 * std::min(-x_lo, x_hi));
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, {ttm}, fs);
        result.call_prices = pde::forward_calls(sol, model, 0, strikes);
        return result;
    }

    std::vector<Real> sabr_arbitrage_free_implied_vols(
        Real forward, Real ttm, const SABRParams &params,
        const std::vector<Real> &strikes, Real discount_factor,
        const SABRPDESettings &settings)
    {
        const SABRPDEResult priced = sabr_arbitrage_free_prices(forward, ttm, params, strikes, settings);
        std::vector<Real> ivs(strikes.size());
        for (std::size_t i = 0; i < strikes.size(); ++i)
            ivs[i] = black76_implied_vol(discount_factor * priced.call_prices[i], forward, strikes[i], ttm, discount_factor);
        return ivs;
    }

} // namespace quantModeling
