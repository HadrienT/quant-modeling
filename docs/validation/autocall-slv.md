<!-- Written by validation/render.py from validation/autocall_slv/. Do not edit here. -->

# Autocalls under stochastic local volatility: validation file

| | |
|---|---|
| **Model** | Heston variance times a leverage function, refitted to the implied vols every day |
| **Products** | Athena autocall (3 years, yearly dates) and phoenix autocall with memory (2 years, half-yearly dates), one equity index or ETF |
| **Tested on** | SPY, market of 2026-12-04, notes struck that day at a spot of 728.08 |
| **Code** | `quant-modeling`, library last changed in commit `d40ae1962a` |
| **Unit** | Every price is per 1,000 of notional: 1.00 is 0.1 % of notional |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of the **phoenix**, 2 years | **accept under conditions** | two independent methods agree to 0.2 per 1,000, and the maturity is inside SPY's listed options |
| Value of the **athena**, 3 years | **refuse on SPY; indicative only** | same accuracy, but SPY's options stop at 2.1 years: the last date rests on borrowed vols, and nobody has measured that error |
| **Hedging** either | **refuse** | no vega on the site, a delta that depends on an unstated convention, no hedging test |

| Per 1,000 of notional | Athena | Phoenix |
|---|---:|---:|
| Value on the test market | 969.9 | 1010.7 |
| Reserve for model risk, note held alone (§11) | 8.7 | 10.5 |
| Move for one vol point more (§8) | −4.7 | −4.3 |

The arithmetic is not the problem. The uncertainty is in what the model assumes: local vol gives back the same quoted
options, and puts the athena 8.7 lower and the phoenix 10.5 lower.

**Conditions of use**

1. Hold the reserve of §11.
2. Expect refusals. The site gives no price when more than 0.5 % of the probability mass sits at the leverage cap
   (§9), and this rule must stay. On SPY, these stressed markets are past it: vol of vol 3 (Feller ratio 0.05) (5.66 %); spot down 30 %, local vol held (8.90 %); spot up 20 %, local vol held (0.59 %).
3. Keep every date within the underlying's own listed options.
4. Average several runs, or use more paths: one run on the site is known to 0.59 (one deviation).
5. Subtract the issuer's credit spread separately. It is not in the price.
6. Run this file again on another underlying, another day, or a note already under way. One market and two notes on
   their first day were tested.

11 of 14 criteria pass (§6). Each failure is behind a refusal or a condition above.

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
0.84 and 1.18 in the region where the paths are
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
| Jumps in the spot | 0.2 at most, not distinguishable from the noise (0.6) | §7.1, on Heston without leverage |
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
leverage. 11 of 14 criteria pass.

| Criterion | Limit | Measured | Unit | Result |
|---|---:|---:|---:|---:|
| Flat vol: library against the exact integral | 0.05 | 0.02 | per 1,000 | pass |
| Limit cases with a known value | 0.5 | 0.09 | per 1,000 | pass |
| Heston alone: library against the challenger's PDE | 0.5 | 0.12 | per 1,000 | pass |
| SLV, same leverage: library against the PDE, 9 notes | 0.5 | 0.17 | per 1,000 | pass |
| SLV from the implied surface, no line of the library | 1 | 0.06 | per 1,000 | pass |
| Calls and puts repriced, SLV | 10 | 5.31 | bp of vol | pass |
| Digitals repriced, SLV | 1 | 0.30 | per 1,000 | pass |
| Local vol grid against the surface it comes from | 0.5 | 0.06 | per 1,000 | pass |
| Time step: 504 against 1,008 steps a year | 0.5 | 0.16 | per 1,000 | pass |
| Calibration settings, each one changed | 0.25 | 0.05 | per 1,000 | pass |
| Noise of one price on the site (one deviation) | 0.5 | 0.59 | per 1,000 | **fail** |
| Noise of one delta on the site (one deviation) | 10 | 21.41 | % of delta | **fail** |
| Stressed markets the site prices: library against the PDE | 1 | 0.16 | per 1,000 | pass |
| Planted mistakes no check sees | 0 | 2.00 | mistakes | **fail** |

The limits were written before the full campaign, but after a first look, on this same market, at the flat vol, the
same leverage, the end-to-end run, the local vol grid and the noise. Those rows are weaker evidence than the others.
One row changed since: the stressed markets now count only where the site gives a price. When it priced all of them, that
row failed by 8.0 per 1,000, at a vol of vol of 3 (§9).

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
| never called: reverse convertible, no coupon | 807.54 | 807.64 | +0.09 | 0.17 |
| never called, protection 80 % | 786.95 | 786.98 | +0.04 | 0.15 |
| phoenix called at the first date for sure | 1025.15 | 1025.15 | +0.00 | 0.00 |
| phoenix, coupons and capital certain | 1091.00 | 1091.00 | +0.00 | 0.00 |

The never-called note rests on the 60 % strike, which the model missed before issue #880 was fixed (§6.6).

### 6.3 Same leverage, two methods

The library's Monte Carlo against the challenger's finite differences, both on the leverage the library calibrated.

| Note | PDE | Library | Gap | Standard error | Gap / error |
|---|---:|---:|---:|---:|---:|
| athena, standard terms | 969.87 | 969.96 | +0.10 | 0.07 | +1.4 |
| athena, autocall level 90% | 983.70 | 983.65 | −0.05 | 0.13 | −0.4 |
| athena, autocall level 110% | 949.07 | 949.08 | +0.01 | 0.18 | +0.1 |
| athena, protection 70% | 963.35 | 963.34 | +0.00 | 0.13 | +0.0 |
| athena, protection 50% | 976.82 | 976.80 | −0.02 | 0.13 | −0.2 |
| phoenix, standard terms | 1010.65 | 1010.74 | +0.10 | 0.05 | +2.0 |
| phoenix, autocall level 105% | 1013.52 | 1013.60 | +0.08 | 0.08 | +1.0 |
| phoenix, coupon barrier 80% | 1006.29 | 1006.47 | +0.17 | 0.09 | +1.9 |
| phoenix, protection 70% | 1004.65 | 1004.83 | +0.17 | 0.12 | +1.5 |

The largest gap is 0.17 per 1,000. The five athena gaps are noise. The four phoenix gaps are
all positive, 0.08 to 0.17. They use the same random numbers, so they count for little more than one: a small
upward bias is possible, not established.

### 6.4 The vanillas inside the notes

An autocall is mostly digitals at the observation dates and a put at maturity. A model that misses them misses the
note.

| Vanilla | Surface | LV gap | LV, bp of vol | SLV gap | SLV, bp of vol | SLV standard error |
|---|---:|---:|---:|---:|---:|---:|
| digital 100%, 1 y | 648.55 | −0.47 | n/a | −0.30 | n/a | 0.47 |
| put 100%, 1 y | 58.01 | +0.13 | +3 | +0.00 | +0 | 0.09 |
| put 60%, 1 y | 5.82 | +0.00 | +0 | −0.02 | −3 | 0.03 |
| digital 60%, 1 y | 910.06 | −0.20 | n/a | −0.02 | n/a | 0.21 |
| call 120%, 1 y | 11.34 | +0.06 | +2 | +0.05 | +2 | 0.05 |
| digital 100%, 2 y | 617.30 | −0.20 | n/a | +0.29 | n/a | 0.49 |
| put 100%, 2 y | 73.17 | +0.10 | +2 | +0.06 | +1 | 0.12 |
| put 60%, 2 y | 11.94 | −0.01 | −1 | −0.02 | −1 | 0.05 |
| digital 60%, 2 y | 836.88 | −0.01 | n/a | +0.13 | n/a | 0.31 |
| call 120%, 2 y | 49.79 | +0.10 | +2 | +0.01 | +0 | 0.10 |
| digital 100%, 3 y | 593.60 | −0.09 | n/a | +0.29 | n/a | 0.38 |
| put 100%, 3 y | 80.58 | +0.05 | +1 | −0.02 | +0 | 0.13 |
| put 60%, 3 y | 16.91 | −0.01 | −1 | −0.11 | −5 | 0.06 |
| digital 60%, 3 y | 775.23 | −0.18 | n/a | −0.05 | n/a | 0.34 |
| call 120%, 3 y | 98.72 | +0.08 | +1 | −0.05 | −1 | 0.17 |

The model gives the surface back everywhere: 5 basis points of vol at worst on a call or a put, 0.3 per
1,000 on a digital, both within the noise. Local vol does too. A first version of this file found the 60 % strike missed by up to 48 basis
points; §6.6 tells what was wrong, and that it is fixed.

### 6.5 From the implied vols to the price, without the library

8 independent runs of the challenger, each with 150,000 particles to
build the leverage and 400,000 fresh paths to price:

| Note | Challenger alone | Standard error | Library | Standard error | Gap |
|---|---:|---:|---:|---:|---:|
| athena | 969.94 | 0.11 | 969.96 | 0.07 | +0.03 |
| phoenix | 1010.68 | 0.08 | 1010.74 | 0.05 | +0.06 |

The two agree to 0.06 per 1,000, inside the noise. Nothing here comes from the library: the local
vols, the leverage and the price are all computed again. Before issue #880 the challenger was higher on both notes by
more than its noise, and §6.6 tells why.

### 6.6 Local vol, and the grid that carries it

With the vol of the variance at zero the model becomes a local vol model, whose value one-dimensional finite
differences give almost exactly.

| Local vol | Athena | Phoenix |
|---|---:|---:|
| Library, Monte Carlo | 961.06 | 1000.13 |
| Challenger, on the library's grid of local vols | 961.17 | 1000.20 |
| Challenger, on the formula itself, no grid | 961.24 | 1000.26 |

The library agrees with the challenger on its own grid of local vols to 0.11 per 1,000. That is more than its noise, so
a small downward bias is likely; it is too small to matter here. To see what the grid itself costs, its nodes were
changed one way at a time. The first line is a price, the others are moves from it:

| Local vol grid | Athena, LV | Athena, SLV | Phoenix, LV | Phoenix, SLV |
|---|---:|---:|---:|---:|
| as in production | 961.16 | 969.88 | 1000.19 | 1010.65 |
| four times the dates and strikes, same range | +0.10 | +0.10 | +0.11 | +0.10 |
| strikes down to 20 % of the spot | +0.02 | +0.01 | +0.01 | +0.00 |
| strikes up to 300 % of the spot | +0.00 | +0.00 | +0.00 | +0.00 |
| strikes from 60 % of the spot, as before issue #880 | −0.53 | −0.41 | −0.68 | −0.52 |
| no grid: the formula at every point | +0.08 | n/a | +0.07 | n/a |

The 60 % vanillas, priced by finite differences and so without noise:

| Local vol grid | Put, bp of vol, 1 y | Put, bp of vol, 2 y | Put, bp of vol, 3 y | Digital, 1 y | Digital, 2 y | Digital, 3 y |
|---|---:|---:|---:|---:|---:|---:|
| as in production | +1.8 | +1.1 | +0.4 | −0.09 | −0.10 | −0.13 |
| four times the dates and strikes, same range | −1.9 | −1.2 | −1.2 | +0.07 | +0.02 | −0.04 |
| strikes down to 20 % of the spot | +1.8 | +1.3 | +0.9 | −0.09 | −0.08 | −0.07 |
| strikes up to 300 % of the spot | +1.8 | +1.1 | +0.4 | −0.09 | −0.10 | −0.13 |
| strikes from 60 % of the spot, as before issue #880 | −25.5 | −34.4 | −43.1 | −1.58 | −2.76 | −3.46 |
| no grid: the formula at every point | +0.0 | +0.0 | +0.0 | +0.00 | +0.00 | −0.01 |

With no grid the challenger gives the surface back exactly, which proves the formula and the finite differences.

**The last grid of the two tables is a defect this file found, now fixed (issue #880).** The library used to stop its
grid just under 60 % of the spot, where these notes have their protection, and held the local vol flat below. The 60 %
put came out up to 43 basis points of vol too cheap, and both notes too low by 0.4 to 0.7. The grid now goes down
to 29% of the spot, and going further changes nothing.

One reservation: at three years the lowest quoted strike is 63.4% of the spot.
Below it the surface is an extrapolation, however well the model reads it.

### 6.7 Time step and noise

| Steps a year | Athena | Standard error | Phoenix | Standard error |
|---|---:|---:|---:|---:|
| 63 | 969.82 | 0.15 | 1010.64 | 0.10 |
| 126 | 969.71 | 0.15 | 1010.66 | 0.10 |
| 252 | 969.72 | 0.14 | 1010.69 | 0.14 |
| 504 | 969.80 | 0.16 | 1010.64 | 0.13 |
| 1008 | 969.96 | 0.14 | 1010.70 | 0.11 |

The step does not matter on this market: 63 steps a year give the same prices as 1,008. The site's 504 were chosen for
markets with a more random vol. The noise does matter. Two runs of the same price on the site, at 50,000 paths, differ
only by their random numbers, and one deviation is worth 0.59 per 1,000. That misses the limit of 0.5,
narrowly: 12 seeds measure a deviation to about 20 %. The error the site prints is too small by a similar amount
(0.59 printed against
0.73 measured, on the athena at 32,768 paths). Sobol numbers bring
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
| no corrector pass | +0.01 | +0.05 |
| spot grid not concentrated (1.0) | −0.01 | +0.00 |
| local vol grid filled by the challenger's formula | −0.02 | −0.01 |

The calibration's own settings do not matter at this precision.

## 7. Rival models

| Model | Athena | Against SLV | Phoenix | Against SLV |
|---|---:|---:|---:|---:|
| SLV (the model) | 969.96 | +0.00 | 1010.74 | +0.00 |
| Local vol | 961.06 | −8.90 | 1000.13 | −10.62 |
| Heston | 970.55 | +0.59 | 1011.09 | +0.34 |
| Rough Bergomi | 973.59 | +3.63 | 1010.85 | +0.10 |
| Black-Scholes, at-the-money vol | 965.73 | −4.24 | 1033.61 | +22.87 |

A gap to SLV mixes two things: other dynamics, and vanillas that are not given back.

- **Local vol** gives the vanillas back too, and is a real rival: 961.1 against
  969.9 on the athena. It is in the reserve.
- **Heston** and **rough Bergomi** (fitted error 0.5 vol point) have a random
  vol as well and land closer to SLV, but do not give the vanillas back exactly. They support the side SLV takes. They
  do not price the note.
- **Black-Scholes** at the money is 23 away on the phoenix, because it has no smile and the 60 % put is
  far too cheap in it. It is dismissed.

| Strike / forward | Today, 1 year | Local vol, 1 year in 1 year | SLV, 1 year in 1 year |
|---|---:|---:|---:|
| 80% | 25.6 % | 24.5 % | 25.1 % |
| 90% | 21.8 % | 21.7 % | 20.9 % |
| 100% | 18.0 % | 19.8 % | 16.9 % |
| 110% | 14.9 % | 18.8 % | 14.2 % |
| 120% | 13.3 % | 18.7 % | 14.0 % |

The table shows the implied vol each model gives, seen from today, to a one-year option that starts in one year. This
is close to what an autocall depends on after its first date, and the vanillas do not fix it. (The note only survives
if the spot is below its level, so what counts is the smile on those paths; the table averages over all of them.) Local vol flattens
the smile with time: a call at 120 % is worth nearly the vol of the money. SLV keeps a smile close to today's. Smiles
have not been seen to flatten because a year went by, which is the argument for SLV over local vol, and it is an
argument, not a measurement.

### 7.1 With jumps in the spot

Bates (1996) is Heston plus jumps of log-normal size at random times. Every line is fitted again to the vols of this
surface, from one week to the last expiry the site fits; neither model has a leverage, so the move is what the jumps do
to the note, and not what they would do to the SLV. In the last two lines the jumps are imposed and only Heston's five
parameters are fitted: the jumps Bakshi, Cao and Chen (1997) found in S&P 500 options, and a crash that is our own
choice. The put struck at 60 % is the one the phoenix holds at its last date; the surface gives it 11.94.

| Model | Jumps a year | Log-size of one, %: mean ± spread | Misfit, vol points | Athena | Phoenix | Put at 60 % |
|---|---:|---:|---:|---:|---:|---:|
| Heston, no jump | 0 |  | 0.37 | 969.72 ± 0.16 | 1011.04 ± 0.15 | 11.53 ± 0.03 |
| **Bates, the site's fit** | 0.75 | +1.3 ± 3.2 | 0.36 | +0.08 ± 0.22 | −0.09 ± 0.21 | +0.13 ± 0.04 |
| Bates, number of jumps held | 0.10 | −2.8 ± 6.2 | 0.37 | +0.03 ± 0.23 | −0.07 ± 0.20 | +0.08 ± 0.05 |
| Bates, number of jumps held | 0.30 | +0.2 ± 4.7 | 0.37 | −0.04 ± 0.22 | −0.02 ± 0.21 | +0.10 ± 0.05 |
| Bates, number of jumps held | 1.00 | +1.2 ± 3.1 | 0.36 | +0.01 ± 0.20 | −0.12 ± 0.22 | +0.17 ± 0.04 |
| Bates, number of jumps held | 3.00 | +0.9 ± 2.2 | 0.35 | +0.10 ± 0.22 | −0.11 ± 0.24 | +0.30 ± 0.04 |
| Bates, jumps of Bakshi, Cao and Chen (1997) held | 0.59 | −5.0 ± 7.0 | 0.40 | −0.25 ± 0.22 | −0.02 ± 0.18 | +0.76 ± 0.04 |
| Bates, a 20 % crash every ten years held | 0.10 | −20.0 ± 10.0 | 0.39 | +0.21 ± 0.28 | −0.13 ± 0.19 | +0.01 ± 0.05 |

- **Neither note moves beyond the noise.** They are watched once or twice a year: what counts is the law of the spot over
  six months or a year, which the vanillas hold, and not how the spot got there. This measure would not see a move under
  0.6.
- **The put far from the money does move**, by up to 0.8, and that is misfit as much as jumps: its expiry is at the
  end of what the fit reads. The phoenix's own move is no larger than its noise all the same.
- **A note watched every day is another matter.** The Heston file (its §7.1) measures a put knocked in on daily closes.

## 8. Greeks

| Per 1,000, for +1 % of spot or +1 vol point | Athena | Phoenix |
|---|---:|---:|
| Delta, leverage held | +2.41 | +0.42 |
| Delta, leverage refitted, local vol fixed in strike | +6.14 | +3.85 |
| Delta, leverage refitted, smile moves with the spot | +2.28 | +0.42 |
| Gamma, leverage held | −0.18 | −0.02 |
| Vega, vols scaled together, per point at the money | −4.66 | −4.25 |
| Delta of the site, mean of 12 runs | +2.41 | +0.39 |
| Its standard error | 0.02 | 0.03 |
| Deviation of one run | 0.06 | 0.11 |

**The delta of the site is right, for the question it answers.** The mean of 12 runs agrees with the finite differences.
One run is precise on the athena. On the phoenix, whose delta is close to zero, one deviation is
21 % of the delta, which misses the limit.

**The question itself has no single answer.** All three deltas hold the starting variance fixed. When the spot rises by 1 %, what does the smile do? If it moves with the
spot, the athena's delta is 2.3. If the local vols stay fixed in strike, it is
6.1. The site gives the first kind. With a correlation of −0.75, a fall in the spot also comes with
a rise in the variance; the delta that hedges both with the spot alone was not computed.

**The vega is missing from the site** under this model, and it is a large risk: one point of vol moves the athena by
−4.7 per 1,000. The figures above come from section `greeks` of the campaign (§13): every implied
vol is scaled up and down by 2 % and the model fitted again, and the move is divided by that of the at-the-money vol
at the last date. The low strikes, whose vols are higher, move by more than one point.

## 9. Stress

| Note and market | PDE | PDE, finer less coarser | Library | Gap | Standard error | Mass at the cap |
|---|---:|---:|---:|---:|---:|---:|
| athena, every implied vol x 1.5 | 921.13 | −0.12 | 920.98 | −0.15 | 0.23 | 0 % |
| athena, every implied vol x 0.6 | 1005.05 | +0.01 | 1005.06 | +0.01 | 0.07 | 0 % |
| athena, vol of vol 3 (Feller ratio 0.05) | 964.79 | +0.30 | 956.76 | −8.03 | 0.18 | 5.66 % |
| athena, correlation -0.95 | 971.70 | −0.03 | 971.84 | +0.14 | 0.13 | 0.02 % |
| athena, spot down 30 %, local vol held | 843.57 | −0.34 | 843.82 | +0.25 | 0.25 | 8.90 % |
| athena, spot up 20 %, local vol held | 990.66 | −0.04 | 990.50 | −0.16 | 0.12 | 0.59 % |
| athena, first date in one week | 1053.75 | +0.28 | 1053.78 | +0.03 | 0.13 | 0 % |
| athena, first date tomorrow | 1054.93 | +0.87 | 1055.09 | +0.16 | 0.13 | 0 % |
| phoenix, every implied vol x 1.5 | 966.61 | −0.11 | 966.60 | −0.01 | 0.24 | 0 % |
| phoenix, every implied vol x 0.6 | 1036.83 | +0.01 | 1036.80 | −0.03 | 0.05 | 0 % |
| phoenix, vol of vol 3 (Feller ratio 0.05) | 1013.17 | +0.03 | 1012.62 | −0.55 | 0.10 | 5.66 % |
| phoenix, correlation -0.95 | 1011.67 | −0.01 | 1011.56 | −0.11 | 0.12 | 0.02 % |
| phoenix, spot down 30 %, local vol held | 899.08 | −0.34 | 899.25 | +0.18 | 0.24 | 8.90 % |
| phoenix, spot up 20 %, local vol held | 1040.35 | +0.07 | 1040.48 | +0.13 | 0.08 | 0.59 % |
| phoenix, first date in one week | 1050.59 | −0.06 | 1050.62 | +0.02 | 0.08 | 0 % |
| phoenix, first date tomorrow | 1053.58 | −0.38 | 1053.53 | −0.05 | 0.06 | 0 % |

In the markets where no more than 0.5 % of the probability mass sits at the leverage cap, the two methods stay within
0.16. **They part at a vol of vol of 3**, against 1.57 in the fit. The
next table looks for the edge. It adds the three-year at-the-money put, which the model must give back:

| Vol of vol | Feller ratio | Mass at the leverage cap | 3-year put, bp of vol | Athena, PDE | Athena, library | Standard error |
|---|---:|---:|---:|---:|---:|---:|
| 1.57 (the fit) | 0.176 | 0 % | +0 | 969.90 | 970.00 | 0.35 |
| 1.80 | 0.134 | 0 % | +0 | 970.45 | 970.41 | 0.34 |
| 2.00 | 0.109 | 0 % | +0 | 970.85 | 970.77 | 0.32 |
| 2.20 | 0.090 | 0.40 % | +0 | 971.18 | 971.12 | 0.29 |
| 2.40 | 0.075 | 1.68 % | +77 | 970.37 | 969.68 | 0.32 |
| 2.60 | 0.064 | 2.85 % | +197 | 968.89 | 966.40 | 0.36 |
| 3.00 | 0.048 | 5.66 % | +292 | 964.49 | 957.32 | 0.39 |

The model breaks between a vol of vol of 2.2 and 2.4, 1.4 to 1.5 times the fit. At 0.40 % of mass at the cap the put is right to 0 basis points of vol; at 1.68 % it is wrong by 77. The leverage would need to exceed its cap of 5, the calibration holds it there, and the vanillas
are lost. **The sign to watch is that mass.** Since issue #881, which this file opened, the site refuses the price past
0.5 %. That rule was run on every market of the two tables: it refuses 9 of 23.

**Two methods that agree are not enough.** After the two moves of the spot they still agree, because both read the same
leverage. The vanillas tell the two cases apart. They are the at-the-money puts of the moved market, both columns by the
challenger's finite differences:

| Spot | Mass at the cap | Maturity | Vol under local vol | SLV, bp of vol |
|---|---:|---:|---:|---:|
| down 30 % | 8.90 % | 1 y | 50.3 % | −145 |
| down 30 % | 8.90 % | 2 y | 42.7 % | −79 |
| down 30 % | 8.90 % | 3 y | 39.6 % | −55 |
| unchanged | 0 % | 1 y | 19.4 % | −1 |
| unchanged | 0 % | 2 y | 20.1 % | −1 |
| unchanged | 0 % | 3 y | 21.0 % | +0 |
| up 20 % | 0.59 % | 1 y | 15.4 % | −4 |
| up 20 % | 0.59 % | 2 y | 15.3 % | −3 |
| up 20 % | 0.59 % | 3 y | 16.2 % | −2 |

After the fall the model has lost the vanillas, and the refusal is right. After the rise it has not: that market is just
past the limit, and the refusal is only prudent. Either way a holder can be left without a price after a large move.

The cap explains the lost vanillas, not why the two methods part: both read the same leverage. Refining each one
says which is off:

| Athena at a vol of vol of 3 | Price | Standard error |
|---|---:|---:|
| library, 504 steps a year | 957.32 | 0.39 |
| library, 1008 steps a year | 960.53 | 0.32 |
| library, 2016 steps a year | 961.09 | 0.31 |
| PDE, usual grid | 964.49 | 0 |
| PDE, finer grid | 964.75 | 0 |

The finite differences hardly move, and the library comes towards them as its step shrinks. So more than half of the gap is the
library's time step, too long for a variance that sits near zero. The gap is not closed at 2,016 steps a year: what is
left is unexplained. The site no longer gives a price there.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each
without being told. Each check compares the library with a number that does not come from it, with one exception: "SLV by PDE" is given the
library's own leverage, so it cannot see a mistake of the calibration (8 to 10). The limit is three
standard errors plus an allowance for the grids (0.15 against finite differences,
0.5 end to end, 1 on the vanillas). On the library as
it is, 0 of 14 comparisons give an alarm. The vanillas compared are the three-year digitals and puts at 100 % and 60 %.

| Mistake | Athena moves by | Phoenix moves by | Seen by |
|---|---:|---:|---:|
| 1. leverage read at the first date's column at every step | −39.74 | −44.30 | SLV by PDE, vanillas, end to end |
| 2. sign of the step's spot-variance correction | +0.04 | −0.01 | **nothing** |
| 3. variance's atom at zero forgotten in the martingale correction | +32.31 | +6.12 | forward, Heston by PDE, Heston at 12 steps, SLV by PDE, vanillas, end to end |
| 4. spot-variance correlation not scaled by the leverage | +0.19 | +0.32 | vanillas |
| 5. factor 2 lost in the variance of the variance | +0.01 | −0.05 | Heston at 12 steps |
| 6. knock-out conditioned on the step's whole vol, not the part left once the variance is known | +0.00 | +0.00 | **nothing** |
| 7. first step's carry used at every step | +3.16 | +0.93 | forward, Heston by PDE, Heston at 12 steps, SLV by PDE, vanillas, end to end |
| 8. calibration: E[sqrt(v)]^2 in place of E[v] | −65.33 | −36.03 | SLV by PDE, vanillas, end to end |
| 9. calibration: local vol read at S0 e^x, not at the forward | −7.37 | −3.41 | vanillas, end to end |
| 10. calibration: E[v] in place of E[v given S] | −7.08 | −21.16 | vanillas, end to end |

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

The range has 11 alternatives, the lines of this table other than the model. All give the at-the-money puts
back:

| Dynamics, vanillas refitted | Athena | Move | Phoenix | Move | Puts at 1 / 3 y, bp of vol | Mass at the cap |
|---|---:|---:|---:|---:|---:|---:|
| vol of vol x 0.05 | 961.74 | −8.16 | 1000.78 | −9.89 | +4 / +1 | 0 % |
| vol of vol x 0.25 | 964.36 | −5.54 | 1003.65 | −7.02 | +1 / +0 | 0 % |
| vol of vol x 0.5 | 966.89 | −3.01 | 1006.58 | −4.08 | +0 / +0 | 0 % |
| vol of vol x 0.75 | 968.66 | −1.23 | 1008.87 | −1.79 | +0 / +0 | 0 % |
| vol of vol x 1 (**the model**) | 969.90 | +0.00 | 1010.66 | +0.00 | +0 / +0 | 0 % |
| vol of vol x 1.25 | 970.77 | +0.88 | 1012.07 | +1.40 | +0 / +0 | 0 % |
| correlation -0.6 | 968.59 | −1.30 | 1009.96 | −0.70 | +0 / +0 | 0 % |
| correlation -0.9 | 971.26 | +1.36 | 1011.41 | +0.74 | +0 / +0 | 0 % |
| mean reversion halved | 971.06 | +1.16 | 1012.04 | +1.38 | +0 / +0 | 0 % |
| mean reversion doubled | 967.78 | −2.12 | 1008.34 | −2.32 | +0 / +0 | 0 % |
| fitted under one year | 969.54 | −0.35 | 1010.41 | −0.25 | +0 / +0 | 0 % |
| fitted past one year | 969.17 | −0.73 | 1008.82 | −1.84 | +0 / +0 | 0 % |

Each has the same weight, so the 90 % point is the second worst.

| Per 1,000 | Athena | Phoenix |
|---|---:|---:|
| Value of the model | 969.90 | 1010.66 |
| Lowest of the alternatives | 961.74 | 1000.78 |
| Highest of the alternatives | 971.26 | 1012.07 |
| 90 % point, holder of the note | 964.36 | 1003.65 |
| 90 % point, issuer of the note | 971.06 | 1012.04 |
| Reserve, holder, 90 % of this set | 5.54 | 7.02 |
| Reserve, issuer, 90 % of this set | 1.16 | 1.38 |
| **Reserve, holder, all the way to local vol (recommended)** | **8.72** | **10.47** |

**The weights are a judgement, and they matter.** No quote on this market says how random the vol is. Local vol, which
says "not at all", is a price some desks would trade at. This file recommends the last line for a holder: the whole
distance to local vol, or 4.4 and 5.2 in a portfolio's total. The data cannot justify less.

**For an issuer the figure is a lower bound.** Within the set nearly all the risk is that the model is too high, which
hurts the holder. But rough Bergomi, left out because it misses the vanillas by
0.5 vol point, puts the athena 3.6 **higher**. Part of that is
its misfit; how much was not measured.

**What the reserve does not cover:** the noise of one run (§6.7), the error on the vols themselves (multiply the vega
of §8 by the uncertainty of the vol), the vols borrowed beyond 2.1 years, the vols below the lowest
quoted strike (holding the local vol flat under 60 % of the spot moves the notes by 0.4 to 0.7, §6.6), hedging costs, the
issuer's credit.

## 12. Worst errors found

Per 1,000 of notional, largest first.

| Error | Size | What to do |
|---|---:|---|
| Vol of vol too high: the vanillas are lost and the two methods part | 8.0, in the stressed market of §9 | fixed: the site refuses the price (issue #881) |
| Local vol grid cut at 60 % of the spot | 3.5 on a digital at 60 %, 0.4 to 0.7 on the notes | fixed (issue #880) |
| Noise of one price on the site | 0.59 (one deviation) | more paths; fewer steps would pay for them on this market |

The model risk itself, up to 10.5, is not an error: it is what no quote settles.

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

The market is `validation/autocall_slv/market.txt`: smoothed vols and forwards, no quote. It is
`benchmarks/data/slv_spy_2026-12-04.txt`, frozen that day, with the local vol grid the library makes since issue #880.
`benchmarks/slv_regrid.cpp` writes it from the same smoothed vols, and checks that the former strikes keep their local vols.
`api/tests/test_validation_files.py` runs in the continuous integration: it fails if this document no longer matches
its results, or if a short run of either note no longer gives the price recorded with them.

## Sources

- L. Andersen, "Simple and efficient simulation of the Heston stochastic volatility model", *Journal of
  Computational Finance* 11(3), 2008.
- D. Bates, "Jumps and stochastic volatility: exchange rate processes implicit in Deutsche Mark options", *Review of
  Financial Studies* 9(1), 1996.
- G. Bakshi, C. Cao and Z. Chen, "Empirical performance of alternative option pricing models", *Journal of Finance* 52(5),
  1997, table III.
- J. Gatheral, *The Volatility Surface*, Wiley, 2006, equation 1.10.
- J. Guyon and P. Henry-Labordère, "Being particular about calibration", *Risk*, January 2012.
- K. in 't Hout and S. Foulon, "ADI finite difference schemes for option pricing in the Heston model with
  correlation", *International Journal of Numerical Analysis and Modeling* 7(2), 2010.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
