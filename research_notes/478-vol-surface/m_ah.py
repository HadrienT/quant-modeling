"""Method B: Andreasen-Huge 2011 -- one fully implicit step per expiry in log-moneyness,
[1 - 1/2 dt theta_i(x)^2 (d_xx - d_x)] c(t_{i+1}) = c(t_i), theta_i piecewise constant with as
many levels as nodes, bootstrapped expiry by expiry; between expiries eq. (6): one implicit step
of size t - t_i from c(t_i). Arbitrage-free by construction (M-matrix)."""

import os
import sys
import time

import numpy as np
from scipy.linalg import solve_banded
from scipy.optimize import least_squares
from scipy.stats import norm

sys.path.insert(0, os.path.dirname(__file__))
import surf478 as h  # noqa: E402

X = h.X
DX = X[1] - X[0]
NODES = int(os.environ.get("NODES", "10"))
INTR = np.maximum(1 - np.exp(X), 0.0)


def step(c0, dt, th):
    """One implicit step, th: local vol per grid point (len X)."""
    z = 0.5 * dt * th * th
    lo = z * (1 / DX**2 + 1 / (2 * DX))  # coefficient of c_{j-1} in L
    up = z * (1 / DX**2 - 1 / (2 * DX))  # of c_{j+1}
    n = len(X)
    ab = np.zeros((3, n))
    ab[1] = 1 + 2 * z / DX**2
    ab[0, 1:] = -up[:-1]
    ab[2, :-1] = -lo[1:]
    # Dirichlet ends: intrinsic value
    ab[1, 0] = ab[1, -1] = 1.0
    ab[0, 1] = 0.0
    ab[2, -2] = 0.0
    rhs = c0.copy()
    rhs[0], rhs[-1] = INTR[0], INTR[-1]
    return solve_banded((1, 1), ab, rhs)


def theta_of(levels, edges):
    return levels[np.searchsorted(edges, X)]


def spaced(slices, gap):
    out = []
    for s in slices:
        if not out or s["T"] >= out[-1]["T"] * (1 + gap) or s is slices[-1]:
            out.append(s)
    return out


def build(D, gap):
    use = spaced(D.slices, gap) if gap > 0 else list(D.slices)
    c_prev, t_prev = INTR.copy(), 0.0
    Cs, thetas, Ts = [], [], []
    for s in use:
        k, iv, wt, T = s["k"], s["iv"], s["w"], s["T"]
        dt = T - t_prev
        # nodes at quantiles of the quoted strikes; edges halfway between them
        nodes = np.quantile(k, np.linspace(0, 1, min(NODES, max(3, len(k) // 6))))
        nodes = np.unique(np.round(nodes, 4))
        edges = 0.5 * (nodes[1:] + nodes[:-1])
        target = h.black_c(k, iv * iv * T)
        sw = np.sqrt(wt / wt.sum())
        d1 = (-k + 0.5 * iv * iv * T) / (iv * np.sqrt(T))
        vega = np.maximum(norm.pdf(d1) * np.sqrt(T), 1e-6)  # d c / d sigma

        def res(
            p, edges=edges, c_prev=c_prev, dt=dt, target=target, sw=sw, vega=vega, k=k
        ):
            c = step(c_prev, dt, theta_of(np.exp(p), edges))
            return sw * (np.interp(k, X, c) - target) / vega * 100

        # start: the forward variance the slice implies at the money
        atm = float(np.interp(0.0, k, iv))
        p0 = np.full(len(nodes), np.log(max(atm, 0.05)))
        r = least_squares(res, p0, bounds=(np.log(0.01), np.log(5.0)), max_nfev=2000)
        th = theta_of(np.exp(r.x), edges)
        c = step(c_prev, dt, th)
        Cs.append(c)
        thetas.append(th)
        Ts.append(T)
        c_prev, t_prev = c, T
    Ts = np.array(Ts)
    out = np.empty((len(D.T_dense), len(X)))
    for j, T in enumerate(D.T_dense):
        i = int(np.searchsorted(Ts, T))  # the step that leads to Ts[i]
        if i >= len(Ts):
            out[j] = step(Cs[-1], T - Ts[-1], thetas[-1])
            continue
        if abs(T - Ts[i]) < 1e-12:
            out[j] = Cs[i]
            continue
        c0, t0 = (INTR, 0.0) if i == 0 else (Cs[i - 1], Ts[i - 1])
        out[j] = step(c0, T - t0, thetas[i])
    return out, len(use)


if __name__ == "__main__":
    D = h.Data()
    for gap in [float(x) for x in os.environ.get("GAPS", "0,0.25").split(",")]:
        t = time.perf_counter()
        c, n = build(D, gap)
        h.report(
            f"B. Andreasen-Huge, {n} expiries (gap {gap:.0%}), <= {NODES} levels each",
            D,
            c,
            time.perf_counter() - t,
        )
