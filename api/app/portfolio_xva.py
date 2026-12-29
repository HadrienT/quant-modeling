"""xVA of a netting set of a portfolio (blueprint/wp/23-xva.md, lot X13).

The Portfolio page lets one compose netting sets: counterparties, collateral
agreements, and the trades under each (portfolio_counterparties.py,
portfolio_rates.py). This module turns one of them into what the exposure
engine simulates — the trades held today, with the life they have left and
the rates of their contracts — and runs the computation of the xVA page
(xva.py) on it, with the counterparty's rating, sector and recovery and the
netting set's collateral agreement.

Trades on one or several shares enter the netting set too (lot X14), simulated
with the interest rate (xva_equity.py), next to trades in euros or on the
exchange rate if there are: European, American and digital options,
and the library's other products on one share, each by its own script and on
its own dates (#173) -- barriers, averages, lookbacks, notes, variance swaps.

What the engine cannot hold is left out, and said so in the warnings of the
response, never approximated in silence.
"""

from __future__ import annotations

from dataclasses import replace
from datetime import date, timedelta
from typing import Annotated, Dict, List, Literal, Optional, Tuple

import quantmodeling as qm
from pydantic import BaseModel, Field

from . import (
    fixings,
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
    ISSUER_DESCRIPTION,
    EURO_TWO_CURVES_DESCRIPTION,
    VOLATILITY_TERM_STRUCTURE_DESCRIPTION,
    WRONG_WAY_RATES_DESCRIPTION,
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
    own_issuer: Optional[str] = Field(
        default_factory=lambda: None, description=ISSUER_DESCRIPTION
    )
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    cost_of_capital: float = Field(default=0.10, ge=0, le=0.5)
    wrong_way_risk: float = Field(default=0.0, ge=-30.0, le=30.0)
    wrong_way_rates: float = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: 0.0,
        ge=-1.5,
        le=1.5,
        description=WRONG_WAY_RATES_DESCRIPTION,
    )
    jump_at_default: Dict[str, Annotated[float, Field(ge=-0.95, le=2.0)]] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=dict,
        description="Wrong-way risk by a jump, for a netting set with euros or "
        "shares: what the counterparty's default does to the euro ('EUR') or to a "
        "share (its ticker), as a relative move, right after the last margin call. "
        "-0.2: it loses 20 %. A scenario, not an estimate; empty for none, what is "
        "left out does not move. Not together with wrong_way_risk or wrong_way_rates",
    )
    volatility_term_structure: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=VOLATILITY_TERM_STRUCTURE_DESCRIPTION,
    )
    euro_two_curves: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=EURO_TWO_CURVES_DESCRIPTION,
    )
    wrong_way_everywhere: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="Also compute every adjustment -- funding, margin, capital, "
        "the unilateral CVA -- under the scenario of wrong_way_risk, "
        "wrong_way_rates or jump_at_default, in `adjustments.wrong_way`. No other figure moves. "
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
        # Valued on the exercise dates that are left.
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


def _not_in_dollars(name: str, currency: str) -> str:
    return (
        f"{name}: in {currency}. The netting set is simulated in dollars, on the "
        "dollar curve: it is left out."
    )


def _equity_option(
    inst: Instrument, spec: DerivativeSpec, quantity: float, d: date
) -> Tuple[Optional[xva._Spec], Optional[str]]:
    """An option on a share as the engine takes a European, or why not."""
    name = inst.label or inst.id
    if spec.product != "vanilla":
        return None, (
            f"{name}: booked with the retired '{spec.product}' pricer, left out of "
            "this netting set: rebook it as a library product."
        )
    if not spec.underlying or "strike" not in spec.params:
        return None, f"{name}: no listed underlying or no strike; left out."
    if spec.currency != "USD":
        return None, _not_in_dollars(name, spec.currency)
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


def _on_a_share(
    inst: Instrument, spec: ScriptSpec, quantity: float, d: date
) -> Tuple[Optional[xva._Spec], Optional[str], Optional[DerivativeSpec]]:
    """A library product on one share that is neither European nor American, as
    the engine takes it, why not, and the option its share's volatility is
    calibrated on: at its strike, or the level it started from, and its last
    date. A digital whose strike is known is a closed form; the others are
    their script, the events on or before `d` read on the stored closes (the
    rule of the position's marks, fixings.py)."""
    name = inst.label or inst.id
    if spec.currency != "USD":
        return None, _not_in_dollars(name, spec.currency), None
    if d >= spec.expiry:
        return None, f"{name}: expired, nothing is left to simulate.", None
    closes = fixings.stored(spec.underlying, min(spec.start, d) - timedelta(days=10))
    started = closes.at(min(spec.start, d))
    if started is None:
        return (
            None,
            f"{name}: No close of {spec.underlying} on or before "
            f"{min(spec.start, d).isoformat()} is stored. Left out.",
            None,
        )
    level = float(started[1])
    strike = float(spec.terms.get("strike", 1.0)) * level
    option = DerivativeSpec(
        product="vanilla",
        params={"strike": strike if strike > 0.0 else level, "is_call": True},
        underlying=spec.underlying,
        expiry=spec.expiry,
        currency=spec.currency,
    )
    payout = float(spec.terms.get("payout", 0.0))
    if (
        spec.product in portfolio_scripts.XVA_DIGITALS
        and spec.start <= d
        and strike > 0.0
        and payout > 0.0
    ):
        return (
            xva._Spec(
                name,
                "equity_digital",
                portfolio_scripts.XVA_DIGITALS[spec.product],
                portfolio_rates.years(d, spec.expiry),
                payout,
                quantity=quantity,
                rate=strike,
                underlying=spec.underlying,
            ),
            None,
            option,
        )
    try:
        read = fixings.from_closes(
            portfolio_scripts.event_dates(spec.script, spec.start),
            d,
            closes,
            spec.underlying,
        ).fixings
        seen = qm.xva_spot_script(spec.script, d.isoformat(), read)
    except (fixings.MissingFixing, RuntimeError) as exc:
        reason = str(exc).removeprefix("trade 0: ").removeprefix("spot script: ")
        return None, f"{name}: {reason}. Left out of this netting set.", None
    average = None
    if spec.product in portfolio_scripts.XVA_AVERAGES and spec.start <= d:
        average = {**portfolio_scripts.XVA_AVERAGES[spec.product], "strike": strike}
    return (
        xva._Spec(
            name,
            "equity_script",
            True,
            seen["maturity"],
            0.0,
            quantity=quantity,
            script=spec.script,
            underlying=spec.underlying,
            fixings=read,
            average=average,
        ),
        None,
        option,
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
    (portfolio_scripts.struck_option); another product on a share is
    _on_a_share's; a script on the SOFR curve is a scripted trade, valued on every path by the engine's own regression (seen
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
    if not spec.underlying:
        return None, f"{name}: no listed underlying; left out.", None
    return _on_a_share(inst, spec, quantity, d)


def trades(
    pf: Portfolio,
    netting_set_id: str,
    d: date,
    history: Optional[portfolio_rates.RatesHistory] = None,
) -> Tuple[List[xva._Spec], List[str], List[DerivativeSpec]]:
    """The trades held on `d` under a netting set, as the engine takes them,
    what had to be left out, and, for each share its trades are on, the
    option the share's volatility is calibrated on: the longest European or
    American, or, without any, the product that ends last (a note beside an
    option does not change what the option is worth)."""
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
        return specs, said, []
    # In the order the shares are first met in the portfolio.
    calibration: Dict[str, Tuple[Tuple[bool, date], DerivativeSpec]] = {}
    for spec, option in options:
        rank = (spec.kind in _SHARE_OPTIONS, option.expiry)
        best = calibration.get(option.underlying)
        if best is None or rank > best[0]:
            calibration[option.underlying] = (rank, option)
    specs = specs + [s for s, _ in options]
    return specs, said, [option for _, option in calibration.values()]


#: The rate trades with a right or a script, which the engine values along the
#: paths (on nodes of the state for a Bermudan, by regression for a script): on
#: the dollar rate alone. The two-factor simulations (lots X10, X14) regress
#: trades on a share, not these.
_ONE_FACTOR = ("bermudan", "script")
_SHARE_OPTIONS = ("equity_option", "american_option")


def _without_one_factor(specs: List[xva._Spec], said: List[str]) -> List[xva._Spec]:
    """The netting set without what cannot be simulated with the rest, each left
    out and said: the rest is still valued, rather than refused as a whole
    (#173). Next to a second currency or an option on a share, Bermudan
    swaptions and scripts on the rate go. Next to a digital or another product on a share
    alone, they stay and it goes."""
    currency = xva._two_currencies(specs)
    if not any(s.kind in _ONE_FACTOR for s in specs):
        return specs
    if currency or any(s.kind in _SHARE_OPTIONS for s in specs):
        out = _ONE_FACTOR
        factor = "a second currency" if currency else "a share"
        why = (
            "a Bermudan swaption or a script on the interest rate, which the "
            f"simulation with {factor} does not value"
        )
    else:
        out = xva._EQUITY_KINDS
        why = (
            "a product on a share, not simulated next to a Bermudan swaption or a "
            "script on the interest rate"
        )
    said.extend(
        f"{s.description}: {why}. Left out of this netting set."
        for s in specs
        if s.kind in out
    )
    return [s for s in specs if s.kind not in out]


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
        counterparty_issuer=party.issuer,
        own_issuer=req.own_issuer,
        recovery=party.recovery,
        csa=netting_set.csa,
        borrowing_spread=req.borrowing_spread,
        lending_spread=req.lending_spread,
        capital=CapitalInput(cost_of_capital=req.cost_of_capital, sector=party.sector),
        wrong_way_risk=req.wrong_way_risk,
        wrong_way_rates=req.wrong_way_rates,
        jump_at_default=req.jump_at_default,
        volatility_term_structure=req.volatility_term_structure,
        euro_two_curves=req.euro_two_curves,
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
                said.extend(missing)
            except xva_equity.EquityUnavailable as exc:
                if all(s.kind in xva._EQUITY_KINDS for s in specs):
                    raise xva.XvaUnavailable(str(exc)) from exc
                # The other trades do not need the shares.
                said.append(
                    f"The trades on shares are left out of this netting set: {exc}."
                )
            tickers = equity.tickers if equity is not None else []
            specs = [
                s
                for s in specs
                if s.kind not in xva._EQUITY_KINDS or s.underlying in tickers
            ]
        # Once the shares with a market are known: a share without one is no
        # reason to leave a Bermudan out.
        specs = _without_one_factor(specs, said)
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
    """The netting set whose adjustments are differentiated to every market
    quote, its trades at the rates of their contracts."""

    portfolio: Portfolio
    netting_set_id: str
    own_rating: Rating = "A"
    own_issuer: Optional[str] = Field(
        default_factory=lambda: None, description=ISSUER_DESCRIPTION
    )
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    cost_of_capital: Optional[float] = Field(
        default_factory=lambda: None,
        ge=0,
        le=0.5,
        description="Also differentiate the KVA, at this return on the capital of the "
        "valuation. None: no KVA",
    )
    equity_buckets: EquityBuckets = Field(
        default_factory=dict, description=EQUITY_BUCKETS_DESCRIPTION
    )
    volatility_term_structure: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=VOLATILITY_TERM_STRUCTURE_DESCRIPTION,
    )
    euro_two_curves: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="As in the valuation; refused here for a netting set with euros: "
        "the sensitivities are computed under one euro curve",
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
        counterparty_issuer=party.issuer,
        own_issuer=req.own_issuer,
        recovery=party.recovery,
        csa=netting_set.csa,
        borrowing_spread=req.borrowing_spread,
        lending_spread=req.lending_spread,
        sector=party.sector,
        capital=(
            None
            if req.cost_of_capital is None
            else CapitalInput(cost_of_capital=req.cost_of_capital, sector=party.sector)
        ),
        equity_buckets=req.equity_buckets,
        volatility_term_structure=req.volatility_term_structure,
        euro_two_curves=req.euro_two_curves,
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
