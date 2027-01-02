"""Challenger pricers for the local vol file: independent of the C++ library.

Nothing here imports `quantmodeling`. From the implied surface to the price:

- `local_variance`: Gatheral's formula (The Volatility Surface, Wiley, 2006,
  eq. 1.10) on the surface's slices, no grid;
- `value`: the backward equation in x = ln(S / F(t)), by Crank-Nicolson, for a
  payoff seen at a list of dates. A level that falls inside a cell takes the
  share of the cell on each side (Tavella & Randall, Pricing Financial
  Instruments: The Finite Difference Method, Wiley, 2000, ch. 5), so a barrier
  between two nodes costs O(dx^2). Each price is extrapolated from two grids;
- `asian`: the same equation once per value of the running sum, joined at each
  fixing by a cubic through four values of the sum (Wilmott, Dewynne &
  Howison, Option Pricing, 1993, ch. 13);
- `simulate`: every product again by a plain Euler simulation with its own
  random numbers, as a check of the two above;
- `black`, `chained`: the flat-vol answers the equation is tried on first.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Dict, Optional, Sequence, Tuple

import numpy as np
from scipy.linalg import solve_banded
from scipy.special import ndtr

from ..autocall_slv import challenger as grids

Curve = grids.Curve
SviSurface = grids.SviSurface
LocalVariance = Callable[[np.ndarray, float], np.ndarray]  # (x = ln S/F, t)


# --------------------------------------------------------------------------
# The local variance


@dataclass(frozen=True)
class EssviSurface(SviSurface):
    """Slices of eSSVI, which are SVI slices: with theta the variance at the
    forward, psi = theta phi and rho the slope's sign and size, a = theta (1 -
    rho^2) / 2, b = psi / 2, m = -rho / phi, sigma = sqrt(1 - rho^2) / phi
    (Gatheral & Jacquier, Quantitative Finance 14(1), 2014, section 4).
    Between two slices theta, psi and rho psi are linear in T; before the
    first, theta and psi are proportional to T (Corbetta et al., Robust
    calibration and arbitrage-free interpolation of SSVI slices, 2019,
    sections 5.1 and 5.2)."""

    def _essvi(self, i):
        a, b, rho, _, _ = self.params[i]
        return np.array([2 * a / (1 - rho * rho), 2 * b, 2 * b * rho])

    def _terms(self, k, t):
        j = min(int(np.searchsorted(self.ttm, t, side="left")), len(self.ttm) - 1)
        start = self.ttm[j - 1] if j else 0.0
        lo, hi = self._essvi(j - 1) if j else np.zeros(3), self._essvi(j)
        slope = (hi - lo) / (self.ttm[j] - start)
        th, psi, p = lo + slope * (t - start)
        # 2 w = theta + p k + R, R^2 = psi^2 k^2 + 2 p theta k + theta^2
        r = np.sqrt(psi**2 * k * k + 2 * p * th * k + th * th)
        r1 = (psi**2 * k + p * th) / r
        rt = (
            psi * slope[1] * k * k + (slope[2] * th + p * slope[0]) * k + th * slope[0]
        ) / r
        return (
            0.5 * (th + p * k + r),
            0.5 * (p + r1),
            0.5 * (psi**2 - r1 * r1) / r,
            0.5 * (slope[0] + slope[2] * k + rt),
        )


@dataclass(frozen=True)
class Surface:
    """The slices, and the band of ln(K / F) each was quoted on. `linear`: the
    total variance linear in T between slices, in place of eSSVI's rule."""

    svi: SviSurface
    bands: np.ndarray  # rows (lowest, highest)

    @staticmethod
    def of(slices, linear: bool = False) -> "Surface":
        s = np.array(slices)
        kind = SviSurface if linear else EssviSurface
        return Surface(kind(s[:, 0], s[:, 1:6]), s[:, 6:8])

    def band(self, t: float) -> Tuple[float, float]:
        """Where both slices around t were quoted."""
        ttm = self.svi.ttm
        j = int(np.searchsorted(ttm, t, side="left"))
        around = self.bands[[min(max(j - 1, 0), len(ttm) - 1), min(j, len(ttm) - 1)]]
        if j == 0:
            around = self.bands[:1]
        return float(around[:, 0].max()), float(around[:, 1].min())

    def local_variance(self, flat_outside: bool = False) -> LocalVariance:
        """The formula at every strike, or held flat in the strike past the
        band."""

        def f(x, t):
            t = min(max(t, 1e-6), float(self.svi.ttm[-1]))
            if flat_outside:
                x = np.clip(x, *self.band(t))
            return self.svi.local_variance(x, t)

        return f


# --------------------------------------------------------------------------
# The backward equation


@dataclass(frozen=True)
class Product:
    """Pays `payoff(S / S0)` at the last date, per unit of S0. At each date
    the holder may take `exercise(S / S0)` (all but the last), and the product
    dies at or past a level. Levels are over S0."""

    dates: Tuple[float, ...]
    payoff: Callable[[np.ndarray], np.ndarray]
    exercise: Optional[Callable[[np.ndarray], np.ndarray]] = None
    lower: Optional[float] = None
    upper: Optional[float] = None
    jumps: Tuple[float, ...] = ()  # where the payoff jumps


def _alive_share(x: np.ndarray, log_fwd: float, p: Product) -> np.ndarray:
    """The share of each node's cell where the product is still alive."""
    dx = x[1] - x[0]
    w = np.ones(len(x))
    if p.lower is not None:
        w *= np.clip((x - (np.log(p.lower) - log_fwd)) / dx + 0.5, 0, 1)
    if p.upper is not None:
        w *= np.clip(((np.log(p.upper) - log_fwd) - x) / dx + 0.5, 0, 1)
    return w


def _averaged(f, x, log_fwd: float, sub: int = 64) -> np.ndarray:
    """f averaged over each node's cell."""
    dx = x[1] - x[0]
    off = ((np.arange(sub) + 0.5) / sub - 0.5) * dx
    return np.mean([f(np.exp(x + o + log_fwd)) for o in off], axis=0)


def _march(u, x, a: float, b: float, n: int, var: LocalVariance, cuts) -> np.ndarray:
    """From b back to a without discount: n Crank-Nicolson steps at least, the
    first one replaced by four implicit quarters. `cuts`: times where the
    variance jumps, each the end of a step. u: x first."""
    dx = x[1] - x[0]
    stops = [b, *sorted((c for c in cuts if a < c < b), reverse=True), a]
    fresh = True
    for hi, lo in zip(stops, stops[1:]):
        m = max(int(np.ceil(n * (hi - lo) / (b - a) - 1e-9)), 1)
        h = (hi - lo) / m
        steps = [(h, 0.5)] * m
        if fresh:
            steps = [(h / 4, 1.0)] * 4 + steps[1:]
            fresh = False
        t = hi
        for dt, theta in steps:
            half = 0.5 * var(x, t - 0.5 * dt)
            down = half / dx**2 + half / (2 * dx)
            up = half / dx**2 - half / (2 * dx)
            mid = -2 * half / dx**2
            down[[0, -1]] = up[[0, -1]] = mid[[0, -1]] = 0.0  # V_xx = V_x
            rhs = u
            if theta < 1:
                g = np.zeros_like(u)
                shape = (-1,) + (1,) * (u.ndim - 1)
                g[1:-1] = (
                    down[1:-1].reshape(shape) * u[:-2]
                    + mid[1:-1].reshape(shape) * u[1:-1]
                    + up[1:-1].reshape(shape) * u[2:]
                )
                rhs = u + (1 - theta) * dt * g
            ab = np.zeros((3, len(x)))
            ab[0, 1:] = -theta * dt * up[:-1]
            ab[1] = 1 - theta * dt * mid
            ab[2, :-1] = -theta * dt * down[1:]
            u = solve_banded((1, 1), ab, rhs, check_finite=False)
            t -= dt
    return u


#: (cells, steps between two dates at least, steps a year at least)
GRID = (3000, 8, 500)


def _steps(a: float, b: float, grid) -> int:
    return max(grid[1], int(np.ceil((b - a) * grid[2])))


def _once(p: Product, curve: Curve, var, cuts, grid, width, profile):
    x = np.linspace(-width, width, grid[0] + 1)
    log_f = lambda t: float(np.log(curve.forward(t) / curve.spot))
    dates = (0.0, *p.dates)
    u = _averaged(p.payoff, x, log_f(dates[-1]))
    for i in range(len(dates) - 1, 0, -1):
        fwd = log_f(dates[i])
        if i < len(dates) - 1 and p.exercise is not None:
            u = np.maximum(u, p.exercise(np.exp(x + fwd)))
        if p.lower is not None or p.upper is not None:
            u = u * _alive_share(x, fwd, p)
        u = _march(
            u, x, dates[i - 1], dates[i], _steps(*dates[i - 1 : i + 1], grid), var, cuts
        )
        u = u * float(curve.discount(dates[i]) / curve.discount(dates[i - 1]))
    if profile:
        return x, u
    mid = grid[0] // 2
    return float(u[mid])


def value(
    p: Product,
    curve: Curve,
    var: LocalVariance,
    cuts: Sequence[float] = (),
    grid=GRID,
    width: float = 1.8,
    extrapolate: bool = True,
) -> float:
    """Per unit of S0. Extrapolated in dx^2 and dt^2 from `grid` and half of
    it."""
    fine = _once(p, curve, var, cuts, grid, width, False)
    if not extrapolate:
        return fine
    half = (grid[0] // 2 // 2 * 2, max(grid[1] // 2, 2), grid[2] // 2)
    coarse = _once(p, curve, var, cuts, half, width, False)
    return fine + (fine - coarse) / 3


def moved(
    p: Product, curve: Curve, var, cuts=(), grid=GRID, width: float = 1.8
) -> Tuple[np.ndarray, np.ndarray]:
    """(S / S0, value): the product struck on S0 when the spot is elsewhere,
    the local vol staying where it is in S."""
    x, u = _once(p, curve, var, cuts, grid, width, True)
    return np.exp(x), u


# --------------------------------------------------------------------------
# The average


def _at_sums(u: np.ndarray, sums: np.ndarray, wanted: np.ndarray) -> np.ndarray:
    """u[i, .] known on the uniform `sums`, read at wanted[i, .] by the cubic
    through the four nearest."""
    h = sums[1] - sums[0]
    s = (wanted - sums[0]) / h
    j = np.clip(np.floor(s).astype(int) - 1, 0, len(sums) - 4)
    z = s - j
    rows = np.arange(len(u))[:, None]
    w = (
        -(z - 1) * (z - 2) * (z - 3) / 6,
        z * (z - 2) * (z - 3) / 2,
        -z * (z - 1) * (z - 3) / 2,
        z * (z - 1) * (z - 2) / 6,
    )
    return sum(c * u[rows, j + k] for k, c in enumerate(w))


def asian(
    dates: Sequence[float],
    strike: float,
    curve: Curve,
    var: LocalVariance,
    cuts: Sequence[float] = (),
    grid=(1200, 300, 300),
    width: float = 1.8,
    extrapolate: bool = True,
) -> float:
    """(mean of S at the dates / S0 - strike)^+ at the last one, per unit of
    S0. `grid`: cells in x, values of the sum, steps a year."""

    def once(n_x, n_s, steps):
        x = np.linspace(-width, width, n_x + 1)
        n = len(dates)
        # past this sum the value is linear in it: the call is exercised
        sums = np.linspace(0.0, 1.6 * n * max(strike, 1.0), n_s + 1)
        log_f = lambda t: float(np.log(curve.forward(t) / curve.spot))
        level = np.exp(x + log_f(dates[-1]))
        dx = x[1] - x[0]
        off = ((np.arange(64) + 0.5) / 64 - 0.5) * dx
        u = np.mean(
            [
                np.maximum((sums + (level * np.exp(o))[:, None]) / n - strike, 0)
                for o in off
            ],
            axis=0,
        )
        times = (0.0, *dates)
        for i in range(n, 0, -1):
            if i < n:
                level = np.exp(x + log_f(times[i]))
                u = _at_sums(u, sums, sums + level[:, None])
            m = max(int(np.ceil((times[i] - times[i - 1]) * steps)), 8)
            u = _march(u, x, times[i - 1], times[i], m, var, cuts)
            u = u * float(curve.discount(times[i]) / curve.discount(times[i - 1]))
        return float(u[n_x // 2, 0])

    fine = once(*grid)
    if not extrapolate:
        return fine
    return fine + (fine - once(*(g // 2 for g in grid))) / 3


# --------------------------------------------------------------------------
# A plain simulation


def simulate(
    dates: Sequence[float],
    pays: Dict[str, Callable[[np.ndarray], np.ndarray]],
    curve: Curve,
    var: LocalVariance,
    cuts: Sequence[float] = (),
    n: int = 200_000,
    per_year: int = 1000,
    seed: int = 7,
) -> Dict[str, Tuple[float, float]]:
    """Euler in ln(S / F), antithetic. `pays[name]` maps the performances at
    the dates (paths x dates) to an amount paid at the last one. (price,
    standard error)."""
    rng = np.random.default_rng(seed)
    times = np.unique(np.r_[0.0, dates, [c for c in cuts if c < dates[-1]]])
    x, seen = np.zeros(2 * n), []
    wanted = set(np.asarray(dates, float))
    for a, b in zip(times, times[1:]):
        m = max(int(np.ceil((b - a) * per_year)), 1)
        h = (b - a) / m
        for i in range(m):
            v = var(x, a + (i + 0.5) * h)
            z = rng.standard_normal(n)
            x = x - 0.5 * v * h + np.sqrt(v * h) * np.r_[z, -z]
        if b in wanted:
            seen.append(np.exp(x) * float(curve.forward(b)) / curve.spot)
    paths = np.array(seen).T
    df = float(curve.discount(dates[-1]))
    out = {}
    for name, f in pays.items():
        y = df * f(paths)
        pairs = 0.5 * (y[:n] + y[n:])
        out[name] = (float(pairs.mean()), float(pairs.std(ddof=1) / np.sqrt(n)))
    return out


# --------------------------------------------------------------------------
# Flat vol


def black(F: float, K, sd, df: float, call: bool):
    d = np.log(F / K) / sd + 0.5 * sd
    c = df * (F * ndtr(d) - K * ndtr(d - sd))
    return c if call else c - df * (F - K)


def implied_vol(price: float, F: float, K: float, t: float, df: float, call: bool):
    """By bisection; NaN outside the no-arbitrage bounds."""
    if not max(df * (F - K if call else K - F), 0) < price < df * (F if call else K):
        return float("nan")
    lo, hi = 1e-4, 8.0
    for _ in range(70):
        mid = 0.5 * (lo + hi)
        low = black(F, K, mid * np.sqrt(t), df, call) < price
        lo, hi = (mid, hi) if low else (lo, mid)
    return 0.5 * (lo + hi)


def chained(
    dates: Sequence[float],
    vol: float,
    curve: Curve,
    payoff,
    breaks: Sequence[float],
    lower: float = 0.0,
    upper: float = np.inf,
) -> float:
    """A product killed at closes under a flat vol: one Gaussian integral per
    date, the value between two dates interpolated on Gauss-Legendre panels cut
    at the levels. Exact to many digits; slow, hence a few dates only."""
    gx, gw = np.polynomial.legendre.leggauss(40)

    def panels(t, lo, hi, cuts, sd):
        edges = [lo]
        for c in [*sorted(c for c in cuts if lo < c < hi), hi]:
            k = max(int(np.ceil((c - edges[-1]) / sd)), 1)
            edges += list(np.linspace(edges[-1], c, k + 1)[1:])
        e = np.array(edges)
        h, m = 0.5 * np.diff(e), 0.5 * (e[1:] + e[:-1])
        return (m[:, None] + h[:, None] * gx).ravel(), (h[:, None] * gw).ravel()

    times, nodes = (0.0, *dates), []
    for t, dt in zip(dates, np.diff(times)):
        lf, sd = float(np.log(curve.forward(t) / curve.spot)), vol * np.sqrt(dt)
        far = 9 * vol * np.sqrt(t)
        lo = max(-far, np.log(lower) - lf) if lower > 0 else -far
        hi = min(far, np.log(upper) - lf)
        cuts = [np.log(b) - lf for b in breaks]
        nodes.append((*panels(t, lo, hi, cuts, sd), lf))
    x, w, lf = nodes[-1]
    u = payoff(np.exp(x + lf))
    for i in range(len(dates) - 1, -1, -1):
        sd = vol * np.sqrt(times[i + 1] - times[i])
        start = np.zeros(1) if i == 0 else nodes[i - 1][0]
        z = (x[None, :] - start[:, None] + 0.5 * sd * sd) / sd
        u = (np.exp(-0.5 * z * z) / (sd * np.sqrt(2 * np.pi)) * w) @ u
        if i:
            x, w, lf = nodes[i - 1]
    return float(u[0]) * float(curve.discount(dates[-1]))
