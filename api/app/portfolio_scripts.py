"""Script positions of a portfolio (issue 313, lot b3; blueprint/wp/26-
performance.md): products of the script library, booked with their terms
and marked each day of their life.

**Booking.** The product's script is rendered with its terms on the trade
date (product_templates.render, lead_days = 0: the first date falls in the
week that starts on the trade date, whole weeks keeping every date on its
weekday) and stored in the position (portfolio_schemas.ScriptSpec). Its
dates are then the contract's: a later mark replays them, it does not move
them.

**Marks, one per day** (portfolio_valuation, stored once):

- *Past dates are replayed.* An equity script's events on or before the
  day are fixed on the underlying's stored closes (Savine's engine, lot
  16e); a past exercise date is a right that was not used (an exercise is
  booked as a closing trade). A rates script reads no stock: its past events
  that read the curve (df(), fwdRate()) or decide an exercise are taken out
  of the script, their term assignments kept (`season`).
- *A library swaption is physically settled* (issue #809): booked, it is
  the script that enters the swap at the exercise
  (product_templates.physically_settled). Past its exercise date a European
  is the swap entered where it was worth more than nothing on that date's
  curve, and nothing otherwise.
- *Flows already paid stay in the mark.* The ledger has no cash account: a
  product that has paid a coupon would otherwise show the coupon as a loss.
  The mark is the value of what is left **plus what was paid since the
  start**, not compounded -- the convention of the rate trades
  (portfolio_rates.py).
- *Closed form where there is one*, the product's own oracle: the
  European, the digital and the forward of the library (the desk policy of
  portfolio_models.py) once their strike is fixed on their first date
  (Black-Scholes at the smile's vol, cost of carry); bonds and swaps on the
  day's curve (no rate volatility enters a linear payoff); the European
  swaption by Hull-White's closed form on the day's SOFR curve and the
  day's calibration.
- *Monte-Carlo otherwise*, on the model the desk policy chooses for the day
  (stochastic-local vol, local vol, Black-Scholes at the realised-vol proxy
  without a smile; Hull-White calibrated to the day's swaptions for a rates
  script), one seed for every day so that the daily P&L is not simulation
  noise.

Not covered: scripts on several underlyings and quantos (no correlated
history is stored for them yet); they are refused at booking.

**Positions booked before the library** (hand-written pricers,
portfolio_schemas.DerivativeSpec) are rewritten as the library's term
sheets when a portfolio is read (`to_term_sheet`, portfolio_ledger.migrate,
WP 36 lot 4): one payoff writer, the templates.
"""

from __future__ import annotations

import math
import re
from datetime import date, timedelta
from functools import lru_cache
from typing import Any, Callable, Dict, List, Optional, Tuple

import quantmodeling as qm

from . import cancellation, portfolio_rates, product_templates
from .portfolio_marks import Input, Mark, ModelInfo, ModelParam
from .portfolio_schemas import DerivativeSpec, ScriptSpec

#: Monte-Carlo of a script position: as portfolio_models (the same draws
#: every day).
PATHS = 20_000
SEED = 7
#: Hull-White on a government curve: a bond's value does not depend on it.
GOVERNMENT_HW = (0.03, 0.01)
#: Library products marked by a closed form once their first date has fixed
#: their strike: the hand-written pricer of the same payoff.
FIXED_STRIKE = {
    "european-call": ("vanilla", True),
    "european-put": ("vanilla", False),
    "digital-call": ("digital", True),
    "digital-put": ("digital", False),
    "equity-forward": ("future", True),
}
#: Rates products whose value is linear in the curve: the script valued with
#: no rate volatility is their value on the curve.
LINEAR_RATES = {"zero-coupon-bond", "fixed-rate-bond", "interest-rate-swap"}

_ISO = re.compile(r"^\d{4}-\d{2}-\d{2}$")
_CONSTANT = re.compile(r"^\s+\w+ = [-+]?[0-9.]+(?:[eE][-+]?\d+)?\s*$")
_READS_CURVE = re.compile(r"\b(df|fwdRate|fwd|exercise|call)\(")


class BookingError(ValueError):
    """A product the portfolio cannot hold as booked."""


# ── Booking ──────────────────────────────────────────────────────────────────


@lru_cache(maxsize=512)
def event_dates(script: str, start: date) -> Tuple[date, ...]:
    """Every event date of a script, schedules resolved, seen from the day
    before its first date (so that none is historical yet)."""
    events = qm.validate_script(script, (start - timedelta(days=1)).isoformat())[
        "events"
    ]
    return tuple(date.fromisoformat(e["date"]) for e in events)


def book(
    product: str,
    terms: Dict[str, float],
    trade_date: date,
    underlying: Optional[str] = None,
    currency: Optional[str] = None,
    end: Optional[date] = None,
    observation_frequency: Optional[str] = None,
) -> ScriptSpec:
    """The position of a library product booked on `trade_date`: started
    within its week, or, with the term sheet's `end`, exactly on it and
    ending then (its observations every `observation_frequency`, when
    given; WP 36)."""
    t = product_templates.get(product)
    if t.underlyings > 1 or t.quanto:
        raise BookingError(
            f"'{t.title}' is on several underlyings or a quanto: a portfolio holds "
            "single-underlying scripts and rates scripts for now (no correlated "
            "history is stored for the others)"
        )
    if end is None and observation_frequency is None:
        script = product_templates.render(product, terms, trade_date, lead_days=0)
        if product in product_templates.SWAPTIONS:
            script = product_templates.physically_settled(product, script)
    else:
        if t.market == "rates":
            raise BookingError(f"'{t.title}' is a rates product: it takes no end date")
        script = product_templates.render(
            product,
            terms,
            trade_date,
            start=trade_date,
            schedule=product_templates.Schedule(
                end=end, observation_frequency=observation_frequency
            ),
        )
    first = min(date.fromisoformat(d) for d in product_templates._ISO.findall(script))
    dates = event_dates(script, first)
    rates = t.market == "rates"
    if rates:
        if underlying:
            raise BookingError(f"'{t.title}' is a rates product: it takes no ticker")
        ccy = "USD" if t.curve == "sofr" else (currency or "USD")
        if t.curve == "sofr" and ccy != "USD":
            raise BookingError(f"'{t.title}' is on the USD SOFR curve")
    else:
        if not underlying:
            raise BookingError(f"'{t.title}' needs its underlying's ticker")
        ccy = currency or "USD"
    return ScriptSpec(
        product=product,
        title=t.title,
        terms={p.name: float(terms.get(p.name, p.default)) for p in t.params},
        script=script,
        underlying=None if rates else underlying.upper(),
        currency=ccy,
        start=dates[0],
        expiry=dates[-1],
        curve=t.curve if rates else None,
    )


def label(spec: ScriptSpec) -> str:
    who = spec.underlying or (
        "USD SOFR" if spec.curve == "sofr" else f"{spec.currency} curve"
    )
    until = spec.expiry
    if spec.product in product_templates.SWAPTIONS:
        until = last_exercise_date(spec)
    return f"{who} {spec.title or spec.product} {until.isoformat()}"


# ── Seasoning (rates scripts) ────────────────────────────────────────────────


def _blocks(script: str) -> List[Tuple[str, List[str]]]:
    """(header, body lines) of each event block: a date or a schedule()."""
    out: List[Tuple[str, List[str]]] = []
    for line in script.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if not line[0].isspace():
            out.append((line.strip(), []))
        elif out:
            out[-1][1].append(line)
    return out


#: An assignment, top-level or in an `if`: `name = expression`.
_ASSIGN = re.compile(r"^\s+(\w+) = (.+?)\s*$")

#: fix(when, script): the value a one-event script dated `when` pays, read
#: on the curve of `when` (curve_fixer).
Fixer = Callable[[date, str], float]


def _constants(body: List[str]) -> List[str]:
    """The term assignments of an event: `name = number` outside any `if`,
    of a name the event does not assign again."""
    names = [m[1] for m in map(_ASSIGN.match, body) if m]
    out: List[str] = []
    depth = 0
    for b in body:
        word = b.split()[0].lower()
        if word == "endif":
            depth -= 1
        m = _CONSTANT.match(b)
        if m and depth == 0 and names.count(b.split()[0]) == 1:
            out.append(b)
        if word == "if":
            depth += 1
    return out


def _not_exercised(body: List[str]) -> List[str]:
    """A past event with its right not used: every exercise() / call()
    condition false (an exercise is booked as a closing trade)."""
    out = []
    for b in body:
        while m := re.search(r"\b(?:exercise|call)\(", b):
            depth, end = 1, m.end()
            while depth:
                depth += {"(": 1, ")": -1}.get(b[end], 0)
                end += 1
            b = b[: m.start()] + "1 < 0" + b[end:]
        out.append(b)
    return out


def _fixed_state(
    header: str, body: List[str], constants: List[str], fix: Optional[Fixer]
) -> List[str]:
    """What a past event that reads the curve assigned -- a floating rate
    fixed at its reset, the swap a European swaption entered -- as literals,
    each read on the curve of the event's own date: the state the events
    after it read."""
    terms = _constants(body)
    known = {b.split()[0] for b in terms}
    names = dict.fromkeys(m[1] for m in map(_ASSIGN.match, body) if m)
    run = [b for b in body if not b.lstrip().startswith("pays ")]
    out: List[str] = []
    for name in names:
        if name in known:
            continue
        if fix is None:
            raise ValueError(
                f"the past event of {header} fixes '{name}' on the curve: seasoning "
                "it needs the curve of that date"
            )
        probe = "\n".join([header] + constants + run + [f"    pays {name}"]) + "\n"
        out.append(f"    {name} = {fix(date.fromisoformat(header), probe)!r}")
    return out


def season(
    script: str, d: date, fix: Optional[Fixer] = None
) -> Tuple[str, List[Tuple[date, str]]]:
    """A rates script as it stands on `d`: each past dated event that reads
    the curve or decides an exercise is taken out -- a coupon already fixed,
    a right not used -- its constant assignments (the terms) kept on its
    date, and what it fixed on the curve (a floating rate at its reset)
    kept as a literal read on the curve of that date by `fix` (issue #803).
    Returns the script and the events taken out that paid something (date,
    the event as a script with the terms before it), whose amounts the mark
    adds back."""
    kept: List[str] = []
    paid: List[Tuple[date, str]] = []
    constants: List[str] = []
    for header, body in _blocks(script):
        dated = _ISO.match(header) is not None
        past = dated and date.fromisoformat(header) <= d
        if past and any(_READS_CURVE.search(b) for b in body):
            body = _not_exercised(body)
            consts = _constants(body)
            if any("pays" in b for b in body):
                paid.append(
                    (
                        date.fromisoformat(header),
                        "\n".join([header] + constants + body) + "\n",
                    )
                )
            consts += _fixed_state(header, body, constants, fix)
            if consts:
                kept.append("\n".join([header] + consts))
            constants += consts
            continue
        if not dated and any(_READS_CURVE.search(b) for b in body):
            # a schedule that reads the curve could be partly past: no
            # library product writes one
            if date.fromisoformat(header.split("(")[1].split(",")[0].strip()) <= d:
                raise ValueError(
                    "a past schedule() that reads the curve cannot be seasoned"
                )
        kept.append("\n".join([header] + body))
        constants += _constants(body)
    return "\n\n".join(kept) + "\n", paid


def for_exposure(script: str, d: date, fix: Optional[Fixer] = None) -> Optional[str]:
    """The script with nothing on or before `d`, for the exposure engine
    (which replays no fixing): the terms of the past events, and the rates
    they fixed (season), carried into the first future one. None when
    nothing is left."""
    script, _ = season(script, d, fix)
    head: List[str] = []
    out: List[str] = []
    for header, body in _blocks(script):
        dated = _ISO.match(header) is not None
        if dated and date.fromisoformat(header) <= d:
            head += _constants(body)
            continue
        if not dated:
            raise ValueError(
                "a schedule() in a rates script is not supported by the exposure engine"
            )
        out.append("\n".join([header] + (head if not out else []) + body))
    return "\n\n".join(out) + "\n" if out else None


_FIXED: Dict[Tuple[str, date, tuple, tuple], float] = {}


def curve_fixer(curve_of: Callable[[date], Tuple[Any, Any]]) -> Fixer:
    """A Fixer on `curve_of(when)` = (times, discount factors) of the curve
    of `when`: the one-event script valued the day before on that curve
    with no rate volatility (its flow deterministic), grown back over the
    day -- as a past coupon is (_paid_amount)."""

    def fix(when: date, script: str) -> float:
        times, dfs = curve_of(when)
        key = (script, when, tuple(times), tuple(dfs))
        if key not in _FIXED:
            res = _hw_price(
                script,
                when - timedelta(days=1),
                (None, times, dfs, 0.03, None, None),
                1e-12,
                1_000,
            )
            [day] = qm.rate_curve_discount_factors(
                list(times), list(dfs), [1.0 / 365.0]
            )
            _FIXED[key] = float(res["npv"]) / day
        return _FIXED[key]

    return fix


# ── Marks ────────────────────────────────────────────────────────────────────


def mark(spec: ScriptSpec, d: date, md: Any, today: Optional[date] = None) -> Mark:
    """The mark of one script position on `d`, in its currency."""
    if d >= spec.expiry:
        return Mark(
            None,
            spec.currency,
            note=f"expired on {spec.expiry}: book its settlement as a closing trade",
        )
    try:
        if spec.curve is not None:
            return _mark_rates(spec, d, md)
        return _mark_equity(spec, d, md, today or date.today())
    except portfolio_rates.NoMark as exc:
        return Mark(None, spec.currency, note=str(exc))
    except cancellation.Cancelled:  # no mark: it would be stored as failed
        raise
    except Exception as exc:  # noqa: BLE001 — one position must not sink the book
        return Mark(None, spec.currency, note=f"pricing failed: {exc}")


def _mark_equity(spec: ScriptSpec, d: date, md: Any, today: date) -> Mark:
    from .portfolio_valuation import mark_view

    T = max((spec.expiry - d).days / 365.25, 1e-6)
    kind = FIXED_STRIKE.get(spec.product)
    if kind is not None and d >= spec.start:
        got = md.closes_from(spec.underlying, spec.start).at(spec.start)
        if got is not None:
            s0 = float(got[1])
            m = mark_view(_fixed_strike_view(spec, kind, s0, T), d, md, today)
            if m.model is not None:
                m.model.params.insert(
                    0,
                    ModelParam(
                        "initial level s0",
                        s0,
                        status="observed" if got[0] == spec.start else "stale",
                        source=f"{spec.underlying} close of {got[0]}, the script's first date",
                    ),
                )
            return m
    view = DerivativeSpec(
        product="script",
        params={
            "spot": 1.0,
            "rate": 0.0,
            "dividend": 0.0,
            "vol": 0.2,
            "maturity": T,
            "start_date": spec.start.isoformat(),
            "script": spec.script,
            "title": spec.title or spec.product,
        },
        underlying=spec.underlying,
        expiry=spec.expiry,
        currency=spec.currency,
    )
    return mark_view(view, d, md, today)


def _fixed_strike_view(
    spec: ScriptSpec, kind: Tuple[str, bool], s0: float, T: float
) -> DerivativeSpec:
    """The desk policy's view of a library product whose strike its first
    date fixed (portfolio_models: the market inputs are the day's)."""
    kind, call = kind
    k = float(spec.terms.get("strike", 1.0))
    base = {"spot": s0, "maturity": T, "rate": 0.0, "dividend": 0.0, "strike": k * s0}
    if kind == "vanilla":
        params = {**base, "vol": 0.2, "is_call": call, "engine": "analytic"}
    elif kind == "digital":
        params = {
            **base,
            "vol": 0.2,
            "is_call": call,
            "payoff_type": "cash_or_nothing",
            "cash_amount": float(spec.terms.get("payout", 1.0)),
        }
    else:
        params = {**base, "notional": float(spec.terms.get("notional", 1.0))}
    return DerivativeSpec(
        product=kind,
        params=params,
        underlying=spec.underlying,
        expiry=spec.expiry,
        currency=spec.currency,
    )


def _curve_of(spec: ScriptSpec, d: date, md: Any):
    """(curve date, times, discount factors, a, sigma, source) of the day."""
    if spec.curve == "sofr":
        hist: portfolio_rates.RatesHistory = md.rates_history
        obs, times, dfs = hist.curve("USD", d)
        a, sigma = hist.hull_white("USD", obs)
        return obs, times, dfs, a, sigma, f"USD SOFR swap curve of {obs} (DTCC)"
    got = md.curve(spec.currency).at(d)
    if got is None:
        raise portfolio_rates.NoMark(
            f"no {spec.currency} government curve on or before {d}"
        )
    obs, (times, dfs) = got
    a, sigma = GOVERNMENT_HW
    return (
        obs,
        list(times),
        list(dfs),
        a,
        sigma,
        f"{spec.currency} government curve of {obs}",
    )


def _hw_price(
    script: str, d: date, curve, sigma: float, paths: int, fixings=None
) -> dict:
    _, times, dfs, a, _, _ = curve
    return cancellation.stoppable(
        qm.price_script,
        script,
        1.0,
        0.0,
        0.0,
        1e-12,
        d.isoformat(),
        n_paths=paths,
        seed=SEED,
        model="hull_white",
        hull_white={"mean_reversion": a, "sigma": sigma, "rho": 0.0},
        curve_times=list(times),
        curve_dfs=list(dfs),
        historical_fixings=fixings or {},
    )


_PAID: Dict[Tuple[str, date], float] = {}


def _paid_amount(spec: ScriptSpec, when: date, event: str, md: Any) -> float:
    """What a past event that read the curve paid, on the curve of its own
    date: the event valued the day before on that curve with no rate
    volatility (its flows deterministic), grown back over the day."""
    key = (spec.script, when)
    if key not in _PAID:
        curve = _curve_of(spec, when, md)
        eve = when - timedelta(days=1)
        res = _hw_price(event, eve, curve, 1e-12, 1_000)
        _, times, dfs = curve[:3]
        [day] = qm.rate_curve_discount_factors(list(times), list(dfs), [1.0 / 365.0])
        _PAID[key] = float(res["npv"]) / day
    return _PAID[key]


def _mark_rates(spec: ScriptSpec, d: date, md: Any) -> Mark:
    curve = _curve_of(spec, d, md)
    obs, times, dfs, a, sigma, source = curve
    script, taken_out = season(
        spec.script, d, curve_fixer(lambda when: _curve_of(spec, when, md)[1:3])
    )
    fixings = {
        e.isoformat(): [1.0] for e in event_dates(spec.script, spec.start) if e <= d
    }
    paid = sum(_paid_amount(spec, when, ev, md) for when, ev in taken_out)
    std_error: Optional[float] = None
    european = spec.product == "european-swaption"
    if european and d < exercise_date(spec):
        value, engine = (
            _swaption_closed_form(spec, d, times, dfs, a, sigma),
            "closed form",
        )
        paid_replay = 0.0
    else:
        # a European past its exercise is the swap it entered, or nothing
        linear = european or spec.product in LINEAR_RATES
        res = _hw_price(
            script,
            d,
            curve,
            1e-12 if linear else sigma,
            1_000 if linear else PATHS,
            fixings,
        )
        value = float(res["npv"])
        paid_replay = float(res.get("historical_payments", 0.0))
        engine = (
            "the curve (no rate volatility enters a linear payoff)"
            if linear
            else "Monte-Carlo, Longstaff-Schwartz"
        )
        if not linear:
            std_error = float(res["mc_std_error"])
    paid += paid_replay
    hw = [
        ModelParam(
            "mean reversion a",
            a,
            status="calibrated" if spec.curve == "sofr" else "default",
            source=source,
        ),
        ModelParam(
            "short-rate vol σ",
            sigma,
            status="calibrated" if spec.curve == "sofr" else "default",
            source=(
                "Hull-White fitted to the ATM swaption vols of the day's trades"
                if spec.curve == "sofr"
                else "a bond's value does not depend on it"
            ),
        ),
    ]
    params = hw + [ModelParam(k, v, status="contract") for k, v in spec.terms.items()]
    if paid:
        params.append(
            ModelParam(
                "flows already paid",
                paid,
                status="observed",
                source="kept in the mark, not compounded: the ledger has no cash account",
            )
        )
    return Mark(
        value + paid,
        spec.currency,
        [
            Input(
                f"curve ({source})",
                "observed" if (d - obs).days <= 7 else "stale",
                None,
                obs,
            )
        ],
        model=ModelInfo(
            "Hull-White on the "
            + ("SOFR curve" if spec.curve == "sofr" else "government curve"),
            f"the product's script: {engine}",
            "A rates script is valued on the day's curve, its short rate calibrated to the day's "
            "swaptions; past coupons are replayed on the curve of their own date.",
            params,
            std_error=std_error,
        ),
    )


def _curve_dates(script: str) -> List[date]:
    """The payment dates of a library swap or swaption: those its df() read."""
    return sorted(
        {
            date.fromisoformat(x)
            for x in re.findall(r"df\((\d{4}-\d{2}-\d{2})\)", script)
        }
    )


def exercise_date(spec: ScriptSpec) -> date:
    """The (first) exercise date of a library swaption: the last event
    before the first payment of its swap."""
    first_paid = _curve_dates(spec.script)[0]
    return max(d for d in event_dates(spec.script, spec.start) if d < first_paid)


def last_exercise_date(spec: ScriptSpec) -> date:
    """The last date a library swaption can be exercised, which names it.
    `expiry` is that date only for one booked in cash before #809: since, it
    is the last payment of the swap."""
    if spec.product == "bermudan-swaption":
        # exercisable on every reset, the last one being the payment before
        # the swap's end
        paid = _curve_dates(spec.script)
        if len(paid) > 1:
            return paid[-2]
    return exercise_date(spec)


def cash_settled(spec: ScriptSpec) -> bool:
    """A library swaption booked before #809: its script pays the swap's
    value at the exercise and has no event on the swap's last payment."""
    return (
        spec.product in product_templates.SWAPTIONS
        and _curve_dates(spec.script)[-1] > spec.expiry
    )


def _swaption_closed_form(
    spec: ScriptSpec, d: date, times, dfs, a: float, sigma: float
) -> float:
    """Hull-White's closed form on the script's own dates (the oracle of its
    Monte-Carlo, pricing_service._price_sofr_closed_form)."""
    expiry = exercise_date(spec)
    paid = _curve_dates(spec.script)
    probe = "".join(f"{x.isoformat()}\n    x = 0\n" for x in [expiry] + paid)
    t = [e["t"] for e in qm.validate_script(probe, d.isoformat())["events"]]
    periods = [(s, e, e - s) for s, e in zip(t[:-1], t[1:])]
    side = float(spec.terms.get("side", 1.0))
    out = qm.hull_white_swap_on_dates(
        list(times),
        list(dfs),
        a,
        sigma,
        periods,
        float(spec.terms["strike"]),
        side > 0,
        float(spec.terms["notional"]) * abs(side),
        [t[0]],
    )
    return float(out["european"])


# ── Positions booked before the library (WP 36 lot 4) ────────────────────────


def _library_terms(spec: DerivativeSpec, s0: float) -> Optional[Tuple[str, dict, str]]:
    """(slug, terms, observation frequency) of the library product with the
    payoff of a hand-written position, its levels in fractions of s0, the
    close it was struck on; None when the library has no such term sheet."""
    p = spec.params
    call = bool(p.get("is_call", True))
    side = "call" if call else "put"
    k = float(p.get("strike", 0.0)) / s0
    if spec.product == "vanilla":
        return f"european-{side}", {"strike": k}, None
    if spec.product == "american_vanilla":
        return f"american-{side}", {"strike": k}, None
    if spec.product == "digital":
        return (
            f"digital-{side}",
            {"strike": k, "payout": float(p.get("cash_amount", 1.0))},
            None,
        )
    if spec.product == "future":
        return (
            "equity-forward",
            {"strike": k, "notional": float(p.get("notional", 1.0))},
            None,
        )
    # the path-dependent ones were observed on every close: daily schedules
    if spec.product == "asian" and call and p.get("average_type") != "geometric":
        return "asian-call", {"strike": k}, "1D"
    if spec.product == "lookback" and call:
        if p.get("style") == "floating-strike":
            return "floating-lookback-call", {}, "1D"
        if p.get("extremum", "maximum") == "maximum":
            return "fixed-lookback-call", {"strike": k}, "1D"
    if spec.product == "barrier" and not float(p.get("rebate", 0.0) or 0.0):
        level = float(p.get("barrier_level", 0.0)) / s0
        kind = str(p.get("barrier_kind", ""))
        if kind == "up-and-out" and call:
            return "up-and-out-call", {"strike": k, "barrier": level}, "1D"
        if kind == "down-and-in" and not call:
            return "down-and-in-put", {"strike": k, "barrier": level}, "1D"
    return None


#: The library options the xVA engine takes, and which of them are calls.
XVA_OPTIONS = {
    "european-call": True,
    "european-put": False,
    "american-call": True,
    "american-put": False,
}
#: The library digitals it values in closed form, and which of them are calls.
XVA_DIGITALS = {"digital-call": True, "digital-put": False}
#: The library options on an average: the variables of their script that hold
#: the sum and the number of fixings, what SA-CCR reads them by (CRE52.42).
XVA_AVERAGES = {"asian-call": {"sum": "acc", "count": "n", "is_call": True}}
#: Exercise dates never further apart than this many days are "any day": the
#: xVA engine then exercises on its own dates (a week and its holidays).
ANY_DAY = 10


def exercise_dates(spec: ScriptSpec, d: date) -> Optional[Tuple[date, ...]]:
    """The dates after `d` on which a library American can be exercised, when
    it has few; None for one exercisable on (about) any day. A past date is a
    right that was not used. (The last gap is not looked at: the library's
    daily schedule stops some days before the expiry, more of them when the
    product is stretched to a longer life.)"""
    left = tuple(
        e for e in event_dates(spec.script, spec.start) if e > d and e > spec.start
    )
    gaps = [(b - a).days for a, b in zip(left[:-2], left[1:-1])]
    return None if gaps and max(gaps) <= ANY_DAY else left


def struck_option(spec: ScriptSpec) -> Optional[DerivativeSpec]:
    """A library European or American as the option its first date struck: the
    strike k of the start's stored close, in money (the xVA engine's equity
    option; when it is exercised is the position's: exercise_dates). None for
    another product, or before that close is stored."""
    from . import fixings

    if spec.product not in XVA_OPTIONS or not spec.underlying:
        return None
    s0 = fixings.close_on(spec.underlying, spec.start)
    if s0 is None:
        return None
    return DerivativeSpec(
        product="vanilla",
        params={
            "strike": float(spec.terms.get("strike", 1.0)) * s0,
            "is_call": XVA_OPTIONS[spec.product],
        },
        underlying=spec.underlying,
        expiry=spec.expiry,
        currency=spec.currency,
    )


def not_converted(spec: DerivativeSpec) -> str:
    """Why a position booked with a hand-written pricer is still one (it is
    then not marked): no library product has its payoff, or the close its
    levels are struck on is not stored."""
    if not spec.underlying:
        return (
            f"booked with the retired '{spec.product}' pricer on no listed "
            "underlying: rebook it as a library product on a ticker"
        )
    if _library_terms(spec, 1.0) is None:
        return (
            f"booked with the retired '{spec.product}' pricer, whose payoff the "
            "product library has no term sheet for: rebook it as a library product"
        )
    return (
        f"booked with the retired '{spec.product}' pricer; No close of "
        f"{spec.underlying} is stored on its first trade, so its levels in % of "
        "it are unknown and it is not rewritten as a library term sheet"
    )


def to_term_sheet(
    spec: DerivativeSpec, opened: date, s0: float
) -> Optional[ScriptSpec]:
    """A hand-written position as the library's term sheet of the same
    payoff (WP 36 lot 4): started on `opened` (its first trade), on whose
    close s0 its levels were struck, and ending on its expiry. None when the
    library has no such product (a quanto, a geometric Asian, a barrier with
    a rebate...): the position then stays as it was, and is not marked."""
    if not spec.underlying or spec.expiry <= opened:
        return None
    found = _library_terms(spec, s0)
    if found is None:
        return None
    slug, terms, frequency = found
    try:
        return book(
            slug,
            terms,
            opened,
            spec.underlying,
            spec.currency,
            end=spec.expiry,
            observation_frequency=frequency,
        )
    except ValueError:
        return None


__all__ = [
    "BookingError",
    "book",
    "cash_settled",
    "event_dates",
    "exercise_date",
    "curve_fixer",
    "for_exposure",
    "not_converted",
    "struck_option",
    "to_term_sheet",
    "label",
    "last_exercise_date",
    "mark",
    "season",
]
