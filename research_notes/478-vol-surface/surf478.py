"""Issue #478 exploration harness: any surface -> Dupire -> our PDE -> market quotes.

A method returns normalized undiscounted call prices c(T, x) = E[(S_T/F_T - e^x)^+]
on a dense grid (T_dense x X). Dupire in forward log-moneyness:
    dc/dT = 1/2 sigma^2 (c_xx - c_x)
is applied between consecutive columns, the local vol is mapped to absolute strikes
K = F(T) e^x and priced by qm.pde_local_vol_calls against every slice's quotes.
CPU only."""

import math
import os
import sys
import time

import numpy as np
from scipy.special import ndtr

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g  # noqa: E402

qm = g.qm
PDE = int(os.environ.get("PDE", "1600"))
X = np.linspace(-2.0, 1.2, int(os.environ.get("NX", "641")))  # dx = 0.005 by default
T_MAX = 2.1


def black_c(x, w):
    """Normalized undiscounted call, forward 1, strike e^x, total variance w."""
    w = np.maximum(w, 1e-14)
    sw = np.sqrt(w)
    d1 = (-x + 0.5 * w) / sw
    return ndtr(d1) - np.exp(x) * ndtr(d1 - sw)


def implied_w(x, c, lo=1e-8, hi=4.0, it=80):
    """Total variance of normalized call prices (vectorized bisection)."""
    x = np.asarray(x, float)
    c = np.asarray(c, float)
    a = np.full_like(c, lo)
    b = np.full_like(c, hi)
    for _ in range(it):
        mid = 0.5 * (a + b)
        hi_side = black_c(x, mid) > c
        b = np.where(hi_side, mid, b)
        a = np.where(hi_side, a, mid)
    return 0.5 * (a + b)


class Data:
    def __init__(self):
        self.m = g.market(100, 200)
        m = self.m
        self.kw = m.curve_kwargs()
        sl = [s for s in m.svi_slices if s["quotes"] and s["ttm"] <= T_MAX]
        self.slices = []
        for s in sl:
            q = sorted(
                x for x in s["quotes"] if s["k_lo"] - 1e-12 <= x[0] <= s["k_hi"] + 1e-12
            )
            if len(q) < 5:
                continue
            k = np.array([a for a, _, _ in q])
            iv = np.array([b for _, b, _ in q])
            w = np.array([c for _, _, c in q])
            self.slices.append(
                dict(
                    T=s["ttm"],
                    k=k,
                    iv=iv,
                    w=w / w.mean(),
                    prod=bool(s.get("converged")),
                    pillar=s["in_surface"],
                    svi=s,
                )
            )
        Ts = sorted(set([s["T"] for s in self.slices]))
        extra = list(
            (
                np.linspace(
                    math.sqrt(0.004),
                    math.sqrt(T_MAX),
                    int(os.environ.get("NT_DENSE", "260")),
                )
            )
            ** 2
        )
        self.T_dense = np.array(sorted(set(np.round(Ts + extra, 10))))
        probe = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            list(self.T_dense),
            [m.spot],
            space_steps=200,
            time_steps=200,
            **self.kw,
        )
        self.F_dense = np.array(probe["forwards"])

    def F(self, T):
        return float(np.interp(T, self.T_dense, self.F_dense))


def dupire_grid(D, c):
    """c: (len(T_dense), len(X)) -> (K_grid, T_grid, sigma_loc_flat K-major, stats)."""
    T = D.T_dense
    dx = X[1] - X[0]
    lv, Tm, bad = [], [], 0
    quoted = (X > -0.6) & (X < 0.3)
    prev_T, prev_c = 0.0, np.maximum(1.0 - np.exp(X), 0.0)
    for j in range(len(T)):
        cj = c[j]
        ct = (cj - prev_c) / (T[j] - prev_T)
        cm = 0.5 * (cj + prev_c) if j > 0 else cj
        cxx = np.zeros_like(cm)
        cx = np.zeros_like(cm)
        cxx[1:-1] = (cm[2:] - 2 * cm[1:-1] + cm[:-2]) / dx**2
        cx[1:-1] = (cm[2:] - cm[:-2]) / (2 * dx)
        den = cxx - cx
        ok = (den > 1e-10) & (ct > 0)
        if j > 0:
            # only where the option has real time value: elsewhere it is round-off
            tv = cm - np.maximum(1.0 - np.exp(X), 0.0)
            bad += int(np.sum(~ok & quoted & (tv > 1e-6)))
        s2 = np.where(ok, 2 * ct / np.where(ok, den, 1.0), np.nan)
        s = np.sqrt(s2)
        # fill holes by the nearest valid value in x, then clamp
        good = np.isfinite(s)
        s = np.interp(X, X[good], s[good]) if good.any() else np.full_like(X, 0.2)
        lv.append(np.clip(s, 0.03, 2.5))
        Tm.append(0.5 * (T[j] + prev_T) if j > 0 else T[j])
        prev_T, prev_c = T[j], cj
    lv = np.array(lv)
    Tm = np.array(Tm)
    K_grid = D.m.spot * np.exp(np.linspace(-1.6, 1.0, 261))
    sig = np.empty((len(K_grid), len(Tm)))
    for j, t in enumerate(Tm):
        xk = np.log(K_grid / D.F(t))
        sig[:, j] = np.interp(xk, X, lv[j])
    # roughness: total variation of ln sigma along T at x = -0.2, 0, 0.1 for T >= 0.05
    rough = {}
    for x0 in (-0.2, 0.0, 0.1):
        i = int(np.argmin(abs(X - x0)))
        col = np.log(lv[Tm >= 0.05, i])
        rough[x0] = 100 * float(np.sum(np.abs(np.diff(col))))
    return list(K_grid), list(Tm), list(sig.ravel()), dict(bad=bad, rough=rough)


def surface_fit(D, c):
    """The surface itself vs the quotes, before Dupire (bp, weighted rms per bucket)."""
    errs = []
    for s in D.slices:
        j = int(np.argmin(abs(D.T_dense - s["T"])))
        cq = np.interp(s["k"], X, c[j])
        iv = np.sqrt(implied_w(s["k"], cq) / s["T"])
        errs.append((s, 1e4 * (iv - s["iv"])))
    return errs


def lv_fit(D, grid):
    K_grid, T_grid, flat, _ = grid
    m = D.m
    errs = []
    for s in D.slices:
        T = s["T"]
        F = D.F(T)
        Ks = list(F * np.exp(s["k"]))
        r = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            K_grid,
            T_grid,
            flat,
            [T],
            Ks,
            space_steps=PDE,
            time_steps=PDE,
            **D.kw,
        )
        Fp = r["forwards"][0]
        iv = np.array([g.implied(Fp, K, T, p) for K, p in zip(Ks, r["calls"][0])])
        errs.append((s, 1e4 * (iv - s["iv"])))
    return errs


BUCKETS = (
    ("<0.05 (unused by prod)", lambda s: s["T"] < 0.05),
    ("0.05-0.25", lambda s: 0.05 <= s["T"] < 0.25),
    ("0.25-1", lambda s: 0.25 <= s["T"] <= 1.0),
    (">1", lambda s: s["T"] > 1.0),
)


def summarize(errs):
    out = {}
    for name, f in BUCKETS:
        e = [(s, v) for s, v in errs if f(s)]
        if not e:
            continue
        tot = math.sqrt(
            sum(np.sum(s["w"] * v * v) for s, v in e)
            / sum(np.sum(s["w"]) for s, v in e)
        )
        wing = [(s["w"][s["k"] <= -0.15], v[s["k"] <= -0.15]) for s, v in e]
        ww = sum(np.sum(a) for a, _ in wing)
        wr = (
            math.sqrt(sum(np.sum(a * b * b) for a, b in wing) / ww)
            if ww > 0
            else float("nan")
        )
        out[name] = (tot, wr)
    return out


def report(name, D, c, secs):
    grid = dupire_grid(D, c)
    sf = summarize(surface_fit(D, c))
    lf = summarize(lv_fit(D, grid))
    st = grid[3]
    print(f"\n=== {name}  (fit {secs:.1f} s)")
    print("  bucket                     surface tot/wing     local vol (PDE) tot/wing")
    for b, _ in BUCKETS:
        if b in sf:
            print(
                f"  {b:24s}  {sf[b][0]:7.1f} / {sf[b][1]:7.1f}     {lf[b][0]:7.1f} / {lf[b][1]:7.1f}"
            )
    print(
        f"  Dupire cells without a valid local vol (|x|<0.6 band): {st['bad']}; "
        f"roughness TV% x=-0.2 {st['rough'][-0.2]:.0f}, x=0 {st['rough'][0.0]:.0f}, x=+0.1 {st['rough'][0.1]:.0f}",
        flush=True,
    )


# ---------------------------------------------------------------- baseline: production eSSVI
def essvi_prod(D):
    """The production surface rebuilt from its pillars (theta, psi, rho psi linear in T)."""
    pil = sorted((s for s in D.m.svi_slices if s["in_surface"]), key=lambda s: s["ttm"])
    Tp = np.array([s["ttm"] for s in pil])
    th = np.array([2 * s["a"] / (1 - s["rho"] ** 2) for s in pil])
    psi = np.array([2 * s["b"] for s in pil])
    rp = np.array([s["rho"] for s in pil]) * psi
    c = np.empty((len(D.T_dense), len(X)))
    for j, T in enumerate(D.T_dense):
        if T <= Tp[0]:
            f = T / Tp[0]
            t_, p_, r_ = th[0] * f, psi[0] * f, rp[0] * f
        elif T >= Tp[-1]:
            t_ = th[-1] + (th[-1] - th[-2]) / (Tp[-1] - Tp[-2]) * (T - Tp[-1])
            p_, r_ = psi[-1], rp[-1]
        else:
            t_, p_, r_ = (np.interp(T, Tp, v) for v in (th, psi, rp))
        w = 0.5 * (t_ + r_ * X + np.sqrt(p_ * p_ * X * X + 2 * r_ * t_ * X + t_ * t_))
        c[j] = black_c(X, w)
    return c


if __name__ == "__main__":
    D = Data()
    print(
        f"SPY {D.m.valuation_date}: {len(D.slices)} slices <= {T_MAX} y, {sum(len(s['k']) for s in D.slices)} quotes, "
        f"{len(D.T_dense)} dense columns, PDE {PDE}"
    )
    t = time.perf_counter()
    c = essvi_prod(D)
    report(
        "production eSSVI (rebuilt, harness sanity check)",
        D,
        c,
        time.perf_counter() - t,
    )
