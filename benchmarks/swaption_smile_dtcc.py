"""The swaption smile in traded prices: the inputs of
benchmarks/bermudan_two_models.cpp (blueprint/wp/39-rates-smile.md §8).

    QM_DATA_INGEST=../data-ingest PYTHONPATH=. python benchmarks/swaption_smile_dtcc.py 2026-09-20 2026-12-30

Reads DTCC's public files (one a day, kept about two years), parsed by
data-ingest. USD SOFR swaptions, new trades with a full notional:

- at the money: straddles traded on a platform, a call and a put with the same
  terms, which each carry the premium of both (api/app/swaption_market.py);
- away from it: single calls and puts traded on a platform. A call above the
  forward is read as a payer, a put below as a receiver. Single options traded
  bilaterally are left out: their premium may be that of two options.

Each trade gives a normal vol on the swap curve of its own day, the premium
paid at expiry. Printed: a smooth function of (expiry, tenor) through the
at-the-money vols, and one smile shape for swaps of 4 to 12 years,

    vol / vol at the money = 1 + (b0 + b1 ln T) z + c z^2,

z the strike less the forward in standard deviations, with bootstrap errors
over trades; and the Hull-White mean reversion those at-the-money vols give
with a sigma(t) free each year. Aggregates over the whole window only: no
trade and no single day is printed.
"""

from __future__ import annotations

import json
import os
import sys
import urllib.error
import urllib.request
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
from datetime import date, timedelta
from pathlib import Path

import numpy as np
from scipy.optimize import least_squares

from validation.bermudan_hull_white import challenger as ch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(
    0, str(Path(os.environ.get("QM_DATA_INGEST", ROOT.parent / "data-ingest")) / "src")
)
from data_ingest.sources import (
    _dtcc_common,
    dtcc_swap_rates,
    dtcc_swaptions,
)  # noqa: E402

USD = "NA/Swap OIS USD"
YEAR = 365.25
BILATERAL = {"BILT", "XXXX", None, ""}
NOISE = 0.03  # of a vol: beyond, a trade weighs less and less


def vol_bp(payer: bool, price, F, K, T, A) -> float:
    try:
        return 1e4 * ch.normal_vol(price, 1 if payer else -1, F, K, T, A)
    except ValueError:
        return float("nan")


def trades_of(day: date):
    """(T, tenor, K, F, annuity, price, type, one leg of a straddle, key)."""
    url = _dtcc_common.DTCC_URL.format(_dtcc_common._FILES["RATES"], day)
    try:
        payload = urllib.request.urlopen(url, timeout=120).read()
    except urllib.error.HTTPError:
        return []
    rows = _dtcc_common.read_rates_zip(payload)
    rates = dtcc_swap_rates.parse_swap_rates(rows, day, {USD: "USD"})
    if len(rates) < 5:
        return []
    curve = ch.bootstrap(sorted((float(r[3]), r[4]) for r in rates))
    last = max(r[3] for r in rates)
    names = [c.name for c in dtcc_swaptions.DtccSwaptions.table.columns]
    out, legs = [], defaultdict(set)
    for row in dtcc_swaptions.parse_swaptions(rows, day):
        r = dict(zip(names, row))
        if (
            r["underlier"] != USD
            or (r["action_type"], r["event_type"]) != ("NEWT", "TRAD")
            or r["notional_capped"]
            or not ((r["premium"] or 0) > 0 and (r["notional"] or 0) > 0)
            or None in (r["strike"], r["expiry"], r["underlier_maturity"])
            or r["platform"] in BILATERAL
        ):
            continue
        traded = r["execution_timestamp"]
        T = (r["expiry"] - (traded.date() if traded else day)).days / YEAR
        tenor = (r["underlier_maturity"] - r["expiry"]).days / YEAR
        n = round(tenor)
        if not 0.8 < T < 11 or abs(tenor - n) > 0.1 or n < 1 or T + n > last + 1:
            continue
        K = r["strike"] / 100 if r["strike"] > 0.3 else r["strike"]
        F, A = ch.forward_annuity(curve, T, n)
        price = r["premium"] / r["notional"] * float(curve.df(T))
        terms = ("expiry", "underlier_maturity", "strike", "notional", "premium")
        key = (day, *(r[k] for k in terms))
        legs[key].add(r["option_type"])
        out.append((T, n, K, F, A, price, r["option_type"], key))
    return [(*t, legs[t[-1]] >= {"call", "put"}) for t in out]


def surface_terms(T, n):
    x, y = np.log(np.asarray(T, float)), np.log(np.asarray(n, float))
    return np.stack([np.ones_like(x), x, y, x * x, y * y, x * y], -1)


def robust(X, y, scale):
    start = np.linalg.lstsq(X, y, rcond=None)[0]
    return least_squares(lambda b: (X @ b - y) / scale, start, loss="soft_l1").x


def main(first: date, last: date) -> None:
    days = [first + timedelta(days=i) for i in range((last - first).days + 1)]
    with ProcessPoolExecutor(3) as pool:
        trades = [t for day in pool.map(trades_of, days) for t in day]

    at_money, seen = [], set()
    for T, n, K, F, A, price, _, key, straddle in trades:
        if straddle and key not in seen and abs(K - F) < 0.0015 and n <= 12:
            seen.add(key)
            v = vol_bp(True, 0.5 * price, F, F, T, A)
            if 70 < v < 140:  # else a premium of the other convention
                at_money.append((T, n, v))
    M = np.array(at_money)
    beta = robust(surface_terms(M[:, 0], M[:, 1]), np.log(M[:, 2]), NOISE)

    def atm(T, n):
        return np.exp(surface_terms(T, n) @ beta)

    smile = []
    for T, n, K, F, A, price, kind, _, straddle in trades:
        if straddle or not 4 <= n <= 12 or abs(K - F) < 0.0025:
            continue
        if kind != ("call" if K > F else "put"):
            continue
        level = float(atm(T, n))
        z = 1e4 * (K - F) / (level * np.sqrt(T))
        ratio = vol_bp(K > F, price, F, K, T, A) / level
        if abs(z) < 1.6 and 0.75 < ratio < 1.35:
            smile.append((z, T, ratio))
    S = np.array(smile)

    def shape(s):
        X = np.stack([s[:, 0], s[:, 0] * np.log(s[:, 1]), s[:, 0] ** 2], -1)
        return robust(X, s[:, 2] - 1, NOISE)

    rng = np.random.default_rng(1)
    draws = [shape(S[rng.integers(0, len(S), len(S))]) for _ in range(300)]

    fixture = ROOT / "web/src/shared/test/rates.fixtures.json"
    quotes = json.loads(fixture.read_text())["quotes"]["usd-sofr"]["curves"]["ois"]
    curve = ch.bootstrap([(q["tenor"], q["rate"]) for q in quotes])
    tenors = np.arange(1, 11)

    def reversion_errors(a):
        out = []
        for T in range(1, 10):
            quoted = atm(np.full(10, T), tenors)
            model = np.array([ch.atm_vol(curve, a, 0.01, T, int(n)) for n in tenors])
            out += list(model * (model @ quoted) / (model @ model) - quoted)
        return np.array(out)

    fit = least_squares(lambda p: reversion_errors(p[0]), [0.03])
    T = np.arange(1, 10)
    print(f"{len(M)} straddles at the money, {len(S)} single options away from it")
    print("vols of T into 10 - T, bp:", np.round(atm(T, 10 - T), 1))
    print("smile b0, b1, c:", shape(S).round(4), "+-", np.std(draws, 0).round(4))
    print(
        f"mean reversion {fit.x[0]:.4f}, fit {np.sqrt(np.mean(fit.fun**2)):.1f} bp rms"
    )


if __name__ == "__main__":
    main(*(date.fromisoformat(a) for a in sys.argv[1:3]))
