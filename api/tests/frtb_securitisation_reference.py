"""FRTB standardised approach: banking book risk weights of tranches and default risk
charges of securitisations. A second writing, from the texts, for the tests.

Written by the author of the C++, not by another reader: it catches a slip of the code, not
a misreading of the text (blueprint/wp/37-frtb-sa.md §14). To share as little as possible
with the C++, the formula of the approaches is integrated numerically here, slice by slice
of the pool, instead of taken in its closed form.

Sources, cited in the comments:
  CRE40 to CRE44, MAR22.x   Basel Framework
  CRR Art. n                Regulation (EU) No 575/2013, Articles 254 to 270, 325z to 325ad
  UK 261, 262               PRA Rulebook, Securitisation (CRR) Part, as of 1 January 2027
  US .133, .210(c), (d)     US final rule of 10 December 2026
"""

from math import exp

import frtb_drc_reference as names

# Nodes and weights of the Gauss-Legendre rule of order 8 on [-1, 1].
GAUSS = (
    (0.1834346424956498, 0.3626837833783620),
    (0.5255324099163290, 0.3137066458778873),
    (0.7966664774136267, 0.2223810344533745),
    (0.9602898564975363, 0.1012285362903763),
)


def _marginal_average(t, k, p):
    """Average over [A, D] of the capital of a slice of the pool: 100 % under K, then
    exp(-(x - K) / (p K)) (CRE41.11, 41.13, 44.23, 44.24; Art. 259(1), 261(1); US
    .133(a))."""
    a, d = t["attachment"], t["detachment"]
    if k == 0:
        return 0.0
    if a == d:
        return 1.0 if d <= k else exp(-(a - k) / (p * k))
    total = max(min(d, k) - a, 0.0)
    low = max(a, k)
    if d > low:
        # Steps of half a decay length, and nothing after e^-45.
        top = min(d, low + 45 * p * k)
        steps = int((top - low) / (0.5 * p * k)) + 1
        h = (top - low) / steps
        for i in range(steps):
            middle = low + (i + 0.5) * h
            for x, w in GAUSS:
                for y in (middle - 0.5 * h * x, middle + 0.5 * h * x):
                    total += 0.5 * h * w * exp(-(y - k) / (p * k))
    return total / (d - a)


def _floor(t, rules):
    """CRE41.15, 41.18, 41.22, 42.7, 42.14, 44.26, 44.29; Art. 259(1), 260 to 264, 269(1); US
    .133(a)(4), (5)."""
    if t.get("resecuritisation"):
        return 1.0
    if rules == "US":
        return 0.20
    return 0.10 if t.get("simple") and t.get("senior") else 0.15


def _pool_p(t, k, n, lgd, retail, years=1.0):
    """CRE44.17, 44.20; Art. 259(1); UK 261(1) with K_A."""
    if retail:
        row = (
            (0, 0, -7.48, 0.71, 0.24) if t.get("senior") else (0, 0, -5.78, 0.55, 0.27)
        )
    elif n >= 25:
        row = (
            (0, 3.56, -1.85, 0.55, 0.07)
            if t.get("senior")
            else (0.16, 2.87, -1.03, 0.21, 0.07)
        )
    else:
        row = (
            (0.11, 2.61, -2.91, 0.68, 0.07)
            if t.get("senior")
            else (0.22, 2.35, -2.46, 0.48, 0.07)
        )
    a, b, c, d, e = row
    return a + (0 if retail else b / n) + c * k + d * lgd + e * years


def sec_sa(t, rules, k_sa, w=0.0, unknown=0.0, pool=None):
    """CRE41; Art. 261, 262, 269; US .133. `pool` = (N, LGD, retail, M_T) when a UK bank takes p
    from the pool."""
    if unknown > 0.05:  # CRE41.10, Art. 261(2)
        return 12.5
    known = (1 - w) * k_sa + 0.5 * w
    k = (1 - unknown) * known + unknown
    simple = t.get("simple")
    if t.get("resecuritisation"):
        p = 1.5
    elif pool:
        p = _pool_p(t, k, *pool)
        p = min(max(0.5 * p, 0.3), 0.5) if simple else min(max(p, 0.5), 1.0)
    else:
        p = 0.5 if simple or rules == "US" else 1.0
    return max(12.5 * _marginal_average(t, k, p), _floor(t, rules))


def sec_irba(t, rules, k_irb, n, lgd, retail):
    """CRE44; Art. 259, 260: half of p for a simple securitisation, never under 0.3."""
    p = _pool_p(t, k_irb, n, lgd, retail)
    p = max(0.3, 0.5 * p if t.get("simple") else p)
    return max(12.5 * _marginal_average(t, k_irb, p), _floor(t, rules))


LETTERS = (
    *("AAA", "AA+", "AA", "AA-", "A+", "A", "A-", "BBB+", "BBB", "BBB-"),
    *("BB+", "BB", "BB-", "B+", "B", "B-", "CCC", "BELOW_CCC"),
)
# One year: (senior, thin) in % (CRE42.4, Art. 263(3)), then simple (CRE42.13, Art. 264(3)).
RATED = (
    ((15, 15), (15, 15), (25, 30), (30, 40), (40, 60), (50, 80), (60, 120), (75, 170)),
    ((90, 220), (120, 330), (140, 470), (160, 620), (200, 750), (250, 900)),
    ((310, 1050), (380, 1130), (460, 1250), (1250, 1250)),
)
RATED_SIMPLE = (
    ((10, 15), (10, 15), (15, 15), (15, 25), (20, 35), (30, 60), (35, 95), (45, 150)),
    ((55, 180), (70, 270), (120, 405), (135, 535), (170, 645), (225, 810)),
    ((280, 945), (340, 1015), (415, 1250), (1250, 1250)),
)


def rating_name(i, rules):
    if rules == "BASEL":
        return LETTERS[i]
    return f"CQS{i + 1}" if i < 17 else "OTHER"


def sec_erba(t, rules, i):
    """The i-th rating from the best: CRE42.4 to 42.7, 42.13, 42.14; Art. 263(3) to (5), 264(3), (4)."""
    table = [x for row in (RATED_SIMPLE if t.get("simple") else RATED) for x in row]
    senior, thin = (x / 100 for x in table[i])
    if t.get("senior"):
        return max(senior, _floor(t, rules))
    thickness = min(t["detachment"] - t["attachment"], 0.5)
    return max(thin * (1 - thickness), senior, 0.15)  # not under a senior one


# --- Default risk ----------------------------------------------------------------------


def _net(exposures, key):
    """MAR22.29, 22.39; Art. 325z(3), 325ac(4); US .210(c)(2), (d)(2): what differs by its
    maturity only is netted, after the scaling by a maturity of 3 months to 1 year
    (MAR22.15 to 22.18)."""
    out = {}
    for x in exposures:
        scale = min(max(x["maturity"], 0.25), 1.0)
        amount, _ = out.get(key(x), (0.0, None))
        out[key(x)] = (amount + scale * x["value"], x)
    return out


def drc_non_ctp(exposures):
    """MAR22.27 to 22.35; Art. 325z, 325aa; US .210(c). The same everywhere."""
    nets = _net(exposures, lambda x: (x["pool"], x["tranche"]))
    out = {}
    for amount, x in nets.values():
        bucket = x["asset_class"] + ("/" + x["region"] if x.get("region") else "")
        out.setdefault(bucket, []).append((amount, 0.08 * x["risk_weight"]))
    charges = {}
    for bucket, jtds in out.items():
        gains = sum(j for j, _ in jtds if j > 0)
        losses = -sum(j for j, _ in jtds if j < 0)
        hbr = gains / (gains + losses) if gains + losses else 1.0
        charges[bucket] = max(
            sum(w * j * (1.0 if j > 0 else hbr) for j, w in jtds), 0.0
        )
    return charges, sum(charges.values())


def ctp_weight(x, rules):
    """MAR22.42, 22.43; Art. 325ad(1); US .210(d)(3)(iv)(D): the weight of the banking book
    for a tranche, of a name for the rest, in the US times its loss given default."""
    if "risk_weight" in x:
        return 0.08 * x["risk_weight"]
    if x.get("zero_weight"):  # MAR22.7, Art. 325y(2), US .210(b)(3)(iv)
        return 0.0
    if rules != "US":
        return names.WEIGHTS[rules][x["quality"]]
    lgd = 1.0 if x["quality"] == "DEFAULTED" else names.LGD[x["seniority"]]
    return names.WEIGHTS_US[x["bucket"]][x["quality"]] * lgd


def drc_ctp(exposures, rules):
    """MAR22.36 to 22.45; Art. 325ab to 325ad; US .210(d)."""
    nets = _net(exposures, lambda x: (x["index"], x["name"]))
    gains = sum(max(j, 0.0) for j, _ in nets.values())
    losses = sum(max(-j, 0.0) for j, _ in nets.values())
    hbr = (
        gains / (gains + losses) if gains + losses else 1.0
    )  # over the whole portfolio
    charges = {}
    for amount, x in nets.values():
        part = ctp_weight(x, rules) * amount * (1.0 if amount > 0 else hbr)
        charges[x["index"]] = charges.get(x["index"], 0.0) + part
    if rules == "UK":  # UK 325ad(3), as the formula is written
        charges = {b: max(c, 0.0) for b, c in charges.items()}
    total = sum(c if c > 0 else 0.5 * c for c in charges.values())
    return charges, max(total, 0.0)
