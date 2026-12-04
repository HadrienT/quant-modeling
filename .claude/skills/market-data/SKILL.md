---
name: market-data
description: Use when a quant-modeling change reads market data (prices, option chains and implied-vol surfaces, forwards and discounts, rate curves, credit spreads, fundamentals, DTCC trades) or touches api/app/market_snapshot.py, QM_OPTION_DATA, QM_VOL_SURFACE or the forward curve.
---

# Market data in quant-modeling

## Where it comes from

Everything is read from **the Postgres database fed by `~/data-ingest`**:
prices, option chains, dividend yields, FRED curves, ICE BofA credit spreads,
XBRL facts from S&P 500 10-Ks / 10-Qs, traded swaps and swaptions published by
DTCC (SOFR, €STR, Euribor), traded FX options published by DTCC, historical
default rates by rating published by ESMA.

Data that is absent or too old is an **explicit error**, never a fallback.
Script pricing paths go through `api/app/market_snapshot.py`, which does not
import `yfinance`.

The live Yahoo fallbacks the older endpoints had (`vol_surface.py`,
`routers/local_vol_pricing.py`, `routers/simulation.py`) were removed by the
maintainer on 2026-11-26 (WP 31 §5: Yahoo's data is not trusted). The API no
longer depends on `yfinance`, and a test
(`api/tests/test_audit.py::test_the_api_never_loads_yfinance`) checks that
importing it never loads it.

## Option surfaces: `QM_OPTION_DATA`

Option surfaces come from `market_snapshot`, whose source `QM_OPTION_DATA`
chooses (WP 31):

- `chain_iv`: `options.chain_iv`, the quotes `data-ingest` cleans at
  ingestion. Production's default since 2026-11-26, set in
  `docker-compose.prod.yml`.
- `legacy`: `options.chain_snapshot`, Yahoo's IVs. The code's default, for dev
  and tests, and the rollback.

Under `chain_iv` a product is priced on the market's forward curve, every date
its own forward and discount, and a closed form on its forward and discount at
its expiry (WP 32). Several underlyings and Hull-White keep the flat carry at
the product's maturity (WP 31 L6). An empty `rate` means the market's.

## Implied-vol surface: `QM_VOL_SURFACE`

`essvi` in production (WP 30 E2, E4); `svi` is the code's default and the
rollback.

## Out of scope

The `notebooks/` directory is a personal sandbox. No more BigQuery: the
project is entirely off cloud.
