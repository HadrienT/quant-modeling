"""Issue #478: is the short-end misfit the eSSVI family, or our sequential constraints?
Per slice up to 0.5 y, against the market quotes (weighted rms, bp of implied vol):
  prod   : the production eSSVI fit (sequential, calendar bounds, forward smoothing)
  ssvi   : one SSVI slice fitted alone, Gatheral-Jacquier butterfly bounds only
  ssvi_u : one SSVI slice fitted alone, no bound at all (the family's best)
  svi    : raw 5-parameter SVI fitted alone, no bound"""

import math, os, sys
import numpy as np
from scipy.optimize import least_squares

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g


def ssvi_w(k, th, rho, psi):
    return 0.5 * (
        th
        + rho * psi * k
        + np.sqrt((psi * k + th * rho) ** 2 + th * th * (1 - rho * rho))
    )


def fit(k, iv, w, T, model):
    sw = np.sqrt(w)
    th0 = float(np.interp(0.0, k, iv)) ** 2 * T
    if model == "svi":
        f = lambda p: sw * (
            np.sqrt(
                np.maximum(
                    p[0]
                    + p[1] * (p[2] * (k - p[3]) + np.sqrt((k - p[3]) ** 2 + p[4] ** 2)),
                    1e-12,
                )
                / T
            )
            - iv
        )
        r = least_squares(
            f,
            [th0 * 0.5, 0.1, -0.7, 0.0, 0.1],
            bounds=([-1, 1e-6, -0.999, -1, 1e-4], [1, 10, 0.999, 1, 2]),
        )
        return r.fun / sw

    def unpack(p):
        th, rho, c = p
        if model == "ssvi":
            cap = min(4 / (1 + abs(rho)), 2 * math.sqrt(th / (1 + abs(rho))))
            return th, rho, c * cap
        return th, rho, c

    def f(p):
        th, rho, psi = unpack(p)
        return sw * (np.sqrt(ssvi_w(k, th, rho, psi) / T) - iv)

    best = None
    for rho0 in (-0.9, -0.6, -0.3):
        for c0 in (0.3, 0.6, 0.95) if model == "ssvi" else (0.05, 0.2, 0.5):
            hi = [1.0, 0.999, 0.9999 if model == "ssvi" else 20.0]
            r = least_squares(f, [th0, rho0, c0], bounds=([1e-8, -0.999, 1e-6], hi))
            if best is None or r.cost < best.cost:
                best = r
    th, rho, psi = unpack(best.x)
    return best.fun / sw, (th, rho, psi)


def stats(e, k, w):
    e = np.asarray(e) * 1e4
    tot = math.sqrt(np.sum(w * e * e) / np.sum(w))
    m = k <= -0.15
    wing = (
        math.sqrt(np.sum(w[m] * e[m] ** 2) / np.sum(w[m])) if m.any() else float("nan")
    )
    return tot, wing


m = g.market(100, 50)
print(
    "   T     n    prod(tot/wing)   ssvi GJ(tot/wing)   ssvi free(tot/wing)   svi free(tot/wing)   GJ psi cap hit"
)
for s in m.svi_slices:
    if not s.get("converged") or s["ttm"] > 0.5 or not s["quotes"]:
        continue
    T = s["ttm"]
    q = sorted(s["quotes"])
    k = np.array([x[0] for x in q])
    iv = np.array([x[1] for x in q])
    w = np.array([x[2] for x in q])
    prod = np.array([math.sqrt(g.svi_w(s, x) / T) for x in k]) - iv
    e1, (th, rho, psi) = fit(k, iv, w, T, "ssvi")
    cap = min(4 / (1 + abs(rho)), 2 * math.sqrt(th / (1 + abs(rho))))
    e2, p2 = fit(k, iv, w, T, "ssvi_u")
    e3 = fit(k, iv, w, T, "svi")
    row = [stats(x, k, w) for x in (prod, e1, e2, e3)]
    print(
        f"  {T:.4f} {len(k):4d}  "
        + "  ".join(f"{a:7.1f}/{b:7.1f}   " for a, b in row)
        + f"  {psi / cap:.2f}"
        + ("" if s["in_surface"] else "   (not a pillar)"),
        flush=True,
    )
