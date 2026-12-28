"""xVA of a netting set and its sensitivities: one call to the library each."""

from __future__ import annotations

import threading
import time
from datetime import date
from typing import TYPE_CHECKING, Callable, List, Optional, Tuple, Union

import quantmodeling as qm

from .. import cancellation, spot_volatility, xva_fx

if TYPE_CHECKING:  # pragma: no cover — xva_equity imports the portfolio modules
    from ..xva_equity import EquityMarkets
from ..xva_schemas import (
    AdjustmentRisks,
    CorrelationEstimate,
    EquityCorrelation,
    EquityMarket,
    EquityBucketSource,
    ExposureProfileOut,
    ForeignMarket,
    FxVolatilityPoint,
    HistoricalDynamics,
    HullWhiteInput,
    InitialMarginOut,
    JumpAtDefaultOut,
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
from .base import NOTIONAL, XvaInputError, XvaUnavailable, _BUSINESS_DAYS, _FX_KINDS
from .demos import PORTFOLIOS, _Spec
from .market import _Rates, _credit, _historical, _rates_market
from .trades import (
    _adjustments,
    _asset_trades,
    _calibrated_shares,
    _has_asset,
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


def _two_currency_market(
    rates: _Rates, term_structure: bool, warnings: List[str]
) -> xva_fx.TwoCurrencyMarket:
    hull_white = (rates.mean_reversion, rates.sigma)
    try:
        market = xva_fx.market(rates.as_of, rates.times, rates.dfs, hull_white)
        if term_structure:
            market = market.with_term_structure(hull_white)
            warnings.extend(market.term_structure.warnings("EUR/USD"))
        return market
    except xva_fx.TwoCurrencyUnavailable as exc:
        raise XvaUnavailable(str(exc)) from exc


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
            "neither. For interest rates, use wrong_way_risk."
        )
    if req.wrong_way_risk != 0.0:
        raise XvaInputError(
            "jump_at_default and wrong_way_risk are two scenarios of wrong-way "
            "risk: ask for one at a time."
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


def compute(
    req: XvaRequest, today: Optional[date] = None, book: Optional[Book] = None
) -> XvaResponse:
    started = time.perf_counter()
    warnings: List[str] = []
    rates = _rates_market(today)
    label, lesson, specs, equity = _netting_set(req, book, rates, warnings)
    if req.scripts and _two_currencies(specs):
        raise XvaInputError(
            "A scripted trade is valued by regression, which the two-currency "
            "simulation does not do: add scripts to a portfolio in dollars."
        )
    specs = specs + _script_specs(req, rates)
    if not specs:
        raise XvaInputError(
            "This netting set holds no trade the exposure engine can simulate."
            + "".join(f" {w}" for w in warnings)
            if book is not None
            else "The portfolio `custom` is made of the scripts of the request: give "
            "at least one."
        )
    counterparty = _credit(req.counterparty_rating, req.recovery, rates, warnings)
    own = _credit(req.own_rating, req.recovery, rates, warnings)
    foreign: Optional[xva_fx.TwoCurrencyMarket] = None
    historical: Optional[HistoricalDynamics] = None
    asset_argument: Optional[dict] = None
    if _has_asset(specs):
        if equity is None:
            raise XvaInputError("An equity option needs the market of its share.")
        if req.device == "gpu":
            raise XvaInputError(
                "The simulation of a share with the interest rate runs on the CPU: "
                "ask for `auto` or `cpu`."
            )
        specs, equity, volatilities = _calibrated_shares(
            specs, rates, equity, warnings, req.volatility_term_structure
        )
        trades, asset_argument = _asset_trades(specs, rates, equity, volatilities)
    elif _two_currencies(specs):
        if req.device == "gpu":
            raise XvaInputError(
                "The two-currency simulation runs on the CPU: ask for `auto` or `cpu`."
            )
        foreign = _two_currency_market(rates, req.volatility_term_structure, warnings)
        trades = _two_currency_trades(specs, rates, foreign)
    else:
        historical = _historical(req)
        trades = _trades(specs, rates)
        if req.volatility_term_structure:
            warnings.append(_NO_SPOT)

    _check_jump(
        req,
        (
            [xva_fx.FOREIGN]
            if foreign is not None
            else equity.tickers if equity is not None and asset_argument else []
        ),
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
    result = qm.xva_netting_set(
        rates.times,
        rates.dfs,
        (rates.mean_reversion, rates.sigma),
        trades,
        (horizon, [counterparty.hazard]),
        (horizon, [own.hazard]),
        lgd,
        lgd,
        csa,
        req.borrowing_spread,
        req.lending_spread,
        (
            (historical.mean_reversion, historical.long_run_rate, historical.sigma)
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
        device=req.device,
        foreign=(foreign.argument() if foreign is not None else asset_argument),
        jump_at_default=req.jump_at_default,
    )
    if equity is not None and asset_argument is not None:
        warnings.extend(_equity_warnings(equity, specs))
        if any(s.kind == "american_option" and s.exercise_times is None for s in specs):
            warnings.append(
                "An option exercisable on any day is exercised here on the dates of "
                "the simulation: every week for a month, every month to two years, "
                "every quarter beyond. It is worth a little less than its price on "
                "the Pricing page, and its exposure ends a little later."
            )

    stressed = _stressed_out(result, rates, *stress) if stress is not None else None
    if stressed is not None:
        warnings.extend(_stressed_warnings(stressed))

    if foreign is not None:
        warnings.append(
            "The three correlations — between dollar and euro rates, and of each "
            "with the exchange rate — are historical estimates on weekly changes: "
            "no freely published price implies them."
        )
        longest = max(s.start + s.tenor for s in specs)
        if longest > foreign.calibration_expiry + 1e-9:
            warnings.append(
                f"The volatility of the exchange rate is calibrated on options of "
                f"{foreign.calibration_expiry:g} year(s), the longest expiry traded "
                f"in number; these trades run to {longest:g} years, where it is an "
                "extrapolation."
            )
    warnings.append(
        "Counterparty and own credit curves are rating proxies built from bond "
        "spreads (ICE BofA indices), not CDS quotes of a name."
    )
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
                start=None if spec.script is not None else spec.start,
                tenor=None if spec.script is not None else spec.tenor,
                script=trade.get("script"),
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
        risk_unavailable=(
            "The real-world measure is estimated here for one interest rate. With a "
            "share it would take its expected return as well, which no data pins "
            "down: the profiles are those of the pricing measure."
            if asset_argument is not None
            else (
                None
                if foreign is None
                else "The real-world measure is estimated here for one interest rate. "
                "With two currencies it would take the joint history of two rates and "
                "of the exchange rate: the profiles are those of the pricing measure."
            )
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
            default_rate=default_rate,
            foreign=_foreign_market(foreign) if foreign is not None else None,
            equities=(
                _equity_markets(equity, asset_argument["assets"])
                if equity is not None and asset_argument is not None
                else []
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
            two_currencies=foreign is not None,
            equity=asset_argument is not None,
            jump=bool(req.jump_at_default),
            term_structure=req.volatility_term_structure
            and (foreign is not None or asset_argument is not None),
        ),
    )


def _equity_warnings(equity: "EquityMarkets", specs: List[_Spec]) -> List[str]:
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
                f"forward as the option struck at {share.calibration_strike:g}: the "
                "options at other strikes are valued without the smile."
            )
        elif sum(1 for s in specs if s.underlying == share.ticker) > 1:
            said.append(
                f"{'The share' if alone else share.ticker} has one volatility in the "
                "model, calibrated on the option "
                f"struck at {share.calibration_strike:g} expiring in "
                f"{share.calibration_expiry:.2f} years: the other options are valued "
                "at it, without the smile."
            )
    return said


def _correlation_estimate(e: xva_fx.Estimate) -> CorrelationEstimate:
    return CorrelationEstimate(value=e.value, low=e.low, high=e.high, weeks=e.weeks)


def _equity_markets(equity: "EquityMarkets", assets: List[dict]) -> List[EquityMarket]:
    """The shares for the response; `assets`: what the library was given."""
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
                given["volatility"]
                if share.term_structure is None
                else share.term_structure.average
            ),
            volatility_term_structure=_term_structure(share.term_structure),
            correlation=_correlation_estimate(share.correlation),
            correlation_series=[xva_fx.USD_RATE_SERIES, f"{share.ticker} closes"],
            correlation_start=share.correlation_start,
            correlation_end=share.correlation_end,
        )
        for share, given in zip(equity.shares, assets, strict=True)
    ]


def _foreign_market(m: xva_fx.TwoCurrencyMarket) -> ForeignMarket:
    return ForeignMarket(
        currency=xva_fx.FOREIGN,
        curve_as_of=m.rates.as_of,
        curve_label=m.rates.label,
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


#: What lets a card value the trades, without and with one fitted on a pilot.
_VALUED_BY_CARD = {
    False: "Every trade has a closed form",
    True: "Every trade has a closed form or a regression fitted beforehand",
}


def _device_reason(requested: str, result: dict) -> str:
    """Why the paths ran where they did, for the reader of the response."""
    if result["device"] == "gpu":
        cards = result["gpus"]
        return (
            f"{_VALUED_BY_CARD[result['pilot_paths'] > 0]}: the paths were valued on "
            f"{cards} GPU{'s' if cards > 1 else ''}, with the scenarios the CPU "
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
#: One adjoint pass over shares at a time: three of them, one per computing
#: slot (compute_slots.py), would not fit in the container together.
_SHARES_ADJOINT = threading.Lock()


def _with_article(kind: str) -> str:
    """A kind of trade as a sentence names it."""
    name = "American option" if kind == "american_option" else kind.replace("_", " ")
    return f"{'an' if name[0] in 'Aae' else 'a'} {name}"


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
    rates = _rates_market(today)
    label, _, specs, equity = _netting_set(req, book, rates, warnings)
    closed = {
        "swap",
        "swaption",
        "fx_forward",
        "cross_currency_swap",
        "equity_option",
        "cashflow",
    }
    if book is not None and any(s.kind in closed for s in specs):
        # The rest of a portfolio's netting set keeps its sensitivities.
        for s in specs:
            if s.kind == "american_option":
                warnings.append(
                    f"{s.description}: an American option, valued by regression, has "
                    "no formula to differentiate. Left out of these sensitivities "
                    "and of the SA-CVA, though it is in the valuation."
                )
        specs = [s for s in specs if s.kind != "american_option"]
    by_regression = sorted({s.kind for s in specs} - closed)
    if not specs or by_regression:
        raise XvaInputError(
            "The sensitivities are computed for trades whose value on a path is a "
            "formula that can be differentiated: swaps, European swaptions, FX "
            "forwards, cross-currency swaps and European equity options. "
            + (
                f"This portfolio holds {_with_article(by_regression[0])}, valued by "
                "regression."
                if by_regression
                else (
                    "This netting set holds no such trade."
                    if book is not None
                    else "This portfolio is made of scripts, valued by regression."
                )
            )
        )
    if req.csa is not None and req.csa.initial_margin:
        raise XvaInputError(
            "The sensitivities cover variation margin; initial margin, which is a "
            "model of the margin fitted on the paths, is not differentiated."
        )
    counterparty = _credit(req.counterparty_rating, req.recovery, rates, warnings)
    own = _credit(req.own_rating, req.recovery, rates, warnings)
    # Beside the interest rate: shares (lot X14) or a second currency (lot
    # X10). The run is then the two-factor one, at a fixed market volatility
    # of each share or of the exchange rate.
    second: Optional[dict] = None
    second_name = ""
    buckets: List[Tuple[int, EquityBucketSource]] = []
    foreign: Optional[xva_fx.TwoCurrencyMarket] = None
    if _has_asset(specs):
        if equity is None:
            raise XvaInputError("An equity option needs the market of its share.")
        specs, equity, volatilities = _calibrated_shares(
            specs, rates, equity, warnings, req.volatility_term_structure
        )
        if len(equity.shares) > _MAX_SHARES_DIFFERENTIATED:
            raise XvaInputError(
                "The sensitivities are computed for at most "
                f"{_MAX_SHARES_DIFFERENTIATED} shares in one netting set, for want "
                f"of memory: this one has options on {len(equity.shares)}."
            )
        trades, argument = _asset_trades(specs, rates, equity, volatilities)
        second_name = ", ".join(equity.tickers)
        # The volatility in the model is calibrated in the run, to the market's.
        for given, share in zip(argument["assets"], equity.shares, strict=True):
            del given["volatility"]
            if share.term_structure is not None:
                given["market_volatilities"] = share.term_structure.quotes
                continue
            given["market_volatility"] = share.market_volatility
            given["volatility_expiry"] = share.calibration_expiry
        # The equity class of SA-CVA needs a bucket for each share.
        buckets = sa_cva.equity_buckets(equity.tickers, req.equity_buckets)
        for given, (bucket, _) in zip(argument["assets"], buckets, strict=True):
            given["sa_cva_bucket"] = bucket
        second = argument
    elif _two_currencies(specs):
        foreign = _two_currency_market(rates, req.volatility_term_structure, warnings)
        trades = _two_currency_trades(specs, rates, foreign)
        second_name = "EUR/USD"
        quoted = min(
            foreign.fx_volatilities,
            key=lambda v: abs(v.expiry - foreign.calibration_expiry),
        )
        second = {
            **foreign.argument(),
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
    else:
        trades = _trades(specs, rates)
        if req.volatility_term_structure:
            warnings.append(_NO_SPOT)
    csa = _csa_argument(req)
    lgd = 1.0 - req.recovery
    horizon = [max(s.start + s.tenor for s in specs)]
    investment_grade = counterparty.rating in _INVESTMENT_GRADE
    try:
        result = _run_sensitivities(
            req, rates, trades, counterparty, own, horizon, lgd, csa, second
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

    warnings.append(
        "Counterparty and own credit curves are rating proxies built from bond "
        "spreads (ICE BofA indices), not CDS quotes of a name: the same spread is "
        "used at every tenor."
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
        # The share of the row, or the two of a correlation between shares.
        name = " and ".join(row["assets"]) or second_name
        relabel = {
            "foreign zero rate, flat curve": f"dividend yield of {name}",
            "spot": f"price of {name}" if row["assets"] else f"{name} spot",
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
        others=risks(result["others"]),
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
        model_risks=risks([{"expiry": 0.0, **row} for row in result["model_risks"]]),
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
        ),
    )


def _run_sensitivities(
    req, rates, trades, counterparty, own, horizon, lgd, csa, second
) -> dict:
    cancellation.check()  # after the market reads and calibrations (#358)

    def run() -> dict:
        return qm.xva_sensitivities(
            rates.quotes,
            rates.vols,
            trades,
            # One spread per rating: the same at every tenor.
            [(t, counterparty.spread) for t in _SPREAD_TENORS],
            (horizon, [own.hazard]),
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
        )

    if second is None or "assets" not in second:
        return run()
    while not _SHARES_ADJOINT.acquire(timeout=0.5):
        cancellation.check()
    try:
        return run()
    except RuntimeError as exc:
        # The tape's own ceiling (aad/blocklist.hpp): many options, or long
        # ones, on fewer shares than the limit above.
        if "memory ceiling exceeded" not in str(exc):
            raise
        raise XvaInputError(
            "The sensitivities of this netting set need more memory than one "
            "computation may take: it holds too many share options, or too long "
            "ones. Split it, or remove some trades."
        ) from exc
    finally:
        _SHARES_ADJOINT.release()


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
            (
                f"credit_spread:{m.counterparty.rating}",
                "db:macro.fred_series",
                m.counterparty.as_of.isoformat(),
                m.counterparty.spread,
            ),
            (
                f"credit_spread:{m.own.rating}",
                "db:macro.fred_series",
                m.own.as_of.isoformat(),
                m.own.spread,
            ),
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
        + _foreign_inputs(m.foreign)
        + [i for e in m.equities for i in _equity_inputs(e)]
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
    return [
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
    ] + _term_structure_input(
        e.ticker, "db:options", as_of, e.volatility_term_structure
    )


def _foreign_inputs(f: Optional[ForeignMarket]) -> List[Tuple[str, str, str, object]]:
    if f is None:
        return []
    as_of = f.curve_as_of.isoformat()
    return [
        ("euribor_swap_curve", "db:rates.dtcc_swap_rates", as_of, f.curve_label),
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
