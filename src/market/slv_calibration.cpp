#include "quantModeling/market/slv_calibration.hpp"

#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

namespace quantModeling
{
    namespace
    {
        /// Piecewise-linear interpolation of one T-column of the local-vol
        /// (or leverage) grid, flat-extrapolated at the ends -- same
        /// bracketing convention as GridLocalVol::value() and
        /// mc::local_vol_bilinear() (models/equity/path_steps.hpp), collapsed to one dimension
        /// because a column is exactly what this calibration ever looks up
        /// (K at a fixed, already-selected T index).
        Real interp_1d(const std::vector<Real> &K_grid, const std::vector<Real> &column, Real S)
        {
            const int n = static_cast<int>(K_grid.size());
            S = std::clamp(S, K_grid.front(), K_grid.back());
            auto it = std::lower_bound(K_grid.begin(), K_grid.end(), S);
            int i1 = static_cast<int>(it - K_grid.begin());
            if (i1 >= n)
                i1 = n - 1;
            int i0 = (i1 > 0) ? i1 - 1 : 0;
            if (i0 == i1)
            {
                if (i1 > 0)
                    i0 = i1 - 1;
                else
                    i1 = 1;
            }
            const Real K0 = K_grid[static_cast<std::size_t>(i0)];
            const Real K1 = K_grid[static_cast<std::size_t>(i1)];
            const Real w = (K1 - K0 > 1e-12) ? (S - K0) / (K1 - K0) : 0.0;
            return (1.0 - w) * column[static_cast<std::size_t>(i0)] +
                   w * column[static_cast<std::size_t>(i1)];
        }

        /// Index of the K_grid point nearest S -- the bucket a particle at
        /// S is assigned to (a Voronoi cell around each grid point).
        std::size_t nearest_bucket(const std::vector<Real> &K_grid, Real S)
        {
            auto it = std::lower_bound(K_grid.begin(), K_grid.end(), S);
            if (it == K_grid.begin())
                return 0;
            if (it == K_grid.end())
                return K_grid.size() - 1;
            const std::size_t hi = static_cast<std::size_t>(it - K_grid.begin());
            const std::size_t lo = hi - 1;
            return (S - K_grid[lo] <= K_grid[hi] - S) ? lo : hi;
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

        /// E[v | S = K_i] at every strike by Muguruza's exact conditional
        /// estimator (2019, eq. 5): particle u's log-spot at the step's end,
        /// given its state at the step's start and its variance increment,
        /// is N(mean[u], sd[u]^2), so
        ///
        ///     E[v | S = K] = sum_u v_u phi(d_u) / sd_u  /  sum_u phi(d_u) / sd_u,
        ///     d_u = (ln K - mean[u]) / sd_u.
        ///
        /// Each particle scatters onto the strikes within 8 sd of its mean.
        /// The sums are accumulated over fixed blocks of particles and
        /// reduced in block order: the same bits on any number of threads.
        /// `var_out` and `n_eff_out` as kernel_conditional_variance's, with
        /// these weights. `uniform_step`: log_K's spacing when it is uniform,
        /// else 0.
        void exact_conditional_variance(const std::vector<Real> &log_K, Real uniform_step, const std::vector<Real> &mean,
                                        const std::vector<Real> &sd, const std::vector<Real> &v, Real variance_floor,
                                        std::vector<Real> &out, std::vector<Real> &acc, ThreadPool *pool,
                                        std::vector<Real> *var_out = nullptr, std::vector<Real> *n_eff_out = nullptr)
        {
            constexpr std::size_t block = 1024;
            constexpr std::size_t n_sums = 5; // w, w v, w^2, w^2 v, w^2 v^2
            constexpr Real cutoff = 6.0;      // a weight of e^-18 left out
            const std::size_t nK = log_K.size(), N = mean.size();
            const std::size_t n_blocks = (N + block - 1) / block;
            acc.assign(n_blocks * nK * n_sums, 0.0);
            // Without a pool run_in_chunks hands over [0, N) at once: the
            // blocks are cut here, so each always has its own accumulator.
            run_in_chunks(pool, N, block, [&](std::size_t first, std::size_t last)
                          {
                for (std::size_t u = first; u < last; ++u)
                {
                    Real *a = acc.data() + (u / block) * nK * n_sums;
                    const Real m = mean[u], s = sd[u];
                    const Real vu = std::max(v[u], variance_floor);
                    std::size_t i_lo, i_hi; // the strikes within cutoff sd: [i_lo, i_hi)
                    if (uniform_step > 0.0)
                    {
                        const Real x_lo = (m - cutoff * s - log_K.front()) / uniform_step;
                        const Real x_hi = (m + cutoff * s - log_K.front()) / uniform_step;
                        i_lo = x_lo <= 0.0 ? 0 : std::min(nK, static_cast<std::size_t>(std::ceil(x_lo)));
                        i_hi = x_hi < 0.0 ? 0 : std::min(nK, static_cast<std::size_t>(x_hi) + 1);
                    }
                    else
                    {
                        const auto lo = std::lower_bound(log_K.begin(), log_K.end(), m - cutoff * s);
                        i_lo = static_cast<std::size_t>(lo - log_K.begin());
                        i_hi = static_cast<std::size_t>(std::upper_bound(lo, log_K.end(), m + cutoff * s) -
                                                        log_K.begin());
                    }
                    if (i_lo >= i_hi)
                        continue;
                    const auto add = [&](std::size_t i, Real w)
                    {
                        Real *ai = a + i * n_sums;
                        ai[0] += w;
                        ai[1] += w * vu;
                        ai[2] += w * w;
                        ai[3] += w * w * vu;
                        ai[4] += w * w * vu * vu;
                    };
                    const Real delta = uniform_step / s;
                    if (uniform_step > 0.0 && delta < 4.0) // ratio stays below e^{8 delta}
                    {
                        // On a grid uniform in ln K the Gaussian is a
                        // geometric recurrence: w_{i+1} = w_i r_i, r_{i+1}
                        // = r_i e^{-delta^2}. Three exponentials a particle
                        // in place of one a strike (the calibration's cost
                        // at 1/504 on two threads, with the 6 sd cutoff: 18.6 s to
                        // 12.7 s, the kernel's 10.7 s).
                        const Real d0 = (log_K[i_lo] - m) / s;
                        Real w = std::exp(-0.5 * d0 * d0) / s;
                        Real ratio = std::exp(-d0 * delta - 0.5 * delta * delta);
                        const Real c = std::exp(-delta * delta);
                        for (std::size_t i = i_lo; i < i_hi; ++i)
                        {
                            add(i, w);
                            w *= ratio;
                            ratio *= c;
                        }
                    }
                    else
                        for (std::size_t i = i_lo; i < i_hi; ++i)
                        {
                            const Real d = (log_K[i] - m) / s;
                            add(i, std::exp(-0.5 * d * d) / s);
                        }
                } });
            run_in_chunks(pool, nK, nK / 16 + 1, [&](std::size_t i_first, std::size_t i_last)
                          {
                for (std::size_t i = i_first; i < i_last; ++i)
                {
                    Real s[n_sums] = {0.0, 0.0, 0.0, 0.0, 0.0};
                    for (std::size_t b = 0; b < n_blocks; ++b)
                        for (std::size_t k = 0; k < n_sums; ++k)
                            s[k] += acc[(b * nK + i) * n_sums + k];
                    out[i] = s[0] > 0.0 ? s[1] / s[0] : std::numeric_limits<Real>::quiet_NaN();
                    if (var_out)
                    {
                        const Real mi = out[i];
                        (*var_out)[i] = s[0] > 0.0 ? std::max(s[4] - 2.0 * mi * s[3] + mi * mi * s[2], 0.0) / (s[0] * s[0])
                                                   : 0.0;
                        (*n_eff_out)[i] = s[2] > 0.0 ? s[0] * s[0] / s[2] : 0.0;
                    }
                } });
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

    SLVLeverageGrid calibrate_slv_leverage(
        Real s0, Real r, Real q, const HestonParams &heston,
        const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
        const std::vector<Real> &sigma_loc,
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

        std::vector<Real> S(N, s0), v(N, heston.v0);
        ParticleCells cells; // particles by strike cell, for the buckets and the kernel
        cells.cell.resize(N);
        // The particles' draws are a pure function of (seed, particle,
        // substep), Philox: the same leverage on any number of threads.
        ThreadPool pool;
        const std::size_t threads =
            settings.threads == 0 ? std::min<std::size_t>(16, std::max(1u, std::thread::hardware_concurrency()))
                                  : settings.threads;
        if (threads > 1)
            pool.start(threads - 1);
        const std::size_t chunk = N / (4 * threads) + 1;
        std::uint32_t substep = 0; // the draws' counter block

        std::vector<Real> kernel_v(nK, 0.0); // E[v | S = K_i] by kernel regression
        // The Tikhonov regularisation of each column (#431) needs the kernel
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
                           settings.estimator == SLVConditionalEstimator::exact_gaussian && (rho_perp > 1e-6 || settings.exact_min_sd > 0.0);
        // The surfaces' grids are uniform in ln K (build_local_vol_grid):
        // the estimator then steps each Gaussian by recurrence.
        Real uniform_log_step = (log_K.back() - log_K.front()) / static_cast<Real>(nK - 1);
        for (std::size_t i = 0; i + 1 < nK; ++i)
            if (std::abs(log_K[i + 1] - log_K[i] - uniform_log_step) > 1e-9 * uniform_log_step)
                uniform_log_step = 0.0;
        std::vector<Real> cond_mean(exact ? N : 0), cond_sd(exact ? N : 0), exact_acc;
        std::size_t clamped_particles = 0;
        Time t_prev = 0.0;
        for (std::size_t j = 0; j < nT; ++j)
        {
            const Time t_target = T_grid[j];
            const Time interval = t_target - t_prev;
            const std::size_t n_sub = std::max<std::size_t>(
                1, static_cast<std::size_t>(std::ceil(interval / settings.max_dt)));
            const Real dt = interval / static_cast<Real>(n_sub);
            const Real sqdt = std::sqrt(std::max(dt, 0.0));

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
                const auto step = [&](std::size_t first, std::size_t last)
                {
                    for (std::size_t p = first; p < last; ++p)
                    {
                        const Real Lp = interp_1d(K_grid, prev_column, S[p]);
                        const Real v_plus = std::max(v[p], settings.variance_floor);
                        const Real sqrt_v_plus = std::sqrt(v_plus);

                        double u_spot, u_indep;
                        philox_uniform_pair(settings.seed, p, substep, u_spot, u_indep);
                        const double z_spot = inverse_normal_cdf(u_spot);
                        const double z_indep = inverse_normal_cdf(u_indep);

                        const Real dW_vol = heston.rho * z_spot + rho_perp * z_indep;
                        const Real drift = (mu - 0.5 * Lp * Lp * v_plus) * dt;
                        const Real diffusion = Lp * sqrt_v_plus * sqdt;
                        if (exact)
                        {
                            // z_spot given the variance's draw dW_vol:
                            // N(rho dW_vol, 1 - rho^2).
                            cond_mean[p] = std::log(S[p]) + drift + diffusion * heston.rho * dW_vol;
                            cond_sd[p] = std::hypot(diffusion * rho_perp, settings.exact_min_sd);
                        }
                        S[p] *= std::exp(drift + diffusion * z_spot);
                        v[p] = v[p] + heston.kappa * (heston.theta - v_plus) * dt +
                               heston.xi * sqrt_v_plus * sqdt * dW_vol;
                        cells.cell[p] = ParticleCells::cell_of(K_grid, S[p]);
                    }
                };
                run_in_chunks(threads > 1 ? &pool : nullptr, N, chunk, step);
                ++substep;
                const Time t_now = sub + 1 == n_sub ? t_target : t_prev + dt * static_cast<Real>(sub + 1);

                // Bucket the particles by nearest strike, and read off each
                // bucket's mean variance as the E[v|S] estimate -- of the
                // variance the spot actually diffuses with, max(v, floor).
                // Full-truncation Euler lets v itself go negative, and
                // averaging the raw v understated E[v|S] wherever the Feller
                // condition fails (issue #113).
                cells.fill(K_grid, S, v, settings.variance_floor);
                std::vector<Real> v_sum(nK, 0.0);
                std::vector<std::size_t> count(nK, 0);
                for (std::size_t p = 0; p < N; ++p)
                {
                    const std::size_t b = cells.nearest(K_grid, p, S[p]);
                    v_sum[b] += std::max(v[p], settings.variance_floor);
                    ++count[b];
                }
                const bool kernel = settings.kernel_scale > 0.0;
                Real h = 0.0;
                if (exact)
                    exact_conditional_variance(log_K, uniform_log_step, cond_mean, cond_sd, v, settings.variance_floor, kernel_v,
                                               exact_acc, threads > 1 ? &pool : nullptr,
                                               regularise ? &kernel_var : nullptr,
                                               regularise ? &kernel_neff : nullptr);
                else if (kernel)
                {
                    const Real sigma_atm = sigma_at(nearest_bucket(K_grid, s0), t_now);
                    h = settings.kernel_scale * sigma_atm * s0 *
                        std::sqrt(std::max(t_now, settings.kernel_min_time)) * std::pow(static_cast<Real>(N), -0.2);
                    kernel_conditional_variance(K_grid, cells, h, kernel_v, threads > 1 ? &pool : nullptr,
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
                               static_cast<Real>(clamped_particles) / static_cast<Real>(N * nOut)};
    }

} // namespace quantModeling
