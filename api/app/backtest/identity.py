"""What a backtest trial is, by name (issues #623, #765).

Two names, because two readers need different ones:

- the **strategy fingerprint**, the wheel's `validate_strategy()` on the
  strategy script (`script()` writes that of a configuration). quant-trading
  computes the same one with its own wheel when it registers a promoted
  strategy, so nothing is added to it here;
- the **trial fingerprint**, the strategy fingerprint and the tickers it ran
  on. A script on `universe all` trades whatever tickers the request hands
  it, and its text does not name them: the same script on two ticker lists is
  one strategy and two experiments. The S&P 500 membership has a name in the
  script (`sp500_members`), so there the strategy fingerprint says it all.

The trial fingerprint is computed from two columns of the ledger row, the
strategy fingerprint and the request, both under the row's hash: it needs no
column of its own, rows recorded before #765 have one too, and the hash chain
is untouched.
"""

from __future__ import annotations

from typing import Any

import quantbacktest as qb

from ..valuation import value_hash
from . import schemas as s

#: The script language's name of the S&P 500 membership table; the
#: universe a run reads is handed to the engine under this name.
SP500_UNIVERSE = "sp500_members"


def _percent(fraction: float) -> str:
    # 12 significant digits: a cap typed as 0.07 is written 7%, not
    # 7.000000000000001%; 7% is read back as 0.07, the double of the request.
    return f"{format(fraction * 100.0, '.12g')}%"


def script(config: s.Configuration, window: s._Window) -> str:
    """The strategy script of a configuration (B11 §3), equivalent to the
    `run_allocation` call `engine.allocate` makes."""
    rebalance = (
        "monthly" if config.rebalance == "monthly" else f"every({config.rebalance}d)"
    )
    arguments = f"window={config.lookback}d"
    if config.method in s.BOUNDED_METHODS:
        arguments += f", max_weight={_percent(config.max_weight)}"
    universe = SP500_UNIVERSE if window.universe == "sp500" else "all"
    cost = format(window.proportional_cost_bps, ".12g")
    return (
        f'strategy "{config.method} {config.lookback}d"\n'
        f"universe {universe}\n"
        f"schedule rebalance {rebalance}, execute {window.timing}\n"
        f"portfolio {config.method}({arguments})\n"
        f"costs proportional({cost}bp)\n"
    )


def fingerprint(text: str) -> str:
    checked = qb.validate_strategy(text)
    if not checked["ok"]:
        # A configuration the request model accepted always writes a valid
        # script; an error here is a bug of `script()`, not of the request.
        raise RuntimeError(
            f"the strategy script does not validate: {checked['errors']}"
        )
    return str(checked["fingerprint"])


def strategy_document(config: s.Configuration, window: s._Window) -> dict[str, str]:
    """What a report's identity says of the strategy it is the report of
    (issue #768): the script, its fingerprint and the engine's read-back. A
    configuration is run by `run_allocation`, and this script is the same run
    to the bit (B11 §7), so a frozen report names the strategy as the ledger,
    the promotion package and quant-trading do."""
    text = script(config, window)
    return {
        "text": text,
        "fingerprint": fingerprint(text),
        "read_back": str(qb.validate_strategy(text)["read_back"]),
    }


def universe_tickers(request: dict[str, Any]) -> list[str]:
    """The tickers a recorded request named, sorted: the order they were
    typed in is not another experiment. Empty when the script itself names
    the universe. An option run names the root it traded, SPX or SPXW: a
    script says `underlying SPX` for both (issue #1045)."""
    if "root" in request:
        return [str(request["root"])]
    return sorted(str(t) for t in request.get("tickers") or [])


def trial_fingerprint(strategy_fingerprint: str, request: dict[str, Any]) -> str:
    tickers = universe_tickers(request)
    if not tickers:
        return strategy_fingerprint
    # Bare hexadecimal digits, as the wheel's fingerprints.
    return value_hash(
        {"strategy": strategy_fingerprint, "tickers": tickers}
    ).removeprefix("sha256:")
