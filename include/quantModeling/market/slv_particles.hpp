#ifndef MARKET_SLV_PARTICLES_HPP
#define MARKET_SLV_PARTICLES_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "quantModeling/core/platform.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"

/**
 * @file slv_particles.hpp
 * @brief The particle method's per-particle math, host and device (#432,
 *        lot 3): market/slv_calibration.cpp runs it on the CPU's threads,
 *        src/gpu/slv_calibration.cu on the GPU. Written once, so that both
 *        step the same particles and weigh them the same way.
 */

namespace quantModeling::slv
{
    /// Below this many standard deviations, a particle's conditional
    /// Gaussian is left out at a strike: a weight of e^-18.
    constexpr double exact_cutoff = 6.0;

    /// The strikes of K_grid a log-spot x falls between: the index of the
    /// first K_i >= x, as std::lower_bound returns it (n when none).
    QM_HOST_DEVICE inline std::size_t lower_index(const double *grid, std::size_t n, double x)
    {
        std::size_t lo = 0, hi = n;
        while (lo < hi)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (grid[mid] < x)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    /// The first index whose value exceeds x, as std::upper_bound.
    QM_HOST_DEVICE inline std::size_t upper_index(const double *grid, std::size_t n, double x)
    {
        std::size_t lo = 0, hi = n;
        while (lo < hi)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (!(x < grid[mid]))
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    /// Piecewise-linear interpolation of one leverage column, flat outside
    /// the grid: GridLocalVol::value()'s bracketing, in one dimension.
    QM_HOST_DEVICE inline double interp_column(const double *K_grid, const double *column, std::size_t n, double S)
    {
        S = S < K_grid[0] ? K_grid[0] : (S > K_grid[n - 1] ? K_grid[n - 1] : S);
        std::size_t i1 = lower_index(K_grid, n, S);
        if (i1 >= n)
            i1 = n - 1;
        std::size_t i0 = i1 > 0 ? i1 - 1 : 0;
        if (i0 == i1)
        {
            if (i1 > 0)
                i0 = i1 - 1;
            else
                i1 = 1;
        }
        const double K0 = K_grid[i0], K1 = K_grid[i1];
        const double w = (K1 - K0 > 1e-12) ? (S - K0) / (K1 - K0) : 0.0;
        return (1.0 - w) * column[i0] + w * column[i1];
    }

    /// The K_grid point nearest S: its bucket.
    QM_HOST_DEVICE inline std::size_t nearest_index(const double *K_grid, std::size_t n, double S)
    {
        const std::size_t hi = lower_index(K_grid, n, S);
        if (hi == 0)
            return 0;
        if (hi == n)
            return n - 1;
        return (S - K_grid[hi - 1] <= K_grid[hi] - S) ? hi - 1 : hi;
    }

    /// What every particle's step reads.
    struct ParticleParams
    {
        double kappa, theta, xi, rho, rho_perp;
        double variance_floor;
        double exact_min_sd; ///< the conditional Gaussians' least sd
        std::uint64_t seed;
    };

    /// One full-truncation Euler step of particle p on draws (seed, p,
    /// substep), with the leverage Lp read at its spot before the step.
    /// With `exact`, also the log-spot's Gaussian given the variance's own
    /// draw (Muguruza 2019): z_spot given dW_vol is N(rho dW_vol, 1 - rho^2).
    QM_HOST_DEVICE inline void euler_step(const ParticleParams &c, double Lp, double mu, double dt, double sqdt,
                                          std::uint64_t p, std::uint32_t substep, bool exact, double &S, double &v,
                                          double &cond_mean, double &cond_sd)
    {
        using std::exp;
        using std::log;
        using std::sqrt;
        const double v_plus = v > c.variance_floor ? v : c.variance_floor;
        const double sqrt_v_plus = sqrt(v_plus);
        double u_spot, u_indep;
        philox_uniform_pair(c.seed, p, substep, u_spot, u_indep);
        const double z_spot = inverse_normal_cdf(u_spot);
        const double z_indep = inverse_normal_cdf(u_indep);
        const double dW_vol = c.rho * z_spot + c.rho_perp * z_indep;
        const double drift = (mu - 0.5 * Lp * Lp * v_plus) * dt;
        const double diffusion = Lp * sqrt_v_plus * sqdt;
        if (exact)
        {
            cond_mean = log(S) + drift + diffusion * c.rho * dW_vol;
            const double sd = diffusion * c.rho_perp;
            cond_sd = sqrt(sd * sd + c.exact_min_sd * c.exact_min_sd);
        }
        S *= exp(drift + diffusion * z_spot);
        v = v + c.kappa * (c.theta - v_plus) * dt + c.xi * sqrt_v_plus * sqdt * dW_vol;
    }

    /// The strikes [lo, hi) within exact_cutoff sd of a Gaussian N(m, s^2) in
    /// log-spot; uniform_step: log_K's spacing when it is uniform, else 0.
    QM_HOST_DEVICE inline void exact_window(const double *log_K, std::size_t n, double uniform_step, double m,
                                            double s, std::size_t &lo, std::size_t &hi)
    {
        using std::ceil;
        if (uniform_step > 0.0)
        {
            const double x_lo = (m - exact_cutoff * s - log_K[0]) / uniform_step;
            const double x_hi = (m + exact_cutoff * s - log_K[0]) / uniform_step;
            lo = x_lo <= 0.0 ? 0 : (x_lo >= static_cast<double>(n) ? n : static_cast<std::size_t>(ceil(x_lo)));
            hi = x_hi < 0.0 ? 0 : (x_hi >= static_cast<double>(n) ? n : static_cast<std::size_t>(x_hi) + 1);
        }
        else
        {
            lo = lower_index(log_K, n, m - exact_cutoff * s);
            hi = upper_index(log_K, n, m + exact_cutoff * s);
        }
    }

    /// A particle's weight at log-strike x: its conditional Gaussian's
    /// density, phi((x - m) / s) / s, up to the constant 1/sqrt(2 pi).
    QM_HOST_DEVICE inline double exact_weight(double x, double m, double s)
    {
        using std::exp;
        const double d = (x - m) / s;
        return exp(-0.5 * d * d) / s;
    }

    /// The sums each strike accumulates over the particles, in this order.
    enum ExactSum : int
    {
        sum_w = 0,
        sum_wv,
        sum_w2,
        sum_w2v,
        sum_w2v2,
        sum_bucket_v, ///< floored variance of the particles nearest the strike
        sum_bucket_n, ///< their count
        n_exact_sums
    };

    /// Particles per accumulation block: the sums are formed over each block
    /// in particle order, then over the blocks in block order, on the CPU and
    /// the GPU alike.
    constexpr std::size_t exact_block = 1024;

} // namespace quantModeling::slv

#endif
