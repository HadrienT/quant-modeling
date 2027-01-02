---
name: market-data
description: Use when a quant-modeling change reads market data (prices, option chains and implied-vol surfaces, forwards and discounts, rate curves, credit spreads, fundamentals, DTCC trades) or touches api/app/market_snapshot.py, QM_OPTION_DATA, QM_VOL_SURFACE, QM_OPTION_HISTORY or the forward curve.
---

# Market data in quant-modeling

## Where it comes from

Everything is read from **the Postgres database fed by `~/data-ingest`**:
prices, option chains, dividend yields, FRED curves, ICE BofA credit spreads,
XBRL facts from S&P 500 10-Ks / 10-Qs, traded swaps and swaptions published by
DTCC (SOFR, €STR, Euribor), traded FX options and single-name CDS published by
DTCC (CDS: read by `api/app/issuer_credit.py` only, no page uses it), historical
default rates by rating published by ESMA; for the backtest page, Kenneth
French's daily factors (`factors.french_daily`, every vintage kept: read the
first one) and the per-filing items of the 10-Ks / 10-Qs (`fundamentals.items`,
known from their `filed` date, never their period end), and the sector of
each S&P 500 member at the time (`prices.sp500_sectors`, spells by scheme
`gics` or `sic`, `valid_from <= d < valid_to`; GICS stays on the server, never
shown).

Data that is absent or too old is an **explicit error**, never a fallback.
Script pricing paths go through `api/app/market_snapshot.py`, which does not
import `yfinance`.

The API does not depend on `yfinance` (WP 31 §5: Yahoo's data is not trusted);
`api/tests/test_audit.py::test_the_api_never_loads_yfinance` checks that
importing the API never loads it.

## Option surfaces: `QM_OPTION_DATA`

Option surfaces come from `market_snapshot`, whose source `QM_OPTION_DATA`
chooses (WP 31):

- `chain_iv`: `options.chain_iv`, the quotes `data-ingest` cleans at
  ingestion. Production's default since 2026-11-26, set in
  `docker-compose.prod.yml`. A market holiday's snapshot is not served: it
  holds the previous session's quotes without the index chains (#936).
- `legacy`: `options.chain_snapshot`, Yahoo's IVs. The code's default, for dev
  and tests, and the rollback.

Under `chain_iv` a product is priced on the market's forward curve, every date
its own forward and discount, and a closed form on its forward and discount at
its expiry (WP 32). Several underlyings and Hull-White keep the flat carry at
the product's maturity (WP 31 L6). An empty `rate` means the market's.

A stored `discount` counts `discount_ttm` years, from the premium's payment to
the exercise's (data-ingest#111), not always `ttm`; NULL or no column means
`ttm`, and 0 means no interest at all. The pricers read DF(T) alone, so their
flat rate stays `-ln DF / T`; a rate **shown** to a user is
`MarketCarry.zero_rate` (#853), None when there is none.

## End-of-day option history: `QM_OPTION_HISTORY`

`options.chain_history` and `options.chain_history_iv`, the chains since 2008,
are read by `/api/backtest/options`, `scripts/pnl_explain_real.py` and
`scripts/desk_report.py` (the daily report of the `/desk` page) only,
through `api/app/option_history.py`:

- `postgres`, the default: the tables;
- `files`: data-ingest's Parquet files (its `docs/option-parquet.md`), in the
  folder `QM_OPTION_FILES`. A file that does not hold what the load registry in
  Postgres says is an error, never a hole nor a read of the table.

Both give the same arrays, so the same fingerprint and the same replay
(`api/tests/test_option_history.py`). The registries, `chain_history_iv_expiries`
and the settlements are always read from Postgres. `/api/backtest/options` reads the
sources as one history, one source a day (`options.joined`, WP 24 "One option
history"): never ask a user to pick one. A new reader of the two tables
goes through this module: they are to be dropped from Postgres.
`api/app/option_files.py` is data-ingest's reader copied byte for byte: change it
there, then copy it.

## Implied-vol surface: `QM_VOL_SURFACE`

`essvi` (WP 30 E2, E4) in production and, since #762, the code's default; `svi`
is the rollback and what the tests about SVI set themselves. `andreasen_huge`
(#917, WP 30 §7: local vols fitted to the quotes through the forward equation)
is there to be measured; nothing serves it. With no variable
set, a dev run is therefore on legacy + eSSVI, production's documented rollback.
A benchmark that reads the market calls `benchmarks/market_settings.py`, which
takes production's settings unless the environment says otherwise, and prints
them.

## Out of scope

The `notebooks/` directory is a personal sandbox. The project uses no cloud
service (no BigQuery).
