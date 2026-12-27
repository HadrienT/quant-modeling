#ifndef QM_MODELS_EQUITY_LOCAL_VOL_STEP_AAD_HPP
#define QM_MODELS_EQUITY_LOCAL_VOL_STEP_AAD_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/models/equity/path_steps.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::mc
{

    /**
     * @brief mc::local_vol_step on the CPU tape as one node (issue #615).
     *
     * The generic step records the surface lookup operation by operation:
     * the Hermite weights of the spot and their slopes, the four node
     * blends, the floor, the drift, the diffusion and the update, ~25 nodes
     * of up to 4 arguments per asset and per step. That was most of a
     * multi-asset local vol's adjoint run (the page's himalaya: 3 assets x
     * 760 steps). Here the step is computed on doubles, by the same
     * expressions in the same order -- strike_hermite on doubles, the same
     * blends and the same floor --, so the new spot has the generic step's
     * value to the bit, and recorded as ONE node with its 11 local
     * derivatives, worked out by hand:
     *
     *   S' = S e^X,  X = (r - q - sig^2 / 2) dt + sig sqrt(dt) z,
     *   sig = max(sum_k w_k(S) [(1 - wT) v(i_k, j0) + wT v(i_k, j1)], 1e-6)
     *
     *   dS'/dS        = e^X + S' dX/dsig dsig/dS,  dsig/dS = sum_k w_k'(S) node_k
     *   dS'/dr        = S' dt,   dS'/dq = -S' dt
     *   dS'/dv(i_k,j) = S' dX/dsig w_k (1 - wT or wT),  dX/dsig = -sig dt + sqrt(dt) z
     *
     * with dsig/d(anything) = 0 where the floor binds (max's convention: the
     * floor wins a tie) and w_k' = 0 outside the strikes (the surface is
     * flat there). The derivatives agree with the generic tape's to the
     * rounding of their accumulation (tests/testLocalVolStepAad.cpp checks
     * both on the same inputs); the generic step stays the oracle (the
     * GPU's). LocalVolSimModel records this node too since issue 634 where
     * nothing reads the step's variance (no bridge survival, last step,
     * knock-out, Milstein or conditioned coarse path), and the generic step
     * with set_generic_tape_step(true): its single-asset adjoint run (100 x
     * 50 grid, 252 steps a year, 8 192 paths, one thread) 1.72 -> 0.38 s,
     * 7 884 -> 518 tape nodes a path, the same price bits.
     *
     * Measured 2026-12-14 (benchmarks/multi_asset_local_vol_bench.cpp,
     * default preset, two cores pinned on a loaded server, median of three,
     * 20 000 asked = 16 384 Sobol paths, three 100 x 50 grids): the
     * himalaya's adjoint run 22.96 -> 2.73 s, the tape 67 518 -> 2 418
     * nodes a path (with the multi-asset model's slope tables and cell
     * hints, which keep the bits too); the same price bits.
     *
     * Returns sig^2 dt as a double (local_vol_step returns it as a T; the
     * multi-asset model reads neither).
     *
     * Forced inline: with two callers (the multi-asset model and, since
     * issue 634, LocalVolSimModel) GCC kept it out of line, and the
     * himalaya's path generation went from 485 to 633 ms (one thread, 2 000
     * paths); inlined into each caller's step loop it is back to its time.
     */
    [[gnu::always_inline]] inline double local_vol_step_fused(const GridView<aad::Number> &g, const aad::Number &r,
                                                              const aad::Number &q, aad::Number &S, double t, double dt, double z,
                                                              GridHint *hint = nullptr)
    {
        const double s = S.value();
        // The weights on doubles: strike_hermite's own expressions.
        const GridView<double> gd{g.K, g.nK, g.T_grid, g.nT, nullptr, g.slope};
        int idx[4], j0, j1;
        double w[4], dw[4];
        gd.strike_hermite(s, idx, w, dw, hint ? &hint->k : nullptr);
        t = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
        bracket(g.T_grid, g.nT, t, j0, j1, hint ? &hint->t : nullptr);
        const double T0 = g.T_grid[j0];
        const double dT = g.T_grid[j1] - T0;
        const double wT = (dT > 1e-12) ? (t - T0) / dT : 0.0;
        double node[4];
        double sigma = 0.0;
        for (int k = 0; k < 4; ++k)
        {
            node[k] = (1.0 - wT) * g.at(idx[k], j0).value() + wT * g.at(idx[k], j1).value();
            sigma = sigma + w[k] * node[k];
        }
        const bool floored = !(sigma > 1e-6);
        const double sig = floored ? 1e-6 : sigma;
        const double drift = (r.value() - q.value() - 0.5 * sig * sig) * dt;
        const double sqrt_dt = std::sqrt(dt);
        const double vol_sqrt_dt = sig * sqrt_dt;
        const double e = std::exp(drift + vol_sqrt_dt * z);
        const double s_new = s * e;

        const double per_sigma = floored ? 0.0 : s_new * (-sig * dt + sqrt_dt * z);
        double dsig_ds = 0.0;
        for (int k = 0; k < 4; ++k)
            dsig_ds += dw[k] * node[k];
        const aad::Number *args[11] = {&S,
                                       &r,
                                       &q,
                                       &g.at(idx[0], j0),
                                       &g.at(idx[1], j0),
                                       &g.at(idx[2], j0),
                                       &g.at(idx[3], j0),
                                       &g.at(idx[0], j1),
                                       &g.at(idx[1], j1),
                                       &g.at(idx[2], j1),
                                       &g.at(idx[3], j1)};
        const double partials[11] = {e + per_sigma * dsig_ds,
                                     s_new * dt,
                                     -s_new * dt,
                                     per_sigma * w[0] * (1.0 - wT),
                                     per_sigma * w[1] * (1.0 - wT),
                                     per_sigma * w[2] * (1.0 - wT),
                                     per_sigma * w[3] * (1.0 - wT),
                                     per_sigma * w[0] * wT,
                                     per_sigma * w[1] * wT,
                                     per_sigma * w[2] * wT,
                                     per_sigma * w[3] * wT};
        S = aad::Number::from_partials(s_new, args, partials);
        return vol_sqrt_dt * vol_sqrt_dt;
    }

} // namespace quantModeling::mc

#endif // QM_MODELS_EQUITY_LOCAL_VOL_STEP_AAD_HPP
