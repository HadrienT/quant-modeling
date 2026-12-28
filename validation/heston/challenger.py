"""Challenger pricers for the Heston file: independent of the C++ library.

Nothing here imports `quantmodeling`. Under

    dF/F = sqrt(v) dW1,   dv = kappa (theta - v) dt + xi sqrt(v) dW2,
    d<W1, W2> = rho dt,

four products and their routes:

- `european`: Lewis's single integral on the line Im u = -1/2 ("Option
  Valuation under Stochastic Volatility", 2000, eq. 2.11 of ch. 2) of the
  characteristic function, by Gauss-Legendre panels sized on its decay and on
  its oscillation. The library sums a cosine series instead;
- `riccati`: that characteristic function again, by a numerical solution of the
  model's two ordinary differential equations: no complex logarithm, so no
  branch to get wrong;
- `forward_start`, `cliquet`: the variance at the strike date has a noncentral
  chi-square law, whose exponential moment is known, so the price is one
  integral as well. The library simulates them;
- `down_and_in_put`: the put less its knock-out, the latter by finite
  differences in two dimensions, and again by `simulate`, a Monte Carlo that
  draws the variance from its exact law.

`calibrate` fits the five parameters by scipy's least squares on the model's
implied vols; the library fits price errors divided by vega.
"""

from __future__ import annotations

from typing import Dict, List, Sequence, Tuple

import numpy as np
from scipy.integrate import solve_ivp
from scipy.optimize import least_squares
from scipy.special import ndtr

from ..autocall_slv import challenger as grids

Params = Dict[str, float]
KEYS = ("v0", "kappa", "theta", "xi", "rho")
Curve = grids.Curve
SviSurface = grids.SviSurface


# --------------------------------------------------------------------------
# The characteristic function


def exponents(u: np.ndarray, tau: float, h: Params) -> Tuple[np.ndarray, np.ndarray]:
    """(C, D): E[exp(i u ln(F_tau / F_0)) | v_0 = v] = exp(C + D v), in the
    form that does not cross the cut of the logarithm (Albrecher, Mayer,
    Schoutens & Tistaert, "The little Heston trap", Wilmott, 2007)."""
    k, th, xi, rho = (h[p] for p in ("kappa", "theta", "xi", "rho"))
    b = k - 1j * rho * xi * u
    d = np.sqrt(b * b + xi * xi * (u * u + 1j * u))
    g = (b - d) / (b + d)
    e = np.exp(-d * tau)
    D = (b - d) / xi**2 * (1 - e) / (1 - g * e)
    C = k * th / xi**2 * ((b - d) * tau - 2 * np.log((1 - g * e) / (1 - g)))
    return C, D


def riccati(u: complex, tau: float, h: Params) -> Tuple[complex, complex]:
    """The same (C, D) from D' = -(u^2 + iu)/2 - (kappa - i rho xi u) D +
    xi^2 D^2 / 2 and C' = kappa theta D."""
    k, th, xi, rho = (h[p] for p in ("kappa", "theta", "xi", "rho"))

    def f(_, y):
        D = y[1]
        dD = -0.5 * (u * u + 1j * u) - (k - 1j * rho * xi * u) * D + 0.5 * xi**2 * D * D
        return [k * th * D, dD]

    y = solve_ivp(f, (0, tau), [0j, 0j], method="DOP853", rtol=1e-12, atol=1e-14).y
    return complex(y[0, -1]), complex(y[1, -1])


def _nodes(end: float, wave: float) -> Tuple[np.ndarray, np.ndarray]:
    """Gauss-Legendre panels on [0, end], growing from 1 but never longer than
    one oscillation."""
    longest = 2 * np.pi / max(abs(wave), 1e-3)
    edges = [0.0]
    while edges[-1] < end:
        edges.append(edges[-1] + min(max(1.0, 0.25 * edges[-1]), longest))
    edges = np.array(edges)
    x, w = np.polynomial.legendre.leggauss(24)
    half, mid = 0.5 * np.diff(edges), 0.5 * (edges[1:] + edges[:-1])
    return (mid[:, None] + half[:, None] * x).ravel(), (half[:, None] * w).ravel()


def _reach(tau: float, h: Params, v: float) -> float:
    """Where |phi(u)| is below 1e-17: it falls like the Gaussian's
    exp(-V u^2 / 2), V the variance expected over tau from v, then, past
    u ~ kappa / xi, like exp(-rate u), the leading term of C + D v."""
    k, th, xi = h["kappa"], h["theta"], h["xi"]
    V = th * tau + (v - th) * -np.expm1(-k * tau) / k
    root = np.sqrt(max(1 - h["rho"] ** 2, 1e-6))
    return 40 * xi / (root * (v + k * th * tau)) + np.sqrt(80 / V)


def _lewis(phi, k: np.ndarray, reach: float) -> np.ndarray:
    """E[(R - e^k)^+] for a ratio R of mean 1 of characteristic function phi."""
    k = np.atleast_1d(np.asarray(k, float))
    u, w = _nodes(reach, np.abs(k).max())
    f = phi(u - 0.5j) * w / (u * u + 0.25)
    return 1 - np.exp(0.5 * k) / np.pi * (np.exp(-1j * np.outer(k, u)) @ f).real


def calls_of_ratio(strikes, tau: float, h: Params) -> np.ndarray:
    """E[(F_tau / F_0 - K)^+], K the strikes over the forward."""

    def phi(u):
        C, D = exponents(u, tau, h)
        return np.exp(C + D * h["v0"])

    return _lewis(phi, np.log(strikes), _reach(tau, h, h["v0"]))


def european(curve: Curve, h: Params, K, tau: float, call: bool) -> np.ndarray:
    F, df = float(curve.forward(tau)), float(curve.discount(tau))
    K = np.atleast_1d(np.asarray(K, float))
    c = F * calls_of_ratio(K / F, tau, h)
    return df * (c if call else c - F + K)


def forward_calls(strikes, t: float, tau: float, h: Params, share: bool) -> np.ndarray:
    """E[(F_{t+tau} / F_t - K)^+], or the same weighted by F_t / F_0 when
    `share`: the variance up to t then reverts at kappa - rho xi to the same
    kappa theta (Girsanov). v_t = c X, X a noncentral chi-square."""
    k, th, xi, rho, v0 = (h[p] for p in ("kappa", "theta", "xi", "rho", "v0"))
    k1 = k - rho * xi if share else k
    e = np.exp(-k1 * t)
    c = xi * xi * (1 - e) / (4 * k1)
    dof, lam = 4 * k * th / (xi * xi), v0 * e / c

    def phi(u):
        C, D = exponents(u, tau, h)
        z = 1 - 2 * c * D
        return np.exp(C - 0.5 * dof * np.log(z) + lam * c * D / z)

    # the law of v_t at 0 makes phi fall slower than at a fixed v
    return _lewis(phi, np.log(strikes), _reach(tau, h, 0.0))


def forward_start(curve: Curve, h: Params, strike: float, t: float, T: float) -> float:
    """Pays (S_T - strike S_t)^+ at T."""
    g = float(curve.forward(T) / curve.forward(t))
    c = forward_calls([strike / g], t, T - t, h, share=True)[0]
    return float(curve.discount(T) * curve.forward(T)) * float(c)


def cliquet(
    curve: Curve, h: Params, dates: Sequence[float], cap: float, struck: float = 1.0
) -> float:
    """Pays, at the last date, the sum of the period returns, each floored at
    0 and capped: a difference of two forward calls per period. `struck`: the
    level the first return is measured from, over today's spot."""
    total, t0 = 0.0, 0.0
    for t1 in dates:
        g = float(curve.forward(t1) / curve.forward(t0))
        k = np.array([1.0, 1.0 + cap]) / g
        if t0 == 0.0:
            c = calls_of_ratio(k * struck, t1, h) / struck
        else:
            c = forward_calls(k, t0, t1 - t0, h, share=False)
        total += g * float(c[0] - c[1])
        t0 = t1
    return total * float(curve.discount(dates[-1]))


# --------------------------------------------------------------------------
# The down-and-in put, seen at the closes


def _knock_out_put(curve: Curve, h: Params, strike, barrier, closes, n_x, n_v, sub):
    """Per unit of S0, by the modified Craig-Sneyd scheme in (ln S, v). The
    barrier sits halfway between two nodes, so that setting the value to zero
    at a close costs O(dx^2); the first step after each close is two implicit
    halves."""
    kappa, theta, xi, rho, v0 = (h[p] for p in ("kappa", "theta", "xi", "rho", "v0"))
    dx = 2.6 / n_x
    b = np.log(barrier)
    x = b + dx * (np.arange(n_x + 1) + 0.5 - round((1.5 + b) / dx))
    v = grids._v_grid(n_v, 3.0, 3.0 / 200)
    d1v, gen_v = grids._v_operators(v, kappa, theta, xi)
    eye, inverses = np.eye(len(v)), {}
    half = 0.5 * v[:, None] * np.ones(len(x))
    mixed = rho * xi * v[:, None] / (2 * dx)
    alive = x > b
    u = np.repeat(
        np.where(alive, np.maximum(strike - np.exp(x), 0), 0)[None], len(v), 0
    )
    # the payoff's kink, averaged over its cell
    j = int(np.argmin(np.abs(x - np.log(strike))))
    y = x[j] + dx * ((np.arange(200) + 0.5) / 200 - 0.5)
    u[:, j] = np.maximum(strike - np.exp(y), 0).mean()

    def step(u, dt, implicit, drift):
        lo = half / dx**2 + (half - drift) / (2 * dx)
        up = half / dx**2 - (half - drift) / (2 * dx)
        di = -2 * half / dx**2
        for c in (lo, up, di):
            c[:, 0] = c[:, -1] = 0.0
        th = 1.0 if implicit else 1.0 / 3.0
        if (key := (round(dt, 14), th)) not in inverses:
            inverses[key] = np.linalg.inv(eye - th * dt * gen_v)

        def a0(w):
            g = np.zeros_like(w)
            g[:, 1:-1] = w[:, 2:] - w[:, :-2]
            return mixed * (d1v @ g)

        def a1(w):
            g = np.zeros_like(w)
            g[:, 1:-1] = lo[:, 1:-1] * w[:, :-2] + di[:, 1:-1] * w[:, 1:-1]
            g[:, 1:-1] += up[:, 1:-1] * w[:, 2:]
            return g

        def sweeps(y, w1, w2):
            y = grids._thomas(
                -th * dt * lo, 1 - th * dt * di, -th * dt * up, y - th * dt * w1
            )
            return inverses[key] @ (y - th * dt * w2)

        f0, f1, f2 = a0(u), a1(u), gen_v @ u
        y0 = u + dt * (f0 + f1 + f2)
        y2 = sweeps(y0, f1, f2)
        if implicit:
            return y2
        g0, g1, g2 = a0(y2), a1(y2), gen_v @ y2
        yt = y0 + th * dt * (g0 - f0)
        yt += (0.5 - th) * dt * ((g0 + g1 + g2) - (f0 + f1 + f2))
        return sweeps(yt, f1, f2)

    times = [0.0, *closes]
    for a, t in zip(times[-2::-1], times[:0:-1]):
        u[:, ~alive] = 0.0
        n = max(sub, int(np.ceil((t - a) * 400)))
        dt = (t - a) / n
        drift = np.log(float(curve.forward(t) / curve.forward(a))) / (t - a)
        for i in range(n):
            if i == 0:
                u = step(step(u, dt / 2, True, drift), dt / 2, True, drift)
            else:
                u = step(u, dt, False, drift)
    at_v0 = grids.CubicSpline(v, u, axis=0)(v0)
    return float(grids.CubicSpline(x, at_v0)(0.0)) * float(curve.discount(closes[-1]))


def down_and_in_put(
    curve: Curve, h: Params, strike, barrier, closes, n_x=500, n_v=80, sub=3
) -> float:
    """Per unit of S0: the put, less the put that dies at a close at or below
    the barrier."""
    put = european(curve, h, strike * curve.spot, closes[-1], False)[0] / curve.spot
    return float(put) - _knock_out_put(curve, h, strike, barrier, closes, n_x, n_v, sub)


def simulate(curve: Curve, h: Params, strike, barrier, closes, n=400_000, seed=5):
    """The down-and-in put again: v drawn from its exact law from close to
    close, its integral by the trapezium rule. (price, standard error)."""
    k, th, xi, rho, v0 = (h[p] for p in ("kappa", "theta", "xi", "rho", "v0"))
    rng = np.random.default_rng(seed)
    x, v, hit = np.zeros(n), np.full(n, v0), np.zeros(n, bool)
    t0 = 0.0
    for t in closes:
        dt = t - t0
        e = np.exp(-k * dt)
        c = xi * xi * (1 - e) / (4 * k)
        v1 = c * rng.noncentral_chisquare(4 * k * th / (xi * xi), v * e / c)
        iv = 0.5 * (v + v1) * dt
        x += rho * (v1 - v - k * th * dt + k * iv) / xi - 0.5 * iv
        x += np.sqrt((1 - rho * rho) * iv) * rng.standard_normal(n)
        y = np.exp(x) * float(curve.forward(t)) / curve.spot
        hit |= y <= barrier
        v, t0 = v1, t
    paid = float(curve.discount(closes[-1])) * np.where(
        hit, np.maximum(strike - y, 0), 0
    )
    return float(paid.mean()), float(paid.std() / np.sqrt(n))


# --------------------------------------------------------------------------
# Implied vols and the fit


def black(k: np.ndarray, sd: np.ndarray) -> np.ndarray:
    """E[(R - k)^+], R lognormal of mean 1 and log-deviation sd."""
    d = -np.log(k) / sd + 0.5 * sd
    return ndtr(d) - k * ndtr(d - sd)


def implied_vol(price: np.ndarray, k: np.ndarray, tau: float) -> np.ndarray:
    """Black's vol of an undiscounted call on a ratio of mean 1, by bisection
    then Newton; NaN outside the no-arbitrage bounds."""
    price, k = np.broadcast_arrays(np.asarray(price, float), np.asarray(k, float))
    lo, hi = np.full(k.shape, 1e-6), np.full(k.shape, 20.0)
    for _ in range(80):
        mid = 0.5 * (lo + hi)
        low = black(k, mid) < price
        lo, hi = np.where(low, mid, lo), np.where(low, hi, mid)
    ok = (price > np.maximum(1 - k, 0) + 1e-13) & (price < 1)
    return np.where(ok, 0.5 * (lo + hi) / np.sqrt(tau), np.nan)


def model_vols(k_by_expiry: Dict[float, np.ndarray], h: Params) -> np.ndarray:
    """The implied vols at strikes over the forward, expiry after expiry."""
    out = [implied_vol(calls_of_ratio(k, t, h), k, t) for t, k in k_by_expiry.items()]
    return np.concatenate(out)


def calibrate(
    k_by_expiry: Dict[float, np.ndarray],
    vols: np.ndarray,
    starts: Sequence[Sequence[float]],
    fixed: Params | None = None,
) -> Tuple[Params, float]:
    """Least squares on implied vols, the best of `starts`. `fixed` holds some
    parameters. (parameters, root mean square error in vol)."""
    fixed = fixed or {}
    free = [i for i, p in enumerate(KEYS) if p not in fixed]
    lo = np.array([1e-4, 0.05, 1e-4, 0.05, -0.99])[free]
    hi = np.array([2.0, 15.0, 2.0, 4.0, 0.99])[free]

    def unpack(x) -> Params:
        full = dict(zip([KEYS[i] for i in free], map(float, x)))
        return {p: {**fixed, **full}[p] for p in KEYS}

    def residuals(x):
        r = model_vols(k_by_expiry, unpack(x)) - vols
        return np.where(np.isfinite(r), r, 1.0)

    fits: List = [
        least_squares(
            residuals,
            np.clip(np.array(s)[free], lo * 1.001, hi - 1e-3),
            bounds=(lo, hi),
            x_scale=np.array([0.04, 3.0, 0.05, 1.0, 0.5])[free],
            xtol=1e-10,
            ftol=1e-10,
        )
        for s in starts
    ]
    best = min(fits, key=lambda f: f.cost)
    return unpack(best.x), float(np.sqrt(np.mean(best.fun**2)))
