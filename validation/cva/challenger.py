"""An independent CVA, written from the published formulas.

This file does not import `quantmodeling`. It takes market quotes and returns
adjustments, by two methods that share only the value of a trade in a scenario:

- `integral`: the expected exposure as an integral over the Gaussian law of the
  rate (no simulation, no random number), for a netting set without collateral;
- `Simulation`: a quasi Monte Carlo of its own, for collateral with a minimum
  transfer amount and for wrong-way risk, which depend on the whole path.

Conventions: one curve, swaps with annual payments on both sides, amounts seen
from the bank, a cost is negative (Gregory, The xVA Challenge, 4th ed., 2020).

The rate model is Hull & White (1990) in the form of Cheyette (1992). With
x the state, y(t) = sigma^2 (1 - exp(-2 a t)) / (2 a) its variance under the
measure of the bond that matures at t, and B(u) = (1 - exp(-a u)) / a,

    P(t, T) = P(0, T) / P(0, t) exp(-B(T - t) x - B(T - t)^2 y(t) / 2).

Under the measure of the bond of maturity T, x(s) is Gaussian of variance y(s)
and mean -B(T - s) y(s): covariance of x(s) with ln P(s, T), zero when s = T
because an instantaneous forward rate is a martingale of its own measure.
"""

from __future__ import annotations

from dataclasses import dataclass, replace
from typing import Callable, List, Optional, Sequence, Tuple

import numpy as np
from scipy.optimize import brentq, least_squares
from scipy.special import ndtr, ndtri
from scipy.stats import norm, qmc

TINY = 1e-9


# ── Curves ───────────────────────────────────────────────────────────────────


class Curve:
    """Discount factors, log-linear between their dates, P(0, 0) = 1; past the
    last date the last forward rate goes on."""

    def __init__(self, times: Sequence[float], dfs: Sequence[float]):
        self.t = np.concatenate([[0.0], times])
        self.logs = np.concatenate([[0.0], np.log(dfs)])

    def __call__(self, t):
        slope = (self.logs[-1] - self.logs[-2]) / (self.t[-1] - self.t[-2])
        beyond = np.maximum(np.asarray(t, float) - self.t[-1], 0.0)
        return np.exp(np.interp(t, self.t, self.logs) + slope * beyond)


def bootstrap(quotes: Sequence[Tuple[float, float]]) -> Curve:
    """The curve that gives back every par swap rate (annual payments)."""
    times: List[float] = []
    dfs: List[float] = []
    for tenor, rate in quotes:

        def miss(d: float) -> float:
            curve = Curve(times + [tenor], dfs + [d])
            pay = np.arange(1, int(round(tenor)) + 1)
            return rate * curve(pay).sum() - (1.0 - curve(tenor))

        dfs.append(brentq(miss, 0.01, 1.5, xtol=1e-15))
        times.append(tenor)
    return Curve(times, dfs)


@dataclass(frozen=True)
class Credit:
    """Survival with a constant hazard rate between dates."""

    times: Tuple[float, ...]
    hazards: Tuple[float, ...]

    def survival(self, t):
        t = np.asarray(t, float)
        edges = np.concatenate([[0.0], self.times])
        edges[-1] = np.inf
        total = np.zeros_like(t)
        for low, high, h in zip(edges[:-1], edges[1:], self.hazards):
            total += h * np.clip(np.minimum(t, high) - low, 0.0, None)
        return np.exp(-total)


def flat_hazard(
    curve: Curve, spread: float, recovery: float, maturity: float = 5.0
) -> float:
    """The hazard rate of a credit default swap worth zero at `spread`: premiums
    each quarter with half of the coupon in progress on a default, protection
    paid at the middle of the quarter."""
    t = np.linspace(0.0, maturity, int(4 * maturity) + 1)
    d, mid = curve(t), curve((t[1:] + t[:-1]) / 2)

    def value(h: float) -> float:
        s = np.exp(-h * t)
        died = s[:-1] - s[1:]
        premium = spread * 0.25 * ((d * s)[1:] + 0.5 * mid * died).sum()
        return premium - (1 - recovery) * (mid * died).sum()

    return brentq(value, 1e-8, 5.0)


# ── The rate model ───────────────────────────────────────────────────────────


@dataclass(frozen=True)
class HullWhite:
    a: float
    sigma: float
    curve: Curve

    def B(self, u):
        return -np.expm1(-self.a * np.asarray(u, float)) / self.a

    def y(self, t):
        return (
            self.sigma**2 * -np.expm1(-2 * self.a * np.asarray(t, float)) / (2 * self.a)
        )

    def bond(self, t: float, T, x):
        """P(t, T) in the state x, one more axis at the end for the dates T."""
        b = self.B(np.asarray(T) - t)
        x = np.asarray(x)[..., None]
        return self.curve(T) / self.curve(t) * np.exp(-b * x - 0.5 * b**2 * self.y(t))

    def mean(self, s: float, T: float) -> float:
        """Mean of x(s) under the measure of the bond of maturity T."""
        return -float(self.B(T - s) * self.y(s))

    def step(self, s: float, u: float, T: float) -> Tuple[float, float, float]:
        """x(u) = c + d x(s) + sd N(0, 1) under the measure of maturity T."""
        d = float(np.exp(-self.a * (u - s)))
        var = float(self.y(u) - d**2 * self.y(s))
        return (
            self.mean(u, T) - d * self.mean(s, T),
            d,
            float(np.sqrt(max(var, 0.0))),
        )


@dataclass(frozen=True)
class VolTermStructure(HullWhite):
    """The same model with a volatility constant between dates: `sigma` is not
    read, `sigmas[i]` holds from `edges[i]` to `edges[i + 1]`."""

    edges: Tuple[float, ...] = (0.0,)
    sigmas: Tuple[float, ...] = (0.01,)

    def y(self, t):
        t = np.asarray(t, float)
        total = np.zeros_like(t)
        ends = list(self.edges[1:]) + [np.inf]
        for low, high, sig in zip(self.edges, ends, self.sigmas):
            u = np.minimum(t, high)
            total += np.where(
                u > low,
                sig**2
                * (np.exp(-2 * self.a * (t - u)) - np.exp(-2 * self.a * (t - low)))
                / (2 * self.a),
                0.0,
            )
        return total


@dataclass(frozen=True)
class TwoFactors:
    """Two Gaussian factors (Brigo & Mercurio 2006, chapter 4), written as
    above: B is a vector, y a matrix. The state has the factors on its last axis."""

    a: Tuple[float, float]
    sigma: Tuple[float, float]
    rho: float
    curve: Curve

    def B(self, u):
        a = np.array(self.a)
        return -np.expm1(-a * np.asarray(u, float)[..., None]) / a

    def y(self, t: float) -> np.ndarray:
        a, s = np.array(self.a), np.array(self.sigma)
        total = a[:, None] + a[None, :]
        r = np.array([[1.0, self.rho], [self.rho, 1.0]])
        return r * np.outer(s, s) * -np.expm1(-total * t) / total

    def bond(self, t: float, T, x):
        b, x = self.B(np.asarray(T, float) - t), np.asarray(x)
        convexity = 0.5 * np.einsum("ki,ij,kj->k", b, self.y(t), b)
        return self.curve(T) / self.curve(t) * np.exp(-(x @ b.T) - convexity)

    def mean(self, s: float, T: float) -> np.ndarray:
        return -self.y(s) @ self.B(T - s)

    def step(self, s: float, u: float, T: float):
        d = np.exp(-np.array(self.a) * (u - s))
        cov = self.y(u) - np.outer(d, d) * self.y(s)
        return self.mean(u, T) - d * self.mean(s, T), d, np.linalg.cholesky(cov)

    def atm_vol(self, expiry: float, tenor: float) -> float:
        k = par_rate(self.curve, expiry, tenor)
        z1, z2 = np.meshgrid(_G, _G, indexing="ij")
        x = np.stack([z1, z2], -1) @ np.linalg.cholesky(self.y(expiry)).T
        v = Swap(1, expiry, tenor, k, 1.0).value(self, expiry, x)
        w = np.outer(norm.pdf(_G), norm.pdf(_G)) * (_G[1] - _G[0]) ** 2
        price = float(self.curve(expiry)) * float((w * np.maximum(v, 0.0)).sum())
        pay = expiry + np.arange(1, int(round(tenor)) + 1)
        return price / float(self.curve(pay).sum()) * np.sqrt(2 * np.pi / expiry)

    def rate_correlation(self, short: float, long: float) -> float:
        """Correlation of the instantaneous moves of two zero-coupon rates."""
        b = [self.B(np.array(u)) / u for u in (short, long)]
        s = np.array(self.sigma)
        c = np.array([[1.0, self.rho], [self.rho, 1.0]]) * np.outer(s, s)
        return float(b[0] @ c @ b[1] / np.sqrt((b[0] @ c @ b[0]) * (b[1] @ c @ b[1])))


_G = np.linspace(-6.0, 6.0, 97)


def par_rate(curve: Curve, start: float, tenor: float) -> float:
    pay = start + np.arange(1, int(round(tenor)) + 1)
    return float((curve(start) - curve(start + tenor)) / curve(pay).sum())


def atm_vol(model: HullWhite, expiry: float, tenor: float) -> float:
    """Normal vol of the at-the-money swaption in the model: the option is a
    sum of options on zero-coupon bonds (Jamshidian 1989)."""
    c = model.curve
    k = par_rate(c, expiry, tenor)
    pay = expiry + np.arange(1, int(round(tenor)) + 1)
    cash = np.full(pay.size, k)
    cash[-1] += 1.0
    root = brentq(lambda x: float(model.bond(expiry, pay, x) @ cash) - 1.0, -1.0, 1.0)
    # The payer is exercised above the root, under the measure of the expiry
    # and, for the bond of each payment, under the measure of that payment.
    sd = float(np.sqrt(model.y(expiry)))
    p0 = float(c(expiry)) * ndtr(-root / sd)
    p = c(pay) * ndtr((-model.B(pay - expiry) * sd**2 - root) / sd)
    price = p0 - float(p @ cash)
    annuity = float(c(pay).sum())
    return price / annuity * np.sqrt(2 * np.pi / expiry)


def fit(
    curve: Curve,
    quotes: Sequence[Tuple[float, float, float]],
    a: Optional[float] = None,
) -> HullWhite:
    """Least squares on the vols, each with the same weight."""
    target = np.array([q[2] for q in quotes])

    def miss(p):
        m = HullWhite(a if a is not None else p[0], p[-1] * 0.01, curve)
        return [1e4 * (atm_vol(m, e, n) - v) for (e, n, _), v in zip(quotes, target)]

    start = [1.0] if a is not None else [0.03, 1.0]
    low = [1e-3] if a is not None else [1e-4, 1e-3]
    high = [20.0] if a is not None else [1.0, 20.0]
    p = least_squares(miss, start, bounds=(low, high), xtol=1e-12, ftol=1e-12).x
    return HullWhite(a if a is not None else p[0], p[-1] * 0.01, curve)


def fit_term_structure(
    curve: Curve, quotes: Sequence[Tuple[float, float, float]], a: float, edges
) -> VolTermStructure:
    """One volatility per period, at a given mean reversion."""

    def model(p):
        return VolTermStructure(a, 0.0, curve, tuple(edges), tuple(0.01 * np.abs(p)))

    def miss(p):
        m = model(p)
        return [1e4 * (atm_vol(m, e, n) - v) for e, n, v in quotes]

    return model(least_squares(miss, np.full(len(edges), 1.1)).x)


def fit_two_factors(
    curve: Curve, quotes: Sequence[Tuple[float, float, float]], correlation: float
) -> TwoFactors:
    """Least squares on the vols, with the correlation of the moves of the
    2-year and 10-year zero rates imposed: swaptions hardly show it."""

    def model(p):
        return TwoFactors((p[0], p[1]), (0.01 * p[2], 0.01 * p[3]), p[4], curve)

    def miss(p):
        m = model(p)
        vols = [1e4 * (m.atm_vol(e, n) - v) for e, n, v in quotes]
        return vols + [1e4 * (m.rate_correlation(2.0, 10.0) - correlation)]

    p = least_squares(
        miss,
        [0.4, 0.02, 0.8, 1.0, -0.5],
        bounds=([0.05, 1e-3, 0.05, 0.05, -0.97], [2.0, 0.1, 5.0, 5.0, 0.9]),
        diff_step=1e-4,
    ).x
    return model(p)


# ── Trades ───────────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Swap:
    """Annual fixed against annual floating, from `start` (a whole number of
    years) to `start + tenor`. `side` is +1 when the bank pays the fixed rate."""

    side: int
    start: float
    tenor: float
    rate: float
    notional: float

    @property
    def end(self) -> float:
        return self.start + self.tenor

    def value(self, m, t: float, x, fixed_at=None, x_fixed=None):
        """After the payment of date t. `x_fixed`: the state on the last date
        a floating coupon was set; None when it was set today, at time 0."""
        if t > self.end - TINY:
            return np.zeros(m.bond(t, np.array([t]), x).shape[:-1])
        if t < self.start - TINY:
            pay = np.arange(self.start, self.end + 0.5)
            p = m.bond(t, pay, x)
            v = p[..., 0] - p[..., -1] - self.rate * p[..., 1:].sum(-1)
            return self.side * self.notional * v
        last = np.floor(t + TINY)
        pay = np.arange(last + 1, self.end + 0.5)
        p = m.bond(t, pay, x)
        if t - last < TINY:
            first = 1.0
        elif last < TINY:
            first = p[..., 0] / float(m.curve(1.0))
        else:
            first = p[..., 0] / m.bond(last, np.array([last + 1]), x_fixed)[..., 0]
        v = first - p[..., -1] - self.rate * p.sum(-1)
        return self.side * self.notional * v

    def coupon(self, m, k: float, x_previous):
        """The net payment of date k, set at k - 1."""
        if k < self.start + 1 - TINY or k > self.end + TINY:
            return 0.0
        p = (
            float(m.curve(1.0))
            if k - 1 < TINY
            else m.bond(k - 1, np.array([k]), x_previous)[..., 0]
        )
        return self.side * self.notional * (1.0 / p - 1.0 - self.rate)


@dataclass(frozen=True)
class Swaption:
    """The right to enter `swap` at its start; `quantity` is -1 when sold."""

    swap: Swap
    quantity: float

    @property
    def end(self) -> float:
        return self.swap.end

    @property
    def expiry(self) -> float:
        return self.swap.start

    def boundary(self, m) -> float:
        f = lambda x: float(self.swap.value(m, self.expiry, np.array([x]))[0])
        return brentq(f, -1.0, 1.0)

    def value(self, m, t: float, x):
        """Before the expiry (Jamshidian 1989)."""
        e, s = self.expiry, self.swap
        root = self.boundary(m)
        d = float(np.exp(-m.a * (e - t)))
        sd = float(np.sqrt(m.y(e) - d**2 * m.y(t)))
        pay = np.arange(e, s.end + 0.5)
        p = m.bond(t, pay, x)
        x = np.asarray(x)[..., None]
        # Mean of x(e) given x(t), under the measure of each payment.
        mean = d * x - m.B(pay - e) * m.y(e) + d * m.B(pay - t) * m.y(t)
        prob = ndtr(s.side * (mean - root) / sd)
        cash = np.concatenate([[1.0], np.full(pay.size - 1, -s.rate)])
        cash[-1] -= 1.0
        return self.quantity * s.side * s.notional * (p * prob @ cash)


Trade = object


def european(expiry: float, tenor: float, rate: float, side: int, n: float, q: float):
    return Swaption(Swap(side, expiry, tenor, rate, n), q)


# ── Dates ────────────────────────────────────────────────────────────────────


def dates(
    end: float,
    per_year: Optional[int] = None,
    lag: float = 0.0,
    sides: bool = True,
) -> np.ndarray:
    """The dates of the library's grid as its documentation gives them: weekly
    for a month, monthly for two years, then quarterly; with the day before
    each payment (every whole year here) and, when the collateral is `lag` old,
    the last day of the period that follows it and half a day after its end.
    `sides` False: without those, as before issue #886. `per_year`: a regular
    grid instead."""
    if per_year:
        return np.arange(1, int(round(end * per_year)) + 1) / per_year
    t = np.concatenate(
        [
            np.arange(1, 5) / 52.0,
            np.arange(1, 25) / 12.0,
            np.arange(8, int(round(4 * end)) + 1) / 4.0,
        ]
    )
    if sides:
        day, pay = 1 / 365, np.arange(1.0, end + TINY)
        t = np.concatenate([t, pay - day])
        if lag:
            t = np.concatenate([t, pay + lag - day, pay + lag + day / 2])
    if lag:
        # Calls are seen `lag` earlier; when that is soon after today, the
        # library reports the exposure on those dates too.
        early = t[t > lag + TINY] - lag
        t = np.concatenate([t, early[early <= lag]])
    return np.unique(np.round(t[t <= end + TINY], 12))


# ── The adjustments ──────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Adjustments:
    cva: float
    dva: float
    unilateral: float


def over_periods(x: np.ndarray, last: bool = False) -> np.ndarray:
    """What an exposure counts for in each period: the mean of its two ends
    (the first period, whose start is today, takes its end), or its value at
    the `last` date. Dates along the last axis."""
    if last:
        return x
    out = np.array(x, float)
    out[..., 1:] = (x[..., :-1] + x[..., 1:]) / 2
    return out


def adjustments(
    times,
    ee,
    ene,
    counterparty: Credit,
    own: Credit,
    lgd: float = 0.6,
    last: bool = False,
) -> Adjustments:
    """First to default."""
    ee, ene = over_periods(ee, last), over_periods(ene, last)
    t = np.concatenate([[0.0], times])
    sc, si = counterparty.survival(t), own.survival(t)
    pc, pi = sc[:-1] - sc[1:], si[:-1] - si[1:]
    return Adjustments(
        -lgd * float((ee * si[:-1] * pc).sum()),
        -lgd * float((ene * sc[:-1] * pi).sum()),
        -lgd * float((ee * pc).sum()),
    )


# ── First method: integrals ──────────────────────────────────────────────────

_X = np.linspace(-7.5, 7.5, 1201)
_W = norm.pdf(_X) * (_X[1] - _X[0])
_U = np.linspace(-7.0, 7.0, 121)
_V = norm.pdf(_U) * (_U[1] - _U[0])


def exposure(m: HullWhite, trades: Sequence[Trade], t: float) -> Tuple[float, float]:
    """E[D(t) max(V, 0)] and E[D(t) min(V, 0)], without simulation. The coupon
    in progress was set at the last whole year k: the law needed is that of
    (x(k), x(t)), and for an option already expired at e, of whether x(e) was
    beyond its exercise boundary, whose probability given x(k) is known."""
    k = float(np.floor(t + TINY))
    two = k > TINY and t - k > TINY
    if two:
        xk = m.mean(k, t) + np.sqrt(m.y(k)) * _U
        c, d, sd = m.step(k, t, t)
        xt = (c + d * xk)[:, None] + sd * _X
        w = _V[:, None] * _W
        xk = np.broadcast_to(xk[:, None], xt.shape)
    else:
        xt, w = (np.sqrt(m.y(t)) * _X)[None, :], _W[None, :]
        xk = xt
    total = np.zeros(xt.shape)
    expired: List[Swaption] = []
    for trade in trades:
        if isinstance(trade, Swap):
            total += trade.value(m, t, xt, k, xk)
        elif t < trade.expiry - TINY:
            total += trade.value(m, t, xt)
        else:
            expired.append(trade)
    if len({e.expiry for e in expired}) > 1:
        raise NotImplementedError("two exercise dates")
    cases = [(np.ones(xt.shape), total)]
    if expired:
        e = expired[0].expiry
        roots = {round(o.boundary(m), 10) for o in expired}
        if len(roots) > 1 or len({o.swap.side for o in expired}) > 1:
            raise NotImplementedError("two exercise boundaries")
        root, side = expired[0].boundary(m), expired[0].swap.side
        if k - e < TINY:
            p = (side * (xk - root) > 0).astype(float)
        else:
            # x(e) given x(k), both Gaussian under the measure of t.
            ve, vk = float(m.y(e)), float(m.y(k))
            cov = ve * float(np.exp(-m.a * (k - e)))
            mean = m.mean(e, t) + cov / vk * (xk - m.mean(k, t))
            p = ndtr(side * (mean - root) / np.sqrt(ve - cov**2 / vk))
        extra = sum(o.quantity * o.swap.value(m, t, xt, k, xk) for o in expired)
        cases = [(p, total + extra), (1.0 - p, total)]
    df = float(m.curve(t))
    up = sum(float((w * p * np.maximum(v, 0.0)).sum()) for p, v in cases)
    down = sum(float((w * p * np.minimum(v, 0.0)).sum()) for p, v in cases)
    return df * up, df * down


def integral(m: HullWhite, trades: Sequence[Trade], times) -> Tuple[np.ndarray, ...]:
    pairs = [exposure(m, trades, float(t)) for t in times]
    return tuple(np.array(z) for z in zip(*pairs))


def bermudan_exposure(
    m: HullWhite,
    swaps: Sequence[Swap],
    right: Swap,
    times,
    points: int = 1201,
    nodes: int = 301,
):
    """The same for `swaps` plus the right to enter, on any whole year from its
    start, what is left of the swap `right`. Backward induction on a grid gives
    the value and the exercise rule, forward induction the probability of still
    holding the right; one measure, that of the bond of the last payment.
    Returns the exposures and the value today of the right."""
    end = right.end
    whole = np.arange(1, int(round(end)))
    p0 = float(m.curve(end))
    z = np.linspace(-6.0, 6.0, nodes)
    wz = norm.pdf(z) * (z[1] - z[0])
    grid = {
        k: m.mean(k, end) + np.sqrt(m.y(k)) * np.linspace(-7.5, 7.5, points)
        for k in whole
    }

    def deflated(t, x, v):
        return v / m.bond(t, np.array([end]), x)[..., 0]

    tail = {
        k: replace(right, start=float(k), tenor=end - k)
        for k in whole
        if k >= right.start - TINY
    }
    held, exercise = {}, {}
    after = None
    for k in whole[::-1]:
        x = grid[k]
        if after is None:
            wait = np.zeros(x.size)
        else:
            c, d, sd = m.step(k, k + 1, end)
            to = (c + d * x)[:, None] + sd * z
            wait = np.interp(to, grid[k + 1], after) @ wz
        now = (
            deflated(k, x, tail[k].value(m, float(k), x))
            if k in tail
            else -np.inf + 0 * x
        )
        # Share of each cell on the exercise side, linear in the difference.
        gap = now - wait
        if k in tail:
            half = np.maximum(np.abs(np.gradient(gap)), 1e-300)
            exercise[k] = np.clip(0.5 + gap / half, 0.0, 1.0)
        else:
            exercise[k] = np.zeros(x.size)
        held[k], after = wait, np.maximum(now, wait)
    c, d, sd = m.step(0.0, 1.0, end)
    today = p0 * float(np.interp(c + sd * z, grid[1], after) @ wz)

    # Density of x(k) on the paths that still hold the right after date k.
    alive = {}
    for k in whole:
        x = grid[k]
        if k == 1:
            density = norm.pdf(x, m.mean(1, end), np.sqrt(m.y(1)))
        else:
            c, d, sd = m.step(k - 1, k, end)
            # Backward in x(k - 1): u = (x - c - d x') / sd.
            back = (x[:, None] - c - sd * z) / d
            density = np.interp(back, grid[k - 1], alive[k - 1], 0.0, 0.0) @ wz / d
        alive[k] = density * (1.0 - exercise[k])

    ee, ene = [], []
    for t in times:
        k = int(np.floor(t + TINY))
        if k == 0:
            xt = m.mean(t, end) + np.sqrt(m.y(t)) * z
            c, d, sd = m.step(t, 1.0, end)
            before = after_of(held, grid, tail, m, deflated, 1)
            future = np.interp((c + d * xt)[:, None] + sd * z, grid[1], before) @ wz
            total = future + sum(deflated(t, xt, s.value(m, t, xt)) for s in swaps)
            parts = [(wz, total)]
        else:
            if t > end - TINY:
                ee.append(0.0), ene.append(0.0)
                continue
            xk = grid[k]
            h = xk[1] - xk[0]
            whole_density = norm.pdf(xk, m.mean(k, end), np.sqrt(m.y(k)))
            if t - k < TINY:
                xt, x0 = xk, xk
                w_alive, w_gone = alive[k] * h, (whole_density - alive[k]) * h
                value = held[k]
            else:
                c, d, sd = m.step(k, t, end)
                xt = (c + d * xk)[:, None] + sd * z
                x0 = np.broadcast_to(xk[:, None], xt.shape)
                w_alive = alive[k][:, None] * h * wz
                w_gone = (whole_density - alive[k])[:, None] * h * wz
                if k + 1 in grid:
                    c, d, sd = m.step(t, k + 1, end)
                    u = m.mean(t, end) + np.sqrt(m.y(t)) * np.linspace(
                        -7.5, 7.5, points
                    )
                    f = (
                        np.interp(
                            (c + d * u)[:, None] + sd * z,
                            grid[k + 1],
                            after_of(held, grid, tail, m, deflated, k + 1),
                        )
                        @ wz
                    )
                    value = np.interp(xt, u, f)
                else:
                    value = np.zeros(xt.shape)
            others = sum(
                (deflated(t, xt, s.value(m, t, xt, k, x0)) for s in swaps),
                np.zeros(np.shape(xt)),
            )
            entered = deflated(t, xt, right.value(m, t, xt, k, x0))
            parts = [(w_alive, others + value), (w_gone, others + entered)]
        ee.append(p0 * sum(float((w * np.maximum(v, 0)).sum()) for w, v in parts))
        ene.append(p0 * sum(float((w * np.minimum(v, 0)).sum()) for w, v in parts))
    return np.array(ee), np.array(ene), today


def after_of(held, grid, tail, m, deflated, k):
    """Value of the right at date k before the decision, on the grid."""
    if k not in tail:
        return held[k]
    now = deflated(k, grid[k], tail[k].value(m, float(k), grid[k]))
    return np.maximum(now, held[k])


# ── Second method: simulation ────────────────────────────────────────────────


class Simulation:
    """Paths of x under the measure of the bond that matures at the end, so
    that the discount factor of a path to date t is P(0, end) / P(t, end)."""

    def __init__(
        self,
        m: HullWhite,
        trades: Sequence[Trade],
        times,
        paths: int = 2**16,
        seed: int = 1,
        extra: int = 0,
    ):
        self.m, self.trades = m, trades
        self.times = np.asarray(times, float)
        end = max(t.end for t in trades)
        n = self.times.size
        self.normals = ndtri(
            np.clip(qmc.Sobol(n + extra, seed=seed).random(paths), 1e-12, 1 - 1e-12)
        )
        x = np.zeros((paths, n))
        previous, s = np.zeros(paths), 0.0
        for i, t in enumerate(self.times):
            c, d, sd = m.step(s, t, end)
            previous = c + d * previous + sd * self.normals[:, i]
            x[:, i], s = previous, t
        self.x = x
        self.discount = np.stack(
            [
                float(m.curve(end)) / m.bond(t, np.array([end]), x[:, i])[:, 0]
                for i, t in enumerate(self.times)
            ],
            axis=1,
        )

    def at(self, t: float) -> np.ndarray:
        i = int(np.argmin(np.abs(self.times - t)))
        if abs(self.times[i] - t) > TINY:
            raise ValueError(f"{t} is not on the grid")
        return self.x[:, i]

    def values(self) -> np.ndarray:
        m, out = self.m, np.zeros(self.x.shape)
        for trade in self.trades:
            swap = trade if isinstance(trade, Swap) else trade.swap
            held = 1.0
            if not isinstance(trade, Swap):
                at = swap.value(m, trade.expiry, self.at(trade.expiry))
                held = trade.quantity * (at > 0)
            for i, t in enumerate(self.times):
                if swap is not trade and t < trade.expiry - TINY:
                    out[:, i] += trade.value(m, t, self.x[:, i])
                    continue
                k = float(np.floor(t + TINY))
                xk = self.at(k) if k > TINY else None
                out[:, i] += held * swap.value(m, t, self.x[:, i], k, xk)
        return out

    def coupons(self, swap: Swap, k: float) -> np.ndarray:
        before = self.at(k - 1) if k > 1 + TINY else None
        return swap.coupon(self.m, k, before) * np.ones(self.x.shape[0])

    def expected(self, exposure: np.ndarray, columns=None):
        d = self.discount if columns is None else self.discount[:, columns]
        return (
            (d * np.maximum(exposure, 0.0)).mean(0),
            (d * np.minimum(exposure, 0.0)).mean(0),
        )


def called(v, threshold_c: float, threshold_b: float):
    return np.maximum(v - threshold_c, 0.0) - np.maximum(-v - threshold_b, 0.0)


def collateralised(
    sim: Simulation,
    values: np.ndarray,
    today: float,
    report: Sequence[float],
    lag: float,
    threshold_c: float = 0.0,
    threshold_b: float = 0.0,
    minimum: float = 0.0,
    cashflows: str = "paid",
) -> np.ndarray:
    """V(t) - C(t - lag) on the dates `report`, C the balance after the call of
    t - lag; no transfer below the minimum. A payment that falls between the two dates is made when
    `cashflows` is "paid"; owed and added back when "withheld"; when
    "only_bank_pays", only what the counterparty owes is added back."""
    held = np.zeros(values.shape[0])
    due = called(np.full(values.shape[0], today), threshold_c, threshold_b)
    held = np.where(np.abs(due - held) >= minimum, due, held)
    out = []
    for t in report:
        s = t - lag
        if s > TINY:
            i = int(np.argmin(np.abs(sim.times - s)))
            assert abs(sim.times[i] - s) < 1e-7
            due = called(values[:, i], threshold_c, threshold_b)
            held = np.where(np.abs(due - held) >= minimum, due, held)
        j = int(np.argmin(np.abs(sim.times - t)))
        owed = np.zeros(values.shape[0])
        if cashflows != "paid":
            for k in range(int(np.floor(s + TINY)) + 1, int(np.floor(t + TINY)) + 1):
                flow = sum(sim.coupons(trade, float(k)) for trade in sim.trades)
                keep = cashflows == "withheld"
                owed += flow if keep else np.maximum(flow, 0.0)
        out.append(values[:, j] + owed - held)
    return np.stack(out, axis=1)


def wrong_way(
    sim: Simulation,
    values: np.ndarray,
    counterparty: Credit,
    own: Credit,
    b: float,
    lgd: float = 0.6,
    priced: bool = True,
) -> float:
    """CVA when the hazard rate is exp(a(t) + b V(t)) (Hull & White 2012), a(t)
    such that the credit default swap of each period keeps its market spread
    (period_weights). Not `priced`: such that the mean survival of the paths as
    drawn, under the measure of the last date, is the market's, the library's
    rule before issue #896."""
    paid = over_periods(sim.discount * np.maximum(values, 0.0))
    t = np.concatenate([[0.0], sim.times])
    target, si = counterparty.survival(t), own.survival(t)
    q, total = np.ones(values.shape[0]), 0.0
    for i in range(sim.times.size):
        shape = np.exp(b * (values[:, i] - values[:, i].mean()))
        dt = t[i + 1] - t[i]
        w, goal = 1.0, target[i + 1]
        if priced:
            w, goal = period_weights(sim, i, q), target[i + 1] / target[i]
        f = lambda la: float((w * q * np.exp(-np.exp(la) * shape * dt)).mean() - goal)
        after = q * np.exp(-np.exp(brentq(f, -30.0, 10.0)) * shape * dt)
        total += si[i] * float((paid[:, i] * (q - after)).mean())
        q = after
    return -lgd * total


def period_weights(sim: Simulation, i: int, alive: np.ndarray) -> np.ndarray:
    """What makes the mean of the survival over period i its market value when
    the period's credit default swap keeps its spread: protection is worth
    E[D (alive - after)] and premium E[D after], so their ratio is fixed by
    E[D after] / E[D alive]. A swap over several periods follows."""
    d = sim.discount[:, i]
    return d / (d * alive).mean()


def two_factor_values(
    m: TwoFactors, swaps: Sequence[Swap], times, paths: int = 2**16, seed: int = 1
) -> Tuple[np.ndarray, np.ndarray]:
    """Values of the swaps netted, and discount factors, path by path."""
    end = max(s.end for s in swaps)
    n = len(times)
    u = qmc.Sobol(2 * n, seed=seed).random(paths)
    z = ndtri(np.clip(u, 1e-12, 1 - 1e-12)).reshape(paths, n, 2)
    values, discount = np.zeros((paths, n)), np.zeros((paths, n))
    x, s, fixed = np.zeros((paths, 2)), 0.0, None
    for i, t in enumerate(times):
        c, d, root = m.step(s, t, end)
        x, s = c + d * x + z[:, i] @ root.T, t
        k = float(np.floor(t + TINY))
        for swap in swaps:
            if t < swap.end - TINY:
                values[:, i] += swap.value(m, t, x, k, fixed)
        discount[:, i] = float(m.curve(end)) / m.bond(t, np.array([end]), x)[:, 0]
        if t - k < TINY:
            fixed = x
    return values, discount


# ── Closed forms for one swap ────────────────────────────────────────────────


def bachelier(forward, strike, vol, expiry):
    sd = vol * np.sqrt(expiry)
    d = (forward - strike) / sd
    return (forward - strike) * ndtr(d) + sd * norm.pdf(d)


def black(forward, strike, vol, expiry):
    sd = vol * np.sqrt(expiry)
    d = np.log(forward / strike) / sd + sd / 2
    return forward * ndtr(d) - strike * ndtr(d - sd)


def swaption_strip(
    curve: Curve, swap: Swap, k: float, vol: float, lognormal: bool = False
) -> float:
    """The discounted expected exposure of a payer swap on its payment date k is
    the price of the option to enter what is left of it: no model of the curve,
    only the vol of that swap rate (Sorensen & Bollier 1994). `lognormal`: the
    rate is lognormal, with the same price at the money."""
    left = swap.end - k
    pay = k + np.arange(1, int(round(left)) + 1)
    f, annuity = par_rate(curve, k, left), float(curve(pay).sum())
    if lognormal:
        sd = 2 * ndtri(0.5 + 0.5 * vol * np.sqrt(k / (2 * np.pi)) / f)
        price = black(f, swap.rate, sd / np.sqrt(k), k)
    else:
        price = bachelier(f, swap.rate, vol, k)
    return swap.notional * annuity * float(price)


def stochastic_hazard(
    sim: Simulation,
    values: np.ndarray,
    counterparty: Credit,
    own: Credit,
    vol: float,
    correlation: float,
    reversion: float = 0.2,
    lgd: float = 0.6,
) -> float:
    """CVA when the hazard rate itself is random: lognormal around the market's,
    mean-reverting, its shocks correlated with those of the interest rate, the
    market's credit default swap of every period given back. The
    draws of the hazard are the simulation's `extra` columns."""
    n = sim.times.size
    t = np.concatenate([[0.0], sim.times])
    target, si = counterparty.survival(t), own.survival(t)
    q, y, total = np.ones(values.shape[0]), np.zeros(values.shape[0]), 0.0
    paid = over_periods(sim.discount * np.maximum(values, 0.0))
    for i in range(n):
        dt = t[i + 1] - t[i]
        z = (
            correlation * sim.normals[:, i]
            + np.sqrt(1 - correlation**2) * sim.normals[:, n + i]
        )
        d = np.exp(-reversion * dt)
        y = d * y + vol * np.sqrt((1 - d**2) / (2 * reversion)) * z
        shape = np.exp(y)
        w, goal = period_weights(sim, i, q), target[i + 1] / target[i]
        f = lambda la: float((w * q * np.exp(-np.exp(la) * shape * dt)).mean() - goal)
        after = q * np.exp(-np.exp(brentq(f, -30.0, 10.0)) * shape * dt)
        total += si[i] * float((paid[:, i] * (q - after)).mean())
        q = after
    return -lgd * total
