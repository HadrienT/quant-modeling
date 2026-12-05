#include "quantModeling/market/slv_calibration.hpp"

#include "quantModeling/gpu/slv_calibration.hpp"
#include "quantModeling/market/slv_particle_backend.hpp"
#include "quantModeling/market/slv_particles.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <thread>

namespace quantModeling
{
    namespace
    {
        Real interp_1d(const std::vector<Real> &K_grid, const std::vector<Real> &column, Real S)
        {
            return slv::interp_column(K_grid.data(), column.data(), K_grid.size(), S);
        }

        std::size_t nearest_bucket(const std::vector<Real> &K_grid, Real S)
        {
            return slv::nearest_index(K_grid.data(), K_grid.size(), S);
        }

        /// The particles counted into the cells of K_grid: cell c holds the
        /// spots in [K_{c-1}, K_c) (cell 0 below K_0, cell nK from K_{nK-1}
        /// up), contiguous, with their floored variance. O(N) per column,
        /// where a sort by spot was O(N log N) and indirect: the calibration
        /// on the pricing step has five times more columns (#432).
        struct ParticleCells
        {
            std::vector<std::size_t> start; ///< cell c is [start[c], start[c+1])
            std::vector<std::size_t> cell;  ///< per particle, in input order
            std::vector<std::size_t> next;  ///< scratch: the next free slot per cell
            std::vector<Real> S, v;         ///< spots and floored variances, cell by cell

            /// The cell of a spot (cell[p] = cell_of(K_grid, S[p]) is set by
            /// the caller, on any thread, before fill()).
            static std::size_t cell_of(const std::vector<Real> &K_grid, Real S_p)
            {
                return static_cast<std::size_t>(std::upper_bound(K_grid.begin(), K_grid.end(), S_p) - K_grid.begin());
            }

            /// Counts the particles into their cells, cell[] already set.
            void fill(const std::vector<Real> &K_grid, const std::vector<Real> &S_in, const std::vector<Real> &v_in,
                      Real variance_floor)
            {
                const std::size_t nK = K_grid.size(), N = S_in.size();
                start.assign(nK + 2, 0);
                S.resize(N);
                v.resize(N);
                for (std::size_t p = 0; p < N; ++p)
                    ++start[cell[p] + 1];
                for (std::size_t c = 1; c < start.size(); ++c)
                    start[c] += start[c - 1];
                next.assign(start.begin(), start.end() - 1);
                for (std::size_t p = 0; p < N; ++p)
                {
                    const std::size_t k = next[cell[p]]++;
                    S[k] = S_in[p];
                    v[k] = std::max(v_in[p], variance_floor);
                }
            }

            /// The K_grid point nearest particle p (in input order): its
            /// bucket, a Voronoi cell around each grid point.
            std::size_t nearest(const std::vector<Real> &K_grid, std::size_t p, Real S_p) const
            {
                const std::size_t c = cell[p];
                if (c == 0)
                    return 0;
                if (c == K_grid.size())
                    return c - 1;
                return (S_p - K_grid[c - 1] <= K_grid[c] - S_p) ? c - 1 : c;
            }
        };

        /// Fills the strikes no particle reached (NaN) with the nearest
        /// estimate; leaves all NaN when none was reached.
        void fill_unreached(std::vector<Real> &out)
        {
            const std::size_t nK = out.size();
            std::size_t first = 0;
            while (first < nK && std::isnan(out[first]))
                ++first;
            if (first == nK)
                return;
            for (std::size_t i = 0; i < first; ++i)
                out[i] = out[first];
            for (std::size_t i = first + 1; i < nK; ++i)
                if (std::isnan(out[i]))
                    out[i] = out[i - 1];
        }

        /// E[v | S = K_i] at every strike: a quartic-kernel average of the
        /// particles' floored variance, bandwidth h (Guyon & Henry-Labordere
        /// 2012). Each strike reads only the cells within h of it. A strike
        /// no particle reaches takes the nearest estimate; all NaN when no
        /// particle reaches any strike.
        ///
        /// `var_out` (when given) is the estimate's own sampling variance,
        /// the Nadaraya-Watson sandwich sum w^2 (v - m)^2 / (sum w)^2, and
        /// `n_eff_out` its effective sample size (sum w)^2 / sum w^2: 0 where
        /// no particle reached the strike (the filled-in estimates carry no
        /// data of their own).
        void kernel_conditional_variance(const std::vector<Real> &K_grid, const ParticleCells &cells, Real h,
                                         std::vector<Real> &out, ThreadPool *pool,
                                         std::vector<Real> *var_out = nullptr,
                                         std::vector<Real> *n_eff_out = nullptr)
        {
            const std::size_t nK = K_grid.size();
            const auto cell_of = [&](Real x)
            { return ParticleCells::cell_of(K_grid, x); };
            // Strike by strike, independent: in chunks on the pool.
            run_in_chunks(pool, nK, nK / 16 + 1, [&](std::size_t i_first, std::size_t i_last)
                          {
            for (std::size_t i = i_first; i < i_last; ++i)
            {
                const Real K = K_grid[i];
                Real w_sum = 0.0, wv_sum = 0.0, w2 = 0.0, w2v = 0.0, w2v2 = 0.0;
                const std::size_t k_end = cells.start[cell_of(K + h) + 1];
                for (std::size_t k = cells.start[cell_of(K - h)]; k < k_end; ++k)
                {
                    const Real Sk = cells.S[k];
                    if (Sk < K - h || Sk > K + h)
                        continue;
                    const Real x = (Sk - K) / h;
                    const Real w = (1.0 - x * x) * (1.0 - x * x);
                    const Real vp = cells.v[k];
                    w_sum += w;
                    wv_sum += w * vp;
                    w2 += w * w;
                    w2v += w * w * vp;
                    w2v2 += w * w * vp * vp;
                }
                out[i] = w_sum > 0.0 ? wv_sum / w_sum : std::numeric_limits<Real>::quiet_NaN();
                if (var_out)
                {
                    const Real m = out[i];
                    (*var_out)[i] = w_sum > 0.0 ? std::max(w2v2 - 2.0 * m * w2v + m * m * w2, 0.0) / (w_sum * w_sum)
                                                : 0.0;
                    (*n_eff_out)[i] = w2 > 0.0 ? w_sum * w_sum / w2 : 0.0;
                }
            } });
            fill_unreached(out);
        }

        /**
         * The particles on the CPU's threads. The exact estimator's sums
         * (Muguruza 2019, eq. 5): particle u's log-spot at the step's end,
         * given its state at the step's start and its variance increment,
         * is N(mean[u], sd[u]^2), so
         *
         *     E[v | S = K] = sum_u v_u phi(d_u) / sd_u  /  sum_u phi(d_u) / sd_u,
         *     d_u = (ln K - mean[u]) / sd_u.
         *
         * Each particle scatters onto the strikes within slv::exact_cutoff
         * sd of its mean. The sums are formed over blocks of exact_block
         * particles in particle order and folded in block order: the same
         * bits on any number of threads, and the GPU's order.
         */
        class CpuParticles final : public slv::ParticleBackend
        {
          public:
            CpuParticles(const slv::ParticleSetup &setup, std::size_t threads)
                : setup_(setup), S(setup.n_particles, setup.s0), v(setup.n_particles, setup.v0), cond_mean(setup.exact ? setup.n_particles : 0), cond_sd(setup.exact ? setup.n_particles : 0), threads_(threads), chunk_(setup.n_particles / (4 * threads) + 1)
            {
                cells.cell.resize(setup.n_particles);
                if (threads > 1)
                    pool_.start(threads - 1);
            }

            ThreadPool *pool() { return threads_ > 1 ? &pool_ : nullptr; }

            void step(const std::vector<double> &prev_column, double mu, double dt, std::uint32_t substep) override
            {
                const double sqdt = std::sqrt(std::max(dt, 0.0));
                const auto &K_grid = setup_.K_grid;
                run_in_chunks(pool(), S.size(), chunk_, [&](std::size_t first, std::size_t last)
                              {
                    for (std::size_t p = first; p < last; ++p)
                    {
                        const double Lp = interp_1d(K_grid, prev_column, S[p]);
                        double m = 0.0, sd = 1.0;
                        slv::euler_step(setup_.params, Lp, mu, dt, sqdt, p, substep, setup_.exact, S[p], v[p], m, sd);
                        if (setup_.exact)
                        {
                            cond_mean[p] = m;
                            cond_sd[p] = sd;
                        }
                        cells.cell[p] = ParticleCells::cell_of(K_grid, S[p]);
                    } });
            }

            void exact_sums(std::vector<double> &sums) override
            {
                constexpr std::size_t block = slv::exact_block;
                constexpr std::size_t n_sums = slv::n_exact_sums;
                const auto &log_K = setup_.log_K;
                const auto &K_grid = setup_.K_grid;
                const double uniform_step = setup_.uniform_log_step, floor = setup_.params.variance_floor;
                const std::size_t nK = log_K.size(), N = S.size();
                const std::size_t n_blocks = (N + block - 1) / block;
                acc_.assign(n_blocks * nK * n_sums, 0.0);
                // Without a pool run_in_chunks hands over [0, N) at once: the
                // blocks are cut here, so each always has its own accumulator.
                run_in_chunks(pool(), N, block, [&](std::size_t first, std::size_t last)
                              {
                    for (std::size_t u = first; u < last; ++u)
                    {
                        double *a = acc_.data() + (u / block) * nK * n_sums;
                        const double vu = std::max(v[u], floor);
                        double *ab = a + slv::nearest_index(K_grid.data(), nK, S[u]) * n_sums;
                        if (!setup_.exact)
                        {
                            ab[slv::sum_bucket_v] += vu;
                            ab[slv::sum_bucket_n] += 1.0;
                            continue;
                        }
                        const double m = cond_mean[u], s = cond_sd[u];
                        std::size_t i_lo = 0, i_hi = 0;
                        slv::exact_window(log_K.data(), nK, uniform_step, m, s, i_lo, i_hi);
                        const auto add = [&](std::size_t i, double w)
                        {
                            double *ai = a + i * n_sums;
                            ai[slv::sum_w] += w;
                            ai[slv::sum_wv] += w * vu;
                            ai[slv::sum_w2] += w * w;
                            ai[slv::sum_w2v] += w * w * vu;
                            ai[slv::sum_w2v2] += w * w * vu * vu;
                        };
                        const double delta = uniform_step / s;
                        if (uniform_step > 0.0 && delta < 4.0 && i_lo < i_hi) // ratio stays below e^{8 delta}
                        {
                            // On a grid uniform in ln K the Gaussian is a
                            // geometric recurrence: w_{i+1} = w_i r_i, r_{i+1}
                            // = r_i e^{-delta^2}. Three exponentials a
                            // particle in place of one a strike (the
                            // calibration's cost at 1/504 on two threads,
                            // with the 6 sd cutoff: 18.6 s to 12.7 s, the
                            // kernel's 10.7 s).
                            const double d0 = (log_K[i_lo] - m) / s;
                            double w = std::exp(-0.5 * d0 * d0) / s;
                            double ratio = std::exp(-d0 * delta - 0.5 * delta * delta);
                            const double c = std::exp(-delta * delta);
                            for (std::size_t i = i_lo; i < i_hi; ++i)
                            {
                                add(i, w);
                                w *= ratio;
                                ratio *= c;
                            }
                        }
                        else
                            for (std::size_t i = i_lo; i < i_hi; ++i)
                                add(i, slv::exact_weight(log_K[i], m, s));
                        ab[slv::sum_bucket_v] += vu;
                        ab[slv::sum_bucket_n] += 1.0;
                    } });
                sums.assign(nK * n_sums, 0.0);
                run_in_chunks(pool(), nK, nK / 16 + 1, [&](std::size_t i_first, std::size_t i_last)
                              {
                    for (std::size_t i = i_first; i < i_last; ++i)
                        for (std::size_t b = 0; b < n_blocks; ++b)
                            for (std::size_t k = 0; k < n_sums; ++k)
                                sums[i * n_sums + k] += acc_[(b * nK + i) * n_sums + k]; });
            }

            const slv::ParticleSetup setup_;
            std::vector<double> S, v, cond_mean, cond_sd;
            ParticleCells cells; ///< by strike cell, for the kernel estimator

          private:
            std::size_t threads_, chunk_;
            ThreadPool pool_;
            std::vector<double> acc_;
        };

        /// E[v | S = K_i] from the exact estimator's sums, with its sampling
        /// variance and effective particles (as kernel_conditional_variance's).
        void exact_estimate(const std::vector<double> &sums, std::vector<Real> &out, std::vector<Real> *var_out,
                            std::vector<Real> *n_eff_out)
        {
            constexpr std::size_t n_sums = slv::n_exact_sums;
            for (std::size_t i = 0; i < out.size(); ++i)
            {
                const double *s = sums.data() + i * n_sums;
                out[i] = s[slv::sum_w] > 0.0 ? s[slv::sum_wv] / s[slv::sum_w] : std::numeric_limits<Real>::quiet_NaN();
                if (var_out)
                {
                    const Real mi = out[i];
                    (*var_out)[i] = s[slv::sum_w] > 0.0
                                        ? std::max(s[slv::sum_w2v2] - 2.0 * mi * s[slv::sum_w2v] + mi * mi * s[slv::sum_w2], 0.0) /
                                              (s[slv::sum_w] * s[slv::sum_w])
                                        : 0.0;
                    (*n_eff_out)[i] = s[slv::sum_w2] > 0.0 ? s[slv::sum_w] * s[slv::sum_w] / s[slv::sum_w2] : 0.0;
                }
            }
            fill_unreached(out);
        }

        /// y solving (D + alpha A) y = D l, A the first-difference (H^1)
        /// operator on the knots x: sum_k (y_{k+1} - y_k)^2 / (x_{k+1} - x_k).
        /// Tridiagonal, by the Thomas algorithm (D + alpha A is symmetric
        /// positive definite once one weight is positive).
        void tikhonov_solve(const std::vector<Real> &x, const std::vector<Real> &D, const std::vector<Real> &g,
                            const std::vector<Real> &l, Real alpha, std::vector<Real> &y, std::vector<Real> &c_prime)
        {
            const std::size_t n = x.size();
            y.resize(n);
            c_prime.resize(n);
            const auto c = [&](std::size_t k)
            { return alpha * g[k] / (x[k + 1] - x[k]); }; // coupling k, k+1
            Real denom = D[0] + (n > 1 ? c(0) : 0.0);
            c_prime[0] = n > 1 ? -c(0) / denom : 0.0;
            y[0] = D[0] * l[0] / denom;
            for (std::size_t k = 1; k < n; ++k)
            {
                const Real sub = -c(k - 1);
                const Real diag = D[k] + c(k - 1) + (k + 1 < n ? c(k) : 0.0);
                denom = diag - sub * c_prime[k - 1];
                c_prime[k] = k + 1 < n ? -c(k) / denom : 0.0;
                y[k] = (D[k] * l[k] - sub * y[k - 1]) / denom;
            }
            for (std::size_t k = n - 1; k-- > 0;)
                y[k] -= c_prime[k] * y[k + 1];
        }

        /// One leverage column regularised in the log-strike (#431): the
        /// Tikhonov problem of Saporito, Yang & Zubelli (2017, eq. 3.16,
        /// alpha_1 = 0),
        ///
        ///     min_y  sum_i (y_i - l_i)^2 / Var(l_i)  +  alpha |y|_{H^1(ln K)}^2,
        ///
        /// each strike's misfit weighed by the sampling variance of its raw
        /// estimate l_i = sigma_loc / sqrt(E[v|S]), with alpha set by
        /// Morozov's discrepancy principle: the largest smoothing whose
        /// misfit chi^2 stays at the number of strikes the estimate rests on,
        /// that is within the estimate's own noise. No tuning on the result:
        /// alpha follows from the particles' scatter, column by column.
        ///
        /// D_i = 1 / Var(l_i) (0: no data at that strike). Returns l itself
        /// when fewer than two strikes carry data.
        void regularise_column(const std::vector<Real> &x, const std::vector<Real> &D, const std::vector<Real> &n_eff,
                               std::vector<Real> &l, Real tau, std::vector<Real> &y, std::vector<Real> &scratch,
                               std::vector<Real> &g)
        {
            const std::size_t n = x.size();
            std::size_t n_data = 0;
            Real d_mean = 0.0;
            for (std::size_t i = 0; i < n; ++i)
                if (D[i] > 0.0)
                    ++n_data, d_mean += D[i];
            if (n_data < 2)
                return;
            d_mean /= static_cast<Real>(n_data);
            // The penalty of each interval, inversely proportional to the
            // particles there (normalised to 1 at the densest): smoothing
            // where the estimate is fragile, little where the distribution's
            // mass is.
            g.resize(n - 1);
            Real n_max = 1.0;
            for (std::size_t i = 0; i < n; ++i)
                n_max = std::max(n_max, n_eff[i]);
            for (std::size_t k = 0; k + 1 < n; ++k)
                g[k] = n_max / std::max(std::min(n_eff[k], n_eff[k + 1]), 1.0);
            Real c_mean = 0.0;
            for (std::size_t k = 0; k + 1 < n; ++k)
                c_mean += 1.0 / (x[k + 1] - x[k]);
            c_mean /= static_cast<Real>(n - 1);
            const Real scale = d_mean / c_mean; // alpha where the two terms weigh alike
            const Real target = tau * static_cast<Real>(n_data);
            const auto chi2 = [&](Real alpha)
            {
                tikhonov_solve(x, D, g, l, alpha, y, scratch);
                Real s = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                    s += D[i] * (y[i] - l[i]) * (y[i] - l[i]);
                return s;
            };
            // chi^2 grows with alpha, from 0 (y = l on the data) to the misfit
            // of the weighted constant.
            Real lo = -12.0, hi = 12.0; // log10(alpha / scale)
            if (chi2(scale * std::pow(10.0, hi)) <= target)
                lo = hi;
            else
                for (int it = 0; it < 60; ++it)
                {
                    const Real mid = 0.5 * (lo + hi);
                    (chi2(scale * std::pow(10.0, mid)) <= target ? lo : hi) = mid;
                }
            tikhonov_solve(x, D, g, l, scale * std::pow(10.0, lo), y, scratch);
            l = y;
        }
    } // namespace

    namespace
    {
        SLVLeverageGrid calibrate(Real s0, Real r, Real q, const HestonParams &heston, const std::vector<Real> &K_grid,
                                  const std::vector<Real> &T_grid, const std::vector<Real> &sigma_loc,
                                  const SLVCalibrationSettings &settings, const ForwardCurve *forwards);
    } // namespace

    SLVLeverageGrid calibrate_slv_leverage(
        Real s0, Real r, Real q, const HestonParams &heston,
        const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
        const std::vector<Real> &sigma_loc,
        const SLVCalibrationSettings &settings, const ForwardCurve *forwards)
    {
        if (settings.device != SLVCalibrationDevice::automatic)
            return calibrate(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings, forwards);
        try
        {
            return calibrate(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings, forwards);
        }
        catch (const gpu::GpuUnavailable &)
        {
            // A CUDA error midway (the card is shared with the assistant's
            // LLM): the CPU from the start.
            SLVCalibrationSettings on_cpu = settings;
            on_cpu.device = SLVCalibrationDevice::cpu;
            return calibrate(s0, r, q, heston, K_grid, T_grid, sigma_loc, on_cpu, forwards);
        }
    }

    namespace
    {
        SLVLeverageGrid calibrate(Real s0, Real r, Real q, const HestonParams &heston, const std::vector<Real> &K_grid,
                                  const std::vector<Real> &T_grid, const std::vector<Real> &sigma_loc,
                                  const SLVCalibrationSettings &settings, const ForwardCurve *forwards)
        {
            if (K_grid.size() < 2 || T_grid.size() < 2)
                throw InvalidInput("calibrate_slv_leverage: K_grid and T_grid need at least 2 points each");
            if (sigma_loc.size() != K_grid.size() * T_grid.size())
                throw InvalidInput("calibrate_slv_leverage: sigma_loc size must equal K_grid.size() * T_grid.size()");
            if (settings.n_particles == 0)
                throw InvalidInput("calibrate_slv_leverage: need at least one particle");

            const std::size_t nK = K_grid.size();
            const std::size_t nT = T_grid.size();
            const std::size_t N = settings.n_particles;

            // The leverage is calibrated -- and returned -- at every substep of
            // max_dt, not only at the surface's maturities: SLV holds a column
            // over the interval after it (mc::leverage_staircase), and E[v | S]
            // moves within a surface interval of a quarter or half a year, so a
            // leverage held that long carried the wrong variance (issue #227: a
            // skewed surface's one-year 90 put 4.7 % off; with a column every
            // 0.02 year, 0.08 %). The target sigma_loc at a substep is the
            // surface's, linear in time between its columns as LocalVolSimModel
            // reads it (column 0 before the first maturity).
            const auto sigma_at = [&](std::size_t i, Time t)
            {
                if (t <= T_grid.front())
                    return sigma_loc[i * nT];
                if (t >= T_grid.back())
                    return sigma_loc[i * nT + nT - 1];
                std::size_t j = 1;
                while (T_grid[j] < t)
                    ++j;
                const Real w = (t - T_grid[j - 1]) / (T_grid[j] - T_grid[j - 1]);
                return (1.0 - w) * sigma_loc[i * nT + j - 1] + w * sigma_loc[i * nT + j];
            };

            std::vector<Time> times;    // the returned grid's maturities: every substep
            std::vector<Real> leverage; // K-major over `times`, filled column by column below
            std::vector<std::vector<Real>> columns;
            std::vector<Real> prev_column(nK); // leverage at the previous substep

            // Bootstrap: every particle starts exactly at s0, so the only
            // leverage value the very first step ever reads is L(s0, ~0), a
            // single scalar -- there is no distribution to bucket yet.
            std::vector<Real> col0(nK);
            for (std::size_t i = 0; i < nK; ++i)
                col0[i] = sigma_loc[i * nT + 0];
            const Real L0 = interp_1d(K_grid, col0, s0) /
                            std::sqrt(std::max(heston.v0, settings.variance_floor));
            std::fill(prev_column.begin(), prev_column.end(), L0);

            std::vector<Real> kernel_v(nK, 0.0); // E[v | S = K_i]
            // The Tikhonov regularisation of each column (#431) needs the
            // estimate's sampling variance.
            const bool regularise = settings.tikhonov_tau > 0.0 && settings.kernel_scale > 0.0;
            std::vector<Real> kernel_var(nK, 0.0), kernel_neff(nK, 0.0), weight(nK, 0.0), log_K(nK);
            std::vector<Real> reg_y, reg_scratch, reg_g;
            for (std::size_t i = 0; i < nK; ++i)
                log_K[i] = std::log(K_grid[i]);
            // Muguruza's estimator needs the spot's conditional spread: none
            // when the spot and its variance are perfectly correlated.
            const Real rho_perp = std::sqrt(std::max(1.0 - heston.rho * heston.rho, 0.0));
            const bool exact = settings.kernel_scale > 0.0 &&
                               settings.estimator == SLVConditionalEstimator::exact_gaussian &&
                               (rho_perp > 1e-6 || settings.exact_min_sd > 0.0);
            const bool kernel = settings.kernel_scale > 0.0;

            // The particles: their draws are a pure function of (seed,
            // particle, substep), Philox, so the same leverage on any number of
            // threads; on a GPU, within its tolerance.
            slv::ParticleSetup setup;
            setup.n_particles = N;
            setup.s0 = s0;
            setup.v0 = heston.v0;
            setup.params = slv::ParticleParams{heston.kappa, heston.theta, heston.xi, heston.rho, rho_perp,
                                               settings.variance_floor, settings.exact_min_sd, settings.seed};
            setup.K_grid = K_grid;
            setup.log_K = log_K;
            // The surfaces' grids are uniform in ln K (build_local_vol_grid):
            // the estimator then finds each Gaussian's strikes directly.
            setup.uniform_log_step = (log_K.back() - log_K.front()) / static_cast<Real>(nK - 1);
            for (std::size_t i = 0; i + 1 < nK; ++i)
                if (std::abs(log_K[i + 1] - log_K[i] - setup.uniform_log_step) > 1e-9 * setup.uniform_log_step)
                    setup.uniform_log_step = 0.0;
            setup.exact = exact;

            std::unique_ptr<slv::ParticleBackend> gpu_particles;
            if (settings.device != SLVCalibrationDevice::cpu && exact)
            {
                try
                {
                    gpu_particles = gpu::make_slv_particles(setup, settings.gpu_device);
                }
                catch (const gpu::GpuUnavailable &)
                {
                    if (settings.device == SLVCalibrationDevice::gpu)
                        throw;
                }
            }
            else if (settings.device == SLVCalibrationDevice::gpu)
                throw gpu::GpuUnavailable("the SLV calibration runs on the GPU with Muguruza's estimator only");
            std::unique_ptr<CpuParticles> cpu_particles;
            if (!gpu_particles)
                cpu_particles = std::make_unique<CpuParticles>(
                    setup, settings.threads == 0
                               ? std::min<std::size_t>(16, std::max(1u, std::thread::hardware_concurrency()))
                               : settings.threads);
            slv::ParticleBackend &particles = gpu_particles ? *gpu_particles : *cpu_particles;

            std::uint32_t substep = 0; // the draws' counter block
            std::vector<double> sums;  // the estimator's sums by strike (slv::ExactSum)
            std::size_t clamped_particles = 0;
            Time t_prev = 0.0;
            for (std::size_t j = 0; j < nT; ++j)
            {
                const Time t_target = T_grid[j];
                const Time interval = t_target - t_prev;
                const std::size_t n_sub = std::max<std::size_t>(
                    1, static_cast<std::size_t>(std::ceil(interval / settings.max_dt)));
                const Real dt = interval / static_cast<Real>(n_sub);

                for (std::size_t sub = 0; sub < n_sub; ++sub)
                {
                    // The substep's carry rate: the curve's over it, or r − q (a
                    // flat curve's own, the same bits as its scalars).
                    const Time t0 = t_prev + dt * static_cast<Real>(sub);
                    const Time t1 = sub + 1 == n_sub ? t_target : t_prev + dt * static_cast<Real>(sub + 1);
                    const Real mu = !forwards             ? r - q
                                    : forwards->is_flat() ? forwards->flat_rate() - forwards->flat_dividend()
                                    : dt > 0.0            ? forwards->carry(t0, t1) / dt
                                                          : 0.0;
                    particles.step(prev_column, mu, dt, substep);
                    ++substep;
                    const Time t_now = sub + 1 == n_sub ? t_target : t_prev + dt * static_cast<Real>(sub + 1);

                    // Bucket the particles by nearest strike, and read off each
                    // bucket's mean variance as the E[v|S] estimate -- of the
                    // variance the spot actually diffuses with, max(v, floor).
                    // Full-truncation Euler lets v itself go negative, and
                    // averaging the raw v understated E[v|S] wherever the Feller
                    // condition fails (issue #113). The estimator, when asked
                    // for, replaces the bucket's average.
                    std::vector<Real> v_sum(nK, 0.0);
                    std::vector<std::size_t> count(nK, 0);
                    if (exact || !kernel)
                    {
                        particles.exact_sums(sums);
                        for (std::size_t i = 0; i < nK; ++i)
                        {
                            v_sum[i] = sums[i * slv::n_exact_sums + slv::sum_bucket_v];
                            count[i] = static_cast<std::size_t>(sums[i * slv::n_exact_sums + slv::sum_bucket_n]);
                        }
                        if (exact)
                            exact_estimate(sums, kernel_v, regularise ? &kernel_var : nullptr,
                                           regularise ? &kernel_neff : nullptr);
                    }
                    else
                    {
                        CpuParticles &cpu = *cpu_particles;
                        cpu.cells.fill(K_grid, cpu.S, cpu.v, settings.variance_floor);
                        for (std::size_t p = 0; p < N; ++p)
                        {
                            const std::size_t b = cpu.cells.nearest(K_grid, p, cpu.S[p]);
                            v_sum[b] += std::max(cpu.v[p], settings.variance_floor);
                            ++count[b];
                        }
                        const Real sigma_atm = sigma_at(nearest_bucket(K_grid, s0), t_now);
                        const Real h = settings.kernel_scale * sigma_atm * s0 *
                                       std::sqrt(std::max(t_now, settings.kernel_min_time)) *
                                       std::pow(static_cast<Real>(N), -0.2);
                        kernel_conditional_variance(K_grid, cpu.cells, h, kernel_v, cpu.pool(),
                                                    regularise ? &kernel_var : nullptr,
                                                    regularise ? &kernel_neff : nullptr);
                    }

                    std::vector<Real> column(nK);
                    for (std::size_t i = 0; i < nK; ++i)
                    {
                        // An empty bucket (the grid's far tails): the long-run
                        // variance, a defensible order of magnitude where no
                        // particle carries weight. The kernel estimate, when
                        // asked for, replaces the bucket's average.
                        Real mean_v = count[i] > 0 ? v_sum[i] / static_cast<Real>(count[i]) : heston.theta;
                        if (kernel && !std::isnan(kernel_v[i]))
                            mean_v = kernel_v[i];
                        const Real m = std::max(mean_v, settings.variance_floor);
                        const Real L = std::clamp(sigma_at(i, t_now) / std::sqrt(m), settings.leverage_floor,
                                                  settings.leverage_cap);
                        column[i] = L;
                        if (regularise)
                        {
                            // Var(L) by the delta method on L = sigma / sqrt(m):
                            // (L / 2m)^2 Var(m). A strike resting on too few
                            // particles (or none) carries no weight.
                            const Real var_L = 0.25 * L * L * kernel_var[i] / (m * m);
                            weight[i] = kernel_neff[i] >= settings.tikhonov_min_particles && var_L > 0.0
                                            ? 1.0 / var_L
                                            : 0.0;
                        }
                    }
                    if (regularise)
                    {
                        regularise_column(log_K, weight, kernel_neff, column, settings.tikhonov_tau, reg_y, reg_scratch, reg_g);
                        for (Real &L : column)
                            L = std::clamp(L, settings.leverage_floor, settings.leverage_cap);
                    }
                    for (std::size_t i = 0; i < nK; ++i)
                        if (column[i] <= settings.leverage_floor || column[i] >= settings.leverage_cap)
                            clamped_particles += count[i];
                    times.push_back(t_now);
                    columns.push_back(column);
                    prev_column = std::move(column);
                }
                t_prev = t_target;
            }

            const std::size_t nOut = times.size();
            leverage.assign(nK * nOut, 0.0);
            for (std::size_t c = 0; c < nOut; ++c)
                for (std::size_t i = 0; i < nK; ++i)
                    leverage[i * nOut + c] = columns[c][i];
            return SLVLeverageGrid{K_grid, times, leverage,
                                   static_cast<Real>(clamped_particles) / static_cast<Real>(N * nOut),
                                   gpu_particles != nullptr};
        }
    } // namespace

} // namespace quantModeling
