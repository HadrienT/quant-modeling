#include "quantModeling/market/svi_calibration.hpp"

#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>

namespace quantModeling
{

    namespace
    {

        /// Black-Scholes vega under the forward measure: F * phi(d1) * sqrt(T).
        /// The discount factor is dropped -- it is a common scale factor across
        /// every quote in one slice (same T), so it cannot change how they are
        /// weighted relative to each other.
        Real bs_vega_forward(Real forward, Real strike, Real ttm, Real sigma) noexcept
        {
            if (sigma <= 0.0 || ttm <= 0.0 || forward <= 0.0 || strike <= 0.0)
                return 0.0;
            const Real vol_sqrt_t = sigma * std::sqrt(ttm);
            const Real d1 = (std::log(forward / strike) + 0.5 * sigma * sigma * ttm) / vol_sqrt_t;
            return forward * norm_pdf(d1) * std::sqrt(ttm);
        }

    } // namespace

    SVISliceObjective::SVISliceObjective(std::vector<SVISliceQuote> quotes, Real ttm)
        : quotes_(std::move(quotes)), ttm_(ttm)
    {
        Real k_min = 0.0, k_max = 0.0, w_max = 0.01;
        if (!quotes_.empty())
        {
            k_min = k_max = quotes_.front().log_moneyness;
            for (const auto &q : quotes_)
            {
                k_min = std::min(k_min, q.log_moneyness);
                k_max = std::max(k_max, q.log_moneyness);
                w_max = std::max(w_max, q.market_iv * q.market_iv * ttm_);
            }
        }
        const Real k_span = std::max(k_max - k_min, Real(0.1));

        // sigma's lower bound and b's upper bound both matter more than they
        // look: found against a real GOOGL chain, where 1e-4 and
        // 20*w_max/k_span (unbounded above) let several slices collapse to
        // sigma ~ 0.0001 with b in the 3-17 range and rho pinned at +-0.999
        // -- a genuine local optimum on sparse or narrow-k-range slices, not
        // a starting-point problem (multi-start converges to the same
        // degenerate point from every tested start). A sigma this far below
        // any real curvature scale, paired with a b this large, is not a
        // smile any real market produces; bounding both away from that
        // region is cheap insurance against it, not a guess.
        constexpr Real sigma_floor = 0.02;
        constexpr Real b_ceiling = 5.0;

        lower_ = {-10.0 * w_max, 0.0, -0.999, k_min - k_span, sigma_floor};
        upper_ = {10.0 * w_max, std::min(20.0 * w_max / k_span, b_ceiling), 0.999, k_max + k_span, 5.0 * k_span};
    }

    std::vector<Real> SVISliceObjective::residuals(const std::vector<Real> &params) const
    {
        const SVIParams p = unpack(params);
        std::vector<Real> r(quotes_.size());
        for (std::size_t i = 0; i < quotes_.size(); ++i)
            r[i] = svi_implied_vol(quotes_[i].log_moneyness, ttm_, p) - quotes_[i].market_iv;
        return r;
    }

    std::vector<Real> SVISliceObjective::weights() const
    {
        std::vector<Real> w(quotes_.size());
        for (std::size_t i = 0; i < quotes_.size(); ++i)
            w[i] = quotes_[i].weight;
        return w;
    }

    SVIParams SVISliceObjective::unpack(const std::vector<Real> &params) noexcept
    {
        SVIParams p;
        p.a = params[0];
        p.b = params[1];
        p.rho = params[2];
        p.m = params[3];
        p.sigma = params[4];
        return p;
    }

    std::vector<Real> SVISliceObjective::pack(const SVIParams &p)
    {
        return {p.a, p.b, p.rho, p.m, p.sigma};
    }

    std::vector<Real> SVISliceObjective::initial_guess() const
    {
        if (quotes_.empty())
            return {0.04, 0.1, 0.0, 0.0, 0.1};

        Real k_sum = 0.0;
        Real k_min = quotes_.front().log_moneyness, k_max = k_min;
        Real w_min = quotes_.front().market_iv * quotes_.front().market_iv * ttm_;
        for (const auto &q : quotes_)
        {
            k_sum += q.log_moneyness;
            k_min = std::min(k_min, q.log_moneyness);
            k_max = std::max(k_max, q.log_moneyness);
            w_min = std::min(w_min, q.market_iv * q.market_iv * ttm_);
        }

        const Real m0 = k_sum / static_cast<Real>(quotes_.size());
        const Real k_span = std::max(k_max - k_min, Real(0.1));
        const Real sigma0 = std::max(0.1 * k_span, Real(0.02)); // matches the constructor's sigma floor
        const Real b0 = std::max(0.1 * w_min / std::max(k_span, Real(1e-3)), Real(1e-3));
        constexpr Real rho0 = 0.0;
        // At rho = 0, the slice minimum is a + b*sigma -- pick a0 so that
        // minimum roughly matches the smallest observed total variance.
        const Real a0 = w_min - b0 * sigma0;

        return {a0, b0, rho0, m0, sigma0};
    }

    std::vector<std::vector<Real>> SVISliceObjective::initial_guess_candidates() const
    {
        const std::vector<Real> base = initial_guess();
        if (base.size() != 5)
            return {base};

        const Real a0 = base[0], b0 = base[1], m0 = base[3], sigma0 = base[4];

        std::vector<std::vector<Real>> candidates;
        for (const Real rho0 : {0.0, -0.6, 0.6, -0.3, 0.3})
            for (const Real scale : {1.0, 0.4, 2.5})
                candidates.push_back({a0, b0, rho0, m0, std::max(sigma0 * scale, Real(1e-4))});
        return candidates;
    }

    namespace detail
    {
        namespace
        {
            /// Solves the n x n system M x = rhs in place by Gaussian elimination
            /// with partial pivoting; false when a pivot is negligible against
            /// the matrix's scale (a singular face).
            bool solve_small(std::array<std::array<Real, 6>, 6> &M, std::array<Real, 6> &rhs, std::size_t n)
            {
                Real scale = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                    for (std::size_t j = 0; j < n; ++j)
                        scale = std::max(scale, std::fabs(M[i][j]));
                if (!(scale > 0.0))
                    return false;
                for (std::size_t col = 0; col < n; ++col)
                {
                    std::size_t piv = col;
                    for (std::size_t i = col + 1; i < n; ++i)
                        if (std::fabs(M[i][col]) > std::fabs(M[piv][col]))
                            piv = i;
                    if (std::fabs(M[piv][col]) <= 1e-13 * scale)
                        return false;
                    std::swap(M[piv], M[col]);
                    std::swap(rhs[piv], rhs[col]);
                    for (std::size_t i = col + 1; i < n; ++i)
                    {
                        const Real f = M[i][col] / M[col][col];
                        for (std::size_t j = col; j < n; ++j)
                            M[i][j] -= f * M[col][j];
                        rhs[i] -= f * rhs[col];
                    }
                }
                for (std::size_t i = n; i-- > 0;)
                {
                    Real acc = rhs[i];
                    for (std::size_t j = i + 1; j < n; ++j)
                        acc -= M[i][j] * rhs[j];
                    rhs[i] = acc / M[i][i];
                }
                return true;
            }
        } // namespace

        SviLinearFit svi_linear_fit(const std::vector<Real> &y, const std::vector<Real> &z,
                                    const std::vector<Real> &u, const SviLinearBounds &bounds)
        {
            // x = (a, c, d), phi_i = (1, sqrt(y_i^2 + 1), y_i). The weights are
            // scaled by their largest so the normal matrix is O(1).
            const std::size_t n = y.size();
            Real u_max = 0.0;
            for (const Real ui : u)
                u_max = std::max(u_max, ui);
            const Real inv_u = u_max > 0.0 ? 1.0 / u_max : 1.0;
            std::array<std::array<Real, 3>, 3> H{};
            std::array<Real, 3> g{};
            std::vector<std::array<Real, 3>> phi(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                phi[i] = {1.0, std::sqrt(y[i] * y[i] + 1.0), y[i]};
                const Real ui = u[i] * inv_u;
                for (std::size_t r = 0; r < 3; ++r)
                {
                    g[r] += ui * z[i] * phi[i][r];
                    for (std::size_t c = 0; c < 3; ++c)
                        H[r][c] += ui * phi[i][r] * phi[i][c];
                }
            }
            // Constraints G x <= h.
            const Real rm = bounds.rho_max;
            const std::array<std::array<Real, 3>, 6> G{{{-1.0, 0.0, 0.0},
                                                        {1.0, 0.0, 0.0},
                                                        {0.0, -1.0, 0.0},
                                                        {0.0, 1.0, 0.0},
                                                        {0.0, -rm, 1.0},
                                                        {0.0, -rm, -1.0}}};
            const std::array<Real, 6> h{-bounds.a_lo, bounds.a_hi, 0.0, bounds.c_hi, 0.0, 0.0};
            const Real feas_tol = 1e-12 * (1.0 + std::max({std::fabs(bounds.a_lo), std::fabs(bounds.a_hi), bounds.c_hi}));

            auto cost_of = [&](const std::array<Real, 3> &x)
            {
                Real acc = 0.0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real e = x[0] * phi[i][0] + x[1] * phi[i][1] + x[2] * phi[i][2] - z[i];
                    acc += u[i] * e * e;
                }
                return acc;
            };

            SviLinearFit best;
            bool have = false;
            std::array<std::size_t, 3> active{};
            // Every subset of at most three constraints, by bitmask.
            for (unsigned mask = 0; mask < (1u << 6); ++mask)
            {
                std::size_t m = 0;
                for (std::size_t j = 0; j < 6; ++j)
                    if (mask & (1u << j))
                    {
                        if (m == 3)
                        {
                            m = 4;
                            break;
                        }
                        active[m++] = j;
                    }
                if (m > 3)
                    continue;
                // KKT system [H A^T; A 0] [x; lambda] = [g; h_S].
                std::array<std::array<Real, 6>, 6> K{};
                std::array<Real, 6> rhs{};
                for (std::size_t r = 0; r < 3; ++r)
                {
                    for (std::size_t c = 0; c < 3; ++c)
                        K[r][c] = H[r][c];
                    rhs[r] = g[r];
                }
                for (std::size_t q = 0; q < m; ++q)
                {
                    for (std::size_t c = 0; c < 3; ++c)
                    {
                        K[3 + q][c] = G[active[q]][c];
                        K[c][3 + q] = G[active[q]][c];
                    }
                    rhs[3 + q] = h[active[q]];
                }
                if (!solve_small(K, rhs, 3 + m))
                    continue;
                const std::array<Real, 3> x{rhs[0], rhs[1], rhs[2]};
                bool feasible = true;
                for (std::size_t j = 0; j < 6 && feasible; ++j)
                    feasible = G[j][0] * x[0] + G[j][1] * x[1] + G[j][2] * x[2] <= h[j] + feas_tol;
                if (!feasible)
                    continue;
                const Real cost = cost_of(x);
                if (!have || cost < best.cost)
                {
                    have = true;
                    best = {x[0], x[1], x[2], cost};
                }
            }
            if (!have)
            {
                // Unreachable with a_lo <= a_hi and c_hi >= 0 (the vertex a = a_lo,
                // c = d = 0 always solves), kept so a bad box cannot return garbage.
                const std::array<Real, 3> x{std::clamp(Real(0.0), bounds.a_lo, bounds.a_hi), 0.0, 0.0};
                best = {x[0], x[1], x[2], cost_of(x)};
            }
            return best;
        }

        Real svi_profile_cost(const std::vector<SVISliceQuote> &quotes, Real ttm, Real m, Real sigma,
                              const SviLinearBounds &bounds, SVIParams &params)
        {
            const std::size_t n = quotes.size();
            std::vector<Real> y(n), z(n), u(n), w0(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                y[i] = (quotes[i].log_moneyness - m) / sigma;
                w0[i] = quotes[i].market_iv * quotes[i].market_iv * ttm;
            }
            auto to_params = [&](const SviLinearFit &f)
            {
                SVIParams p;
                p.a = f.a;
                p.m = m;
                p.sigma = sigma;
                p.b = f.c / sigma;
                p.rho = f.c > 0.0 ? std::clamp(f.d / f.c, -bounds.rho_max, bounds.rho_max) : 0.0;
                return p;
            };
            auto iv_cost = [&](const SVIParams &p)
            {
                Real acc = 0.0;
                for (const auto &q : quotes)
                {
                    const Real e = svi_implied_vol(q.log_moneyness, ttm, p) - q.market_iv;
                    acc += q.weight * e * e;
                }
                return acc;
            };
            // Gauss-Newton on sqrt(w / T): linearised at the current total
            // variances w0, the implied-vol residual is (w - z) / (2 T v0) with
            // z = w0 + 2 T v0 (iv - v0), so each step is a linear fit with
            // weights weight / (2 T v0)^2. The first step, at the market's own
            // variances, is the classic vega-like reweighting of the
            // total-variance fit.
            Real v_floor = std::numeric_limits<Real>::infinity();
            for (const auto &q : quotes)
                v_floor = std::min(v_floor, q.market_iv);
            v_floor = std::max(Real(1e-3) * v_floor, Real(1e-6));
            SVIParams current{};
            Real current_cost = std::numeric_limits<Real>::infinity();
            SviLinearFit current_fit{};
            constexpr std::size_t max_steps = 50;
            for (std::size_t step = 0; step < max_steps; ++step)
            {
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real v0 = std::max(std::sqrt(std::max(w0[i], Real(0.0)) / ttm), v_floor);
                    const Real w_lin = v0 * v0 * ttm;
                    z[i] = w_lin + 2.0 * ttm * v0 * (quotes[i].market_iv - v0);
                    u[i] = quotes[i].weight / (4.0 * ttm * ttm * v0 * v0);
                }
                SviLinearFit fit = svi_linear_fit(y, z, u, bounds);
                SVIParams trial = to_params(fit);
                Real trial_cost = iv_cost(trial);
                if (std::isfinite(current_cost) && !(trial_cost < current_cost))
                {
                    // Backtrack along the segment to the new fit: the polytope is
                    // convex, so every point on it is feasible.
                    bool improved = false;
                    for (Real t = 0.5; t > 1e-4; t *= 0.5)
                    {
                        SviLinearFit mid{current_fit.a + t * (fit.a - current_fit.a),
                                         current_fit.c + t * (fit.c - current_fit.c),
                                         current_fit.d + t * (fit.d - current_fit.d), 0.0};
                        const SVIParams p = to_params(mid);
                        const Real c = iv_cost(p);
                        if (c < current_cost)
                        {
                            fit = mid;
                            trial = p;
                            trial_cost = c;
                            improved = true;
                            break;
                        }
                    }
                    if (!improved)
                        break;
                }
                const Real previous = current_cost;
                current = trial;
                current_cost = trial_cost;
                current_fit = fit;
                if (std::isfinite(previous) && previous - current_cost <= 1e-13 * previous)
                    break;
                for (std::size_t i = 0; i < n; ++i)
                    w0[i] = svi_total_variance(quotes[i].log_moneyness, current);
            }
            params = current;
            return current_cost;
        }
    } // namespace detail

    namespace
    {
        struct SviCandidate
        {
            SVIParams params;
            Real cost = std::numeric_limits<Real>::infinity();
            bool arbitrage_free = false;
            std::size_t iterations = 0;
            bool converged = false;
        };

        /// Arbitrage-free candidates first, then the lower weighted cost.
        bool better(const SviCandidate &x, const SviCandidate &y)
        {
            if (x.arbitrage_free != y.arbitrage_free)
                return x.arbitrage_free;
            return x.cost < y.cost;
        }
    } // namespace

    SVISliceCalibration calibrate_svi_slice(
        std::vector<SVISliceQuote> quotes, Real ttm,
        const calibration::LevenbergMarquardtSettings &settings)
    {
        const auto began = std::chrono::steady_clock::now();
        SVISliceCalibration result;
        result.ttm = ttm;

        if (quotes.empty())
        {
            result.params = SVIParams{};
            result.butterfly_arbitrage_free = false;
            return result;
        }

        Real k_min = quotes.front().log_moneyness, k_max = k_min;
        for (const auto &q : quotes)
        {
            k_min = std::min(k_min, q.log_moneyness);
            k_max = std::max(k_max, q.log_moneyness);
        }

        const SVISliceObjective objective(quotes, ttm);
        const std::vector<Real> lo = objective.lower_bounds(), hi = objective.upper_bounds();
        // Packed [a, b, rho, m, sigma]: the outer search's box is m's and
        // sigma's, the linear box a's, b's and rho's.
        const Real m_lo = lo[3], m_hi = hi[3];
        const Real ls_lo = std::log(lo[4]), ls_hi = std::log(hi[4]);
        const Real rho_max = std::min(-lo[2], hi[2]);
        auto box = [&](Real sigma)
        {
            detail::SviLinearBounds b;
            b.a_lo = lo[0];
            b.a_hi = hi[0];
            b.c_hi = hi[1] * sigma;
            b.rho_max = rho_max;
            return b;
        };
        // The search runs in (m, ln sigma), clamped to the box; a point
        // outside pays its squared distance so the simplex comes back.
        auto profile = [&](Real m, Real ls, SVIParams &p)
        {
            const Real mc = std::clamp(m, m_lo, m_hi), lc = std::clamp(ls, ls_lo, ls_hi);
            const Real sigma = std::exp(lc);
            const Real cost = detail::svi_profile_cost(quotes, ttm, mc, sigma, box(sigma), p);
            const Real out = (m - mc) * (m - mc) + (ls - lc) * (ls - lc);
            return cost * (1.0 + out) + out * 1e-12;
        };

        // A grid over the quoted range and sigma's scales, then Nelder-Mead
        // from its best points.
        const Real k_span = std::max(k_max - k_min, Real(0.1));
        struct GridPoint
        {
            Real m, ls, cost;
        };
        std::vector<GridPoint> grid;
        for (const Real fm : {0.1, 0.3, 0.5, 0.7, 0.9})
            for (const Real fs : {0.05, 0.15, 0.4, 1.0})
            {
                const Real m = k_min + fm * (k_max - k_min);
                const Real ls = std::clamp(std::log(fs * k_span), ls_lo, ls_hi);
                SVIParams p;
                grid.push_back({m, ls, profile(m, ls, p)});
            }
        std::sort(grid.begin(), grid.end(), [](const GridPoint &x, const GridPoint &y)
                  { return x.cost < y.cost; });

        // The cost of a zero smile: the scale an absolute tolerance is read on.
        Real scale = 0.0;
        for (const auto &q : quotes)
            scale += q.weight * q.market_iv * q.market_iv;
        constexpr std::size_t n_starts = 3;
        const std::size_t max_iterations = std::max<std::size_t>(settings.max_iterations, 1);
        SviCandidate best;
        bool have = false;
        std::size_t total_iterations = 0;
        for (std::size_t s = 0; s < std::min(n_starts, grid.size()); ++s)
        {
            // Nelder-Mead, standard coefficients (Lagarias et al. 1998).
            std::array<std::array<Real, 2>, 3> x{{{grid[s].m, grid[s].ls},
                                                  {grid[s].m + 0.1 * k_span, grid[s].ls},
                                                  {grid[s].m, grid[s].ls + 0.5}}};
            std::array<Real, 3> f{};
            SVIParams scratch;
            for (std::size_t i = 0; i < 3; ++i)
                f[i] = profile(x[i][0], x[i][1], scratch);
            bool converged = false;
            std::size_t it = 0;
            for (; it < max_iterations; ++it)
            {
                std::array<std::size_t, 3> o{0, 1, 2};
                std::sort(o.begin(), o.end(), [&](std::size_t i, std::size_t j)
                          { return f[i] < f[j]; });
                const auto xb = x[o[0]], xm = x[o[1]], xw = x[o[2]];
                const Real fb = f[o[0]], fm = f[o[1]], fw = f[o[2]];
                const Real size = std::max({std::fabs(xm[0] - xb[0]), std::fabs(xw[0] - xb[0]),
                                            std::fabs(xm[1] - xb[1]), std::fabs(xw[1] - xb[1])});
                // Converged when the vertices agree to the cost's rounding
                // (relative, with an absolute floor at the scale of the
                // quotes for a fit that reaches zero) and the simplex is
                // small, or when it has collapsed.
                if ((fw - fb <= 1e-12 * fb + 1e-20 * scale && size <= 1e-7) || size <= 1e-11)
                {
                    converged = true;
                    break;
                }
                const std::array<Real, 2> c{0.5 * (xb[0] + xm[0]), 0.5 * (xb[1] + xm[1])};
                auto along = [&](Real t) -> std::array<Real, 2>
                { return {c[0] + t * (xw[0] - c[0]), c[1] + t * (xw[1] - c[1])}; };
                const auto xr = along(-1.0);
                const Real fr = profile(xr[0], xr[1], scratch);
                if (fr < fb)
                {
                    const auto xe = along(-2.0);
                    const Real fe = profile(xe[0], xe[1], scratch);
                    if (fe < fr)
                        x[o[2]] = xe, f[o[2]] = fe;
                    else
                        x[o[2]] = xr, f[o[2]] = fr;
                    continue;
                }
                if (fr < fm)
                {
                    x[o[2]] = xr, f[o[2]] = fr;
                    continue;
                }
                const bool outside = fr < fw;
                const auto xc = along(outside ? -0.5 : 0.5);
                const Real fc = profile(xc[0], xc[1], scratch);
                if (fc < (outside ? fr : fw))
                {
                    x[o[2]] = xc, f[o[2]] = fc;
                    continue;
                }
                // Shrink towards the best vertex.
                for (const std::size_t i : {o[1], o[2]})
                {
                    x[i] = {xb[0] + 0.5 * (x[i][0] - xb[0]), xb[1] + 0.5 * (x[i][1] - xb[1])};
                    f[i] = profile(x[i][0], x[i][1], scratch);
                }
            }
            total_iterations += it;
            const std::size_t ib = static_cast<std::size_t>(std::min_element(f.begin(), f.end()) - f.begin());
            SviCandidate cand;
            const Real mc = std::clamp(x[ib][0], m_lo, m_hi), lc = std::clamp(x[ib][1], ls_lo, ls_hi);
            const Real sigma = std::exp(lc);
            cand.cost = detail::svi_profile_cost(quotes, ttm, mc, sigma, box(sigma), cand.params);
            cand.arbitrage_free = svi_is_butterfly_arbitrage_free(cand.params, k_min, k_max);
            cand.iterations = it;
            cand.converged = converged;
            if (!have || better(cand, best))
            {
                have = true;
                best = cand;
            }
        }

        result.params = best.params;
        result.butterfly_arbitrage_free = best.arbitrage_free;
        result.report.params = SVISliceObjective::pack(best.params);
        result.report.iterations = total_iterations;
        result.report.converged = best.converged;
        const std::vector<Real> r = objective.residuals(result.report.params);
        Real ss = 0.0, worst = 0.0;
        for (const Real ri : r)
        {
            ss += ri * ri;
            worst = std::max(worst, std::fabs(ri));
        }
        result.report.rmse = r.empty() ? 0.0 : std::sqrt(ss / static_cast<Real>(r.size()));
        result.report.worst_residual = worst;
        result.report.wall_time_seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        return result;
    }

    std::vector<SVISliceQuote> svi_quotes_from_raw_surface(
        const RawVolSurface &surface, Real ttm, Real ttm_tolerance)
    {
        std::vector<SVISliceQuote> out;
        const Real forward = surface.forward(ttm);

        for (const auto &q : surface.quotes())
        {
            if (!q.has_iv || std::abs(q.ttm - ttm) > ttm_tolerance)
                continue;

            SVISliceQuote sq;
            sq.log_moneyness = surface.log_moneyness(q.strike, ttm);
            sq.market_iv = q.implied_vol;
            // Call and put vega coincide under Black-Scholes at the same
            // (S, K, T, sigma), so is_call does not affect the weight.
            const Real vega = bs_vega_forward(forward, q.strike, ttm, q.implied_vol);
            if (surface.ingestion_cleaned() && q.ask > q.bid)
            {
                // WP 31 D4: the residual counts in half-spreads of vol, the
                // quote's own IV error (Hentschel 2003), so the weight is
                // that error's inverse variance. The half-spread is
                // undiscounted to match the forward vega, and floored at
                // 0.01 vol point so a one-tick spread does not take the slice.
                const Real half_spread = 0.5 * (q.ask - q.bid) / surface.discount(ttm);
                const Real iv_half_spread = std::max(half_spread / std::max(vega, Real(1e-300)), Real(1e-4));
                sq.weight = 1.0 / (iv_half_spread * iv_half_spread);
            }
            else
                sq.weight = std::max(vega, Real(1e-8));
            out.push_back(sq);
        }
        return out;
    }

    bool svi_slices_are_calendar_arbitrage_free(
        const SVISliceCalibration &shorter, const SVISliceCalibration &longer,
        Real k_min, Real k_max, std::size_t n_grid)
    {
        if (!(shorter.ttm < longer.ttm))
            return false; // caller must pass the pair in maturity order
        if (n_grid < 2 || !(k_max > k_min))
            return false;

        for (std::size_t i = 0; i < n_grid; ++i)
        {
            const Real t = static_cast<Real>(i) / static_cast<Real>(n_grid - 1);
            const Real k = k_min + t * (k_max - k_min);
            const Real w_short = svi_total_variance(k, shorter.params);
            const Real w_long = svi_total_variance(k, longer.params);
            if (w_long < w_short)
                return false;
        }
        return true;
    }

} // namespace quantModeling
