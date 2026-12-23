"""FRTB sensitivities-based method (delta, vega, curvature) from given sensitivities.

An independent reading of the primary texts, meant to check another implementation:
clarity first, no attention to speed. "MAR21.x" is the Basel text, "Art. 325x" the CRR,
"RTS 2022/2058" the liquid currencies and pairs, "2026/1221" the temporary EU relief.
Scope: GIRR, CSR non-securitisation, equity, commodity, FX.
"""

from math import exp, sqrt

CLASSES = ("GIRR", "CSR_NON_SEC", "EQUITY", "COMMODITY", "FX")
MEASURES = ("DELTA", "VEGA", "CURVATURE")
SCENARIOS = ("LOW", "MEDIUM", "HIGH")

# --- Readings of ambiguous EU passages: flip one to measure what it is worth -------------
# Bond and CDS curves of an issuer are distinct factors for delta, as MAR21.9(1) has it:
# EBA Q&A 2023_6746 on Art. 325ai. Written as True, from Art. 325m(1) alone (one factor per
# issuer and maturity), and changed when the Q&A was found.
EU_ONE_CURVE_PER_ISSUER = False
# Art. 325l(7) only lists implied volatilities of risk-free rates. True: also charge vega
# on inflation and cross-currency basis, as MAR21.8 FAQ4 has it.
EU_INFLATION_AND_BASIS_VEGA = False
# Vega of inflation and of the basis with another GIRR vega. True: the option maturities
# times the delta correlation of the two factors, the practice of the banks, which the
# maintainer chose. False: the option maturities alone, the letter of MAR21.93 and
# Art. 325ay(1), and what this file did first.
GIRR_VEGA_DELTA_CORRELATION = True
# Art. 325ah(1) Table 4 leaves the credit quality of bucket 9 blank, but bucket 13 takes the
# covered bonds of steps 4 to 6, so bucket 9 is read as steps 1 to 3. False: no category.
EU_BUCKET_9_IS_INVESTMENT_GRADE = True
# Art. 325av(2)-(3), 325ag(2): ERM II currency -> agreed fluctuation band (0.15 = standard).
# The texts give neither the members nor their bands, so this is an input, empty by default.
ERM_II_BANDS: dict[str, float] = {}
# Currencies RTS 2022/2058 Annex II pairs with USD, JPY, GBP and CHF but never with EUR:
# where one of them needs an ERM II rule and has no band above, stop rather than guess.
PRESUMED_ERM_II = {"DKK", "BGN", "HRK"}

# --- Prescribed tenors -------------------------------------------------------------------
# MAR21.8(1), Art. 325l(1)
GIRR_TENORS = (0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 10.0, 15.0, 20.0, 30.0)
# MAR21.9(1), Art. 325m(1)
CSR_TENORS = (0.5, 1.0, 3.0, 5.0, 10.0)
# MAR21.13(1)(b) starts at 0 years, Art. 325p(2) at 0.25 years
COMMODITY_TENORS = {"BASEL": (0.0,) + GIRR_TENORS, "EU": GIRR_TENORS}
# MAR21.8(4), 21.9(2), 21.12(2), 21.13(2), 21.14(2); Art. 325l(7), 325m(2), o(3), p(3), q(2)
VEGA_TENORS = (0.5, 1.0, 3.0, 5.0, 10.0)

# --- GIRR --------------------------------------------------------------------------------
# MAR21.42 Table 1, Art. 325ae(1) Table 3
GIRR_RW = dict(
    zip(
        GIRR_TENORS,
        (0.017, 0.017, 0.016, 0.013, 0.012, 0.011, 0.011, 0.011, 0.011, 0.011),
    )
)
GIRR_RW_FLAT = 0.016  # inflation and cross-currency basis: MAR21.43, Art. 325ae(2)
# MAR21.44 footnote 12; RTS 2022/2058 Annex I (via Art. 325ae(3) and 325bd(7)(b))
GIRR_LIQUID = {"EUR", "USD", "GBP", "AUD", "JPY", "SEK", "CAD"}
# MAR21.46 Table 2, in %, upper triangle by row. Basel prescribes these rounded figures;
# Art. 325af(2) prescribes the formula of footnote 13 itself, unrounded.
GIRR_TENOR_RHO = (
    (100.0, 97.0, 91.4, 81.1, 71.9, 56.6, 40.0, 40.0, 40.0, 40.0),
    (100.0, 97.0, 91.4, 86.1, 76.3, 56.6, 41.9, 40.0, 40.0),
    (100.0, 97.0, 94.2, 88.7, 76.3, 65.7, 56.6, 41.9),
    (100.0, 98.5, 95.6, 88.7, 82.3, 76.3, 65.7),
    (100.0, 98.0, 93.2, 88.7, 84.4, 76.3),
    (100.0, 97.0, 94.2, 91.4, 86.1),
    (100.0, 98.5, 97.0, 94.2),
    (100.0, 99.0, 97.0),
    (100.0, 98.5),
    (100.0,),
)

# --- CSR non-securitisation: bucket -> (risk weight, sector, is investment grade) --------
# Sectors: 0 sovereign, 1 local government, 2 financial, 3 basic materials, 4 consumer,
# 5 technology, 6 health care, 7 covered bonds, 8 other, 9 IG indices, 10 HY indices.
CSR_BUCKETS = {
    # MAR21.51 Table 3, MAR21.53 Table 4. Bucket 8 is 1.5% if rated AA- or higher (footnote
    # 17): positions carry no rating, so 2.5%.
    "BASEL": {
        "1": (0.005, 0, True),
        "2": (0.010, 1, True),
        "3": (0.050, 2, True),
        "4": (0.030, 3, True),
        "5": (0.030, 4, True),
        "6": (0.020, 5, True),
        "7": (0.015, 6, True),
        "8": (0.025, 7, True),
        "9": (0.020, 0, False),
        "10": (0.040, 1, False),
        "11": (0.120, 2, False),
        "12": (0.070, 3, False),
        "13": (0.085, 4, False),
        "14": (0.055, 5, False),
        "15": (0.050, 6, False),
        "16": (0.120, 8, None),
        "17": (0.015, 9, None),
        "18": (0.050, 10, None),
    },
    # Art. 325ah(1) Table 4. Bucket 1 counts as steps 1 to 3 (Art. 325aj(a)). Bucket 10 is
    # 1.5% in credit quality step 1: positions carry no quality, so the 2.5% of steps 2-3.
    "EU": {
        "1": (0.005, 0, True),
        "2": (0.005, 0, True),
        "3": (0.010, 1, True),
        "4": (0.050, 2, True),
        "5": (0.030, 3, True),
        "6": (0.030, 4, True),
        "7": (0.020, 5, True),
        "8": (0.015, 6, True),
        "9": (0.010, 7, True),  # see EU_BUCKET_9_IS_INVESTMENT_GRADE
        "10": (0.025, 7, True),
        "11": (0.020, 0, False),
        "12": (0.040, 1, False),
        "13": (0.120, 2, False),
        "14": (0.070, 3, False),
        "15": (0.085, 4, False),
        "16": (0.055, 5, False),
        "17": (0.050, 6, False),
        "18": (0.120, 8, None),
        "19": (0.015, 9, None),
        "20": (0.050, 10, None),
    },
}
# MAR21.57 Table 5 and Art. 325aj Table 5 (same figures), in %, strict upper triangle
CSR_SECTOR_GAMMA = (
    (75, 10, 20, 25, 20, 15, 10, 0, 45, 45),
    (5, 15, 20, 15, 10, 10, 0, 45, 45),
    (5, 15, 20, 5, 20, 0, 45, 45),
    (20, 25, 5, 5, 0, 45, 45),
    (25, 5, 15, 0, 45, 45),
    (5, 20, 0, 45, 45),
    (5, 0, 45, 45),
    (0, 45, 45),
    (0, 0),
    (75,),
)
CSR_OTHER = {"BASEL": "16", "EU": "18"}  # MAR21.56, Art. 325ai(2)

# --- Equity: bucket -> (spot risk weight, repo risk weight, correlation between names) ---
# Weights: MAR21.77 Table 10, Art. 325ap(1) Table 8. Correlations: MAR21.78(2), 325aq(2).
EQUITY_BUCKETS = {
    "1": (0.55, 0.0055, 0.15),
    "2": (0.60, 0.0060, 0.15),
    "3": (0.45, 0.0045, 0.15),
    "4": (0.55, 0.0055, 0.15),
    "5": (0.30, 0.0030, 0.25),
    "6": (0.35, 0.0035, 0.25),
    "7": (0.40, 0.0040, 0.25),
    "8": (0.50, 0.0050, 0.25),
    "9": (0.70, 0.0070, 0.075),
    "10": (0.50, 0.0050, 0.125),
    "11": (0.70, 0.0070, None),  # other sector: MAR21.79, Art. 325aq(5)
    "12": (0.15, 0.0015, 0.80),
    "13": (0.25, 0.0025, 0.80),
}

# --- Commodity: bucket -> (risk weight, correlation between commodities) -----------------
# MAR21.82 Table 11 and MAR21.83 Table 12; Art. 325as Table 9 and Art. 325at(3) Table 10
COMMODITY_BUCKETS = {
    "1": (0.30, 0.55),
    "2": (0.35, 0.95),
    "3": (0.60, 0.40),
    "4": (0.80, 0.80),
    "5": (0.40, 0.60),
    "6": (0.45, 0.65),
    "7": (0.20, 0.55),
    "8": (0.35, 0.45),
    "9": (0.25, 0.15),
    "10": (0.35, 0.40),
    "11": (0.50, 0.15),
}
# Art. 325as splits carbon out of bucket 3; Table 10 has no row 3a or 3b, but its row 3 is
# still named "electricity and carbon trading": 40%.
EU_CARBON_BUCKETS = {"3a": (0.40, 0.40), "3b": (0.60, 0.40)}

# --- FX ----------------------------------------------------------------------------------
FX_RW = 0.15  # MAR21.87, Art. 325av(1)
# MAR21.88 footnote 22: each of these against USD, plus the first-order crosses, hence any
# pair of them. RTS 2022/2058 Annex II lists every pair of the same twenty currencies...
FX_LIQUID = set(
    "USD EUR JPY GBP AUD CAD CHF MXN CNY NZD RUB HKD SGD TRY KRW SEK ZAR INR NOK BRL".split()
)
# ... and, in the EU only, these twelve pairs.
EU_EXTRA_LIQUID_PAIRS = {
    frozenset((a, b)) for a in ("USD", "JPY", "GBP", "CHF") for b in PRESUMED_ERM_II
}


def map_to_tenors(t, grid):
    """Linear interpolation onto the prescribed tenors, flat outside them.

    MAR21.8 footnote 3 and FAQ2, footnote 8, Art. 325l(1). A prescribed tenor maps to itself.
    """
    if t <= grid[0]:
        return [(grid[0], 1.0)]
    if t >= grid[-1]:
        return [(grid[-1], 1.0)]
    i = max(j for j, g in enumerate(grid) if g <= t)
    w = (t - grid[i]) / (grid[i + 1] - grid[i])
    return [(g, x) for g, x in ((grid[i], 1 - w), (grid[i + 1], w)) if x > 0]


def erm_band(ccy):
    """Agreed ERM II band of a currency, None if it is not in the mechanism."""
    if ccy in PRESUMED_ERM_II and ccy not in ERM_II_BANDS:
        raise ValueError(f"{ccy}: give its ERM II band in ERM_II_BANDS (Art. 325av)")
    return ERM_II_BANDS.get(ccy)


def risk_factors(p, eu):
    """The prescribed risk factors a delta or vega position loads: [(key, share), ...]."""
    cls, factor, name = p["risk_class"], p.get("factor", ""), p.get("name", "")
    if p["measure"] == "VEGA":
        maturities = map_to_tenors(p["tenor"], VEGA_TENORS)
        if cls == "GIRR":
            # No curve dimension: MAR21.8(4); in Art. 325l(7) other rates are other factors,
            # but Art. 325ay(1) correlates them at 100%, which gives the same figure.
            if factor == "YIELD":
                residual = map_to_tenors(p["underlying_tenor"], VEGA_TENORS)
                return [
                    ((t, u, None), x * y) for t, x in maturities for u, y in residual
                ]
            if factor not in ("INFLATION", "XCCY"):
                raise ValueError(f"unknown GIRR factor {factor!r}")
            if eu and not EU_INFLATION_AND_BASIS_VEGA:
                return []
            # MAR21.8 FAQ4. The factor as in delta; it only matters for the correlation.
            flat = (factor, "" if eu and factor == "INFLATION" else name, None)
            if not GIRR_VEGA_DELTA_CORRELATION:
                flat = None
            return [((t, None, flat), x) for t, x in maturities]
        if cls == "EQUITY" and factor == "REPO":
            return []  # MAR21.12(2)(b), Art. 325o(3)
        # Name and option maturity only: MAR21.94 FAQ1; Art. 325m(2), 325o(3), 325p(3)
        return [((name, t), x) for t, x in maturities]
    if cls == "GIRR":
        if factor == "YIELD":
            tenors = map_to_tenors(p["tenor"], GIRR_TENORS)
            return [((factor, name, t), x) for t, x in tenors]
        if factor == "INFLATION":
            # Distinct curves at 99.90% in MAR21.47 FAQ1; one net number in Art. 325l(5)
            return [((factor, "" if eu else name, None), 1.0)]
        if factor == "XCCY" and name in ("USD", "EUR"):  # MAR21.8(3), Art. 325l(6)
            return [((factor, name, None), 1.0)]
    elif cls == "CSR_NON_SEC" and factor in ("BOND", "CDS"):
        curve = name if eu and EU_ONE_CURVE_PER_ISSUER else factor
        return [((name, t, curve), x) for t, x in map_to_tenors(p["tenor"], CSR_TENORS)]
    elif cls == "EQUITY" and factor in ("SPOT", "REPO"):
        return [((name, factor), 1.0)]
    elif cls == "COMMODITY":
        tenors = map_to_tenors(p["tenor"], COMMODITY_TENORS["EU" if eu else "BASEL"])
        return [((name, t, p.get("location", "")), x) for t, x in tenors]
    elif cls == "FX":
        return [((), 1.0)]  # one factor per bucket: MAR21.86, Art. 325q(1)
    raise ValueError(f"unknown {cls} delta factor {factor!r} {name!r}")


def commodity_bucket(bucket, eu):
    return ({**COMMODITY_BUCKETS, **EU_CARBON_BUCKETS} if eu else COMMODITY_BUCKETS)[
        bucket
    ]


def risk_weight(cls, measure, bucket, key, eu, reporting):
    if measure == "VEGA":
        # MAR21.92 Table 13 and FAQ1, Art. 325ax(2) Table 1
        return 1.0 if cls != "EQUITY" or bucket in ("9", "10", "11") else 0.7778
    if cls == "GIRR":
        rw = GIRR_RW[key[2]] if key[0] == "YIELD" else GIRR_RW_FLAT
        # MAR21.44 (option of the bank, taken), Art. 325ae(3) (mandatory)
        liquid = bucket in GIRR_LIQUID or bucket == reporting
        if eu and not liquid:
            liquid = erm_band(bucket) is not None  # Art. 325bd(5a)
        return rw / sqrt(2) if liquid else rw
    if cls == "CSR_NON_SEC":
        return CSR_BUCKETS["EU" if eu else "BASEL"][bucket][0]
    if cls == "EQUITY":
        return EQUITY_BUCKETS[bucket][0 if key[1] == "SPOT" else 1]
    if cls == "COMMODITY":
        return commodity_bucket(bucket, eu)[0]
    pair = {bucket, reporting}
    if eu and "EUR" in pair:
        band = erm_band(next(iter(pair - {"EUR"})))
        if band is not None:  # Art. 325av(2)(a), and (3) for a narrower band
            return band if band < 0.15 else FX_RW / 3
    # MAR21.88 (option of the bank, taken), Art. 325av(4) (mandatory)
    liquid = pair <= FX_LIQUID or (eu and pair in EU_EXTRA_LIQUID_PAIRS)
    return FX_RW / sqrt(2) if liquid else FX_RW


def maturity_rho(alpha, s, t):
    """exp(-alpha |s - t| / min(s, t)): MAR21.46 fn 13, MAR21.93, Art. 325af(2), 325ay(1)."""
    return exp(-alpha * abs(s - t) / min(s, t))


def name_rho(cls, bucket, same_name, eu):
    """Correlation between two issuers or commodities of a bucket."""
    if same_name:
        return 1.0
    if cls == "CSR_NON_SEC":  # MAR21.54(1), MAR21.55(1), Art. 325ai(1)
        return 0.80 if bucket in (("19", "20") if eu else ("17", "18")) else 0.35
    if cls == "EQUITY":
        return EQUITY_BUCKETS[bucket][2]
    if cls == "COMMODITY":
        return commodity_bucket(bucket, eu)[1]
    return 1.0  # FX: a single underlying per bucket


def delta_rho(cls, bucket, k, l, eu, relief):
    if cls == "GIRR":
        kinds = {k[0], l[0]}
        if "XCCY" in kinds:
            return 0.0  # MAR21.49, Art. 325af(5)
        if kinds == {"INFLATION", "YIELD"}:
            return 0.40  # MAR21.48, Art. 325af(4)
        curve = 1.0 if k[1] == l[1] else 0.999  # MAR21.45, 21.47, Art. 325af(1), (3)
        if kinds == {"INFLATION"} or k[2] == l[2]:
            return curve
        if eu:
            return curve * max(maturity_rho(0.03, k[2], l[2]), 0.40)  # Art. 325af(2)
        i, j = sorted((GIRR_TENORS.index(k[2]), GIRR_TENORS.index(l[2])))
        return curve * GIRR_TENOR_RHO[i][j - i] / 100
    rho = name_rho(cls, bucket, k[0] == l[0], eu)
    if cls == "CSR_NON_SEC":  # MAR21.54, 21.55, Art. 325ai(1)
        return rho * (1.0 if k[1] == l[1] else 0.65) * (1.0 if k[2] == l[2] else 0.999)
    if cls == "EQUITY":  # MAR21.78, Art. 325aq
        return rho * (1.0 if k[1] == l[1] else 0.999)
    # Commodity: MAR21.83, Art. 325at(2)
    tenor = 1.0 if k[1] == l[1] else 0.99
    if relief and bucket == "3a":
        tenor = min(tenor / 0.991, 1.0)  # 2026/1221, Art. 495r; the cap is ours
    return rho * tenor * (1.0 if k[2] == l[2] else 0.999)


def vega_rho(cls, bucket, k, l, eu):
    if cls == "GIRR":  # MAR21.93, Art. 325ay(1); no residual maturity for flat factors
        rho = maturity_rho(0.01, k[0], l[0])
        flat = k[1] is None or l[1] is None
        if not flat:
            return rho * maturity_rho(0.01, k[1], l[1])
        if not GIRR_VEGA_DELTA_CORRELATION:
            return rho
        # The curve of the yield does not matter: 40 % or 0 % with any.
        i, j = (x[2] or ("YIELD", "", None) for x in (k, l))
        return rho if i == j else rho * delta_rho(cls, bucket, i, j, eu, False)
    # MAR21.94, Art. 325ay(2)
    return name_rho(cls, bucket, k[0] == l[0], eu) * maturity_rho(0.01, k[1], l[1])


def gamma(cls, b, c, eu):
    """Delta (and vega: MAR21.95, Art. 325ay(3)) correlation between two buckets."""
    if cls == "GIRR":
        if eu and "EUR" in (b, c):
            band = erm_band(c if b == "EUR" else b)
            if band is not None and band < 0.15:
                return 0.80  # Art. 325ag(2)
        return 0.50  # MAR21.50, Art. 325ag(1)
    if cls == "CSR_NON_SEC":
        (_, sb, ib), (_, sc, ic) = (
            CSR_BUCKETS["EU" if eu else "BASEL"][x] for x in (b, c)
        )
        if eu and not EU_BUCKET_9_IS_INVESTMENT_GRADE:
            ib, ic = (None if x == "9" else q for x, q in ((b, ib), (c, ic)))
        i, j = sorted((sb, sc))
        sector = 1.0 if i == j else CSR_SECTOR_GAMMA[i][j - i - 1] / 100
        if not eu:  # MAR21.57(1): 50% only within buckets 1 to 15
            rating = 0.5 if None not in (ib, ic) and ib != ic else 1.0
        elif 8 in (sb, sc):
            rating = 1.0  # Art. 325aj(b)
        else:  # Art. 325aj(a), (c), (d): an index has the quality its name says
            qb, qc = ({9: True, 10: False}.get(s, q) for s, q in ((sb, ib), (sc, ic)))
            rating = 1.0 if qb is not None and qb == qc else 0.5
        return rating * sector
    if cls == "EQUITY":  # MAR21.80, Art. 325ar
        indices = (b in ("12", "13")) + (c in ("12", "13"))
        return 0.0 if "11" in (b, c) else (0.15, 0.45, 0.75)[indices]
    if cls == "COMMODITY":  # MAR21.85, Art. 325au (3a and 3b read as within 1 to 10)
        return 0.0 if "11" in (b, c) else 0.20
    return 0.60  # FX: MAR21.89, Art. 325aw


def scenario(corr, name):
    """MAR21.6, Art. 325h(2)."""
    if name == "HIGH":
        return min(1.25 * corr, 1.0)
    return max(2 * corr - 1, 0.75 * corr) if name == "LOW" else corr


def cross_sum(x, corr):
    """Sum over ordered pairs of distinct keys of corr(k, l) x_k x_l."""
    return sum(corr(k, l) * x[k] * x[l] for k in x for l in x if k != l)


def linear_charge(buckets, rho, gam, others):
    """Delta or vega of a risk class: MAR21.4(4)-(5), Art. 325f(7)-(8)."""
    kb, sb = {}, {}
    for b, ws in buckets.items():
        sb[b] = sum(ws.values())
        if b == others:  # MAR21.56(1), MAR21.79(1), Art. 325ai(2), 325aq(5)
            kb[b] = sum(abs(x) for x in ws.values())
        else:
            square = sum(x * x for x in ws.values())
            square += cross_sum(ws, lambda k, l: rho(b, k, l))
            kb[b] = sqrt(max(square, 0.0))
    squares = sum(k * k for k in kb.values())
    total = squares + cross_sum(sb, gam)
    if total < 0:
        sb = {b: max(min(s, kb[b]), -kb[b]) for b, s in sb.items()}
        total = squares + cross_sum(sb, gam)
    return sqrt(max(total, 0.0))  # this last floor is not in the texts


def curvature_charge(buckets, rho, gam, others):
    """Curvature of a risk class: MAR21.5(3)-(4), Art. 325g(4)-(6)."""

    def cross(x, corr):  # psi: a pair of two negative numbers does not count
        return cross_sum(x, lambda k, l: 0.0 if x[k] < 0 and x[l] < 0 else corr(k, l))

    kb, sb = {}, {}
    for b, cvr in buckets.items():
        k_side, s_side = [], []
        for side in (0, 1):  # up, down
            x = {k: v[side] for k, v in cvr.items()}
            if b == others:  # MAR21.56(2), MAR21.79(2), Art. 325g(5)
                k_side.append(sum(max(v, 0.0) for v in x.values()))
            else:
                square = sum(max(v, 0.0) ** 2 for v in x.values())
                square += cross(x, lambda k, l: rho(b, k, l))
                k_side.append(sqrt(max(square, 0.0)))
            s_side.append(sum(x.values()))
        kb[b] = max(k_side)
        up = k_side[0] > k_side[1] or (k_side[0] == k_side[1] and s_side[0] > s_side[1])
        sb[b] = s_side[0] if up else s_side[1]
    return sqrt(max(sum(k * k for k in kb.values()) + cross(sb, gam), 0.0))


def check_bucket(p, eu, reporting):
    """The bucket of a position, validated (FX vega: the two codes in alphabetical order)."""
    cls, b = p["risk_class"], str(p["bucket"])
    if cls not in CLASSES or p["measure"] not in MEASURES:
        raise ValueError(f"out of scope: {cls} {p['measure']}")
    if cls == "FX" and p["measure"] == "VEGA":
        pair = sorted(b.split("_"))
        if len(pair) != 2 or pair[0] == pair[1]:
            raise ValueError(f"not a currency pair: {b}")
        return "_".join(pair)
    if cls == "FX" and b == reporting:
        raise ValueError("no FX risk on the reporting currency")
    known = {
        "CSR_NON_SEC": CSR_BUCKETS["EU" if eu else "BASEL"],
        "EQUITY": EQUITY_BUCKETS,
        "COMMODITY": {**COMMODITY_BUCKETS, **(EU_CARBON_BUCKETS if eu else {})},
    }
    if cls in known and b not in known[cls]:
        raise ValueError(f"unknown {cls} bucket {b}")
    return b


def sbm(positions: list[dict], rules: str, reporting_currency: str) -> dict:
    if rules not in ("BASEL", "EU", "EU_RELIEF"):
        raise ValueError(f"unknown rules {rules}")
    eu, relief = rules != "BASEL", rules == "EU_RELIEF"

    # Net sensitivities (MAR21.4(2), Art. 325f(5)) and net CVR (MAR21.5(2), Art. 325g(1))
    net = {(c, m): {} for c in CLASSES for m in MEASURES}
    for p in positions:
        bucket = check_bucket(p, eu, reporting_currency)
        cls, measure, factor = p["risk_class"], p["measure"], p.get("factor", "")
        if measure == "CURVATURE":
            if factor in ("INFLATION", "XCCY", "REPO"):
                continue  # no curvature: MAR21.8(5)(b), 21.12(3)(b), Art. 325l(9), 325o(4)
            # One factor per currency, issuer or commodity: MAR21.8(5)(a), 21.9(3), 21.13(3)
            key = p["name"] if cls in ("CSR_NON_SEC", "EQUITY", "COMMODITY") else ""
            # MAR21.98, Art. 325q(5)
            scalar = 1.5 if cls == "FX" and p.get("fx_no_reporting_currency") else 1.0
            up, down = net[cls, measure].setdefault(bucket, {}).get(key, (0.0, 0.0))
            cvr = (up + p["cvr_up"] / scalar, down + p["cvr_down"] / scalar)
            net[cls, measure][bucket][key] = cvr
            continue
        for key, share in risk_factors(p, eu):
            factors = net[cls, measure].setdefault(bucket, {})
            factors[key] = factors.get(key, 0.0) + share * p["amount"]

    scenarios = {s: {c: {} for c in CLASSES} for s in SCENARIOS}
    for (cls, measure), buckets in net.items():
        others = {
            "CSR_NON_SEC": CSR_OTHER["EU" if eu else "BASEL"],
            "EQUITY": "11",
        }.get(cls)
        if measure != "CURVATURE":
            buckets = {
                b: {
                    k: s * risk_weight(cls, measure, b, k, eu, reporting_currency)
                    for k, s in factors.items()
                }
                for b, factors in buckets.items()
            }
        for s in SCENARIOS:

            def rho(b, k, l):
                if measure == "DELTA":
                    return scenario(delta_rho(cls, b, k, l, eu, relief), s)
                if measure == "VEGA":
                    return scenario(vega_rho(cls, b, k, l, eu), s)
                # Squared before the scenario is applied: MAR21.100, Art. 325ay(5)
                return scenario(name_rho(cls, b, k == l, eu) ** 2, s)

            def gam(b, c):  # squared for curvature: MAR21.101, Art. 325ay(5)
                g = gamma(cls, b, c, eu)
                return scenario(g**2 if measure == "CURVATURE" else g, s)

            charge = curvature_charge if measure == "CURVATURE" else linear_charge
            scenarios[s][cls][measure] = charge(buckets, rho, gam, others)

    # MAR21.7, Art. 325h(3)-(4); multiplier: 2026/1221, Art. 495s(1)
    totals = {s: sum(sum(m.values()) for m in scenarios[s].values()) for s in SCENARIOS}
    requirement = max(totals.values()) * (0.9 if relief else 1.0)
    return {"scenarios": scenarios, "totals": totals, "requirement": requirement}
