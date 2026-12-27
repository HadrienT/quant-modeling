# Autocalls under stochastic local volatility: validation file

| | |
|---|---|
| **Model** | Heston variance times a leverage function, refitted to the implied vols every day |
| **Products** | Athena autocall (3 years, yearly dates) and phoenix autocall with memory (2 years, half-yearly dates), one equity index or ETF |
| **Tested on** | SPY, market of 2026-12-04, notes struck that day at a spot of {{ inputs.spot | .2f }} |
| **Code** | `quant-modeling`, library last changed in commit `{{ planted.run.commit }}` |
| **Unit** | Every price is per 1,000 of notional: 1.00 is 0.1 % of notional |

## 1. Decision

@@DECISION@@

## 2. Scope

**Athena.** On each of the three yearly dates, if the underlying is at or above its initial level, the note pays
1,000 plus 80 per year elapsed, and ends. If that never happens, the last date pays 1,000 if the underlying is at or
above 60 % of its initial level, and 1,000 times final / initial below it.

**Phoenix.** On each half-yearly date before the last, at or above the initial level, the note pays 1,000 plus the
coupon and ends; otherwise, at or above 70 % of the initial level, it pays the coupon and goes on. The coupon is 50
per period, plus every coupon missed before (memory). The last date pays 1,000 plus the coupons at or above 70 %,
1,000 between 60 % and 70 %, and 1,000 times final / initial below 60 %.

The levels are observed on those dates only, at the close. **Use:** the value and the risks of such a note, for a
holder or an issuer, on an index or ETF with listed options.

**Out of scope, and not tested here:** baskets and worst-of notes (the library refuses them under this model), daily
or continuous barriers, single stocks, notes with cash dividends paid between two dates, any underlying other than
SPY, any other day than 2026-12-04.

## 3. The model

Under the pricing measure, with $F(t)$ the market's forward:

$$dS/S = (r - q)\,dt + L(S,t)\sqrt{v}\,dW_1,\qquad dv = \kappa(\theta - v)\,dt + \xi\sqrt{v}\,dW_2,\qquad d\langle W_1,W_2\rangle = \rho\,dt$$

**Calibration, in two steps.**

1. $v_0, \kappa, \theta, \xi, \rho$ are fitted by least squares to {{ inputs.fit_points }} implied vols of the
   surface, up to {{ inputs.fit_last_ttm | .1f }} years. Fit on this market: $v_0$ = {{ inputs.heston.v0 | .4f }},
   $\kappa$ = {{ inputs.heston.kappa | .2f }}, $\theta$ = {{ inputs.heston.theta | .4f }},
   $\xi$ = {{ inputs.heston.xi | .2f }}, $\rho$ = {{ inputs.heston.rho | .2f }}. The error is
   {{ inputs.fit_rmse_pts | .2f }} vol points on average (root mean square) and {{ inputs.fit_worst_pts | .2f }} at worst.
2. The leverage $L$ then absorbs what Heston misses. $L(S,t)^2 = \sigma_{loc}(S,t)^2 / E[v_t \mid S_t = S]$, where
   $\sigma_{loc}$ is Dupire's local vol of the surface. The expectation comes from the joint density of $(S, v)$,
   solved forward in time on a grid (400 spot cells, 100 variance cells, 200 steps a year). By Gyöngy's theorem the
   model then gives back every European option of the surface, **whatever the Heston parameters**.

That last point is the heart of this file. The vanillas do not say how much of the vol is random. Two
calibrations can agree on every listed option and disagree on the autocall. On this market $L$ stays between
{{ inputs.leverage.seen.3.min | .2f }} and {{ inputs.leverage.seen.3.max | .2f }} in the region where the paths are
at three years.

The Feller ratio $2\kappa\theta/\xi^2$ is {{ inputs.feller | .2f }}. Below 1, the variance reaches zero; this far
below, it spends much of its time there, which is where simulation schemes are weakest.

**Pricing.** Monte Carlo, 504 steps a year, Andersen's quadratic-exponential scheme for the variance, scrambled Sobol
numbers, 50,000 paths on the site. The leverage is constant in time over each calibration step and linear in the
spot. The greeks come from a second run, by adjoint differentiation, where each comparison ("is the spot above the
level?") is replaced by a ramp and the variance is stepped by Euler's scheme.

## 4. Inputs

| Input | Source | Observed? |
|---|---|---|
| Implied vols | {{ inputs.n_slices }} listed expiries, smoothed by an arbitrage-free formula (eSSVI) | yes up to {{ inputs.curve_last_time | .2f }} years |
| Vols at 3 and 4 years | borrowed from the S&P 500 index options | **not on SPY** |
| Vol at the Athena's protection (60 %, 3 years) | the lowest quoted strike at that date is {{ inputs.dates.athena.2.lowest_quoted | .1% }} | **extrapolated** |
| Forward and discount | put-call parity on SPY's options, up to {{ inputs.curve_last_time | .2f }} years | extended at a constant rate after |
| How random the vol is ($\xi$, $\rho$, $\kappa$) | read off the shape of the smile | **indirectly**: no traded price separates it from the leverage |
| Terms of the note | the contract | yes |

The implied vol of the Athena's last date is {{ inputs.dates.athena.2.atm_vol | .1% }} at the money and
{{ inputs.dates.athena.2.vol_60 | .1% }} at the 60 % strike.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| How random the vol really is | the largest item | §7, and the reserve of §11 |
| Rates that move, correlated with equity | up to {{ table rates_worst }} | measured below, on Heston without leverage |
| The issuer's own default and funding | **not measured** | the prices here discount at the option-implied rate; a holder must subtract the issuer's credit spread |
| Bid-offer on the hedge, cost of the digital risk at each date | **not measured** | needs option quotes with their spreads |
| Jumps in the spot | **not measured** | the rough model of §7 has none either |
| Dividends paid in cash | **not measured** | the forward carries them as a yield; they matter more on a single stock |

{{ table stochastic_rates }}

The moves are against the same run with constant rates. A rate vol of 1 % a year is an assumption, not a fit.

## 6. Tests

A second set of pricers was written from the published formulas, with no code in common with the library
(`challenger.py`): Gaussian integrals under a flat vol, finite differences in one dimension (local vol) and in two
(Heston times leverage), and a full simulation that starts from the smoothed implied vols and builds its own
leverage. {{ table criteria_count }} criteria pass.

{{ table criteria_table }}

The limits were written before the full campaign, but after a first look at the flat vol, local vol and same-leverage
rows on this market. Those three rows are therefore weaker evidence than the others.

### 6.1 Flat vol, against an exact integral

{{ table black_scholes }}

### 6.2 Limit cases

Terms are pushed until the note's value is known without a model: a note called for sure, or a note that can never be
called, which is a sum of vanillas read on the surface.

{{ table degenerate }}

### 6.3 Same leverage, two methods

The library's Monte Carlo against the challenger's finite differences, both on the leverage the library calibrated.

{{ table slv_pde }}

The largest gap is {{ slv_pde.max_abs_gap | .2f }} per 1,000. The five athena gaps are noise. The four phoenix gaps are
all positive, between 0.10 and 0.19: a small upward bias is likely, a fifth of a point at most. The phoenix is priced
by conditioning the step before each date on not being redeemed; the athena is not.

### 6.4 The vanillas inside the notes

An autocall is mostly digitals at the observation dates and a put at maturity. A model that misses them misses the
note.

{{ table repricing }}

At the money and above, the model gives the surface back within its noise. **At the 60 % strike it does not**: the
put comes out 30 to 48 basis points of vol too cheap and the digital up to 3.5 per 1,000 too low. The local vol model
misses by the same amounts, so the randomness of the vol is not the cause. §6.6 finds it.

### 6.5 From the implied vols to the price, without the library

{{ end_to_end.seeds }} independent runs of the challenger, each with {{ end_to_end.particles | , }} particles to
build the leverage and {{ end_to_end.paths | , }} fresh paths to price:

{{ table end_to_end }}

The two agree to within half a point, and the challenger is higher both times by more than its noise. §6.6 finds the
cause.

### 6.6 Local vol, and the grid that carries it

With the vol of the variance at zero the model becomes a local vol model, whose value one-dimensional finite
differences give almost exactly.

| Local vol | Athena | Phoenix |
|---|---:|---:|
| Library, Monte Carlo | {{ local_vol.athena.library.price | .2f }} | {{ local_vol.phoenix.library.price | .2f }} |
| Challenger, on the library's grid of local vols | {{ local_vol.athena.pde_same_grid | .2f }} | {{ local_vol.phoenix.pde_same_grid | .2f }} |
| Challenger, on the formula itself, no grid | {{ local_vol.athena.pde_no_grid | .2f }} | {{ local_vol.phoenix.pde_no_grid | .2f }} |

The library agrees with the challenger on its own grid. The grid is what differs from the formula, so its nodes were
changed one way at a time. The first line is a price, the others are moves from it:

{{ table dupire_grid }}

A finer grid changes little. Its **lower edge** does. The grid stops at {{ inputs.K_low | .1% }} of the spot, just
under the 60 % protection, and the local vol is held flat below, where the formula goes on rising. The 60 % vanillas,
priced by finite differences and so without noise, show the same thing:

{{ table low_strikes }}

With no grid the challenger gives the surface back exactly, which proves the formula and the finite differences.
With the strikes carried down to 30 % of the spot, the library's method does too. **This is a defect, not a
limit of the model**: a band set by two constants (`K_MIN`, `K_MAX` in `api/app/market_snapshot.py`) cuts a surface that
is free of arbitrage beyond it. It lowers the value of both notes by about half a point, and it accounts for the gap of
§6.5. Tracked in issue #880.

One reservation: at three years the lowest quoted strike is {{ inputs.dates.athena.2.lowest_quoted | .1% }} of the spot,
so the surface itself is an extrapolation there. At one year the 60 % strike is quoted, and the defect is already
visible.

### 6.7 Time step and noise

{{ table convergence }}

@@NOISE@@

### 6.8 Settings of the calibration

Each line changes one setting, calibrates again and prices with the challenger's finite differences, so that the
moves carry no simulation noise.

{{ table calibration }}

The calibration's own settings do not matter at this precision.

## 7. Rival models

{{ table rivals }}

@@RIVALS@@

{{ table forward_smile }}

The table shows the implied vol each model gives, seen from today, to a one-year option that starts in one year. This
is what an autocall depends on once its first date has passed, and what the vanillas do not fix. Local vol flattens
the smile with time: a call at 120 % is worth nearly the vol of the money. SLV keeps a smile close to today's. Smiles
have not been seen to flatten because a year went by, which is the argument for SLV over local vol, and it is an
argument, not a measurement.

## 8. Greeks

{{ table greeks }}

@@GREEKS@@

## 9. Stress

{{ table stress }}

Seven of the eight markets pass. **The eighth does not**: with a vol of vol of 3, against
{{ inputs.heston.xi | .2f }} in the fit, the library and the finite differences are {{ stress.rows.2.gap | .1f }} apart.
The next table looks for the edge. It adds the three-year at-the-money put, which the model must give back exactly:

{{ table limit }}

@@LIMIT@@

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks of §6 were run on
each. A figure in bold is outside its limit: three standard errors, plus an allowance fixed beforehand for the grids
({{ planted.tolerance.heston | g }} against the finite differences, {{ planted.tolerance.vanillas | g }} on the
vanillas, {{ planted.tolerance.end_to_end | g }} end to end). The figure shown is the worst of each check.

{{ table planted }}

@@PLANTED@@

## 11. Reserve

@@RESERVE@@

## 12. Worst errors found

@@WORST@@

## 13. Run it again

```bash
pip install . scipy                                             # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.autocall_slv.run                           # every section, about @@MINUTES@@ on 4 cores
python -m validation.autocall_slv.run slv_pde                   # one section
python -m validation.autocall_slv.planted build                 # the copy with the planted mistakes
python -m validation.autocall_slv.planted                       # and the checks on it
python -m validation.render                                     # writes the numbers into this document
```

The market is `benchmarks/data/slv_spy_2026-12-04.txt`: smoothed vols and forwards, no quote.
`api/tests/test_validation_files.py` runs in the continuous integration: it fails if this document no longer matches
its results, or if the library's price of either note has moved.

## Sources

- L. Andersen, "Simple and efficient simulation of the Heston stochastic volatility model", *Journal of
  Computational Finance* 11(3), 2008.
- J. Gatheral, *The Volatility Surface*, Wiley, 2006, equation 1.10.
- J. Guyon and P. Henry-Labordère, "Being particular about calibration", *Risk*, January 2012.
- K. in 't Hout and S. Foulon, "ADI finite difference schemes for option pricing in the Heston model with
  correlation", *International Journal of Numerical Analysis and Modeling* 7(2), 2010.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
