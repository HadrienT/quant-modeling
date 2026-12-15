"""SPY's own short-end implied vol against SPX and XSP, day by day (issue #393).

WP 31 §5.8 saw SPY 1.5-3 vol points above SPXW under a month on 2026-11-26,
the only day SPX was stored then. This rereads every day the data-ingest
Postgres now holds for SPY, ^SPX (roots SPX and SPXW) and ^XSP, on the raw
`options.chain_iv` quotes: |k| < 0.01, no fit, expiries under 31 days,
quotes whose expiry was accepted and whose IV exists (flags 32 and 64 off).

For each (day, expiry) present on SPY and on SPXW, it reports:

  otm          median IV of the out-of-the-money quotes (flag 128 off), what a
               surface fit sees: puts below the forward, calls above.
  pair         median over strikes quoted on both sides of (IV_call + IV_put) / 2:
               a forward error moves the call's and the put's IV by opposite
               amounts, so the average cancels it to first order.
  put, call    the same median on one side only.
  cp           SPY's median IV_put - IV_call at the same strike.
  fwd bp       SPY: (parity forward - carry forward) / forward, in bp. The
               carry forward (the one SPY's IVs are computed on) uses the
               16:00 close; the parity forward is read off the options, which
               trade to 16:15 and are captured at 16:20 New York.
  cp_pred      the put-call gap that forward gap alone would give near the
               money: -(F_parity - F_carry) * DF / vega (Black, N(d1) ~ 1/2 on
               each side).
  spx bp       SPX's ln(F_parity DF / S_close) on the same expiry, in bp: the
               index's move from its 16:00 close to the options' 16:15 close
               (plus a few days of dividends, under 1 bp).
  half-spread  median (ask - bid) / 2 / vega, in vol points.
  age h        median hours between the quote's last trade and the 16:00 close
               (negative: traded after it), from options.chain_snapshot.

Read only: the session runs with default_transaction_read_only. Connection
from the PG* variables (PGHOST, PGPORT, PGDATABASE, PGUSER, PGPASSWORD); on
the server, outside Docker: PGHOST=127.0.0.1 PGPORT=5433 with the password
of ~/quant-modeling/.env.

    PGHOST=127.0.0.1 PGPORT=5433 PGPASSWORD=... \\
        .venv/bin/python benchmarks/spy_vs_spx_short_end.py [--csv out.csv]
"""

from __future__ import annotations

import argparse
import os

import numpy as np
import pandas as pd
import psycopg

K_MAX = 0.01
MAX_DAYS = 31
BUCKETS = [(0, 7), (7, 14), (14, 21), (21, 31)]
EXCLUDE = 32 | 64  # expiry_rejected, iv_failed
NOT_OTM = 128

QUOTES = """
select c.date, c.ticker, c.root, c.expiry, c.option_type, c.strike, c.ttm,
       c.bid, c.ask, c.implied_vol, c.vega, c.log_moneyness, c.flags,
       s.last_trade_date
from options.chain_iv c
left join options.chain_snapshot s
  using (date, ticker, expiry, root, option_type, strike)
where c.ticker in ('SPY', '^SPX', '^XSP')
  and c.date >= (select min(date) from options.chain_iv_loads where ticker = '^SPX')
  and abs(c.log_moneyness) < %(kmax)s
  and c.implied_vol is not null
  and (c.flags & %(excl)s) = 0
  and c.expiry - c.date <= %(days)s
"""

EXPIRIES = """
select e.date, e.ticker, e.root, e.expiry, e.ttm, e.forward, e.parity_forward,
       e.spot, e.discount, l.valuation_time
from options.chain_iv_expiries e
join options.chain_iv_loads l using (ticker, date)
where e.ticker in ('SPY', '^SPX')
  and e.status = 'accepted'
  and e.expiry - e.date <= %(days)s
"""


def connect() -> psycopg.Connection:
    return psycopg.connect(
        host=os.environ.get("PGHOST", "127.0.0.1"),
        port=int(os.environ.get("PGPORT", "5433")),
        dbname=os.environ.get("PGDATABASE", "dataingest"),
        user=os.environ.get("PGUSER", "dataingest"),
        password=os.environ.get("PGPASSWORD", ""),
        options="-c default_transaction_read_only=on",
    )


def load() -> tuple[pd.DataFrame, pd.DataFrame]:
    params = {"kmax": K_MAX, "excl": EXCLUDE, "days": MAX_DAYS}
    with connect() as conn:
        return frame(conn, QUOTES, params), frame(conn, EXPIRIES, params)


def frame(conn: psycopg.Connection, sql: str, params: dict) -> pd.DataFrame:
    with conn.cursor() as cur:
        cur.execute(sql, params)
        return pd.DataFrame(cur.fetchall(), columns=[d.name for d in cur.description])


def per_expiry(q: pd.DataFrame, e: pd.DataFrame) -> pd.DataFrame:
    q = q.copy()
    q["half_spread_pt"] = 100 * (q.ask - q.bid) / 2 / q.vega
    close = pd.to_datetime(q.date).dt.tz_localize("America/New_York") + pd.Timedelta(
        hours=16
    )
    q["age_h"] = (close - q.last_trade_date).dt.total_seconds() / 3600

    def stats(g: pd.DataFrame) -> pd.Series:
        otm = g[(g["flags"] & NOT_OTM) == 0]
        piv = g.pivot_table(
            index="strike", columns="option_type", values="implied_vol"
        ).dropna()
        has_both = {"call", "put"} <= set(piv.columns)
        return pd.Series(
            {
                "ttm": g.ttm.iloc[0],
                "otm": otm.implied_vol.median(),
                "pair": (
                    ((piv.call + piv.put) / 2).median()
                    if has_both and len(piv)
                    else np.nan
                ),
                "put": g[g.option_type == "put"].implied_vol.median(),
                "call": g[g.option_type == "call"].implied_vol.median(),
                "cp": (
                    (piv.put - piv.call).median() if has_both and len(piv) else np.nan
                ),
                "vega": g.vega.median(),
                "half_spread": g.half_spread_pt.median(),
                "age_h": g.age_h.median(),
                "n": len(g),
            }
        )

    roots = (
        q.groupby(["date", "root", "expiry"])
        .apply(stats, include_groups=False)
        .reset_index()
    )
    w = roots.pivot_table(index=["date", "expiry"], columns="root").sort_index()
    w.columns = [f"{v}_{r}" for v, r in w.columns]
    w = w.reset_index()
    w = w[w["otm_SPY"].notna() & w["otm_SPXW"].notna()]
    w["days"] = (pd.to_datetime(w.expiry) - pd.to_datetime(w.date)).dt.days
    for v in ("otm", "pair", "put", "call"):
        w[f"spy_{v}"] = 100 * (w[f"{v}_SPY"] - w[f"{v}_SPXW"])
        if f"{v}_XSP" in w:
            w[f"xsp_{v}"] = 100 * (w[f"{v}_XSP"] - w[f"{v}_SPXW"])
    w["spy_cp"] = 100 * w["cp_SPY"]

    spy = e[e.ticker == "SPY"].set_index(["date", "expiry"])
    spx = e[(e.ticker == "^SPX") & (e.root == "SPXW")].set_index(["date", "expiry"])
    w = w.set_index(["date", "expiry"])
    w["fwd_bp"] = 1e4 * (spy.parity_forward - spy.forward) / spy.forward
    w["cp_pred"] = (
        -100 * (spy.parity_forward - spy.forward) * spy.discount / w["vega_SPY"]
    )
    w["spx_bp"] = 1e4 * np.log(spx.forward * spx.discount / spx.spot)
    return w.reset_index()


def bucketed(w: pd.DataFrame) -> pd.DataFrame:
    rows = []
    for (date,), g in w.groupby(["date"]):
        for lo, hi in BUCKETS:
            b = g[(g.days > lo) & (g.days <= hi)] if lo else g[g.days <= hi]
            if b.empty:
                continue
            rows.append(
                {
                    "date": date,
                    "days": f"{lo}-{hi}",
                    "n_exp": len(b),
                    "SPY-SPXW otm": b.spy_otm.median(),
                    "SPY-SPXW pair": b.spy_pair.median(),
                    "SPY-SPXW put": b.spy_put.median(),
                    "SPY-SPXW call": b.spy_call.median(),
                    "XSP-SPXW otm": b.get("xsp_otm", pd.Series(dtype=float)).median(),
                    "SPY cp": b.spy_cp.median(),
                    "cp_pred": b.cp_pred.median(),
                    "fwd bp": b.fwd_bp.median(),
                    "spx bp": b.spx_bp.median(),
                    "SPY half-spr": b.half_spread_SPY.median(),
                    "SPXW half-spr": b.half_spread_SPXW.median(),
                    "SPY age h": b.age_h_SPY.median(),
                    "SPXW age h": b.age_h_SPXW.median(),
                }
            )
    return pd.DataFrame(rows)


def markdown(df: pd.DataFrame, index: bool = True) -> str:
    """A GitHub table, without pandas' optional tabulate."""
    df = df.reset_index() if index else df
    cells = [[str(c) for c in df.columns]]
    for row in df.itertuples(index=False):
        cells.append(
            [
                "" if pd.isna(v) else f"{v:.2f}" if isinstance(v, float) else str(v)
                for v in row
            ]
        )
    lines = ["| " + " | ".join(r) + " |" for r in cells]
    lines.insert(1, "|" + "---|" * len(df.columns))
    return "\n".join(lines)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--csv", help="write the per-expiry table here")
    args = ap.parse_args()
    q, e = load()
    w = per_expiry(q, e)
    if args.csv:
        w.to_csv(args.csv, index=False)
    b = bucketed(w)
    pd.set_option("display.width", 250)
    pd.set_option("display.max_columns", 30)
    pd.set_option("display.max_rows", 200)
    print("Per day and bucket of days to expiry, vol points (bp for the forwards):")
    print(markdown(b, index=False))
    print("\nAll days, per bucket (median over expiries):")
    agg = w.assign(
        bucket=pd.cut(
            w.days, [0, 7, 14, 21, 31], labels=[f"{a}-{c}" for a, c in BUCKETS]
        )
    )
    summary = agg.groupby("bucket", observed=True).agg(
        n_exp=("days", "size"),
        spy_otm=("spy_otm", "median"),
        spy_pair=("spy_pair", "median"),
        spy_put=("spy_put", "median"),
        spy_call=("spy_call", "median"),
        xsp_otm=("xsp_otm", "median"),
        spy_cp=("spy_cp", "median"),
        cp_pred=("cp_pred", "median"),
        fwd_bp=("fwd_bp", "median"),
        spx_bp=("spx_bp", "median"),
    )
    print(markdown(summary))
    ok = w[["spy_cp", "cp_pred"]].dropna()
    print(
        f"\nSPY put-call gap against the forward gap's prediction, {len(ok)} expiries: "
        f"corr {ok.spy_cp.corr(ok.cp_pred):.2f}, "
        f"slope {np.polyfit(ok.cp_pred, ok.spy_cp, 1)[0]:.2f}"
    )
    d = w.groupby("date")[["fwd_bp", "spx_bp"]].median().dropna()
    print(
        f"SPY's parity-carry forward gap against SPX's close-to-16:15 move, {len(d)} days "
        f"(median over expiries): corr {d.fwd_bp.corr(d.spx_bp):.2f}"
    )
    sync = d[d.spx_bp.abs() < 30]
    print(
        f"the same without the days whose SPX quotes are not synchronous with the close "
        f"(|spx bp| >= 30), {len(sync)} days: corr {sync.fwd_bp.corr(sync.spx_bp):.2f}"
    )
    print(markdown(d))


if __name__ == "__main__":
    main()
