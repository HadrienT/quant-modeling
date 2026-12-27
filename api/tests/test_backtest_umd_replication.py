"""The momentum script of quant-backtest against the Fama-French `UMD` factor
(B12 acceptance, ~/quant-backtest/blueprint/wp/B12-reference-signals.md §5;
issue #674).

The script with the factor's parameters (prior 2-12 months, top and bottom
30 %, monthly) runs on the S&P 500 members, read by the same point-in-time
path as the `/backtest` route (`engine._read`, universe `sp500`), and its
monthly returns over cash are correlated with `UMD` (dataset `momentum` of
`factors.french_daily`, compounded over each calendar month).

Only a positive correlation is asserted. 500 large caps, equal-weighted, are
not French's universe (NYSE breakpoints over all of CRSP, value-weighted within
size groups), so no level can be required of them. Measured on 2026-12-16 with
quantbacktest ebba5aa, prices of 2000-01-03 to 2026-10-30, 308 months
(2001-03 to 2026-10, none missing), in 20 to 26 s (16 to 18 s of them reading
the database):

    full period   0.912
    2001-2009     0.936   (106 months)
    2010-2019     0.873   (120 months)
    2020-2026     0.893   (82 months)

The mean returns differ although the correlation is high: -3.5 % a year over
cash for the replication, +2.7 % for `UMD` over the same months (volatilities
15.7 % and 16.0 %).

Survivorship convention: membership is historical (`prices.sp500_membership`,
each ticker held only on the days it is a member), but a member is in the
universe only if `prices.raw_daily` has its prices, and delisted companies have
none: delistings are not handled (HadrienT/quant-backtest#9). 535 of the 1215
tickers that were members at some point since 2000 have prices, 186 of the 492
members of January 2000. The prices start on 2000-01-03, so the run starts
there rather than in 1996 as the issue asks.

Borrow fee: 17 basis points a year, the value-weighted fee of general
collateral stocks, which S&P 500 constituents almost always are (D'Avolio 2002,
"The Market for Borrowing Stock", p. 3).

Needs the data-ingest database and a quantbacktest wheel with strategy scripts
(B12, quant-backtest ebba5aa or later, pinned in api/quantbacktest.pin since
#674): skipped without either. CI has the wheel but no PGHOST, so it skips.
"""

from __future__ import annotations

import os
from datetime import date

import numpy as np
import pytest

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

from api.app import db  # noqa: E402
from api.app.backtest import engine, market  # noqa: E402
from api.app.backtest import schemas as s  # noqa: E402

UMD_SCRIPT = """strategy "UMD replication"
universe sp500_members
schedule rebalance monthly
signal mom = momentum(lookback=12m, skip=1m)
portfolio long_short(mom, long=top 30%, short=bottom 30%)
"""

#: D'Avolio (2002, p. 3): general collateral, value-weighted mean fee.
BORROW_FEE = 0.0017
START = date(2000, 1, 3)  # first day of prices.raw_daily
END = date(2026, 10, 30)


def _monthly(dates: np.ndarray, daily: np.ndarray) -> dict:
    months = dates.astype("datetime64[M]")
    return {
        m: float(np.prod(1.0 + daily[months == m]) - 1.0) for m in np.unique(months)
    }


@pytest.mark.skipif(
    not hasattr(qb, "run_strategy"),
    reason="the installed quantbacktest has no strategy scripts (B12)",
)
@pytest.mark.skipif(not os.getenv("PGHOST"), reason="no data-ingest database")
def test_momentum_script_correlates_positively_with_umd():
    try:
        inputs = engine._read(
            s._Window(
                universe="sp500",
                start=START,
                end=END,
                initial_capital=1e6,
                proportional_cost_bps=0,
            ),
            0,
        )
        rows = db.french_first_vintage("momentum", START, END)
    except db.StoreUnavailable as exc:
        pytest.skip(f"data-ingest database unreachable: {exc}")

    m = inputs.market
    tables = inputs.tables
    result = qb.run_strategy(
        UMD_SCRIPT,
        m.dates,
        m.close,
        initial_capital=1e6,
        open=tables["open"],
        high=tables["high"],
        low=tables["low"],
        volume=tables["volume"],
        cash_rate=tables["cash_rate"],
        borrow_rate=qb.period_rates(
            m.dates, np.full(len(m.dates), BORROW_FEE), basis=market.CASH_BASIS
        ),
        dividends=tables["dividends"],
        splits=tables["splits"],
        universes={"sp500_members": inputs.universe},
        allow_short=True,
    )

    value = result["strategy"]["value"]
    excess = value[1:] / value[:-1] - 1.0 - inputs.cash_rate[1:]
    ours = _monthly(m.dates[1:], excess)
    # The month of the first decision is partly in cash: from the next one.
    first = np.datetime64(result["first_decision"], "M") + np.timedelta64(1, "M")

    umd_rows = [(d, v) for d, f, v in rows if f == "UMD"]
    umd = _monthly(
        np.array([d for d, _ in umd_rows], dtype="datetime64[D]"),
        np.array([v for _, v in umd_rows]) / 100.0,  # percent → decimal
    )
    months = sorted(k for k in ours if k >= first and k in umd)
    a = np.array([ours[k] for k in months])
    b = np.array([umd[k] for k in months])
    correlation = float(np.corrcoef(a, b)[0, 1])
    print(f"UMD replication: {len(months)} months, correlation {correlation:.3f}")
    assert correlation > 0.0
