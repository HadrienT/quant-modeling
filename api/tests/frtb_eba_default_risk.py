"""Default risk and residual risks of the EBA's 2025 portfolios.

The protocol, with every input below, was written and committed before the
banks' default risk charges were read (blueprint/wp/37-frtb-sa.md, "Lot 3").

Values: the banks' median present value of the instrument (average over 2 to
13 June 2025), of the report on internal models; for the shares,
their futures and options, the trades of lot 2 on 13 June (Aviva: the banks). Nothing else is needed: no curve
and no spread. The terms are those of Implementing Regulation (EU) 2025/379,
Annex II.
"""

import json
from pathlib import Path

import frtb_eba_trades as eba
import quantmodeling as qm

DATA = json.loads(
    (Path(__file__).parent / "data" / "frtb_eba_default_risk_2025.json").read_text(
        "utf-8"
    )
)
PRESENT_VALUE = {
    p: v[3] for p, v in {**eba.DATA["present_value"], **DATA["present_value"]}.items()
}

#: Long-term ratings on 13 June 2025: S&P, Moody's, Fitch; None: not found, or
#: withdrawn. Collected from the issuers' and agencies' pages and the press
#: before the comparison: WP 37, "Sources of the ratings".
RATINGS = {
    # Sovereigns.
    "Austria": ("AA+", "Aa1", "AA"),
    "Belgium": ("AA", "Aa3", "A+"),  # Fitch: cut from AA- on that very day
    "Brazil": ("BB", "Ba1", "BB"),
    "France": ("AA-", "Aa3", "AA-"),
    "Germany": ("AAA", "Aaa", "AAA"),
    "Italy": ("BBB+", "Baa3", "BBB"),
    "Mexico": ("BBB", "Baa2", "BBB-"),
    "Netherlands": ("AAA", "Aaa", "AAA"),
    "Portugal": ("A", "A3", "A-"),
    "Spain": ("A", "Baa1", "A-"),
    "Turkey": ("BB-", "B1", "BB-"),
    "United Kingdom": ("AA", "Aa3", "AA-"),
    "United States": ("AA+", "Aa1", "AA+"),
    # Corporates and banks.
    "Allianz": ("AA", "Aa2", "AA-"),
    "AT&T": ("BBB", "Baa2", "BBB+"),
    "Aviva": ("A", "A2", "A+"),
    "Barclays": ("BBB+", "Baa1", "A"),
    "Bayer": ("BBB", "Baa2", "BBB"),
    "Credit Agricole": ("A+", "A1", "A+"),
    "Deutsche Bank": ("A", "A1", "A-"),
    "Eli Lilly": ("A+", "Aa3", None),
    "Eni": ("A-", "Baa1", "A-"),
    "Orange": ("BBB+", "Baa1", "BBB+"),
    "Pfizer": (None, "A2", None),
    "Stellantis": ("BBB", "Baa2", "BBB"),
    "Telefonica": ("BBB-", "Baa3", "BBB"),
    "Total": ("A+", "Aa3", "AA-"),
    "UBS": ("A+", "Aa2", "A+"),
    "Unilever": ("A+", "A1", None),
    "Vodafone": ("BBB", "Baa2", "BBB"),
    "Volkswagen": ("BBB+", "Baa1", "A-"),
}
SOVEREIGNS = tuple(RATINGS)[:13]
#: Implementing Regulation (EU) 2016/1799, Annex III: long-term scales.
STEPS = {
    "AAA": 1, "AA": 1, "A": 2, "BBB": 3, "BB": 4, "B": 5,
    "Aaa": 1, "Aa": 1, "Baa": 3, "Ba": 4,
}  # fmt: skip


def step(obligor):
    """Credit quality step. CRR Art. 138, points (d) to (f): one rating, that
    one; two, the higher weight; three, the higher of the two lowest."""
    steps = sorted(STEPS[r.rstrip("+-123")] for r in RATINGS[obligor] if r)
    return steps[0] if len(steps) == 1 else steps[1]


# instrument: obligor, face or protection sold, end (year, month, day)
BONDS = {
    "205": ("UBS", 1e6, "2035-01-30"),
    "207": ("Germany", -1e6, "2030-08-15"),
    "206": ("Germany", 1e6, "2033-04-15"),
    "208": ("Italy", 1e6, "2032-09-15"),
    "209": ("Italy", 1e6, "2028-12-01"),
    "210": ("Spain", 1e6, "2030-07-30"),
    "211": ("France", -1e6, "2031-05-25"),
    "212": ("Germany", -1e6, "2031-01-04"),
    "213": ("United Kingdom", 1e6, "2032-06-07"),
    "214": ("Portugal", 1e6, "2029-06-15"),
    "215": ("United States", -1e6, "2030-11-15"),
    "216": ("Brazil", 1e6, "2028-01-13"),
    "217": ("Mexico", 1e6, "2033-05-19"),
    "222": ("Italy", 1e6, "2030-05-15"),
    "517": ("Turkey", 1e6, "2029-04-26"),
    "519": ("Telefonica", 1e6, "2028-01-12"),
    "520": ("Volkswagen", 1e6, "2028-09-22"),
    "521": ("Volkswagen", -1e6, "2030-01-16"),
    "522": ("Total", 1e6, "2033-07-11"),
    "523": ("Austria", 1e6, "2037-03-15"),
    "525": ("Netherlands", 1e6, "2040-01-15"),
    "527": ("Belgium", 1e6, "2050-06-22"),
    "532": ("AT&T", 1e6, "2037-08-15"),
    "533": ("Bayer", 1e6, "2030-01-06"),
    "534": ("Orange", 1e6, "2028-03-20"),
}
CDS = {
    "501": ("Portugal", -1e6, "2029-12-20"),
    "502": ("Italy", -1e6, "2029-12-20"),
    "503": ("Spain", 1e6, "2029-12-20"),
    "504": ("Mexico", -1e6, "2029-12-20"),
    "505": ("Brazil", -1e6, "2029-12-20"),
    "506": ("United Kingdom", -1e6, "2029-12-20"),
    "507": ("Telefonica", 1e6, "2029-12-20"),
    "508": ("Telefonica", -1e6, "2027-12-20"),
    "509": ("Aviva", 1e6, "2029-12-20"),
    "510": ("Aviva", -1e6, "2027-12-20"),
    "511": ("Vodafone", 1e6, "2029-12-20"),
    "512": ("Eni", 1e6, "2029-12-20"),
    "513": ("Eli Lilly", 1e6, "2029-12-20"),
    "514": ("Unilever", 1e6, "2029-12-20"),
    "515": ("Total", -1e6, "2029-12-20"),
    "516": ("Volkswagen", -1e6, "2029-12-20"),
    "518": ("Turkey", -1e6, "2029-12-20"),
    "524": ("Austria", -1e6, "2040-06-20"),
    "526": ("Netherlands", -1e6, "2045-06-20"),
    "528": ("Belgium", -1e6, "2055-06-20"),
}
EQUITY = {
    "102": "Bayer", "103": "Bayer", "104": "Stellantis", "105": "Allianz",
    "106": "Barclays", "107": "Deutsche Bank", "108": "Credit Agricole",
    "109": "Bayer", "110": "Bayer", "112": "Pfizer", "113": "Bayer",
    "114": "Bayer", "115": "Aviva",
}  # fmt: skip
#: Bonds issued by a company of the group: the obligor is the legal entity (EBA
#: Q&A 2024_7230). Issuers by ISIN, from OpenFIGI; the first is also named in
#: paragraph 101 of the EBA's report. The step stays the group's, guarantor of
#: the notes. Added after the banks' charges were read.
ISSUERS = {
    "519": "Telefonica Emisiones",
    "520": "Volkswagen International Finance",
    "521": "Volkswagen International Finance",
    "522": "TotalEnergies Capital International",
}
#: Bonds in euros of a state of the euro area: 0 % (Art. 114(4)).
HOME = {"206", "207", "208", "209", "210", "211", "212", "214", "222", "523", "525", "527"}  # fmt: skip
#: Swaps and foreign exchange: no issuer, no default risk.
NO_ISSUER = set("201 202 203 204 218 219 223 224 301 302 303 304 305 306 307 308 310".split())  # fmt: skip

COMBINATIONS = {
    "1101": "103 104 105", "1102": "113 110", "1104": "109 110", "1106": "102 114",
    "1107": "106 107 108", "1110": "102 104",
    "2201": "206 207", "2202": "206 207 208", "2203": "206 207 208 209 210 211 212",
    "2209": "203 215", "2210": "208 209 210 214", "2211": "209 219",
    "5501": "501 502 503", "5502": "504 505", "5503": "507 508", "5504": "503 504",
    "5505": "509 510", "5506": "511 512 514 515 516", "5507": "517 518",
    "5508": "519 520 522", "5509": "520 521", "5510": "519 508", "5511": "515 522",
    "5512": "520 521 516", "5513": "506 503", "5514": "502 209", "5515": "504 217",
    "5516": "505 216", "5517": "504 217 505 216", "5518": "502 209 219",
    "5519": "523 525 527", "5520": "524 526 528", "5521": "523 524 525 526 527 528",
}  # fmt: skip
#: Section 5, "Credit Spread cumulative": 5503, 5506, 5508 and 5521.
COMBINATIONS["15000"] = " ".join(
    COMBINATIONS[p] for p in ("5503", "5506", "5508", "5521")
)
CURRENCY = {"106": "GBP", "115": "GBP", "213": "GBP", "112": "USD", "203": "USD", "205": "USD",
            "215": "USD", "216": "USD", "217": "USD", "513": "USD", "517": "USD", "518": "USD",
            "524": "USD", "526": "USD", "528": "USD", "532": "USD", **{f"50{k}": "USD" for k in range(1, 7)}}  # fmt: skip
#: In euros though their first instrument is not (section 4 of the annex).
IN_EUROS = {"1107", "5514", "5518", "5521", "15000"}


def instruments(portfolio):
    if portfolio in COMBINATIONS:
        return COMBINATIONS[portfolio].split()
    return [portfolio[0] + portfolio[2:]]


def currency_of(portfolio):
    if portfolio in IN_EUROS:
        return "EUR"
    return CURRENCY.get(instruments(portfolio)[0], "EUR")


def needs_shares(portfolio):
    """Whether the charge rests on closing prices, which are not in git; for the
    call on Aviva it rests on the banks' published value alone."""
    return any(n in EQUITY and n != "115" for n in instruments(portfolio))


def portfolios():
    """Those whose every instrument is above, and whose data is there."""
    single = [n[0] + "0" + n[1:] for n in (*EQUITY, *BONDS, *CDS)]
    every = sorted(single + list(COMBINATIONS), key=int)
    return [p for p in every if eba.LOCAL or not needs_shares(p)]


def _equity(instrument):
    """Value on 13 June, and value if the share were worth nothing."""
    if instrument == "115":  # a bought call: it loses its value
        return PRESENT_VALUE["1015"], 0.0
    home = eba.currency_of(eba.portfolio_of(instrument))
    trade = eba.trade(instrument)
    market = eba.market([instrument], eba.solved_inputs(), currency=home)
    value = qm.trade_risks(trade, market)["value"]
    if instrument in eba.SHARES:  # sold at the booked price
        spot = market["equities"][eba.SHARES[instrument][0]]["spot"]
        return value, value - trade["quantity"] * spot
    if instrument == "112":  # an American put: worth its strike
        return value, trade["quantity"] * trade["strike"]
    return value, 0.0


def exposure(instrument, currency):
    """The dictionary of frtb_default_risk_charge, in `currency`."""
    rates = eba.fx(eba.REFERENCE)
    unit = rates[currency] / rates[CURRENCY.get(instrument, "EUR")]
    if instrument in EQUITY:
        obligor = EQUITY[instrument]
        out = {"seniority": "EQUITY"}
        if instrument == "102":
            spot = eba.market([], eba.solved_inputs())["equities"]["BAYN"]["spot"]
            out.update(instrument="EQUITY", value=1e4 * spot * unit)
        else:
            value, at_zero = _equity(instrument)
            end = eba.NEAR
            if instrument in ("110", "113", "115"):
                end = eba.FAR
            out.update(
                instrument="EQUITY_DERIVATIVE",
                value=value * unit,
                value_at_zero=at_zero * unit,
                maturity=eba._years(eba.REFERENCE, end),
            )
    else:
        obligor, notional, end = {**BONDS, **CDS}[instrument]
        value = PRESENT_VALUE[eba.portfolio_of(instrument)]
        out = {
            "seniority": "SENIOR",
            "instrument": "CDS" if instrument in CDS else "BOND",
            "value": value * unit,
            "notional": notional * unit,
            "maturity": eba._years(eba.REFERENCE, end),
        }
    state = obligor in SOVEREIGNS
    out.update(
        obligor=ISSUERS.get(instrument, obligor),
        bucket="SOVEREIGN" if state else "CORPORATE",
        quality=f"CQS{step(obligor)}",
        # Art. 325y(2) with Art. 114(2), Table 1, and 114(4).
        zero_weight=instrument in HOME or (state and step(obligor) == 1),
    )
    return out


def charge(portfolio, alter=lambda book: book, **options):
    """Default risk charge under the CRR, in the portfolio's currency. `alter`:
    a mistake made on purpose in the exposures."""
    currency = currency_of(portfolio)
    book = [exposure(n, currency) for n in instruments(portfolio) if n not in NO_ISSUER]
    return qm.frtb_default_risk_charge(alter(book), rules="EU", **options)


def at_the_banks_values(portfolio):
    """The change of the long bonds and CDS to the values of 13 June that the
    banks' charges on the same instrument alone reveal: jump = charge / weight."""
    table = DATA["default_risk"]
    weights = {"CQS1": 0.005, "CQS2": 0.03, "CQS3": 0.06, "CQS4": 0.15}
    names = [n for n in instruments(portfolio) if n not in NO_ISSUER]

    def alter(book):
        out = []
        for n, x in zip(names, book, strict=True):
            alone = eba.portfolio_of(n)
            if "notional" in x and x["notional"] > 0 and not x["zero_weight"]:
                if alone in table:
                    jump = table[alone][3] / weights[x["quality"]]
                    par = x["notional"] if x["instrument"] == "BOND" else 0.0
                    x = {**x, "value": jump + par - 0.75 * x["notional"]}
            out.append(x)
        return out

    return alter


def _each(change):
    return lambda book: [{**x, **change(x)} for x in book]


def _amounts(factor):
    fields = ("value", "notional", "value_at_zero")
    return _each(lambda x: {k: factor * x[k] for k in fields if k in x})


def _lgd(lgd):
    """Senior debt at another loss given default than 75 %."""
    return _each(
        lambda x: (
            {"value": x["value"] + (lgd - 0.75) * x["notional"]}
            if "notional" in x
            else {}
        )
    )


def _no_value(x):
    """The jump of a bond or a CDS is 75 % of its notional."""
    if "notional" not in x:
        return {}
    return {"value": x["notional"] if x["instrument"] == "BOND" else 0.0}


def _direction(x):
    return x.get("notional", x["value"] - x.get("value_at_zero", 0.0))


def _full_hedge(book):
    """A hedge benefit ratio of 1: an immense long exposure at 0 %."""
    return book + [
        {
            "obligor": f"nobody {bucket}",
            "bucket": bucket,
            "quality": "CQS1",
            "zero_weight": True,
            "seniority": "EQUITY",
            "instrument": "EQUITY",
            "value": 1e16,
        }
        for bucket in ("CORPORATE", "SOVEREIGN")
    ]


#: Calculations made wrong on purpose, chosen before the banks' charges were
#: read: what the comparison cannot tell from the right one, it does not test.
CONTROLS = {
    "every direction reversed": _amounts(-1.0),
    "amounts 5 % too large": _amounts(1.05),
    "amounts 5 % too small": _amounts(0.95),
    "LGD of 100 % for senior debt": _lgd(1.0),
    "LGD of 60 % for senior debt": _lgd(0.6),
    "value left out": _each(_no_value),
    "shorts ignored": lambda book: [x for x in book if _direction(x) > 0.0],
    "hedge benefit ratio of 1": _full_hedge,
    "no scaling by the maturity": _each(
        lambda x: {"maturity": 1.0} if "maturity" in x else {}
    ),
    "euro states at their step": _each(lambda x: {"zero_weight": False}),
    "one credit quality step worse": _each(
        lambda x: {"quality": f"CQS{min(int(x['quality'][3:]) + 1, 6)}"}
    ),
}


#: Residual risks: gross notional and risks, None where no opinion is possible.
RESIDUAL = {
    "1018": (1e6, ["PATH_DEPENDENT", "DISCONTINUOUS", "BERMUDAN"]),
    **{p: (5e6, ["CORRELATION_TRADING"]) for p in ("6601", "6602", "6603", "6604", "6605")},
}  # fmt: skip


def add_on(portfolio):
    notional, risks = RESIDUAL[portfolio]
    return qm.frtb_residual_risk_add_on(
        [{"notional": notional, "risks": risks}], rules="EU"
    )
