"""Challenger pricers for the autocall file: independent of the C++ library.

Nothing here imports `quantmodeling`. Three routes, from published formulas:

- `athena_black_scholes`, `phoenix_black_scholes`: flat vol, one Gaussian
  quadrature per call date (a chain of lognormal transitions);
- `solve_pde`: the backward PDE of the note on its few discrete states, in
  x = ln(S / F(t)), one factor (local vol) or two (Heston times a leverage),
  modified Craig-Sneyd (in 't Hout & Foulon, "ADI finite difference schemes
  for option pricing in the Heston model with correlation", Int. J. Numer.
  Anal. Model. 7(2), 2010);
- `ParticleSlv`: the whole chain again, from the implied surface to the price:
  local variance by Gatheral's formula on the SVI slices (The Volatility
  Surface, Wiley, 2006, eq. 1.10), leverage by Guyon & Henry-Labordere's
  particles ("Being particular about calibration", Risk, January 2012), the
  variance drawn from its exact noncentral chi-square law.

A note is a `Note`: dates, and at each one what the holder is paid as a
function of the performance S / S0 and of the number of missed coupons.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, List, Optional, Sequence, Tuple

import numpy as np
from scipy.interpolate import CubicSpline
from scipy.linalg import solve_banded
from scipy.stats import norm


# --------------------------------------------------------------------------
# The market, read again from the frozen file


@dataclass(frozen=True)
class Curve:
    """ln(F / S0) and ln DF, linear between the pillars from (0, 0)."""

    spot: float
    times: np.ndarray
    log_f: np.ndarray
    log_df: np.ndarray

    @staticmethod
    def of(spot, times, forwards, dfs) -> "Curve":
        return Curve(
            spot,
            np.r_[0.0, times],
            np.r_[0.0, np.log(np.asarray(forwards) / spot)],
            np.r_[0.0, np.log(np.asarray(dfs))],
        )

    @staticmethod
    def flat(spot, rate, dividend) -> "Curve":
        t = np.array([0.0, 100.0])
        return Curve(spot, t, (rate - dividend) * t, -rate * t)

    @staticmethod
    def _at(t, x, y):
        # past the last pillar: the last segment's slope
        last = y[-1] + (t - x[-1]) * (y[-1] - y[-2]) / (x[-1] - x[-2])
        return np.where(t <= x[-1], np.interp(t, x, y), last)

    def forward(self, t):
        return self.spot * np.exp(self._at(t, self.times, self.log_f))

    def discount(self, t):
        return np.exp(self._at(t, self.times, self.log_df))


@dataclass(frozen=True)
class SviSurface:
    """Total variance w(k, T), k = ln(K / F(T)): raw SVI slices, linear in T
    at fixed k, and proportional to T before the first."""

    ttm: np.ndarray
    params: np.ndarray  # rows (a, b, rho, m, sigma)

    def _slice(self, i, k):
        """w, dw/dk, d2w/dk2 of slice i."""
        a, b, rho, m, s = self.params[i]
        x = k - m
        r = np.sqrt(x * x + s * s)
        return a + b * (rho * x + r), b * (rho + x / r), b * s * s / r**3

    def _terms(self, k, t):
        n = len(self.ttm)
        j = int(np.searchsorted(self.ttm, t, side="left"))
        if j == 0:
            w, w1, w2 = self._slice(0, k)
            f = t / self.ttm[0]
            return w * f, w1 * f, w2 * f, w / self.ttm[0]
        j = min(j, n - 1)
        lo, hi = self._slice(j - 1, k), self._slice(j, k)
        dt = self.ttm[j] - self.ttm[j - 1]
        f = (t - self.ttm[j - 1]) / dt
        w, w1, w2 = ((1 - f) * a + f * b for a, b in zip(lo, hi))
        return w, w1, w2, (hi[0] - lo[0]) / dt

    def implied_vol(self, k, t):
        return np.sqrt(self._terms(np.asarray(k, float), t)[0] / t)

    def local_variance(self, k, t):
        """Gatheral (2006), eq. 1.10: (dw/dT) / g(k)."""
        w, w1, w2, wt = self._terms(k, t)
        g = (
            1.0
            - k * w1 / w
            + 0.25 * (-0.25 - 1.0 / w + k * k / (w * w)) * w1 * w1
            + 0.5 * w2
        )
        return np.maximum(wt, 1e-8) / np.maximum(g, 1e-4)


# --------------------------------------------------------------------------
# The notes


@dataclass(frozen=True)
class Note:
    """`dates`: the observation times in years. `flows(i, m, y)` -> (paid,
    next): at date i, in the state of m missed coupons and at performance y,
    the amount paid and the state it goes to (-1: redeemed)."""

    dates: Tuple[float, ...]
    n_states: int
    levels: Tuple[float, ...]  # the performances where a flow jumps
    flows: Callable[[int, int, np.ndarray], Tuple[np.ndarray, np.ndarray]]


def athena(dates, notional=1000.0, coupon=0.08, autocall=1.0, protection=0.6) -> Note:
    n = len(dates)

    def flows(i, m, y):
        called = y >= autocall
        paid = np.where(called, notional * (1 + (i + 1) * coupon), 0.0)
        if i == n - 1:
            rest = np.where(y < protection, notional * y, notional)
            return np.where(called, paid, rest), np.full(y.shape, -1)
        return paid, np.where(called, -1, 0)

    return Note(tuple(dates), 1, (protection, autocall), flows)


def phoenix(
    dates,
    notional=1000.0,
    coupon=0.05,
    autocall=1.0,
    coupon_barrier=0.7,
    protection=0.6,
) -> Note:
    n = len(dates)

    def flows(i, m, y):
        due = notional * coupon * (m + 1)
        if i == n - 1:
            paid = np.where(
                y >= coupon_barrier,
                notional + due,
                np.where(y >= protection, notional, notional * y),
            )
            return paid, np.full(y.shape, -1)
        paid = np.where(
            y >= autocall, notional + due, np.where(y >= coupon_barrier, due, 0.0)
        )
        nxt = np.where(y >= autocall, -1, np.where(y >= coupon_barrier, 0, m + 1))
        return paid, nxt

    return Note(tuple(dates), n, (protection, coupon_barrier, autocall), flows)


def _jump(note: Note, i: int, y: np.ndarray, after: Optional[np.ndarray]):
    """The value just before date i, per state: `after` holds the value just
    after it, per state (None at the last date)."""
    out = []
    for m in range(note.n_states):
        paid, nxt = note.flows(i, m, y)
        v = paid if after is None else np.broadcast_to(paid, after.shape[1:]).copy()
        if after is not None:
            for s in range(note.n_states):
                v = v + np.where(nxt == s, after[s], 0.0)
        out.append(v)
    return np.array(out)


# --------------------------------------------------------------------------
# Flat vol: a chain of Gaussian quadratures


def black_scholes(note: Note, curve: Curve, vol: float, n: int = 4000) -> float:
    """The note under a flat vol. Between two dates the value is an integral
    of the next one against a normal density, cut at the jump levels:
    Gauss-Legendre on each piece, the interior values interpolated by a cubic
    spline (smooth: they are themselves Gaussian integrals)."""
    gx, gw = np.polynomial.legendre.leggauss(64)
    dates = np.r_[0.0, note.dates]
    x_max = 9.0 * vol * np.sqrt(dates[-1])
    grid = np.linspace(-x_max, x_max, n // 2)
    cont: Optional[List] = None  # splines of the value after the next date
    for i in range(len(note.dates) - 1, -1, -1):
        t0, t1 = dates[i], dates[i + 1]
        fwd = float(curve.forward(t1)) / curve.spot
        sd = vol * np.sqrt(t1 - t0)
        df = float(curve.discount(t1) / curve.discount(t0))
        start = grid if i > 0 else np.array([0.0])
        mean = start - 0.5 * sd * sd
        # x = ln(S / F): the pieces between the levels, each at most sd wide
        cuts = sorted(np.log(np.array(note.levels) / fwd))
        lo, hi = -x_max - 9 * sd, x_max + 9 * sd
        edges = [lo]
        for c in list(cuts) + [hi]:
            k = max(int(np.ceil((c - edges[-1]) / sd)), 1)
            edges += list(np.linspace(edges[-1], c, k + 1)[1:])
        edges = np.array(edges)
        half = 0.5 * np.diff(edges)
        mid = 0.5 * (edges[1:] + edges[:-1])
        xs = (mid[:, None] + half[:, None] * gx).ravel()
        ws = (half[:, None] * gw).ravel()
        after = None
        if cont is not None:
            after = np.array([s(np.clip(xs, -x_max, x_max)) for s in cont])
        before = _jump(note, i, np.exp(xs) * fwd, after)
        dens = norm.pdf(xs[None, :], mean[:, None], sd) * ws
        values = df * (before @ dens.T)
        if i == 0:
            return float(values[0, 0])
        cont = [CubicSpline(grid, v) for v in values]
    raise AssertionError


# --------------------------------------------------------------------------
# The backward PDE


def _x_grid(half_width: float, n: int) -> np.ndarray:
    """Uniform in x: the averaging at the dates handles the jumps."""
    return np.linspace(-half_width, half_width, n + 1)


def _cell_average(
    note: Note, i: int, x: np.ndarray, fwd: float, after, sub: int = 32
) -> np.ndarray:
    """The jump condition averaged over each node's cell, so that a level
    between two nodes costs O(dx^2) and not O(dx) (Tavella & Randall, 2000,
    ch. 5). `after`: states x (v x) x."""
    dx = x[1] - x[0]
    off = ((np.arange(sub) + 0.5) / sub - 0.5) * dx
    total = 0.0
    for o in off:
        shifted = None
        if after is not None:
            f = o / dx
            nb = np.roll(after, -1 if f > 0 else 1, axis=-1)
            if f > 0:
                nb[..., -1] = after[..., -1]
            else:
                nb[..., 0] = after[..., 0]
            shifted = (1 - abs(f)) * after + abs(f) * nb
        total = total + _jump(note, i, np.exp(x + o) * fwd, shifted)
    return total / sub


def _time_steps(t0: float, t1: float, inner: Sequence[float], max_dt: float):
    """From t1 back to t0, stopping on `inner`, four implicit quarter-steps
    after t1 (Rannacher)."""
    pts = np.unique(np.r_[t0, [t for t in inner if t0 < t < t1], t1])
    out = [t1]
    for a, b in zip(pts[-2::-1], pts[:0:-1]):
        n = max(int(np.ceil((b - a) / max_dt - 1e-9)), 1)
        out += list(np.linspace(b, a, n + 1)[1:])
    steps = list(zip(out[:-1], out[1:]))
    b, a = steps[0]
    q = np.linspace(b, a, 5)
    return [(q[k], q[k + 1], True) for k in range(4)] + [
        (b, a, False) for b, a in steps[1:]
    ]


def local_vol_pde(
    note: Note,
    curve: Curve,
    local_var: Callable[[np.ndarray, float], np.ndarray],
    n_x: int = 2000,
    max_dt: float = 1 / 500,
    half_width: float = 2.5,
    inner: Sequence[float] = (),
    profile: bool = False,
):
    """The note under a local variance `local_var(S, t)`, by Crank-Nicolson.
    `profile`: (x, values), the value today at a spot S0 e^x, its levels
    staying struck on S0."""
    x = _x_grid(half_width, n_x)
    dx = x[1] - x[0]
    dates = [0.0, *note.dates]
    v = None
    for i in range(len(note.dates) - 1, -1, -1):
        v = _cell_average(
            note, i, x, float(curve.forward(dates[i + 1])) / curve.spot, v
        )
        for b, a, implicit in _time_steps(dates[i], dates[i + 1], inner, max_dt):
            dt, tm = b - a, 0.5 * (a + b)
            half = 0.5 * local_var(float(curve.forward(tm)) * np.exp(x), tm)
            lo = half / dx**2 + half / (2 * dx)  # 1/2 s^2 (V_xx - V_x)
            up = half / dx**2 - half / (2 * dx)
            di = -2 * half / dx**2
            lo[0] = up[0] = di[0] = lo[-1] = up[-1] = di[-1] = 0.0  # V_xx = V_x
            theta = 1.0 if implicit else 0.5
            rhs = v.copy()
            if not implicit:
                rhs[:, 1:-1] += (
                    (1 - theta)
                    * dt
                    * (
                        lo[1:-1] * v[:, :-2]
                        + di[1:-1] * v[:, 1:-1]
                        + up[1:-1] * v[:, 2:]
                    )
                )
            ab = np.zeros((3, len(x)))
            ab[0, 1:] = -theta * dt * up[:-1]
            ab[1] = 1 - theta * dt * di
            ab[2, :-1] = -theta * dt * lo[1:]
            v = solve_banded((1, 1), ab, rhs.T).T
            v *= float(curve.discount(b) / curve.discount(a))
    return (x, v[0]) if profile else float(np.interp(0.0, x, v[0]))


def _v_grid(n: int, v_max: float, c: float) -> np.ndarray:
    return c * np.sinh(np.linspace(0.0, np.arcsinh(v_max / c), n + 1))


def _v_operators(v: np.ndarray, kappa, theta, xi):
    """The matrices of d/dv (central inside) and of the variance's generator
    kappa (theta - v) d_v + 1/2 xi^2 v d_vv, one-sided at 0 where the
    diffusion vanishes; zero slope at the top."""
    n = len(v)
    d1, gen = np.zeros((n, n)), np.zeros((n, n))
    for j in range(1, n - 1):
        hm, hp = v[j] - v[j - 1], v[j + 1] - v[j]
        a = np.array(
            [-hp / (hm * (hm + hp)), (hp - hm) / (hm * hp), hm / (hp * (hm + hp))]
        )
        b = np.array([2 / (hm * (hm + hp)), -2 / (hm * hp), 2 / (hp * (hm + hp))])
        d1[j, j - 1 : j + 2] = a
        gen[j, j - 1 : j + 2] = kappa * (theta - v[j]) * a + 0.5 * xi * xi * v[j] * b
    # second-order one-sided slope at v = 0
    h1, h2 = v[1] - v[0], v[2] - v[0]
    edge = np.array(
        [-(h1 + h2) / (h1 * h2), h2 / (h1 * (h2 - h1)), -h1 / (h2 * (h2 - h1))]
    )
    gen[0, :3] = kappa * theta * edge
    h = v[-1] - v[-2]
    gen[-1, -2:] = 0.5 * xi * xi * v[-1] * np.array([2 / h**2, -2 / h**2])
    return d1, gen


def _thomas(lo, di, up, rhs):
    """Tridiagonal systems along the last axis, one per leading index."""
    n = rhs.shape[-1]
    cp, dp = np.empty(np.broadcast_shapes(up.shape, di.shape)), np.empty(rhs.shape)
    cp[..., 0] = up[..., 0] / di[..., 0]
    dp[..., 0] = rhs[..., 0] / di[..., 0]
    for i in range(1, n):
        m = 1.0 / (di[..., i] - lo[..., i] * cp[..., i - 1])
        cp[..., i] = up[..., i] * m
        dp[..., i] = (rhs[..., i] - lo[..., i] * dp[..., i - 1]) * m
    for i in range(n - 2, -1, -1):
        dp[..., i] -= cp[..., i] * dp[..., i + 1]
    return dp


def heston_leverage_pde(
    note: Note,
    curve: Curve,
    heston: dict,
    leverage: Callable[[np.ndarray, float], np.ndarray],
    n_x: int = 600,
    n_v: int = 100,
    max_dt: float = 1 / 200,
    half_width: float = 2.0,
    v_max: float = 5.0,
    inner: Sequence[float] = (),
    profile: bool = False,
):
    """The note under dS/S = L(S, t) sqrt(v) dW, dv = kappa (theta - v) dt +
    xi sqrt(v) dZ, by the modified Craig-Sneyd scheme (theta = 1/3).
    `profile`: as local_vol_pde, at the variance v0."""
    kappa, theta, xi, rho, v0 = (
        heston[k] for k in ("kappa", "theta", "xi", "rho", "v0")
    )
    x = _x_grid(half_width, n_x)
    v = _v_grid(n_v, v_max, v_max / 500)
    dx = x[1] - x[0]
    d1v, gen_v = _v_operators(v, kappa, theta, xi)
    eye = np.eye(len(v))
    inverses = {}

    def solve_v(dt_theta, rhs):
        key = round(dt_theta, 14)
        if key not in inverses:
            inverses[key] = np.linalg.inv(eye - dt_theta * gen_v)
        return inverses[key] @ rhs

    u = None  # states x v x x
    dates = [0.0, *note.dates]
    for i in range(len(note.dates) - 1, -1, -1):
        u = _cell_average(
            note, i, x, float(curve.forward(dates[i + 1])) / curve.spot, u
        )
        if u.ndim == 2:
            u = np.repeat(u[:, None, :], len(v), axis=1)
        inverses.clear()
        for b, a, implicit in _time_steps(dates[i], dates[i + 1], inner, max_dt):
            dt, tm = b - a, 0.5 * (a + b)
            lev = leverage(float(curve.forward(tm)) * np.exp(x), tm)
            half = 0.5 * lev * lev * v[:, None]
            lo, up = half / dx**2 + half / (2 * dx), half / dx**2 - half / (2 * dx)
            di = -2 * half / dx**2
            for c in (lo, up, di):
                c[:, 0] = c[:, -1] = 0.0
            mixed = rho * xi * lev * v[:, None] / (2 * dx)

            def a0(w):
                g = np.zeros_like(w)
                g[..., 1:-1] = w[..., 2:] - w[..., :-2]
                return mixed * (d1v @ g)

            def a1(w):
                g = np.zeros_like(w)
                g[..., 1:-1] = (
                    lo[:, 1:-1] * w[..., :-2]
                    + di[:, 1:-1] * w[..., 1:-1]
                    + up[:, 1:-1] * w[..., 2:]
                )
                return g

            def a2(w):
                return gen_v @ w

            th = 1.0 if implicit else 1.0 / 3.0

            def implicit_sweeps(y, w1, w2):
                y = _thomas(
                    -th * dt * lo, 1 - th * dt * di, -th * dt * up, y - th * dt * w1
                )
                return solve_v(th * dt, y - th * dt * w2)

            f0, f1, f2 = a0(u), a1(u), a2(u)
            y0 = u + dt * (f0 + f1 + f2)
            y2 = implicit_sweeps(y0, f1, f2)
            if not implicit:
                g0, g1, g2 = a0(y2), a1(y2), a2(y2)
                yh = y0 + th * dt * (g0 - f0)
                yt = yh + (0.5 - th) * dt * ((g0 + g1 + g2) - (f0 + f1 + f2))
                y2 = implicit_sweeps(yt, f1, f2)
            u = y2 * float(curve.discount(b) / curve.discount(a))
    at_v0 = CubicSpline(v, u[0], axis=0)(v0)
    return (x, at_v0) if profile else float(np.interp(0.0, x, at_v0))


# --------------------------------------------------------------------------
# End to end: the surface, the particles, the price


class ParticleSlv:
    """SLV built from the SVI slices alone. The leverage is estimated on the
    particles while they move (Nadaraya-Watson, quartic kernel), and stored on
    a grid in x = ln(S / F); `price` then runs fresh paths on it."""

    def __init__(
        self, curve, surface, heston, n=200_000, dt=1 / 252, horizon=3.1, seed=1
    ):
        self.curve, self.surface, self.h = curve, surface, heston
        self.steps = int(np.ceil(horizon / dt))
        self.dt = horizon / self.steps
        self.leverage: List[Tuple[np.ndarray, np.ndarray]] = []
        self._run(np.random.default_rng(seed), n, None)

    def _step_leverage(self, x, v, t):
        """L on 121 nodes across the cloud, from E[v | x]."""
        sd = max(x.std(), 1e-6)
        nodes = np.linspace(x.mean() - 5 * sd, x.mean() + 5 * sd, 121)
        h = 1.5 * sd * len(x) ** -0.2
        # the kernel sums, on a fine histogram of the cloud
        fine = np.linspace(nodes[0] - h, nodes[-1] + h, 4001)
        width = fine[1] - fine[0]
        idx = np.clip(((x - fine[0]) / width).astype(int), 0, 4000)
        c0 = np.bincount(idx, minlength=4001).astype(float)
        c1 = np.bincount(idx, weights=v, minlength=4001)
        z = (nodes[:, None] - (fine + 0.5 * width)) / h
        w = np.where(np.abs(z) < 1, (1 - z * z) ** 2, 0.0)
        s0, s1 = w @ c0, w @ c1
        ok = s0 > 50
        cond = np.interp(nodes, nodes[ok], s1[ok] / s0[ok])
        lv = self.surface.local_variance(nodes, max(t + 0.5 * self.dt, 1e-3))
        return nodes, np.clip(np.sqrt(lv / np.maximum(cond, 1e-8)), 1e-3, 5.0)

    def _run(self, rng, n, note: Optional[Note]):
        k, th, xi, rho, v0 = (self.h[p] for p in ("kappa", "theta", "xi", "rho", "v0"))
        dt = self.dt
        x, v = np.zeros(n), np.full(n, v0)
        c = xi * xi * -np.expm1(-k * dt) / (4 * k)
        dof, decay = 4 * k * th / (xi * xi), np.exp(-k * dt)
        value, alive = np.zeros(n), np.zeros(n, dtype=int)
        due = (
            {} if note is None else {round(t / dt): i for i, t in enumerate(note.dates)}
        )
        for s in range(self.steps):
            if note is None:
                self.leverage.append(self._step_leverage(x, v, s * dt))
            nodes, lev = self.leverage[s]
            L = np.interp(x, nodes, lev)
            # exact CIR transition; the integral of v by the trapezium rule
            v1 = c * rng.noncentral_chisquare(dof, v * decay / c)
            iv = 0.5 * (v + v1) * dt
            mart = (v1 - v - k * th * dt + k * iv) / xi  # int sqrt(v) dZ
            x = x + L * rho * mart - 0.5 * L * L * iv
            x += L * np.sqrt((1 - rho * rho) * iv) * rng.standard_normal(n)
            v = v1
            i = due.get(s + 1)
            if i is not None:
                t = note.dates[i]
                y = np.exp(x) * float(self.curve.forward(t)) / self.curve.spot
                df = float(self.curve.discount(t))
                nxt = alive.copy()
                for m in range(note.n_states):
                    here = alive == m
                    paid, to = note.flows(i, m, y[here])
                    value[here] += df * paid
                    nxt[here] = to
                alive = nxt
        return value

    def price(self, note: Note, n=500_000, seed=11) -> Tuple[float, float]:
        value = self._run(np.random.default_rng(seed), n, note)
        return float(value.mean()), float(value.std() / np.sqrt(n))
