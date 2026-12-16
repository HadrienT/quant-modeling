#ifndef MARKET_SLV_CALIBRATION_HPP
#define MARKET_SLV_CALIBRATION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace quantModeling
{

    /**
     * @brief A calibrated leverage function on the strikes of the Dupire
     *        local-vol surface it was calibrated against and on a finer time
     *        grid: every calibration substep (SLVCalibrationSettings::max_dt),
     *        the surface's maturities among them (issue #227).
     *
     * K-major layout, identical to models/volatility.hpp's GridLocalVol and
     * models/equity/local_vol_sim_model.hpp's sigma_loc: leverage[i*n_T + j]
     * corresponds to (K_grid[i], T_grid[j]) -- this struct's T_grid, which a
     * caller passes to SLVSimModel in place of the surface's.
     */
    struct SLVLeverageGrid
    {
        std::vector<Real> K_grid;
        std::vector<Real> T_grid;
        std::vector<Real> leverage;
        /// Share of the particles, over every column, that sat in a bucket
        /// whose leverage was held at the floor or cap: how much of the
        /// distribution the surface is not matched on. The share of grid
        /// points says little, since most clamped points are in the tails no
        /// particle reaches (issue #113).
        Real clamped_mass = 0.0;
        /// The particles ran on a GPU (SLVCalibrationSettings::device).
        bool on_gpu = false;
    };

    /// How the particle method estimates E[v_t | S_t = K] (#432, lot 2).
    enum class SLVConditionalEstimator
    {
        /// Nadaraya-Watson on the particles' spots, quartic kernel and
        /// Guyon & Henry-Labordere's bandwidth (kernel_scale).
        kernel,
        /// Muguruza (2019, eq. 5): given its state at the step's start and
        /// the variance's own increment, a particle's log-spot at the step's
        /// end is Gaussian, so each particle weighs in at K by that Gaussian's
        /// density (its spread held above exact_min_sd). Rao-Blackwellised:
        /// on SPY 2026-12-04 at 1/504, vanillas within 8.2 implied-vol bp
        /// rms of the surface, 26 at worst; the kernel's 8.6 and 30
        /// (benchmarks/slv_repricing.cpp, #432 lot 2).
        exact_gaussian,
    };

    /// Where the particles run (#432, lot 3).
    enum class SLVCalibrationDevice
    {
        cpu,
        gpu,       ///< gpu_device, or gpu::GpuUnavailable
        automatic, ///< gpu_device when it can run them (exact estimator), else the CPU
    };

    struct SLVCalibrationSettings
    {
        std::size_t n_particles = 50000;
        /// The particles' draws are Philox on (seed, particle, substep): the
        /// leverage does not depend on `threads`.
        std::uint64_t seed = 1;
        /// Threads stepping the particles; 0: the hardware's, at most 16.
        std::size_t threads = 1;
        /// The GPU steps the particles and forms the exact estimator's sums
        /// by strike; the columns stay on the host. SPY 2026-12-04, 50 000
        /// particles at 1/504: 0.70 s on one V100, 7.4 s on 16 threads,
        /// 12.7 s on 2 (2026-12-05). The same bits run after run, but not
        /// the CPU's: the device's libm moves a draw by a few ulps, and the
        /// Euler variance amplifies that where it nears zero (Feller ratio
        /// 0.18): two particles a few ulps apart part ways. The CPU itself
        /// does so: its v0 moved by 1e-14 leaves the leverage 1e-11 away
        /// over the first 0.2 year, 3e-3 at 4 years -- another set of
        /// particles, its repricing the same within 0.1 bp.
        SLVCalibrationDevice device = SLVCalibrationDevice::cpu;
        int gpu_device = 0;
        /// Euler substep inside one surface interval, and the spacing of the
        /// returned leverage's columns. The leverage is the fixed point of
        /// the particles' scheme: priced on another step, its marginals are
        /// no longer the surface's. Calibrate on the step SLVSimModel prices
        /// on (#432: SPY 2026-12-04, calibrated at 0.02 and priced at 1/252,
        /// the vanillas sat 45 implied-vol bp low on average, 134 at worst,
        /// against the plain Dupire grid; on the same step, 12 and 73;
        /// benchmarks/slv_repricing.cpp). What is left is the scheme's
        /// own weak error, first order in the step: at 1/504, 4 and 34.
        Time max_dt = 1.0 / 50.0;
        Real variance_floor = 1e-8;
        Real leverage_floor = 1e-3; ///< guards a near-empty bucket's estimate
        Real leverage_cap = 5.0;    ///< guards a near-empty bucket's estimate
        /// SLVConditionalEstimator::kernel: E[v_t | S_t = K] is a kernel
        /// regression on the particles (quartic kernel), with Guyon &
        /// Henry-Labordere's bandwidth
        /// h = kernel_scale * sigma_ATM(t) * s0 * sqrt(max(t, kernel_min_time)) * N^(-1/5).
        /// A nearest-strike average is noisy from one strike to the next (a
        /// few hundred particles each), and the pathwise greeks of SLV read
        /// the leverage's slope in the spot: that noise made them
        /// meaningless. 0 restores the nearest-strike average.
        Real kernel_scale = 1.5;
        Time kernel_min_time = 0.25;
        /// The estimator of E[v | S]; kernel_scale = 0 still selects the
        /// nearest-strike average whatever this says.
        SLVConditionalEstimator estimator = SLVConditionalEstimator::exact_gaussian;
        /// exact_gaussian: the least standard deviation, in log-spot, of a
        /// particle's conditional Gaussian. A particle whose variance sits
        /// at the floor has a spread far below the strikes' spacing: its
        /// weight phi / sd is huge on the rare strike it lands on and zero
        /// elsewhere, so the estimate is unbiased only on average and misses
        /// the low variances in a typical draw (Feller ratio 0.17: every
        /// leverage too low, the vanillas 250 bp under the surface). The
        /// floor convolves each particle's density with N(0, sd_min^2); the
        /// bench is flat between 0.002 and 0.004 and worse at 0.008.
        Real exact_min_sd = 0.004;
        /// Each column regularised in ln K (#431): Tikhonov with an H^1
        /// penalty (Saporito, Yang & Zubelli 2017, eq. 3.16), the misfit of
        /// each strike weighed by the sampling variance of its estimate, alpha set by Morozov's discrepancy principle so that
        /// chi^2 = tikhonov_tau * (strikes with data). The penalty on each
        /// strike interval is inversely proportional to its effective
        /// particles: strong in the wings, light where the mass is (price
        /// cost on a flat 25 % surface, Feller ratio 0.17: about -0.35 % on
        /// the ATM call; testSLVSimModel). Without it, the
        /// leverage climbs to its cap within a few strikes where E[v|S]
        /// collapses (a short-dated upper wing when Feller fails), and the
        /// pathwise greeks, which read its slope at every step, have
        /// unbounded variance (Glasserman 2003 §7.2.2, condition A4).
        /// 0 turns it off (the raw estimate, as before #431).
        ///
        /// 0.5 since #432 lot 4: at 1.0 the penalty flattened E[v|S] enough
        /// to leave SPY's vanillas 8 to 11 bp low between 0.2 and 0.8 year,
        /// a bias no step removed (2026-12-04, 1/504, Muguruza's estimator:
        /// rms 8.2 bp against the surface at 1.0, 6.6 at 0.5, 6.3 at 0.25,
        /// the Dupire grid alone 6.6). The leverage's rms second difference
        /// in ln K goes 0.0038 -> 0.0067 (0.15 unregularised); the adjoint
        /// delta's agreement with the bump does not move (testSLVSimModel).
        Real tikhonov_tau = 0.5;
        /// A strike whose estimate rests on fewer effective particles
        /// ((sum w)^2 / sum w^2) carries no weight: its sampling variance is
        /// itself unknown.
        Real tikhonov_min_particles = 10.0;
    };

    /**
     * @brief Calibrates a leverage function L(S,t) so that Heston dynamics
     *        multiplied by L reproduce the *given* Dupire local-vol surface
     *        exactly (in the Gyongy-mimicking sense) -- issue #37's SLV item:
     *        "combine l'exactitude de calibration de Dupire ... avec la
     *        dynamique de Heston ... ce que font beaucoup de desks".
     *
     *   dS/S = (r - q) dt + L(S,t) sqrt(v) dW1
     *   dv   = kappa(theta - v) dt + xi sqrt(v) dW2,   dW1 dW2 = rho dt
     *
     * By Gyongy's mimicking theorem, the SDE above reproduces the
     * marginal law of a pure local-vol process (and therefore its implied
     * vol surface) at every S and t if and only if
     *
     *   L(S,t)^2 = sigma_loc(S,t)^2 / E[v_t | S_t = S]
     *
     * E[v_t | S_t = S] has no closed form, so this is calibrated by the
     * particle method (Guyon & Henry-Labordere 2012's "smile calibration
     * problem solved"): simulate n_particles
     * forward through the T_grid one column at a time, using the leverage
     * already calibrated at the *previous* column held constant over the
     * step (the standard resolution of the method's chicken-and-egg
     * problem -- L at column j needs the particle distribution at column
     * j, which needs L over the step *into* column j; using column j-1's
     * already-known L is exact in the limit T_grid -> 0 and is what makes
     * the forward sweep well-defined at all), then estimate E[v|S] at every
     * strike of K_grid from the particles' v, by Muguruza's conditional
     * Gaussians or Guyon & Henry-Labordere's kernel
     * (SLVCalibrationSettings::estimator; strikes no particle reaches take
     * the nearest estimate).
     *
     * `sigma_loc` must be on the *same* (K_grid, T_grid) as the leverage
     * grid this returns -- typically market::build_local_vol_grid's own
     * output, passed straight through (same K-major layout).
     *
     * The returned grid's *last* T column is computed but structurally
     * unused by SLVSimModel's lookup, mc::leverage_staircase() (see its doc
     * comment in models/equity/path_steps.hpp):
     * it is only ever read for t > T_grid.back(), which never happens once
     * a lookup time is clamped to the grid. Pricing is unaffected -- the
     * final interval is fully covered by the second-to-last column -- but
     * do not expect a nonzero AAD risk on the last column's grid points.
     */
    SLVLeverageGrid calibrate_slv_leverage(
        Real s0, Real r, Real q, const HestonParams &heston,
        const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
        const std::vector<Real> &sigma_loc,
        const SLVCalibrationSettings &settings = {},
        /// The particles' carry over each substep, ln F(t1)/F(t0) (WP 32
        /// F5), as SLVSimModel steps on it; null: the flat r − q.
        const ForwardCurve *forwards = nullptr);

    /// The settings of the PDE calibration (blueprint/wp/33-pde.md P4,
    /// issue #456): the 2D forward grid and its steps.
    struct SLVPdeCalibrationSettings
    {
        std::size_t x_intervals = 200;
        std::size_t v_intervals = 100;
        /// The x grid's sinh concentration around the spot, as a share of
        /// the horizon's standard deviation (pde::SlvPdeSettings, #662).
        Real x_concentration = 1.0;
        /// Steps a year (at least 50 in all), at t_k = T (k/N)^time_power.
        /// Measured on SPY 2026-12-04 (benchmarks/slv_repricing.cpp, QE at
        /// 1/504): uniform steps need 400 a year (4.2 s) for 8.4 bp rms;
        /// the square-root time change (power 2) reaches 9.7 bp at 80 a year
        /// in 0.86 s, 9.2 at 100 (1.1 s). The particles (50,000, GPU) give
        /// 6.6 and 9.3 bp on seeds 1 and 2.
        Real steps_per_year = 80.0;
        Real leverage_floor = 1e-3;
        Real leverage_cap = 5.0;
        /// pde::SlvPdeSettings::corrector_iterations: 1 makes the leverage
        /// second order in the step instead of first, at two solves a step
        /// (#694; the site takes 1).
        std::size_t corrector_iterations = 0;
        Real douglas_theta = 0.5;
        Real time_power = 2.0;
        /// The v grid's tail probability (pde::SlvPdeSettings::v_max_tail,
        /// #681); 0 keeps the fixed v_max of 5 the calibration had before.
        Real v_max_tail = 1e-5;
        /// pde::SlvPdeSettings::max_diffusion_number (#678): the steps past
        /// it are split, so that refining x alone stays stable; 0: no bound.
        Real max_diffusion_number = 25.0;
    };

    /**
     * @brief The leverage by the forward Fokker-Planck PDE instead of
     *        particles (pde::solve_forward_2d): deterministic, no seed.
     *
     * Same inputs as calibrate_slv_leverage (the Dupire grid, the Heston
     * parameters, the curve) and the same output, read by SLVSimModel and
     * the 2D PDE alike: K_grid the forward grid's spots S0 e^x, T_grid the
     * steps' ends from 0 (column n holds the leverage of the step
     * (T_n, T_n+1], as mc::leverage_staircase reads it; the last column
     * repeats the one before). clamped_mass is the PDE's.
     * Calibrated to the last of T_grid's times.
     */
    SLVLeverageGrid calibrate_slv_leverage_pde(Real s0, Real r, Real q, const HestonParams &heston,
                                               const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
                                               const std::vector<Real> &sigma_loc,
                                               const SLVPdeCalibrationSettings &settings = {},
                                               const ForwardCurve *forwards = nullptr);

} // namespace quantModeling

#endif
