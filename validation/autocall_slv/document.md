# Autocalls under stochastic local volatility: validation file

| | |
|---|---|
| **Model** | Heston variance times a leverage function, refitted to the implied vols every day |
| **Products** | Athena autocall (3 years, yearly dates) and phoenix autocall with memory (2 years, half-yearly dates), one equity index or ETF |
| **Tested on** | SPY, market of 2026-12-04, notes struck that day at a spot of {{ inputs.spot | .2f }} |
| **Code** | `quant-modeling`, library last changed in commit `{{ planted.run.commit }}` |
| **Unit** | Every price is per 1,000 of notional: 1.00 is 0.1 % of notional |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of the **phoenix**, 2 years | **accept under conditions** | two independent methods agree to {{ table slv_gap }} per 1,000, and the maturity is inside SPY's listed options |
| Value of the **athena**, 3 years | **refuse on SPY; indicative only** | same accuracy, but SPY's options stop at {{ inputs.curve_last_time | .1f }} years: the last date rests on borrowed vols, and nobody has measured that error |
| **Hedging** either | **refuse** | no vega on the site, a delta that depends on an unstated convention, no hedging test |

| Per 1,000 of notional | Athena | Phoenix |
|---|---:|---:|
| Value on the test market | {{ reserve.athena.fair | .1f }} | {{ reserve.phoenix.fair | .1f }} |
| Known defect of the vol grid, to add (issue #880) | {{ table edge_athena }} | {{ table edge_phoenix }} |
| Reserve for model risk, note held alone (§11) | {{ reserve.athena.to_local_vol | .1f }} | {{ reserve.phoenix.to_local_vol | .1f }} |
| Move for one vol point more (§8) | {{ greeks.athena.vega | .1f }} | {{ greeks.phoenix.vega | .1f }} |

The arithmetic is not the problem. The uncertainty is in what the model assumes: local vol gives back the same quoted
options, and puts the athena {{ table athena_low }} lower and the phoenix {{ table phoenix_low }} lower.

**Conditions of use**

1. Hold the reserve of §11.
2. Refuse the price when more than 0.5 % of the probability mass sits at the leverage cap (§9). The software does not
   do it yet: issue #881. On SPY, a fall of 30 % or a rise of 20 % at unchanged local vols is already past it.
3. Keep every date within the underlying's own listed options.
4. Until issue #880 is fixed, add its line of the table above. For other terms, compute it again: near 60 % of the
   spot the error on a digital reaches {{ table digital_worst }} per 1,000, and on these notes a put partly offsets it.
5. Average several runs, or use more paths: one run on the site is known to {{ table noise }} (one deviation).
6. Subtract the issuer's credit spread separately. It is not in the price.
7. Run this file again on another underlying, another day, or a note already under way. One market and two notes on
   their first day were tested.

{{ table criteria_count }} criteria pass (§6). Each failure is behind a refusal or a condition above.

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
   model then gives back every European option of the surface, **whatever the Heston parameters**, as long as the
   leverage stays under its cap of 5 (§9).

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
| Implied vols | {{ table listed }} listed expiries, early exercise removed on a tree, smoothed by an arbitrage-free formula (eSSVI) | yes up to {{ inputs.curve_last_time | .2f }} years |
| Vols at 3 and 4 years | borrowed from the S&P 500 index options | **not on SPY** |
| Vol at the Athena's protection (60 %, 3 years) | the lowest quoted strike at that date is {{ inputs.dates.athena.2.lowest_quoted | .1% }} | **extrapolated** |
| Discount | put-call parity on S&P 500 index options, which are European | yes |
| Forward | the spot, that discount and SPY's projected dividends, up to {{ inputs.curve_last_time | .2f }} years. Parity on SPY's own options, which are American, is only a check | the dividends are a projection; extended at a constant rate after |
| How random the vol is ($\xi$, $\rho$, $\kappa$) | read off the shape of the smile | **indirectly**: no traded price separates it from the leverage |
| Terms of the note | the contract | yes |

The implied vol of the Athena's last date is {{ inputs.dates.athena.2.atm_vol | .1% }} at the money and
{{ inputs.dates.athena.2.vol_60 | .1% }} at the 60 % strike.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| How random the vol really is | the largest item | §7, and the reserve of §11 |
| Rates that move, correlated with equity | {{ table rates_worst }} at most, not distinguishable from the noise (0.2) | measured below, on Heston without leverage |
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

The limits were written before the full campaign, but after a first look, on this same market, at the flat vol, the
same leverage, the end-to-end run, the local vol grid and the noise. Those rows are weaker evidence than the others.

### 6.1 Flat vol, against an exact integral

{{ table black_scholes }}

### 6.2 Limit cases

Terms are pushed until the note's value is known without a model: a note called for sure, or a note that can never be
called, which is a sum of vanillas read on the surface.

{{ table degenerate }}

The gap on the never-called note is that of §6.6: its value rests on the 60 % strike.

### 6.3 Same leverage, two methods

The library's Monte Carlo against the challenger's finite differences, both on the leverage the library calibrated.

{{ table slv_pde }}

The largest gap is {{ slv_pde.max_abs_gap | .2f }} per 1,000. The five athena gaps are noise. The four phoenix gaps are
all positive, {{ table slv_pde_phoenix }}. They use the same random numbers, so they count for little more than one: a small
upward bias is possible, not established.

### 6.4 The vanillas inside the notes

An autocall is mostly digitals at the observation dates and a put at maturity. A model that misses them misses the
note.

{{ table repricing }}

At the money and above, the model gives the surface back within its noise. **At the 60 % strike it does not**: the
put comes out {{ table low_put_range }} basis points of vol too cheap and the digital up to {{ table digital_worst }} per 1,000 too low. The local vol model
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

The step does not matter on this market: 63 steps a year give the same prices as 1,008. The site's 504 were chosen for
markets with a more random vol. The noise does matter. Two runs of the same price on the site, at 50,000 paths, differ
only by their random numbers, and one deviation is worth {{ table noise }} per 1,000. That misses the limit of 0.5,
narrowly: 12 seeds measure a deviation to about 20 %. The error the site prints is too small by a similar amount
({{ convergence.noise.2.athena.se_reported | .2f }} printed against
{{ convergence.noise.2.athena.sd_between_seeds | .2f }} measured, on the athena at 32,768 paths). Sobol numbers bring
little here, because each path draws more than 2,000 of them.

### 6.8 Settings of the calibration

Each line changes one setting, calibrates again and prices with the challenger's finite differences, so that the
moves carry no simulation noise.

{{ table calibration }}

The calibration's own settings do not matter at this precision.

## 7. Rival models

{{ table rivals }}

A gap to SLV mixes two things: other dynamics, and vanillas that are not given back.

- **Local vol** gives the vanillas back too, and is a real rival: {{ local_vol.athena.library.price | .1f }} against
  {{ reserve.athena.fair | .1f }} on the athena. It is in the reserve.
- **Heston** and **rough Bergomi** (fitted error {{ rivals.rough_bergomi_fit.iv_rmse_pts | .1f }} vol point) have a random
  vol as well and land closer to SLV, but do not give the vanillas back exactly. They support the side SLV takes. They
  do not price the note.
- **Black-Scholes** at the money is {{ table bs_gap }} away on the phoenix, because it has no smile and the 60 % put is
  far too cheap in it. It is dismissed.

{{ table forward_smile }}

The table shows the implied vol each model gives, seen from today, to a one-year option that starts in one year. This
is close to what an autocall depends on after its first date, and the vanillas do not fix it. (The note only survives
if the spot is below its level, so what counts is the smile on those paths; the table averages over all of them.) Local vol flattens
the smile with time: a call at 120 % is worth nearly the vol of the money. SLV keeps a smile close to today's. Smiles
have not been seen to flatten because a year went by, which is the argument for SLV over local vol, and it is an
argument, not a measurement.

## 8. Greeks

{{ table greeks }}

**The delta of the site is right, for the question it answers.** The mean of 12 runs agrees with the finite differences.
One run is precise on the athena. On the phoenix, whose delta is close to zero, one deviation is
{{ table delta_noise }} % of the delta, which misses the limit.

**The question itself has no single answer.** All three deltas hold the starting variance fixed. When the spot rises by 1 %, what does the smile do? If it moves with the
spot, the athena's delta is {{ greeks.athena.moneyness | .1f }}. If the local vols stay fixed in strike, it is
{{ greeks.athena.local_vol | .1f }}. The site gives the first kind. With a correlation of {{ inputs.heston.rho | .2f }}, a fall in the spot also comes with
a rise in the variance; the delta that hedges both with the spot alone was not computed.

**The vega is missing from the site** under this model, and it is a large risk: one point of vol moves the athena by
{{ greeks.athena.vega | .1f }} per 1,000. The figures above come from section `greeks` of the campaign (§13): every implied
vol is scaled up and down by 2 % and the model fitted again, and the move is divided by that of the at-the-money vol
at the last date. The low strikes, whose vols are higher, move by more than one point.

## 9. Stress

{{ table stress }}

In the markets where no more than 0.5 % of the probability mass sits at the leverage cap, the two methods stay within
{{ table stress_worst_inside }}. **They part at a vol of vol of 3**, against {{ inputs.heston.xi | .2f }} in the fit. The
next table looks for the edge. It adds the three-year at-the-money put, which the model must give back:

{{ table limit }}

{{ table limit_edge }} The leverage would need to exceed its cap of 5, the calibration holds it there, and the vanillas
are lost. **The sign to watch is that mass.** The site shows it but refuses nothing. The
stressed markets past 0.5 % are: {{ table stress_past_cap }}. The two methods agree in the two spot moves; whether
the model still gives the vanillas back there was not checked.

The cap explains the lost vanillas, not why the two methods part: both read the same leverage. Refining each one
says which is off:

{{ table limit_steps }}

The finite differences hardly move, and the library comes towards them as its step shrinks. So more than half of the gap is the
library's time step, too long for a variance that sits near zero. The gap is not closed at 2,016 steps a year: what is
left is unexplained, one more reason to refuse the price there.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each
without being told. Each check compares the library with a number that does not come from it, with one exception: "SLV by PDE" is given the
library's own leverage, so it cannot see a mistake of the calibration (8 to 10). The limit is three
standard errors plus an allowance for the grids ({{ planted.tolerance.slv | g }} against finite differences,
{{ planted.tolerance.end_to_end | g }} end to end, {{ planted.tolerance.vanillas | g }} on the vanillas). On the library as
it is, {{ table planted_alarms }} comparisons give an alarm. The vanillas compared are the three-year digital at 100 % and the puts at 100 % and 60 %; the
60 % digital, already known to fail, is left out.

{{ table planted }}

{{ table planted_count }} are seen. The two that are not move the notes by {{ table planted_unseen_move }} per 1,000 at
most. They are mistakes **inside a time step**, and at 504 steps a year a step is too short for them to show. So these
checks cannot certify that part of the code.

One check owes its existence to this exercise. In a first run, mistake 5 passed every check. Pricing Heston with 12
steps a year in place of 504 was then added, and it sees it. Without it the count would be one less.

The mistakes and the checks have the same author, which is the weak point of this section.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): take a range of plausible
values given by other models or other calibrations, and find the value a firm is 90 % confident to exit at. The
reserve is the distance to it. When a firm adds up its adjustments, the Annex counts half of each (Method 1, 50 %);
that is for a portfolio, not for one note. Errors on observed market prices belong to another adjustment
(Article 9) and are not counted here.

The range has {{ reserve.alternatives }} alternatives. The first eleven are the lines of this table other than the model;
all give the at-the-money puts back:

{{ table dynamics }}

The twelfth is the model with its grid carried to 30 % of the spot (§6.6). Each has the same weight, so the 90 % point is
the second worst.

{{ table reserve }}

**The weights are a judgement, and they matter.** No quote on this market says how random the vol is. Local vol, which
says "not at all", is a price some desks would trade at. This file recommends the last line for a holder: the whole
distance to local vol, or {{ table half_reserve }} in a portfolio's total. The data cannot justify less.

**For an issuer the figure is a lower bound.** Within the set nearly all the risk is that the model is too high, which
hurts the holder. But rough Bergomi, left out because it misses the vanillas by
{{ rivals.rough_bergomi_fit.iv_rmse_pts | .1f }} vol point, puts the athena {{ table rough_gap }} **higher**. Part of that is
its misfit; how much was not measured.

**What the reserve does not cover:** the noise of one run (§6.7), the error on the vols themselves (multiply the vega
of §8 by the uncertainty of the vol), the vols borrowed beyond {{ inputs.curve_last_time | .1f }} years, hedging
costs, the issuer's credit.

## 12. Worst errors found

Per 1,000 of notional, largest first.

| Error | Size | What to do |
|---|---:|---|
| Vol of vol too high: the vanillas are lost, the two methods part, and the site prints a price all the same | {{ table stress_worst }}, in the stressed market of §9 | refuse a price whose mass at the leverage cap exceeds 0.5 %: issue #881 |
| Local vol grid cut at 60 % of the spot | {{ table digital_worst }} on a digital at 60 %, {{ table edge_slv }} on the notes | issue #880 |
| Noise of one price on the site | {{ table noise }} (one deviation) | more paths; fewer steps would pay for them on this market |

The model risk itself, up to {{ table phoenix_low }}, is not an error: it is what no quote settles.

## 13. Run it again

```bash
pip install . scipy                                             # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.autocall_slv.run                           # every section, one to two hours on 4 cores
python -m validation.autocall_slv.run slv_pde                   # one section
python -m validation.autocall_slv.planted build                 # the copy with the planted mistakes
python -m validation.autocall_slv.planted                       # and the checks on it, 40 minutes
python -m validation.render                                     # writes the numbers into this document
```

The market is `benchmarks/data/slv_spy_2026-12-04.txt`: smoothed vols and forwards, no quote.
`api/tests/test_validation_files.py` runs in the continuous integration: it fails if this document no longer matches
its results, or if a short run of either note no longer gives the price recorded with them.

## Sources

- L. Andersen, "Simple and efficient simulation of the Heston stochastic volatility model", *Journal of
  Computational Finance* 11(3), 2008.
- J. Gatheral, *The Volatility Surface*, Wiley, 2006, equation 1.10.
- J. Guyon and P. Henry-Labordère, "Being particular about calibration", *Risk*, January 2012.
- K. in 't Hout and S. Foulon, "ADI finite difference schemes for option pricing in the Heston model with
  correlation", *International Journal of Numerical Analysis and Modeling* 7(2), 2010.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
