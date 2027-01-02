"""The instruments of the EBA's 2025 benchmarking exercise, for our pricers.

Annex V of the benchmarking standards (Implementing Regulation (EU) 2025/379,
Annex II) describes the trades in words and the
market is the one of the day, so three kinds of inputs meet here
(blueprint/wp/37-frtb-sa.md, "Lot 2"):

* observed: curves, exchange rates and overnight fixings of
  data/frtb_eba_trades_2025.json;
* solved: what the database does not have (implied volatilities, CDS and bond
  spreads, share levels), the value that gives the banks' median present value,
  averaged over 2 to 13 June 2025 as theirs. Sensitivities and capital are
  compared, never the present value of such a trade;
* assumed: the constants below.

Everything is as of 13 June 2025, the reference date of the banks' figures.
"""

import json
from datetime import date
from functools import cache
from math import exp, log
from pathlib import Path

import quantmodeling as qm

DATA = json.loads(
    (Path(__file__).parent / "data" / "frtb_eba_trades_2025.json").read_text("utf-8")
)
BOOKING, REFERENCE = "2025-01-30", "2025-06-13"
WINDOW = DATA["dates"][1:]

#: Recovery rates, the ISDA convention: 25 % for the emerging sovereigns.
RECOVERY = {
    "504": 0.25,
    "505": 0.25,
    "518": 0.25,
}
#: Quotes of an issuer's spreads: one level, solved for, on the traded tenors.
TENORS = [0.5, 1.0, 2.0, 3.0, 4.0, 5.0, 7.0, 10.0, 15.0, 20.0, 30.0]
#: Coupons in %, the eighth the initial values imply (test_the_coupons...).
COUPON = {
    "207": 0.0, "212": 5.5, "213": 4.25, "215": 0.875, "209": 2.8, "210": 1.95,
    "211": 1.5, "214": 1.95, "216": 4.625, "217": 4.875, "517": 7.625, "519": 1.715,
    "520": 0.875, "521": 1.625, "522": 1.619, "523": 4.15, "525": 0.5, "527": 1.7,
    "531": 3.25, "532": 4.9, "533": 1.125, "534": 1.375,
}  # fmt: skip
#: Dividend yield of the EURO STOXX 50, in the forwards of the autocallable.
INDEX_DIVIDENDS = 0.03
#: Overnight policy rates, for a currency without a curve: cash rate of the
#: Reserve Bank of Australia, Selic (quoted with annual compounding).
POLICY_RATE = {"AUD": 0.0385, "BRL": log(1.1475)}
#: The euro short-term rate: the deposit facility rate less 8 bp, from each date.
ESTR = [("2025-01-30", 2.92), ("2025-02-05", 2.67), ("2025-03-12", 2.42), ("2025-04-23", 2.17),
        ("2025-06-11", 1.92)]  # fmt: skip
#: The forward of Brent in July over the dated spot price: front future over
#: spot on 13 June, 74.23 / 76.00 (the settlement as the press reported it).
BRENT_FORWARD = 0.977
#: Fixed rate of the inflation swap 223: the five-year breakeven of January.
INFLATION_RATE = 0.019
#: Of the coupons of the note 205, normal; its three-month rate in progress.
NOTE_VOLATILITY, NOTE_FIXING = 0.0100, 0.043
#: The public repository holds no closing price and no average of DTCC trades:
#: their terms forbid redistribution. This file, ignored by git, has them on the
#: machine that ingests them. Without it the 13 instruments on shares are not
#: compared, and Treasury par yields replace the SOFR swaps.
LOCAL_FILE = Path(__file__).parent / "data" / "local" / "frtb_market_2025.json"
LOCAL = None


def use_local_data(wanted):
    """Read the local file, or go back to the public data alone."""
    global LOCAL
    LOCAL = json.loads(LOCAL_FILE.read_text("utf-8")) if wanted else None
    for cached in (curves, par_rate, solved_inputs, strike_of_530):
        cached.cache_clear()


def _date(day):
    return date.fromisoformat(day)


def _years(day, other):
    """ACT/365 from `day`."""
    return (_date(other) - _date(day)).days / 365.0


def _after(day, months):
    d = _date(day)
    y, m = divmod(d.month - 1 + months, 12)
    last = [31, 29 if (d.year + y) % 4 == 0 else 28, 31, 30, 31, 30]
    last += [31, 31, 30, 31, 30, 31]
    return date(d.year + y, m + 1, min(d.day, last[m])).isoformat()


def _solve(f, x, step):
    """Root of f by the secant method."""
    a, fa, b = x, f(x), x + step
    for _ in range(60):
        fb = f(b)
        if abs(b - a) < 1e-13 or fb == fa:
            return b
        a, fa, b = b, fb, b - fb * (b - a) / (fb - fa)
    raise ArithmeticError("no convergence")


# ---- the observed market ----


def _series(prefix, day):
    i = DATA["dates"].index(day)
    return {
        k[len(prefix) :]: v[i]
        for k, v in DATA["observed"].items()
        if k[: len(prefix)] == prefix
    }


def _tenor(label):
    return float(label[:-1]) / (12.0 if label[-1] == "M" else 1.0)


def discount(curve, t):
    """The library's interpolation: linear in rate x time, flat outside."""
    times, rates = curve["times"], curve["rates"]
    if t <= times[0]:
        return exp(-rates[0] * t)
    for a, b, x, y in zip(times, times[1:], rates, rates[1:]):
        if t <= b:
            return exp(-(a * x * (b - t) + b * y * (t - a)) / (b - a))
    return exp(-rates[-1] * t)


def _ois_curve(quotes):
    """Zero rates of annual ACT/360 par rates."""
    times, curve = sorted(quotes), {"times": [], "rates": []}
    for t in times:

        def miss(zero):
            c = {"times": curve["times"] + [t], "rates": curve["rates"] + [zero]}
            annuity = sum(discount(c, k) for k in range(1, int(t) + 1)) * 365 / 360
            return 1.0 - discount(c, t) - quotes[t] * annuity

        zero = _solve(miss, quotes[t], 1e-4)
        curve["times"].append(t)
        curve["rates"].append(zero)
    return curve


@cache
def curves(day):
    """One zero curve per currency.

    EUR: the ECB's AAA government curve, in place of the EURIBOR and euro
    short-term rate curves, which the database does not have (Art. 325l(3)
    lets a sovereign curve stand for the risk-free one where there is none).
    With the local file, euro swaps and swaptions read the curves of the euro
    short-term rate and of EURIBOR instead, from swap rates.
    USD: SOFR swaps, or Treasury par yields without the local file. GBP:
    SONIA, then gilts. JPY: TONA, then government bonds. The par yields of
    bonds are taken as zero rates. DKK: the euro's, to which it is
    pegged. AUD, BRL: flat at the policy rate.
    """
    percent = {_tenor(k): v / 100 for k, v in _series("EUR.AAA_SPOT_", day).items()}
    eur = {"times": sorted(percent), "rates": [percent[t] for t in sorted(percent)]}
    out = {
        "EUR": eur,
        "DKK": dict(eur),
    }
    for name, overnight, bonds in (
        ("USD", None, "USD.TREASURY_PAR_"),
        ("GBP", "GBP.SONIA", "GBP.GILT_PAR_"),
        ("JPY", "JPY.TONA", "JPY.JGB_"),
    ):
        quotes = {1 / 365: _series(overnight, day)[""] / 100} if overnight else {}
        for k, v in _series(bonds, day).items():
            quotes[_tenor(k)] = 2 * log(1 + v / 200)
        times = sorted(quotes)
        out[name] = {"times": times, "rates": [quotes[t] for t in times]}
    if LOCAL:
        i = DATA["dates"].index(day)
        quotes = {
            name: {_tenor(k): v[i] for k, v in LOCAL[name].items() if v[i] is not None}
            for name in ("sofr_swaps", "estr_swaps", "euribor_swaps")
        }
        out["USD"] = _ois_curve(quotes["sofr_swaps"])
        out["EUR.ESTR"] = _ois_curve(quotes["estr_swaps"])
        out["EUR.EURIBOR"] = _euribor_curve(quotes["euribor_swaps"], out["EUR.ESTR"])
    for name, rate in POLICY_RATE.items():
        out[name] = {"times": [1.0], "rates": [rate]}
    return {k: {"currency": k[:3], **v} for k, v in out.items()}


def _euribor_curve(quotes, estr):
    """Projection curve of swaps of an annual 30/360 rate against EURIBOR,
    discounted on the euro short-term rate."""
    times, curve = sorted(quotes), {"times": [], "rates": []}
    for t in times:

        def miss(zero):
            c = {"times": curve["times"] + [t], "rates": curve["rates"] + [zero]}
            floating = sum(
                (discount(c, k / 2) / discount(c, k / 2 + 0.5) - 1)
                * discount(estr, k / 2 + 0.5)
                for k in range(2 * int(t))
            )
            annuity = sum(discount(estr, k) for k in range(1, int(t) + 1))
            return floating - quotes[t] * annuity

        zero = _solve(miss, quotes[t], 1e-4)
        curve["times"].append(t)
        curve["rates"].append(zero)
    return curve


def swap_curves(currency):
    """(discount, projection) of a swap: one curve, or the two of the euro that
    the local file has."""
    if currency == "EUR" and LOCAL:
        return "EUR.ESTR", "EUR.EURIBOR"
    return currency, currency


def fx(day):
    """Units of each currency for one euro."""
    return {"EUR": 1.0, **_series("FX EUR", day)}


# ---- the trades ----

SHARES = {  # instrument: share, currency, bucket of Art. 325ap, portfolio
    "103": ("BAYN", "EUR", "5", "1003"),
    "104": ("STLA", "EUR", "5", "1004"),
    "105": ("ALV", "EUR", "8", "1005"),
    "106": ("BARC", "GBP", "8", "1006"),
    "107": ("DBK", "EUR", "8", "1007"),
    "108": ("ACA", "EUR", "8", "1008"),
    "117": ("NKY", "JPY", "12", "1017"),
}
#: Expiries "June Year T" and "December Year T": the third Friday.
NEAR, FAR = "2025-06-20", "2025-12-19"
OPTIONS = {  # share, strike over the booked level, expiry, call, quantity
    "109": ("BAYN", 1.0, NEAR, True, 1e4),
    "110": ("BAYN", 1.0, FAR, True, -1e4),
    "112": ("PFE", 0.9, NEAR, False, 1e4),
    "113": ("BAYN", 1.1, FAR, True, 1e4),
    "114": ("BAYN", 1.1, NEAR, True, -1e4),
    "111": ("PFE", 1.1, NEAR, True, 1e4),
    "115": ("AV", 1.1, FAR, True, 1e4),
    "116": ("AV", 0.9, FAR, False, 1e4),
}
INDEX_OPTIONS = {"119": ("SX5E", 1e3), "120": ("SXXP", 1e4)}  # calls, June
#: The note 118: annual observations from booking, paid ten days later.
AUTOCALL = {"notional": 1e6, "coupon": 0.06, "autocall": 1.0, "coupon_barrier": 0.6, "protection": 0.55}  # fmt: skip
#: "September Year T+4": the third Wednesday, coupons rolled back from it.
SWAPS = {  # currency, notional, maturity, payer, months of the floating coupon
    "201": ("EUR", 1e7, "2029-09-19", False, 6),
    "203": ("USD", 1e6, "2029-09-19", False, 3),
    "204": ("GBP", 1e7, "2027-01-30", False, 3),
    "218": ("EUR", 1e7, "2035-01-30", True, 3),
    "219": ("EUR", 1e7, "2030-01-30", True, 6),
}
SWAPTIONS = {"202": (False, 0.0), "224": (True, 0.01)}  # payer, strike over ATM
BONDS = {  # currency, maturity, coupons a year, notional
    "207": ("EUR", "2030-08-15", 1, -1e6),
    "212": ("EUR", "2031-01-04", 1, -1e6),
    "213": ("GBP", "2032-06-07", 2, 1e6),
    "215": ("USD", "2030-11-15", 2, -1e6),
    "209": ("EUR", "2028-12-01", 2, 1e6),
    "210": ("EUR", "2030-07-30", 1, 1e6),
    "211": ("EUR", "2031-05-25", 1, -1e6),
    "214": ("EUR", "2029-06-15", 1, 1e6),
    "216": ("USD", "2028-01-13", 2, 1e6),
    "217": ("USD", "2033-05-19", 2, 1e6),
    "517": ("USD", "2029-04-26", 2, 1e6),
    "519": ("EUR", "2028-01-12", 1, 1e6),
    "520": ("EUR", "2028-09-22", 1, 1e6),
    "521": ("EUR", "2030-01-16", 1, -1e6),
    "522": ("EUR", "2033-07-11", 1, 1e6),
    "523": ("EUR", "2037-03-15", 1, 1e6),
    "525": ("EUR", "2040-01-15", 1, 1e6),
    "527": ("EUR", "2050-06-22", 1, 1e6),
    # Callable: the last one at par with a step-up, so at its first call date;
    # the others at a make-whole price, a call worth nothing, so to maturity.
    "531": ("EUR", "2029-05-28", 1, 1e6),
    "532": ("USD", "2037-08-15", 2, 1e6),
    "533": ("EUR", "2030-01-06", 1, 1e6),
    "534": ("EUR", "2028-03-20", 1, 1e6),
}
LINKERS = {  # maturity, coupons a year, coupon in %, base index
    "206": ("2033-04-15", 1, 0.10, 81.552),
    "208": ("2032-09-15", 2, 1.25, 78.397),
    "222": ("2030-05-15", 2, 0.40, 81.869),
}
#: Buckets of Art. 325ah of the issuers of bonds, member states in bucket 1.
ISSUER_BUCKET = {
    "205": "4", "213": "2", "215": "2", "216": "11", "217": "2", "517": "11", "519": "7", "520": "6",
    "521": "6", "522": "5", "531": "4", "532": "7", "533": "8", "534": "7",
}  # fmt: skip
FORWARDS = {
    "301": ("USD", "EUR", 1e7),
    "302": ("EUR", "GBP", 1e7),
    "310": ("EUR", "DKK", 1e7),
    "311": ("EUR", "BRL", 1e7),
}
FX_OPTIONS = {  # foreign currency, strike over spot, call on the euro, quantity
    "304": ("USD", 1.1, True, 1.0),
    "305": ("USD", 0.9, True, 1.0),
    "306": ("USD", 1.0, True, -1.0),
    "307": ("GBP", 1.1, True, -1.0),
    "308": ("JPY", 1.1, False, 1.0),
    "309": ("AUD", 1.1, False, -1.0),
}
COMMODITIES = {  # commodity, months, quantity, None for a forward or call
    "401": ("GOLD", 6, 3500.0, None),
    "402": ("GOLD", 12, -3500.0, None),
    "403": ("BRENT", 6, 3e4, True),
    "404": ("BRENT", 6, -3e4, False),
    "405": ("GOLD", 18, 5e3, True),
}
CDS = {  # currency, protection bought, maturity, bucket of Art. 325ah
    "501": ("USD", True, "2029-12-20", "1"),
    "502": ("USD", True, "2029-12-20", "1"),
    "503": ("USD", False, "2029-12-20", "1"),
    "504": ("USD", True, "2029-12-20", "2"),
    "505": ("USD", True, "2029-12-20", "11"),
    "506": ("USD", True, "2029-12-20", "2"),
    "507": ("EUR", False, "2029-12-20", "7"),
    "508": ("EUR", True, "2027-12-20", "7"),
    "509": ("EUR", False, "2029-12-20", "4"),
    "510": ("EUR", True, "2027-12-20", "4"),
    "511": ("EUR", False, "2029-12-20", "7"),
    "512": ("EUR", False, "2029-12-20", "5"),
    "513": ("USD", False, "2029-12-20", "8"),
    "514": ("EUR", False, "2029-12-20", "6"),
    "515": ("EUR", True, "2029-12-20", "5"),
    "516": ("EUR", True, "2029-12-20", "6"),
    "518": ("USD", True, "2029-12-20", "11"),
    "524": ("USD", True, "2040-06-20", "1"),
    "526": ("USD", True, "2045-06-20", "1"),
    "528": ("USD", True, "2055-06-20", "1"),
    "529": ("EUR", True, "2029-06-20", "19"),
}
#: Issuers with one name for a bond or two contracts.
NAMES = {
    "508": "507", "510": "509", "212": "207", "206": "207", "209": "502", "208": "502", "222": "502",
    "210": "503", "214": "501", "216": "505", "217": "504", "517": "518", "519": "507", "520": "516",
    "521": "516", "522": "515", "523": "524", "525": "526", "527": "528",
}  # fmt: skip

COMBINATIONS = {
    "1101": "103 104 105",
    "1102": "113 110",
    "1104": "109 110",
    "1106": "102 114",
    "1107": "106 107 108",
    "1110": "102 104",
    "2204": "201 218",
    "2205": "201 219",
    "2206": "218 219",
    "2207": "201 202",
    "2209": "203 215",
    "3301": "301 302",
    "3302": "303 304",
    "3303": "304 305 306",
    "3304": "307 308",
    "5501": "501 502 503",
    "5502": "504 505",
    "5503": "507 508",
    "5504": "503 504",
    "5505": "509 510",
    "5506": "511 512 514 515 516",
    "5513": "506 503",
    "5520": "524 526 528",
    "1103": "115 116",
    "1105": "111 112",
    "1108": "101 103",
    "1109": "101 103 104",
    "2201": "206 207",
    "2202": "206 207 208",
    "2203": "206 207 208 209 210 211 212",
    "2208": "215 216 217",
    "2210": "208 209 210 214",
    "2211": "209 219",
    "2212": "201 223",
    "4401": "401 402",
    "4402": "403 404",
    "4403": "401 404",
    "5507": "517 518",
    "5508": "519 520 522",
    "5509": "520 521",
    "5510": "519 508",
    "5511": "515 522",
    "5512": "520 521 516",
    "5514": "502 209",
    "5515": "504 217",
    "5516": "505 216",
    "5517": "504 217 505 216",
    "5518": "502 209 219",
    "5519": "523 525 527",
    "5521": "523 524 525 526 527 528",
    "5522": "529 530",
}
#: The aggregated portfolios, of portfolios (section 5 of the annex).
AGGREGATES = {
    "11000": "1001 1101 1104 1106",
    "12000": "2001 2002 2203 2206",
    "13000": "3301 3303 3304",
    "14000": "4401 4402",
    "15000": "5503 5506 5508 5521",
}
AGGREGATES["10000"] = " ".join(
    AGGREGATES[p] for p in ("11000", "12000", "13000", "14000", "15000")
)


def instruments(portfolio):
    """Portfolio N0ij holds instrument Nij alone (section 3 of the annex)."""
    if portfolio in AGGREGATES:
        return [n for p in AGGREGATES[portfolio].split() for n in instruments(p)]
    if portfolio in COMBINATIONS:
        return COMBINATIONS[portfolio].split()
    return [portfolio[0] + portfolio[2:]]


def portfolio_of(instrument):
    return instrument[0] + "0" + instrument[1:]


def currency_of(portfolio):
    """The currency the banks report in (sections 2 to 4 of the annex)."""
    if portfolio in ("1107", "5514", "5518", "5521", "10000", "15000"):
        return "EUR"
    if portfolio == "14000":
        return "USD"
    first = instruments(portfolio)[0]
    if first in SHARES:
        return SHARES[first][1]
    for table in (SWAPS, BONDS, CDS):
        if first in table:
            return table[first][0]
    if first in ("115", "116"):
        return "GBP"
    dollars = ("111", "112", "205", *COMMODITIES)
    return "USD" if first in dollars else "EUR"


def _periods(start, end, step):
    """Periods of `step` months rolled back from `end`; a short one first."""
    dates, k = [end], step
    while _after(end, -k) > start:
        dates.insert(0, _after(end, -k))
        k += step
    dates.insert(0, start)
    return list(zip(dates, dates[1:]))


def _coupons(day, start, end, step, basis):
    """(start, end, payment, accrual) of the coupons paid after `day`."""
    out = []
    for a, b in _periods(start, end, step):
        if b > day:
            t = _years(day, b)
            out.append((max(_years(day, a), 0.0), t, t, basis(a, b)))
    return out


def _act(days):
    return lambda a, b: (_date(b) - _date(a)).days / days


def _thirty(a, b):
    """30/360."""
    x, y = _date(a), _date(b)
    days = min(y.day, 30) - min(x.day, 30)
    return y.year - x.year + (y.month - x.month) / 12 + days / 360


def _swap_legs(day, currency, start, end, months):
    fixed_basis = {"EUR": _thirty, "USD": _act(360), "GBP": _act(365)}[currency]
    floating_basis = _act(365 if currency == "GBP" else 360)
    legs = {
        "fixed_leg": _coupons(day, start, end, 12, fixed_basis),
        "floating_leg": _coupons(day, start, end, months, floating_basis),
    }
    return legs


@cache
def par_rate(currency, start, end, months):
    """The fixed rate of a swap worth zero on the booking date."""
    discounting, projection = (curves(BOOKING)[c] for c in swap_curves(currency))
    legs = _swap_legs(BOOKING, currency, start, end, months)
    annuity = sum(a * discount(discounting, p) for _, _, p, a in legs["fixed_leg"])
    floating = sum(
        (discount(projection, a) / discount(projection, b) - 1)
        * discount(discounting, p)
        for a, b, p, _ in legs["floating_leg"]
    )
    return floating / annuity


def _compounded(day, start, index, days):
    """Daily compounding of the overnight rate from `start` to `day`."""
    fixings, growth, rate = DATA["overnight"][index], 1.0, None
    first = min(fixings)
    for k in range((_date(day) - _date(first)).days):
        d = date.fromordinal(_date(first).toordinal() + k).isoformat()
        rate = fixings.get(d, rate)
        if d >= start:
            growth *= 1.0 + rate / 100 / days
    return growth


def _euribor(day, months):
    """EURIBOR of the month of `day`, the average the ECB publishes."""
    return LOCAL["euribor_monthly"][f"{months}M"][int(day[5:7]) - 1] / 100


def _swap(day, instrument):
    currency, notional, end, payer, months = SWAPS[instrument]
    legs = _swap_legs(day, currency, BOOKING, end, months)
    rate = par_rate(currency, BOOKING, end, months)
    started = next(a for a, b in _periods(BOOKING, end, months) if a <= day < b)
    # The coupon in progress leaves the floating leg for the known flows.
    _, _, payment, _ = legs["floating_leg"].pop(0)
    side = notional if payer else -notional
    if (
        currency == "EUR"
    ):  # fixed in advance; the curve of that day in the index's place
        reset = DATA["reset"].get(f"EUR.AAA_SPOT_{months}M", {}).get(started)
        rate_then = (
            curves(started)["EUR"]
            if reset is None
            else {"times": [1.0], "rates": [reset / 100]}
        )
        fixing = (
            1.0 / discount(rate_then, _years(started, _after(started, months))) - 1.0
        )
        if LOCAL:
            fixing = _euribor(started, months) * _act(360)(
                started, _after(started, months)
            )
        known = [(payment, side * fixing)]
    else:
        index, days = {"USD": ("SOFR", 360), "GBP": ("SONIA", 365)}[currency]
        growth = _compounded(day, started, index, days)
        known = [(0.0, side * growth), (payment, -side)]
    return {
        "type": "SWAP",
        "currency": currency,
        "discount": swap_curves(currency)[0],
        "projection": swap_curves(currency)[1],
        **legs,
        "fixed_rate": rate,
        "notional": notional,
        "payer": payer,
        "known": known,
    }


def _basis_swap(day, spread):
    """Instrument 221: receives the compounded euro short-term rate, pays
    EURIBOR and a spread. Two swaps whose fixed legs are that spread and zero,
    each with its own projection curve."""
    end, notional, out = "2034-09-20", 1e7, []
    for curve, months, rate in (("EUR.ESTR", 12, spread), ("EUR.EURIBOR", 3, 0.0)):
        receives = curve == "EUR.ESTR"
        legs = _swap_legs(day, "EUR", BOOKING, end, months)
        started, ends = next(
            (a, b) for a, b in _periods(BOOKING, end, months) if a <= day < b
        )
        _, _, payment, _ = legs["floating_leg"].pop(0)
        if receives:
            growth = 1.0
            for k in range((_date(day) - _date(started)).days):
                d = date.fromordinal(_date(started).toordinal() + k).isoformat()
                growth *= 1 + [x for since, x in ESTR if since <= d][-1] / 36000
            known = [(0.0, notional * growth), (payment, -notional)]
        else:
            known = [
                (payment, -notional * _euribor(started, 3) * _act(360)(started, ends))
            ]
        out.append({"type": "SWAP", "currency": "EUR", "discount": "EUR.ESTR", "projection": curve, **legs,
                    "fixed_rate": rate, "notional": notional, "payer": receives, "known": known})  # fmt: skip
    return out


def _reference_index(day):
    """The index of an inflation bond: three months earlier, interpolated."""
    d, index = _date(day), DATA["price_index"]
    first = index[f"{d.year}-{d.month - 3:02d}"], index[f"{d.year}-{d.month - 2:02d}"]
    return first[0] + (d.day - 1) / 30 * (first[1] - first[0])


def _linker(day, instrument):
    maturity, frequency, coupon, base = LINKERS[instrument]
    ratio = _reference_index(day) / base
    flows = _flows(day, maturity, frequency, 1e6, coupon)
    return {
        "type": "INFLATION",
        "currency": "EUR",
        "curve": "EUR",
        "inflation": "HICP",
        "issuer": instrument,
        "indexed": [(t, t, ratio * amount) for t, amount in flows],
    }


def _note(day):
    """Instrument 205."""
    end, periods = "2035-01-30", []
    for a, b in _periods(BOOKING, end, 3):
        if b > day:
            periods.append((_years(day, a), _years(day, b), _years(day, b), _thirty(a, b)))  # fmt: skip
    current = periods.pop(0)
    interest = 1e6 * (NOTE_FIXING + 0.015) * current[3]
    return {
        "type": "COLLARED_NOTE",
        "currency": "USD",
        "discount": "USD",
        "projection": "USD",
        "issuer": "205",
        "notional": 1e6,
        "margin": 0.015,
        "cap": 0.075,
        "floor": 0.025,
        "coupons": periods,
        "volatilities": [f"205 {start:.4f}" for start, *_ in periods],
        "known": [(current[2], interest), (_years(day, end), 1e6)],
    }


def _flows(day, maturity, frequency, notional, coupon):
    flows, months = [(_years(day, maturity), notional)], 0
    while _after(maturity, -months) > day:
        if coupon:
            flows.append(
                (
                    _years(day, _after(maturity, -months)),
                    notional * coupon / 100 / frequency,
                )
            )
        months += 12 // frequency
    return flows


def _bond_flows(day, instrument, coupon=None):
    _, maturity, frequency, notional = BONDS[instrument]
    coupon = COUPON[instrument] if coupon is None else coupon
    return _flows(day, maturity, frequency, notional, coupon)


#: On an index, gold or the two euro curves: not in the public data either.
LOCAL_ONLY = {"101", "102", "118", "119", "120", "221", "401", "402", "405"}


def needs_shares(portfolio):
    """Or another series that is not in the public data."""
    return any(
        n in SHARES or n in OPTIONS or n in LOCAL_ONLY for n in instruments(portfolio)
    )


def _booked(share):
    """Level on the booking date: the initial value the banks publish is of 6
    February."""
    if share == "PFE":
        return LOCAL["pfizer_booked"]
    if share in LOCAL["levels"]:
        return LOCAL["levels"][share][0]
    instrument, factor = {
        "BAYN": ("102", LOCAL["bayer_booked_over_initial"]),
        "BARC": ("106", LOCAL["barclays_booked_over_initial"]),
    }[share]
    return abs(DATA["initial_value"][instrument][3]) / 10_000 * factor


def trades(instrument, day=REFERENCE, booked=False, solved=None):
    """The instrument as a list: 221 is made of two swaps."""
    if instrument == "221":
        return _basis_swap(day, (solved or solved_inputs())["221"])
    return [trade(instrument, day, booked)]


def trade(instrument, day=REFERENCE, booked=False):
    """The instrument as our pricers take it, on one of the dates; `booked`
    counts the future on Barclays from its price at booking."""
    if instrument == "102":
        return {"type": "EQUITY", "equity": "BAYN", "quantity": 1e4}
    if instrument in SHARES:
        # The banks' present value is minus the notional, with no booked price;
        # their FX sensitivity of 106 (2,817 EUR) is the gain since booking.
        share, currency, *_ = SHARES[instrument]
        return {
            "type": "EQUITY_FUTURE",
            "equity": share,
            "curve": currency,
            "quantity": -2e4 if share == "NKY" else -1e4,
            "strike": _booked("BARC") if booked and share == "BARC" else 0.0,
            "expiry": _years(day, NEAR),
        }
    if instrument == "101":
        return {"type": "EQUITY_FUTURE", "equity": "SX5E", "curve": "EUR.ESTR", "quantity": 1e3, "strike": 0.0,
                "expiry": _years(day, NEAR)}  # fmt: skip
    if instrument == "118":
        dates = [_after(BOOKING, 12 * k) for k in range(1, 6)]
        return {
            "type": "AUTOCALL",
            "equity": "SX5E",
            "curve": "EUR.ESTR",
            "volatility": "118",
            "initial": LOCAL["sx5e_28_february"],
            **AUTOCALL,
            "dates": [(_years(day, d), _years(day, d) + 10 / 365) for d in dates],
        }
    if instrument in INDEX_OPTIONS:
        index, quantity = INDEX_OPTIONS[instrument]
        return {"type": "EUROPEAN_OPTION", "equity": index, "curve": "EUR.ESTR", "volatility": instrument,
                "quantity": quantity, "strike": _booked(index), "expiry": _years(day, NEAR), "is_call": True}  # fmt: skip
    if instrument in COMMODITIES:
        name, months, quantity, is_call = COMMODITIES[instrument]
        out = {
            "type": "COMMODITY_FORWARD" if is_call is None else "COMMODITY_OPTION",
            "commodity": name,
            "curve": "USD",
            "quantity": quantity,
            "strike": (
                strike_of_brent()
                if name == "BRENT"
                else _commodity(BOOKING, name, months)[1]
            ),
            "expiry": _years(day, _after(BOOKING, months)),
        }
        return (
            out
            if is_call is None
            else {**out, "volatility": instrument, "is_call": is_call}
        )
    if instrument == "205":
        return _note(day)
    if instrument in LINKERS:
        return _linker(day, instrument)
    if instrument == "220":
        start = _after(BOOKING, 6)
        return {
            "type": "RESETTING_SWAP",
            "currency": "EUR",
            "curve": "EUR",
            "basis": "220",
            "notional": 1e7,
            "receive_foreign": True,
            "periods": [
                (_years(day, a), _years(day, b))
                for a, b in _periods(start, _after(start, 60), 3)
            ],
        }
    if instrument == "223":
        # The swap's final fixing, August 2029, is the reference index of
        # 1 November; the base, June 2024, is published.
        ratio = _reference_index(day) / DATA["price_index"]["2024-06"]
        end = _years(day, "2029-09-19")
        return {
            "type": "INFLATION",
            "currency": "EUR",
            "curve": "EUR",
            "inflation": "HICP",
            "indexed": [(_years(day, "2029-11-01"), end, 1e7 * ratio)],
            "fixed": [(end, -1e7 * (1 + INFLATION_RATE) ** 5)],
        }
    if instrument == "530":
        return {
            "type": "CDS_OPTION",
            "currency": "EUR",
            "curve": "EUR",
            "issuer": "529",
            "volatility": "530",
            "valuation": day,
            "expiry": _after(BOOKING, 6),
            "maturity": CDS["529"][2],
            "strike": strike_of_530(),
            "notional": 1e7,
            # A put on the index sells its credit risk: it buys protection.
            # Corrected after the charges were read (WP 37, §15).
            "payer": True,
            "quantity": -1.0,
        }
    if instrument in OPTIONS:
        share, moneyness, expiry, is_call, quantity = OPTIONS[instrument]
        return {
            "type": "AMERICAN_OPTION",
            "equity": share,
            "curve": {"PFE": "USD", "AV": "GBP"}.get(share, "EUR"),
            "volatility": instrument,
            "quantity": quantity,
            "strike": moneyness * _booked(share),
            "expiry": _years(day, expiry),
            "is_call": is_call,
        }
    if instrument in SWAPS:
        return _swap(day, instrument)
    if instrument in SWAPTIONS:
        payer, over = SWAPTIONS[instrument]
        start = _after(BOOKING, 24)
        end = _after(start, 60)
        return {
            "type": "SWAPTION",
            "currency": "EUR",
            "discount": swap_curves("EUR")[0],
            "projection": swap_curves("EUR")[1],
            "volatility": instrument,
            **_swap_legs(day, "EUR", start, end, 6),
            "fixed_rate": par_rate("EUR", start, end, 6) + over,
            "notional": 1e7,
            "payer": payer,
            "expiry": _years(day, start),
            "quantity": -1.0,
        }
    if instrument in BONDS:
        currency = BONDS[instrument][0]
        return {
            "type": "BOND",
            "currency": currency,
            "curve": currency,
            "issuer": instrument,
            "flows": _bond_flows(day, instrument),
        }
    if instrument == "303":
        return {"type": "CASH", "currency": "USD", "amount": 1e7}
    booked = fx(BOOKING)
    if instrument in FORWARDS:
        receive, pay, notional = FORWARDS[instrument]
        receives = notional / booked["GBP"] if instrument == "302" else notional
        pays = {
            "301": notional / booked["USD"],
            "302": notional,
            "310": notional * booked["DKK"],
            "311": notional * booked["BRL"],
        }[instrument]
        expiry, volatility, quantity = _after(BOOKING, 6), "", 1.0
    elif instrument in FX_OPTIONS:
        foreign, moneyness, call, quantity = FX_OPTIONS[instrument]
        receive, pay, receives, pays = (
            "EUR",
            foreign,
            1e7,
            1e7 * moneyness * booked[foreign],
        )
        if not call:
            receive, pay, receives, pays = pay, receive, pays, receives
        expiry, volatility = _after(BOOKING, 12), instrument
    else:
        currency, bought, maturity, _ = CDS[instrument]
        return {
            "type": "CDS",
            "currency": currency,
            "curve": currency,
            "issuer": instrument,
            "valuation": day,
            "maturity": maturity,
            "coupon": 0.01,
            "notional": 1e7 if instrument == "529" else 1e6,
            "protection_buyer": bought,
        }
    return {
        "type": "FX",
        "receive_currency": receive,
        "receive_curve": receive,
        "receive": receives,
        "pay_currency": pay,
        "pay_curve": pay,
        "pay": pays,
        "time": _years(day, expiry),
        "volatility": volatility,
        "quantity": quantity,
    }


# ---- the solved inputs ----


def _commodity(day, name, months):
    """(time, forward price) `months` after booking. Gold is carried at the
    dollar rate, without a lease rate; Brent in proportion to its spot."""
    i, t = DATA["dates"].index(day), _years(day, _after(BOOKING, months))
    if name == "BRENT":
        return t, BRENT_FORWARD * DATA["observed"]["USD.BRENT_SPOT"][i]
    return t, LOCAL["levels"]["GOLD"][i] / discount(curves(day)["USD"], t)


def strike_of_brent():
    """The twelve-month forward of booking is not in the database: the banks'
    call and put at that strike say it, C - P = P(T) (F - K)."""
    pv = DATA["present_value"]
    gap = (pv["4003"][3] + pv["4004"][3]) / 3e4
    forwards = [_commodity(d, "BRENT", 6) for d in WINDOW]
    return sum(
        f - gap / discount(curves(d)["USD"], t) for d, (t, f) in zip(WINDOW, forwards)
    ) / len(WINDOW)


@cache
def strike_of_530():
    """At the money on booking: the spread of the index in the banks' initial
    value of 529, of 6 February, on the curve of 30 January."""
    return _solve(
        lambda x: qm.trade_risks(
            trade("529", BOOKING), market(["529"], {"529": x}, BOOKING)
        )["value"]
        - DATA["initial_value"]["529"][3],
        0.005,
        1e-4,
    )


def _volatility(instrument, day, level):
    if instrument in SWAPTIONS:
        return {"of": "RATE", "underlying": "EUR", "underlying_tenor": 5.0, "level": level,
                "expiry": _years(day, _after(BOOKING, 24))}  # fmt: skip
    if instrument in FX_OPTIONS:
        pair = "_".join(sorted(("EUR", FX_OPTIONS[instrument][0])))
        return {
            "of": "FX",
            "underlying": pair,
            "level": level,
            "expiry": _years(day, _after(BOOKING, 12)),
        }
    if instrument in COMMODITIES:
        name, months, *_ = COMMODITIES[instrument]
        return {"of": "COMMODITY", "underlying": name, "level": level,
                "expiry": _years(day, _after(BOOKING, months))}  # fmt: skip
    if instrument == "530":
        return {"of": "CREDIT", "underlying": "529", "level": level, "expiry": _years(day, _after(BOOKING, 6))}  # fmt: skip
    if instrument in INDEX_OPTIONS:
        share, expiry = INDEX_OPTIONS[instrument][0], NEAR
    elif instrument == "118":
        share, expiry = "SX5E", _after(BOOKING, 60)
    else:
        share, _, expiry, *_ = OPTIONS[instrument]
    return {
        "of": "EQUITY",
        "underlying": share,
        "level": level,
        "expiry": _years(day, expiry),
    }


def market(names, solved, day=REFERENCE, currency="EUR"):
    """What the instruments `names` read, in `currency`."""
    rates = fx(day)
    out = {
        "currency": currency,
        "curves": curves(day),
        "fx": {c: rates[currency] / x for c, x in rates.items() if c != currency},
        "equities": {},
        "issuers": {},
        "volatilities": {},
    }
    i = WINDOW.index(day) if day in WINDOW else None
    for share, home in [
        ("BAYN", "EUR"),
        ("PFE", "USD"),
        *(s[:2] for s in SHARES.values()),
    ]:
        if share in solved:
            level = solved[share] * LOCAL["closes_over_their_mean"][share][i]
            out["equities"][share] = {"currency": home, "spot": level}
    for share, home in (("SX5E", "EUR"), ("SXXP", "EUR"), ("AV", "GBP")):
        level = LOCAL and LOCAL["levels"][share][DATA["dates"].index(day)]
        if level:
            out["equities"][share] = {"currency": home, "spot": level,
                                      "dividend_yield": INDEX_DIVIDENDS if share == "SX5E" and "118" in names else 0.0}  # fmt: skip
    commodities = {}
    for n in names:
        if n in COMMODITIES:
            name, months, _, is_call = COMMODITIES[n]
            commodities.setdefault(name, set()).add(_commodity(day, name, months))
            if is_call is None:
                continue
        if n == "220":
            out["basis"] = {"220": {"currency": "USD", "over": "EUR", "times": [5.0], "rates": [solved[n]]}}  # fmt: skip
        elif n == "223" or n in LINKERS:
            out["inflation"] = {"HICP": {"currency": "EUR", "times": [10.0], "rates": [solved["223"]]}}  # fmt: skip
        elif n == "205":
            for name in _note(day)["volatilities"]:
                out["volatilities"][name] = {"of": "RATE", "underlying": "USD", "expiry": float(name[4:]),
                                             "underlying_tenor": 0.25, "level": NOTE_VOLATILITY}  # fmt: skip
        elif n == "530" or n in INDEX_OPTIONS or n in COMMODITIES or n == "118":
            out["volatilities"][n] = _volatility(n, day, solved[n])
        if n in OPTIONS or n in SWAPTIONS or n in FX_OPTIONS:
            out["volatilities"][n] = _volatility(n, day, solved[n])
        elif n in CDS:
            out["issuers"][n] = {"kind": "CDS", "curve": CDS[n][0], "recovery": RECOVERY.get(n, 0.4),
                                 "tenors": TENORS, "spreads": [solved[n]] * len(TENORS)}  # fmt: skip
        elif n in BONDS or n in LINKERS or n == "205":
            out["issuers"][n] = {
                "kind": "BOND",
                "tenors": TENORS,
                "spreads": [solved[n]] * len(TENORS),
            }
    if "530" in names and "529" not in names:
        out["issuers"].update(market(["529"], solved, day)["issuers"])
    out["commodities"] = {
        name: {"currency": "USD", "times": [t for t, _ in sorted(quotes)],
               "prices": [f for _, f in sorted(quotes)]}
        for name, quotes in commodities.items()
    }  # fmt: skip
    return out


def mean_value(instrument, solved):
    """Average of the value over the ten days of the banks' present value."""
    currency = currency_of(portfolio_of(instrument))
    return sum(
        qm.trade_risks(t, market([instrument], solved, d, currency))["value"]
        for d in WINDOW
        for t in trades(instrument, d, solved=solved)
    ) / len(WINDOW)


@cache
def solved_inputs():
    """The inputs the database does not have, from the banks' medians."""
    pv = {p: v[3] for p, v in DATA["present_value"].items()}
    out = {}
    if LOCAL:
        out = {"PFE": LOCAL["pfizer_mean"], "BAYN": pv["1002"] / 1e4}
        for n, (share, *_) in SHARES.items():
            if share not in out:
                quantity = -trade(n)["quantity"]
                out[share] = _solve(
                    lambda s: mean_value(n, {share: s}) + abs(pv[portfolio_of(n)]),
                    abs(pv[portfolio_of(n)]) / quantity,
                    1.0,
                )
    guess = {**{n: 0.3 for n in OPTIONS if LOCAL}, **{n: 0.007 for n in SWAPTIONS}, **{n: 0.07 for n in FX_OPTIONS},
             **{n: 0.0 for n in BONDS}, **{n: 0.005 for n in CDS}, "223": 0.019, **{n: 0.0 for n in LINKERS},
             "205": 0.005, "220": 0.0005, "403": 0.35, "404": 0.35, "530": 0.25}  # fmt: skip
    if LOCAL:
        guess.update({"118": 0.18, "119": 0.18, "221": 0.0, "405": 0.17})
    for n, start in guess.items():
        if n in ("109", "114", "305", "306", "111"):
            continue
        step = 0.02 if n in OPTIONS or start > 0.1 else start * 0.05 or 1e-4
        out[n] = _solve(
            lambda x: mean_value(n, {**out, n: x}) - pv[portfolio_of(n)], start, step
        )
    # Options in the money do not tell their volatility: the banks' value of
    # the forward 301 differs from ours by 13,000 EUR, 1.2 points of volatility
    # on instrument 306. They take that of the same underlying's other option.
    if LOCAL:
        out["109"], out["114"] = out["110"], out["113"]
        # Worth 4 dollars; and no daily level of the STOXX 600.
        out["111"], out["120"] = out["112"], out["119"]
    out["305"] = out["306"] = out["304"]
    return out


def classes(names):
    issuers = {}
    for n in names:
        if n in CDS:
            issuers[n] = {"bucket": CDS[n][3], "name": NAMES.get(n, n), "factor": "CDS"}
        elif n in BONDS or n in LINKERS or n == "205":
            bucket = ISSUER_BUCKET.get(n, "1")
            issuers[n] = {"bucket": bucket, "name": NAMES.get(n, n), "factor": "BOND"}
        if n == "530":
            issuers["529"] = {"bucket": CDS["529"][3], "name": "529", "factor": "CDS"}
    equities = {share: bucket for share, _, bucket, _ in SHARES.values()}
    return {
        "equities": {**equities, "PFE": "5", "AV": "8", "SX5E": "12", "SXXP": "12"},
        "issuers": issuers,
        "commodities": {"BRENT": "2", "GOLD": "7"},
    }


def positions(portfolio, currency=None):
    """Sensitivities and curvature losses of a portfolio (lot 2's output)."""
    names = instruments(portfolio)
    return qm.frtb_trade_sensitivities(
        [t for n in names for t in trades(n, booked=True)],
        market(names, solved_inputs(), REFERENCE, currency or currency_of(portfolio)),
        classes(names),
        rules="EU",
    )


def capital(portfolio, currency=None, alter=lambda p: p):
    """`alter`: a mistake made on purpose in the positions."""
    currency = currency or currency_of(portfolio)
    p = alter(positions(portfolio, currency))
    return qm.frtb_sbm_capital(
        p["sensitivities"],
        p["curvature"],
        rules="EU",
        reporting_currency=currency,
        erm2_bands={"DKK": 0.0225},
    )
