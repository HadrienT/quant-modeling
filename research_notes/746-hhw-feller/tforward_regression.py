"""Candidate C: #714's linear stand-in with the regression of sqrt(v_t) on
{1, v_t} taken under the T-forward law of v_t instead of the risk-neutral
one.

The stand-in replaces sqrt(v) inside the T-forward dynamics (hhw_common),
while #714 regresses under the risk-neutral (CIR) law of v_t. Under Q^T the
variance drift carries - rho_vr xi s sqrt(v): at BENCHOP-SLV 3 with
rho_vr = +0.5, s up to 0.62 at t = 0, v is pushed far towards 0, where the
risk-neutral regression line is worst. A projection is best under the law
the expectation is taken in; this candidate measures how much of the gap
that alone closes.

The T-forward moments come here from a fine-step simulation of v under Q^T
(the prototype's shortcut; in C++ they would come from the u = 0 solve of
the same one-dimensional PDE, or a forward Fokker-Planck solve: see the
README).
"""

from __future__ import annotations

import math

import numpy as np

from hhw_common import Case, sqrt_regression


def tforward_regression_tables(
    c: Case, n_nodes=400, steps_per_year=400, n_paths=1 << 17, seed=11, cap=True
):
    rng = np.random.default_rng(seed)
    n = int(round(c.T * steps_per_year))
    dt = c.T / n
    sq = math.sqrt(dt)
    node_every = n // n_nodes
    v = np.full(n_paths, c.v0)
    t_nodes, a_nodes, b_nodes, ev_nodes = [0.0], [], [], [c.v0]
    sv0 = math.sqrt(c.v0)
    a_nodes.append(0.5 * sv0)  # t = 0: the tangent of sqrt at v0, as #714
    b_nodes.append(0.5 / sv0)
    for i in range(n):
        t = i * dt
        s = c.s(t)
        vp = np.maximum(v, 0.0)
        sv = np.sqrt(vp)
        z = rng.standard_normal(n_paths // 2)
        dW = np.concatenate([z, -z]) * sq
        v = (
            v
            + (c.kappa * (c.theta - vp) - c.rho_vr * c.xi * s * sv) * dt
            + c.xi * sv * dW
        )
        if (i + 1) % node_every == 0:
            vp = np.maximum(v, 0.0)
            sv = np.sqrt(vp)
            cv = np.cov(sv, vp)
            b = cv[0, 1] / cv[1, 1]
            t_nodes.append((i + 1) * dt)
            a_nodes.append(sv.mean() - b * vp.mean())
            b_nodes.append(b)
            ev_nodes.append(vp.mean())
    t, a, b, ev = map(np.array, (t_nodes, a_nodes, b_nodes, ev_nodes))
    if (
        cap and c.rho_sr < 0
    ):  # #714's cap: 1 + 2 rho_sr s b >= 0, line refitted through the mean
        s = c.s(t)
        bmax = np.where(
            s > 0, 1.0 / (2 * abs(c.rho_sr) * np.maximum(s, 1e-300)), np.inf
        )
        capped = b > bmax
        mean = a + b * ev
        b = np.where(capped, bmax, b)
        a = np.where(capped, mean - b * ev, a)
    return t, a, b
