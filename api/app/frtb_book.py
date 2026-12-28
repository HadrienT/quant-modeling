"""The trial portfolios of the FRTB page: a few vanilla trades dealt at the
market of the day, with what the capital texts need to know of them
(blueprint/wp/37-frtb-sa.md §13).

A trade is a dictionary of `qm.trade_risks`; `Deal` adds its words and its
exposure to a default. The issuers are not companies: "an industrial company
rated BBB" has the spread of the index of its rating.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date
from typing import Any, Callable, Dict, List, Optional, Tuple

from .frtb_market import SHARE, Curve, Market

NOTIONAL = 10_000_000.0
#: Fixed at the size of a few million dollars, so that a price of the share
#: does not change what is held.
SHARES = 20_000.0
FX_NOTIONAL = 5_000_000.0
RECOVERY = 0.4  # senior unsecured, the convention of the ISDA standard model
#: Standard coupons of the North American contract.
CDS_COUPON = {"BBB": 0.01, "BB": 0.05}
#: Tenors the flat spread of an issuer is quoted on: those of the credit
#: spread class (MAR21.9(1)) and the traded ones around them.
_SPREAD_TENORS = [0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0]


@dataclass(frozen=True)
class Issuer:
    name: str
    #: "AAA", "BBB" or "BB", in the scale of the agencies.
    rating: str


INDUSTRIAL_BBB = Issuer("Industrial company, BBB", "BBB")
INDUSTRIAL_BB = Issuer("Industrial company, BB", "BB")
#: S&P AAA and Moody's Aaa, checked on 2026-12-27 against their reports on the
#: notes of October 2026. To be revised here if it changes.
SHARE_ISSUER = Issuer("Microsoft", "AAA")


@dataclass(frozen=True)
class Deal:
    label: str
    terms: str
    trade: Dict[str, Any]
    #: The issuers whose spread the trade reads: key in the market -> issuer.
    issuers: Tuple[Tuple[str, Issuer], ...] = ()
    #: The exposure to a default, but for the value and the rating.
    default: Optional[Tuple[Issuer, Dict[str, Any]]] = None


def _money(x: float, currency: str = "USD") -> str:
    return f"{currency} {x / 1e6:g}m"


def _percent(x: float, digits: int = 3) -> str:
    return f"{100.0 * x:.{digits}f} %"


# ── Interest rates ───────────────────────────────────────────────────────────


def _periods(start: float, years: int) -> List[Tuple[float, float, float, float]]:
    """Annual periods, each counting for one year, as the bootstrap of the
    curve has them."""
    return [
        (start + k, start + k + 1.0, start + k + 1.0, 1.0) for k in range(int(years))
    ]


def _par_rate(curve: Curve, start: float, years: int) -> float:
    annuity = sum(curve.discount(start + k) for k in range(1, years + 1))
    return (curve.discount(start) - curve.discount(start + years)) / annuity


def _swap_terms(curve: Curve, start: float, years: int, payer: bool, notional: float):
    legs = _periods(start, years)
    return {
        "currency": "USD",
        "discount": "USD",
        "projection": "USD",
        "fixed_leg": legs,
        "floating_leg": legs,
        "fixed_rate": _par_rate(curve, start, years),
        "notional": notional,
        "payer": payer,
    }


def _swap(m: Market, years: int, payer: bool, notional: float) -> Deal:
    terms = _swap_terms(m.usd(), 0.0, years, payer, notional)
    return Deal(
        f"{years}-year swap, fixed rate {'paid' if payer else 'received'}",
        f"{_money(notional)} against SOFR at {_percent(terms['fixed_rate'])}",
        {"type": "SWAP", **terms},
    )


def _payer_swap(m: Market) -> Deal:
    return _swap(m, 10, True, NOTIONAL)


def _receiver_swap(m: Market) -> Deal:
    return _swap(m, 2, False, 4 * NOTIONAL)


def _sold_swaption(m: Market) -> Deal:
    expiry, tenor, _ = m.swaption_vol()
    terms = _swap_terms(m.usd(), expiry, int(tenor), True, NOTIONAL)
    return Deal(
        "Payer swaption sold",
        f"{_money(NOTIONAL)}, {expiry:g} y into {tenor:g} y, struck at the forward "
        f"rate, {_percent(terms['fixed_rate'])}",
        {
            "type": "SWAPTION",
            **terms,
            "volatility": "SWAPTION",
            "expiry": expiry,
            "quantity": -1.0,
        },
    )


# ── Credit ───────────────────────────────────────────────────────────────────


def _bond(m: Market) -> Deal:
    issuer, years = INDUSTRIAL_BBB, 5
    curve, spread = m.usd(), m.spread(issuer.rating)
    annuity = sum(
        Curve([1.0], [spread]).discount(t) * curve.discount(t)
        for t in range(1, years + 1)
    )
    last = Curve([1.0], [spread]).discount(years) * curve.discount(years)
    coupon = (1.0 - last) / annuity
    flows = [(float(t), NOTIONAL * coupon) for t in range(1, years)]
    flows.append((float(years), NOTIONAL * (1.0 + coupon)))
    return Deal(
        f"{years}-year bond, bought",
        f"{_money(NOTIONAL)} of senior debt of an {_words(issuer)} at par, annual "
        f"coupon {_percent(coupon)}",
        {
            "type": "BOND",
            "currency": "USD",
            "curve": "USD",
            "issuer": f"{issuer.rating}:BOND",
            "flows": flows,
        },
        ((f"{issuer.rating}:BOND", issuer),),
        (
            issuer,
            {
                "instrument": "BOND",
                "seniority": "SENIOR",
                "notional": NOTIONAL,
                "maturity": float(years),
            },
        ),
    )


def _words(issuer: Issuer) -> str:
    return f"industrial company rated {issuer.rating}"


def cds_maturity(day: date, years: int = 5) -> date:
    """The maturity of the standard contract: 20 June for the trades of 20 March
    to 19 September, 20 December for the others (the semi-annual roll of ISDA,
    in force since December 2015)."""
    if date(day.year, 3, 20) <= day < date(day.year, 9, 20):
        return date(day.year + years, 6, 20)
    rolled = day.year if day >= date(day.year, 9, 20) else day.year - 1
    return date(rolled + years, 12, 20)


def _cds(m: Market, issuer: Issuer, buys: bool) -> Deal:
    m.usd(), m.spread(issuer.rating)  # read, and refused, before the pricing
    maturity = cds_maturity(m.as_of)
    coupon = CDS_COUPON[issuer.rating]
    return Deal(
        f"5-year CDS, protection {'bought' if buys else 'sold'}",
        f"{_money(NOTIONAL)} on an {_words(issuer)}, to {maturity.isoformat()}, "
        f"coupon {_percent(coupon, 0)}",
        {
            "type": "CDS",
            "currency": "USD",
            "curve": "USD",
            "issuer": f"{issuer.rating}:CDS",
            "valuation": m.as_of.isoformat(),
            "maturity": maturity.isoformat(),
            "coupon": coupon,
            "notional": NOTIONAL,
            "protection_buyer": buys,
        },
        ((f"{issuer.rating}:CDS", issuer),),
        (
            issuer,
            {
                "instrument": "CDS",
                "seniority": "SENIOR",
                "notional": -NOTIONAL if buys else NOTIONAL,
                "maturity": (maturity - m.as_of).days / 365.0,
            },
        ),
    )


def _cds_bought(m: Market) -> Deal:
    return _cds(m, INDUSTRIAL_BBB, True)


def _cds_sold(m: Market) -> Deal:
    return _cds(m, INDUSTRIAL_BB, False)


# ── The share, and the euro ──────────────────────────────────────────────────


def _shares(m: Market) -> Deal:
    m.share()
    return Deal(
        f"{SHARE} shares, bought",
        f"{SHARES:,.0f} shares",
        {"type": "EQUITY", "equity": SHARE, "quantity": SHARES},
        default=(SHARE_ISSUER, {"instrument": "EQUITY", "seniority": "EQUITY"}),
    )


def _calls(m: Market) -> Deal:
    spot, _ = m.share()
    m.usd(), m.share_vol(1.0)
    return Deal(
        f"{SHARE} calls, sold",
        f"{SHARES:,.0f} American calls, 1 y, struck at the close",
        {
            "type": "AMERICAN_OPTION",
            "equity": SHARE,
            "curve": "USD",
            "volatility": SHARE,
            "quantity": -SHARES,
            "strike": spot,
            "expiry": 1.0,
            "is_call": True,
        },
        default=(
            SHARE_ISSUER,
            {
                "instrument": "EQUITY_DERIVATIVE",
                "seniority": "EQUITY",
                "value_at_zero": 0.0,  # a call on a share worth nothing
                "maturity": 1.0,
            },
        ),
    )


def _euros(m: Market) -> Deal:
    time = 0.5
    forward = m.eurusd() * m.eur().discount(time) / m.usd().discount(time)
    return Deal(
        "Euros sold forward",
        f"{_money(FX_NOTIONAL, 'EUR')} in 6 months at {forward:.4f}",
        {
            "type": "FX",
            "receive_currency": "USD",
            "receive_curve": "USD",
            "receive": FX_NOTIONAL * forward,
            "pay_currency": "EUR",
            "pay_curve": "EUR",
            "pay": FX_NOTIONAL,
            "time": time,
        },
    )


# ── The portfolios ───────────────────────────────────────────────────────────

_RATES = (_payer_swap, _receiver_swap, _sold_swaption)
_CREDIT = (_bond, _cds_bought, _cds_sold)
_EQUITY = (_shares, _calls)


@dataclass(frozen=True)
class Portfolio:
    label: str
    lesson: str
    deals: Tuple[Callable[[Market], Deal], ...]


PORTFOLIOS: Dict[str, Portfolio] = {
    "desk": Portfolio(
        "Whole desk",
        "Every trade of the three other books, and euros sold forward. The charges "
        "of the risk classes add up: the texts recognise no diversification between "
        "them.",
        (*_RATES, *_CREDIT, *_EQUITY, _euros),
    ),
    "rates": Portfolio(
        "Rates",
        "Two swaps in opposite directions, and a swaption sold: the swaps offset "
        "only as far as the correlation between tenors allows, and the option adds "
        "vega and curvature.",
        _RATES,
    ),
    "credit": Portfolio(
        "Credit",
        "A bond hedged by a CDS on the same issuer, and protection sold on a "
        "weaker one. The hedge removes the default risk of the first almost "
        "entirely; the second carries the charge.",
        _CREDIT,
    ),
    "equity": Portfolio(
        "Equity",
        "Shares held against calls sold. The calls lower the delta, and add a "
        "curvature charge: a large rise costs more than the delta says.",
        _EQUITY,
    ),
}


def deals(portfolio: str, market: Market) -> List[Deal]:
    return [deal(market) for deal in PORTFOLIOS[portfolio].deals]


def market_argument(book: List[Deal], m: Market) -> Dict[str, Any]:
    """The market of `qm.trade_risks`, with only what `book` reads."""
    trades = [d.trade for d in book]
    out: Dict[str, Any] = {"currency": "USD", "curves": {}}

    def curve(name: str, c: Curve) -> None:
        out["curves"][name] = {"currency": name, "times": c.times, "rates": c.rates}

    kinds = {t["type"] for t in trades}
    if kinds - {"EQUITY"}:
        curve("USD", m.usd())
    if "FX" in kinds:
        curve("EUR", m.eur())
        out["fx"] = {"EUR": m.eurusd()}
    if any("equity" in t for t in trades):
        spot, dividend = m.share()
        out["equities"] = {
            SHARE: {"currency": "USD", "spot": spot, "dividend_yield": dividend}
        }
    vols: Dict[str, Any] = {}
    if "SWAPTION" in kinds:
        expiry, tenor, vol = m.swaption_vol()
        vols["SWAPTION"] = {
            "of": "RATE",
            "underlying": "USD",
            "expiry": expiry,
            "underlying_tenor": tenor,
            "level": vol,
        }
    if "AMERICAN_OPTION" in kinds:
        vols[SHARE] = {
            "of": "EQUITY",
            "underlying": SHARE,
            "expiry": 1.0,
            "level": m.share_vol(1.0),
        }
    out["volatilities"] = vols
    issuers: Dict[str, Any] = {}
    for d in book:
        for key, issuer in d.issuers:
            spreads = [m.spread(issuer.rating)] * len(_SPREAD_TENORS)
            quote = {"kind": "BOND", "tenors": _SPREAD_TENORS, "spreads": spreads}
            if key.endswith(":CDS"):
                quote |= {"kind": "CDS", "curve": "USD", "recovery": RECOVERY}
            issuers[key] = quote
    out["issuers"] = issuers
    return out
