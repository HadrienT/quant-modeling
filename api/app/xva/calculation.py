"""xVA of a netting set and its sensitivities: one call to the library each."""

from __future__ import annotations

import re
import threading
import time
from contextlib import contextmanager
from datetime import date
from typing import TYPE_CHECKING, Callable, Dict, Iterator, List, Optional, Tuple, Union

import quantmodeling as qm

from .. import (
    cancellation,
    compute_slots,
    option_smiles,
    rates_derivatives,
    spot_volatility,
    xva_fx,
)

if TYPE_CHECKING:  # pragma: no cover — xva_equity imports the portfolio modules
    from ..xva_equity import AssetMarket, EquityMarkets
from ..xva_schemas import (
    AdjustmentRisks,
    CorrelationEstimate,
    CreditInput,
    EquityCorrelation,
    EquityMarket,
    EquityBucketSource,
    ExposureProfileOut,
    ForeignMarket,
    FxVolatilityPoint,
    HistoricalCurrencies,
    HistoricalDynamics,
    HullWhiteInput,
    InitialMarginOut,
    JumpAtDefaultOut,
    OptionSmileOut,
    SaCvaOut,
    SensitivityAdjustments,
    SpotVolatilityPoint,
    XvaMarket,
    XvaRequest,
    XvaResponse,
    XvaSensitivitiesRequest,
    XvaSensitivitiesResponse,
    XvaTrade,
)
from . import sa_cva
from .base import (
    NOTIONAL,
    XvaInputError,
    XvaUnavailable,
    _BUSINESS_DAYS,
    _EQUITY_KINDS,
    _FX_KINDS,
    _NOT_DIFFERENTIATED,
)
from .demos import PORTFOLIOS, _Spec
from .market import (
    _Rates,
    _credit_warning,
    _currencies_argument,
    _hazard_curve,
    _historical,
    _historical_currencies,
    _party,
    _rates_market,
    _spreads,
)
from .trades import (
    Volatility,
    _adjustments,
    _asset_trades,
    _calibrated_shares,
    _has_asset,
    _on_their_smiles,
    _pricing_exposure,
    _profile,
    _script_specs,
    _trades,
    _two_currencies,
    _two_currency_trades,
)
from .capital import (
    _INVESTMENT_GRADE,
    _capital,
    _capital_inputs,
    _capital_method,
    _default_rate,
    _margin_model,
    _stressed_calibration,
    _stressed_out,
    _stressed_warnings,
)
from .methodology_text import (
    RATE_LEVEL_TENOR,
    jump_explanation,
    methodology,
    sensitivities_methodology,
)

#: The trades of a netting set that is not one of PORTFOLIOS, once the date
#: of the market is known: (label, what to say about it, trades, warnings,
#: the shares its equity options are on — None without any).
Book = Callable[
    [date], Tuple[str, str, List[_Spec], List[str], Optional["EquityMarkets"]]
]


def _netting_set(
    req: Union[XvaRequest, XvaSensitivitiesRequest],
    book: Optional[Book],
    rates: _Rates,
    warnings: List[str],
) -> Tuple[str, str, List[_Spec], Optional["EquityMarkets"]]:
    """Label, lesson, trades and shares of the netting set: a
    portfolio's (`book`, whose notes join `warnings`) or a demonstration one."""
    if book is not None:
        label, lesson, specs, said, equity = book(rates.as_of)
        warnings.extend(said)
        return label, lesson, specs, equity
    if req.portfolio not in PORTFOLIOS:
        raise XvaInputError(
            "A netting set of a portfolio is computed from the Portfolio page, "
            "which sends its trades."
        )
    label, lesson, specs = PORTFOLIOS[req.portfolio]
    return label, lesson, specs, None


def _dated_netting_set(
    req: Union[XvaRequest, XvaSensitivitiesRequest],
    book: Optional[Book],
    today: Optional[date],
    warnings: List[str],
) -> Tuple[_Rates, str, str, List[_Spec], Optional["EquityMarkets"]]:
    """The dollar market and the netting set on its day: the latest one with a
    dollar curve, or with euros the latest one with what both currencies need.
    The rates of both, the exchange rate, the shares and the trades are then those
    of that day; the credit curves keep their own dates."""
    rates = _rates_market(today)
    said: List[str] = []
    found = _netting_set(req, book, rates, said)
    if _two_currencies(found[2]):
        latest = rates.as_of
        try:
            day, lacking = xva_fx.common_day(latest, today, req.euro_two_curves)
        except xva_fx.TwoCurrencyUnavailable as exc:
            raise XvaUnavailable(str(exc)) from exc
        if lacking is not None:
            rates = _rates_market(day)
            said = [
                f"Valued on {day.isoformat()}, the last day with the market data of "
                f"both currencies: on {latest.isoformat()} {lacking}."
                + (" Its trades are those held on that day." if book else "")
            ]
            found = _netting_set(req, book, rates, said)
    warnings.extend(said)
    return (rates, *found)


def _two_currency_market(
    rates: _Rates,
    term_structure: bool,
    warnings: List[str],
    correlations: Optional[xva_fx.Correlations] = None,
    two_curves: bool = False,
    longest: float = 0.0,
) -> xva_fx.TwoCurrencyMarket:
    """`longest`: the end of the last trade in euros or on the exchange rate."""
    hull_white = (rates.mean_reversion, rates.sigma)
    try:
        market = xva_fx.market(
            rates.as_of,
            rates.times,
            rates.dfs,
            hull_white,
            correlations=correlations,
            two_curves=two_curves,
        )
        end = market.rates.discount_end
        if end is not None and longest > end + 1.0 + 1e-9:
            raise XvaUnavailable(
                f"The €STR swaps of {rates.as_of.isoformat()} stop at {end:g} years and "
                f"a trade in euros runs to {longest:g}: there is no curve to discount "
                "it on. Ask for one euro curve, or for a shorter trade."
            )
        since = market.rates.long_window_start
        if since is not None:
            warnings.append(
                f"The euro rate model is calibrated on the swaptions traded since "
                f"{since.isoformat()}, a longer window than usual: the "
                f"{rates_derivatives.MARKET_WINDOW_DAYS} days before "
                f"{rates.as_of.isoformat()} have too few."
            )
        if market.rates.swaps_left_out:
            warnings.append(
                f"The €STR swaps stop at {end:g} years: the Euribor swaps more than a "
                "year longer, and the swaptions on them, are left out of the euro "
                "curves and of the fit of the euro rate model."
            )
        if term_structure:
            market = market.with_term_structure(hull_white)
            warnings.extend(market.term_structure.warnings("EUR/USD"))
        return market
    except xva_fx.TwoCurrencyUnavailable as exc:
        raise XvaUnavailable(str(exc)) from exc


def _second_factors(
    specs: List[_Spec],
    rates: _Rates,
    equity: Optional["EquityMarkets"],
    warnings: List[str],
    term_structure: bool = False,
    whole: Optional[List[_Spec]] = None,
    two_curves: bool = False,
    jump: bool = False,
) -> Tuple[
    List[_Spec],
    Optional["EquityMarkets"],
    Optional[xva_fx.TwoCurrencyMarket],
    List[Volatility],
]:
    """What is simulated beside the dollar rate: the trades that can be, the
    shares with their volatilities in the model, and the second currency. Next
    to a second currency, every correlation is that of one sample. `whole`: the
    netting set `specs` was taken from, whose expiries set the periods of a
    share's volatility: the same volatility, whatever was left out since. The
    options on the shares are valued on their smile, but not under a `jump` at
    default, which the library does not compute with one."""
    from .. import xva_equity  # which imports the portfolio modules

    longest = max(
        (
            s.start + s.tenor
            for s in specs
            if s.kind in _FX_KINDS or s.currency != "USD"
        ),
        default=0.0,
    )

    def euros(
        correlations: Optional[xva_fx.Correlations] = None,
    ) -> xva_fx.TwoCurrencyMarket:
        return _two_currency_market(
            rates, term_structure, warnings, correlations, two_curves, longest
        )

    currency = _two_currencies(specs)
    if two_curves and not currency:
        warnings.append(_NO_EUROS)
    if not _has_asset(specs):
        if term_structure and not currency:
            warnings.append(_NO_SPOT)
        return specs, None, euros() if currency else None, []
    if equity is None:
        raise XvaInputError("An equity option needs the market of its share.")
    # A share all of whose trades were left out is not simulated; the
    # correlations stay those of the whole netting set's sample.
    traded = [t for t in equity.tickers if any(s.underlying == t for s in specs)]
    expiries: Optional[Dict[str, List[float]]] = None
    if term_structure:
        expiries = {}
        for s in whole if whole is not None else specs:
            if s.kind in _EQUITY_KINDS:
                expiries.setdefault(s.underlying, []).append(s.tenor)
    if not currency:
        specs, equity, volatilities = _calibrated_shares(
            specs, rates, equity.only(traded), warnings, expiries
        )
        if not jump:
            equity = _on_their_smiles(specs, rates, equity, volatilities, warnings)
        return specs, equity, None, volatilities
    try:
        shares, correlations = xva_equity.beside_currency(equity, rates.as_of)
        kept, shares, volatilities = _calibrated_shares(
            specs, rates, shares.only(traded), warnings, expiries
        )
    except xva_fx.TwoCurrencyUnavailable as exc:
        raise XvaUnavailable(str(exc)) from exc
    except (xva_equity.EquityUnavailable, XvaUnavailable) as exc:
        # The trades in euros do not need the shares.
        warnings.append(
            f"The trades on shares are left out of this netting set, for want of a "
            f"model of their shares next to the euro: {exc}."
        )
        return (
            [s for s in specs if s.kind not in _EQUITY_KINDS],
            None,
            euros(),
            [],
        )
    if not jump:
        shares = _on_their_smiles(kept, rates, shares, volatilities, warnings)
    return kept, shares, euros(correlations), volatilities


def _csa_argument(req: Union[XvaRequest, XvaSensitivitiesRequest]) -> Optional[dict]:
    """The CSA as the library reads it: margin period of risk in years."""
    if req.csa is None:
        return None
    return {
        "threshold_counterparty": req.csa.threshold_counterparty,
        "threshold_bank": req.csa.threshold_bank,
        "minimum_transfer_amount": req.csa.minimum_transfer_amount,
        "margin_period_of_risk": req.csa.margin_period_of_risk_days / _BUSINESS_DAYS,
        "cashflows": req.csa.cashflows,
    }


#: What `volatility_term_structure` does to a netting set in dollars alone.
_NO_SPOT = (
    "volatility_term_structure changes nothing here: this netting set, in dollars "
    "alone, holds neither an exchange rate nor a share."
)


_NO_MARKET_BASIS = (
    "The floating cross-currency swap is struck at the basis that makes it worth zero "
    "in this model, not at the one the market quotes: no freely published price gives "
    "that one, and the forward exchange rate comes from the two discount curves alone."
)
_BASIS_IS_THE_GAP = (
    " With two euro curves it is minus the gap between Euribor and €STR, not a "
    "cross-currency basis."
)

#: What `euro_two_curves` does to a netting set without euros.
_NO_EUROS = (
    "euro_two_curves changes nothing here: this netting set holds no trade in euros "
    "or on the exchange rate."
)


def _term_structure(
    fitted: Optional[spot_volatility.TermStructure],
) -> List[SpotVolatilityPoint]:
    if fitted is None:
        return []
    return [
        SpotVolatilityPoint(
            expiry=p.quote.expiry,
            strike=p.quote.strike,
            market=p.quote.volatility,
            model=p.model,
            spot_volatility=p.spot_volatility,
            lowest=p.lowest,
        )
        for p in fitted.points
    ]


def _check_jump(req: XvaRequest, names: List[str], specs: List[_Spec]) -> None:
    """Refuses a jump at default the simulation cannot make. `names`: the
    second currency or the shares the netting set is simulated with."""
    if not req.jump_at_default:
        return
    if not names:
        raise XvaInputError(
            "A jump at default moves an exchange rate or a share when the "
            "counterparty defaults: this netting set, in dollars alone, holds "
            "neither. For interest rates, use wrong_way_rates."
        )
    if req.wrong_way_risk != 0.0 or req.wrong_way_rates != 0.0:
        raise XvaInputError(
            "jump_at_default is one scenario of wrong-way risk, wrong_way_risk and "
            "wrong_way_rates another: ask for one at a time."
        )
    unknown = sorted(set(req.jump_at_default) - set(names))
    if unknown:
        raise XvaInputError(
            f"jump_at_default names {', '.join(unknown)}, which this netting set is "
            f"not simulated with: it holds {', '.join(names)}."
        )
    if any(s.kind == "american_option" for s in specs):
        raise XvaInputError(
            "A jump at default is not computed with an American option: its exercise "
            "depends on the past of its share, before the jump."
        )
    scripts = [s.description for s in specs if s.kind == "equity_script"]
    if scripts:
        raise XvaInputError(
            f"A jump at default is not computed with {', '.join(scripts)}: the payoff "
            "of a script depends on the past of its share, before the jump."
        )


#: The trades on a share whose payment depends on its past, before a jump.
_READS_PAST = {
    "american_option": "an American option, whose exercise depends on the past of "
    "its share",
    "equity_script": "a script on a share, whose payoff depends on its past",
}


def _jumping(
    req: XvaRequest, specs: List[_Spec], book: Optional[Book], warnings: List[str]
) -> List[_Spec]:
    """The trades a jump at default is computed with. A portfolio's netting set
    leaves the others out and says so; on the xVA page, or when none of the
    trades left is on what jumps, _check_jump refuses them."""
    kept = [s for s in specs if s.kind not in _READS_PAST]
    moved = {s.underlying for s in kept if s.kind in _EQUITY_KINDS}
    if _two_currencies(kept):
        moved.add(xva_fx.FOREIGN)
    if book is None or not moved.intersection(req.jump_at_default):
        return specs
    warnings.extend(
        f"{s.description}: a jump at default is not computed with "
        f"{_READS_PAST[s.kind]}. Left out of this netting set."
        for s in specs
        if s.kind in _READS_PAST
    )
    return kept


_GRID_EXERCISE = (
    "An option exercisable on any day is exercised here on the dates of the "
    "simulation: every week for a month, every month to two years, every quarter "
    "beyond. It is worth a little less than its price on the Pricing page, and its "
    "exposure ends a little later."
)


#: One run that may take most of the container's memory at a time: an adjoint
#: pass over shares or through regressions, and the valuations of _is_large.
#: Three of them, one per computing slot (compute_slots.py), would not fit
#: together.
_LARGE_RUN = threading.Lock()
#: Trades next to a second factor, times paths, above which a valuation waits
#: its turn.
_LARGE_BOOK = 100_000
#: The most paths with an option that keeps several more numbers per path and
#: date (_is_detailed): 0.8 GB at 20,000 (WP 23, §14.28).
_MAX_PATHS_DETAILED = 20_000


def _is_detailed(req: XvaRequest) -> bool:
    """Whether the run keeps more per path than the plain figures need."""
    return (
        req.wrong_way_everywhere
        or req.funding_detail
        or req.capital.leverage_ratio is not None
    )


def _is_large(
    req: XvaRequest,
    specs: List[_Spec],
    second: Optional[dict],
    real_world: bool = False,
) -> bool:
    """`real_world`: a second cube beside it, for risk measures under initial margin."""
    if _is_detailed(req):
        return True
    if req.wrong_way_rates != 0.0:  # never reduced on a card: the whole cube
        return True
    return second is not None and (
        any(s.kind in _READS_PAST for s in specs)
        or len(specs) * req.paths * (2 if real_world else 1) > _LARGE_BOOK
    )


@contextmanager
def _in_turn(large: bool) -> Iterator[None]:
    """Waits for the other large runs, no longer than for a computing slot: it
    holds one meanwhile, which other pages need."""
    until = time.monotonic() + compute_slots.SLOT_WAIT_S
    while large and not _LARGE_RUN.acquire(timeout=0.2):
        cancellation.check()
        if time.monotonic() > until:
            raise compute_slots.Busy(
                "The server is busy with another large xVA computation. Retry in a "
                "minute, or ask for fewer paths."
            )
    try:
        cancellation.check()  # given up while it waited
        yield
    finally:
        if large:
            _LARGE_RUN.release()


_OWN_ALONE = (
    "own_wrong_way_risk is read by the adjustments under wrong-way risk alone: ask "
    "for wrong_way_everywhere."
)


def _check_wrong_way_everywhere(req: XvaRequest) -> None:
    """Refuses what the adjustments under wrong-way risk are not computed with."""
    if _is_detailed(req) and req.paths > _MAX_PATHS_DETAILED:
        raise XvaInputError(
            "wrong_way_everywhere, funding_detail and leverage_ratio keep more numbers "
            f"per path than the other figures: ask for {_MAX_PATHS_DETAILED:,} paths at most."
        )
    if req.own_wrong_way_risk != 0.0:
        if not req.wrong_way_everywhere:
            raise XvaInputError(_OWN_ALONE)
        if req.jump_at_default:
            raise XvaInputError(
                "jump_at_default and own_wrong_way_risk are two scenarios: ask for "
                "one at a time."
            )
    if req.wrong_way_everywhere and req.capital.stressed is not None:
        raise XvaInputError(
            "The adjustments under wrong-way risk are not computed with a stressed "
            "calibration of the exposure model: leave one of the two out."
        )


#: What the engine says of a trade it cannot fit: its place in the netting set.
_UNFITTED = re.compile(r"trade (\d+): (.+)", re.DOTALL)


def _parties(
    req: Union[XvaRequest, XvaSensitivitiesRequest],
    rates: _Rates,
    warnings: List[str],
    today: Optional[date],
) -> Tuple[CreditInput, CreditInput]:
    """The credit curves of the counterparty and of the bank."""
    given = (req.recovery, rates, warnings, today)
    return (
        _party(req.counterparty_rating, req.counterparty_issuer, *given),
        _party(req.own_rating, req.own_issuer, *given),
    )


def compute(
    req: XvaRequest,
    today: Optional[date] = None,
    book: Optional[Book] = None,
    credit_curves: Optional[Tuple[CreditInput, CreditInput]] = None,
) -> XvaResponse:
    """`credit_curves`: those of the counterparty and of the bank when they are
    not to be read from the store (the replay of a run on CDS)."""
    started = time.perf_counter()
    warnings: List[str] = []
    _check_wrong_way_everywhere(req)
    rates, label, lesson, specs, equity = _dated_netting_set(req, book, today, warnings)
    if req.scripts and _two_currencies(specs):
        raise XvaInputError(
            "A scripted trade is valued by regression, which the two-currency "
            "simulation does not do: add scripts to a portfolio in dollars."
        )
    whole = specs + _script_specs(req, rates)
    specs = _jumping(req, whole, book, warnings)
    if not specs:
        raise XvaInputError(
            "This netting set holds no trade the exposure engine can simulate."
            + "".join(f" {w}" for w in warnings)
            if book is not None
            else "The portfolio `custom` is made of the scripts of the request: give "
            "at least one."
        )
    counterparty, own = credit_curves or _parties(req, rates, warnings, today)
    historical: Optional[HistoricalDynamics] = None
    currencies: Optional[HistoricalCurrencies] = None
    risk_unavailable: Optional[str] = None
    if req.device == "gpu" and (_has_asset(specs) or _two_currencies(specs)):
        raise XvaInputError(
            "The simulation of a share with the interest rate runs on the CPU: "
            "ask for `auto` or `cpu`."
            if _has_asset(specs)
            else "The two-currency simulation runs on the CPU: ask for `auto` or `cpu`."
        )
    specs, equity, foreign, volatilities = _second_factors(
        specs,
        rates,
        equity,
        warnings,
        req.volatility_term_structure,
        whole,
        req.euro_two_curves,
        jump=bool(req.jump_at_default),
    )
    second: Optional[dict] = None  # what is simulated beside the dollar rate
    if equity is not None:
        trades, second = _asset_trades(specs, rates, equity, volatilities, foreign)
        risk_unavailable = (
            "The real-world measure is estimated here for interest rates and the "
            "exchange rate. With a share it would take its expected return as well, "
            "which no data pins down: the profiles are those of the pricing measure."
        )
    elif foreign is not None:
        trades, second = _two_currency_trades(specs, rates, foreign), foreign.argument()
        try:
            currencies = _historical_currencies(req, rates.as_of)
        except xva_fx.TwoCurrencyUnavailable as exc:
            # The prices do not need the history: they are given without the
            # risk measures, and the response says why.
            risk_unavailable = (
                "The real-world measure of two rates and their exchange rate could "
                f"not be estimated: {exc}. The profiles are those of the pricing "
                "measure."
            )
    else:
        historical = _historical(req)
        trades = _trades(specs, rates)

    _check_jump(
        req,
        ([xva_fx.FOREIGN] if foreign is not None else [])
        + (equity.tickers if equity is not None else []),
        specs,
    )
    csa = _csa_argument(req)
    lgd = 1.0 - req.recovery
    horizon = [max(s.start + s.tenor for s in specs)]
    margin = None
    margin_model, margin_reason = "regression", ""
    if req.csa is not None and req.csa.initial_margin:
        margin_model, margin_reason = _margin_model(req, specs)
        margin = {
            "confidence": 0.99,
            "im_today": req.csa.initial_margin_today,
            # Segregated margin is funded at the bank's borrowing spread.
            "spread": req.borrowing_spread,
            "model": margin_model,
            "simm_version": req.simm_version,
            "simm_rates": req.simm_rates,
        }
    default_rate = (
        _default_rate(req.counterparty_rating) if req.capital.pd is None else None
    )
    capital_method, capital_reason = _capital_method(req, specs)
    stress = _stressed_calibration(req, specs, capital_method, rates)
    capital = _capital_inputs(
        req,
        counterparty,
        default_rate,
        capital_method,
        (rates.mean_reversion, stress[0]) if stress is not None else None,
    )
    cancellation.check()  # after the market reads and calibrations (#358)
    try:
        with _in_turn(
            _is_large(
                req,
                specs,
                second,
                # Without initial margin the second cube replaces the first.
                currencies is not None and margin is not None,
            )
        ):
            result = qm.xva_netting_set(
                rates.times,
                rates.dfs,
                (rates.mean_reversion, rates.sigma),
                trades,
                _hazard_curve(counterparty, horizon),
                _hazard_curve(own, horizon),
                lgd,
                lgd,
                csa,
                req.borrowing_spread,
                req.lending_spread,
                (
                    (
                        historical.mean_reversion,
                        historical.long_run_rate,
                        historical.sigma,
                    )
                    if historical is not None
                    else None
                ),
                req.paths,
                req.seed,
                req.pfe_confidence,
                initial_margin=margin,
                collateral_spread=req.csa.collateral_rate_spread if req.csa else 0.0,
                capital=capital,
                # Per unit of currency in the library; per reference notional here.
                wrong_way_b=req.wrong_way_risk / NOTIONAL,
                # Per unit of rate in the library; per percentage point here.
                wrong_way_rates=100.0 * req.wrong_way_rates,
                rate_level_tenor=RATE_LEVEL_TENOR,
                device=req.device,
                foreign=second,
                jump_at_default=req.jump_at_default,
                wrong_way_everywhere=req.wrong_way_everywhere,
                own_wrong_way_b=req.own_wrong_way_risk / NOTIONAL,
                funding_detail=req.funding_detail,
                historical_currencies=(
                    _currencies_argument(currencies) if currencies is not None else None
                ),
            )
    except RuntimeError as exc:
        unfitted = _UNFITTED.match(str(exc))
        if unfitted is None:
            raise
        name = specs[int(unfitted[1])].description
        if "memory limit" in unfitted[2]:
            raise XvaInputError(
                f"{name} is valued by a regression on more paths than the memory of "
                "one computation holds: ask for fewer paths."
            ) from exc
        raise XvaInputError(f"{name}: {unfitted[2]}.") from exc
    if equity is not None:
        warnings.extend(_equity_warnings(equity, specs, bool(req.jump_at_default)))
        if any(s.kind == "american_option" and s.exercise_times is None for s in specs):
            warnings.append(_GRID_EXERCISE)

    stressed = _stressed_out(result, rates, *stress) if stress is not None else None
    if stressed is not None:
        warnings.extend(_stressed_warnings(stressed))

    if foreign is not None:
        warnings.append(
            "The three correlations — between dollar and euro rates, and of each "
            "with the exchange rate — are historical estimates on weekly changes: "
            "no freely published price implies them."
        )
        if any(s.kind == "cross_currency_basis_swap" for s in specs):
            warnings.append(
                _NO_MARKET_BASIS + (_BASIS_IS_THE_GAP if req.euro_two_curves else "")
            )
        longest = max(s.start + s.tenor for s in specs)
        if longest > foreign.calibration_expiry + 1e-9:
            warnings.append(
                f"The volatility of the exchange rate is calibrated on options of "
                f"{foreign.calibration_expiry:g} year(s), the longest expiry traded "
                f"in number; these trades run to {longest:g} years, where it is an "
                "extrapolation."
            )
    warnings.append(_credit_warning(counterparty, own) + ".")
    if (
        historical is not None
        and historical.estimated_mean_reversion is not None
        and not {
            "mean_reversion",
            "long_run_rate",
        }
        <= set(historical.overridden)
    ):
        warnings.append(
            "The long-run rate and the mean reversion of the historical measure are "
            "estimates that change with the window; the risk measures depend on them."
        )
    if currencies is not None and result["risk"] is not None:
        warnings.append(_real_world_warning(currencies, rates.as_of))
    if foreign is None:
        unread = [
            name
            for name, value in req.historical.model_dump().items()
            if value is not None and name.startswith(("foreign_", "fx_"))
        ]
        if unread:
            warnings.append(
                f"{', '.join(unread)}: read for a netting set in two currencies only, "
                "which this one is not."
            )
    rows = []
    for spec, trade, value, value_error, c in zip(
        specs,
        trades,
        result["trade_values_today"],
        result["trade_values_today_error"],
        result["contributions"],
    ):
        rows.append(
            XvaTrade(
                description=spec.description,
                kind=spec.kind,
                currency="EUR" if spec.kind in _FX_KINDS else spec.currency,
                # (an equity option: `payer` says call or put)
                quantity=spec.quantity,
                underlying=spec.underlying,
                exercise_times=(
                    None if spec.exercise_times is None else list(spec.exercise_times)
                ),
                # A script of the request has only its text; the swap this
                # module writes as a script keeps the terms it was written from.
                payer=None if spec.script is not None else spec.payer,
                notional=None if spec.script is not None else spec.notional,
                fixed_rate=(
                    None
                    if spec.kind == "cashflow"
                    else trade.get(
                        "fixed_rate", trade.get("strike", trade.get("domestic_rate"))
                    )
                ),
                foreign_rate=trade.get("foreign_rate"),
                foreign_spread=trade.get("foreign_spread"),
                resets=trade.get("resets"),
                start=None if spec.script is not None else spec.start,
                tenor=None if spec.script is not None else spec.tenor,
                script=trade.get("script"),
                fixings=(
                    {d: closes[0] for d, closes in spec.fixings.items()}
                    if spec.fixings
                    else None
                ),
                maturity=spec.start + spec.tenor,
                value_today=value,
                value_today_error=value_error or None,
                standalone_cva=c["standalone_cva"],
                incremental_cva=c["incremental_cva"],
                marginal_cva=c["marginal_cva"],
                standalone_cva_error=c["standalone_cva_error"],
                incremental_cva_error=c["incremental_cva_error"],
                marginal_cva_error=c["marginal_cva_error"],
            )
        )
    open_set = result["uncollateralised"]
    return XvaResponse(
        portfolio=req.portfolio,
        portfolio_label=label,
        lesson=lesson,
        value_today=sum(result["trade_values_today"]),
        # |sd(X + Y)| <= sd(X) + sd(Y) whatever their correlation.
        value_today_error=sum(result["trade_values_today_error"]) or None,
        trades=rows,
        exposure=_pricing_exposure(result["exposure"]),
        exposure_uncollateralised=(
            _pricing_exposure(open_set["exposure"]) if open_set else None
        ),
        risk=(
            ExposureProfileOut(**_profile(result["risk"])) if result["risk"] else None
        ),
        risk_unavailable=risk_unavailable
        or (
            "The real-world measure could not be computed: "
            f"{result['risk_note']}. The profiles are those of the pricing measure."
            if result["risk_note"]
            else None
        ),
        adjustments=_adjustments(result),
        adjustments_uncollateralised=_adjustments(open_set) if open_set else None,
        jump_at_default=(
            JumpAtDefaultOut(
                jumps=req.jump_at_default,
                explanation=jump_explanation(req.jump_at_default),
                exposure=_pricing_exposure(result["exposure_at_default"]),
                exposure_uncollateralised=(
                    _pricing_exposure(open_set["exposure_at_default"])
                    if open_set
                    else None
                ),
            )
            if req.jump_at_default
            else None
        ),
        initial_margin=(
            InitialMarginOut(
                today=result["initial_margin"]["today"],
                times=result["exposure"]["times"],
                expected=result["initial_margin"]["expected"],
                expected_error=result["initial_margin"]["expected_error"],
                posted_today=result["initial_margin"]["posted_today"],
                expected_posted=result["initial_margin"]["expected_posted"],
                expected_posted_error=result["initial_margin"]["expected_posted_error"],
                requested=req.csa.initial_margin_model,
                model=margin_model,
                reason=margin_reason,
                simm_today=result["simm_today"],
            )
            if result["initial_margin"]
            else None
        ),
        # SA-CCR is margined when the counterparty posts variation margin.
        capital=_capital(
            result,
            capital,
            default_rate,
            margined=req.csa is not None,
            method_reason=capital_reason,
            stressed=stressed,
        ),
        capital_uncollateralised=(
            _capital(
                open_set,
                capital,
                default_rate,
                margined=False,
                method_reason=capital_reason,
                stressed=(
                    _stressed_out(open_set, rates, *stress)
                    if stress is not None
                    else None
                ),
            )
            if open_set
            else None
        ),
        market=XvaMarket(
            currency="USD",
            curve_as_of=rates.as_of,
            curve_label=rates.label,
            hull_white=HullWhiteInput(
                mean_reversion=rates.mean_reversion,
                sigma=rates.sigma,
                rmse_bp=rates.rmse_bp,
                vol_points=rates.vol_points,
                swaption_trades=rates.swaption_trades,
            ),
            counterparty=counterparty,
            own=own,
            recovery=req.recovery,
            historical=historical,
            historical_currencies=currencies,
            default_rate=default_rate,
            foreign=_foreign_market(foreign) if foreign is not None else None,
            equities=(
                _equity_markets(equity, volatilities) if equity is not None else []
            ),
            equity_correlations=(
                [
                    EquityCorrelation(
                        first=pair.first,
                        second=pair.second,
                        estimate=_correlation_estimate(pair.estimate),
                    )
                    for pair in equity.correlations
                ]
                if equity is not None
                else []
            ),
        ),
        paths=req.paths,
        pilot_paths=result["pilot_paths"],
        seed=req.seed,
        device=result["device"],
        gpus=result["gpus"],
        device_reason=_device_reason(req.device, result),
        evaluation=result["evaluation"],
        evaluation_reason=_evaluation_reason(result),
        compute_ms=(time.perf_counter() - started) * 1000.0,
        warnings=warnings,
        methodology=methodology(
            req.simm_version,
            simm_rates=req.simm_rates,
            two_currencies=foreign is not None,
            equity=equity is not None,
            jump=bool(req.jump_at_default),
            two_curves=foreign is not None and req.euro_two_curves,
            floating_swap=any(s.kind == "cross_currency_basis_swap" for s in specs),
            term_structure=req.volatility_term_structure
            and (foreign is not None or equity is not None),
            issuers=bool(counterparty.issuer or own.issuer),
            rates_hazard=req.wrong_way_rates != 0.0,
            real_world_currencies=currencies is not None and result["risk"] is not None,
        ),
    )


#: Older than this, the history no longer ends where the prices are read.
_HISTORY_STALE_DAYS = 35


def _real_world_warning(h: HistoricalCurrencies, as_of: date) -> str:
    """What the risk measures of two currencies rest on that the data do not say."""
    walks = [
        r.currency
        for r in (h.domestic, h.foreign)
        if r.estimated_mean_reversion is None
    ]
    text = (
        "The real-world measure of the two rates and the exchange rate is estimated "
        f"on {h.observations} weeks from {h.since.isoformat()} to "
        f"{h.until.isoformat()}. Volatilities and correlations are well determined; "
        "long-run rates and mean reversions are not, and the risk measures depend "
        "on them."
    )
    if (as_of - h.until).days > _HISTORY_STALE_DAYS:
        text += (
            f" That history stops {(as_of - h.until).days} days before the curves: a "
            "series is no longer fed."
        )
    if walks:
        text += (
            f" The history of the {' and '.join(walks)} rate shows no mean "
            "reversion larger than its own error: unless set, it moves around "
            "today's level."
        )
    if "fx_drift" not in h.overridden:
        text += (
            " The exchange rate is expected to stay where it is: its past drift, "
            f"{100.0 * h.estimated_fx_drift:.1f} % a year, is known to "
            f"± {100.0 * h.fx_drift_std_error:.1f} % only and is not used."
        )
    return text


def _without_smile(share: "AssetMarket", specs: List[_Spec]) -> List[_Spec]:
    """The options on this share valued at the volatility it is simulated with,
    whatever their strike."""
    return [
        s
        for s in specs
        if s.underlying == share.ticker
        and s.kind in option_smiles.KINDS
        and option_smiles.at(share.option_smiles, s.tenor) is None
    ]


def _equity_warnings(
    equity: "EquityMarkets", specs: List[_Spec], jump: bool = False
) -> List[str]:
    """What the simulation of the shares rests on that no price gives."""
    alone = len(equity.shares) == 1
    said = [
        (
            f"The correlation of {equity.tickers[0]} with the interest rate is a "
            "historical estimate on weekly changes: no freely published price "
            "implies it."
            if alone
            else f"The correlations of {', '.join(equity.tickers)} with the interest "
            "rate and with each other are historical estimates on weekly changes: no "
            "freely published price implies them."
        )
    ]
    if equity.with_currency:
        said.append(
            f"{'Its' if alone else 'Their'} correlations with the euro rate and with "
            "the exchange rate are estimated in the same way. Every correlation of "
            f"this netting set rests on the same {equity.with_currency[0].fx.weeks} "
            "weeks, those all the series have: they may differ slightly from those "
            "of a netting set with the euro alone, or with the "
            f"{'share' if alone else 'shares'} alone."
        )
    for share in equity.shares:
        if share.volatility_proxied:
            said.append(
                f"No option chain is stored for {share.ticker}: its volatility is "
                "its realised volatility over 63 business days, a proxy."
            )
        if share.dividend_as_of is None:
            said.append(
                f"No dividend yield is stored for {share.ticker}: it is taken as zero."
            )
        if share.term_structure is not None:
            said.append(
                f"{'The share' if alone else share.ticker} has one volatility per "
                "period in the model, fitted to its smile at "
                f"{len(share.term_structure.fitted)} expiries, each as far from the "
                f"forward as the option struck at {share.calibration_strike:g}."
            )
        elif len(_without_smile(share, specs)) > 1:
            # Named when options of another expiry are on their smile.
            which = (
                ", ".join(s.description for s in _without_smile(share, specs))
                + ": valued"
                if share.option_smiles
                else "the other options are valued"
            )
            said.append(
                f"{'The share' if alone else share.ticker} has one volatility in the "
                "model, calibrated on the option "
                f"struck at {share.calibration_strike:g} expiring in "
                f"{share.calibration_expiry:.2f} years. {which[0].upper()}{which[1:]} "
                "at it, without the smile."
            )
        if jump and share.smile is not None and _without_smile(share, specs):
            said.append(
                "A jump at default is computed with the volatility of the simulation "
                f"for every option on {share.ticker}, not with its smile: the values "
                "and the exposures, those without the jump included, can differ from "
                "those of the same netting set asked for without a jump, and from its "
                "sensitivities."
            )
    flat = [s for share in equity.shares for s in _without_smile(share, specs)]
    beyond = [
        s.description
        for s in specs
        if s.kind == "equity_script" or (s.kind == "equity_digital" and s in flat)
    ]
    if beyond:
        said.append(
            f"{', '.join(beyond)}: valued with one volatility for the whole life of the "
            "share, where a digital, a barrier or a forward start also depends on the "
            "smile and on how it moves. The value here is not the position's mark on the "
            "Portfolio page."
        )
    scripted = {s.underlying for s in specs if s.kind == "equity_script"}
    both = [
        share.ticker
        for share in equity.shares
        if share.option_smiles and share.ticker in scripted
    ]
    if both:
        said.append(
            f"The options on {', '.join(both)} are valued on the smile and the scripts "
            "are not: an option that hedges a script leaves a residual here that the "
            "market does not."
        )
    if any(share.option_smiles for share in equity.shares):
        said.append(
            "The options valued on a smile take the forward of the xVA's own rate "
            "curve and of one dividend yield. The Portfolio page "
            "takes the forward of the option chain when there is one: its marks can "
            "differ from the values here."
        )
    return said


def _correlation_estimate(e: xva_fx.Estimate) -> CorrelationEstimate:
    return CorrelationEstimate(value=e.value, low=e.low, high=e.high, weeks=e.weeks)


def _equity_markets(
    equity: "EquityMarkets", volatilities: List[Volatility]
) -> List[EquityMarket]:
    """The shares for the response, with their volatilities in the model."""
    with_currency = {c.ticker: c for c in equity.with_currency}
    return [
        EquityMarket(
            ticker=share.ticker,
            spot=share.spot,
            spot_as_of=share.spot_as_of,
            dividend_yield=share.dividend_yield,
            dividend_as_of=share.dividend_as_of,
            market_volatility=share.market_volatility,
            volatility_source=share.volatility_source,
            volatility_proxied=share.volatility_proxied,
            calibration_strike=share.calibration_strike,
            calibration_expiry=share.calibration_expiry,
            spot_volatility=(
                share.term_structure.average(share.calibration_expiry)
                if share.term_structure is not None
                else volatility
            ),
            volatility_term_structure=_term_structure(share.term_structure),
            option_smiles=[
                OptionSmileOut(
                    expiry=m.expiry,
                    strikes=[k for k, _, _ in m.quotes],
                    volatilities=[v for _, v, _ in m.quotes],
                    low=m.low,
                    high=m.high,
                    cut_low=m.cut_low,
                    cut_high=m.cut_high,
                )
                for m in share.option_smiles
            ],
            correlation=_correlation_estimate(share.correlation),
            correlation_series=[xva_fx.USD_RATE_SERIES, f"{share.ticker} closes"],
            correlation_start=share.correlation_start,
            correlation_end=share.correlation_end,
            correlation_foreign_rate=(
                _correlation_estimate(with_currency[share.ticker].foreign_rate)
                if with_currency
                else None
            ),
            correlation_fx=(
                _correlation_estimate(with_currency[share.ticker].fx)
                if with_currency
                else None
            ),
        )
        for share, volatility in zip(equity.shares, volatilities, strict=True)
    ]


def _foreign_market(m: xva_fx.TwoCurrencyMarket) -> ForeignMarket:
    return ForeignMarket(
        currency=xva_fx.FOREIGN,
        curve_as_of=m.rates.as_of,
        curve_label=m.rates.label,
        discount_curve_label=m.rates.discount_label,
        hull_white=HullWhiteInput(
            mean_reversion=m.rates.mean_reversion,
            sigma=m.rates.sigma,
            rmse_bp=m.rates.rmse_bp,
            vol_points=m.rates.vol_points,
            swaption_trades=m.rates.swaption_trades,
        ),
        spot=m.spot,
        spot_as_of=m.spot_as_of,
        spot_volatility=m.spot_volatility,
        calibration_expiry=m.calibration_expiry,
        fx_volatilities=[
            FxVolatilityPoint(
                expiry=v.expiry,
                market=v.market,
                low=v.low,
                high=v.high,
                straddles=v.straddles,
                model=v.model,
            )
            for v in m.fx_volatilities
        ],
        volatility_term_structure=_term_structure(m.term_structure),
        fx_window_start=m.fx_window_start,
        correlation_rates=_correlation_estimate(m.domestic_foreign),
        correlation_domestic_fx=_correlation_estimate(m.domestic_fx),
        correlation_foreign_fx=_correlation_estimate(m.foreign_fx),
        correlation_start=m.correlation_start,
        correlation_end=m.correlation_end,
        correlation_series=[
            xva_fx.USD_RATE_SERIES,
            xva_fx.EUR_RATE_SERIES,
            "ECB EUR/USD reference rate",
        ],
    )


def _device_reason(requested: str, result: dict) -> str:
    """Why the paths ran where they did, for the reader of the response."""
    if result["device"] == "gpu":
        cards = result["gpus"]
        return (
            "Every trade has a closed form or a value tabulated beforehand: the "
            f"paths were valued on {cards} GPU{'s' if cards > 1 else ''}, with the scenarios the CPU "
            "would have drawn."
        )
    if requested == "cpu":
        return "The CPU was requested."
    return f"On the CPU: {result['device_note']}."


def _evaluation_reason(result: dict) -> str:
    """Which route read the figures off the paths, and why."""
    if result["evaluation"] == "reduction":
        return (
            "Every figure was reduced on the GPU that drew the paths, without "
            "bringing them back."
        )
    return (
        "The figures were read on the CPU from the value of every trade on every "
        f"path: {result['evaluation_note']}."
    )


#: The tenors at which SA-CVA asks for the sensitivity to the counterparty's
#: credit spread (Basel framework, MAR50.65).
_SPREAD_TENORS = (0.5, 1.0, 3.0, 5.0, 10.0)


#: The most shares whose sensitivities are computed. The adjoint pass records
#: the model of every share at every date, in each thread: with options of ten
#: years and a CSA, 20 shares take about 0.4 GB a thread, and the production
#: container has 2 GB (measured on 2026-12-27, WP 23 §14.19).
_MAX_SHARES_DIFFERENTIATED = 20
#: The same next to a second currency, whose trades come on top: with 10 shares
#: the process grows by 0.8 GB, 1.2 GB with options of six to ten years; with 20
#: by 1.6 and 2.5 GB (measured on 2026-12-28, WP 23, "A second currency and
#: shares in one netting set").
_MAX_SHARES_BESIDE_CURRENCY = 10
#: The exchange rate, as the library names it next to shares.
_PAIR = f"{xva_fx.FOREIGN}/{xva_fx.DOMESTIC}"


#: The kinds whose value on a path is a formula, and those valued by a
#: regression that is differentiated (WP 23 §20, X8-A1). A script is not.
_FORMULA = frozenset(
    {
        "swap",
        "swaption",
        "fx_forward",
        "cross_currency_swap",
        "cross_currency_basis_swap",
        "equity_option",
        "cashflow",
    }
)
_REGRESSION_DIFFERENTIATED = frozenset({"bermudan", "american_option"})


def _reason(s: _Spec) -> str:
    """The entry of _NOT_DIFFERENTIATED that says why a trade is left out."""
    return "resetting_swap" if s.resets else s.kind


def _differentiated(
    specs: List[_Spec], book: Optional[Book], warnings: List[str]
) -> List[_Spec]:
    """The trades the sensitivities cover. A portfolio's netting set leaves the
    others out and says so; with nothing left, or on the xVA page, it is a
    refusal."""
    covered = _FORMULA | _REGRESSION_DIFFERENTIATED
    kept = [s for s in specs if s.kind in covered and not s.resets]
    left_out = [s for s in specs if s not in kept]
    if not kept or (left_out and book is None):
        raise XvaInputError(
            "The sensitivities are computed for swaps, European and Bermudan "
            "swaptions, FX forwards, cross-currency swaps and European and "
            "American equity options. "
            + (
                "This portfolio is made of scripts, valued by a regression of "
                "their cash flows, which is not differentiated."
                if book is None and not any(s.resets for s in left_out)
                else (
                    "This netting set holds "
                    + (
                        " and ".join(
                            _NOT_DIFFERENTIATED[why].removesuffix(
                                " is not differentiated here"
                            )
                            for why in dict.fromkeys(map(_reason, left_out))
                        )
                        or "no such trade"
                    )
                    + "."
                )
            )
        )
    for s in left_out:
        warnings.append(
            f"{s.description}: {_NOT_DIFFERENTIATED[_reason(s)]}. Left out of these "
            "sensitivities and of the SA-CVA, though it is in the valuation."
        )
    return kept


def _scenario_everywhere(req: XvaSensitivitiesRequest) -> bool:
    """Whether every adjustment is under a wrong-way scenario: asked for, on a
    parameter that is not zero."""
    return req.wrong_way_everywhere and (
        req.wrong_way_risk != 0.0 or req.own_wrong_way_risk != 0.0
    )


def _margin_differentiated(
    req: XvaSensitivitiesRequest, whole: List[_Spec]
) -> Optional[dict]:
    """The initial margin of the run, or None. The sensitivities are those of
    the margin the valuation shows, which is chosen on the `whole` netting set,
    trades left out of the sensitivities included: where it is SIMM on every
    path, which is not differentiated, the regression has to be asked for by
    name."""
    if req.csa is None or not req.csa.initial_margin:
        return None
    model, _ = _margin_model(req, whole)
    if model != "regression":
        raise XvaInputError(
            "The initial margin of this netting set is ISDA SIMM on every path, "
            "which is not differentiated. Choose the regression model in the margin "
            "agreement (initial_margin_model `regression`): the adjustments are then "
            "those of that margin."
        )
    return {
        "confidence": 0.99,
        "im_today": req.csa.initial_margin_today,
        "spread": req.borrowing_spread,
        "model": model,
    }


def _capital_differentiated(
    req: XvaSensitivitiesRequest,
    whole: List[_Spec],
    specs: List[_Spec],
    warnings: List[str],
) -> Optional[str]:
    """How the exposure at default of the KVA is measured, or None when no
    capital is asked for. The method is the valuation's, chosen on the `whole`
    netting set; `specs` are the trades differentiated. Where the library does
    not differentiate it, a method asked for by name is refused, and `auto`
    leaves the KVA out and says so in `warnings`."""

    def not_covered(why: str, instead: str) -> None:
        if req.capital.method != "auto":
            raise XvaInputError(f"{why} {instead}")
        warnings.append(f"The KVA is left out of these sensitivities. {why}")

    if req.capital is None:
        return None
    method, _ = _capital_method(req, whole)
    if req.capital.stressed is not None or req.capital.future_ead == "path_by_path":
        raise XvaInputError(
            "The sensitivities of the KVA are computed neither with a stressed "
            "calibration nor with an exposure at default path by path."
        )
    if req.capital.leverage_ratio is not None:
        raise XvaInputError(
            "The leverage ratio has no sensitivities: ask for it with the valuation, "
            "and leave leverage_ratio out here."
        )
    if method == "internal_model" and _scenario_everywhere(req):
        not_covered(
            "The KVA of the internal models method is not differentiated with every "
            "adjustment under wrong-way risk.",
            "Leave wrong_way_everywhere out, or use sa_ccr if the netting set holds "
            "no script.",
        )
        return None
    beside = _has_asset(specs) or _two_currencies(specs)
    options = {"bermudan"} | (
        {"swaption", "equity_option", "american_option"} if beside else set()
    )
    if method == "sa_ccr" and any(s.kind in options for s in specs):
        not_covered(
            "The standardised approach (SA-CCR) moves with the price under each "
            "option, which is differentiated for European swaptions in a netting set "
            "in dollars alone.",
            "For the KVA of this one, ask for the method `internal_model`.",
        )
        return None
    return method


def _margin_capital_warnings(
    req: XvaSensitivitiesRequest, margin: bool, specs: List[_Spec]
) -> List[str]:
    """What the figures under an initial margin or wrong-way risk are worth,
    with the measures of WP 23 (« #154 X8-A6 »)."""
    said = []
    if margin:
        said.append(
            "Initial margin: the regression of the margin is smoothed where its fitted "
            "variance nears zero, so the adjustments differ slightly from the "
            "valuation's, by up to about 3 % on 8,192 paths in our tests, more with "
            "fewer. The errors of the CVA's and the DVA's sensitivities to the "
            "volatilities come out too large, 1.4 to 6.5 times at 8,192 paths, more with fewer; so do those of "
            "every sensitivity to the exchange rate on a netting set of a few trades."
        )
        if any(s.kind == "american_option" for s in specs):
            said.append(
                "Initial margin with an American option: where the option makes up most "
                "of the netting set and is in the money, the DVA differed from the "
                "valuation's by up to 11 % and the MVA by up to 24 % in our tests, "
                "2,000 to 20,000 paths, on small amounts."
            )
        if req.csa.initial_margin_today is not None:
            said.append(
                "The initial margin given for today is held fixed: its own move with "
                "the market is not in the sensitivities."
            )
    if any(s.kind == "swaption" for s in specs) and (
        req.wrong_way_risk != 0.0 or req.own_wrong_way_risk != 0.0
    ):
        said.append(
            "Wrong-way risk with a European swaption: its exercise is smoothed here, "
            "and the CVA of a sold swaption differed from the valuation's by up to "
            "3.3 % in our tests."
        )
    if _scenario_everywhere(req):
        said.append(
            "Every adjustment is under the wrong-way scenario, the unilateral CVA "
            "included: so is the SA-CVA capital computed from it."
            if req.wrong_way_risk != 0.0
            else "Every adjustment that reads the bank's own default is under its "
            "wrong-way scenario; the unilateral CVA and the SA-CVA capital are not."
        )
    elif req.wrong_way_risk != 0.0:
        said.append(
            "The CVA and the DVA are under the wrong-way scenario; the other "
            "adjustments and the SA-CVA capital are without it."
        )
    return said


def _regression_warnings(specs: List[_Spec]) -> List[str]:
    """How the sensitivities of trades valued by regression are approximated,
    with the biases measured in WP 23 (X8-A1)."""
    kinds = {s.kind for s in specs} & _REGRESSION_DIFFERENTIATED
    if not kinds:
        return []
    said = [
        "Trades with early exercise are valued by regression here, and the regression "
        "is differentiated with the exercise dates of its own paths held: exact "
        "only as far as the exercise rule is the best one. The errors shown are "
        "those of the scenarios; they leave out the noise of the regression, and "
        "the true error was up to 1.7 times larger on some quotes in our tests."
    ]
    if "bermudan" in kinds:
        said.append(
            "Bermudan swaptions: the valuation reads them off a lattice instead, so "
            "the adjustments shown here differ slightly from its own. Without a "
            "CSA, against an exact lattice, the sensitivities of the "
            "CVA were within 2 %, and those of a bought option's DVA, a fortieth of "
            "its CVA, within about 12 %."
        )
    if "american_option" in kinds:
        said.append(
            "American options: against an exact calculation, the sensitivities of "
            "the CVA to the share's volatility, the rate and the dividend yield were "
            "within about 2 %. The one to the share's price is a difference of two "
            "large terms, and was up to 12 % off."
        )
        if any(s.kind == "american_option" and s.exercise_times is None for s in specs):
            said.append(_GRID_EXERCISE)
    return said


def _parallel_vols(currency: str, mean_reversion: float) -> str:
    """What the volatility rows are worth when the fit stopped at a bound of the
    mean reversion: sigma alone follows the quotes (issue #815)."""
    return (
        f"The {currency} mean reversion ({mean_reversion:.2%}) is at the limit of "
        "the range the fit allows, so only the model's volatility follows the "
        f"{currency} swaption quotes. Their sensitivities then all show the same "
        "move, that of the whole volatility level, split between the rows: their "
        "sum can be read, as the effect of a parallel move, not which expiry or "
        "tenor carries the risk."
    )


def compute_sensitivities(
    req: XvaSensitivitiesRequest,
    today: Optional[date] = None,
    book: Optional[Book] = None,
) -> XvaSensitivitiesResponse:
    """CVA, DVA and FVA of the netting set differentiated to every quote the
    market gives, by adjoint differentiation, and the SA-CVA capital from
    those sensitivities. `book`: the trades of a portfolio's netting set, at
    the rates of their contracts (portfolio_xva.py)."""
    started = time.perf_counter()
    warnings: List[str] = []
    rates, label, _, whole, equity = _dated_netting_set(req, book, today, warnings)
    specs = _differentiated(whole, book, warnings)
    if req.euro_two_curves and _two_currencies(specs):
        raise XvaInputError(
            "The sensitivities are computed under one euro curve: leave "
            "euro_two_curves out. They are then those of the adjustments without it."
        )
    margin = _margin_differentiated(req, whole)
    method = _capital_differentiated(req, whole, specs, warnings)
    if req.own_wrong_way_risk != 0.0 and not req.wrong_way_everywhere:
        raise XvaInputError(_OWN_ALONE)
    counterparty, own = _parties(req, rates, warnings, today)
    # Beside the interest rate: shares (lot X14) or a second currency (lot
    # X10). The run is then the two-factor one, at a fixed market volatility
    # of each share or of the exchange rate.
    second: Optional[dict] = None
    names: List[str] = []
    buckets: List[Tuple[int, EquityBucketSource]] = []
    specs, equity, foreign, volatilities = _second_factors(
        specs,
        rates,
        equity,
        warnings,
        req.volatility_term_structure,
        whole,
        req.euro_two_curves,
    )
    if equity is not None:
        most, where = (
            (_MAX_SHARES_DIFFERENTIATED, "in one netting set")
            if foreign is None
            else (
                _MAX_SHARES_BESIDE_CURRENCY,
                "next to trades in euros or on the exchange rate",
            )
        )
        if len(equity.shares) > most:
            raise XvaInputError(
                f"The sensitivities are computed for at most {most} shares {where}, "
                f"for want of memory: this netting set has options on "
                f"{len(equity.shares)}."
            )
        trades, second = _asset_trades(specs, rates, equity, volatilities, foreign)
        names = equity.tickers
        # The volatility in the model is calibrated in the run, to the market's.
        for given, share in zip(second["assets"], equity.shares, strict=True):
            del given["volatility"]
            if share.term_structure is not None:
                given["market_volatilities"] = share.term_structure.quotes
                continue
            given["market_volatility"] = share.market_volatility
            given["volatility_expiry"] = share.calibration_expiry
        # The equity class of SA-CVA needs a bucket for each share.
        buckets = sa_cva.equity_buckets(equity.tickers, req.equity_buckets)
        for given, (bucket, _) in zip(second["assets"], buckets, strict=True):
            given["sa_cva_bucket"] = bucket
    elif foreign is not None:
        trades, second = _two_currency_trades(specs, rates, foreign), foreign.argument()
    else:
        trades = _trades(specs, rates)
    if second is not None and foreign is not None:
        names = [_PAIR, *names]
        quoted = min(
            foreign.fx_volatilities,
            key=lambda v: abs(v.expiry - foreign.calibration_expiry),
        )
        second = {
            **second,
            "market_volatility": quoted.market,
            "volatility_expiry": quoted.expiry,
            # The euro side's own quotes: its sensitivities are to them.
            "swap_rates": foreign.rates.quotes,
            "swaption_vols": foreign.rates.vols,
        }
        second.pop("fx_volatility")
        if foreign.term_structure is not None:
            del second["market_volatility"], second["volatility_expiry"]
            second["market_volatilities"] = foreign.term_structure.quotes
    second_name = ", ".join(names)
    csa = _csa_argument(req)
    capital = (
        _capital_inputs(
            req,
            counterparty,
            (
                _default_rate(req.counterparty_rating)
                if req.capital.pd is None
                else None
            ),
            method,
        )
        if method is not None
        else None
    )
    lgd = 1.0 - req.recovery
    horizon = [max(s.start + s.tenor for s in specs)]
    investment_grade = counterparty.rating in _INVESTMENT_GRADE
    regressed = any(s.kind in _REGRESSION_DIFFERENTIATED for s in specs)
    try:
        result = _run_sensitivities(
            req,
            rates,
            trades,
            counterparty,
            own,
            horizon,
            lgd,
            csa,
            second,
            regressed,
            margin,
            capital,
        )
    except RuntimeError as exc:
        if second is None:
            raise
        # The spot volatility is calibrated again in the run.
        raise XvaInputError(str(exc)) from exc
    if second is not None:
        warnings.append(
            f"The sensitivities to the rate model hold the market volatility of "
            f"{second_name} fixed, not its volatility in the model, which the "
            "calibration moves with the rates."
        )
        warnings.append(
            "The correlations are historical estimates: their sensitivities say "
            "what an error on them costs, not what can be hedged. SA-CVA has no "
            "risk factor for them" + (", nor for a dividend yield." if buckets else ".")
        )
    if buckets or req.equity_buckets:
        tickers = equity.tickers if equity is not None and buckets else []
        warnings.extend(sa_cva.bucket_warnings(tickers, buckets, req.equity_buckets))

    warnings.extend(_regression_warnings(specs))
    warnings.extend(_margin_capital_warnings(req, margin is not None, specs))
    fits = [("USD", rates)]
    if foreign is not None:
        fits.append(("EUR", foreign.rates))
    warnings += [
        _parallel_vols(currency, fit.mean_reversion)
        for currency, fit in fits
        if not fit.mean_reversion_free
    ]

    warnings.append(
        _credit_warning(counterparty, own)
        + (
            ": the same spread is used at every tenor."
            if counterparty.source == "rating"
            and counterparty.issuer is None
            and own.issuer is None
            else "."
        )
    )
    if req.csa is not None and req.csa.minimum_transfer_amount > 0:
        warnings.append(
            "A minimum transfer amount makes the collateral jump; the sensitivities "
            "are those of the path-by-path estimator and leave these jumps out."
        )

    def risks(rows: List[dict]) -> List[AdjustmentRisks]:
        return [AdjustmentRisks(**row) for row in rows]

    def vol_risks(rows: List[dict], trades: List[int]) -> List[AdjustmentRisks]:
        """Each volatility with the number of trades whose median it is."""
        return [
            AdjustmentRisks(**{**row, "label": in_euros(row["label"])}, trades=count)
            for row, count in zip(rows, trades, strict=True)
        ]

    def in_euros(label: str) -> str:
        return label.replace("foreign", "euro", 1)

    sa = result["sa_cva"]
    for share, (_, source) in zip(sa["equities"], buckets, strict=True):
        share["bucket_source"] = source

    def said(row: dict) -> str:
        """The label of a row of the second factor for a reader: the model
        calls a share a foreign currency."""
        # The share or the exchange rate of the row, or the two of a
        # correlation between them.
        name = " and ".join(row["assets"]) or second_name
        relabel = {
            "foreign zero rate, flat curve": f"dividend yield of {name}",
            "spot": (
                f"price of {name}"
                if row["assets"] and name != _PAIR
                else f"{name} spot"
            ),
            "market volatility of the spot": f"market volatility of {name}"
            # One per expiry when the volatility changes with time.
            + (f" at {spot_volatility.years(row['tenor'])}" if row["tenor"] else ""),
            "correlation of the domestic rate and the spot": (
                f"correlation of the dollar rate and {name}"
            ),
            "correlation of two assets": f"correlation of {name}",
            "correlation of the two rates": "correlation of dollar and euro rates",
            "correlation of the foreign rate and the spot": (
                f"correlation of the euro rate and {name}"
            ),
        }
        return relabel.get(row["label"], in_euros(row["label"]))

    def move(row: dict) -> Tuple[float, str]:
        """The move a reader thinks in, for what is not a rate."""
        if row["label"] == "spot":
            return 0.01 * row["level"], "+1 %"
        if row["label"] == "market volatility of the spot":
            return 0.01, "+1 volatility point"
        if row["label"].startswith("correlation"):
            return 0.01, "+0.01"
        return 1e-4, "+1 bp"

    second_factor = [
        {
            "expiry": 0.0,
            **row,
            **(
                {"expiry": row["tenor"], "tenor": 0.0}
                if row["label"] == "market volatility of the spot"
                else {}
            ),
            "label": said(row),
            "move": move(row)[0],
            "move_label": move(row)[1],
        }
        for row in result["second_factor"]
    ]
    return XvaSensitivitiesResponse(
        portfolio=req.portfolio,
        portfolio_label=label,
        adjustments=SensitivityAdjustments(**result["adjustments"]),
        swap_rates=risks(result["swap_rates"]),
        swaption_vols=vol_risks(result["swaption_vols"], rates.vol_trades),
        counterparty_spreads=risks(result["counterparty_spreads"]),
        own_credit=risks(result["own_credit"]),
        others=risks([_per_reference_notional(row) for row in result["others"]]),
        foreign_swap_rates=risks(
            [
                {**row, "label": in_euros(row["label"])}
                for row in result["foreign_swap_rates"]
            ]
        ),
        foreign_swaption_vols=vol_risks(
            result["foreign_swaption_vols"],
            foreign.rates.vol_trades if foreign is not None else [],
        ),
        second_factor=risks(second_factor),
        model_risks=risks(
            [
                _per_reference_notional({"expiry": 0.0, **row})
                for row in result["model_risks"]
            ]
        ),
        sa_cva=SaCvaOut(**sa, sector=req.sector, investment_grade=investment_grade),
        hull_white=HullWhiteInput(
            mean_reversion=result["hull_white"]["mean_reversion"],
            sigma=result["hull_white"]["sigma"],
            rmse_bp=rates.rmse_bp,
            vol_points=rates.vol_points,
            swaption_trades=rates.swaption_trades,
        ),
        market_as_of=rates.as_of,
        paths=req.paths,
        seed=req.seed,
        threads=result["threads"],
        inputs=result["factors"],
        seconds_adjoint=result["seconds_adjoint"],
        seconds_valuation=result["seconds_valuation"],
        cost_ratio=result["seconds_adjoint"] / max(result["seconds_valuation"], 1e-9),
        bump_valuations=2 * result["factors"],
        compute_ms=(time.perf_counter() - started) * 1000.0,
        warnings=warnings,
        methodology=sensitivities_methodology(
            second is not None,
            term_structure=second is not None and req.volatility_term_structure,
            issuers=bool(counterparty.issuer or own.issuer),
            held=margin is not None
            or capital is not None
            or req.wrong_way_risk != 0.0
            or req.own_wrong_way_risk != 0.0,
        ),
    )


def _per_reference_notional(row: dict) -> dict:
    """The row of a wrong-way parameter in the unit of the request, per
    reference notional; any other as it is."""
    if "wrong-way parameter" not in row["label"]:
        return row
    return {
        **{
            k: (
                {name: x / NOTIONAL for name, x in v.items()}
                if isinstance(v, dict)
                else v
            )
            for k, v in row.items()
        },
        "level": row["level"] * NOTIONAL,
        "move": 1.0,
        "move_label": "+1",
    }


def _run_sensitivities(
    req,
    rates,
    trades,
    counterparty,
    own,
    horizon,
    lgd,
    csa,
    second,
    regressed,
    margin,
    capital,
) -> dict:
    cancellation.check()  # after the market reads and calibrations (#358)

    def run() -> dict:
        return qm.xva_sensitivities(
            rates.quotes,
            rates.vols,
            trades,
            _spreads(counterparty, _SPREAD_TENORS, rates, req.recovery),
            _hazard_curve(own, horizon),
            req.recovery,
            lgd,
            lgd,
            csa,
            req.borrowing_spread,
            req.lending_spread,
            req.paths,
            req.seed,
            sector=req.sector,
            investment_grade=counterparty.rating in _INVESTMENT_GRADE,
            foreign=second,
            cva_hedges=req.cva_hedges.model_dump() if req.cva_hedges else {},
            initial_margin=margin,
            capital=capital,
            # Per unit of currency in the library; per reference notional here.
            wrong_way_b=req.wrong_way_risk / NOTIONAL,
            wrong_way_everywhere=req.wrong_way_everywhere,
            own_wrong_way_b=req.own_wrong_way_risk / NOTIONAL,
        )

    shares = second is not None and "assets" in second
    try:
        with _in_turn(shares or regressed):
            return run()
    except RuntimeError as exc:
        # The tape's own ceiling (aad/blocklist.hpp).
        if "memory ceiling exceeded" not in str(exc):
            raise
        raise XvaInputError(
            "The sensitivities of this netting set need more memory than one "
            "computation may take: it holds too many "
            f"{'share options' if shares else 'trades'}, or too long ones. Split "
            "it, or remove some trades."
        ) from exc


def _credit_input(c: CreditInput) -> Tuple[str, str, str, object]:
    if c.source == "cds":
        return (
            f"cds_curve:{c.issuer}",
            "db:credit.dtcc_cds_trades",
            c.as_of.isoformat(),
            [c.times, c.hazards],
        )
    return (
        f"credit_spread:{c.rating}",
        "db:macro.fred_series",
        c.as_of.isoformat(),
        c.spread,
    )


def market_inputs(response: XvaResponse) -> List[Tuple[str, str, str, object]]:
    """(name, source, as_of, value) of what the computation read from the
    store, for the audit record."""
    m = response.market
    stressed = response.capital.stressed
    stress = (
        [
            (
                f"stressed_volatility:{stressed.window.series}",
                "db:macro.fred_series",
                stressed.window.end.isoformat(),
                [stressed.window.start.isoformat(), stressed.sigma],
            )
        ]
        if stressed is not None and stressed.window is not None
        else []
    )
    default_rate = (
        [
            (
                f"default_rate:{m.default_rate.rating}",
                "db:credit.rating_default_rates",
                f"{m.default_rate.last_year}-12-31",
                m.default_rate.rate,
            )
        ]
        if m.default_rate is not None
        else []
    )
    return (
        [
            (
                "sofr_swap_curve",
                "db:rates.dtcc_swap_rates",
                m.curve_as_of.isoformat(),
                m.curve_label,
            ),
            (
                "hull_white_calibration",
                "db:rates.dtcc_swaptions",
                m.curve_as_of.isoformat(),
                [m.hull_white.mean_reversion, m.hull_white.sigma],
            ),
            _credit_input(m.counterparty),
            _credit_input(m.own),
        ]
        + (
            [
                (
                    f"rate_history:{m.historical.series}",
                    "db:macro.fred_series",
                    None,
                    [
                        m.historical.estimated_mean_reversion,
                        m.historical.estimated_long_run_rate,
                        m.historical.estimated_sigma,
                    ],
                )
            ]
            if m.historical is not None
            else []
        )
        + _historical_currencies_input(m.historical_currencies)
        + _foreign_inputs(m.foreign)
        + [i for e in m.equities for i in _equity_inputs(e)]
        + [
            (f"fixings:{t.underlying}", "db:prices", max(t.fixings), t.fixings)
            for t in response.trades
            if t.fixings
        ]
        + [
            (
                f"correlation:{c.first}:{c.second}",
                "db:prices",
                m.equities[0].correlation_end.isoformat(),
                c.estimate.value,
            )
            for c in m.equity_correlations
        ]
        + default_rate
        + stress
    )


def _term_structure_input(
    name: str, source: str, as_of: str, points: List[SpotVolatilityPoint]
) -> List[Tuple[str, str, str, object]]:
    if not points:
        return []
    return [
        (
            f"volatility_term_structure:{name}",
            source,
            as_of,
            [[p.expiry, p.strike, p.market] for p in points],
        )
    ]


def _equity_inputs(e: EquityMarket) -> List[Tuple[str, str, str, object]]:
    as_of = e.spot_as_of.isoformat()
    return (
        [
            (f"spot:{e.ticker}", "db:prices", as_of, e.spot),
            (f"dividend_yield:{e.ticker}", "db:prices", as_of, e.dividend_yield),
            (
                f"volatility:{e.ticker}",
                "db:options" if not e.volatility_proxied else "db:prices",
                as_of,
                [e.market_volatility, e.calibration_strike, e.calibration_expiry],
            ),
            (
                f"correlation:{xva_fx.USD_RATE_SERIES}:{e.ticker}",
                "db:fred+prices",
                e.correlation_end.isoformat(),
                e.correlation.value,
            ),
        ]
        + (
            [
                (
                    f"correlations:EUR_EURUSD:{e.ticker}",
                    "db:macro.intl_rates,fx.ecb_reference_rates,prices",
                    e.correlation_end.isoformat(),
                    [e.correlation_foreign_rate.value, e.correlation_fx.value],
                )
            ]
            if e.correlation_foreign_rate is not None and e.correlation_fx is not None
            else []
        )
        + _term_structure_input(
            e.ticker, "db:options", as_of, e.volatility_term_structure
        )
        + [
            (
                f"option_smiles:{e.ticker}",
                "db:options",
                as_of,
                [[m.expiry, m.strikes, m.volatilities] for m in e.option_smiles],
            )
            for _ in e.option_smiles[:1]
        ]
    )


def _historical_currencies_input(
    h: Optional[HistoricalCurrencies],
) -> List[Tuple[str, str, str, object]]:
    if h is None:
        return []
    return [
        (
            f"rate_history:{h.domestic.series}:{h.foreign.series}:EURUSD",
            "db:macro.fred_series,macro.intl_rates,fx.ecb_reference_rates",
            h.until.isoformat(),
            [
                [
                    r.estimated_mean_reversion,
                    r.estimated_long_run_rate,
                    r.estimated_sigma,
                ]
                for r in (h.domestic, h.foreign)
            ]
            + [
                h.estimated_fx_volatility,
                h.correlation_rates,
                h.correlation_domestic_fx,
                h.correlation_foreign_fx,
            ],
        )
    ]


def _foreign_inputs(f: Optional[ForeignMarket]) -> List[Tuple[str, str, str, object]]:
    if f is None:
        return []
    as_of = f.curve_as_of.isoformat()
    return [
        ("euribor_swap_curve", "db:rates.dtcc_swap_rates", as_of, f.curve_label),
        *(
            [
                (
                    "estr_swap_curve",
                    "db:rates.dtcc_swap_rates",
                    as_of,
                    f.discount_curve_label,
                )
            ]
            if f.discount_curve_label is not None
            else []
        ),
        (
            "hull_white_calibration:EUR",
            "db:rates.dtcc_swaptions",
            as_of,
            [f.hull_white.mean_reversion, f.hull_white.sigma],
        ),
        (
            "fx_spot:EURUSD",
            "db:fx.ecb_reference_rates",
            f.spot_as_of.isoformat(),
            f.spot,
        ),
        (
            "fx_volatility:EURUSD",
            "db:fx.dtcc_options",
            as_of,
            [f.calibration_expiry, f.spot_volatility],
        ),
        (
            "correlations:USD_EUR_EURUSD",
            "db:macro.fred_series,macro.intl_rates,fx.ecb_reference_rates",
            f.correlation_end.isoformat(),
            [
                f.correlation_rates.value,
                f.correlation_domestic_fx.value,
                f.correlation_foreign_fx.value,
            ],
        ),
    ] + _term_structure_input(
        "EURUSD", "db:fx.dtcc_options", as_of, f.volatility_term_structure
    )
