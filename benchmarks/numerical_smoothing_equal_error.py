"""Optimal MLMC cost at a target RMS error eps, from a `mlmc` or `mlqmc` table.

All three estimators estimate the same discretised price on every level (the
conditioned and smoothed ones are conditional expectations of the hard
payoff), so the finest level L(eps) is chosen once, from the smoothed
estimator's |E Y_l| (the least noisy): Giles' test |E Y_L| / (2^alpha - 1) <=
eps / sqrt(2). Levels beyond the measured ones are extrapolated with the
estimator's own beta and the measured cost growth. Cost = 2 eps^-2 (sum_l
sqrt(V_l C_l))^2 (Giles 2008), V_l the per-sample variance (MLMC) or N Var of
the replicate mean (MLQMC, Giles & Waterhouse's per-point equivalent)."""

import math, re, sys


def parse(path, header):
    txt = open(path).read()
    i = txt.index(header)
    j = txt.find("###", i + 3)
    block = txt[i : j if j > 0 else None]
    out = {}
    for name in ("hard", "conditioned", "smoothed"):
        k = block.index("\n" + name)
        rows = []
        for line in block[k:].splitlines()[3:]:
            m = re.match(
                r"\s+(\d+)\s+([\d.e+-]+)\s+([\d.e+-]+)\s+(?:[\d.]+\s+)?([\d.]+)$", line
            )
            if not m:
                break
            rows.append((int(m[1]), float(m[2]), float(m[3]), float(m[4]) * 1e-6))
        out[name] = rows
    return out


def fit(xs, ys):
    n = len(xs)
    sx = sum(xs)
    sy = sum(ys)
    sxx = sum(x * x for x in xs)
    sxy = sum(x * y for x, y in zip(xs, ys))
    return (n * sxy - sx * sy) / (n * sxx - sx * sx)


def cost(rows, L, beta, gam):
    s = 0.0
    last = rows[-1]
    for l in range(L + 1):
        if l < len(rows):
            V, C = rows[l][1], rows[l][3]
        else:
            k = l - last[0]
            V, C = last[1] * 2 ** (-beta * k), last[3] * 2 ** (gam * k)
        s += math.sqrt(V * C)
    return s * s


def main(path, header, rel_eps):
    t = parse(path, header)
    sm = t["smoothed"]
    price = sum(r[2] for r in sm[:1])
    ls = [r[0] for r in sm[1:]]
    alpha = -fit(ls, [math.log2(r[2]) for r in sm[1:]])
    E_last = sm[-1][2]
    print(f"{header}: price {price:.4f}, alpha (smoothed) {alpha:.2f}")
    for re_ in rel_eps:
        eps = re_ * price
        L = sm[-1][0]
        bias = lambda l: E_last * 2 ** (-alpha * (l - sm[-1][0])) / (2**alpha - 1)
        while L > 1 and bias(L - 1) <= eps / math.sqrt(2):
            L -= 1
        while bias(L) > eps / math.sqrt(2):
            L += 1
        line = f"  eps {re_*100:.3g} % ({eps:.4g}): L = {L}"
        base = None
        for name in ("hard", "conditioned", "smoothed"):
            rows = t[name]
            beta = -fit([r[0] for r in rows[1:]], [math.log2(r[1]) for r in rows[1:]])
            gam = fit([r[0] for r in rows[1:]], [math.log2(r[3]) for r in rows[1:]])
            c = 2 * cost(rows, L, beta, gam) / eps**2
            line += f"   {name} {c:.3g} s"
            if name == "hard":
                base = c
        print(line)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], [float(x) for x in sys.argv[3:]])
