"""Issue #917: where Andreasen-Huge's gamma spike comes from, on markets whose local vol is known.

No database, no quantmodeling: numpy and scipy only. Spot 1, no rate, no dividend. Quotes are exact
(or with NOISE bp of noise) prices of a flat vol, two Heston and one Bates model. Each surface is
fitted on every other quote of every other expiry, then judged through its local vol:
  - gamma of the at-the-money six-month call by central differences of delta, for six bumps, with the
    local vol fixed in absolute strike; without a spike it does not depend on the bump;
  - implied vol errors against the exact prices, on the strikes and on the expiries left out.
"one step" is the published surface (one implicit step per expiry), "n steps" cuts the first interval,
"converged" is m_ah_direct.py: Crank-Nicolson, the fitted levels being the local vol."""

import math
import os
from multiprocessing import Pool

import numpy as np
from scipy.linalg import solve_banded
from scipy.optimize import least_squares
from scipy.special import ndtr
from scipy.stats import norm

DX = 0.0025
X = np.arange(-800, 481) * DX
PAYOFF = np.maximum(1 - np.exp(X), 0.0)
EXPIRIES = [0.02, 0.04, 0.06, 0.08, 0.115, 0.15, 0.25, 0.35, 0.5, 0.75, 1.0, 1.5, 2.0]
T_DENSE = np.unique(
    np.round(
        np.r_[np.linspace(math.sqrt(0.0008), math.sqrt(2.0), 260) ** 2, EXPIRIES], 10
    )
)
BUMPS = (0.0025, 0.005, 0.01, 0.02, 0.04, 0.08)
FLAT = 0.45
# kappa, theta, xi, rho, v0, jump intensity, mean and sd of the log jump
MARKETS = {
    "flat 45%": None,
    "Heston 45%": (3.0, 0.2, 0.9, -0.4, 0.2, 0.0, 0.0, 0.0),
    "Heston 16%": (4.0, 0.04, 0.7, -0.7, 0.0256, 0.0, 0.0, 0.0),
    "Bates 16%": (4.0, 0.03, 0.6, -0.7, 0.0196, 0.6, -0.08, 0.09),
}
# name, steps in the first interval, steps in the others, lam_x; 0 steps: converged
METHODS = [
    ("one step, lam_x=0.5", 1, 1, 0.5),
    ("one step, lam_x=1", 1, 1, 1.0),
    ("4 steps, lam_x=0.5", 4, 1, 0.5),
    ("16 steps, lam_x=0.5", 16, 1, 0.5),
    ("converged, lam_x=0.5", 0, 0, 0.5),
    ("converged, lam_x=0.1", 0, 0, 0.1),
    ("converged, lam_x=0", 0, 0, 0.0),
]
NODES, WEIGHTS = np.polynomial.legendre.leggauss(3000)


def black(x, w):
    s = np.sqrt(np.maximum(w, 1e-14))
    d = -x / s + s / 2
    return ndtr(d) - np.exp(x) * ndtr(d - s)


def implied(x, c, T):
    lo, hi = np.full_like(c, 1e-4), np.full_like(c, 5.0)
    for _ in range(60):
        mid = 0.5 * (lo + hi)
        above = black(x, mid * mid * T) > c
        hi, lo = np.where(above, mid, hi), np.where(above, lo, mid)
    return 0.5 * (lo + hi)


def exact(x, T, p):
    """Calls on a forward of 1 by Lewis's integral."""
    if p is None:
        return black(x, FLAT**2 * T)
    kappa, theta, xi, rho, v0, lam, mj, sj = p
    top = min(4000.0, 35 / math.sqrt(T * min(theta, v0)))
    u, w = 0.5 * top * (NODES + 1), 0.5 * top * WEIGHTS
    z = 1j * (u - 0.5j)
    d = np.sqrt((rho * xi * z - kappa) ** 2 + xi * xi * (z - z * z))
    b = kappa - rho * xi * z
    g, e = (b - d) / (b + d), np.exp(-d * T)
    C = kappa * theta / xi**2 * ((b - d) * T - 2 * np.log((1 - g * e) / (1 - g)))
    D = (b - d) / xi**2 * (1 - e) / (1 - g * e)
    jump = np.exp(z * mj + 0.5 * sj * sj * z * z) - 1
    jump = lam * T * (jump - z * (math.exp(mj + 0.5 * sj * sj) - 1))
    f = np.exp(C + D * v0 + jump) / (u * u + 0.25)
    c = 1 - np.exp(x / 2) / math.pi * ((np.exp(-1j * np.outer(x, u)) * f).real @ w)
    return np.maximum(c, np.maximum(1 - np.exp(x), 0.0))


def implicit(c, dt, vol, left=PAYOFF[0], right=PAYOFF[-1]):
    z = 0.5 * dt * vol * vol
    lo, up = z * (1 / DX**2 + 1 / (2 * DX)), z * (1 / DX**2 - 1 / (2 * DX))
    ab = np.zeros((3, len(X)))
    ab[1] = 1 + 2 * z / DX**2
    ab[0, 1:], ab[2, :-1] = -up[:-1], -lo[1:]
    ab[1, 0] = ab[1, -1] = 1.0
    ab[0, 1] = ab[2, -2] = 0.0
    rhs = c.copy()
    rhs[0], rhs[-1] = left, right
    return solve_banded((1, 1), ab, rhs, check_finite=False)


def generator(c):
    a = np.zeros_like(c)
    a[1:-1] = (c[2:] - 2 * c[1:-1] + c[:-2]) / DX**2 - (c[2:] - c[:-2]) / (2 * DX)
    return a


def march(c, dt, vol, n, first):
    if n:
        for _ in range(n):
            c = implicit(c, dt / n, vol)
        return c
    times = np.linspace(0, 1, 31) ** 2 if first else np.linspace(0, 1, 9)
    for i, d in enumerate(np.diff(times * dt)):
        if first and i < 4:
            c = implicit(implicit(c, d / 2, vol), d / 2, vol)
        else:
            c = implicit(c + 0.25 * d * vol * vol * generator(c), d / 2, vol)
    return c


def fit(quotes, n_first, n_next, lam_x):
    c0, t0, prices, levels = PAYOFF.copy(), 0.0, [], []
    for i, (T, k, v, _) in enumerate(quotes):
        k, v, n = k[::2], v[::2], n_first if i == 0 else n_next
        nodes = np.quantile(k, np.linspace(0, 1, min(12, max(3, len(k) // 5))))
        target, sd = black(k, v * v * T), v * math.sqrt(T)
        vega = np.maximum(norm.pdf(-k / sd + sd / 2) * math.sqrt(T), 1e-6)
        weight = vega / np.sqrt(np.sum(vega**2))

        def res(p):
            c = march(c0, T - t0, np.interp(X, nodes, np.exp(p)), n, i == 0)
            r = weight * (np.interp(k, X, c) - target) / vega * 100
            return np.concatenate([r, lam_x * np.diff(p, 2)])

        start = np.full(len(nodes), math.log(np.interp(0.0, k, v)))
        bounds = (math.log(0.01), math.log(5.0))
        r = least_squares(res, start, bounds=bounds, max_nfev=60)
        vol = np.interp(X, nodes, np.exp(r.x))
        c0, t0 = march(c0, T - t0, vol, n, i == 0), T
        prices.append(c0)
        levels.append(vol)
    return prices, levels


def surface(quotes, prices, levels, n_first, n_next):
    Ts, out = [q[0] for q in quotes], []
    for t in T_DENSE:
        i = int(np.searchsorted(Ts, t - 1e-12))
        c0, t0 = (PAYOFF, 0.0) if i == 0 else (prices[i - 1], Ts[i - 1])
        out.append(march(c0, t - t0, levels[i], n_next if i else n_first, i == 0))
    return np.array(out)


def dupire(c):
    """Local vol of a price surface. The first column, a difference across the payoff's kink, is
    dropped: the second one holds down to t = 0."""
    lv = []
    for j in range(1, len(T_DENSE)):
        g = generator(0.5 * (c[j] + c[j - 1]))
        ct = (c[j] - c[j - 1]) / (T_DENSE[j] - T_DENSE[j - 1])
        ok = (g > 1e-5) & (ct > 0)
        lv.append(np.clip(np.interp(X, X[ok], np.sqrt(2 * ct[ok] / g[ok])), 0.03, 2.5))
    return 0.5 * (T_DENSE[1:] + T_DENSE[:-1]), np.array(lv)


def vol_at(times, lv, t):
    j = int(np.searchsorted(times, t))
    if j == 0 or j == len(times):
        return lv[min(j, len(times) - 1)]
    a = (t - times[j - 1]) / (times[j] - times[j - 1])
    return (1 - a) * lv[j - 1] + a * lv[j]


def reprice(times, lv):
    out, c, t = {}, PAYOFF.copy(), 0.0
    for T in EXPIRIES:
        s = np.linspace(0, 1, 301) ** 2 if t == 0 else np.linspace(0, 1, 61)
        grid = t + (T - t) * s
        for a, b in zip(grid[:-1], grid[1:]):
            c = implicit(c, b - a, vol_at(times, lv, 0.5 * (a + b)))
        out[T], t = c, T
    return out


def gammas(times, lv, maturity=0.5):
    """One backward solve gives the call at every spot, the local vol being fixed in strike."""
    v = np.maximum(np.exp(X) - 1, 0.0)
    grid = maturity * np.linspace(0, 1, 701) ** 2
    for a, b in list(zip(grid[:-1], grid[1:]))[::-1]:
        v = implicit(v, b - a, vol_at(times, lv, 0.5 * (a + b)), 0.0, v[-1])
    delta = np.gradient(v, DX) / np.exp(X)
    at = lambda s: np.interp(math.log(s), X, delta)
    return [float(at(1 + b) - at(1 - b)) / (2 * b) for b in BUMPS]


def run(name):
    p, rng = MARKETS[name], np.random.default_rng(1)
    noise, quotes = float(os.environ.get("NOISE", "0")) / 1e4, []
    for T in EXPIRIES:
        s = (FLAT if p is None else math.sqrt(p[1])) * math.sqrt(T)
        k = np.linspace(max(-3.2 * s, -0.9), min(2.2 * s, 0.5), 101)
        v = implied(k, exact(k, T, p), T)
        quotes.append((T, k, v + noise * rng.standard_normal(len(k)), v))
    lines = []

    def report(label, times, lv):
        G, c = gammas(times, lv), reprice(times, lv)
        err = [
            1e4 * (implied(k, np.interp(k, X, c[T]), T) - v) for T, k, _, v in quotes
        ]
        rms = lambda e: math.sqrt(np.mean(np.concatenate(e) ** 2))
        near = [
            np.interp(math.log(z), X, vol_at(times, lv, 0.008))
            for z in (0.985, 1, 1.015)
        ]
        lines.append(
            f"{name:10s} {label:21s} "
            + " ".join(f"{g:6.2f}" for g in G)
            + f"  {G[0] / G[4]:9.2f}   {rms([e[1::2] for e in err[::2]]):7.1f} {rms(err[1::2]):7.1f}   "
            + " / ".join(f"{z:.3f}" for z in near)
        )

    report("exact", *dupire(np.array([exact(X, t, p) for t in T_DENSE])))
    fitted = quotes[::2]
    for label, n_first, n_next, lam_x in METHODS:
        prices, levels = fit(fitted, n_first, n_next, lam_x)
        if n_first:
            local_vol = dupire(surface(fitted, prices, levels, n_first, n_next))
        else:  # the levels are the local vol, constant in time inside each interval
            ends = np.array([q[0] for q in fitted])
            times = np.column_stack([np.r_[0.0, ends[:-1]] + 1e-6, ends - 1e-6]).ravel()
            local_vol = times, np.repeat(np.array(levels), 2, axis=0)
        report(label, *local_vol)
    return "\n".join(lines)


if __name__ == "__main__":
    print("gamma for a bump of " + ", ".join(f"{100 * b:g} %" for b in BUMPS))
    print(
        "then gamma(0.25 %) / gamma(4 %); errors in bp of vol, strikes / expiries left out;"
    )
    print("local vol at 3 days, at 98.5 / 100 / 101.5 % of the spot")
    with Pool(4) as pool:
        for text in pool.imap(run, MARKETS):
            print(text, flush=True)
