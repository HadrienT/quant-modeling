"""#744: the himalaya's second order from the bump on its hard adjoint
(`second_order_jumps_measured`), against central differences of the hard
price on the Pricing page's default request.

The page's request (api/app/page_requests.json, product himalaya) is priced
once through the API to capture the engine call; the measurement then calls
the engine directly:

* the second order the page would show: `second_order=True` with the flag,
  at the page's 20,000 paths, over `--seeds` seeds -- the mean, the spread
  between seeds and the mean of the reported errors;
* the reference: the hard price at `--mult` times the paths (Sobol RQMC on
  the GPU), over `--ref-seeds` seeds, each seed one set of common random
  numbers for every bumped price:
    gamma_ii   (P(S_i+H) - 2 P + P(S_i-H)) / (H S_i)^2,
    gamma_ij   (P(++) - P(+-) - P(-+) + P(--)) / (4 H^2 S_i S_j),
    vanna_i    (P(S+, s+) - P(S+, s-) - P(S-, s+) + P(S-, s-)) / (4 H S_i h),
    volga_i    (P(s+2h) - 2 P + P(s-2h)) / (2h)^2,
  with s asset i's Black-Scholes vol, or under local vol every point of its
  grid moved together (the direction the engine's vega sums).
  Second differences at two widths, H = 2 % and 4 % of the spot (the
  O(H^2) bias, Glasserman 2003 §7.1, read from their gap).

Run from the repository root with the database environment (see
benchmarks/results/2026-12-17-742-googl-long-end.md), production settings
QM_OPTION_DATA=chain_iv QM_VOL_SURFACE=essvi.
"""

import argparse
import json
import sys

import numpy as np

sys.path.insert(0, "api")
from market_settings import production_market  # noqa: E402

production_market()

from app import pricing_service as ps  # noqa: E402
from app.schemas import ScriptedProductRequest  # noqa: E402
import quantmodeling as qm  # noqa: E402

parser = argparse.ArgumentParser()
parser.add_argument("model", choices=["black_scholes", "local_vol"])
parser.add_argument("--seeds", type=int, default=16)
parser.add_argument("--ref-seeds", type=int, default=32)
parser.add_argument("--mult", type=int, default=256)
parser.add_argument("--vol-bump", type=float, default=0.01)
args = parser.parse_args()

pages = json.load(open("api/app/page_requests.json"))["requests"]
body = next(
    r["body"]
    for r in pages
    if r.get("product") == "himalaya" and r["body"].get("model") == "black_scholes"
)
body = dict(body, model=args.model, valuation_date="2026-12-16")

captured = {}
engine = qm.price_script


def capture(*a, **k):
    captured["a"], captured["k"] = list(a), dict(k)
    return engine(*a, **k)


ps.qm.price_script = capture
ps.price_scripted_product(ScriptedProductRequest(**body))
ps.qm.price_script = engine
A0, K0 = captured["a"], captured["k"]
N_PATHS, SEED = 9, 10  # positions of n_paths and seed in the engine call
GREEKS = 12
n = len(K0["spots"])
spots = list(K0["spots"])
print(f"model {args.model} (engine '{A0[13]}'), {A0[N_PATHS]} paths, spots {spots}")


def run(seed, paths, rel=None, dvol=None, second=False):
    """The engine at relative spot moves `rel` and vol moves `dvol`."""
    a, k = list(A0), dict(K0)
    a[SEED], a[N_PATHS] = seed, paths
    a[GREEKS] = "aad" if second else "none"
    k["second_order"] = second
    k["second_order_jumps_measured"] = second
    sp = list(spots)
    for i, f in (rel or {}).items():
        sp[i] *= 1 + f
    k["spots"] = sp
    a[1] = sp[0]
    for i, h in (dvol or {}).items():
        if args.model == "black_scholes":
            vols = list(k["vols"])
            vols[i] += h
            k["vols"] = vols
            if i == 0:
                a[4] = vols[0]
        else:
            flats = [list(f) for f in k["sigma_loc_flats"]]
            flats[i] = [v + h for v in flats[i]]
            k["sigma_loc_flats"] = flats
    return engine(*a, **k)


# The page's second order.
blocks = [run(s, A0[N_PATHS], second=True) for s in range(1, args.seeds + 1)]
if blocks[0].get("second_order") is None:
    sys.exit("no second order: " + blocks[0]["diagnostics"])
print("method:", blocks[0]["second_order_method"])
G = np.array([b["second_order"]["gamma"] for b in blocks])
Gse = np.array([b["second_order"]["gamma_std_error"] for b in blocks])
V = np.array([b["second_order"]["vanna"] for b in blocks])
Vse = np.array([b["second_order"]["vanna_std_error"] for b in blocks])
W = np.array([b["second_order"]["volga"] for b in blocks])
Wse = np.array([b["second_order"]["volga_std_error"] for b in blocks])

# The reference.
paths = A0[N_PATHS] * args.mult
h = args.vol_bump
ref = {}
for seed in range(1, args.ref_seeds + 1):
    p = lambda rel=None, dvol=None: run(seed, paths, rel, dvol)["npv"]  # noqa: E731
    p0 = p()
    for H in (0.02, 0.04):
        for i in range(n):
            g = (p({i: H}) - 2 * p0 + p({i: -H})) / (H * spots[i]) ** 2
            ref.setdefault(("gamma", i, i, H), []).append(g)
            for j in range(i + 1, n):
                c = (
                    p({i: H, j: H})
                    - p({i: H, j: -H})
                    - p({i: -H, j: H})
                    + p({i: -H, j: -H})
                ) / (4 * H * H * spots[i] * spots[j])
                ref.setdefault(("gamma", i, j, H), []).append(c)
            v = (
                p({i: H}, {i: h})
                - p({i: H}, {i: -h})
                - p({i: -H}, {i: h})
                + p({i: -H}, {i: -h})
            ) / (4 * H * spots[i] * h)
            ref.setdefault(("vanna", i, i, H), []).append(v)
    for i in range(n):
        w = (p(None, {i: 2 * h}) - 2 * p0 + p(None, {i: -2 * h})) / (2 * h) ** 2
        ref.setdefault(("volga", i, i, 0), []).append(w)


def mean_se(x):
    x = np.asarray(x)
    return x.mean(), x.std(ddof=1) / np.sqrt(len(x))


print(
    f"page: {args.seeds} seeds x {A0[N_PATHS]} paths; reference: "
    f"{args.ref_seeds} seeds x {paths} paths, vol move {h}"
)
print(
    "quantity      page mean (+- se of mean) | one run's sd, mean reported se"
    " | ref H=2% | ref H=4% | (page - ref 2%) / one run's sd"
)


def row(name, page, page_se, r2, r4):
    m, sem = page.mean(), page.std(ddof=1) / np.sqrt(len(page))
    sd = page.std(ddof=1)
    a2, e2 = mean_se(r2)
    t4 = ""
    if r4 is not None:
        a4, e4 = mean_se(r4)
        t4 = f"{a4:+.6e} +- {e4:.1e}"
    print(
        f"{name:12s} {m:+.6e} +- {sem:.1e} | {sd:.2e}, {page_se.mean():.2e} | "
        f"{a2:+.6e} +- {e2:.1e} | {t4} | {(m - a2) / sd:+.2f}"
    )


for i in range(n):
    for j in range(i, n):
        row(
            f"gamma[{i},{j}]",
            G[:, i, j],
            Gse[:, i, j],
            ref[("gamma", i, j, 0.02)],
            ref[("gamma", i, j, 0.04)],
        )
for i in range(n):
    row(
        f"vanna[{i}]",
        V[:, i],
        Vse[:, i],
        ref[("vanna", i, i, 0.02)],
        ref[("vanna", i, i, 0.04)],
    )
for i in range(n):
    row(f"volga[{i}]", W[:, i], Wse[:, i], ref[("volga", i, i, 0)], None)
