"""Simulated markets whose volatility moves and whose spot jumps (WP 25, M11).

Bates (1996): under the real measure P, in annual units and for the forward F,

    dF/F = sqrt(v) dW + (e^J - 1) dN - lambda m dt,   J ~ N(mu, delta^2)
    dv   = kappa (theta - v) dt + xi sqrt(v) dZ,      d<W, Z> = rho dt.

Options are priced under Q, where v reverts more slowly (kappa theta is the
same, Heston 1993) and jumps are larger and lower: an implied vol above the
realised one on average, as in the market. Each path carries the implied vol
of its own option, the only vol a hedger sees. F is a martingale under P: no
risk premium of the index is taught.

Prices by the COS method (Fang & Oosterlee 2008, eqs. 22-25 and 49), with the
characteristic function of Albrecher et al. (2007), free of branch cuts.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, fields

import numpy as np
import torch

from .paths import Paths
from .twin import DTYPE

YEAR = 252  # sessions


@dataclass(frozen=True)
class World:
    kappa: float
    theta: float
    xi: float
    rho: float
    jumps: float  # per year, the same under P and Q
    mu: float
    delta: float
    kappa_q: float
    mu_q: float
    delta_q: float

    def jump_mean(self, risk_neutral: bool = False) -> float:
        mu, delta = (self.mu_q, self.delta_q) if risk_neutral else (self.mu, self.delta)
        return math.exp(mu + 0.5 * delta * delta) - 1.0


@dataclass(frozen=True)
class VolPaths(Paths):
    """Forwards in units of the strike, and the implied vol of the option."""

    vols: torch.Tensor

    def __post_init__(self) -> None:
        super().__post_init__()
        if self.vols.shape != (self.spots.shape[0], self.spots.shape[1] - 1):
            raise ValueError("vols needs one column per hedging date")
        if not bool((torch.isfinite(self.vols) & (self.vols > 0)).all()):
            raise ValueError("vols must be positive and finite")

    def to(self, device: str) -> VolPaths:
        return VolPaths(
            self.times.to(device), self.spots.to(device), self.vols.to(device)
        )

    def take(self, rows: torch.Tensor) -> VolPaths:
        return VolPaths(
            self.times, self.spots[rows].to(DTYPE), self.vols[rows].to(DTYPE)
        )


def draw_world(rng: np.random.Generator) -> World:
    """Parameters spread around the estimates published on data that end before
    2010, the first year of the backtest: Bakshi, Cao & Chen (1997, table III),
    Eraker, Johannes & Polson (2003, table III), Broadie, Chernov & Johannes
    (2009, table 1)."""
    kappa = rng.uniform(1.5, 6.0)
    mu, delta = rng.uniform(-0.06, 0.0), rng.uniform(0.03, 0.08)
    return World(
        kappa=kappa,
        theta=rng.uniform(0.11, 0.24) ** 2,
        xi=rng.uniform(0.14, 0.60),
        rho=rng.uniform(-0.80, -0.45),
        jumps=rng.uniform(0.3, 1.5),
        mu=mu,
        delta=delta,
        kappa_q=kappa * rng.uniform(0.5, 1.0),
        mu_q=mu - rng.uniform(0.0, 0.05),
        delta_q=delta * rng.uniform(1.0, 1.4),
    )


def _exponents(w: World, u: np.ndarray, tau: np.ndarray):
    """A and B of log E^Q[exp(iu log F_tau/F_0)] = A + B v; (tau, u)."""
    u, t = u[None, :], tau[:, None]
    theta_q = w.kappa * w.theta / w.kappa_q
    beta = w.kappa_q - 1j * w.rho * w.xi * u
    d = np.sqrt(beta * beta + w.xi**2 * (1j * u + u * u))
    g = (beta - d) / (beta + d)
    decay = np.exp(-d * t)
    b = (beta - d) / w.xi**2 * (1 - decay) / (1 - g * decay)
    a = (beta - d) * t - 2.0 * np.log((1 - g * decay) / (1 - g))
    a = w.kappa_q * theta_q / w.xi**2 * a
    jump = np.exp(1j * u * w.mu_q - 0.5 * w.delta_q**2 * u * u) - 1.0
    return a + w.jumps * t * (jump - 1j * u * w.jump_mean(True)), b


def expected_variance(w: World, v: np.ndarray, tau: np.ndarray) -> np.ndarray:
    """Mean variance per year of log F over tau under Q, jumps included."""
    theta_q = w.kappa * w.theta / w.kappa_q
    share = -np.expm1(-w.kappa_q * tau) / (w.kappa_q * tau)
    return theta_q + (v - theta_q) * share + w.jumps * (w.mu_q**2 + w.delta_q**2)


def put_prices(
    w: World, v: np.ndarray, tau: np.ndarray, k: np.ndarray, terms: int = 512
) -> np.ndarray:
    """Puts E[(e^k - F)^+] with F_0 = 1, on (tau, v, k); k is (tau, v, strikes)."""
    variance = expected_variance(w, v[None, :], tau[:, None]) * tau[:, None]
    fourth = w.jumps * tau * (w.mu_q**4 + 6 * (w.mu_q * w.delta_q) ** 2)
    fourth = fourth + 3 * w.jumps * tau * w.delta_q**4
    half = 12.0 * np.sqrt(variance.max(1) + np.sqrt(fourth))  # one range per tau
    out = np.empty(k.shape)
    n = np.arange(terms)
    for i, t in enumerate(tau):
        a, b = -half[i], half[i]
        u = n * np.pi / (b - a)
        big_a, big_b = _exponents(w, u, np.array([t]))
        phi = np.exp(big_a + big_b * v[:, None] - 1j * u * a).real  # (v, terms)
        phi[:, 0] *= 0.5
        top = np.clip(k[i], a, b)[..., None]  # (v, strikes, 1)
        angle = u * (top - a)
        cos, sin = np.cos(angle), np.sin(angle)
        chi = (cos * np.exp(top) + u * sin * np.exp(top) - math.exp(a)) / (1 + u * u)
        psi = np.where(n == 0, top - a, sin / np.where(n == 0, 1.0, u))
        value = np.exp(k[i])[..., None] * psi - chi
        out[i] = 2.0 / (b - a) * np.einsum("vn,vkn->vk", phi, value)
    return out


def _black_put(k: np.ndarray, s: np.ndarray) -> np.ndarray:
    k, s = torch.as_tensor(k), torch.as_tensor(s)
    d2 = -k / s - 0.5 * s
    cdf = torch.special.ndtr
    return (torch.exp(k) * cdf(-d2) - cdf(-d2 - s)).numpy()


def implied_deviation(puts: np.ndarray, k: np.ndarray) -> np.ndarray:
    """sigma sqrt(tau) of these puts, by bisection on the logarithm."""
    low, high = np.full(k.shape, math.log(1e-4)), np.full(k.shape, math.log(3.0))
    for _ in range(40):
        middle = 0.5 * (low + high)
        above = _black_put(k, np.exp(middle)) > puts
        low, high = np.where(above, low, middle), np.where(above, middle, high)
    return np.exp(0.5 * (low + high))


@dataclass(frozen=True)
class Surface:
    """Implied vols of one world on a grid of (sessions left, root of v, z),
    z = log(K / F) over the deviation expected under Q."""

    world: World
    root_v: np.ndarray
    z: np.ndarray
    vols: np.ndarray

    def __call__(self, left: np.ndarray, v: np.ndarray, k: np.ndarray) -> np.ndarray:
        """`left` is a vector of sessions (>= 1), `v` and `k` (paths, left)."""
        root = np.clip(np.sqrt(v), self.root_v[0], self.root_v[-1])
        tau = left / YEAR
        z = k / np.sqrt(expected_variance(self.world, root**2, tau) * tau)
        i, p = _place(root, self.root_v)
        j, q = _place(np.clip(z, self.z[0], self.z[-1]), self.z)
        t = np.broadcast_to(left - 1, v.shape)
        g = self.vols
        low = (1 - q) * g[t, i, j] + q * g[t, i, j + 1]
        high = (1 - q) * g[t, i + 1, j] + q * g[t, i + 1, j + 1]
        return (1 - p) * low + p * high


def _place(x: np.ndarray, grid: np.ndarray):
    step = (grid[-1] - grid[0]) / (len(grid) - 1)
    i = np.minimum(((x - grid[0]) / step).astype(int), len(grid) - 2)
    return i, (x - grid[i]) / step


def surface(w: World, sessions: int) -> Surface:
    root_v, z = np.linspace(0.03, 0.90, 30), np.linspace(-3.5, 3.5, 29)
    tau = np.arange(1, sessions + 1) / YEAR
    variance = expected_variance(w, root_v[None] ** 2, tau[:, None])
    k = z * np.sqrt(variance * tau[:, None])[..., None]
    puts = put_prices(w, root_v**2, tau, k)
    # An out-of-the-money option below the accuracy of the method has no vol
    # of its own: it takes the one of the nearest strike that has.
    time_value = np.where(k > 0, puts - np.expm1(k), puts)
    good = time_value > 1e-9
    vols = implied_deviation(puts, k) / np.sqrt(tau)[:, None, None]
    centre = len(z) // 2
    for j in range(centre + 1, len(z)):
        vols[..., j] = np.where(good[..., j], vols[..., j], vols[..., j - 1])
    for j in range(centre - 1, -1, -1):
        vols[..., j] = np.where(good[..., j], vols[..., j], vols[..., j + 1])
    return Surface(w, root_v, z, vols)


def simulate(
    w: World,
    smile: Surface,
    paths: int,
    sessions: int,
    rng: np.random.Generator,
    spread: float = 1.0,
    substeps: int = 4,
) -> tuple[np.ndarray, np.ndarray]:
    """Forwards over strike (paths, sessions + 1) and vols (paths, sessions).

    The variance starts from its stationary gamma law, multiplied for one path
    in four by up to 8: options are also sold in a crisis. log(F_0 / K) is
    uniform within `spread` deviations. Full truncation Euler (Lord et al. 2010).
    """
    shape = max(2 * w.kappa * w.theta / w.xi**2, 0.5)
    v = rng.gamma(shape, w.theta / shape, paths)
    stressed = rng.random(paths) < 0.25
    v = np.where(stressed, v * np.exp(rng.uniform(0, math.log(8), paths)), v)
    v = np.clip(v, 0.05**2, 0.80**2)
    tau = sessions / YEAR
    size = np.sqrt(expected_variance(w, v, tau) * tau)
    x = rng.uniform(-spread, spread, paths) * size
    dt = 1.0 / (YEAR * substeps)
    logs, variances = [x], [np.maximum(v, 0.0)]
    for _ in range(sessions):
        for _ in range(substeps):
            z, e = rng.standard_normal((2, paths))
            root = np.sqrt(np.maximum(v, 0.0) * dt)
            n = rng.poisson(w.jumps * dt, paths)
            jump = w.mu * n + w.delta * np.sqrt(n) * rng.standard_normal(paths)
            x = x - 0.5 * root**2 + root * z + jump - w.jumps * w.jump_mean() * dt
            shock = w.rho * z + math.sqrt(1 - w.rho**2) * e
            v = v + w.kappa * (w.theta - np.maximum(v, 0.0)) * dt + w.xi * root * shock
        logs.append(x)
        variances.append(np.maximum(v, 0.0))
    x, v = np.stack(logs, 1), np.stack(variances, 1)
    left = np.arange(sessions, 0, -1)
    return np.exp(x), smile(left, v[:, :-1], -x[:, :-1])


def _one(task) -> tuple[np.ndarray, np.ndarray]:
    seed, number, paths, sessions, spread = task
    rng = np.random.default_rng([seed, number])
    w = draw_world(rng)
    f, vols = simulate(w, surface(w, sessions), paths, sessions, rng, spread)
    return f.astype(np.float32), vols.astype(np.float32)


def bank(
    seed: int,
    worlds: int,
    paths: int,
    sessions: int = 63,
    spread: float = 1.0,
    workers: int = 1,
) -> tuple[torch.Tensor, torch.Tensor]:
    """`paths` paths in each of `worlds` worlds, world after world, in single
    precision; the same whatever the number of workers."""
    tasks = [(seed, i, paths, sessions, spread) for i in range(worlds)]
    if workers == 1:
        parts = [_one(task) for task in tasks]
    else:
        from concurrent.futures import ProcessPoolExecutor
        from multiprocessing import get_context

        with ProcessPoolExecutor(workers, get_context("spawn")) as pool:
            parts = list(pool.map(_one, tasks, chunksize=4))
    f, vols = (torch.from_numpy(np.concatenate(p)) for p in zip(*parts))
    return f, vols


def parameters(seed: int, worlds: int) -> np.ndarray:
    """One row per world of `bank`, in the order of the fields of `World`."""
    drawn = [draw_world(np.random.default_rng([seed, i])) for i in range(worlds)]
    return np.array([[getattr(w, f.name) for f in fields(World)] for w in drawn])
