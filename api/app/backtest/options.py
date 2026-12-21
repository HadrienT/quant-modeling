"""What an option strategy reads, in the shape `qb.option_strategy` takes
(quant-backtest B18, lots 1 and 2; ~/quant-backtest/docs/contract.md).

Reads and reshapes only, as `market.py` does: the chain of one root of the
^SPX options from one source of `options.chain_history`, the forwards and
discounts data-ingest computed on that same chain
(`options.chain_history_iv_expiries`, its accepted expiries only), the final
settlement values, the index level and the cash rate. The marks, fills,
collateral and settlement are the engine's.

The chain is filtered here, as B18 §5.3 asks (SPX alone is 30 M rows): an
expiry window in calendar days and a band of log-moneyness around each
expiry's forward. Both are handed to the engine as facts, which prints them
in the conventions and fails a run whose selection lands on their edge.

Missing data is an error (`MissingData`), never a fallback.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date, timedelta
from typing import Optional

import numpy as np
import quantbacktest as qb

from .. import db
from . import market as mkt

#: The European, cash-settled roots lots 1 to 4 trade (B18 §5.10, decision
#: 3), with their ticker in `options.chain_history`, their settlement and the
#: trading class of their final settlement values.
ROOTS = {
    "SPX": ("^SPX", "cash_am", "SPX"),
    "SPXW": ("^SPX", "cash_pm", None),
}
#: The sources whose ^SPX chains are computed (data-ingest #51).
SOURCES = ("optionsdx", "thetadata")
#: The index the options settle on, and its multiplier.
INDEX = "^GSPC"
MULTIPLIER = 100.0
#: The filter of the chain read, unless the run asks for another.
MAX_EXPIRY_DAYS = 70
MAX_ABS_LOG_MONEYNESS = 0.25


@dataclass(frozen=True)
class OptionInputs:
    underlying: dict
    chain: dict
    terms: dict
    settlements: Optional[dict]
    facts: dict
    fingerprint: str


def option_inputs(
    root: str,
    source: str,
    start: date,
    end: date,
    initial_equity: float,
    max_expiry_days: int = MAX_EXPIRY_DAYS,
    max_abs_log_moneyness: float = MAX_ABS_LOG_MONEYNESS,
) -> OptionInputs:
    if root not in ROOTS:
        raise ValueError(f"root {root!r}: one of {', '.join(ROOTS)}")
    if source not in SOURCES:
        raise ValueError(f"source {source!r}: one of {', '.join(SOURCES)}")
    ticker, settlement, trading_class = ROOTS[root]

    closes = db.index_closes(INDEX, start, end)
    if not closes:
        raise mkt.MissingData(f"No {INDEX} close between {start} and {end}.")
    dates = np.array([d for d, _ in closes], dtype="datetime64[D]")
    close = np.array([c for _, c in closes])
    cash_rate = qb.period_rates(
        dates, mkt.annual_cash_rate(dates), basis=mkt.CASH_BASIS
    )

    terms = db.option_history_terms(source, ticker, root, start, end, max_expiry_days)
    if not terms:
        raise mkt.MissingData(
            f"No {root} forwards of {source} between {start} and {end} "
            "(options.chain_history_iv_expiries)."
        )
    quotes = db.option_history_quotes(
        source, ticker, root, start, end, max_expiry_days, max_abs_log_moneyness
    )
    if not quotes:
        raise mkt.MissingData(
            f"No {root} quotes of {source} between {start} and {end}."
        )

    def nan(v):
        return np.nan if v is None else float(v)

    chain = dict(
        date=np.array([q[0] for q in quotes], dtype="datetime64[D]"),
        expiry=np.array([q[1] for q in quotes], dtype="datetime64[D]"),
        is_call=np.array([1 if q[2] else 0 for q in quotes], dtype=np.int64),
        strike=np.array([q[3] for q in quotes], dtype=np.float64),
        bid=np.array([nan(q[4]) for q in quotes]),
        ask=np.array([nan(q[5]) for q in quotes]),
    )
    term_table = dict(
        date=np.array([t[0] for t in terms], dtype="datetime64[D]"),
        expiry=np.array([t[1] for t in terms], dtype="datetime64[D]"),
        forward=np.array([t[2] for t in terms], dtype=np.float64),
        discount=np.array([t[3] for t in terms], dtype=np.float64),
    )
    settlements = None
    if trading_class is not None:
        # Every expiry up to a quarter past the window: a position opened
        # near the end settles after it.
        rows = [
            (e, v)
            for e, v in db.final_settlements(trading_class)
            if start <= e <= end + timedelta(days=max_expiry_days)
        ]
        settlements = dict(
            expiry=np.array([e for e, _ in rows], dtype="datetime64[D]"),
            value=np.array([v for _, v in rows], dtype=np.float64),
        )
    facts = dict(
        multiplier=MULTIPLIER,
        settlement=settlement,
        max_expiry_days=max_expiry_days,
        max_abs_log_moneyness=max_abs_log_moneyness,
        initial_equity=initial_equity,
    )
    arrays = [dates, close, cash_rate, *chain.values(), *term_table.values()]
    if settlements is not None:
        arrays += list(settlements.values())
    return OptionInputs(
        underlying=dict(dates=dates, close=close, cash_rate=cash_rate),
        chain=chain,
        terms=term_table,
        settlements=settlements,
        facts=facts,
        fingerprint=qb.fingerprint(*arrays),
    )


def run_option_script(script: str, inputs: OptionInputs, **callbacks) -> dict:
    """The engine's run of a strategy script over options on these inputs."""
    return qb.option_strategy(
        inputs.underlying,
        inputs.chain,
        inputs.terms,
        inputs.settlements,
        script=script,
        facts=inputs.facts,
        **callbacks,
    )
