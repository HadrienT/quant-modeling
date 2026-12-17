"""Independent Monte-Carlo reference: conditional (Romano-Touzi mixing)
Monte Carlo under the T-forward measure.

Only (v, W_v) is simulated. Given the path of W_v, ln(F_T/F_0) is Gaussian
(the other two Brownian motions enter linearly, with deterministic or
v-path-dependent integrands), so the call is Black's formula averaged over
v-paths: Romano & Touzi's mixing (not in the kbase; Broadie & Kaya 2006's
conditioning of Heston's ln S on the variance path, as Choi & Kwok 2023
restate it, kbase arxiv-2301.02800 §2.1 eqs. 9-12).
With dW_S = rho_sv dW_v + ..., dW_r = rho_vr dW_v + ...:

  mean | W_v = -1/2 (I_v + 2 rho_sr I_sv + int s^2) + rho_sv int sqrt(v) dW_v + rho_vr int s dW_v
  var  | W_v = (1 - rho_sv^2) I_v + 2 (rho_sr - rho_sv rho_vr) I_sv + (1 - rho_vr^2) int s^2

I_v = int v dt, I_sv = int s sqrt(v) dt, s = sigma_r B(t, T). E[e^{mean + var/2}] = 1
exactly (the forward is a martingale); its sample value is printed as a check.

The variance: full-truncation Euler (Lord, Koekkoek & van Dijk 2010, cited
by Hu, He, Kwok & Zhang 2026, kbase arxiv-2609.21301 §1) on the
T-forward drift kappa (theta - v) - rho_vr xi s sqrt(v), driven by the same
increments that build the conditional moments, so the joint law of
(int sqrt(v) dW_v, int s dW_v, I_v, I_sv) is that of one Euler scheme. Its
bias is measured by running dt = 1/50 ... 1/1600 and on the same scheme with
sigma_r = 0 (pure Heston, exact by COS).

This is NOT the library's discretisation (spot measure, QE for v, the
copula and trapezoid corrections of heston_hull_white_sim_model.hpp), which
is the point: it checks the recorded reference.

usage: mc_forward.py case_index steps_per_year log2_paths seed [sigma_r_override]
"""

from __future__ import annotations

import math
import sys
import time

import numpy as np
from scipy.stats import norm

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from hhw_common import CASES, implied_vol  # noqa: E402


def run(c, steps_per_year, n_paths, seed, batch=1 << 16):
    rng = np.random.default_rng(seed)
    n = int(round(c.T * steps_per_year))
    dt = c.T / n
    sq = math.sqrt(dt)
    t = np.arange(n) * dt
    s = c.s(t)  # left points
    int_s2 = c.int_s2()
    K = np.array(c.strikes)
    cols = []  # per batch: pair-averaged payoffs and the control
    mart = 0.0
    done = 0
    while done < n_paths:
        m = min(batch, n_paths - done) // 2
        v = np.full(2 * m, c.v0)
        Iv = np.zeros(2 * m)
        Isv = np.zeros(2 * m)
        M1 = np.zeros(2 * m)
        M2 = np.zeros(2 * m)
        for i in range(n):
            z = rng.standard_normal(m)
            dW = np.concatenate([z, -z]) * sq  # antithetic
            vp = np.maximum(v, 0.0)
            sv = np.sqrt(vp)
            Iv += vp * dt
            Isv += s[i] * sv * dt
            M1 += sv * dW
            M2 += s[i] * dW
            v = (
                v
                + (c.kappa * (c.theta - vp) - c.rho_vr * c.xi * s[i] * sv) * dt
                + c.xi * sv * dW
            )
        mean = -0.5 * (Iv + 2 * c.rho_sr * Isv + int_s2) + c.rho_sv * M1 + c.rho_vr * M2
        var = (
            (1 - c.rho_sv**2) * Iv
            + 2 * (c.rho_sr - c.rho_sv * c.rho_vr) * Isv
            + (1 - c.rho_vr**2) * int_s2
        )
        var = np.maximum(var, 1e-300)
        Fc = c.F * np.exp(mean + 0.5 * var)
        mart += float(np.sum(Fc / c.F))
        sd = np.sqrt(var)
        # pair the antithetic halves: one sample = mean of the pair (keeps the s.e. honest)
        block = [
            0.5 * (Fc[:m] + Fc[m:]) - c.F
        ]  # control: E[F_c] = F exactly in the scheme
        for k, Kk in enumerate(K):
            d1 = (np.log(Fc / Kk) + 0.5 * var) / sd
            pay = c.P * (Fc * norm.cdf(d1) - Kk * norm.cdf(d1 - sd))
            block.append(0.5 * (pay[:m] + pay[m:]))
        cols.append(np.array(block))
        done += 2 * m
    X = np.concatenate(cols, axis=1)
    ctrl = X[0]
    mean_p, se = [], []
    for k in range(len(K)):
        y = X[k + 1]
        beta = np.cov(y, ctrl)[0, 1] / np.var(ctrl)
        z = y - beta * ctrl
        mean_p.append(z.mean())
        se.append(z.std(ddof=1) / math.sqrt(len(z)))
    return np.array(mean_p), np.array(se), mart / done


if __name__ == "__main__":
    ci, spy, lp, seed = (
        int(sys.argv[1]),
        int(sys.argv[2]),
        int(sys.argv[3]),
        int(sys.argv[4]),
    )
    c = CASES[ci]
    if len(sys.argv) > 5:
        c.sigma_r = float(sys.argv[5])
        c.rho_sr = c.rho_vr = 0.0  # sigma_r = 0: pure Heston on the forward
    t0 = time.time()
    p, se, mart = run(c, spy, 1 << lp, seed)
    for k in range(3):
        iv = implied_vol(p[k], c.F, c.strikes[k], c.T, c.P)
        print(
            f"{c.name} dt=1/{spy} paths=2^{lp} seed={seed} K={c.strikes[k]:.3f} call {p[k]:.6f} se {se[k]:.6f} iv {iv:.6f} mart {mart:.6f}"
        )
    print(f"# {time.time() - t0:.1f} s")
