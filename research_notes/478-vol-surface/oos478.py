"""Issue #478: Andreasen-Huge variants out of sample, over tickers and dates. CPU only.

Fit on the even-indexed quotes of the expiries spaced by 25 %; evaluate the local vol (Dupire ->
PDE) on three sets: the fitted quotes, the other half of their strikes (strike out of sample) and
every quote of the expiries not fitted (expiry out of sample). Production eSSVI, fitted on
everything, is evaluated on the same sets (in sample for it: a conservative comparison).

AH variants: theta_i(x) piecewise constant or piecewise linear between nodes (the paper's
numerical example is linear), optionally regularized: lam_x on the second difference of the log
levels across nodes, lam_t on their distance to the previous expiry's function at the same nodes.
"""

import math
import os
import sys
import time
from datetime import date

import numpy as np
from scipy.optimize import least_squares
from scipy.stats import norm

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g  # noqa: E402
import surf478 as h  # noqa: E402
from m_ah import INTR, step  # noqa: E402

X = h.X
GAP = 0.25
NODES = int(os.environ.get("NODES", "12"))


def spaced(slices, gap):
    out = []
    for s in slices:
        if not out or s["T"] >= out[-1]["T"] * (1 + gap) or s is slices[-1]:
            out.append(s)
    return out


def ah_build(D, fitted, linear, lam_x, lam_t, tc=False):
    c_prev, t_prev = INTR.copy(), 0.0
    Cs, thetas, Ts = [], [], []
    prev_fun = None
    for s in fitted:
        tr = s["train"]
        k, iv, wt, T = s["k"][tr], s["iv"][tr], s["w"][tr], s["T"]
        dt = T - t_prev
        nodes = np.unique(
            np.round(
                np.quantile(k, np.linspace(0, 1, min(NODES, max(3, len(k) // 5)))), 4
            )
        )
        target = h.black_c(k, iv * iv * T)
        sw = np.sqrt(wt / wt.sum())
        d1 = (-k + 0.5 * iv * iv * T) / (iv * np.sqrt(T))
        vega = np.maximum(norm.pdf(d1) * np.sqrt(T), 1e-6)
        edges = 0.5 * (nodes[1:] + nodes[:-1])

        def fun(p, nodes=nodes, edges=edges):
            lv = np.exp(p)
            return np.interp(X, nodes, lv) if linear else lv[np.searchsorted(edges, X)]

        anchor = np.log(prev_fun(nodes)) if prev_fun is not None else None

        def res(
            p,
            c_prev=c_prev,
            dt=dt,
            target=target,
            sw=sw,
            vega=vega,
            k=k,
            anchor=anchor,
            fun=fun,
        ):
            c = step(c_prev, dt, fun(p))
            r = [sw * (np.interp(k, X, c) - target) / vega * 100]
            if lam_x > 0 and len(p) > 2:
                r.append(lam_x * np.diff(p, 2))
            if lam_t > 0 and anchor is not None:
                r.append(lam_t * (p - anchor) / math.sqrt(len(p)))
            return np.concatenate(r)

        atm = float(np.interp(0.0, k, iv))
        p0 = (
            np.full(len(nodes), np.log(max(atm, 0.05)))
            if anchor is None
            else anchor.copy()
        )
        r = least_squares(res, p0, bounds=(np.log(0.01), np.log(5.0)), max_nfev=3000)
        th = fun(r.x)
        prev_fun = lambda q, th=th: np.interp(q, X, th)
        c = step(c_prev, dt, th)
        Cs.append(c)
        thetas.append(th)
        Ts.append(T)
        c_prev, t_prev = c, T
    if tc:
        import m_ah_tc

        return m_ah_tc.dense(D, Ts, Cs, thetas)
    Ts = np.array(Ts)
    out = np.empty((len(D.T_dense), len(X)))
    for j, T in enumerate(D.T_dense):
        i = int(np.searchsorted(Ts, T))
        if i >= len(Ts):
            out[j] = step(Cs[-1], T - Ts[-1], thetas[-1])
        elif abs(T - Ts[i]) < 1e-12:
            out[j] = Cs[i]
        else:
            c0, t0 = (INTR, 0.0) if i == 0 else (Cs[i - 1], Ts[i - 1])
            out[j] = step(c0, T - t0, thetas[i])
    return out


def wrms(pairs):
    num = sum(float(np.sum(w * e * e)) for w, e in pairs)
    den = sum(float(np.sum(w)) for w, _ in pairs)
    return math.sqrt(num / den) if den > 0 else float("nan")


def evaluate(D, c, fitted_ids, grid=None):
    grid = grid or h.dupire_grid(D, c)
    errs = h.lv_fit(D, grid)
    sets = {"fit": [], "strike_oos": [], "expiry_oos": [], "short_expiry_oos": []}
    for s, e in errs:
        if id(s) in fitted_ids:
            sets["fit"].append((s["w"][s["train"]], e[s["train"]]))
            sets["strike_oos"].append((s["w"][~s["train"]], e[~s["train"]]))
        elif s["T"] >= 0.01:
            sets["expiry_oos"].append((s["w"], e))
            if s["T"] < 0.25:
                sets["short_expiry_oos"].append((s["w"], e))
    st = grid[3]
    return {k: wrms(v) for k, v in sets.items()}, st["bad"], st["rough"]


METHODS = [
    ("prod eSSVI", None),
    ("AH const", (False, 0.0, 0.0)),
    ("AH linear", (True, 0.0, 0.0)),
    ("AH lin+reg light", (True, 0.3, 0.3)),
    ("AH lin+reg strong", (True, 1.0, 1.0)),
    ("AH lin+time change", (True, 0.0, 0.0, True)),
    ("AH lin lam_x=0.5", (True, 0.5, 0.0)),
    ("AH lin lam_x=1", (True, 1.0, 0.0)),
    ("direct lam_x=0.5", 0.5),  # m_ah_direct.py, issue #917
    ("direct lam_x=0.3", 0.3),
    ("direct lam_x=0.2", 0.2),
    ("direct lam_x=0.1", 0.1),
    ("direct lam_x=0", 0.0),
]
if os.environ.get("ONLY"):
    METHODS = [m for m in METHODS if m[0] in os.environ["ONLY"].split(",")]


def run_case(ticker, day):
    g.TICKER, g.DAY = ticker, date.fromisoformat(day)
    D = h.Data()
    for i, s in enumerate(D.slices):
        s["train"] = (np.arange(len(s["k"])) % 2) == 0
    fitted = spaced(D.slices, GAP)
    ids = {id(s) for s in fitted}
    rows = []
    for name, cfg in METHODS:
        t = time.perf_counter()
        c = grid = None
        if isinstance(cfg, float):
            import m_ah_direct

            grid = m_ah_direct.grid(D, fitted, cfg)
        else:
            c = h.essvi_prod(D) if cfg is None else ah_build(D, fitted, *cfg)
        secs = time.perf_counter() - t
        r, bad, rough = evaluate(D, c, ids, grid)
        rows.append((name, r, bad, rough, secs))
        print(
            f"{ticker:5s} {day} {name:18s} fit {r['fit']:6.1f}  strike-oos {r['strike_oos']:6.1f}  "
            f"expiry-oos {r['expiry_oos']:6.1f} (short {r['short_expiry_oos']:6.1f})  bad {bad:5d}  "
            f"TV x=-.2/0/+.1 {rough[-0.2]:5.0f}/{rough[0.0]:5.0f}/{rough[0.1]:5.0f}  {secs:5.1f}s",
            flush=True,
        )
    return rows


if __name__ == "__main__":
    tickers = os.environ.get("TICKERS", "SPY,QQQ,IWM,TSLA,NVDA").split(",")
    days = os.environ.get("DAYS", "2026-10-01,2026-11-03,2026-12-04").split(",")
    allrows = {}
    for tk in tickers:
        for d in days:
            try:
                for name, r, bad, rough, secs in run_case(tk, d):
                    allrows.setdefault(name, []).append((r, bad, rough))
            except Exception as ex:  # a case the surface refuses: report and go on
                print(
                    f"{tk} {d}: skipped ({type(ex).__name__}: {str(ex)[:120]})",
                    flush=True,
                )
    print("\nMEDIAN over cases (bp, vega-weighted rms; TV of ln sigma_loc in T, %)")
    for name, rows in allrows.items():
        med = lambda f: float(np.nanmedian([f(x) for x in rows]))
        print(
            f"  {name:18s} n={len(rows):2d}  fit {med(lambda x: x[0]['fit']):6.1f}  "
            f"strike-oos {med(lambda x: x[0]['strike_oos']):6.1f}  expiry-oos {med(lambda x: x[0]['expiry_oos']):6.1f}  "
            f"short expiry-oos {med(lambda x: x[0]['short_expiry_oos']):6.1f}  bad {med(lambda x: x[1]):5.0f}  "
            f"TV x=0 {med(lambda x: x[2][0.0]):5.0f}  x=-.2 {med(lambda x: x[2][-0.2]):5.0f}"
        )
