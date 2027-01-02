"""The main figure of benchmarks/bermudan_two_models.cpp, computed again with
no code in common with the library (blueprint/wp/39-rates-smile.md §8).

    ./qm_bermudan_two_models gap 1 | PYTHONPATH=. python benchmarks/bermudan_two_models_check.py

Reads the fitted parameters off the program's output. Cheyette is simulated by
Euler steps on (x, y, ln sigma), 48 a year, the exercise rule regressed on
Hermite polynomials of the swap's value and ln sigma. Hull-White is the
challenger of the validation file: sigma(t) found by Jamshidian's formula on
the simulation's Europeans, the Bermudan by finite differences.
"""

from __future__ import annotations

import re
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np

from validation.bermudan_hull_white import challenger as ch

PAR = [4.5493, 4.73, 4.77325, 4.79214, 4.7797, 4.79683, 4.81458, 4.8129, 4.8391, 4.859]
A, DATES, END = 0.0255, range(1, 10), 10
BUCKET = [0, 1, 2, 3, 3, 4, 4, 4, 4]
STEPS = 48


def simulate(curve, speed, buckets, n, seed):
    """{date: (x, y, sigma, deflator)}, with antithetic paths."""
    rng = np.random.default_rng(seed)
    k1, k2, dt = 0.25 * speed, 0.40 * speed, 1.0 / STEPS
    x, y, integral, ln = (np.zeros(2 * n) for _ in range(4))
    out = {}
    for T in DATES:
        alpha, beta, eps = buckets[BUCKET[T - 1]]
        for _ in range(STEPS):
            dw, db = np.sqrt(dt) * rng.standard_normal((2, n))
            dw, db = np.r_[dw, -dw], np.r_[db, -db]
            s = np.exp(ln)
            drift = (k1 + k2 * s) * (1 / s - 1) - 0.5 * (beta**2 + eps**2)
            x_new = x + (y - A * x) * dt + alpha * s * dw
            y = y + (alpha**2 * s * s - 2 * A * y) * dt
            integral += 0.5 * (x + x_new) * dt
            x, ln = x_new, ln + drift * dt + beta * dw + eps * db
        out[T] = (x, y, np.exp(ln), float(curve.df(T)) * np.exp(-integral))
    return out


def values(curve, swap, states):
    """{date: value of the swap entered}."""
    out = {}
    for T, (x, y, _, _) in states.items():
        times, amounts = swap.flows(float(T))
        ratio = curve.df(times) / curve.df(T)
        G = ch.g(A, times - T)
        out[T] = sum(
            m * r * np.exp(-g * x - 0.5 * g * g * y)
            for m, r, g in zip(amounts, ratio, G)
        )
    return out


def basis(v, ln, scale):
    z, w = (v - scale[0]) / scale[1], (ln - scale[2]) / scale[3]
    he = np.polynomial.hermite_e.hermevander2d(z, w, [4, 3])
    return he


def bermudan(v_fit, s_fit, v, s):
    """A rule learnt on the first paths, applied to the others."""
    later = np.zeros_like(v_fit[1])
    paid = np.zeros_like(v[1])
    for T in reversed(DATES):
        for_fit, held = v_fit[T] > 0, v[T] > 0
        if T < DATES[-1]:
            ln = np.log(s_fit[T][2])
            a, b = v_fit[T][for_fit], ln[for_fit]
            scale = (a.mean(), a.std(), b.mean(), b.std())
            gain = a - later[for_fit] / s_fit[T][3][for_fit]
            c = np.linalg.lstsq(basis(a, b, scale), gain, rcond=None)[0]
            for_fit &= basis(v_fit[T], ln, scale) @ c > 0
            held &= basis(v[T], np.log(s[T][2]), scale) @ c > 0
        later = np.where(for_fit, v_fit[T] * s_fit[T][3], later)
        paid = np.where(held, v[T] * s[T][3], paid)
    return float(paid.mean())


def one(args):
    speed, buckets, seed = args
    curve = ch.bootstrap(list(zip(range(1, 11), np.array(PAR) / 100)))
    rate = ch.forward_annuity(curve, 1.0, 9)[0]
    s_fit = simulate(curve, speed, buckets, 40_000, 100 + seed)
    s = simulate(curve, speed, buckets, 100_000, seed)
    row = []
    for side in (1, -1):
        swap = ch.Swap.yearly(1.0, 9, rate, side)
        v_fit, v = values(curve, swap, s_fit), values(curve, swap, s)
        euro = [float((np.maximum(v[T], 0) * s[T][3]).mean()) for T in DATES]
        dates = [float(T) for T in DATES]
        hw = ch.coterminal_y(curve, A, swap, dates, euro)
        gaussian = ch.Pde(curve, hw, 800, 50).bermudan(swap, dates)
        smile = bermudan(v_fit, s_fit, v, s)
        row += [1e4 * gaussian, 1e4 * smile, 1e4 * (smile - gaussian)]
    return row


def main() -> None:
    text = sys.stdin.read()
    speed = float(re.search(r"reversion x ([\d.]+)", text).group(1))
    found = re.findall(r"alpha ([\d.]+) beta ([-+\d.]+) epsilon ([\d.]+)", text)
    buckets = [tuple(map(float, b)) for b in found]
    with ProcessPoolExecutor(4) as pool:
        rows = np.array(list(pool.map(one, [(speed, buckets, i) for i in range(1, 9)])))
    mean, error = rows.mean(0), rows.std(0, ddof=1) / np.sqrt(len(rows))
    names = [
        f"{s}: {w}"
        for s in ("payer", "receiver")
        for w in ("Hull-White", "smile", "gap")
    ]
    for name, m, e in zip(names, mean, error):
        print(f"{name:22s} {m:8.2f} +- {e:.2f}")


if __name__ == "__main__":
    main()
