"""Challenger pricers for the Bermudan swaption file: independent of the C++
library.

Nothing here imports `quantmodeling`. The model is

    x(t) = r(t) - f(0, t),   dx = (y(t) - a x) dt + sigma(t) dW,
    y(t) = int_0^t sigma(s)^2 exp(-2 a (t - s)) ds,

and a Bermudan is the right to enter, on one of several dates, what is left of
one swap. The routes:

- `bootstrap`: the discount curve from par swap rates, one root per pillar;
- `european`: Jamshidian's decomposition ("An exact bond option formula",
  Journal of Finance 44, 1989) in puts and calls on discount bonds (Brigo &
  Mercurio, Interest Rate Models, 2nd ed., 2006, eq. 3.40, 3.41 and 3.45);
- `Pde`: the Bermudan by finite differences in x under the risk-neutral
  measure. The library integrates Gaussian transitions under the terminal
  measure on a uniform grid instead;
- `calibrate`: (a, sigma) by scipy's least squares on normal vols.

And the rival models, each refitted to the same European swaptions:

- `coterminal_y`: sigma(t) piecewise constant, for any mean reversion;
- `TwoFactor`: two Gaussian factors, by quadrature on a grid in two dimensions;
- `ShiftedLognormal`: r + shift lognormal (Black & Karasinski, "Bond and option
  pricing when short rates are lognormal", Financial Analysts Journal, 1991),
  by finite differences fitted to the curve step by step.

Rates are per year, times in years, prices per unit of notional.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import numpy as np
from scipy.interpolate import RectBivariateSpline
from scipy.linalg import solve_banded
from scipy.optimize import brentq, least_squares
from scipy.special import ndtr


# --------------------------------------------------------------------------
# The curve and the swap


@dataclass(frozen=True)
class Curve:
    """ln P linear between the pillars, from (0, 0); the last slope after."""

    times: np.ndarray
    dfs: np.ndarray

    def log_df(self, t):
        x, y = np.r_[0.0, self.times], np.r_[0.0, np.log(self.dfs)]
        end = y[-1] + (np.asarray(t) - x[-1]) * (y[-1] - y[-2]) / (x[-1] - x[-2])
        return np.where(np.asarray(t) <= x[-1], np.interp(t, x, y), end)

    def df(self, t):
        return np.exp(self.log_df(t))


def bootstrap(quotes: Sequence[Tuple[float, float]], accrual: float = 1.0) -> Curve:
    """Par rates of swaps paying yearly: 1 - P(T) = rate accrual sum P(t_i)."""
    times: List[float] = []
    dfs: List[float] = []
    for tenor, rate in quotes:
        pay = np.arange(1, int(round(tenor)) + 1)

        def gap(z):
            c = Curve(np.array([*times, tenor]), np.array([*dfs, np.exp(-z * tenor)]))
            p = c.df(pay)
            return 1 - p[-1] - rate * accrual * p.sum()

        z = brentq(gap, -0.2, 0.5, xtol=1e-15)
        times.append(float(tenor))
        dfs.append(float(np.exp(-z * tenor)))
    return Curve(np.array(times), np.array(dfs))


@dataclass(frozen=True)
class Swap:
    """`side` +1 pays the fixed rate. `bonds`: (period start, time, amount) of
    a payer's flows: entering the swap at t gives those of the periods that
    start at t or after, each amount valued as a discount bond."""

    bonds: Tuple[Tuple[float, float, float], ...]
    side: int

    @staticmethod
    def on_dates(
        dates: Sequence[float], accruals: Sequence[float], rate, side
    ) -> "Swap":
        """One curve: a floating coupon is P(start) - P(end)."""
        out = []
        for s, e, d in zip(dates[:-1], dates[1:], accruals):
            out += [(s, s, 1.0), (s, e, -1.0 - rate * d)]
        return Swap(tuple(out), side)

    @staticmethod
    def yearly(start: float, n: int, rate: float, side: int, accrual=1.0) -> "Swap":
        return Swap.on_dates(
            [start + i for i in range(n + 1)], [accrual] * n, rate, side
        )

    @staticmethod
    def two_curves(start, n, rate, side, floats, disc: Curve, proj: Curve) -> "Swap":
        """`floats` floating periods a year on a second curve: the ratio of
        the two curves over each period stays what it is today."""
        out = [(start + i, start + i + 1.0, -rate) for i in range(n)]
        for j in range(n * floats):
            s, e = start + j / floats, start + (j + 1) / floats
            basis = proj.df(s) / proj.df(e) / (disc.df(s) / disc.df(e))
            out += [(s, s, float(basis)), (s, e, -1.0)]
        return Swap(tuple(out), side)

    def flows(self, t: float) -> Tuple[np.ndarray, np.ndarray]:
        """The amounts entered at t, one per date."""
        total: Dict[float, float] = {}
        for start, when, amount in self.bonds:
            if start > t - 1e-9:
                key = round(when, 9)
                total[key] = total.get(key, 0.0) + self.side * amount
        times = np.array(sorted(total))
        return times, np.array([total[x] for x in times])


def forward_annuity(c: Curve, start: float, n: int, accrual=1.0) -> Tuple[float, float]:
    A = accrual * float(c.df(start + np.arange(1, n + 1)).sum())
    return float(c.df(start) - c.df(start + n)) / A, A


# --------------------------------------------------------------------------
# One Gaussian factor


def g(a, tau):
    """(1 - exp(-a tau)) / a, tau where a is 0."""
    a = np.where(np.abs(a) < 1e-9, 1e-9, a)
    return -np.expm1(-a * np.asarray(tau)) / a


def y_of(a: float, sigma: float, t: float) -> float:
    return sigma * sigma * float(g(2 * a, t))


def european(c: Curve, a: float, y: float, swap: Swap, T: float) -> float:
    """The right to enter `swap` at T, y the variance of x(T)."""
    times, amounts = swap.flows(T)
    P0T = float(c.df(T))
    ratio, G = c.df(times) / P0T, g(a, times - T)
    side = swap.side

    def bonds(x):
        return ratio * np.exp(-G * x - 0.5 * G * G * y)

    # value to the fixed payer: falls with P, so rises with x
    fixed = side * amounts

    def payer(x):
        return float(fixed @ bonds(x))

    sd = np.sqrt(y)
    x = brentq(payer, -40 * sd - 2.0, 40 * sd + 2.0, xtol=1e-15)
    strikes = bonds(x)
    # a payer swaption is a sum of puts on the bonds the payer is short of
    total = 0.0
    for amount, r, G_i, K in zip(fixed[1:], ratio[1:], G[1:], strikes[1:]):
        s = G_i * sd
        d = np.log(r / K) / s + 0.5 * s
        put = K * ndtr(s - d) - r * ndtr(-d)
        total += -amount * (put if side > 0 else put + r - K)
    if abs(times[0] - T) > 1e-9:
        raise ValueError("the swap starts at the exercise date")
    return P0T * float(total)


def bachelier(side: int, F: float, K: float, sd: float) -> float:
    d = side * (F - K) / sd
    return sd * (d * ndtr(d) + np.exp(-0.5 * d * d) / np.sqrt(2 * np.pi))


def normal_vol(
    price: float, side: int, F: float, K: float, T: float, A: float
) -> float:
    f = lambda s: bachelier(side, F, K, s * np.sqrt(T)) - price / A  # noqa: E731
    return float(brentq(f, 1e-7, 0.5, xtol=1e-14))


def atm_vol(c: Curve, a: float, sigma: float, expiry: float, tenor: int) -> float:
    F, A = forward_annuity(c, expiry, tenor)
    p = european(c, a, y_of(a, sigma, expiry), Swap.yearly(expiry, tenor, F, 1), expiry)
    return normal_vol(p, 1, F, F, expiry, A)


def calibrate(
    c: Curve, quotes: Sequence[Tuple[float, float, float]], a: Optional[float] = None
) -> Tuple[float, float, np.ndarray]:
    """(a, sigma, errors in bp of normal vol), a in [1e-4, 1] unless given."""

    def errors(a, s):
        return np.array([1e4 * (atm_vol(c, a, s, e, int(n)) - v) for e, n, v in quotes])

    if a is not None:
        f = least_squares(lambda p: errors(a, p[0]), [0.01], x_scale=[0.01])
        return a, float(f.x[0]), f.fun
    fits = [
        least_squares(
            lambda p: errors(*p),
            [a0, 0.01],
            bounds=([1e-4, 1e-5], [1.0, 0.2]),
            x_scale=[0.05, 0.01],
            xtol=1e-12,
            ftol=1e-12,
        )
        for a0 in (0.01, 0.05, 0.2)
    ]
    f = min(fits, key=lambda f: f.cost)
    return float(f.x[0]), float(f.x[1]), f.fun


@dataclass(frozen=True)
class Steps:
    """A variance path y(t) for a mean reversion a: sigma piecewise constant
    between `knots`, the last value after."""

    a: float
    knots: np.ndarray
    sigma: np.ndarray

    def sigma_at(self, t: float) -> float:
        j = int(np.searchsorted(self.knots, t - 1e-12))
        return float(self.sigma[min(j, len(self.sigma) - 1)])

    def y(self, t: float) -> float:
        total, t0 = 0.0, 0.0
        for t1, s in zip([*self.knots[:-1], np.inf], self.sigma):
            b = min(t, t1)
            if b > t0:
                total += (
                    s * s * np.exp(-2 * self.a * (t - b)) * float(g(2 * self.a, b - t0))
                )
            t0 = t1
        return total


def flat(a: float, sigma: float) -> Steps:
    return Steps(a, np.array([1.0]), np.array([sigma]))


def coterminal_y(
    c: Curve, a: float, swap: Swap, dates: Sequence[float], prices: Sequence[float]
) -> Steps:
    """The sigma(t) under which each European (the right to enter at that date
    only) is worth `prices`: the European depends on the model through y(T)
    alone, so one root per date."""
    sigma, t0, y0 = [], 0.0, 0.0
    for T, p in zip(dates, prices):
        y1 = brentq(lambda y: european(c, a, y, swap, T) - p, 1e-10, 0.1, xtol=1e-18)
        gained = y1 - y0 * np.exp(-2 * a * (T - t0))
        if gained <= 0:
            raise ValueError(f"no sigma gives the European at {T} for a = {a}")
        sigma.append(np.sqrt(gained / float(g(2 * a, T - t0))))
        t0, y0 = T, y1
    return Steps(a, np.array(dates, float), np.array(sigma))


class Pde:
    """V P(0, t) / P(0, .) solves U_t + (y - a x) U_x + sigma^2 U_xx / 2 = x U:
    the curve's forward rates drop out. Crank-Nicolson, two implicit
    half-steps after each exercise, a sinh grid concentrated at 0."""

    def __init__(self, c: Curve, m: Steps, n_x=1200, per_year=100, width=8.0):
        self.c, self.m, self.n_x, self.per_year, self.width = c, m, n_x, per_year, width

    def bermudan(
        self, swap: Swap, dates: Sequence[float], notice: float = 0.0
    ) -> float:
        """`notice`: the holder decides that long before each date."""
        c, m = self.c, self.m
        top = self.width * np.sqrt(m.y(dates[-1])) + 1e-4
        s = np.sqrt(m.y(dates[0]))
        bend = min(max(2.0 * s, top / 40), top)
        x = bend * np.sinh(
            np.linspace(-1, 1, 2 * (self.n_x // 2) + 1) * np.arcsinh(top / bend)
        )
        hm, hp = np.diff(x)[:-1], np.diff(x)[1:]
        d1 = (-hp / (hm * (hm + hp)), (hp - hm) / (hm * hp), hm / (hp * (hm + hp)))
        d2 = (2 / (hm * (hm + hp)), -2 / (hm * hp), 2 / (hp * (hm + hp)))

        def entered(t, T):
            """The swap entered at T seen from t, over P(0, t) as V is."""
            times, amounts = swap.flows(T)
            G = g(m.a, times - t)
            return (
                c.df(times) * np.exp(-np.outer(x, G) - 0.5 * G * G * m.y(t)) @ amounts
            )

        def average(t, T, u):
            """max(u, exercise), its kink averaged over the cell it falls in."""
            e = entered(t, T)
            d = e - u
            out = np.maximum(e, u)
            j = np.nonzero((d[:-1] > 0) != (d[1:] > 0))[0]
            for i in j:
                w = d[i] / (d[i] - d[i + 1])  # the root's place in the cell
                near, far = (i, w) if w < 0.5 else (i + 1, 1 - w)
                h = x[i + 1] - x[i]
                cell = 0.5 * (x[near + 1] - x[near - 1])
                jump = abs(d[i + 1] - d[i])
                out[near] += 0.5 * jump * (0.5 - far) ** 2 * h / cell
            return out

        decide = [d - notice for d in dates]
        u = average(decide[-1], dates[-1], np.zeros_like(x))
        stops = [0.0, *decide]
        for k in range(len(dates) - 1, -1, -1):
            t1, t0 = stops[k + 1], stops[k]
            n = max(int(np.ceil((t1 - t0) * self.per_year)), 12)
            dt = (t1 - t0) / n
            plan = [(t1, t1 - dt / 2, 1.0), (t1 - dt / 2, t1 - dt, 1.0)]
            plan += [(t1 - i * dt, t1 - (i + 1) * dt, 0.5) for i in range(1, n)]
            for b, e, theta in plan:
                tm, h = 0.5 * (b + e), b - e
                mu = (m.y(tm) - m.a * x)[1:-1]
                v = 0.5 * m.sigma_at(tm) ** 2
                L = [mu * p + v * q for p, q in zip(d1, d2)]
                L[1] = L[1] - x[1:-1]
                rhs = u.copy()
                if theta < 1:
                    rhs[1:-1] += (
                        (1 - theta)
                        * h
                        * (L[0] * u[:-2] + L[1] * u[1:-1] + L[2] * u[2:])
                    )
                ab = np.zeros((3, len(x)))
                ab[1] = 1.0
                ab[0, 2:] = -theta * h * L[2]
                ab[1, 1:-1] = 1 - theta * h * L[1]
                ab[2, :-2] = -theta * h * L[0]
                # the ends: the first-order equation, one-sided
                for i, j, k1 in ((0, 1, 1), (-1, -2, -1)):
                    slope = (m.y(tm) - m.a * x[i]) / (x[j] - x[i])
                    ab[1, i] = 1 + h * (slope + x[i])
                    if i == 0:
                        ab[0, 1] = -h * slope
                    else:
                        ab[2, -2] = -h * slope
                    rhs[i] = u[i]
                u = solve_banded((1, 1), ab, rhs)
            if k > 0:
                u = average(decide[k - 1], dates[k - 1], u)
        i = len(x) // 2
        return float(u[i])


# --------------------------------------------------------------------------
# Two Gaussian factors


class TwoFactor:
    """r = f + x1 + x2, the volatilities scale(t) (s1, s2), correlation rho,
    mean reversions a1, a2; scale piecewise constant between the exercise
    dates, fitted to the Europeans."""

    def __init__(
        self, c: Curve, a: Tuple[float, float], s: Tuple[float, float], rho, n=41
    ):
        self.c, self.a = c, np.array(a)
        self.cov = np.array(
            [[s[0] ** 2, rho * s[0] * s[1]], [rho * s[0] * s[1], s[1] ** 2]]
        )
        self.n = n

    def _added(self, t0, t1):
        """The covariance gained over [t0, t1] at scale 1."""
        k = self.a[:, None] + self.a[None, :]
        return self.cov * g(k, t1 - t0)

    def _decayed(self, y, tau):
        return y * np.exp(-(self.a[:, None] + self.a[None, :]) * tau)

    def _entered(self, swap: Swap, t: float, y, x1, x2):
        times, amounts = swap.flows(t)
        G = np.array([g(a, times - t) for a in self.a])
        convex = 0.5 * np.einsum("ik,ij,jk->k", G, y, G)
        r = self.c.df(times) / self.c.df(t) * np.exp(-convex)
        return sum(
            m * p * np.exp(-G1 * x1 - G2 * x2)
            for m, p, G1, G2 in zip(amounts, r, G[0], G[1])
        )

    def european(self, swap: Swap, T: float, y) -> float:
        """One factor of N(0, y) integrated exactly in the exercise boundary's
        direction, the other by Gauss-Hermite."""
        z, w = np.polynomial.hermite_e.hermegauss(40)
        w = w / w.sum()
        times, amounts = swap.flows(T)
        G = np.array([g(a, times - T) for a in self.a])
        r = self.c.df(times) / self.c.df(T)
        L = np.linalg.cholesky(y)
        # turned so that the second column carries the swap's own direction
        d = L.T @ (G @ (amounts * r))
        d = d / np.linalg.norm(d)
        L = L @ np.array([[d[1], d[0]], [-d[0], d[1]]])
        total = 0.0
        for zi, wi in zip(z, w):
            # x = L (zi, u): a sum of A_k exp(-b_k u) over u normal
            load = G.T @ L
            A = amounts * r * np.exp(-load[:, 0] * zi - 0.5 * (load**2).sum(1))
            b = load[:, 1]

            def f(u):
                return float(A @ np.exp(-b * u))

            grid = np.linspace(-12, 12, 241)
            v = np.exp(-np.outer(grid, b)) @ A
            edges = [-np.inf]
            for i in np.nonzero((v[:-1] > 0) != (v[1:] > 0))[0]:
                edges.append(brentq(f, grid[i], grid[i + 1], xtol=1e-14))
            edges.append(np.inf)
            on = v[0] > 0
            for lo, hi in zip(edges[:-1], edges[1:]):
                if on:
                    part = A * np.exp(0.5 * b * b) * (ndtr(hi + b) - ndtr(lo + b))
                    total += wi * float(part.sum())
                on = not on
        return float(self.c.df(T)) * total

    def fit(self, swap: Swap, dates, prices) -> "TwoFactor":
        self.ys, self.scales, y, t0 = [], [], np.zeros((2, 2)), 0.0
        for T, p in zip(dates, prices):
            old, new = self._decayed(y, T - t0), self._added(t0, T)
            k = brentq(
                lambda k: self.european(swap, T, old + k * new) - p,
                1e-4,
                50.0,
                xtol=1e-12,
            )
            y, t0 = old + k * new, T
            self.ys.append(y)
            self.scales.append(float(np.sqrt(k)))
        self.dates = list(dates)
        return self

    def bermudan(self, swap: Swap, points=241) -> float:
        """Backward from date to date, each expectation under the next date's
        forward measure. What is kept between dates is the continuation value,
        smooth, on a cubic spline; its maximum with the swap is taken at the
        quadrature points: a uniform rule in the leading direction, for the
        kink, and Gauss-Hermite in the other."""
        z = np.linspace(-8, 8, points)
        w = np.exp(-0.5 * z * z)
        z2, w2 = np.polynomial.hermite_e.hermegauss(10)
        w, w2 = w / w.sum(), w2 / w2.sum()
        self.Z = np.array([np.repeat(z, len(z2)), np.tile(z2, len(z))])
        self.W = np.repeat(w, len(z2)) * np.tile(w2, len(z))
        keep = None
        for k in range(len(self.dates) - 2, -1, -1):
            y = self.ys[k]
            ax = [np.linspace(-7 * s, 7 * s, self.n) for s in np.sqrt(np.diag(y))]
            X = np.meshgrid(*ax, indexing="ij")
            v = self._expect(swap, keep, *X, y, self.dates[k], k)
            keep = (RectBivariateSpline(*ax, v), ax)
        zero = np.zeros((1, 1))
        return float(
            self._expect(swap, keep, zero, zero, np.zeros((2, 2)), 0.0, -1)[0, 0]
        )

    def _expect(self, swap, keep, X1, X2, y, t, k):
        T = self.dates[k + 1]
        G = np.array([g(a, T - t) for a in self.a])
        shift, decay = y @ G, np.exp(-self.a * (T - t))
        cov = self.ys[k + 1] - self._decayed(y, T - t)
        lam, vec = np.linalg.eigh(cov)
        d = vec[:, ::-1] * np.sqrt(np.maximum(lam[::-1], 0)) @ self.Z
        P = (
            self.c.df(T)
            / self.c.df(t)
            * np.exp(-G[0] * X1 - G[1] * X2 - 0.5 * G @ y @ G)
        )
        m1, m2 = decay[0] * (X1 + shift[0]), decay[1] * (X2 + shift[1])
        total = np.zeros(X1.shape)
        for i, row in enumerate(m1):
            x1, x2 = row[:, None] + d[0], m2[i][:, None] + d[1]
            v = np.maximum(self._entered(swap, T, self.ys[k + 1], x1, x2), 0)
            if keep is not None:
                spline, ax = keep
                c1 = np.clip(x1, ax[0][0], ax[0][-1])
                c2 = np.clip(x2, ax[1][0], ax[1][-1])
                v = np.maximum(v, spline.ev(c1, c2))
            total[i] = v @ self.W
        return P * total


# --------------------------------------------------------------------------
# A lognormal short rate


class ShiftedLognormal:
    """r(t) = exp(phi(t) + z(t)) - shift, dz = -a z dt + sigma(t) dW, on a grid
    in z; phi(t) is found step by step so that the grid gives the curve back,
    with the same matrices forward and backward. Bonds of the swap are priced
    on the grid too."""

    def __init__(self, c: Curve, a: float, shift: float, per_year=48, n=241):
        self.c, self.a, self.shift, self.per_year, self.n = c, a, shift, per_year, n

    def _build(self, sigma: Callable[[float], float], end: float, top: float):
        self.z = z = np.linspace(-top, top, self.n)
        h = z[1] - z[0]
        steps = int(round(end * self.per_year))
        self.dt = dt = end / steps
        q = np.zeros(self.n)
        q[self.n // 2] = 1.0
        self.ops, self.r = [], []
        guess = np.log(-float(self.c.log_df(dt)) / dt + self.shift)
        for i in range(steps):
            s2 = sigma((i + 0.5) * dt) ** 2
            up = 0.5 * s2 / h**2 - self.a * z / (2 * h)
            dn = 0.5 * s2 / h**2 + self.a * z / (2 * h)
            # upwind where the drift would make a weight negative
            up, dn = np.maximum(up, 0), np.maximum(dn, 0)
            up[-1] = dn[0] = 0.0
            di = -(up + dn)
            target = float(self.c.df((i + 1) * dt))

            def gap(p):
                return float(q @ np.exp(-dt * (np.exp(p + z) - self.shift))) - target

            guess = brentq(gap, guess - 2, guess + 2, xtol=1e-13)
            disc = np.exp(-dt * (np.exp(guess + z) - self.shift))
            self.ops.append((dn, di, up, disc))
            # forward: q' = (1 - dt/2 A^T)^-1 (1 + dt/2 A^T) (disc q)
            q = self._cn(q * disc, dt, up, di, dn, transpose=True)
        return self

    @staticmethod
    def _cn(u, dt, up, di, dn, transpose=False):
        ab = np.zeros((3, len(u)))
        if transpose:
            hi, lo = dn[1:], up[:-1]
        else:
            hi, lo = up[:-1], dn[1:]
        rhs = (1 + 0.5 * dt * di) * u
        rhs[:-1] += 0.5 * dt * hi * u[1:]
        rhs[1:] += 0.5 * dt * lo * u[:-1]
        ab[0, 1:], ab[1], ab[2, :-1] = -0.5 * dt * hi, 1 - 0.5 * dt * di, -0.5 * dt * lo
        return solve_banded((1, 1), ab, rhs)

    def prices(self, sigma, terms, dates: Sequence[float], top: float):
        """(the Europeans of each date, the Bermudan). `terms`: the start, the
        years, the rate and the side of a yearly swap on one curve."""
        start, years, rate, side = terms
        self._build(sigma, start + years, top)
        dt = self.dt
        at = {int(round(t / dt)): t for t in dates}
        pay = {int(round((start + i + 1) / dt)) for i in range(years)}
        coupon = np.zeros(self.n)  # value of the fixed leg and the notional left
        euros = {t: np.zeros(self.n) for t in dates}
        u = np.zeros(self.n)
        for i in range(len(self.ops), -1, -1):
            if i in at:  # before today's coupon is added: the swap starts here
                e = side * (1.0 - coupon)
                # the kink averaged over a cell, by the slope
                slope = np.abs(np.gradient(e))
                soft = lambda d: np.where(  # noqa: E731
                    np.abs(d) < slope / 2,
                    (d + slope / 2) ** 2 / (2 * np.maximum(slope, 1e-300)),
                    np.maximum(d, 0),
                )
                euros[at[i]] = soft(e)
                u = u + soft(e - u)
            if i in pay:
                coupon = coupon + rate + (1.0 if i == max(pay) else 0.0)
            if i == 0:
                break
            dn, di, up, disc = self.ops[i - 1]
            rows = [coupon, u, *euros.values()]
            rows = [disc * self._cn(r, dt, up, di, dn) for r in rows]
            coupon, u = rows[0], rows[1]
            euros = dict(zip(euros, rows[2:]))
        mid = self.n // 2
        return np.array([euros[t][mid] for t in dates]), float(u[mid])

    def fit(self, terms, dates, targets, start: float):
        """sigma(t) per date, so that the grid gives `targets`, the Europeans."""
        dates = list(dates)
        targets = np.asarray(targets)

        def curve_of(s):
            return lambda t: s[min(int(np.searchsorted(dates, t - 1e-9)), len(s) - 1)]

        top = 6.0 * start * np.sqrt(float(g(2 * self.a, dates[-1])) + 0.5)

        def gap(s):
            return (
                self.prices(curve_of(np.abs(s)), terms, dates, top)[0] - targets
            ) * 1e4

        f = least_squares(
            gap, np.full(len(dates), start), x_scale=start, diff_step=1e-3
        )
        euros, value = self.prices(curve_of(np.abs(f.x)), terms, dates, top)
        return value, np.abs(f.x), 1e4 * float(np.abs(euros - targets).max())
