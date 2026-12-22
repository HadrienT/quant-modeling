"""FRTB standardised approach: default risk charge (non-securitisations) and
residual risk add-on. Independent reference, written from the texts alone.

Sources, cited in the comments:
  MAR22.x, MAR23.x   Basel Framework, chapters MAR22 and MAR23
  CRR Art. n         Regulation (EU) No 575/2013, Articles 325u to 325y
  2022/2257          Delegated Regulation on the gross jump-to-default amounts
  2022/2328          Delegated Regulation on the instruments with residual risks
  2026/1221          Delegated Regulation inserting Articles 495p and 495q

The comments marked READING show where the text is ambiguous or silent.
"""

import math

RULE_SETS = ("BASEL", "EU", "EU_RELIEF")

# ---------------------------------------------------------------------------
# Default risk charge: parameters
# ---------------------------------------------------------------------------

# MAR22.22; CRR Art. 325y(3).
BUCKETS = ("CORPORATE", "SOVEREIGN", "LOCAL_GOVERNMENT")

# MAR22.12(1) to (3); CRR Art. 325w(3) for debt, Art. 325w(6) for equity.
LGD = {"COVERED": 0.25, "SENIOR": 0.75, "NON_SENIOR": 1.00, "EQUITY": 1.00}

# Most to least senior, for MAR22.19(1) and CRR Art. 325x(1).
RANK = {"COVERED": 0, "SENIOR": 1, "NON_SENIOR": 2, "EQUITY": 3}

# MAR22.24, Table 2.
WEIGHTS_BASEL = {
    "AAA": 0.005,
    "AA": 0.02,
    "A": 0.03,
    "BBB": 0.06,
    "BB": 0.15,
    "B": 0.30,
    "CCC": 0.50,
    "UNRATED": 0.15,
    "DEFAULTED": 1.00,
}

# CRR Art. 325y(1), Table 2.
WEIGHTS_EU = {
    "CQS1": 0.005,
    "CQS2": 0.03,
    "CQS3": 0.06,
    "CQS4": 0.15,
    "CQS5": 0.30,
    "CQS6": 0.50,
    "UNRATED": 0.15,
    "DEFAULTED": 1.00,
}

# MAR22.7; CRR Art. 325y(2).
ZERO_WEIGHT = 0.0

# MAR22.15 and CRR Art. 325x(2), (3): no scaling at one year or more.
CAPITAL_HORIZON = 1.0

# MAR22.18; CRR Art. 325x(3).
MATURITY_FLOOR = 0.25

# MAR22.16 ("more than one year or three months"); CRR Art. 325x(4) ("one year
# or three months"). More than one year and one year have the same scaling.
CASH_EQUITY_MATURITIES = {"ONE_YEAR": 1.0, "THREE_MONTHS": 0.25}

# 2026/1221, Art. 495q(b).
RELIEF_EQUITY_DERIVATIVE_MATURITY = 0.25

# READING. CRR Art. 325x(3) sets the floor of three months "where no offsetting
# is possible". Art. 325x(2)(b), for offsetting exposures, multiplies by the
# ratio of the maturity to one year and has no floor. False is the letter of
# the text, and what this file did first. True applies the floor everywhere,
# as MAR22.18 does: EBA Q&A 2024_7129, found by a reviewer, requires it.
EU_FLOOR_WHEN_OFFSETTING = True

# Amounts of each kind of position (interface).
AMOUNTS = {
    "BOND": ("face", "value"),
    "CDS": ("notional", "value"),
    "EQUITY": ("value",),
    "EQUITY_DERIVATIVE": ("value", "value_at_zero"),
    "DEBT_DERIVATIVE": ("value", "value_zero_recovery", "value_lgd_recovery"),
    "UNLINKED": ("value", "value_at_default"),
}
COMMON_FIELDS = ("obligor", "bucket", "quality", "seniority", "kind")


# ---------------------------------------------------------------------------
# Checks on the inputs
# ---------------------------------------------------------------------------


def _number(record, name):
    x = record.get(name)
    if isinstance(x, bool) or not isinstance(x, (int, float)) or not math.isfinite(x):
        raise ValueError(f"{name}: a finite number is expected, got {x!r}")
    return float(x)


def _flag(record, name):
    x = record.get(name, False)
    if not isinstance(x, bool):
        raise ValueError(f"{name}: a boolean is expected, got {x!r}")
    return x


def _choice(value, allowed, name):
    if not isinstance(value, str) or value not in allowed:
        raise ValueError(f"{name}: {value!r} is not one of {sorted(allowed)}")
    return value


def _check_position(p, weights):
    if not isinstance(p, dict):
        raise ValueError("a position must be a dict")
    kind = _choice(p.get("kind"), AMOUNTS, "kind")
    if not isinstance(p.get("obligor"), str) or not p["obligor"]:
        raise ValueError("obligor: a non-empty string is expected")
    _choice(p.get("bucket"), BUCKETS, "bucket")
    _choice(p.get("quality"), weights, "quality")
    seniority = _choice(p.get("seniority"), RANK, "seniority")
    _flag(p, "zero_weight")

    known = COMMON_FIELDS + AMOUNTS[kind]
    known += ("zero_weight", "maturity", "hedged_maturity")
    for name in p:
        if name not in known:
            raise ValueError(f"unknown field {name!r} for a position {kind}")

    if kind in ("EQUITY", "EQUITY_DERIVATIVE") and seniority != "EQUITY":
        raise ValueError(f"{kind}: the seniority must be EQUITY")
    if kind in ("BOND", "CDS", "DEBT_DERIVATIVE") and seniority == "EQUITY":
        raise ValueError(f"{kind}: a debt instrument cannot have seniority EQUITY")

    if kind == "EQUITY":
        if p.get("maturity") is not None:
            raise ValueError("a cash equity has no maturity")
        if p.get("hedged_maturity") is not None:
            if _number(p, "hedged_maturity") < 0.0:
                raise ValueError("hedged_maturity is negative")
    else:
        if _number(p, "maturity") < 0.0:
            raise ValueError("maturity is negative")
        if p.get("hedged_maturity") is not None:
            raise ValueError("hedged_maturity is for a cash equity only")


# ---------------------------------------------------------------------------
# Gross jump-to-default
# ---------------------------------------------------------------------------


def _jtd(is_long, lgd, notional, pnl, adjustment=0.0):
    """MAR22.11 and CRR Art. 325w(1), (2) and (5).

    The notional is positive for a long, negative for a short (MAR22.13; CRR
    Art. 325w(2)). A gain enters pnl with a plus sign, a loss with a minus sign.
    The result is >= 0 for a long and <= 0 for a short.
    """
    amount = lgd * notional + pnl + adjustment
    return max(amount, 0.0) if is_long else min(amount, 0.0)


def _gross_jtd(p):
    """Signed gross JTD of one exposure (MAR22.9: exposure by exposure)."""
    kind = p["kind"]
    lgd = LGD[p["seniority"]]
    value = _number(p, "value")

    if kind == "BOND":
        # Notional = face value: MAR22.14(1); CRR Art. 325w(4)(a).
        # P&L = market value - notional: MAR22.11(2); 2022/2257 Art. 1(1).
        # No adjustment: CRR Art. 325w(1) reserves it for derivatives.
        face = _number(p, "face")
        if face == 0.0 or face * value < 0.0:
            raise ValueError("BOND: face must be non-zero, value of the same sign")
        return _jtd(face > 0.0, lgd, face, value - face)

    if kind == "CDS":
        # MAR22.14(2) and Table 1: the notional is that of the contract, the
        # bond-equivalent market value is notional + mark to market, so the P&L
        # is the signed mark to market. Table 1 writes "- MtM" because there the
        # MtM is an absolute value and the position has a loss.
        # 2022/2257 gives the same amount. Protection sold, senior debt:
        # V_F = -N, V_D = -LGD.N, notional = (V_D - V_F) / (1 - LGD) = N,
        # P&L = V_A - N, adjustment = -V_F = N. Sum: LGD.N + V_A.
        notional = _number(p, "notional")
        if notional == 0.0:
            raise ValueError("CDS: the notional must be non-zero")
        return _jtd(notional > 0.0, lgd, notional, value)

    if kind == "EQUITY":
        # Notional = fair value: CRR Art. 325w(5), so the P&L is zero.
        # LGD of 100 %: MAR22.12(1); CRR Art. 325w(6).
        return _jtd(value > 0.0, lgd, value, 0.0)

    if kind == "EQUITY_DERIVATIVE":
        # Notional = 0: 2022/2257 Art. 3(2). P&L = V_A: Art. 1(1).
        # Adjustment = -V_F: Art. 1(3), V_F after a full loss on the equity.
        # Basel: difference of value on default with zero recovery, FAQ1 of
        # MAR22.5 and MAR22.11. Long if default is a loss: MAR22.10; CRR
        # Art. 325v(1)(a), (b).
        v_f = _number(p, "value_at_zero")
        return _jtd(value - v_f > 0.0, lgd, 0.0, value, -v_f)

    if kind == "DEBT_DERIVATIVE":
        v_f = _number(p, "value_zero_recovery")
        v_d = _number(p, "value_lgd_recovery")
        # READING. The direction is that of the result of a default with zero
        # recovery (the "full loss on the underlying" of CRR Art. 325w(1)); the
        # amount is then floored at zero. A bond or a CDS represented as a
        # derivative gets the same JTD as with kind BOND or CDS, and a sold put
        # is always long (MAR22.10) even if its strike is below the recovery.
        is_long = value - v_f > 0.0
        if p["seniority"] == "NON_SENIOR":
            # 2022/2257 Art. 3(1)(b).
            notional = 0.0
        else:
            # 2022/2257 Art. 3(1)(a). Long: (V_D - V_F) / (1 - LGD). Short:
            # (V_F - V_D) / (1 - LGD), entered with a negative sign as CRR
            # Art. 325w(2) requires. The signed notional is thus the same.
            notional = (v_d - v_f) / (1.0 - lgd)
        # P&L: 2022/2257 Art. 1(1). Adjustment: Art. 1(2).
        # Basel has no general formula, but this one gives MAR22.14 Table 1 for
        # the CDS, the sold put and the bought call.
        return _jtd(is_long, lgd, notional, value - notional, -v_f)

    # UNLINKED. V_A less the value given default, without LGD: 2022/2257
    # Art. 2(1), for CRR Art. 325w(7); MAR22.12(4). When the obligor is already
    # in default and the value shows it, the two values are equal and the JTD is
    # zero (Art. 2(2)).
    loss = value - _number(p, "value_at_default")
    return loss


# ---------------------------------------------------------------------------
# Maturity scaling and offsetting
# ---------------------------------------------------------------------------


def _maturity(p, rules, cash_equity_maturity, equity_derivatives_at_three_months):
    if p["kind"] == "EQUITY":
        # 2026/1221 Art. 495q(a): the maturity of the derivative hedged. The
        # other rule sets have no such option, the field is ignored there.
        if rules == "EU_RELIEF" and p.get("hedged_maturity") is not None:
            return _number(p, "hedged_maturity")
        return CASH_EQUITY_MATURITIES[cash_equity_maturity]
    # 2026/1221 Art. 495q(b).
    if p["kind"] == "EQUITY_DERIVATIVE" and equity_derivatives_at_three_months:
        return RELIEF_EQUITY_DERIVATIVE_MATURITY
    # Maturity of the derivative, not of its underlying: MAR22.17; CRR
    # Art. 325x(4).
    return _number(p, "maturity")


def _scale(maturity, rules, offsetting_possible):
    """MAR22.15, MAR22.18; CRR Art. 325x(2) and (3)."""
    if maturity >= CAPITAL_HORIZON:
        return 1.0
    if rules != "BASEL" and offsetting_possible and not EU_FLOOR_WHEN_OFFSETTING:
        return maturity / CAPITAL_HORIZON
    return max(maturity, MATURITY_FLOOR) / CAPITAL_HORIZON


def _may_offset(short_rank, long_rank):
    """The short has the same or a lower seniority than the long: MAR22.19(1);
    CRR Art. 325x(1)."""
    return short_rank >= long_rank


def _net_obligor(exposures, rules):
    """Net the exposures to one obligor (dicts jtd, rank, maturity, weight).

    Returns the net longs and the net shorts, lists of (amount > 0, weight).
    """
    longs = [dict(e, amount=e["jtd"]) for e in exposures if e["jtd"] > 0.0]
    shorts = [dict(e, amount=-e["jtd"]) for e in exposures if e["jtd"] < 0.0]

    # Each exposure is scaled by its own maturity (MAR22.19(2), MAR22.20; CRR
    # Art. 325x(2)(b)), before the offsetting (MAR22.15, footnote 1).
    for e in longs:
        possible = any(_may_offset(s["rank"], e["rank"]) for s in shorts)
        e["amount"] *= _scale(e["maturity"], rules, possible)
    for e in shorts:
        possible = any(_may_offset(e["rank"], x["rank"]) for x in longs)
        e["amount"] *= _scale(e["maturity"], rules, possible)

    # READING. The texts do not say how to pair several longs and shorts. All
    # that may be offset is offset. The most junior long, which the fewest
    # shorts may offset, is served first: every short that may offset it may
    # also offset the more senior longs, so the total offset is the largest one.
    # A long takes the shorts of its own seniority first, then the junior ones.
    ranks = range(len(RANK))
    long_total = [sum(e["amount"] for e in longs if e["rank"] == r) for r in ranks]
    short_total = [sum(e["amount"] for e in shorts if e["rank"] == r) for r in ranks]
    long_left = list(long_total)
    short_left = list(short_total)
    for i in reversed(ranks):
        for j in ranks:
            if _may_offset(j, i):
                offset = min(long_left[i], short_left[j])
                long_left[i] -= offset
                short_left[j] -= offset

    # READING. What is left at one seniority is shared pro rata between its
    # exposures. This matters only if their risk weights differ (zero_weight or
    # quality set on some exposures of the obligor and not on others).
    def residuals(side, left, total):
        return [
            (e["amount"] * left[e["rank"]] / total[e["rank"]], e["weight"])
            for e in side
            if total[e["rank"]] > 0.0
        ]

    return (
        residuals(longs, long_left, long_total),
        residuals(shorts, short_left, short_total),
    )


# ---------------------------------------------------------------------------
# Default risk charge
# ---------------------------------------------------------------------------


def drc(
    positions,
    rules,
    *,
    cash_equity_maturity="ONE_YEAR",
    equity_derivatives_at_three_months=False,
):
    """Default risk charge of non-securitisations, see INTERFACE.md."""
    _choice(rules, RULE_SETS, "rules")
    _choice(cash_equity_maturity, CASH_EQUITY_MATURITIES, "cash_equity_maturity")
    if not isinstance(equity_derivatives_at_three_months, bool):
        raise ValueError("equity_derivatives_at_three_months: a boolean is expected")
    if equity_derivatives_at_three_months and rules != "EU_RELIEF":
        raise ValueError("only Art. 495q(b) puts equity derivatives at three months")
    weights = WEIGHTS_BASEL if rules == "BASEL" else WEIGHTS_EU

    bucket_of = {}
    exposures_of = {}
    for p in positions:
        _check_position(p, weights)
        obligor = p["obligor"]
        if bucket_of.setdefault(obligor, p["bucket"]) != p["bucket"]:
            raise ValueError(f"obligor {obligor!r} is in two buckets")
        exposures_of.setdefault(obligor, []).append(
            {
                "jtd": _gross_jtd(p),
                "rank": RANK[p["seniority"]],
                "maturity": _maturity(
                    p, rules, cash_equity_maturity, equity_derivatives_at_three_months
                ),
                # MAR22.7; CRR Art. 325y(2). It replaces the weight of Table 2.
                "weight": (
                    ZERO_WEIGHT if _flag(p, "zero_weight") else weights[p["quality"]]
                ),
            }
        )

    result = {}
    for bucket in BUCKETS:
        net_longs, net_shorts = [], []
        for obligor, exposures in exposures_of.items():
            if bucket_of[obligor] == bucket:
                more_longs, more_shorts = _net_obligor(exposures, rules)
                net_longs += more_longs
                net_shorts += more_shorts

        # Simple sums, not risk-weighted, over all credit qualities: MAR22.23;
        # CRR Art. 325y(4). Exposures with a zero weight are in these sums,
        # since no text takes them out.
        total_long = sum(amount for amount, _ in net_longs)
        total_short = sum(amount for amount, _ in net_shorts)
        # READING. The ratio is 0 / 0 for an empty bucket; 0 is returned.
        total = total_long + total_short
        ratio = total_long / total if total > 0.0 else 0.0

        # MAR22.25; CRR Art. 325y(4).
        weighted_long = sum(amount * weight for amount, weight in net_longs)
        weighted_short = sum(amount * weight for amount, weight in net_shorts)
        result[bucket] = {
            "long": float(total_long),
            "short": float(total_short),
            "hedge_benefit_ratio": ratio,
            "requirement": max(weighted_long - ratio * weighted_short, 0.0),
        }

    # Simple sum over the buckets: MAR22.26; CRR Art. 325y(5).
    requirement = float(sum(b["requirement"] for b in result.values()))
    return {"requirement": requirement, "buckets": result}


# ---------------------------------------------------------------------------
# Residual risk add-on
# ---------------------------------------------------------------------------

# MAR23.3, footnote 1 and FAQ1; CRR Art. 325u(2)(a) with 2022/2328 Art. 1.
# OTHER_EXOTIC: any other underlying that meets the definition.
EXOTIC_REASONS = {
    "LONGEVITY",
    "WEATHER",
    "NATURAL_DISASTER",
    "FUTURE_REALISED_VOLATILITY",
    "OTHER_EXOTIC",
}

# MAR23.4 and MAR23.5; CRR Art. 325u(2)(b) with 2022/2328 Art. 2 and Annex.
OTHER_REASONS = {
    "PATH_DEPENDENT",  # MAR23.5(1); Annex 1
    "FORWARD_START",  # MAR23.4(1); Annex 2
    "COMPOUND",  # MAR23.4(1); Annex 3
    "DISCONTINUOUS",  # MAR23.5(1), digital options; Annex 4
    "HOLDER_MODIFIES_TERMS",  # MAR23.4(1); Annex 5
    "BERMUDAN",  # MAR23.5(2), MAR23.4 FAQ1; Annex 6
    "QUANTO",  # MAR23.5(2); Annex 7
    "MULTI_UNDERLYING",  # MAR23.5(2); Annex 8
    "SAME_CURRENCY_CMS_SPREAD",  # MAR23.5(2), spread options; Annex 8
    "BEHAVIOURAL",  # MAR23.5(3); Annex 9
    "CORRELATION_TRADING",  # MAR23.4(2); CRR Art. 325u(2)(b)(ii)
}

# MAR23.8(2)(a) and (b); CRR Art. 325u(3)(a) and (b).
WEIGHT_EXOTIC = 0.01
WEIGHT_OTHER = 0.001

# 2026/1221 Art. 495p(a), (b) and (c): multiplier of 0.
RELIEF_REASONS = {
    "FUTURE_REALISED_VOLATILITY",
    "BERMUDAN",
    "SAME_CURRENCY_CMS_SPREAD",
}

INSTRUMENT_FIELDS = ("notional", "reasons", "listed", "clearable", "back_to_back")


def _residual_weight(reasons, rules, listed, clearable, back_to_back):
    if not reasons:
        return 0.0
    # Both legs of an exact match are out, whatever the category: MAR23.7(1);
    # CRR Art. 325u(4)(c).
    if back_to_back:
        return 0.0
    exotic = bool(reasons & EXOTIC_REASONS)
    if listed or clearable:
        # CRR Art. 325u(4)(a), (b): exempt whatever the category.
        # MAR23.7(2), (3): exempt for other residual risks only, an exotic
        # underlying must stay in.
        if rules != "BASEL" or not exotic:
            return 0.0
    # 2026/1221 Art. 495p. READING. Each point requires that the instrument
    # "would not attract a residual risk add-on for other reasons". Recital 11:
    # "only for those reasons", so two reasons of the list are relieved. This
    # file first read the article alone and relieved a single reason only.
    if rules == "EU_RELIEF" and reasons <= RELIEF_REASONS:
        return 0.0
    # READING. An instrument in both categories is charged once, as exotic.
    return WEIGHT_EXOTIC if exotic else WEIGHT_OTHER


def rrao(instruments, rules):
    """Residual risk add-on, see INTERFACE.md."""
    _choice(rules, RULE_SETS, "rules")
    requirement = 0.0
    for instrument in instruments:
        if not isinstance(instrument, dict):
            raise ValueError("an instrument must be a dict")
        for name in instrument:
            if name not in INSTRUMENT_FIELDS:
                raise ValueError(f"unknown field {name!r} for an instrument")
        notional = _number(instrument, "notional")
        if notional <= 0.0:
            raise ValueError("notional: the gross notional must be positive")
        reasons = instrument.get("reasons")
        if not isinstance(reasons, (list, tuple)):
            raise ValueError("reasons: a list is expected")
        for reason in reasons:
            _choice(reason, EXOTIC_REASONS | OTHER_REASONS, "reason")
        weight = _residual_weight(
            set(reasons),
            rules,
            _flag(instrument, "listed"),
            _flag(instrument, "clearable"),
            _flag(instrument, "back_to_back"),
        )
        # Simple sum of gross notionals times weight: MAR23.8(2); CRR
        # Art. 325u(3).
        requirement += notional * weight
    return {"requirement": requirement}


# ---------------------------------------------------------------------------
# Self-checks: python3 frtb_drc_reference.py
# ---------------------------------------------------------------------------


def _self_check():
    def near(a, b):
        assert math.isclose(a, b, rel_tol=1e-12, abs_tol=1e-12), (a, b)

    def position(kind, seniority="SENIOR", quality="UNRATED", **fields):
        p = dict(obligor="X", bucket="CORPORATE", quality=quality)
        p.update(kind=kind, seniority=seniority, **fields)
        if kind != "EQUITY":
            p.setdefault("maturity", 5.0)
        return p

    # Gross JTD, by hand.
    near(_gross_jtd(position("BOND", face=100, value=90)), 65)
    near(_gross_jtd(position("BOND", face=-100, value=-90)), -65)
    near(_gross_jtd(position("BOND", face=100, value=20)), 0)
    near(_gross_jtd(position("CDS", notional=100, value=-5)), 70)
    near(_gross_jtd(position("CDS", notional=-100, value=5)), -70)

    # MAR22.14 Table 1 against the formulas of 2022/2257, senior debt.
    def debt(value, v_f, v_d, seniority="SENIOR"):
        fields = dict(value_zero_recovery=v_f, value_lgd_recovery=v_d)
        return _gross_jtd(position("DEBT_DERIVATIVE", seniority, value=value, **fields))

    near(debt(90, 0, 25), 0.75 * 100 + (90 - 100))  # bond
    near(debt(-90, 0, -25), -(0.75 * 100 + (90 - 100)))  # bond sold short
    near(debt(-5, -100, -75), 0.75 * 100 - 5)  # CDS, protection sold
    near(debt(5, 100, 75), -0.75 * 100 + 5)  # CDS, protection bought
    near(debt(-5, -80, -55), 0.75 * 100 + (80 - 5) - 100)  # sold put, strike 80
    near(debt(-5, -10, 0), 0)  # sold put, strike below the recovery
    near(debt(7, 0, 0), 7)  # bought call
    near(debt(90, 0, 0, "NON_SENIOR"), 90)

    # Example of MAR22.15 and MAR22.16 FAQ1: 1/4*10 - 1/4*10 = 0.
    future = position(
        "EQUITY_DERIVATIVE", "EQUITY", value=0, value_at_zero=10, maturity=1 / 12
    )
    hedge = [position("EQUITY", "EQUITY", value=10), future]
    out = drc(hedge, "BASEL", cash_equity_maturity="THREE_MONTHS")
    near(out["buckets"]["CORPORATE"]["long"], 0)
    near(out["buckets"]["CORPORATE"]["short"], 0)
    # The letter of CRR Art. 325x(2)(b) leaves 10/4 - 10/12; Art. 495q closes it.
    out = drc(hedge, "EU", cash_equity_maturity="THREE_MONTHS")
    near(out["buckets"]["CORPORATE"]["long"], 10 / 4 - 10 / 12)
    out = drc(
        hedge,
        "EU_RELIEF",
        cash_equity_maturity="THREE_MONTHS",
        equity_derivatives_at_three_months=True,
    )
    near(out["buckets"]["CORPORATE"]["long"], 0)
    out = drc([dict(hedge[0], hedged_maturity=1 / 12), future], "EU_RELIEF")
    near(out["buckets"]["CORPORATE"]["long"], 0)

    # Example of MAR22.19(2): a three-month short counts for one quarter.
    pair = [
        position("BOND", "NON_SENIOR", face=100, value=100, maturity=2.0),
        position("BOND", "NON_SENIOR", face=-100, value=-100, maturity=0.25),
    ]
    for rules in RULE_SETS:
        near(drc(pair, rules)["buckets"]["CORPORATE"]["long"], 75)

    # Example of MAR22.19(1): a short equity offsets a long bond, a short bond
    # does not offset a long equity.
    bond = position("BOND", face=100, value=100)
    short_equity = position("EQUITY", "EQUITY", value=-75)
    out = drc([bond, short_equity], "BASEL")
    near(out["requirement"], 0)
    near(out["buckets"]["CORPORATE"]["short"], 0)
    short_bond = position("BOND", face=-100, value=-100)
    long_equity = position("EQUITY", "EQUITY", value=75)
    out = drc([short_bond, long_equity], "BASEL")
    near(out["buckets"]["CORPORATE"]["long"], 75)
    near(out["buckets"]["CORPORATE"]["short"], 75)
    near(out["requirement"], 75 * 0.15 - 0.5 * 75 * 0.15)

    # A bucket by hand: long 75 (CQS2), short 25 (CQS3), and a long 100 with a
    # zero weight that raises the ratio.
    book = [
        dict(position("BOND", quality="CQS2", face=100, value=100), obligor="A"),
        dict(
            position("CDS", "COVERED", quality="CQS3", notional=-100, value=0),
            obligor="B",
        ),
    ]
    near(drc(book, "EU")["requirement"], 75 * 0.03 - 0.75 * 25 * 0.06)
    free = position("BOND", "NON_SENIOR", "CQS1", face=100, value=100)
    out = drc(book + [dict(free, zero_weight=True)], "EU")
    near(out["buckets"]["CORPORATE"]["hedge_benefit_ratio"], 175 / 200)
    out = drc([book[0], dict(free, bucket="SOVEREIGN")], "EU")
    near(out["requirement"], 75 * 0.03 + 100 * 0.005)

    # The add-on: weight per rule set (BASEL, EU, EU_RELIEF).
    cases = [
        (["WEATHER"], {}, (0.01, 0.01, 0.01)),
        (["WEATHER"], {"listed": True}, (0.01, 0, 0)),
        (["WEATHER"], {"clearable": True}, (0.01, 0, 0)),
        (["WEATHER"], {"back_to_back": True}, (0, 0, 0)),
        (["QUANTO"], {}, (0.001, 0.001, 0.001)),
        (["QUANTO"], {"clearable": True}, (0, 0, 0)),
        (["FUTURE_REALISED_VOLATILITY"], {}, (0.01, 0.01, 0)),
        (["BERMUDAN"], {}, (0.001, 0.001, 0)),
        (["SAME_CURRENCY_CMS_SPREAD"], {}, (0.001, 0.001, 0)),
        (["BERMUDAN", "QUANTO"], {}, (0.001, 0.001, 0.001)),
        (["BERMUDAN", "SAME_CURRENCY_CMS_SPREAD"], {}, (0.001, 0.001, 0.001)),
        (["WEATHER", "PATH_DEPENDENT"], {}, (0.01, 0.01, 0.01)),
        ([], {}, (0, 0, 0)),
    ]
    for reasons, flags, expected in cases:
        for rules, weight in zip(RULE_SETS, expected):
            out = rrao([dict(flags, notional=1000, reasons=reasons)], rules)
            near(out["requirement"], 1000 * weight)

    print("all self-checks passed")


if __name__ == "__main__":
    _self_check()
