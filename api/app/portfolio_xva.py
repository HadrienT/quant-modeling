"""xVA of a netting set of a portfolio (blueprint/wp/23-xva.md, lot X13).

The Portfolio page lets one compose netting sets: counterparties, collateral
agreements, and the trades under each (portfolio_counterparties.py,
portfolio_rates.py). This module turns one of them into what the exposure
engine simulates — the trades held today, with the life they have left and
the rates of their contracts — and runs the computation of the xVA page
(xva.py) on it, with the counterparty's rating, sector and recovery and the
netting set's collateral agreement.

Equity options enter the netting set too (lot X14): European and American
options on one or several shares, simulated with the interest rate
(xva_equity.py).

What the engine cannot hold is left out, and said so in the warnings of the
response, never approximated in silence.
"""

from __future__ import annotations

from dataclasses import replace
from datetime import date
from typing import Annotated, Dict, List, Literal, Optional, Tuple

import quantmodeling as qm
from pydantic import BaseModel, Field

from . import (
    portfolio_counterparties,
    portfolio_ledger,
    portfolio_rates,
    portfolio_scripts,
    xva,
    xva_equity,
)
from .portfolio_schemas import (
    DerivativeSpec,
    ScriptSpec,
    Instrument,
    Portfolio,
    RateFxSpec,
    whole_years,
)
from .xva_schemas import (
    CapitalInput,
    Rating,
    XvaRequest,
    XvaResponse,
    EQUITY_BUCKETS_DESCRIPTION,
    EquityBuckets,
    XvaSensitivitiesRequest,
    XvaSensitivitiesResponse,
)


class PortfolioXvaRequest(BaseModel):
    """A netting set of the portfolio, and what is the bank's own: its
    rating, its funding spreads, the return it wants on capital. The
    counterparty's side comes from the portfolio."""

    portfolio: Portfolio
    netting_set_id: str
    own_rating: Rating = "A"
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    cost_of_capital: float = Field(default=0.10, ge=0, le=0.5)
    wrong_way_risk: float = Field(default=0.0, ge=-30.0, le=30.0)
    jump_at_default: Dict[str, Annotated[float, Field(ge=-0.95, le=2.0)]] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=dict,
        description="Wrong-way risk by a jump, for a netting set with euros or "
        "shares: what the counterparty's default does to the euro ('EUR') or to a "
        "share (its ticker), as a relative move, right after the last margin call. "
        "-0.2: it loses 20 %. A scenario, not an estimate; empty for none, what is "
        "left out does not move. Not together with wrong_way_risk",
    )
    wrong_way_everywhere: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="Also compute every adjustment -- funding, margin, capital, "
        "the unilateral CVA -- under the scenario of wrong_way_risk or of "
        "jump_at_default, in `adjustments.wrong_way`. No other figure moves. "
        "Not with a stressed calibration of the capital's exposure model",
    )
    funding_detail: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="Also compute the funding adjustments on the collateral called "
        "on the day's value, and the FVA of a desk that funds it as well, in "
        "`adjustments.funding`. No other figure moves",
    )
    own_wrong_way_risk: float = Field(
        default_factory=lambda: 0.0,
        ge=-30.0,
        le=30.0,
        description="The same as wrong_way_risk for the bank's own default, seen "
        "from the counterparty: > 0, the bank defaults more often where it owes. "
        "Read by `adjustments.wrong_way` alone: needs wrong_way_everywhere, and "
        "no jump_at_default",
    )
    paths: int = Field(default=10000, ge=1000, le=50000)
    seed: int = Field(default=42, ge=0, le=2**31 - 1)
    pfe_confidence: float = Field(default=0.95, gt=0.5, lt=1.0)
    device: Literal["auto", "cpu", "gpu"] = "auto"


def _rate_fx(
    inst: Instrument,
    spec: RateFxSpec,
    quantity: float,
    d: date,
    history: portfolio_rates.RatesHistory,
) -> Tuple[List[xva._Spec], Optional[str]]:
    """The trade as the engine takes it on `d` — one trade, or two for a swap
    that has started — or why it is left out."""
    made, note = _rate_fx_trade(inst, spec, quantity, d, history)
    return ([] if made is None else made if isinstance(made, list) else [made]), note


def _rate_fx_trade(
    inst: Instrument,
    spec: RateFxSpec,
    quantity: float,
    d: date,
    history: portfolio_rates.RatesHistory,
):
    name = inst.label or inst.id
    t = portfolio_rates.years
    if spec.product == "fx_forward":
        if d >= spec.maturity:
            return None, f"{name}: delivered, nothing is left to simulate."
        return (
            xva._Spec(
                name,
                "fx_forward",
                spec.payer,
                t(d, spec.maturity),
                spec.notional,
                quantity=quantity,
                rate=spec.fixed_rate,
            ),
            None,
        )
    if spec.product == "swaption":
        if d >= spec.start:
            return None, (
                f"{name}: expired. If it was exercised, book the swap entered as a "
                "trade of its own."
            )
        return (
            xva._Spec(
                name,
                "swaption",
                spec.payer,
                float(whole_years(spec.start, spec.maturity)),
                spec.notional,
                start=t(d, spec.start),
                quantity=quantity,
                currency=spec.currency,
                rate=spec.fixed_rate,
            ),
            None,
        )
    if spec.product == "bermudan":
        dates = portfolio_rates.bermudan_exercises(spec, d)
        if not dates:
            return None, f"{name}: its last exercise date has passed."
        # Valued by regression, on the exercise dates that are left.
        return (
            xva._Spec(
                name,
                "bermudan",
                spec.payer,
                float(whole_years(dates[0], spec.maturity)),
                spec.notional,
                start=t(d, dates[0]),
                quantity=quantity,
                currency=spec.currency,
                rate=spec.fixed_rate,
            ),
            None,
        )
    left = [p for p in portfolio_rates.schedule(spec) if p > d]
    if not left:
        return None, f"{name}: matured, nothing is left to simulate."
    if spec.product == "cross_currency_swap":
        # Between two coupon dates the coupon in progress is paid in full on
        # the next one: the engine counts the dates back from the maturity.
        return (
            xva._Spec(
                name,
                "cross_currency_swap",
                spec.payer,
                t(d, spec.maturity) if d > spec.start else float(len(left)),
                spec.notional,
                quantity=quantity,
                rate=spec.fixed_rate,
                foreign_rate=spec.foreign_rate,
                domestic_notional=spec.domestic_notional,
            ),
            None,
        )
    # A swap. Not started, or starting today: as it is.
    if d <= spec.start:
        return (
            xva._Spec(
                name,
                "swap",
                spec.payer,
                float(len(left)),
                spec.notional,
                start=t(d, spec.start),
                quantity=quantity,
                currency=spec.currency,
                rate=spec.fixed_rate,
            ),
            None,
        )
    # Started. The coupon in progress was fixed on its first day: both legs
    # pay a known amount on the next coupon date, and the coupons after it
    # are a swap that starts then.
    pay = portfolio_rates.schedule(spec)
    reset = max([spec.start] + [p for p in pay if p <= d])
    try:
        fixing = history.fixing(spec.currency, reset)
    except portfolio_rates.NoMark as exc:
        return (
            None,
            f"{name}: {exc}; its coupon in progress is unknown, it is left out.",
        )
    sign = 1.0 if spec.payer else -1.0
    made = [
        xva._Spec(
            f"{name}: coupon in progress, fixed on {reset}",
            "cashflow",
            spec.payer,
            t(d, left[0]),
            sign * spec.notional * (fixing - spec.fixed_rate),
            quantity=quantity,
            currency=spec.currency,
            swap=(spec.notional, t(d, spec.maturity)),
        )
    ]
    if len(left) > 1:
        made.append(
            xva._Spec(
                f"{name}: coupons after {left[0]}",
                "swap",
                spec.payer,
                float(len(left) - 1),
                spec.notional,
                start=t(d, left[0]),
                quantity=quantity,
                currency=spec.currency,
                rate=spec.fixed_rate,
            )
        )
    return made, None


def _equity_option(
    inst: Instrument, spec: DerivativeSpec, quantity: float, d: date
) -> Tuple[Optional[xva._Spec], Optional[str]]:
    """An option on a share as the engine takes a European, or why not."""
    name = inst.label or inst.id
    if spec.product != "vanilla":
        return None, (
            f"{name}: the engine takes European and American options on a share. An "
            f"option that is {spec.product.replace('_', ' ')} is left out of this "
            "netting set."
        )
    if not spec.underlying or "strike" not in spec.params:
        return None, f"{name}: no listed underlying or no strike; left out."
    if spec.currency != "USD":
        return None, (
            f"{name}: in {spec.currency}. The netting set is simulated in dollars, "
            "on the dollar curve: it is left out."
        )
    if d >= spec.expiry:
        return None, f"{name}: expired, nothing is left to simulate."
    call = bool(spec.params.get("is_call", True))
    return (
        xva._Spec(
            name,
            "equity_option",
            call,
            portfolio_rates.years(d, spec.expiry),
            1.0,  # one option is on one share
            quantity=quantity,
            rate=float(spec.params["strike"]),
            underlying=spec.underlying,
        ),
        None,
    )


def _script_trade(
    inst: Instrument,
    spec: ScriptSpec,
    quantity: float,
    d: date,
    history: Optional[portfolio_rates.RatesHistory] = None,
) -> Tuple[Optional[xva._Spec], Optional[str], Optional[DerivativeSpec]]:
    """A script position as the engine takes it: a European
    or an American of the library is the equity option its first date struck
    (portfolio_scripts.struck_option); a script on the SOFR curve is a
    scripted trade, valued on every path by the engine's own regression (seen
    from `d`: its past events taken out, their terms and the rates they fixed
    carried, each read on the curve of its reset); anything else is left out,
    and said."""
    name = inst.label or inst.id
    option = portfolio_scripts.struck_option(spec)
    if option is not None:
        made, note = _equity_option(inst, option, quantity, d)
        if made is None:
            return None, note, None
        if spec.product.startswith("american"):
            dates = portfolio_scripts.exercise_dates(spec, d)
            made = replace(
                made,
                kind="american_option",
                exercise_times=(
                    None
                    if dates is None
                    else tuple(portfolio_rates.years(d, e) for e in dates)
                ),
            )
        return made, note, option
    if spec.product in portfolio_scripts.XVA_OPTIONS:
        return (
            None,
            f"{name}: No close of {spec.underlying} on or before its start "
            f"{spec.start.isoformat()} is stored, so its strike is unknown. Left out.",
            None,
        )
    if spec.curve == "sofr":
        history = history or portfolio_rates.RatesHistory()
        script = portfolio_scripts.for_exposure(
            spec.script,
            d,
            portfolio_scripts.curve_fixer(lambda when: history.curve("USD", when)[1:]),
        )
        if script is None or d >= spec.expiry:
            return None, f"{name}: expired, nothing is left to simulate.", None
        events = qm.validate_script(script, d.isoformat(), "ACT/365F")["events"]
        note = None
        if portfolio_scripts.cash_settled(spec):
            # booked before issue #809, whose script pays at the exercise
            note = (
                f"{name}: booked as a cash-settled swaption, so its exposure "
                "stops on its exercise date. Rebook it for the physically settled "
                "one, which carries the swap entered to its end."
            )
        return (
            xva._Spec(
                name,
                "script",
                True,
                events[-1]["t"],
                0.0,
                quantity=quantity,
                script=script,
            ),
            note,
            None,
        )
    if spec.curve:
        return (
            None,
            f"{name}: a script on the {spec.currency} government curve; the engine "
            "simulates the SOFR curve. Left out of this netting set.",
            None,
        )
    return (
        None,
        f"{name}: the engine takes European and American options on a share. This "
        "script is left out of this netting set.",
        None,
    )


def trades(
    pf: Portfolio,
    netting_set_id: str,
    d: date,
    history: Optional[portfolio_rates.RatesHistory] = None,
) -> Tuple[List[xva._Spec], List[str], List[DerivativeSpec]]:
    """The trades held on `d` under a netting set, as the engine takes them,
    what had to be left out, and, for each share its equity options are on,
    the option the share's volatility is calibrated on: the longest one."""
    held = portfolio_ledger.holdings(pf, d)
    # The fixing of a coupon in progress is read on the curve of its reset.
    history = history or portfolio_rates.RatesHistory()
    specs: List[xva._Spec] = []
    options: List[Tuple[xva._Spec, DerivativeSpec]] = []
    said: List[str] = []
    for inst in pf.instruments:
        if inst.netting_set_id != netting_set_id:
            continue
        h = held.get(inst.id)
        if h is None or abs(h.quantity) < portfolio_ledger.QTY_EPS:
            continue
        if isinstance(inst.spec, ScriptSpec):
            spec, note, option = _script_trade(inst, inst.spec, h.quantity, d, history)
            if option is not None:
                options.append((spec, option))
            elif spec is not None:
                specs.append(spec)
        elif isinstance(inst.spec, DerivativeSpec):
            note = (
                f"{inst.label or inst.id}: "
                f"{portfolio_scripts.not_converted(inst.spec)}. Left out."
            )
        else:
            made, note = _rate_fx(inst, inst.spec, h.quantity, d, history)
            specs.extend(made)
        if note:
            said.append(note)
    if not options:
        return _without_regression(specs, said), said, []
    # Beside the dollar rate the engine has a second currency with its
    # exchange rate, or shares: not both.
    if xva._two_currencies(specs):
        said.append(
            "This netting set holds trades in euros or on the exchange rate, which "
            "take the engine's second factor: its equity options are left out."
        )
        return _without_regression(specs, said), said, []
    # In the order the shares are first met in the portfolio.
    calibration: Dict[str, DerivativeSpec] = {}
    for _, option in options:
        longest = calibration.get(option.underlying)
        if longest is None or option.expiry > longest.expiry:
            calibration[option.underlying] = option
    specs = specs + [s for s, _ in options]
    return _without_regression(specs, said), said, list(calibration.values())


#: The trades the engine values by regression (lot X4): on the dollar rate
#: alone, the two-factor simulations (lots X10, X14) do not regress.
_REGRESSION = ("bermudan", "script")


def _without_regression(specs: List[xva._Spec], said: List[str]) -> List[xva._Spec]:
    """The netting set without its trades valued by regression when it has a
    second factor (a second currency or a share), each left out and said: the
    rest of the netting set is still valued, as the equity options next to a
    second currency are left out rather than the whole netting set refused
    (#173)."""
    second = xva._two_currencies(specs) or any(
        s.kind in xva._EQUITY_KINDS for s in specs
    )
    if not second:
        return specs
    factor = "a second currency" if xva._two_currencies(specs) else "a share"
    for s in specs:
        if s.kind in _REGRESSION:
            said.append(
                f"{s.description}: valued by regression, which the simulation with "
                f"{factor} does not do. Left out of this netting set."
            )
    return [s for s in specs if s.kind not in _REGRESSION]


def request(req: PortfolioXvaRequest) -> XvaRequest:
    """The request of the xVA page this netting set comes to: the
    counterparty's rating, sector and recovery, its collateral agreement."""
    found = portfolio_counterparties.netting_set(req.portfolio, req.netting_set_id)
    if found is None:
        raise xva.XvaInputError(
            f"The portfolio has no netting set {req.netting_set_id!r}."
        )
    party, netting_set = found
    return XvaRequest(
        portfolio="ledger",
        counterparty_rating=party.rating,
        own_rating=req.own_rating,
        recovery=party.recovery,
        csa=netting_set.csa,
        borrowing_spread=req.borrowing_spread,
        lending_spread=req.lending_spread,
        capital=CapitalInput(cost_of_capital=req.cost_of_capital, sector=party.sector),
        wrong_way_risk=req.wrong_way_risk,
        jump_at_default=req.jump_at_default,
        wrong_way_everywhere=req.wrong_way_everywhere,
        own_wrong_way_risk=req.own_wrong_way_risk,
        funding_detail=req.funding_detail,
        paths=req.paths,
        seed=req.seed,
        pfe_confidence=req.pfe_confidence,
        device=req.device,
    )


def _book(pf: Portfolio, netting_set_id: str) -> xva.Book:
    party, netting_set = portfolio_counterparties.netting_set(pf, netting_set_id)

    def book(as_of: date):
        specs, said, calibration = trades(pf, netting_set_id, as_of)
        equity = None
        if calibration:
            try:
                equity, missing = xva_equity.markets(calibration, as_of)
            except xva_equity.EquityUnavailable as exc:
                raise xva.XvaUnavailable(str(exc)) from exc
            said.extend(missing)
            specs = [
                s
                for s in specs
                if s.kind not in xva._EQUITY_KINDS or s.underlying in equity.tickers
            ]
        return (
            f"{party.name}: {netting_set.name}",
            "The trades of this portfolio under this netting set, with the life "
            "they have left on the date of the swap curve and the rates of their "
            "contracts.",
            specs,
            said,
            equity,
        )

    return book


def _checked(portfolio: Portfolio) -> Portfolio:
    try:
        pf = portfolio_ledger.migrate(portfolio)
        portfolio_ledger.validate(pf)
    except ValueError as exc:
        raise xva.XvaInputError(str(exc)) from exc
    return pf


def compute(
    req: PortfolioXvaRequest, today: Optional[date] = None
) -> Tuple[XvaRequest, XvaResponse]:
    """Exposure and xVA of the netting set on today's market, and the
    request of the xVA page it was run as (for the audit record)."""
    pf = _checked(req.portfolio)
    run = request(req)
    return run, xva.compute(run, today, _book(pf, req.netting_set_id))


class PortfolioXvaSensitivitiesRequest(BaseModel):
    """The netting set whose CVA, DVA and FVA are differentiated to every
    market quote: its dollar swaps and European swaptions, at the rates of
    their contracts."""

    portfolio: Portfolio
    netting_set_id: str
    own_rating: Rating = "A"
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    equity_buckets: EquityBuckets = Field(
        default_factory=dict, description=EQUITY_BUCKETS_DESCRIPTION
    )
    paths: int = Field(default=5000, ge=1000, le=20000)
    seed: int = Field(default=42, ge=0, le=2**31 - 1)


def compute_sensitivities(
    req: PortfolioXvaSensitivitiesRequest, today: Optional[date] = None
) -> XvaSensitivitiesResponse:
    """The sensitivities of the netting set's adjustments, by adjoint
    differentiation, with the counterparty and the collateral agreement of
    the ledger."""
    pf = _checked(req.portfolio)
    found = portfolio_counterparties.netting_set(pf, req.netting_set_id)
    if found is None:
        raise xva.XvaInputError(
            f"The portfolio has no netting set {req.netting_set_id!r}."
        )
    party, netting_set = found
    run = XvaSensitivitiesRequest(
        portfolio="ledger",
        counterparty_rating=party.rating,
        own_rating=req.own_rating,
        recovery=party.recovery,
        csa=netting_set.csa,
        borrowing_spread=req.borrowing_spread,
        lending_spread=req.lending_spread,
        sector=party.sector,
        equity_buckets=req.equity_buckets,
        paths=req.paths,
        seed=req.seed,
    )
    return xva.compute_sensitivities(run, today, _book(pf, req.netting_set_id))


__all__ = [
    "PortfolioXvaRequest",
    "PortfolioXvaSensitivitiesRequest",
    "compute",
    "compute_sensitivities",
    "request",
    "trades",
]
