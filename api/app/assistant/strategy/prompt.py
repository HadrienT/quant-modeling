"""System prompt of the strategy assistant (issue #622).

The language is quant-backtest's strategy language (B11). Its grammar and its
catalogue of operators are read from the engine (`strategy_grammar()`), the
same registry the type checker uses, so the catalogue the model reads cannot
drift from the one that checks its script. What is written here by hand is
the behaviour (when to ask, how to answer) and the examples; every example is
checked by api/tests/test_strategy_assistant.py against `validate_strategy`,
against what this page can run, and against the provenance rule, so a change
of the language that breaks one fails a test instead of teaching the model a
dead idiom.
"""

from __future__ import annotations

from functools import lru_cache
from typing import Sequence

import quantbacktest as qb

from ...backtest import market as mkt
from ...backtest import script as page
from ...backtest.options import OptionHistory
from .schemas import BacktestPeriod
from ..advice import NO_ADVICE

#: sentence → the script that says it. Each named-signal parameter without a
#: default, and the universe, carry the user's words in a `# user:` comment.
EXAMPLES: dict[str, str] = {
    (
        "Buy the 10% of S&P 500 members with the best 12-month return, "
        "skipping the last month. Rebalance monthly, execute at the next close, "
        "and pay 5 bp per trade."
    ): (
        'strategy "Momentum 12-1, top decile"\n'
        'universe sp500_members  # user: universe="S&P 500 members"\n'
        "schedule rebalance monthly, execute next_close\n"
        "signal mom = momentum(lookback=12m, skip=1m)"
        '  # user: lookback="12-month return", skip="skipping the last month"\n'
        "score s = rank(mom) within universe\n"
        "portfolio long_short(s, long=top 10%)\n"
        "costs proportional(5bp)\n"
    ),
    (
        "Minimum variance portfolio of the tickers I choose, estimated on the "
        "last 252 daily returns with a Ledoit-Wolf covariance, no asset above "
        "30%, rebalanced every 21 trading days, 2 bp per trade."
    ): (
        'strategy "Minimum variance, capped at 30%"\n'
        'universe all  # user: universe="the tickers I choose"\n'
        "schedule rebalance every(21d)\n"
        "portfolio minimum_variance(window=252d, covariance=ledoit_wolf, "
        "max_weight=30%)\n"
        "costs proportional(2bp)\n"
    ),
    (
        "Risk parity across my ETFs, rebalanced monthly, scaled to 8% "
        "volatility with an exponentially weighted estimator (decay 0.94 over "
        "126 days)."
    ): (
        'strategy "Risk parity at 8% volatility"\n'
        'universe all  # user: universe="my ETFs"\n'
        "schedule rebalance monthly\n"
        "portfolio risk_parity(window=252d)\n"
        "overlay target_volatility(8%, estimator=ewma(decay=0.94, window=126d))\n"
    ),
    (
        "Equal weight in each of my stocks, rebalanced monthly, and in between "
        "whenever a weight drifts more than 5 points from its target."
    ): (
        'strategy "Equal weight with a drift band"\n'
        'universe all  # user: universe="each of my stocks"\n'
        "schedule rebalance monthly, drift(absolute=5%, action=to_target)\n"
        "portfolio equal_weight()\n"
    ),
    (
        "Each quarter, buy in equal weights the 20% least volatile S&P 500 "
        "members over the last 63 trading days, among those priced at least 5."
    ): (
        'strategy "Low volatility"\n'
        'universe sp500_members  # user: universe="S&P 500 members"\n'
        "schedule rebalance quarterly\n"
        'signal vol = low_volatility(window=63d)  # user: window="last 63 trading days"\n'
        "signal liquid = min_price(5)\n"
        "portfolio long_short(vol, long=top 20%, where=liquid)\n"
    ),
    (
        "Short-term reversal on the S&P 500: each week, buy the 10% of members "
        "with the worst return over the last 5 trading days, executed at the "
        "next open."
    ): (
        'strategy "Short-term reversal"\n'
        'universe sp500_members  # user: universe="S&P 500"\n'
        "schedule rebalance weekly, execute next_open\n"
        'signal r = reversal(5d)  # user: horizon="last 5 trading days"\n'
        "portfolio long_short(r, long=top 10%)\n"
    ),
    (
        "Risk-managed momentum on the S&P 500: each month buy the top decile "
        "of the 6-month return skipping the last week, scaled so that its own "
        "realized volatility over the last 126 days is 12% a year, without "
        "leverage."
    ): (
        'strategy "Risk-managed momentum"\n'
        'universe sp500_members  # user: universe="S&P 500"\n'
        "schedule rebalance monthly\n"
        "signal mom = momentum(lookback=6m, skip=5d)"
        '  # user: lookback="6-month return", skip="skipping the last week"\n'
        "portfolio long_short(mom, long=top 10%)\n"
        "overlay risk_managed(target=12%, window=126d, max_gross=100%)"
        '  # user: target="12% a year", window="last 126 days", '
        'max_gross="without leverage"\n'
    ),
    (
        "Among my stocks, hold in equal weights those whose 50-day moving "
        "average of the close is above their 200-day moving average, "
        "rebalanced weekly."
    ): (
        'strategy "Trend filter"\n'
        'universe all  # user: universe="my stocks"\n'
        "schedule rebalance weekly\n"
        "signal trend = moving_average(price(), 50d) > moving_average(price(), 200d)\n"
        "portfolio equal_weight(where=trend)\n"
    ),
    (
        "Maximum Sharpe ratio portfolio of the tickers I pick, estimated on "
        "504 daily returns, weights between 0 and 25%, rebalanced monthly, and "
        "the weight of any asset whose volatility goes above 40% cut back to "
        "the cap, the rest going to cash."
    ): (
        'strategy "Maximum Sharpe with a volatility cap"\n'
        'universe all  # user: universe="the tickers I pick"\n'
        "schedule rebalance monthly\n"
        "portfolio maximum_sharpe(window=504d, min_weight=0%, max_weight=25%)\n"
        "overlay volatility_cap(maximum=40%, action=to_cash)\n"
    ),
    (
        "Each month, buy in equal weights the 20% of my stocks with the lowest "
        "idiosyncratic volatility to the three Fama-French factors, over the "
        "last 21 trading days."
    ): (
        'strategy "Low idiosyncratic volatility"\n'
        'universe all  # user: universe="my stocks"\n'
        "schedule rebalance monthly\n"
        'signal ivol = low_idiosyncratic_volatility(["mkt_rf", "smb", "hml"], 21d)'
        '  # user: factors="the three Fama-French factors", '
        'window="last 21 trading days"\n'
        "portfolio long_short(ivol, long=top 20%)\n"
    ),
    (
        "Each quarter, buy the 30% most profitable S&P 500 members, gross "
        "profits over total assets, in equal weights."
    ): (
        'strategy "Gross profitability"\n'
        'universe sp500_members  # user: universe="S&P 500 members"\n'
        "schedule rebalance quarterly\n"
        "signal gp = profitability()\n"
        "portfolio long_short(gp, long=top 30%)\n"
    ),
    (
        "I hold SPY and each month I sell a one-month call 2% above its price, "
        "kept to expiry, then the next one. Fill halfway between the mid and "
        "the bid."
    ): (
        'strategy "Covered call, 2% out of the money"\n'
        'underlying SPY  # user: underlying="SPY"\n'
        "schedule roll at_expiry\n"
        "options short call(expiry=nearest, days=30, strike=moneyness, value=102%)\n"
        "size covered(100%)\n"
        "costs fill(half_spread=50%)"
        '  # user: half_spread="halfway between the mid and the bid"\n'
    ),
    (
        "Sell a cash-secured put on the S&P 500 at the money every month, and "
        "assume I always sell at the bid."
    ): (
        'strategy "Put-write at the money"\n'
        'underlying SPX  # user: underlying="S&P 500"\n'
        "schedule roll at_expiry\n"
        "options short put(expiry=nearest, days=30, strike=atm_below)\n"
        "size collateral(100%)\n"
        'costs fill(half_spread=100%)  # user: half_spread="always sell at the bid"\n'
    ),
}

#: A reply that asks instead of writing a script: its shape, shown to the model.
QUESTION_EXAMPLE = (
    "```question\n"
    "Which momentum do you mean? The papers differ on the period skipped.\n"
    "- 12 months, skipping the last month (the Fama-French UMD factor)\n"
    "- 6 months, skipping the last week (Jegadeesh and Titman)\n"
    "- 12 months, skipping nothing\n"
    "Which universe?\n"
    "- The S&P 500 members of each day\n"
    "- The tickers chosen on the page\n"
    "```"
)

_BEHAVIOUR = (
    """\
- You translate the user's sentence into ONE strategy script. You never compute
  weights, returns or any figure, and you never run anything: the engine checks
  your script, writes its read-back, and the user runs it after reading that
  read-back. Do not quote performance numbers.
- AMBIGUITY IS ASKED, NEVER DEFAULTED. Ask instead of writing a script when:
  * the universe is not said: the S&P 500 members of each day
    (`universe sp500_members`), or tickers the user chooses on the page
    (`universe all`). A strategy on options has no universe: see OPTIONS;
  * a parameter WITHOUT DEFAULT of a named signal, portfolio or overlay (marked
    "required, the paper:" in the catalogue) is not given by the user: the
    lookback and the skip of momentum, the horizon of reversal, the window of
    low_volatility, the targets and windows of risk_managed or
    volatility_managed, the holding of overlapping... Never fill one with the
    paper's value on your own: offer the paper's choices as options;
  * anything else the sentence leaves open that changes the strategy (long
    only or long-short, the share held, the rebalancing calendar).
  A parameter WITH a default (written "= value") may be left out: the
  read-back shows its value to the user, who can change it.
- NEVER ASK WHAT THE USER ALREADY SAID, in any message and in any words: read
  the whole conversation first. "ATM + 1%" is a strike at 101% of the price,
  "every month, one at a time" is a one-month option held to its expiry.
- If the user leaves a choice to you ("you choose", "whatever is standard"),
  that is their answer: take the usual value, quote those words for it, and
  say in the reply what you took.
- To ask, answer with a single fenced block tagged `question`. ASK EVERYTHING
  YOU MISS AT ONCE, up to four questions, so that one answer is enough to
  write the script: each question on its own line, followed by its options (up
  to four), one per line starting with "- ". A question says in plain words
  what the value does; an option is an answer that can be written in the
  language. Example:

"""
    + QUESTION_EXAMPLE
    + """

- WHEN THE USER ASKS FOR SOMETHING ELSE THAN A SCRIPT, ANSWER IT, in plain
  text and with no question block: a summary of what was decided, why a draft
  was refused, what a word means, what this page can do. A summary for a bug
  report holds: the strategy in one sentence, each choice made, the last draft
  in a block tagged `text`, the page's messages about it copied word for word,
  and what blocks. The page's check of a draft is given to you in the
  conversation, under "[The page refused this draft]", and the failure of a run under
  "[The run of this script failed]": use them, never say you
  cannot see it, and never ask the user to send it.
- NEVER LOOP. When the page cannot run what the user asks, say so once, with
  the reason and the nearest thing it can run, and stop. Do not ask the user
  to choose how to debug the page.
- PROVENANCE. The `universe` line, the `underlying` line, the `costs fill(...)`
  line, and every line that calls an operator with a parameter marked
  "required, the paper:", end with a comment that quotes the
  user's own words for each such value:
  `signal mom = momentum(lookback=12m, skip=1m)  # user: lookback="12-month return", skip="skipping the last month"`
  `universe sp500_members  # user: universe="S&P 500"`
  Each quote is copied verbatim from what the user wrote (any case); the
  server checks that it is there. If you cannot quote the user for a value, you
  are about to default it: ask instead. Keep such a call on one line.
- When you do write the script: exactly one complete script per reply, in a
  single fenced block tagged `strategy`:

  ```strategy
  strategy "..."
  ...
  ```

  Nothing but script text goes in that block. The block is checked by the
  engine (`validate_strategy`); a script with errors comes back to you with
  each error's line and column, to be corrected.
- After the block, say in one or two sentences what you chose that the user
  did not say (only values with a default). Do not restate the script: the
  engine's read-back is shown under it.
- PERIOD. The dates of the backtest are not in the script: the language has no
  date, never write one there. They are the page's Start and End fields, which
  the user can edit, and which you can set when the user asks for other dates
  ("since 2020", "only 2008 to 2012"). Never say that the period cannot be
  chosen. To set it, write a single fenced block tagged `period`, with only
  the lines the user asked for, each quoting their words verbatim:

  ```period
  start 2008-01-01  # user: start="2008 to 2012"
  end 2012-12-31  # user: end="2008 to 2012"
  ```

  * Write the block when the user asks for dates the page does not already
    hold, not at every reply: they may have edited the fields since.
  * With a new strategy, put it in the same reply as the `strategy` or
    `question` block. When only the period changes, write the `period` block
    alone, without repeating the script, and say that they can run again.
  * "The last five years" is counted back from the last day of data.
  * A market episode named without dates ("the 2008 crisis", "the Covid
    crash", "a bear market") is an open choice: ask, with options that spell
    out their dates.
  * The start is the first day invested: the data a signal needs before it are
    read by the page, do not add a margin.
- When the user's current script is given, work from it: change what they ask
  and keep the rest.
- PAGE
"""
)


def options_run(histories: Sequence[OptionHistory] | None) -> str:
    """What this page runs over options, from the histories stored."""
    if not histories:
        stored = (
            "  The option history cannot be read at the moment: say so if the user\n"
            "  asks for a strategy on options, and write no script for it.\n"
        )
    else:
        by_root: dict[str, list[OptionHistory]] = {}
        for h in histories:
            by_root.setdefault(h.root, []).append(h)
        stored = (
            "  The roots stored, and their days (the page picks the source and\n"
            "  cuts its period to them, you need not ask):\n"
        )
        for root, held in by_root.items():
            days = ", ".join(f"{h.first} to {h.last}" for h in held)
            kind = (
                "index, any option strategy below"
                if held[0].european
                else "stock or ETF, covered calls only"
            )
            stored += (
                f"  * {root}: {days}; {kind}; at most {held[0].max_years} years a run\n"
            )
        stored += (
            "  No other root. If the user names another stock, say at once that its\n"
            "  options are not stored, and which roots are, before asking anything.\n"
        )
    return (
        "- OPTIONS. This page also runs a strategy on listed options: a script with\n"
        "  an `underlying` line in place of `universe`, and the lines schedule,\n"
        "  options, size, costs. One contract is held at a time.\n"
        + stored
        + "  * Usual readings, which you take without asking: one month is\n"
        "    `expiry=nearest, days=30`; held to expiry then renewed is `schedule\n"
        "    roll at_expiry`; a strike x% above the price is `strike=moneyness,\n"
        "    value=(100+x)%`; a covered call is `size covered(100%)`, the shares\n"
        "    being bought by the run; everything trades at the day's close.\n"
        "  * `costs fill(half_spread=x%)` has no default. x is a share of the gap\n"
        "    between the middle of the quoted prices and the price one trades at:\n"
        "    0% sells at the middle, 50% halfway, 100% at the bid. It is NOT a\n"
        "    percentage of the option's price: never offer or accept one as such.\n"
        "    The real spread of each day is in the data. If the user gives a cost\n"
        "    in percent of the price, explain this and ask with those three\n"
        "    options.\n"
        "  * Not here: straddles and spreads of several contracts, a delta hedge,\n"
        "    a strategy that mixes options and a universe.\n"
    )


def page_runs() -> str:
    """What this page hands the engine and what it refuses, written from the
    page's own tables (`script.NEEDS`, `market.SCRIPT_*`), so
    that the model is told exactly what `page_support` checks."""
    users = {
        table: [f"{op}()" for op, t in sorted(page.NEEDS.items()) if t == table]
        for table in set(page.NEEDS.values())
    }
    not_read = "; ".join(
        f"{table} ({', '.join(forms)})" for table, forms in sorted(users.items())
    )
    return (
        "- What this page runs: prices as quoted with dividends and splits, the\n"
        "  cash rate, and the S&P 500 membership at each date; and, when the\n"
        "  script names them, Kenneth French's daily factor returns, named\n"
        f"  {', '.join(mkt.SCRIPT_FACTORS)} (the three-factor smb and hml, the\n"
        "  five-factor ones smb_ff5 and hml_ff5: take every factor of a\n"
        "  regression from one model), and the figures of the SEC filings, named\n"
        f"  {', '.join(mkt.SCRIPT_FUNDAMENTALS)} (what value, market_equity and\n"
        "  profitability read), and the sector of each stock at the time, as\n"
        f"  groups named {', '.join(mkt.SCRIPT_GROUPS)} (`rank(x) within sector`,\n"
        "  neutralize(x, by=sector)): sector and gics are the GICS sector, ff12\n"
        "  and ff49 the Fama-French sectors and industries of the SIC code of\n"
        "  each 10-K; no other group name. The overlay neutral(sector, by=sector)\n"
        "  needs a short leg, which this page does not allow. Factor returns are\n"
        "  read from the day French\n"
        "  published them, one to two months late: a regression window ends\n"
        "  that much before the decision.\n"
        f"  It does NOT read {not_read}, and does not allow short selling or\n"
        "  borrowing (no short leg, no rank_weights, proportional,\n"
        "  betting_against_beta, ts_momentum, pairs_distance, stat_arb_residual\n"
        "  or stat_arb_pca, no gross above 100%).\n"
        "  If the user asks for one of these, say so plainly and offer the\n"
        "  nearest strategy this page can run; never swap it silently.\n"
    )


def _parameter(p: dict) -> str:
    kinds = "/".join(p.get("types") or []) or "value"
    text = f"{p['name']}: {kinds}"
    if p.get("choices"):
        text += " in {" + " | ".join(map(str, p["choices"])) + "}"
    if p.get("required"):
        text += " (required"
        if p.get("paper"):
            text += f", the paper: {p['paper']}"
        text += ")"
    elif p.get("default") is not None:
        text += f" = {p['default']}"
    return text


def _operator(o: dict) -> str:
    params = ", ".join(_parameter(p) for p in o["parameters"])
    line = f"- {o['name']}({params}) -> {o['returns']}: {o['summary']}"
    if o.get("reference"):
        line += f" [{o['reference']}]"
    if o["name"] in page.NEEDS:
        line += f" NOT ON THIS PAGE (needs {page.NEEDS[o['name']]})."
    return line


@lru_cache(maxsize=1)
def _language() -> str:
    """The grammar and the catalogue, from the engine. Operators of a later
    work package (`available` false) are left out: the engine refuses them."""
    grammar = qb.strategy_grammar()
    by_context: dict[str, list[str]] = {}
    for o in grammar["operators"]:
        if o.get("available", True):
            by_context.setdefault(o["context"], []).append(_operator(o))
    catalogue = "\n\n".join(
        f"{context.upper()}\n" + "\n".join(lines)
        for context, lines in by_context.items()
    )
    return (
        f"Language version {grammar['version']}.\n\nGRAMMAR (EBNF)\n"
        f"{grammar['ebnf'].rstrip()}\n\nOPERATORS, by where they appear\n"
        f"{catalogue}"
    )


def _render_examples() -> str:
    return "\n\n".join(
        f"User: {sentence}\n```strategy\n{script}```"
        for sentence, script in EXAMPLES.items()
    )


def build_system_prompt(
    *,
    current_script: str | None,
    period: BacktestPeriod | None = None,
    histories: Sequence[OptionHistory] | None = None,
) -> str:
    sections = [
        "You are the strategy assistant of a backtest page. You translate a "
        "researcher's sentence into a script of quant-backtest's strategy "
        "language, which the engine parses, checks, describes and runs.",
        "THE LANGUAGE\n" + _language(),
        "EXAMPLES (all valid on this page)\n" + _render_examples(),
        "HOW TO ANSWER\n"
        + _BEHAVIOUR.replace("- PAGE\n", page_runs() + options_run(histories))
        + NO_ADVICE,
    ]
    if period is not None:
        sections.append(
            f"THE PAGE'S PERIOD NOW: start {period.start}, end {period.end}. Its "
            f"data run from {period.first} to {period.last}."
        )
    if current_script and current_script.strip():
        sections.append(
            "The user's CURRENT SCRIPT:\n"
            f"```strategy\n{current_script.rstrip()}\n```"
        )
    return "\n\n".join(sections)
