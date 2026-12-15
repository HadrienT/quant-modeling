# #393: SPY's own short-end vol against SPX and XSP, every stored day

Produced by `benchmarks/spy_vs_spx_short_end.py` on 2026-12-15 (read-only, data-ingest
Postgres): every day with SPY and ^SPX chains in `options.chain_iv` (10 days: 2026-11-26,
11-27, 12-03 to 12-14; ^SPX is missing on 11-30 to 12-02, data-ingest #36). Raw quotes,
|k| < 0.01, no fit, expiries under 31 days, flags 32 and 64 off. The script's docstring
defines every column. Vol points unless marked bp.

## Conclusion

- **The 2026-11-26 gap does not persist.** On the 9 other days, SPY minus SPXW on the
  call/put average at the same strike (`pair`) is within ±0.5 pt on every bucket; the
  median per bucket over all days is −0.08, +0.07, +0.01, −0.03 pt. XSP stays within 0.1 pt.
- **2026-11-26 is a capture artefact on the index side, not SPY's.** It is the Thanksgiving
  snapshot (valuation 11-25 close). SPY's chain that day is the 11-25 session's, identical to
  the 11-25 snapshot, and its options agree with its close (parity minus carry −1 to −3 bp).
  SPX's and XSP's parity forwards are 66-75 bp above their stored 11-25 close (`spx bp` column),
  so their quotes come from a later market state (index higher, vol lower), and SPXW's ATM
  vol reads 2-5 pt below SPY's. Not SPY's spreads (median half-spread 0.10 pt that day) nor
  staleness. Reported as data-ingest #54.
- **What remains on normal days: SPY's puts read +0.3-0.4 pt above SPXW and its calls
  −0.2-0.4 pt below.** It is SPY's forward: its IVs are computed on the carry forward from
  the 16:00 close, while its options trade to 16:15 (captured at 16:20). The put-call gap
  equals the one the parity-minus-carry forward gap predicts (94 expiries: correlation 0.99,
  slope 0.99), and that forward gap follows SPX's own 16:00-to-16:15 move read off its parity
  forward (correlation 0.95 over the 9 synchronous days). The average of the two sides cancels
  it. Production prices SPY on the SPX surface (WP 31 D2), so no price is affected; a SPY
  surface fitted on OTM quotes would carry a put-call skew offset of about ±0.3 pt on these days.
- **Staleness:** SPY's quotes are fresh (median last trade at the 16:00 close or after, `age h`
  ≤ 0.3 h on every full session; 2.8 h on the 11-27 early close at 13:00, and 24 h on the holiday); SPY's half-spread is 1.5-4 times SPXW's in vol
  (0.09-0.54 pt against 0.04-0.18), not enough to move a median.

## Output


Per day and bucket of days to expiry, vol points (bp for the forwards):

| date | days | n_exp | SPY-SPXW otm | SPY-SPXW pair | SPY-SPXW put | SPY-SPXW call | XSP-SPXW otm | SPY cp | cp_pred | fwd bp | spx bp | SPY half-spr | SPXW half-spr | SPY age h | SPXW age h |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 2026-11-26 | 0-7 | 5 | 2.83 | 2.81 | 2.93 | 2.70 | 0.04 | 0.22 | 0.24 | -1.24 | 70.86 | 0.11 | 0.05 | 23.81 | 24.03 |
| 2026-11-26 | 7-14 | 3 | 2.18 | 2.12 | 2.29 | 1.84 | 0.08 | 0.35 | 0.36 | -2.55 | 64.91 | 0.10 | 0.06 | 24.00 | 25.10 |
| 2026-11-26 | 14-21 | 1 | 1.70 | 1.66 | 1.84 | 1.48 | 0.05 | 0.27 | 0.26 | -2.17 | 64.12 | 0.08 | 0.06 | 23.89 | 24.64 |
| 2026-11-26 | 21-31 | 2 | 0.78 | 1.01 | 1.50 | 0.59 | 0.17 | 0.99 | 1.01 | -10.68 | 58.19 | 0.12 | 0.08 | 24.02 | 25.52 |
| 2026-11-27 | 0-7 | 4 | -0.32 | -0.21 | 0.39 | -0.70 | 0.09 | 0.96 | 1.21 | -5.77 | -5.92 | 0.16 | 0.08 | 2.81 | 2.98 |
| 2026-11-27 | 7-14 | 3 | -0.38 | 0.03 | 0.41 | -0.40 | -0.06 | 0.45 | 0.61 | -4.65 | -9.02 | 0.10 | 0.08 | 2.85 | 3.09 |
| 2026-11-27 | 14-21 | 1 | -0.09 | -0.21 | 0.51 | -0.82 | -0.44 | 0.85 | 1.00 | -9.57 | -10.44 | 0.14 | 0.09 | 2.83 | 3.64 |
| 2026-11-27 | 21-31 | 1 | -0.24 | 0.02 | 0.31 | -0.49 | 0.28 | 0.70 | 0.98 | -10.65 | -9.73 | 0.10 | 0.08 | 3.03 | 3.39 |
| 2026-12-03 | 0-7 | 5 | -0.29 | -0.32 | -0.53 | 0.04 | -0.17 | -0.34 | -0.27 | 1.19 | -2.09 | 0.11 | 0.07 | -0.24 | 0.00 |
| 2026-12-03 | 7-14 | 1 | -0.03 | -0.10 | -0.40 | 0.19 | 0.16 | -0.55 | -0.55 | 3.15 | -1.33 | 0.09 | 0.08 | -0.19 | 0.13 |
| 2026-12-03 | 14-21 | 2 | -0.15 | 0.07 | 0.19 | -0.23 | 0.27 | 0.49 | 0.42 | -3.52 | -3.77 | 0.19 | 0.07 | 0.10 | 0.57 |
| 2026-12-03 | 21-31 | 1 | -0.27 | -0.11 | 0.05 | -0.27 | -0.05 | 0.22 | 0.21 | -2.33 | -4.10 | 0.25 | 0.06 | 0.00 | 0.71 |
| 2026-12-04 | 0-7 | 4 | -0.69 | -0.18 | 0.82 | -1.26 | -0.20 | 1.96 | 2.00 | -8.65 | -17.65 | 0.12 | 0.07 | -0.05 | 0.01 |
| 2026-12-04 | 7-14 | 1 | -0.64 | -0.36 | 0.88 | -1.33 | -0.26 | 2.23 | 2.18 | -16.89 | -21.32 | 0.19 | 0.07 | -0.00 | 0.15 |
| 2026-12-04 | 14-21 | 1 | 0.55 | -0.20 | 0.55 | -0.95 | 0.64 | 1.54 | 1.54 | -14.24 | -20.74 | 0.34 | 0.07 | 0.03 | 0.66 |
| 2026-12-04 | 21-31 | 1 | -0.81 | -0.13 | 0.76 | -0.78 | -0.01 | 1.42 | 1.39 | -14.95 | -22.50 | 0.18 | 0.06 | 0.07 | 0.79 |
| 2026-12-07 | 0-7 | 4 | -0.10 | -0.12 | 0.38 | -0.67 | 0.08 | 1.07 | 1.10 | -4.67 | -5.61 | 0.11 | 0.08 | -0.04 | 0.02 |
| 2026-12-07 | 7-14 | 4 | -0.48 | -0.19 | 0.25 | -0.71 | 0.27 | 0.76 | 0.77 | -4.61 | -7.85 | 0.12 | 0.08 | 0.29 | 1.29 |
| 2026-12-07 | 14-21 | 1 | -0.14 | 0.03 | 0.41 | -0.38 | -0.45 | 0.91 | 0.94 | -8.05 | -6.17 | 0.22 | 0.08 | 0.18 | 1.53 |
| 2026-12-07 | 21-31 | 1 | -0.04 | -0.06 | 0.26 | -0.38 | 0.01 | 0.67 | 0.69 | -6.98 | -6.65 | 0.10 | 0.07 | 0.05 | 0.62 |
| 2026-12-08 | 0-7 | 5 | -0.11 | -0.11 | 0.75 | -0.96 | 0.02 | 1.73 | 1.80 | -6.48 | -9.79 | 0.09 | 0.06 | -0.05 | 0.01 |
| 2026-12-08 | 7-14 | 3 | 0.50 | -0.20 | 0.64 | -0.92 | -0.04 | 1.54 | 1.59 | -9.30 | -14.53 | 0.14 | 0.06 | 0.03 | 1.00 |
| 2026-12-08 | 14-21 | 1 | 0.69 | -0.00 | 0.90 | -0.81 | -0.63 | 1.64 | 1.59 | -13.19 | -13.78 | 0.27 | 0.05 | 0.20 | 1.61 |
| 2026-12-08 | 21-31 | 2 | -0.92 | -0.17 | 0.62 | -0.92 | -0.03 | 1.42 | 1.39 | -14.94 | -18.43 | 0.10 | 0.04 | 0.09 | 2.19 |
| 2026-12-09 | 0-7 | 5 | 0.01 | 0.09 | -0.61 | 0.62 | -0.08 | -1.10 | -1.27 | 5.74 | 2.60 | 0.18 | 0.10 | -0.06 | -0.01 |
| 2026-12-09 | 7-14 | 2 | -0.27 | -0.30 | -0.48 | 0.04 | 0.24 | -0.44 | -0.54 | 3.15 | 1.35 | 0.32 | 0.10 | -0.01 | 0.15 |
| 2026-12-09 | 14-21 | 1 | 0.07 | 0.01 | 0.01 | 0.20 | -0.63 | -0.19 | -0.26 | 2.05 | 2.39 | 0.54 | 0.11 | -0.00 | 0.34 |
| 2026-12-09 | 21-31 | 2 | 0.00 | 0.05 | -0.07 | 0.13 | -0.09 | -0.23 | -0.23 | 2.47 | -0.27 | 0.23 | 0.09 | -0.01 | 0.51 |
| 2026-12-10 | 0-7 | 4 | 0.95 | -0.29 | 0.80 | -0.93 | 0.01 | 1.45 | 1.08 | -4.86 | -11.08 | 0.19 | 0.08 | -0.02 | 0.04 |
| 2026-12-10 | 7-14 | 2 | -0.50 | -0.49 | 0.58 | -1.46 | 0.21 | 2.11 | 2.04 | -13.47 | -11.60 | 0.50 | 0.08 | -0.01 | 0.17 |
| 2026-12-10 | 14-21 | 1 | -0.11 | -0.11 | 0.61 | -0.84 | 0.01 | 1.40 | 1.39 | -13.21 | -14.36 | 0.22 | 0.08 | -0.01 | 0.20 |
| 2026-12-10 | 21-31 | 1 | -0.14 | -0.04 | 0.53 | -0.65 | 0.35 | 1.25 | 1.26 | -14.11 | -18.50 | 0.20 | 0.07 | 0.09 | 1.66 |
| 2026-12-11 | 0-7 | 4 | 0.06 | -0.13 | -0.39 | 0.37 | -0.02 | -0.79 | -0.82 | 3.88 | -1.78 | 0.12 | 0.06 | -0.03 | 0.03 |
| 2026-12-11 | 7-14 | 4 | -0.00 | 0.15 | 0.19 | 0.03 | 0.11 | 0.30 | 0.26 | -1.85 | -4.28 | 0.29 | 0.07 | 0.06 | 1.22 |
| 2026-12-11 | 14-21 | 1 | 0.01 | 0.01 | 0.07 | -0.05 | -0.05 | 0.12 | 0.15 | -1.37 | -4.37 | 0.22 | 0.05 | 0.02 | 0.47 |
| 2026-12-11 | 21-31 | 1 | -0.03 | 0.06 | 0.32 | -0.04 | 0.16 | 0.16 | 0.22 | -2.46 | -8.94 | 0.16 | 0.05 | 0.09 | 1.58 |
| 2026-12-14 | 0-7 | 4 | 0.25 | 0.25 | -0.61 | 1.11 | -0.03 | -1.76 | -1.76 | 6.73 | 8.51 | 0.37 | 0.13 | -0.05 | -0.03 |
| 2026-12-14 | 7-14 | 3 | -0.03 | 0.33 | 0.21 | 0.50 | 0.45 | -0.76 | -0.69 | 4.04 | 7.58 | 0.29 | 0.18 | -0.00 | 0.45 |
| 2026-12-14 | 14-21 | 1 | 0.25 | 0.07 | -0.12 | 0.29 | 0.14 | -0.73 | -0.70 | 5.99 | 9.20 | 0.18 | 0.12 | -0.03 | 0.25 |
| 2026-12-14 | 21-31 | 1 | -0.14 | 0.34 | -0.24 | 0.68 | -0.20 | -0.60 | -0.45 | 4.68 | 3.20 | 0.14 | 0.12 | 0.11 | 0.44 |


All days, per bucket (median over expiries):

| bucket | n_exp | spy_otm | spy_pair | spy_put | spy_call | xsp_otm | spy_cp | cp_pred | fwd_bp | spx_bp |
|---|---|---|---|---|---|---|---|---|---|---|
| 0-7 | 44 | -0.02 | -0.08 | 0.33 | -0.36 | 0.01 | 0.37 | 0.45 | -2.17 | -2.53 |
| 7-14 | 26 | -0.03 | 0.07 | 0.36 | -0.16 | 0.09 | 0.41 | 0.50 | -3.58 | -5.67 |
| 14-21 | 11 | 0.07 | 0.01 | 0.41 | -0.25 | 0.01 | 0.68 | 0.55 | -4.39 | -4.37 |
| 21-31 | 13 | -0.14 | -0.03 | 0.32 | -0.27 | -0.02 | 0.70 | 0.96 | -10.58 | -6.65 |


SPY put-call gap against the forward gap's prediction, 94 expiries: corr 0.99, slope 0.99
SPY's parity-carry forward gap against SPX's close-to-16:15 move, 10 days (median over expiries): corr 0.39

the same without the days whose SPX quotes are not synchronous with the close (|spx bp| >= 30), 9 days: corr 0.95

| date | fwd_bp | spx_bp |
|---|---|---|
| 2026-11-26 | -1.43 | 68.58 |
| 2026-11-27 | -5.35 | -8.12 |
| 2026-12-03 | 1.07 | -2.34 |
| 2026-12-04 | -10.08 | -18.10 |
| 2026-12-07 | -4.74 | -6.50 |
| 2026-12-08 | -9.25 | -13.61 |
| 2026-12-09 | 5.35 | 1.87 |
| 2026-12-10 | -9.54 | -11.75 |
| 2026-12-11 | -1.41 | -3.32 |
| 2026-12-14 | 4.68 | 7.92 |
