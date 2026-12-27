"""Andreasen-Huge without its one-step kernel (issue #917): theta_i(x) is the local vol itself.

One implicit step of size t from the payoff gives a Laplace density, not a Gaussian one. With a
flat theta and a = sqrt(2 / (theta^2 t)), Dupire on that surface returns, up to the small drift,

    sigma_loc^2(t, x) = theta^2 (1 + a |x|) / 2,

a V with its minimum at the spot, theta / sqrt(2), sharper and sharper as t goes to 0: the gamma
spike of issue #479, whatever the quotes. n steps give theta^2 (n - 1/2) / n at the spot, so the
defect goes away as the interval is cut. Here each interval is solved to convergence
(Crank-Nicolson, after four implicit steps from the payoff's kink), theta_i is fitted through that
solve, and theta_i(x) is handed to the engines as a local vol piecewise constant in time. It is
positive, so the surface is free of static arbitrage; no finite-difference Dupire is needed.
"""

import math

import numpy as np
from scipy.optimize import least_squares
from scipy.stats import norm

import surf478 as h
from m_ah import INTR, step

X = h.X
DX = X[1] - X[0]
FIRST, NEXT = 30, 8  # time steps: from the payoff (graded), and per later interval


def cn(c, dt, th):
    a = np.zeros_like(c)
    a[1:-1] = (c[2:] - 2 * c[1:-1] + c[:-2]) / DX**2 - (c[2:] - c[:-2]) / (2 * DX)
    return step(c + 0.25 * dt * th * th * a, 0.5 * dt, th)


def march(c, dt, th, first):
    if not first:
        for _ in range(NEXT):
            c = cn(c, dt / NEXT, th)
        return c
    for i, d in enumerate(np.diff(np.linspace(0, 1, FIRST + 1) ** 2 * dt)):
        c = step(step(c, d / 2, th), d / 2, th) if i < 4 else cn(c, d, th)
    return c


def fit(fitted, lam_x, max_nodes=12):
    """theta_i on X for each fitted expiry, from the quotes marked s["train"]."""
    c0, t0, thetas, Ts = INTR.copy(), 0.0, [], []
    for i, s in enumerate(fitted):
        tr = s["train"]
        k, iv, wt, T = s["k"][tr], s["iv"][tr], s["w"][tr], s["T"]
        nodes = np.quantile(k, np.linspace(0, 1, min(max_nodes, max(3, len(k) // 5))))
        nodes = np.unique(np.round(nodes, 4))
        target = h.black_c(k, iv * iv * T)
        d1 = (-k + 0.5 * iv * iv * T) / (iv * math.sqrt(T))
        vega = np.maximum(norm.pdf(d1) * math.sqrt(T), 1e-6)
        sw = np.sqrt(wt / wt.sum())

        def res(p, c0=c0, dt=T - t0, i=i):
            c = march(c0, dt, np.interp(X, nodes, np.exp(p)), i == 0)
            r = sw * (np.interp(k, X, c) - target) / vega * 100
            return np.concatenate([r, lam_x * np.diff(p, 2)]) if lam_x > 0 else r

        p0 = np.full(len(nodes), math.log(max(float(np.interp(0.0, k, iv)), 0.05)))
        r = least_squares(res, p0, bounds=(math.log(0.01), math.log(5.0)), max_nfev=200)
        th = np.interp(X, nodes, np.exp(r.x))
        c0, t0 = march(c0, T - t0, th, i == 0), T
        thetas.append(th)
        Ts.append(T)
    return thetas, Ts


def grid(D, fitted, lam_x, n_strikes=521):
    """(K_grid, T_grid, sigma_loc_flat K-major, stats), as surf478.dupire_grid."""
    thetas, Ts = fit(fitted, lam_x)
    K = D.m.spot * np.exp(np.linspace(-1.6, 1.0, n_strikes))
    T_grid, cols, lv = [], [], []
    t0 = 0.0
    for th, T in zip(thetas, Ts):
        # the level jumps at each expiry; inside, columns follow the forward
        for t in np.linspace(t0 + 1e-5, T - 1e-5, 5):
            T_grid.append(float(t))
            cols.append(np.interp(np.log(K / D.F(t)), X, th))
            lv.append(th)
        t0 = T
    T_arr, lv = np.array(T_grid), np.array(lv)
    rough = {}
    for x0 in (-0.2, 0.0, 0.1):
        col = np.log(lv[T_arr >= 0.05, int(np.argmin(abs(X - x0)))])
        rough[x0] = 100 * float(np.sum(np.abs(np.diff(col))))
    return list(K), T_grid, list(np.array(cols).T.ravel()), dict(bad=0, rough=rough)
