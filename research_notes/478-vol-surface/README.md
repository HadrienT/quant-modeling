# Issue #478: why Dupire local vol misses the market at short maturities

Python prototypes behind the comments of issues #478 and #479. Their results are posted
there; this directory keeps the code so that they can be rerun.

## Running

From the repository root, with the local `quantmodeling` module and read access to the
`data-ingest` Postgres through its published port:

```bash
set -a; . ./.env; set +a
CUDA_VISIBLE_DEVICES= PGHOST=127.0.0.1 PGPORT=5433 \
  .venv/bin/python research_notes/478-vol-surface/oos478.py
```

Everything runs on the CPU. Environment variables:

- `TICKER`, `DAY`: the chain read by `dupire_grid_478.market`;
- `TICKERS`, `DAYS`, `ONLY`: for `oos478.py`;
- `PDE`: the forward PDE's steps;
- `NX`, `NT_DENSE`: the harness grid in `surf478.py`.

`pillars_478.py` needs the `essvi_surface_min_relative_gap` argument of
`calibrate_vol_surface`. It is a study-only change to `bindings/python/bind_market.cpp` and
is not merged.

## Files

| File | What it measures |
|---|---|
| `dupire_grid_478.py` | Step 1: the production Dupire grid at several sizes against its own eSSVI slices |
| `dupire_quotes_478.py` | The eSSVI surface and each slice's fit against the market quotes |
| `timing_478.py`, `vega_timing_478.py` | Cost of 50 vs 200 time columns: calibration, PDE, SLV leverage, market vega |
| `pillars_478.py` | eSSVI pillar spacing (25 / 15 / 10 / 5 %): fit against the market and local-vol roughness |
| `ssvi_family_478.py` | Each short slice fitted alone: SSVI with and without bounds, against raw SVI |
| `surf478.py` | Shared harness: any call-price surface, then Dupire, then `pde_local_vol_calls`, against the quotes; the production eSSVI rebuilt as a sanity check |
| `m_gj.py` | Gatheral-Jacquier 2014 §5: raw SVI per slice with calendar and butterfly penalties, Lemma 5.1 interpolation |
| `m_ah.py` | Andreasen-Huge 2011: one implicit step per expiry |
| `m_ah_tc.py` | Andreasen-Huge with the paper's time change (eq. 14), at-the-money variance by PCHIP |
| `m_sanos.py` | SANOS (Buehler et al. 2026): production model, as one linear program |
| `oos478.py` | Andreasen-Huge variants out of sample, over tickers and dates |
| `m_ah_direct.py` | Issue #917: Andreasen-Huge solved to convergence in each interval, its levels used as the local vol. The docstring gives the cause of the gamma spike |
| `gamma_spike_917.py` | The spike and its removal (output: `gamma_spike_917.txt`) on simulated markets whose local vol is known; numpy and scipy only, no database |
| `gamma_bump_917.py` | Issue #917's acceptance on real quotes: gamma against the bump size |
| `greeks_pde_478.py` | Delta and gamma profiles under the forward PDE, eSSVI against Andreasen-Huge |
| `*_panel*.txt` | Raw output of the out-of-sample panels |
| `greeks_pde_*.txt` | Raw output of the greek profiles (vanillas, exotics, short-end fixes) |
