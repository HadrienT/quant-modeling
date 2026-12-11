"""Method A: Gatheral-Jacquier 2014 §5 -- raw SVI per slice, fitted in maturity order with
penalties against calendar crossing (w_i >= w_{i-1}) and butterfly arbitrage (g >= 0);
between slices their Lemma 5.1 price interpolation, alpha from sqrt(theta) linear in T."""

import os
import sys
import time

import numpy as np
from scipy.optimize import least_squares

sys.path.insert(0, os.path.dirname(__file__))
import surf478 as h  # noqa: E402

KG = np.linspace(-1.5, 1.0, 201)  # where arbitrage is penalized
PEN = float(os.environ.get("PEN", "30"))


def svi(p, k):
    a, b, rho, m, sig = p
    d = k - m
    return a + b * (rho * d + np.sqrt(d * d + sig * sig))


def g_fun(p, k):
    a, b, rho, m, sig = p
    d = k - m
    r = np.sqrt(d * d + sig * sig)
    w = a + b * (rho * d + r)
    w1 = b * (rho + d / r)
    w2 = b * sig * sig / r**3
    return (1 - k * w1 / (2 * w)) ** 2 - w1 * w1 / 4 * (1 / w + 0.25) + w2 / 2


def fit_slice(s, prev, starts):
    k, iv, wt, T = s["k"], s["iv"], s["w"], s["T"]
    sw = np.sqrt(wt / wt.sum())
    wprev = svi(prev, KG) if prev is not None else np.zeros_like(KG)
    scale = max(float(np.interp(0.0, k, iv)) ** 2 * T, 1e-5)

    def res(p):
        w = np.maximum(svi(p, k), 1e-10)
        fit = sw * (np.sqrt(w / T) - iv) * 100  # vol points
        wg = svi(p, KG)
        cal = PEN * np.maximum(wprev - wg, 0.0) / scale
        but = (
            PEN * np.maximum(-g_fun(p, KG), 0.0)
            if np.all(wg > 0)
            else np.full_like(KG, PEN)
        )
        neg = PEN * np.maximum(-wg, 0.0) / scale
        return np.concatenate([fit, cal, but, neg])

    lo = [-1.0, 1e-5, -0.999, -1.0, 1e-4]
    hi = [1.0, 5.0, 0.999, 1.0, 2.0]
    best = None
    for p0 in starts:
        p0 = np.clip(p0, np.array(lo) + 1e-6, np.array(hi) - 1e-6)
        r = least_squares(res, p0, bounds=(lo, hi), max_nfev=4000)
        if best is None or r.cost < best.cost:
            best = r
    return best.x


def spaced(slices, gap):
    out = []
    for s in slices:
        if not out or s["T"] >= out[-1]["T"] * (1 + gap) or s is slices[-1]:
            out.append(s)
    return out


def build(D, gap):
    use = spaced(D.slices, gap) if gap > 0 else list(D.slices)
    params, prev = [], None
    for s in use:
        T = s["T"]
        atm = float(np.interp(0.0, s["k"], s["iv"])) ** 2 * T
        starts = [
            [s["svi"][x] for x in ("a", "b", "rho", "m", "sigma")],
            [0.5 * atm, 0.1, -0.7, 0.0, 0.1],
            [0.2 * atm, 0.05, -0.9, 0.05, 0.05],
        ]
        if prev is not None:
            starts.append(list(prev))
        p = fit_slice(s, prev, starts)
        params.append(p)
        prev = p
    Ts = np.array([s["T"] for s in use])
    W = np.array([np.maximum(svi(p, h.X), 1e-12) for p in params])
    C = np.array([h.black_c(h.X, w) for w in W])
    th = np.array([max(float(svi(p, np.array([0.0]))[0]), 1e-10) for p in params])
    # arbitrage left after the fit, on the evaluation grid
    cal = sum(int(np.sum(W[i] < W[i - 1] - 1e-9)) for i in range(1, len(W)))
    but = sum(
        int(np.sum(g_fun(p, h.X[(h.X > -1.5) & (h.X < 1.0)]) < -1e-9)) for p in params
    )
    c = np.empty((len(D.T_dense), len(h.X)))
    intrinsic = np.maximum(1 - np.exp(h.X), 0)
    for j, T in enumerate(D.T_dense):
        if T >= Ts[-1]:
            c[j] = h.black_c(h.X, W[-1] * T / Ts[-1])
            continue
        i = int(np.searchsorted(Ts, T))
        if i == 0:
            c1, t1, th1 = intrinsic, 0.0, 0.0
        else:
            c1, t1, th1 = C[i - 1], Ts[i - 1], th[i - 1]
        c2, t2, th2 = C[i], Ts[i], th[i]
        th2 = max(th2, th1 + 1e-12)
        tht = th1 + (th2 - th1) * (T - t1) / (t2 - t1)
        a = (np.sqrt(th2) - np.sqrt(tht)) / (np.sqrt(th2) - np.sqrt(th1))
        c[j] = a * c1 + (1 - a) * c2
    return c, len(use), cal, but


if __name__ == "__main__":
    D = h.Data()
    for gap in [float(x) for x in os.environ.get("GAPS", "0,0.25").split(",")]:
        t = time.perf_counter()
        c, n, cal, but = build(D, gap)
        h.report(
            f"A. GJ raw SVI + calendar penalty, {n} slices (gap {gap:.0%}); "
            f"left: {cal} calendar, {but} butterfly points",
            D,
            c,
            time.perf_counter() - t,
        )
