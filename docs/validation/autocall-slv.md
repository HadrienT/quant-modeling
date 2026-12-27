<!-- Written by validation/render.py from validation/autocall_slv/. Do not edit here. -->

# Autocalls under stochastic local volatility: validation file

| | |
|---|---|
| **Model** | Heston variance times a leverage function, refitted to the implied vols every day |
| **Products** | Athena autocall (3 years, yearly dates) and phoenix autocall with memory (2 years, half-yearly dates), one equity index or ETF |
| **Tested on** | SPY, market of 2026-12-04, notes struck that day at a spot of 728.08 |
| **Code** | `quant-modeling`, library last changed in commit `8e491e512c` |
| **Unit** | Every price is per 1,000 of notional: 1.00 is 0.1 % of notional |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of the **phoenix**, 2 years | **accept under conditions** | two independent methods agree to 0.2 per 1,000, and the maturity is inside SPY's listed options |
| Value of the **athena**, 3 years | **refuse on SPY; indicative only** | same accuracy, but SPY's options stop at 2.1 years: the last date rests on borrowed vols, and nobody has measured that error |
| **Hedging** either | **refuse** | no vega on the site, a delta that depends on an unstated convention, no hedging test |

| Per 1,000 of notional | Athena | Phoenix |
|---|---:|---:|
| Value on the test market | 969.5 | 1010.1 |
| Known defect of the vol grid, to add (issue #880) | +0.4 | +0.5 |
| Reserve for model risk, note held alone (§11) | 8.8 | 10.6 |
| Move for one vol point more (§8) | −4.7 | −4.3 |

The arithmetic is not the problem. The uncertainty is in what the model assumes: local vol gives back the same quoted
options, and puts the athena 8.8 lower and the phoenix 10.6 lower.

**Conditions of use**

1. Hold the reserve of §11.
2. Refuse the price when more than 0.5 % of the probability mass sits at the leverage cap (§9). The software does not
   do it yet: issue #881. On SPY, a fall of 30 % or a rise of 20 % at unchanged local vols is already past it.
3. Keep every date within the underlying's own listed options.
4. Until issue #880 is fixed, add its line of the table above. For other terms, compute it again: near 60 % of the
   spot the error on a digital reaches 3.5 per 1,000, and on these notes a put partly offsets it.
5. Average several runs, or use more paths: one run on the site is known to 0.59 (one deviation).
6. Subtract the issuer's credit spread separately. It is not in the price.
7. Run this file again on another underlying, another day, or a note already under way. One market and two notes on
   their first day were tested.

7 of 14 criteria pass (§6). Each failure is behind a refusal or a condition above.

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

1. $v_0, \kappa, \theta, \xi, \rho$ are fitted by least squares to 112 implied vols of the
   surface, up to 2.0 years. Fit on this market: $v_0$ = 0.0406,
   $\kappa$ = 4.03, $\theta$ = 0.0539,
   $\xi$ = 1.57, $\rho$ = −0.75. The error is
   0.40 vol points on average (root mean square) and 1.53 at worst.
2. The leverage $L$ then absorbs what Heston misses. $L(S,t)^2 = \sigma_{loc}(S,t)^2 / E[v_t \mid S_t = S]$, where
   $\sigma_{loc}$ is Dupire's local vol of the surface. The expectation comes from the joint density of $(S, v)$,
   solved forward in time on a grid (400 spot cells, 100 variance cells, 200 steps a year). By Gyöngy's theorem the
   model then gives back every European option of the surface, **whatever the Heston parameters**, as long as the
   leverage stays under its cap of 5 (§9).

That last point is the heart of this file. The vanillas do not say how much of the vol is random. Two
calibrations can agree on every listed option and disagree on the autocall. On this market $L$ stays between
0.84 and 1.21 in the region where the paths are
at three years.

The Feller ratio $2\kappa\theta/\xi^2$ is 0.18. Below 1, the variance reaches zero; this far
below, it spends much of its time there, which is where simulation schemes are weakest.

**Pricing.** Monte Carlo, 504 steps a year, Andersen's quadratic-exponential scheme for the variance, scrambled Sobol
numbers, 50,000 paths on the site. The leverage is constant in time over each calibration step and linear in the
spot. The greeks come from a second run, by adjoint differentiation, where each comparison ("is the spot above the
level?") is replaced by a ramp and the variance is stepped by Euler's scheme.

## 4. Inputs

| Input | Source | Observed? |
|---|---|---|
| Implied vols | 14 listed expiries, early exercise removed on a tree, smoothed by an arbitrage-free formula (eSSVI) | yes up to 2.13 years |
| Vols at 3 and 4 years | borrowed from the S&P 500 index options | **not on SPY** |
| Vol at the Athena's protection (60 %, 3 years) | the lowest quoted strike at that date is 63.4% | **extrapolated** |
| Discount | put-call parity on S&P 500 index options, which are European | yes |
| Forward | the spot, that discount and SPY's projected dividends, up to 2.13 years. Parity on SPY's own options, which are American, is only a check | the dividends are a projection; extended at a constant rate after |
| How random the vol is ($\xi$, $\rho$, $\kappa$) | read off the shape of the smile | **indirectly**: no traded price separates it from the leverage |
| Terms of the note | the contract | yes |

The implied vol of the Athena's last date is 21.0% at the money and
29.1% at the 60 % strike.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| How random the vol really is | the largest item | §7, and the reserve of §11 |
| Rates that move, correlated with equity | 0.3 at most, not distinguishable from the noise (0.2) | measured below, on Heston without leverage |
| The issuer's own default and funding | **not measured** | the prices here discount at the option-implied rate; a holder must subtract the issuer's credit spread |
| Bid-offer on the hedge, cost of the digital risk at each date | **not measured** | needs option quotes with their spreads |
| Jumps in the spot | **not measured** | the rough model of §7 has none either |
| Dividends paid in cash | **not measured** | the forward carries them as a yield; they matter more on a single stock |

| Rates (Hull-White on Heston) | Athena | Phoenix | Standard error of the move |
|---|---:|---:|---:|
| vol 1.0%, correlation to equity +0.0 | −0.04 | −0.01 | 0.16 |
| vol 1.0%, correlation to equity +0.3 | −0.34 | +0.16 | 0.19 |
| vol 1.0%, correlation to equity -0.3 | +0.09 | −0.22 | 0.18 |

The moves are against the same run with constant rates. A rate vol of 1 % a year is an assumption, not a fit.

## 6. Tests

A second set of pricers was written from the published formulas, with no code in common with the library
(`challenger.py`): Gaussian integrals under a flat vol, finite differences in one dimension (local vol) and in two
(Heston times leverage), and a full simulation that starts from the smoothed implied vols and builds its own
leverage. 7 of 14 criteria pass.

| Criterion | Limit | Measured | Unit | Result |
|---|---:|---:|---:|---:|
| Flat vol: library against the exact integral | 0.05 | 0.02 | per 1,000 | pass |
| Limit cases with a known value | 0.5 | 0.39 | per 1,000 | pass |
| Heston alone: library against the challenger's PDE | 0.5 | 0.12 | per 1,000 | pass |
| SLV, same leverage: library against the PDE, 9 notes | 0.5 | 0.19 | per 1,000 | pass |
| SLV from the implied surface, no line of the library | 1 | 0.46 | per 1,000 | pass |
| Calls and puts repriced, SLV | 10 | 47.56 | bp of vol | **fail** |
| Digitals repriced, SLV | 1 | 3.49 | per 1,000 | **fail** |
| Local vol grid against the surface it comes from | 0.5 | 0.74 | per 1,000 | **fail** |
| Time step: 504 against 1,008 steps a year | 0.5 | 0.13 | per 1,000 | pass |
| Calibration settings, each one changed | 0.25 | 0.06 | per 1,000 | pass |
| Noise of one price on the site (one deviation) | 0.5 | 0.59 | per 1,000 | **fail** |
| Noise of one delta on the site (one deviation) | 10 | 20.88 | % of delta | **fail** |
| Stressed markets: library against the PDE | 1 | 8.09 | per 1,000 | **fail** |
| Planted mistakes no check sees | 0 | 2.00 | mistakes | **fail** |

The limits were written before the full campaign, but after a first look, on this same market, at the flat vol, the
same leverage, the end-to-end run, the local vol grid and the noise. Those rows are weaker evidence than the others.

### 6.1 Flat vol, against an exact integral

| Note, flat vol | Exact | Library | Gap | Standard error |
|---|---:|---:|---:|---:|
| athena, 10% | 1007.035 | 1007.043 | +0.008 | 0.007 |
| athena, 20% | 970.821 | 970.821 | +0.000 | 0.007 |
| athena, 40% | 853.204 | 853.221 | +0.017 | 0.015 |
| phoenix, 10% | 1044.080 | 1044.080 | +0.000 | 0.000 |
| phoenix, 20% | 1034.028 | 1034.029 | +0.001 | 0.001 |
| phoenix, 40% | 939.429 | 939.428 | −0.001 | 0.002 |

### 6.2 Limit cases

Terms are pushed until the note's value is known without a model: a note called for sure, or a note that can never be
called, which is a sum of vanillas read on the surface.

| Case | Known value | Library, SLV | Gap | Standard error |
|---|---:|---:|---:|---:|
| called at the first date for sure | 1026.51 | 1026.51 | +0.00 | 0.00 |
| never called: reverse convertible, no coupon | 807.54 | 807.15 | −0.39 | 0.17 |
| never called, protection 80 % | 786.95 | 787.01 | +0.07 | 0.15 |
| phoenix called at the first date for sure | 1025.15 | 1025.15 | +0.00 | 0.00 |
| phoenix, coupons and capital certain | 1091.00 | 1091.00 | +0.00 | 0.00 |

The gap on the never-called note is that of §6.6: its value rests on the 60 % strike.

### 6.3 Same leverage, two methods

The library's Monte Carlo against the challenger's finite differences, both on the leverage the library calibrated.

| Note | PDE | Library | Gap | Standard error | Gap / error |
|---|---:|---:|---:|---:|---:|
| athena, standard terms | 969.46 | 969.53 | +0.07 | 0.07 | +1.1 |
| athena, autocall level 90% | 983.27 | 983.15 | −0.12 | 0.13 | −0.9 |
| athena, autocall level 110% | 948.64 | 948.57 | −0.07 | 0.19 | −0.4 |
| athena, protection 70% | 963.09 | 963.05 | −0.04 | 0.13 | −0.3 |
| athena, protection 50% | 976.81 | 976.75 | −0.06 | 0.13 | −0.5 |
| phoenix, standard terms | 1010.12 | 1010.23 | +0.10 | 0.05 | +2.1 |
| phoenix, autocall level 105% | 1012.92 | 1013.03 | +0.11 | 0.08 | +1.3 |
| phoenix, coupon barrier 80% | 1005.84 | 1006.04 | +0.19 | 0.10 | +2.0 |
| phoenix, protection 70% | 1004.30 | 1004.49 | +0.19 | 0.12 | +1.6 |

The largest gap is 0.19 per 1,000. The five athena gaps are noise. The four phoenix gaps are
all positive, 0.10 to 0.19. They use the same random numbers, so they count for little more than one: a small
upward bias is possible, not established.

### 6.4 The vanillas inside the notes

An autocall is mostly digitals at the observation dates and a put at maturity. A model that misses them misses the
note.

| Vanilla | Surface | LV gap | LV, bp of vol | SLV gap | SLV, bp of vol | SLV standard error |
|---|---:|---:|---:|---:|---:|---:|
| digital 100%, 1 y | 648.55 | −0.58 | n/a | −0.40 | n/a | 0.46 |
| put 100%, 1 y | 58.01 | +0.13 | +3 | +0.00 | +0 | 0.10 |
| put 60%, 1 y | 5.82 | −0.22 | −27 | −0.24 | −30 | 0.03 |
| digital 60%, 1 y | 910.06 | −1.58 | n/a | −1.50 | n/a | 0.21 |
| call 120%, 1 y | 11.34 | +0.06 | +2 | +0.05 | +2 | 0.05 |
| digital 100%, 2 y | 617.30 | −0.58 | n/a | −0.10 | n/a | 0.49 |
| put 100%, 2 y | 73.17 | +0.06 | +1 | +0.01 | +0 | 0.12 |
| put 60%, 2 y | 11.94 | −0.56 | −36 | −0.57 | −36 | 0.04 |
| digital 60%, 2 y | 836.88 | −2.79 | n/a | −2.52 | n/a | 0.29 |
| call 120%, 2 y | 49.79 | +0.09 | +2 | +0.00 | +0 | 0.10 |
| digital 100%, 3 y | 593.60 | −0.90 | n/a | −0.54 | n/a | 0.40 |
| put 100%, 3 y | 80.58 | −0.10 | −2 | −0.15 | −3 | 0.13 |
| put 60%, 3 y | 16.91 | −0.92 | −44 | −1.01 | −48 | 0.05 |
| digital 60%, 3 y | 775.23 | −3.52 | n/a | −3.49 | n/a | 0.33 |
| call 120%, 3 y | 98.72 | +0.03 | +0 | −0.10 | −1 | 0.17 |

At the money and above, the model gives the surface back within its noise. **At the 60 % strike it does not**: the
put comes out 30 to 48 basis points of vol too cheap and the digital up to 3.5 per 1,000 too low. The local vol model
misses by the same amounts, so the randomness of the vol is not the cause. §6.6 finds it.

### 6.5 From the implied vols to the price, without the library

8 independent runs of the challenger, each with 150,000 particles to
build the leverage and 400,000 fresh paths to price:

| Note | Challenger alone | Standard error | Library | Standard error | Gap |
|---|---:|---:|---:|---:|---:|
| athena | 969.94 | 0.11 | 969.53 | 0.07 | −0.41 |
| phoenix | 1010.68 | 0.08 | 1010.23 | 0.05 | −0.46 |

The two agree to within half a point, and the challenger is higher both times by more than its noise. §6.6 finds the
cause.

### 6.6 Local vol, and the grid that carries it

With the vol of the variance at zero the model becomes a local vol model, whose value one-dimensional finite
differences give almost exactly.

| Local vol | Athena | Phoenix |
|---|---:|---:|
| Library, Monte Carlo | 960.54 | 999.45 |
| Challenger, on the library's grid of local vols | 960.65 | 999.52 |
| Challenger, on the formula itself, no grid | 961.24 | 1000.26 |

The library agrees with the challenger on its own grid. The grid is what differs from the formula, so its nodes were
changed one way at a time. The first line is a price, the others are moves from it:

| Local vol grid | Athena, LV | Athena, SLV | Phoenix, LV | Phoenix, SLV |
|---|---:|---:|---:|---:|
| as in production | 960.63 | 969.47 | 999.51 | 1010.13 |
| four times the dates and strikes, same range | +0.10 | +0.10 | +0.11 | +0.10 |
| strikes down to 45 % of the spot | +0.38 | +0.29 | +0.54 | +0.42 |
| strikes down to 30 % of the spot | +0.53 | +0.41 | +0.68 | +0.52 |
| strikes up to 300 % of the spot | +0.00 | +0.00 | +0.00 | +0.00 |
| no grid: the formula at every point | +0.61 | n/a | +0.75 | n/a |

A finer grid changes little. Its **lower edge** does. The grid stops at 59.6% of the spot, just
under the 60 % protection, and the local vol is held flat below, where the formula goes on rising. The 60 % vanillas,
priced by finite differences and so without noise, show the same thing:

| Local vol grid | Put, bp of vol, 1 y | Put, bp of vol, 2 y | Put, bp of vol, 3 y | Digital, 1 y | Digital, 2 y | Digital, 3 y |
|---|---:|---:|---:|---:|---:|---:|
| as in production | −25.5 | −34.4 | −43.1 | −1.58 | −2.76 | −3.46 |
| four times the dates and strikes, same range | −29.0 | −36.6 | −44.6 | −1.41 | −2.63 | −3.36 |
| strikes down to 45 % of the spot | −0.3 | −3.6 | −7.2 | −0.23 | −0.53 | −0.85 |
| strikes down to 30 % of the spot | +1.8 | +1.1 | +0.3 | −0.09 | −0.11 | −0.14 |
| strikes up to 300 % of the spot | −25.5 | −34.4 | −43.1 | −1.58 | −2.76 | −3.46 |
| no grid: the formula at every point | +0.0 | +0.0 | +0.0 | +0.00 | +0.00 | −0.01 |

With no grid the challenger gives the surface back exactly, which proves the formula and the finite differences.
With the strikes carried down to 30 % of the spot, the library's method does too. **This is a defect, not a
limit of the model**: a band set by two constants (`K_MIN`, `K_MAX` in `api/app/market_snapshot.py`) cuts a surface that
is free of arbitrage beyond it. It lowers the value of both notes by about half a point, and it accounts for the gap of
§6.5. Tracked in issue #880.

One reservation: at three years the lowest quoted strike is 63.4% of the spot,
so the surface itself is an extrapolation there. At one year the 60 % strike is quoted, and the defect is already
visible.

### 6.7 Time step and noise

| Steps a year | Athena | Standard error | Phoenix | Standard error |
|---|---:|---:|---:|---:|
| 63 | 969.39 | 0.15 | 1010.13 | 0.10 |
| 126 | 969.30 | 0.15 | 1010.13 | 0.10 |
| 252 | 969.30 | 0.14 | 1010.17 | 0.14 |
| 504 | 969.35 | 0.16 | 1010.13 | 0.13 |
| 1008 | 969.49 | 0.14 | 1010.18 | 0.11 |

The step does not matter on this market: 63 steps a year give the same prices as 1,008. The site's 504 were chosen for
markets with a more random vol. The noise does matter. Two runs of the same price on the site, at 50,000 paths, differ
only by their random numbers, and one deviation is worth 0.59 per 1,000. That misses the limit of 0.5,
narrowly: 12 seeds measure a deviation to about 20 %. The error the site prints is too small by a similar amount
(0.60 printed against
0.72 measured, on the athena at 32,768 paths). Sobol numbers bring
little here, because each path draws more than 2,000 of them.

### 6.8 Settings of the calibration

Each line changes one setting, calibrates again and prices with the challenger's finite differences, so that the
moves carry no simulation noise.

| Calibration changed | Athena | Phoenix |
|---|---:|---:|
| half the time steps (100 a year) | −0.01 | +0.00 |
| twice the time steps (400 a year) | +0.00 | +0.00 |
| half the spot cells (200) | +0.00 | +0.00 |
| twice the spot cells (800) | +0.00 | +0.00 |
| every spot node kept | +0.00 | +0.00 |
| twice the variance cells (200) | +0.00 | +0.00 |
| no corrector pass | +0.01 | +0.06 |
| spot grid not concentrated (1.0) | −0.01 | +0.00 |
| local vol grid filled by the challenger's formula | −0.02 | −0.01 |

The calibration's own settings do not matter at this precision.

## 7. Rival models

| Model | Athena | Against SLV | Phoenix | Against SLV |
|---|---:|---:|---:|---:|
| SLV (the model) | 969.53 | +0.00 | 1010.23 | +0.00 |
| Local vol | 960.54 | −8.99 | 999.45 | −10.77 |
| Heston | 970.55 | +1.02 | 1011.09 | +0.86 |
| Rough Bergomi | 973.64 | +4.11 | 1010.89 | +0.67 |
| Black-Scholes, at-the-money vol | 965.73 | −3.80 | 1033.61 | +23.39 |

A gap to SLV mixes two things: other dynamics, and vanillas that are not given back.

- **Local vol** gives the vanillas back too, and is a real rival: 960.5 against
  969.5 on the athena. It is in the reserve.
- **Heston** and **rough Bergomi** (fitted error 0.5 vol point) have a random
  vol as well and land closer to SLV, but do not give the vanillas back exactly. They support the side SLV takes. They
  do not price the note.
- **Black-Scholes** at the money is 23 away on the phoenix, because it has no smile and the 60 % put is
  far too cheap in it. It is dismissed.

| Strike / forward | Today, 1 year | Local vol, 1 year in 1 year | SLV, 1 year in 1 year |
|---|---:|---:|---:|
| 80% | 25.6 % | 23.9 % | 24.8 % |
| 90% | 21.8 % | 21.4 % | 20.6 % |
| 100% | 18.0 % | 19.5 % | 16.7 % |
| 110% | 14.9 % | 18.5 % | 14.1 % |
| 120% | 13.3 % | 18.4 % | 13.8 % |

The table shows the implied vol each model gives, seen from today, to a one-year option that starts in one year. This
is close to what an autocall depends on after its first date, and the vanillas do not fix it. (The note only survives
if the spot is below its level, so what counts is the smile on those paths; the table averages over all of them.) Local vol flattens
the smile with time: a call at 120 % is worth nearly the vol of the money. SLV keeps a smile close to today's. Smiles
have not been seen to flatten because a year went by, which is the argument for SLV over local vol, and it is an
argument, not a measurement.

## 8. Greeks

| Per 1,000, for +1 % of spot or +1 vol point | Athena | Phoenix |
|---|---:|---:|
| Delta, leverage held | +2.43 | +0.45 |
| Delta, leverage refitted, local vol fixed in strike | +6.19 | +3.95 |
| Delta, leverage refitted, smile moves with the spot | +2.29 | +0.43 |
| Gamma, leverage held | −0.18 | −0.02 |
| Vega, vols scaled together, per point at the money | −4.70 | −4.32 |
| Delta of the site, mean of 12 runs | +2.43 | +0.43 |
| Its standard error | 0.02 | 0.03 |
| Deviation of one run | 0.06 | 0.12 |

**The delta of the site is right, for the question it answers.** The mean of 12 runs agrees with the finite differences.
One run is precise on the athena. On the phoenix, whose delta is close to zero, one deviation is
21 % of the delta, which misses the limit.

**The question itself has no single answer.** All three deltas hold the starting variance fixed. When the spot rises by 1 %, what does the smile do? If it moves with the
spot, the athena's delta is 2.3. If the local vols stay fixed in strike, it is
6.2. The site gives the first kind. With a correlation of −0.75, a fall in the spot also comes with
a rise in the variance; the delta that hedges both with the spot alone was not computed.

**The vega is missing from the site** under this model, and it is a large risk: one point of vol moves the athena by
−4.7 per 1,000. The figures above come from section `greeks` of the campaign (§13): every implied
vol is scaled up and down by 2 % and the model fitted again, and the move is divided by that of the at-the-money vol
at the last date. The low strikes, whose vols are higher, move by more than one point.

## 9. Stress

| Note and market | PDE | PDE, finer less coarser | Library | Gap | Standard error | Mass at the cap |
|---|---:|---:|---:|---:|---:|---:|
| athena, every implied vol x 1.5 | 921.08 | −0.12 | 920.75 | −0.33 | 0.23 | 0 % |
| athena, every implied vol x 0.6 | 1005.00 | +0.01 | 1004.99 | +0.00 | 0.07 | 0 % |
| athena, vol of vol 3 (Feller ratio 0.05) | 964.27 | +0.21 | 956.18 | −8.09 | 0.12 | 5.35 % |
| athena, correlation -0.95 | 971.29 | −0.03 | 971.43 | +0.14 | 0.13 | 0.02 % |
| athena, spot down 30 %, local vol held | 850.95 | −0.29 | 851.08 | +0.13 | 0.24 | 9.03 % |
| athena, spot up 20 %, local vol held | 990.59 | −0.04 | 990.44 | −0.15 | 0.12 | 0.59 % |
| athena, first date in one week | 1053.52 | +0.28 | 1053.56 | +0.04 | 0.14 | 0 % |
| athena, first date tomorrow | 1054.69 | +0.88 | 1054.86 | +0.18 | 0.13 | 0 % |
| phoenix, every implied vol x 1.5 | 966.02 | −0.11 | 965.88 | −0.14 | 0.23 | 0 % |
| phoenix, every implied vol x 0.6 | 1036.79 | +0.01 | 1036.75 | −0.03 | 0.05 | 0 % |
| phoenix, vol of vol 3 (Feller ratio 0.05) | 1012.69 | +0.03 | 1012.09 | −0.61 | 0.08 | 5.35 % |
| phoenix, correlation -0.95 | 1011.12 | −0.01 | 1011.04 | −0.08 | 0.12 | 0.02 % |
| phoenix, spot down 30 %, local vol held | 906.90 | −0.28 | 906.98 | +0.09 | 0.21 | 9.03 % |
| phoenix, spot up 20 %, local vol held | 1040.31 | +0.07 | 1040.44 | +0.13 | 0.09 | 0.59 % |
| phoenix, first date in one week | 1050.35 | −0.05 | 1050.35 | +0.01 | 0.07 | 0 % |
| phoenix, first date tomorrow | 1053.34 | −0.37 | 1053.30 | −0.04 | 0.06 | 0 % |

In the markets where no more than 0.5 % of the probability mass sits at the leverage cap, the two methods stay within
0.33. **They part at a vol of vol of 3**, against 1.57 in the fit. The
next table looks for the edge. It adds the three-year at-the-money put, which the model must give back:

| Vol of vol | Feller ratio | Mass at the leverage cap | 3-year put, bp of vol | Athena, PDE | Athena, library | Standard error |
|---|---:|---:|---:|---:|---:|---:|
| 1.57 (the fit) | 0.176 | 0 % | −3 | 969.49 | 969.56 | 0.35 |
| 1.80 | 0.134 | 0 % | −3 | 970.05 | 969.93 | 0.32 |
| 2.00 | 0.109 | 0 % | −3 | 970.45 | 970.31 | 0.31 |
| 2.20 | 0.090 | 0.43 % | −3 | 970.80 | 970.72 | 0.27 |
| 2.40 | 0.075 | 1.54 % | +73 | 970.04 | 969.23 | 0.32 |
| 2.60 | 0.064 | 3.04 % | +200 | 968.36 | 965.60 | 0.40 |
| 3.00 | 0.048 | 5.35 % | +291 | 964.06 | 956.35 | 0.30 |

The model breaks between a vol of vol of 2.2 and 2.4, 1.4 to 1.5 times the fit. At 0.43 % of mass at the cap the put is right to 3 basis points of vol; at 1.54 % it is wrong by 73. The leverage would need to exceed its cap of 5, the calibration holds it there, and the vanillas
are lost. **The sign to watch is that mass.** The site shows it but refuses nothing. The
stressed markets past 0.5 % are: vol of vol 3 (Feller ratio 0.05) (5.35 %); spot down 30 %, local vol held (9.03 %); spot up 20 %, local vol held (0.59 %). The two methods agree in the two spot moves; whether
the model still gives the vanillas back there was not checked.

The cap explains the lost vanillas, not why the two methods part: both read the same leverage. Refining each one
says which is off:

| Athena at a vol of vol of 3 | Price | Standard error |
|---|---:|---:|
| library, 504 steps a year | 956.35 | 0.30 |
| library, 1008 steps a year | 959.78 | 0.26 |
| library, 2016 steps a year | 960.75 | 0.32 |
| PDE, usual grid | 964.06 | 0 |
| PDE, finer grid | 964.25 | 0 |

The finite differences hardly move, and the library comes towards them as its step shrinks. So more than half of the gap is the
library's time step, too long for a variance that sits near zero. The gap is not closed at 2,016 steps a year: what is
left is unexplained, one more reason to refuse the price there.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each
without being told. Each check compares the library with a number that does not come from it, with one exception: "SLV by PDE" is given the
library's own leverage, so it cannot see a mistake of the calibration (8 to 10). The limit is three
standard errors plus an allowance for the grids (0.15 against finite differences,
0.5 end to end, 1 on the vanillas). On the library as
it is, 0 of 13 comparisons give an alarm. The vanillas compared are the three-year digital at 100 % and the puts at 100 % and 60 %; the
60 % digital, already known to fail, is left out.

| Mistake | Athena moves by | Phoenix moves by | Seen by |
|---|---:|---:|---:|
| 1. leverage read at the first date's column at every step | −39.29 | −43.79 | SLV by PDE, vanillas, end to end |
| 2. sign of the step's spot-variance correction | +0.04 | +0.01 | **nothing** |
| 3. variance's atom at zero forgotten in the martingale correction | +32.55 | +6.34 | forward, Heston by PDE, Heston at 12 steps, SLV by PDE, vanillas, end to end |
| 4. spot-variance correlation not scaled by the leverage | +0.48 | +0.64 | SLV by PDE, vanillas |
| 5. factor 2 lost in the variance of the variance | +0.01 | −0.09 | Heston at 12 steps |
| 6. knock-out conditioned on the step's whole vol, not the part left once the variance is known | +0.00 | +0.00 | **nothing** |
| 7. first step's carry used at every step | +3.18 | +0.95 | forward, Heston by PDE, Heston at 12 steps, SLV by PDE, vanillas, end to end |
| 8. calibration: E[sqrt(v)]^2 in place of E[v] | −65.77 | −36.44 | SLV by PDE, vanillas, end to end |
| 9. calibration: local vol read at S0 e^x, not at the forward | −7.33 | −3.54 | vanillas, end to end |
| 10. calibration: E[v] in place of E[v given S] | −6.63 | −20.89 | vanillas, end to end |

8 of 10 are seen. The two that are not move the notes by 0.04 per 1,000 at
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

The range has 12 alternatives. The first eleven are the lines of this table other than the model;
all give the at-the-money puts back:

| Dynamics, vanillas refitted | Athena | Move | Phoenix | Move | Puts at 1 / 3 y, bp of vol | Mass at the cap |
|---|---:|---:|---:|---:|---:|---:|
| vol of vol x 0.05 | 961.22 | −8.27 | 1000.10 | −10.04 | +3 / −2 | 0 % |
| vol of vol x 0.25 | 963.87 | −5.62 | 1003.01 | −7.13 | +1 / −3 | 0 % |
| vol of vol x 0.5 | 966.43 | −3.06 | 1005.99 | −4.15 | +0 / −3 | 0 % |
| vol of vol x 0.75 | 968.23 | −1.26 | 1008.32 | −1.82 | +0 / −3 | 0 % |
| vol of vol x 1 (**the model**) | 969.49 | +0.00 | 1010.14 | +0.00 | +0 / −3 | 0 % |
| vol of vol x 1.25 | 970.38 | +0.89 | 1011.57 | +1.43 | +0 / −3 | 0 % |
| correlation -0.6 | 968.18 | −1.30 | 1009.45 | −0.69 | +0 / −3 | 0 % |
| correlation -0.9 | 970.85 | +1.37 | 1010.86 | +0.72 | +0 / −3 | 0 % |
| mean reversion halved | 970.68 | +1.20 | 1011.54 | +1.40 | +0 / −3 | 0 % |
| mean reversion doubled | 967.33 | −2.16 | 1007.79 | −2.35 | +0 / −3 | 0 % |
| fitted under one year | 969.12 | −0.36 | 1009.89 | −0.25 | +0 / −3 | 0 % |
| fitted past one year | 968.75 | −0.74 | 1008.26 | −1.88 | +0 / −3 | 0 % |

The twelfth is the model with its grid carried to 30 % of the spot (§6.6). Each has the same weight, so the 90 % point is
the second worst.

| Per 1,000 | Athena | Phoenix |
|---|---:|---:|
| Value of the model | 969.49 | 1010.14 |
| Lowest of the alternatives | 961.22 | 1000.10 |
| Highest of the alternatives | 970.85 | 1011.57 |
| 90 % point, holder of the note | 963.87 | 1003.01 |
| 90 % point, issuer of the note | 970.68 | 1011.54 |
| Reserve, holder, 90 % of this set | 5.62 | 7.13 |
| Reserve, issuer, 90 % of this set | 1.20 | 1.40 |
| **Reserve, holder, all the way to local vol (recommended)** | **8.84** | **10.63** |

**The weights are a judgement, and they matter.** No quote on this market says how random the vol is. Local vol, which
says "not at all", is a price some desks would trade at. This file recommends the last line for a holder: the whole
distance to local vol, or 4.4 and 5.3 in a portfolio's total. The data cannot justify less.

**For an issuer the figure is a lower bound.** Within the set nearly all the risk is that the model is too high, which
hurts the holder. But rough Bergomi, left out because it misses the vanillas by
0.5 vol point, puts the athena 4.1 **higher**. Part of that is
its misfit; how much was not measured.

**What the reserve does not cover:** the noise of one run (§6.7), the error on the vols themselves (multiply the vega
of §8 by the uncertainty of the vol), the vols borrowed beyond 2.1 years, hedging
costs, the issuer's credit.

## 12. Worst errors found

Per 1,000 of notional, largest first.

| Error | Size | What to do |
|---|---:|---|
| Vol of vol too high: the vanillas are lost, the two methods part, and the site prints a price all the same | 8.1, in the stressed market of §9 | refuse a price whose mass at the leverage cap exceeds 0.5 %: issue #881 |
| Local vol grid cut at 60 % of the spot | 3.5 on a digital at 60 %, 0.4 to 0.5 on the notes | issue #880 |
| Noise of one price on the site | 0.59 (one deviation) | more paths; fewer steps would pay for them on this market |

The model risk itself, up to 10.6, is not an error: it is what no quote settles.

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
