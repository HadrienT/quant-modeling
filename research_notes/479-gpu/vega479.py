"""Issue #479: the market vega by quote. eSSVI: the library's superbucket. Andreasen-Huge: each
fitted quote's vol moved by 5 bp up and down, the whole surface refitted (0.3 s) and its local vol
read against the adjoint's dV/dsigma_loc -- one Monte Carlo for every quote."""

import json
import os
from concurrent.futures import ProcessPoolExecutor

import numpy as np

import explain479 as x
import surf479 as s

BUMP = 5e-4
D = FIT = None


def grid(name, slices):
    if name == "ah":
        c = s.o.ah_build(D, slices, True, 0.0, 0.0)
    elif name == "ah_x05":
        c = s.o.ah_build(D, slices, True, 0.5, 0.0)
    else:
        c = s.ah_smooth_tc(D, slices, 0.5, 1.0)[0]
    K, T, flat, _ = s.h.dupire_grid(D, c)
    return (
        np.array(flat).reshape(len(K), -1)[:, 1:].ravel()
    )  # the first column dropped, as in surf479


def bumped(a):
    name, i, idx = a
    g = []
    for sign in (1, -1):
        sl = [dict(q) for q in FIT]
        iv = sl[i]["iv"].copy()
        iv[idx] += sign * BUMP
        sl[i]["iv"] = iv
        g.append(grid(name, sl))
    return (g[0] - g[1]) / (2 * BUMP) * 0.01


def job(a):
    return a, (LV @ bumped(a)).tolist()


def main():
    global D, FIT, LV
    tk, day = os.environ.get("TICKER", "SPY"), os.environ.get("DAY", "2026-12-04")
    b = s.build(tk, day)
    s.g.TICKER, s.g.DAY = tk, s.date.fromisoformat(day)
    D = s.h.Data()
    for q in D.slices:
        q["train"] = np.ones(len(q["k"]), bool)
    FIT = s.o.spaced(D.slices, s.o.GAP)
    out = open(os.environ.get("OUT", "vega479.jsonl"), "a")
    keep = os.environ.get(
        "TRADES",
        "call ATM Jun27,UO call 100/115 Jun27,autocall 18m,fwd start Mar27->Sep27",
    ).split(",")
    for name in ("essvi", "ah", "ah_x05", "ah_x05_tc"):
        m = b[name]["market"]
        w = x.world(m)
        tr = {k: v for k, v in x.trades(round(m.spot)).items() if k in keep}
        LV = np.array([x.lvol(x.value(v, w, True), w).ravel() for v in tr.values()])
        if name == "essvi":
            for t, lv in zip(tr, LV):
                q = s.qm.dupire_superbucket(
                    m.svi_slices,
                    m.spot,
                    m.rate,
                    m.dividend,
                    m.k_min,
                    m.k_max,
                    m.n_strikes,
                    m.n_maturities,
                    list(lv),
                    surface_model="essvi",
                    essvi_forward_smoothing=m.essvi_forward_smoothing,
                    essvi_min_forward_vol=m.essvi_min_forward_vol,
                    **m.curve_kwargs(),
                )["quotes"]
                for r in q:
                    out.write(
                        json.dumps(
                            dict(
                                surface=name,
                                trade=t,
                                T=r["ttm"],
                                k=r["log_moneyness"],
                                vega=0.01 * r["vega"],
                            )
                        )
                        + "\n"
                    )
        else:
            # quotes in 7 strike bands per expiry: a bucket of the superbucket table, not each quote
            jobs = []
            for i, q in enumerate(FIT):
                z = q["k"] / (np.interp(0, q["k"], q["iv"]) * np.sqrt(q["T"]))
                band = np.digitize(z, [-2.5, -1.5, -0.5, 0.5, 1.5])
                jobs += [
                    (name, i, np.flatnonzero(band == j))
                    for j in range(6)
                    if (band == j).any()
                ]
            jobs.append((name, None, None))
            with ProcessPoolExecutor(
                int(os.environ.get("WORKERS", "8")),
                mp_context=__import__("multiprocessing").get_context("fork"),
            ) as ex:
                for (n, i, idx), v in ex.map(job, jobs[:-1]):
                    for t, y in zip(tr, v):
                        out.write(
                            json.dumps(
                                dict(
                                    surface=name,
                                    trade=t,
                                    T=FIT[i]["T"],
                                    k=float(FIT[i]["k"][idx].mean()),
                                    nq=len(idx),
                                    vega=y,
                                )
                            )
                            + "\n"
                        )
            # the whole chain at once: what the buckets must add up to
            g = []
            for sg in (1, -1):
                sl = [dict(q, iv=q["iv"] + sg * BUMP) for q in FIT]
                g.append(grid(name, sl))
            tot = LV @ ((g[0] - g[1]) / (2 * BUMP) * 0.01)
            for t, y in zip(tr, tot):
                out.write(
                    json.dumps(
                        dict(surface=name, trade=t, T=None, k=None, vega=float(y))
                    )
                    + "\n"
                )
        out.flush()


if __name__ == "__main__":
    main()
