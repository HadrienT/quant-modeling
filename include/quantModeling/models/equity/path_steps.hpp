#ifndef QM_MODELS_EQUITY_PATH_STEPS_HPP
#define QM_MODELS_EQUITY_PATH_STEPS_HPP

#include <algorithm>
#include <cmath>
#include <vector>

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"

/**
 * @file path_steps.hpp
 * @brief The models' time steps as flat functors, host and device
 *        (blueprint/wp/19-gpu.md §4, lot G1).
 *
 * One step of each diffusion, written once: the CPU simulation models
 * (LocalVolSimModel, SLVSimModel, BatesSimModel) call these, and the GPU
 * kernels will call the same code on plain arrays -- no virtual call, no
 * allocation, no container, only pointers to grids the caller owns.
 *
 * Templated on the number type T like the models (double, or aad::Number on
 * the CPU for adjoint risks); a GPU kernel only ever instantiates T = double.
 * The arithmetic is the models' own, operation for operation: moving it here
 * changed no price (the existing tests pin them).
 */

namespace quantModeling::mc
{

    /// A T's value as a double (the grid cell is chosen on the value; only
    /// the weights inside it are differentiated).
    QM_HOST_DEVICE inline double value_of(double x)
    {
        return x;
    }
    template <class T>
    double value_of(const T &x)
    {
        return x.value();
    }

    /// First index i with x[i] >= v in the sorted x[0..n) (n if none):
    /// std::lower_bound, written out so that it compiles for the device.
    QM_HOST_DEVICE inline int lower_index(const Real *x, int n, double v)
    {
        int lo = 0, hi = n;
        while (lo < hi)
        {
            const int mid = lo + (hi - lo) / 2;
            if (x[mid] < v)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    /// lower_index(x, n, v), started from a guess: `hint` is the answer of
    /// the path's previous lookup, and is set to this one. A path's time
    /// moves by at most one node a step and its spot by a few (the page's
    /// strikes are 1.2 % apart in log-moneyness, about a day's move), so
    /// the answer is a short walk from the hint -- one load a node, where
    /// the bisection takes log2(n) dependent ones (7 on the page's grids).
    /// Past kWalk nodes it falls back to the bisection. The answer is
    /// unique (the first i with x[i] >= v): the walk stops on it, so it is
    /// lower_index's exactly, NaN included (both give 0).
    ///
    /// The GPU's SLV adjoint (phoenix autocall, page grid, 65 536 paths, one
    /// V100, 2026-11-24): its four bisections a step were 21 % of the
    /// kernel's stall samples; with the hints the kernel went 17.3 -> 16.4 ms,
    /// the same bits (WP 26 §25).
    QM_HOST_DEVICE inline int lower_index_from(const Real *x, int n, double v, int &hint)
    {
        constexpr int kWalk = 4;
        int i = hint;
        int walked = (i >= 0 && i <= n) ? 0 : kWalk + 1;
        while (walked <= kWalk && i < n && x[i] < v) // the answer is to the right
            ++i, ++walked;
        while (walked <= kWalk && i > 0 && !(x[i - 1] < v)) // to the left
            --i, ++walked;
        if (walked > kWalk) // stopped by the bound, not on the answer
            i = lower_index(x, n, v);
        hint = i;
        return i;
    }

    /// A path's last strike and time indices (lower_index_from's hints) for
    /// the lookups of one grid: -1 before its first lookup.
    struct GridHint
    {
        int k = -1, t = -1;
    };

    /// The bracketing pair (i0, i1) of v in the grid x[0..n), n >= 2, as the
    /// models always chose it: i1 = lower_index clamped to the last node,
    /// i0 its left neighbour (i1 bumped to 1 at the left edge). `hint`, when
    /// given, starts the search there (lower_index_from).
    QM_HOST_DEVICE inline void bracket(const Real *x, int n, double v, int &i0, int &i1, int *hint = nullptr)
    {
        i1 = hint ? lower_index_from(x, n, v, *hint) : lower_index(x, n, v);
        if (i1 >= n)
            i1 = n - 1;
        i0 = (i1 > 0) ? i1 - 1 : 0;
        if (i0 == i1)
        {
            if (i1 > 0)
                i0 = i1 - 1;
            else
                i1 = 1;
        }
    }

    /// A strike x time grid of values, K-major: value(i, j) = v[i * nT + j].
    template <class T>
    struct GridView
    {
        const Real *K = nullptr;
        int nK = 0;
        const Real *T_grid = nullptr;
        int nT = 0;
        const T *v = nullptr;
        /// node_slope's (a, b, c) of every strike node, 3 nK doubles
        /// (node_slopes()), or null: computed at each lookup. They depend
        /// on the strikes only; the GPU's scripts read them, which saves
        /// the lookup's four divisions (issue #419). One V100, 2026-12-02,
        /// the same bits: compiled barrier_lv price under Philox 10.27 ->
        /// 8.31 ms, asian_lv 24.62 -> 19.38; the local-vol adjoint kernel on
        /// the page's grid 15.68 -> 13.52 ms (european call, 100 000 paths).
        const double *slope = nullptr;

        QM_HOST_DEVICE const T &at(int i, int j) const
        {
            return v[static_cast<long>(i) * nT + j];
        }

        /// The slope of the strike interpolation at node i as a combination
        /// of the node values, m(i) = a y(i-1) + b y(i) + c y(i+1): the
        /// weighted three-point difference inside, one-sided at the two ends.
        QM_HOST_DEVICE void node_slope(int i, double &a, double &b, double &c) const
        {
            if (slope != nullptr)
            {
                a = slope[3 * i], b = slope[3 * i + 1], c = slope[3 * i + 2];
                return;
            }
            if (i == 0)
            {
                const double hr = K[1] - K[0];
                a = 0.0, b = -1.0 / hr, c = 1.0 / hr;
            }
            else if (i == nK - 1)
            {
                const double hl = K[i] - K[i - 1];
                a = -1.0 / hl, b = 1.0 / hl, c = 0.0;
            }
            else
            {
                const double hl = K[i] - K[i - 1], hr = K[i + 1] - K[i];
                a = -hr / (hl * (hl + hr));
                c = hl / (hr * (hl + hr));
                b = -(a + c);
            }
        }

        /// node_slope of every node, (a, b, c) at 3 i: the table `slope`
        /// points to, from the same expressions, so the same bits.
        std::vector<double> node_slopes() const
        {
            GridView g{K, nK, T_grid, nT, nullptr};
            std::vector<double> out(3 * static_cast<std::size_t>(nK > 1 ? nK : 0));
            for (int i = 0; nK > 1 && i < nK; ++i)
                g.node_slope(i, out[3 * i], out[3 * i + 1], out[3 * i + 2]);
            return out;
        }

        /**
         * The local vol's strike interpolation since 2026-11-16 (maintainer's
         * decision, WP 27 §14.15): a cubic Hermite through the nodes with
         * finite-difference slopes (the weighted three-point one inside --
         * exact for a quadratic -- one-sided at the two ends), so the
         * surface is C¹ in the spot, which a pathwise second derivative
         * needs, and it is a linear function of the node values, so an
         * adjoint is still a share per node. In the cell (i0, i1) the value
         * is sum_k w[k] value(idx[k], j): four nodes, i0 - 1 .. i1 + 1
         * (clamped at the ends, where the outer weight is 0). The weights
         * are functions of the spot itself (T) inside the grid and constants
         * outside, where the surface is flat in S; dw[k] = d w[k] / d S
         * (0 outside), not computed when `dw` is null (a lookup of the value
         * alone, #451). A two-node grid, or values linear in the strike, give
         * the linear interpolation.
         */
        QM_HOST_DEVICE void strike_hermite(const T &S_t, int idx[4], T w[4], T dw[4], int *hint = nullptr) const
        {
            const double S_raw = value_of(S_t);
            const double Sc = std::clamp(S_raw, K[0], K[nK - 1]);
            const bool inside = Sc == S_raw;
            int i0, i1;
            bracket(K, nK, Sc, i0, i1, hint);
            const double h = K[i1] - K[i0];
            idx[0] = i0 > 0 ? i0 - 1 : i0;
            idx[1] = i0;
            idx[2] = i1;
            idx[3] = i1 + 1 < nK ? i1 + 1 : i1;
            if (h <= 1e-12)
            {
                w[0] = w[2] = w[3] = T(0.0), w[1] = T(1.0);
                if (dw != nullptr)
                    dw[0] = dw[1] = dw[2] = dw[3] = T(0.0);
                return;
            }
            double a0, b0, c0, a1, b1, c1;
            node_slope(i0, a0, b0, c0);
            node_slope(i1, a1, b1, c1);
            const T u = inside ? T((S_t - K[i0]) / h) : T((Sc - K[i0]) / h);
            const T u2 = u * u, u3 = u2 * u;
            const T h00 = 2.0 * u3 - 3.0 * u2 + 1.0, h10 = u3 - 2.0 * u2 + u;
            const T h01 = -2.0 * u3 + 3.0 * u2, h11 = u3 - u2;
            // y(i0 - 1) enters through m(i0) only, y(i1 + 1) through m(i1).
            w[0] = h * h10 * a0;
            w[1] = h00 + h * h10 * b0 + h * h11 * a1;
            w[2] = h01 + h * h10 * c0 + h * h11 * b1;
            w[3] = h * h11 * c1;
            if (dw == nullptr)
                return;
            if (!inside)
            {
                dw[0] = dw[1] = dw[2] = dw[3] = T(0.0);
                return;
            }
            const T d00 = (6.0 * u2 - 6.0 * u) / h, d10 = (3.0 * u2 - 4.0 * u + 1.0) / h;
            const T d01 = (-6.0 * u2 + 6.0 * u) / h, d11 = (3.0 * u2 - 2.0 * u) / h;
            dw[0] = h * d10 * a0;
            dw[1] = d00 + h * d10 * b0 + h * d11 * a1;
            dw[2] = d01 + h * d10 * c0 + h * d11 * b1;
            dw[3] = h * d11 * c1;
        }

        /// The second derivatives of strike_hermite's weights in the spot,
        /// d2w[k] = d² w[k] / d S², on the same four nodes: what the exact
        /// second order through the grid needs (WP 27 §14.16). 0 outside the
        /// strikes, where the surface is flat. They jump at the nodes (the
        /// interpolation is C¹, not C²), which a pathwise second derivative
        /// allows.
        QM_HOST_DEVICE void strike_hermite_curvature(double S, int idx[4], double d2w[4]) const
        {
            const double Sc = std::clamp(S, K[0], K[nK - 1]);
            int i0, i1;
            bracket(K, nK, Sc, i0, i1);
            idx[0] = i0 > 0 ? i0 - 1 : i0;
            idx[1] = i0;
            idx[2] = i1;
            idx[3] = i1 + 1 < nK ? i1 + 1 : i1;
            strike_hermite_curvature_in(i0, i1, S, d2w);
        }

        /// The same in the cell (i0, i1) already found -- strike_hermite's
        /// idx[1] and idx[2] -- without its search: a backward step looks
        /// its cell up once (#725, the reverse rule of the vol's slope).
        QM_HOST_DEVICE void strike_hermite_curvature_in(int i0, int i1, double S, double d2w[4]) const
        {
            d2w[0] = d2w[1] = d2w[2] = d2w[3] = 0.0;
            const double h = K[i1] - K[i0];
            if (h <= 1e-12 || S < K[0] || S > K[nK - 1])
                return;
            double a0, b0, c0, a1, b1, c1;
            node_slope(i0, a0, b0, c0);
            node_slope(i1, a1, b1, c1);
            const double u = (S - K[i0]) / h, h2 = h * h;
            const double e00 = (12.0 * u - 6.0) / h2, e10 = (6.0 * u - 4.0) / h2;
            const double e01 = (-12.0 * u + 6.0) / h2, e11 = (6.0 * u - 2.0) / h2;
            d2w[0] = h * e10 * a0;
            d2w[1] = e00 + h * e10 * b0 + h * e11 * a1;
            d2w[2] = e01 + h * e10 * c0 + h * e11 * b1;
            d2w[3] = h * e11 * c1;
        }

        /// The third derivatives of strike_hermite's weights in the spot,
        /// d3w[k] = d^3 w[k] / d S^3: constant in a cell (the Hermite basis
        /// is cubic in u = (S - K[i0]) / h, its third derivatives 12, 6,
        /// -12 and 6 over h^3), 0 outside the strikes. The tangent of the
        /// curvature (second order through a Milstein step, #725).
        QM_HOST_DEVICE void strike_hermite_third(double S, int idx[4], double d3w[4]) const
        {
            const double Sc = std::clamp(S, K[0], K[nK - 1]);
            int i0, i1;
            bracket(K, nK, Sc, i0, i1);
            const double h = K[i1] - K[i0];
            idx[0] = i0 > 0 ? i0 - 1 : i0;
            idx[1] = i0;
            idx[2] = i1;
            idx[3] = i1 + 1 < nK ? i1 + 1 : i1;
            d3w[0] = d3w[1] = d3w[2] = d3w[3] = 0.0;
            if (h <= 1e-12 || Sc != S)
                return;
            double a0, b0, c0, a1, b1, c1;
            node_slope(i0, a0, b0, c0);
            node_slope(i1, a1, b1, c1);
            const double h3 = h * h * h;
            const double f00 = 12.0 / h3, f10 = 6.0 / h3, f01 = -12.0 / h3, f11 = 6.0 / h3;
            d3w[0] = h * f10 * a0;
            d3w[1] = f00 + h * f10 * b0 + h * f11 * a1;
            d3w[2] = f01 + h * f10 * c0 + h * f11 * b1;
            d3w[3] = h * f11 * c1;
        }

        /// Strike weight of S_t in its cell: a function of the spot itself
        /// (T) inside the grid, a constant outside where the surface is flat
        /// in S. Sets the cell (i0, i1).
        QM_HOST_DEVICE T strike_weight(const T &S_t, int &i0, int &i1, int *hint = nullptr) const
        {
            const double S_raw = value_of(S_t);
            const double S = std::clamp(S_raw, K[0], K[nK - 1]);
            const bool inside = S == S_raw;
            bracket(K, nK, S, i0, i1, hint);
            const double K0 = K[i0];
            const double dK = K[i1] - K0;
            return dK <= 1e-12 ? T(0.0) : inside ? T((S_t - K0) / dK)
                                                 : T((S - K0) / dK);
        }
    };

    /// Local vol: C¹ in the strike (GridView::strike_hermite), linear in
    /// time, floored at 1e-6 -- LocalVolSimModel's lookup, the same as
    /// models/volatility.hpp's GridLocalVol::value(), generalised so the
    /// nodes can be Number. (Bilinear until 2026-11-16: its slope in the spot
    /// jumped at every strike, which a pathwise second derivative cannot
    /// see.) The cell is chosen on the double value of the spot, but the
    /// strike weights are functions of the spot itself (T): sigma_loc(S_t)
    /// moves with S_t, and S_t with every earlier vol, so dropping that
    /// dependence would lose the part of a local vega (and of the delta)
    /// that flows through the path -- measured at ~19 % of the vega on a
    /// skewed SPY surface before this was fixed. Outside the grid the vol is
    /// flat in S, so the weights are then constants.
    template <class T>
    QM_HOST_DEVICE T local_vol_bilinear(const GridView<T> &g, const T &S_t, double t, GridHint *hint = nullptr)
    {
        using std::max;
        int idx[4], j0, j1;
        T w[4];
        g.strike_hermite(S_t, idx, w, nullptr, hint ? &hint->k : nullptr);
        t = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
        bracket(g.T_grid, g.nT, t, j0, j1, hint ? &hint->t : nullptr);
        const double T0 = g.T_grid[j0];
        const double dT = g.T_grid[j1] - T0;
        const double wT = (dT > 1e-12) ? (t - T0) / dT : 0.0;
        T sigma = T(0.0);
        for (int k = 0; k < 4; ++k)
            sigma = sigma + w[k] * ((1.0 - wT) * g.at(idx[k], j0) + wT * g.at(idx[k], j1));
        return max(sigma, 1e-6);
    }

    /// SLV leverage (SLVSimModel), floored at 1e-4.
    /// Bilinear in K, but *staircase* in T -- not the smooth bilinear
    /// bracketing mc::local_vol_bilinear() uses. This has to
    /// match market/slv_calibration.hpp's own convention exactly, not
    /// just look plausible: column j there was calibrated by stepping
    /// particles *from* column j-1's leverage held constant across the
    /// whole interval (T_grid[j-1], T_grid[j]], and reading off the
    /// resulting distribution at T_grid[j] -- so column j-1, not a
    /// blend of j-1 and j, is what is actually valid on that interval.
    /// Smoothly blending toward column j partway through the interval
    /// was tried first and measurably biased option prices (caught by
    /// SLVSimModel.CalibratedToFlatVolReproducesBlackScholes, off by
    /// ~6% at one strike -- more than Monte Carlo noise could explain).
    /// t <= T_grid.front() uses column 0 itself: the calibration's
    /// bootstrap step uses a single scalar leverage (every particle
    /// starts exactly at s0, so there is no S-dependence to speak of
    /// yet), which column 0 already approximates closely for a short
    /// first interval, and is not otherwise stored anywhere to look up.
    template <class T>
    QM_HOST_DEVICE T leverage_staircase(const GridView<T> &g, const T &S_t, double t, GridHint *hint = nullptr)
    {
        using std::max;
        int i0, i1;
        const T wK = g.strike_weight(S_t, i0, i1, hint ? &hint->k : nullptr);
        const double tc = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
        const int j = hint ? lower_index_from(g.T_grid, g.nT, tc, hint->t) : lower_index(g.T_grid, g.nT, tc);
        const int jcol = (j > 0) ? j - 1 : 0;
        const T lev = (1.0 - wK) * g.at(i0, jcol) + wK * g.at(i1, jcol);
        return max(lev, 1e-4);
    }

    /// leverage_staircase's slope in the spot, dL/dS: the cell's
    /// (L(i1) - L(i0)) / (K(i1) - K(i0)) in the strike's linear
    /// interpolation, 0 outside the strikes (the leverage is flat there) and
    /// where the floor at 1e-4 binds -- scripting's leverage_slope
    /// (ir_grid.hpp), which the IR's step reads, with the nodes as T.
    template <class T>
    QM_HOST_DEVICE T leverage_staircase_slope(const GridView<T> &g, const T &S_t, double t)
    {
        int i0, i1;
        const T wK = g.strike_weight(S_t, i0, i1);
        const double S = value_of(S_t);
        const bool inside = S >= g.K[0] && S <= g.K[g.nK - 1];
        const double dK = g.K[i1] - g.K[i0];
        const double tc = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
        const int j = lower_index(g.T_grid, g.nT, tc);
        const int jcol = (j > 0) ? j - 1 : 0;
        const double w = value_of(wK);
        const bool free = (1.0 - w) * value_of(g.at(i0, jcol)) + w * value_of(g.at(i1, jcol)) > 1e-4;
        if (!free || !inside || dK <= 1e-12)
            return T(0.0);
        return (g.at(i1, jcol) - g.at(i0, jcol)) / dK;
    }

    /// Euler step of the log-spot under local vol: S *= exp((r - q - σ²/2)dt + σ√dt z).
    /// Returns the step's variance of the log-spot, σ² dt, for the barrier
    /// monitoring of bridge_survival() (unused, it costs nothing).
    /// `z` may be a T: a knock-out's conditioned draw (#369). `hint`, when
    /// given, starts the cell searches from the path's previous cell (the
    /// same cell, so the same bits).
    template <class T, class Z = double>
    QM_HOST_DEVICE T local_vol_step(const GridView<T> &sigma_loc, const T &r, const T &q, T &S, double t,
                                    double dt, const Z &z, GridHint *hint = nullptr)
    {
        using std::exp;
        using std::sqrt;
        const T sig = local_vol_bilinear(sigma_loc, S, t, hint);
        const T drift = (r - q - 0.5 * sig * sig) * dt;
        const T vol_sqrt_dt = sig * sqrt(dt);
        S *= exp(drift + vol_sqrt_dt * z);
        return vol_sqrt_dt * vol_sqrt_dt;
    }

    /// The local vol and its slope in the spot, ∂σ/∂S, of the lookup above:
    /// 0 outside the strike grid (flat there) and where the floor binds.
    template <class T>
    QM_HOST_DEVICE T local_vol_with_slope(const GridView<T> &g, const T &S_t, double t, T &dsigma_dS)
    {
        int idx[4], j0, j1;
        T w[4], dw[4];
        g.strike_hermite(S_t, idx, w, dw);
        t = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
        bracket(g.T_grid, g.nT, t, j0, j1);
        const double T0 = g.T_grid[j0];
        const double dT = g.T_grid[j1] - T0;
        const double wT = (dT > 1e-12) ? (t - T0) / dT : 0.0;
        T sigma = T(0.0), slope = T(0.0);
        for (int k = 0; k < 4; ++k)
        {
            const T node = (1.0 - wT) * g.at(idx[k], j0) + wT * g.at(idx[k], j1);
            sigma = sigma + w[k] * node;
            slope = slope + dw[k] * node;
        }
        dsigma_dS = value_of(sigma) <= 1e-6 ? T(0.0) : slope;
        return value_of(sigma) > 1e-6 ? sigma : T(1e-6);
    }

    /// Milstein step of the log-spot X = ln S under local vol (WP 26 P4b):
    /// X += (r - q - σ²/2) dt + σ √dt z + ½ σ (S ∂σ/∂S) dt (z² - 1), the
    /// diffusion b(X) = σ(e^X, t) having b' = S ∂σ/∂S. Strong order 1 where
    /// σ is smooth (MLMC's beta = 2, Giles & Szpruch 2012), against 1/2 for
    /// the Euler step above. Returns σ² dt, as local_vol_step.
    template <class T>
    QM_HOST_DEVICE T local_vol_milstein_step(const GridView<T> &sigma_loc, const T &r, const T &q, T &S, double t,
                                             double dt, double z)
    {
        using std::exp;
        using std::sqrt;
        T slope;
        const T sig = local_vol_with_slope(sigma_loc, S, t, slope);
        const T drift = (r - q - 0.5 * sig * sig) * dt;
        const T vol_sqrt_dt = sig * sqrt(dt);
        const T correction = 0.5 * sig * (S * slope) * dt * (z * z - 1.0);
        S *= exp(drift + vol_sqrt_dt * z + correction);
        return vol_sqrt_dt * vol_sqrt_dt;
    }

    /**
     * @brief Probability that a log-Brownian bridge from `a` to `b` with
     *        log-variance `var` stays above (`above`) or below `level` --
     *        the continuous-monitoring correction of a barrier between two
     *        simulated dates (WP 26 P2).
     *
     * P(cross | a, b) = exp(-2 ln(L/a) ln(L/b) / var) when both endpoints
     * are on the safe side (Andersen & Brotherton-Ratcliffe; Glasserman
     * 2004, §6.4); an endpoint on or beyond the level is a crossing. Exact
     * for Black-Scholes; under local vol the step's own volatility makes it
     * the usual approximation. Same formula and same edge cases as the
     * conditional MC of engines/mc/barrier.cpp.
     */
    template <class T>
    QM_HOST_DEVICE T bridge_survival(const T &a, const T &b, double level, bool above, const T &var)
    {
        using std::exp;
        using std::log;
        if (above ? (a <= level || b <= level) : (a >= level || b >= level))
            return T(0.0);
        const T exponent = -2.0 * log(level / a) * log(level / b) / var;
        if (!(exponent < 0.0))
            return T(0.0); // var = 0 with both endpoints safe cannot happen on a drawn step
        return 1.0 - exp(exponent);
    }

    /// Heston parameters (the diffusion part of Bates and of SLV).
    template <class T>
    struct HestonParamsT
    {
        T v0, kappa, theta, xi, rho;
    };

    /// Variance floor of the full-truncation scheme (aad::sqrt's adjoint is
    /// infinite at 0 -- see BatesSimModel). A function, not a variable: the
    /// device cannot take a host constant's address, which std::max does.
    QM_HOST_DEVICE constexpr double variance_floor()
    {
        return 1e-10;
    }

    /// Full-truncation Euler step of the variance, from the pre-step
    /// v_plus = max(v, floor) and √v_plus.
    /// `z_spot` may be a T: the spot's draw conditioned on a knock-out (#369),
    /// which depends on the parameters.
    template <class T, class Z = double>
    QM_HOST_DEVICE void heston_variance_step(const HestonParamsT<T> &h, T &v, const T &v_plus, const T &sqrt_v_plus,
                                             double sqdt, double dt, const Z &z_spot, double z_indep)
    {
        using std::sqrt;
        const T dW_vol = h.rho * z_spot + sqrt(1.0 - h.rho * h.rho) * z_indep;
        v = v + h.kappa * (h.theta - v_plus) * dt + h.xi * sqrt_v_plus * (sqdt * dW_vol);
    }

    /// Heston log-return over one step, before jumps, with Bates's jump
    /// compensator λk (λ = 0 for Heston). λ and k come in separately so that
    /// the expression is recorded on an AAD tape in Bates's own order.
    template <class T, class Z = double>
    QM_HOST_DEVICE T heston_log_return(const T &r, const T &q, const T &lambda, const T &k, const T &v_plus,
                                       const T &sqrt_v_plus, double sqdt, double dt, const Z &z_spot)
    {
        return (r - q - lambda * k - 0.5 * v_plus) * dt + sqrt_v_plus * (sqdt * z_spot);
    }

    /// How the variance of Heston and SLV is stepped in a price run (#317).
    /// The adjoint and tangent risks always step it by Euler: QE's switch
    /// between its two branches and its atom at 0 make its pathwise
    /// derivatives discontinuous.
    enum class VarianceScheme : int
    {
        Euler = 0, ///< full truncation: heston_variance_step
        QE = 1     ///< Andersen's quadratic-exponential, martingale-corrected: qe_step
    };

    /// Andersen's switching level between the quadratic and the exponential
    /// branch (any value in [1, 2] works; 1.5 is his choice).
    QM_HOST_DEVICE constexpr double qe_psi_c()
    {
        return 1.5;
    }

    /**
     * @brief One step of Heston (L = 1) or SLV (L the leverage at the step's
     *        start) by Andersen's QE-M scheme: L. Andersen, "Simple and
     *        efficient simulation of the Heston stochastic volatility model",
     *        Journal of Computational Finance 11(3), 2008, §3.2.4 and §4.
     *
     * The variance V' is drawn from a law that matches the exact conditional
     * mean and variance of the CIR process (a scaled noncentral chi-square):
     * a(b + z_v)² when ψ = s²/m² <= ψ_c, else 0 with probability p and an
     * exponential tail otherwise -- so V stays >= 0 without a floor, and the
     * scheme stays accurate where the Feller condition fails badly, the
     * variance spending much of its time near 0 (SPY's calibrated fit,
     * 2026-11-18: 2κθ/ξ² = 0.13), which is where full-truncation Euler is
     * most biased.
     *
     * The log-spot integrates ∫ L √V dW with L frozen over the step, the
     * correlated part read from the variance's own increment (Andersen's
     * eq. 33 with ρ → Lρ and the drift's ½V → ½L²V), central weights
     * γ₁ = γ₂ = ½:
     *   ln S' = ln S + (r - q)dt + K₀* + K₁ V + K₂ V' + √(K₃ V + K₄ V') z_s,
     * K₀* being the martingale correction (Andersen's Proposition 9) that
     * makes E[S' | S, V] = S e^{(r-q)dt} exactly for the drawn law of V';
     * for SLV it uses L at the step's start, which Andersen's derivation
     * does not cover. Where the correction's condition fails (A at or
     * beyond the moment generating function's pole: positive Lρ and a long
     * step), the uncorrected K₀ is kept, as in engines/mc/heston_qe.cpp.
     *
     * Draws: z_v sets V' (the quadratic branch's normal, or U = Φ(z_v) in the
     * exponential one, its tail 1 - U = Φ(-z_v) computed directly), z_s the
     * spot's part independent of V. Plain doubles only: price runs.
     */
    /// qe_step's variance, and the spot's law given it: moves v to V' and
    /// returns the log-spot's mean (r - q)dt + K0* + K1 V + K2 V' and its
    /// standard deviation sqrt(K3 V + K4 V'), so that ln S' = ln S + mean +
    /// sd z_s. A knock-out (#369) conditions z_s on them.
    QM_HOST_DEVICE inline void qe_variance_step(const HestonParamsT<double> &h, double L, double r, double q,
                                                double &v, double dt, double z_v, double &mean, double &sd)
    {
        using std::erfc;
        using std::exp;
        using std::log;
        using std::sqrt;
        // Written in the operations the IR has, in its order (ir_path.cpp's
        // step block compiles the same expressions for the GPU's kernels,
        // e^{-kappa dt} and dt^2 / 6 from the step's row). w multiplies by
        // 1 / vbar rather than divide: the GPU adjoint then takes one
        // division where it took two (issue #695).
        const double k = h.kappa, th = h.theta, xi = h.xi, rho = h.rho;
        const double ekt = exp(-k * dt);
        const double one_m = 1.0 - ekt;
        const double m = th + (v - th) * ekt;
        const double s2 = v * xi * xi * ekt * one_m / k + th * xi * xi * one_m * one_m / (2.0 * k);
        const double psi = s2 / (m * m);

        const double Lr = L * rho;
        const double K0 = -Lr * k * th * dt / xi;
        const double c = 0.5 * dt * (k * Lr / xi - 0.5 * L * L);
        const double K1 = c - Lr / xi;
        const double K2 = c + Lr / xi;
        const double K3 = 0.5 * dt * L * L * (1.0 - rho * rho);
        const double K4 = K3;
        const double A = K2 + 0.5 * K4;

        double v_next, log_mgf = 0.0;
        bool corrected;
        if (psi <= qe_psi_c())
        {
            const double inv = 1.0 / psi;
            const double b2 = 2.0 * inv - 1.0 + sqrt(2.0 * inv) * sqrt(2.0 * inv - 1.0);
            const double a = m / (1.0 + b2);
            const double b = sqrt(b2);
            v_next = a * (b + z_v) * (b + z_v);
            corrected = A < 1.0 / (2.0 * a);
            if (corrected)
            {
                const double one_m2Aa = 1.0 - 2.0 * A * a;
                log_mgf = A * b2 * a / one_m2Aa - 0.5 * log(one_m2Aa);
            }
        }
        else
        {
            const double p = (psi - 1.0) / (psi + 1.0);
            const double beta = (1.0 - p) / m;                            // 2 / (m (psi + 1))
            const double tail = 0.5 * erfc(z_v * 0.70710678118654752440); // 1 - U = Phi(-z_v)
            v_next = (1.0 - tail <= p) ? 0.0 : log((1.0 - p) / tail) / beta;
            corrected = A < beta;
            if (corrected) // E[e^{A V'}] = p + beta (1 - p) / (beta - A): the atom at 0 counts
                log_mgf = log(p + beta * (1.0 - p) / (beta - A));
        }
        const double K0s = corrected ? -log_mgf - (K1 + 0.5 * K3) * v : K0;
        const double var = K3 * v + K4 * v_next;
        mean = (r - q) * dt + K0s + K1 * v + K2 * v_next;
        sd = sqrt(var < 0.0 ? 0.0 : var);
        v = v_next;
    }

    /// See qe_variance_step: one QE step of the spot and its variance.
    QM_HOST_DEVICE inline void qe_step(const HestonParamsT<double> &h, double L, double r, double q, double &S,
                                       double &v, double dt, double z_v, double z_s)
    {
        double mean, sd;
        qe_variance_step(h, L, r, q, v, dt, z_v, mean, sd);
        S = S * std::exp(mean + sd * z_s);
    }

    /// slv_step_leverage's correction on a leverage L, its slope in the spot
    /// dL/dS, the spot S and the variance v at the step's start: L sqrt(1 +
    /// e) as documented there.
    template <class T>
    QM_HOST_DEVICE T slv_corrected_leverage(const T &L, const T &slope, const T &S, const T &v, const T &kappa,
                                            const T &theta, const T &xi, const T &rho, double dt)
    {
        using std::exp;
        using std::max;
        using std::sqrt;
        // Written in the operations the IR has, in its order (ir_path.cpp's
        // step block compiles the same expressions for the GPU's kernels,
        // e^{-kappa dt} and dt^2 / 6 from the step's row). w multiplies by
        // 1 / vbar rather than divide: the GPU adjoint then takes one
        // division where it took two (issue #695).
        const T vq = max(v, 0.0);
        const T ekt = exp(-kappa * dt);
        const T m = theta + (vq - theta) * ekt;
        const T vbar = max(0.5 * (vq + m), 1e-14);
        const T w = (0.5 * vq * dt + kappa * (theta - vq) * (dt * dt / 6.0)) * (1.0 / vbar);
        const T e = 2.0 * slope * S * rho * xi * w;
        return L * sqrt(max(1.0 + e, 1e-4));
    }

    /**
     * @brief The leverage an SLV step holds over (t, t + dt] (#672, #452):
     *        L(S_t, t) corrected, to first order in dt, for the covariance
     *        of the log-spot and the variance within the step.
     *
     * Holding L(S_t) over the step gives the spot the variance L(S_t)² ∫v,
     * where the model's is ∫ L(S_u)² v_u du. To first order in dt their
     * expectations differ by (L²)_x Cov(x_u, v_u) integrated over the step,
     * x = ln S, and Cov(x_u, v_u) = ρ ξ L ∫_0^u E[v_s] ds: with ρ < 0 a spot
     * that rises carries a variance that falls. Where the leverage is steep
     * in the spot -- the PDE leverage at a low Feller ratio ν = 2κθ/ξ², with
     * L from about 0.5 to 2 within 5 % of the spot -- this term dominates
     * the step's error, and it biases the frozen step upward. So
     *
     *   L_eff² = L² (1 + e),  e = 2 (dL/dS) S ρ ξ w,
     *   w = ∫_0^dt ∫_0^u E[v_s] ds du / ∫_0^dt E[v_u] du
     *     ≈ (v dt / 2 + κ (θ - v) dt² / 6) / v̄,  v̄ = (v + E[v_dt]) / 2,
     *
     * with v = max(v_t, 0) and E[v_dt] = θ + (v - θ) e^{-κ dt}; w goes from
     * dt/3 at v = 0 to dt/2. e is a function of the step's start only, so the
     * QE step's martingale correction stays exact, and no draw is spent.
     * dL/dS is the leverage cell's slope (leverage_staircase_slope): no
     * other lookup (+12 % on the QE step's own time, measured on the CPU).
     * 1 + e is floored at 1e-4 (L_eff >= L/100): where the linearisation
     * fails (e < -0.75 on 1.4 % of the steps at ν = 0.05 and 1/252, none at
     * ν = 0.10 and 1/504) a floor at 0.25 measured worse (3m ATM +3.65 %
     * against the backward PDE instead of +2.68 %).
     *
     * Not a weak-order-2 step: the error stays first order, with a smaller
     * constant. Measured against the backward 2D PDE with the same leverage
     * (price_pde_stoch_vol 400 x 200 x 800, converged to 0.01 %; reflecting
     * the variance at 5 moves the Monte Carlo by < 0.001 %), SPY 2026-12-14
     * chain_iv + eSSVI, its PDE leverage (production settings) with ξ set to
     * give ν, 524,288 paths with a Heston control variate, QE, the leverage
     * read at the step's end as SLVSimModel reads it; error in % of the
     * price, 3m ATM / 1y ATM / 1y K = 1.1 (standard errors 0.04 to 0.15):
     *
     *   ν     held L(S_t), 1/504    corrected, 1/252     corrected, 1/504
     *   0.15  +0.40 +0.05 +0.15     +0.33 +0.07 +0.18    +0.12 -0.02 +0.01
     *   0.10  +1.05 +0.23 +0.62     +1.01 +0.19 +0.64    +0.50 +0.11 +0.35
     *   0.077 +1.77 +0.45 +1.21     +1.90 +0.39 +1.24    +1.04 +0.26 +0.81
     *   0.05  +4.13 +0.91 +2.61     +3.48 +0.96 +2.88    +2.63 +0.56 +1.79
     *
     * so the corrected step at 1/252 is about as accurate as the held one at
     * 1/504, and at 1/504 as the held one at 1/1008. Production's own fit
     * (ν = 0.25): every case within 0.07 % either way. The legacy #651
     * surface (rough, the leverage capped) keeps most of its 1y error: 1y
     * K = 1.1 +6.09 % -> +5.48 %. At 1/50 the correction overshoots (ν =
     * 0.10, 3m ATM: +8.7 % held, -3.0 % corrected; ν = 0.25, 1y K = 1.1:
     * -0.00 % held, -0.31 % corrected). The calibration's particles keep the
     * held leverage: with the correction at their default 1/50 their
     * leverage reprices the #432 fixture worse (benchmarks/slv_repricing.cpp,
     * SLV - LV mean -37.6 bp -> -47.2 bp). Full tables: #672.
     */
    template <class T>
    QM_HOST_DEVICE T slv_step_leverage(const GridView<T> &leverage, const HestonParamsT<T> &h, const T &S, const T &v,
                                       double t, double dt)
    {
        const T L = leverage_staircase(leverage, S, t);
        const T slope = leverage_staircase_slope(leverage, S, t);
        return slv_corrected_leverage(L, slope, S, v, h.kappa, h.theta, h.xi, h.rho, dt);
    }

    /// One SLV step by QE (price runs, #317): qe_step with the leverage
    /// slv_step_leverage gives at the step's start, as slv_step reads it.
    /// z_v drives the variance, z_s the spot's independent part.
    QM_HOST_DEVICE inline void slv_qe_step(const GridView<double> &leverage, const HestonParamsT<double> &h, double r,
                                           double q, double &S, double &v, double t, double dt, double z_v,
                                           double z_s)
    {
        const double L = slv_step_leverage(leverage, h, S, v, t, dt);
        qe_step(h, L, r, q, S, v, dt, z_v, z_s);
    }

    /// One SLV step: Heston with the spot's vol scaled by the leverage
    /// slv_step_leverage gives at the step's start (L(S, t) corrected for the
    /// step's spot-variance covariance, #672).
    template <class T, class Z = double>
    QM_HOST_DEVICE void slv_step(const GridView<T> &leverage, const HestonParamsT<T> &h, const T &r, const T &q,
                                 T &S, T &v, double t, double dt, const Z &z_spot, double z_indep)
    {
        using std::exp;
        using std::max;
        using std::sqrt;
        const double sqdt = std::sqrt(dt);
        const T Lp = slv_step_leverage(leverage, h, S, v, t, dt);
        const T v_plus = max(v, variance_floor());
        const T sqrt_v_plus = sqrt(v_plus);
        const T log_return = (r - q - 0.5 * Lp * Lp * v_plus) * dt + Lp * sqrt_v_plus * (sqdt * z_spot);
        S = S * exp(log_return);
        heston_variance_step(h, v, v_plus, sqrt_v_plus, sqdt, dt, z_spot, z_indep);
    }

} // namespace quantModeling::mc

#endif // QM_MODELS_EQUITY_PATH_STEPS_HPP
