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
RECOVERY = {"504": 0.25, "505": 0.25, "518": 0.25}
#: Quotes of an issuer's spreads: one level, solved for, on the traded tenors.
TENORS = [0.5, 1.0, 2.0, 3.0, 4.0, 5.0, 7.0, 10.0, 15.0, 20.0, 30.0]
#: Coupons in %, the eighth the initial values imply (test_the_coupons...).
COUPON = {"207": 0.0, "212": 5.5, "213": 4.25, "215": 0.875}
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
    for cached in (curves, par_rate, solved_inputs):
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
    USD: SOFR swaps, or Treasury par yields without the local file. GBP:
    SONIA, then gilts. JPY: TONA, then government bonds. The par yields of
    bonds are taken as zero rates. DKK: the euro's, to which it is
    pegged.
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
        out["USD"] = _ois_curve(
            {_tenor(k): v[i] for k, v in LOCAL["sofr_swaps"].items()}
        )
    return {k: {"currency": k, **v} for k, v in out.items()}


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
}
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
}
FORWARDS = {
    "301": ("USD", "EUR", 1e7),
    "302": ("EUR", "GBP", 1e7),
    "310": ("EUR", "DKK", 1e7),
}
FX_OPTIONS = {  # foreign currency, strike over spot, call on the euro, quantity
    "304": ("USD", 1.1, True, 1.0),
    "305": ("USD", 0.9, True, 1.0),
    "306": ("USD", 1.0, True, -1.0),
    "307": ("GBP", 1.1, True, -1.0),
    "308": ("JPY", 1.1, False, 1.0),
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
NAMES = {"508": "507", "510": "509", "212": "207"}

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
}


def instruments(portfolio):
    """Portfolio N0ij holds instrument Nij alone (section 3 of the annex)."""
    if portfolio in COMBINATIONS:
        return COMBINATIONS[portfolio].split()
    return [portfolio[0] + portfolio[2:]]


def portfolio_of(instrument):
    return instrument[0] + "0" + instrument[1:]


def currency_of(portfolio):
    """The currency the banks report in (sections 2 to 4 of the annex)."""
    if portfolio == "1107":
        return "EUR"
    first = instruments(portfolio)[0]
    if first in SHARES:
        return SHARES[first][1]
    for table in (SWAPS, BONDS, CDS):
        if first in table:
            return table[first][0]
    return "USD" if first == "112" else "EUR"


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
    curve = curves(BOOKING)[currency]
    legs = _swap_legs(BOOKING, currency, start, end, months)
    annuity = sum(a * discount(curve, p) for _, _, p, a in legs["fixed_leg"])
    floating = discount(curve, _years(BOOKING, start)) - discount(
        curve, legs["fixed_leg"][-1][1]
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
        known = [(payment, side * fixing)]
    else:
        index, days = {"USD": ("SOFR", 360), "GBP": ("SONIA", 365)}[currency]
        growth = _compounded(day, started, index, days)
        known = [(0.0, side * growth), (payment, -side)]
    return {
        "type": "SWAP",
        "currency": currency,
        "discount": currency,
        "projection": currency,
        **legs,
        "fixed_rate": rate,
        "notional": notional,
        "payer": payer,
        "known": known,
    }


def _bond_flows(day, instrument, coupon=None):
    _, maturity, frequency, notional = BONDS[instrument]
    coupon = COUPON[instrument] if coupon is None else coupon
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


def needs_shares(portfolio):
    return any(
        n in SHARES or n in OPTIONS or n == "102" for n in instruments(portfolio)
    )


def _booked(share):
    """Level on the booking date: the initial value the banks publish is of 6
    February."""
    if share == "PFE":
        return LOCAL["pfizer_booked"]
    instrument, factor = {
        "BAYN": ("102", LOCAL["bayer_booked_over_initial"]),
        "BARC": ("106", LOCAL["barclays_booked_over_initial"]),
    }[share]
    return abs(DATA["initial_value"][instrument][3]) / 10_000 * factor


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
    if instrument in OPTIONS:
        share, moneyness, expiry, is_call, quantity = OPTIONS[instrument]
        return {
            "type": "AMERICAN_OPTION",
            "equity": share,
            "curve": "USD" if share == "PFE" else "EUR",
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
            "discount": "EUR",
            "projection": "EUR",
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
        receives = {"301": notional, "302": notional / booked["GBP"], "310": notional}[
            instrument
        ]
        pays = {
            "301": notional / booked["USD"],
            "302": notional,
            "310": notional * booked["DKK"],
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
    i = WINDOW.index(day)
    for share, home in [
        ("BAYN", "EUR"),
        ("PFE", "USD"),
        *(s[:2] for s in SHARES.values()),
    ]:
        if share in solved:
            level = solved[share] * LOCAL["closes_over_their_mean"][share][i]
            out["equities"][share] = {"currency": home, "spot": level}
    for n in names:
        if n in OPTIONS or n in SWAPTIONS or n in FX_OPTIONS:
            out["volatilities"][n] = _volatility(n, day, solved[n])
        elif n in CDS:
            out["issuers"][n] = {"kind": "CDS", "curve": CDS[n][0], "recovery": RECOVERY.get(n, 0.4),
                                 "tenors": TENORS, "spreads": [solved[n]] * len(TENORS)}  # fmt: skip
        elif n in BONDS:
            out["issuers"][n] = {
                "kind": "BOND",
                "tenors": TENORS,
                "spreads": [solved[n]] * len(TENORS),
            }
    return out


def mean_value(instrument, solved):
    """Average of the value over the ten days of the banks' present value."""
    currency = currency_of(portfolio_of(instrument))
    values = [
        qm.trade_risks(trade(instrument, d), market([instrument], solved, d, currency))[
            "value"
        ]
        for d in WINDOW
    ]
    return sum(values) / len(values)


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
             **{n: 0.0 for n in BONDS}, **{n: 0.005 for n in CDS}}  # fmt: skip
    for n, start in guess.items():
        if n in ("109", "114", "305", "306"):
            continue
        step = 0.02 if n in OPTIONS else start * 0.05 or 1e-4
        out[n] = _solve(
            lambda x: mean_value(n, {**out, n: x}) - pv[portfolio_of(n)], start, step
        )
    # Options in the money do not tell their volatility: the banks' value of
    # the forward 301 differs from ours by 13,000 EUR, 1.2 points of volatility
    # on instrument 306. They take that of the same underlying's other option.
    if LOCAL:
        out["109"], out["114"] = out["110"], out["113"]
    out["305"] = out["306"] = out["304"]
    return out


def classes(names):
    issuers = {}
    for n in names:
        if n in CDS:
            issuers[n] = {"bucket": CDS[n][3], "name": NAMES.get(n, n), "factor": "CDS"}
        elif n in BONDS:
            bucket = "1" if BONDS[n][0] == "EUR" else "2"
            issuers[n] = {"bucket": bucket, "name": NAMES.get(n, n), "factor": "BOND"}
    equities = {share: bucket for share, _, bucket, _ in SHARES.values()}
    return {"equities": {**equities, "PFE": "5"}, "issuers": issuers}


def positions(portfolio, currency=None):
    """Sensitivities and curvature losses of a portfolio (lot 2's output)."""
    names = instruments(portfolio)
    return qm.frtb_trade_sensitivities(
        [trade(n, booked=True) for n in names],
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
