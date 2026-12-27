# Issue #479, GPU part: the scripts of 2026-12-27

Changed since for #917: the `direct_*` surfaces, and the arguments of `ana_explain.py`.

They read the #478 study scripts in `../478-vol-surface/`, a CUDA build of the `quantmodeling` module, the API
of the same commit (`api/` is read from the current directory), and read access to the data-ingest Postgres. No market
data is included.

Environment: `QM_OPTION_DATA=chain_iv QM_VOL_SURFACE=essvi`, the `PG*` variables,
`PGOPTIONS='-c default_transaction_read_only=on'`, `CACHE479` (where the fitted surfaces are kept),
`G2` (this directory, for `gbump.py` and `gwidth.py`).

| File | What it does |
|---|---|
| `surf479.py` | the surfaces under test, handed to the API's own pricing code |
| `fit479.py` | what each surface reprices of the quotes, and its roughness |
| `exotics479.py` | prices, SLV, greeks and their errors (`TICKERS`, `DAYS`, `OUT`, `NOPAGE=1`) |
| `explain479.py` | day by day P&L explain (`TICKER`, `DAYS`, `OUT`) |
| `vega479.py` | market vega by quote |
| `pde479.py`, `gbump.py`, `gwidth.py` | gamma against the PDE and against the bump size |
| `page479.py` | cost of the Pricing page's request on each surface |
| `ana_exo.py`, `ana_explain.py`, `summ.py` | tables from the JSON lines written above |
