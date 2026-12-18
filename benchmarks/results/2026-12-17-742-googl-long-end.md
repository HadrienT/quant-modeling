# #742: GOOGL's adjoint delta on three-year multi-asset products

Measured 2026-12-17 on the 2026-12-16 chains, the Pricing page's default
requests (`api/app/page_requests.json`, model `auto` = multi-asset local vol,
20,000 Philox paths, AAD greeks, two V100s).

## The settings matter

The code's defaults are `QM_OPTION_DATA=legacy` and `QM_VOL_SURFACE=svi`
(`api/app/market_snapshot.py`); production runs `chain_iv` and `essvi`
(`docker-compose.prod.yml`), and its rollback is `legacy` with `essvi`.
GOOGL's Dupire grid (100 x 50, K-major) on each:

| data / surface | grid maximum | where | last column (T = 2.096) |
|---|---|---|---|
| chain_iv / essvi (production) | 1.162 | K 154.8, T 0.063 | 0.327 to 0.440 |
| chain_iv / svi | 0.884 | K 346.3, T 0.021 | 0.316 to 0.422 |
| legacy / essvi (production's rollback) | 1.195 | K 183.0, T 0.063 | 0.229 to 0.367 |
| legacy / svi (the code's default) | **1.331** | **K 366.0, T 2.096** | **0.094 to 1.331** |

The spike the issue found (1.33 at K = 366, T = 2.096) exists only on the last
row: Yahoo's legacy IVs fitted slice by slice by SVI, whose long slices sit on
the parameter bounds (b = 5.0 at T = 1.00 and 2.00; rho = -0.999 at 1.50,
+0.96 at 1.00) with RMSEs of 3 to 6 vol points. eSSVI on the same quotes has
no spike.

## Production settings: the adjoint is sound

Adjoint delta over seeds 1..12 against a central difference (h = 1 % of the
spot, levels fixed on the unbumped spots, common random numbers, seeds 1..8):

| product | asset | adjoint mean | seed sd / mean reported se | central difference |
|---|---|---|---|---|
| everest | AAPL | 0.22322 | 0.85 | 0.22328 +- 0.00087 |
| everest | MSFT | 0.14407 | 1.12 | 0.14466 +- 0.00049 |
| everest | GOOGL | 0.22275 +- 0.00121 | 0.97 | 0.22095 +- 0.00144 |
| himalaya | AAPL | 0.55910 | 1.32 | 0.57134 +- 0.00970 |
| himalaya | MSFT | 0.47494 | 0.82 | 0.47505 +- 0.00824 |
| himalaya | GOOGL | 0.77491 +- 0.00111 | 1.10 | 0.75985 +- 0.01256 |

GOOGL's seed spread equals its reported error (ratios 0.97 and 1.10, like the
other assets'), its range over 12 seeds is 0.214-0.229 (everest) and
0.769-0.782 (himalaya), and the adjoint agrees with the bump within 1.0 and
1.2 combined standard errors. (The himalaya's hard adjoint carries #721's
measured bias of up to 4 % from its tied-best freeze; 2 % here.)

Script: `benchmarks/googl_long_end_742.py`.
