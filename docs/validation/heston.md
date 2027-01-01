<!-- Written by validation/render.py from validation/heston/. Do not edit here. -->

# Heston on one equity index: validation file

| | |
|---|---|
| **Model** | Heston: a spot whose variance is random, reverts to a mean, and is correlated with the spot. Five parameters fitted to the implied vols |
| **Products** | European options; down-and-in put, forward-start call and locally capped cliquet, one year, as the site's library writes them |
| **Tested on** | SPY, market of 2026-12-04, products struck that day at a spot of 728.08 |
| **Code** | `quant-modeling`, library last changed in commit `83926021f6` |
| **Unit** | Every price is per 1,000 of the spot, or of the notional for the cliquet: 1.00 is 0.1 % |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of the **three exotics**, one year | **accept under conditions** | the simulation agrees with exact prices to 0.11 at worst; what is left is model risk, held in reserve |
| Value of a **European option** | **refuse: read the implied vol surface** | the formula is right, the fit is not perfect: up to 5.3 away from the surface at two years |
| **Hedging** the three | **refuse** | the site's figures are right for a delta whose variance stays put; with the variance following the spot the put's delta is 2.3 times as large, and no hedge was tested to choose |

| Per 1,000 | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|
| Value on the test market | 42.6 | 77.5 | 69.0 |
| Reserve for the holder (§11) | 2.8 | 1.7 | 8.1 |
| Reserve for the seller (§11) | 1.4 | 1.7 | 0.3 |
| Move for one vol point more (§8) | 5.0 | 3.0 | 0.8 |

**Conditions of use**

1. Hold the reserve of §11.
2. Read the fit before the price. Refuse the price when the vols are missed by more than 0.5 point (root mean square) or when the
   expiries the product depends on are missed by more than 1 point.
3. Refuse a cliquet when the vol of vol $\xi$ is over 2 (§9). The site itself refuses a price whose formula has not converged (§6.2).
4. One run is enough for the put's delta: one deviation is 0.5 % of it (§8).
5. Run this file again on another underlying or another day. One market and three products on their first day were tested.

13 of 17 criteria pass (§6). Each failure of the model or of the site is behind a refusal or a condition
above; the last one is about the tests themselves (§10).

## 2. Scope

**Down-and-in put.** In one year it pays the fall of the spot below its initial level, but only if one of the daily closes was at or below
70 % of that level. It is the risk an investor sells in a reverse convertible.

**Forward-start call.** In three months the strike is set at the spot of that day. In one year it pays the rise above that strike.

**Locally capped cliquet.** Each of four quarters gives the return of the quarter, not less than 0 and not more than 3 %. The sum is
paid in one year.

**European options** are tested because the model is fitted to them.

**Use:** the value and the risks of such an option on an index or ETF with listed options.

**Out of scope, and not tested here:** autocalls (their file is [autocall-slv.md](autocall-slv.md)), American options under Heston (issue
#782), several underlyings, random rates, a single stock, a product already under way, any day other than 2026-12-04.

## 3. The model

With $F(t)$ the market's forward, under the pricing measure:

$$dS/S = (r - q)\,dt + \sqrt{v}\,dW_1,\qquad dv = \kappa(\theta - v)\,dt + \xi\sqrt{v}\,dW_2,\qquad d\langle W_1,W_2\rangle = \rho\,dt$$

**Calibration.** The five parameters minimise the sum of squared price errors, each divided by the option's vega, over
112 points of the smoothed implied vols, from 0.05 to 2.03 years. The fit of this
market, made by the site's own code:

| $v_0$ | $\kappa$ | $\theta$ | $\xi$ | $\rho$ | Feller ratio |
|---:|---:|---:|---:|---:|---:|
| 0.0402 | 4.47 | 0.0540 | 1.62 | −0.75 | 0.18 |

A Feller ratio below 1 means that the variance reaches zero. Here it is far below, and it spends much of its time there.

**Pricing.** A European is a sum of cosines of the characteristic function (Fang and Oosterlee), the number of terms doubled from 160
until the last one is negligible, up to 8,192. The exotics are simulated: 64 steps a year, Andersen's
quadratic-exponential scheme for the variance, Sobol numbers, 50,000 paths asked. The put is the European's formula less a simulated put
that dies at the barrier. The sensitivities come from a second run whose variance is
stepped by Euler's scheme, 504 times a year; the put's integrates the payoff exactly over the spot's own Brownian motion, from one crossing of a
level to the next, instead of smoothing its thresholds (issue #747); below a Feller ratio of 1, those to the five parameters are differences of bumped prices at 128 steps.

## 4. Inputs

| Input | Source | Observed? |
|---|---|---|
| Implied vols | SPY's listed options, smoothed by an arbitrage-free formula (eSSVI) | yes |
| Forward and discount | S&P 500 index options, SPY's projected dividends | yes, the dividends are a projection |
| $v_0$, $\theta$ | the level of the vols at short and long expiries | yes, nearly |
| $\kappa$, $\xi$, $\rho$ | the shape of the smile and how it flattens with the expiry | **together only**: a faster reversion and a higher vol of vol partly cancel (§7) |
| The smile three months from now | none | **no**: the forward-start call and the cliquet depend on it |

The market file was frozen for the first validation file, with a fit on longer expiries ($\kappa$ = 4.03,
$\xi$ = 1.57). The site no longer uses the expiries beyond SPY's last forward, and this file uses the fit the site makes now.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| The exact shape of the smile, which five parameters cannot follow | up to 5.3 on a plain option | §6.4 |
| Another future smile | the largest item on the cliquet, 8.1 | §7 |
| Jumps in the spot | −1.8 to +1.5 on the cliquet, −1.6 to +0.1 on the put, 0.2 at most on the forward-start call | §7, Bates fitted to the same vols |
| Rates that move | **not measured here** | the autocalls' file found 0.3 at most on a three-year note, no more than its noise |
| Dividends paid in cash | **not measured** | the forward carries them as a yield |
| Bid-offer, cost of the hedge | **not measured** | needs option quotes with their spreads |

## 6. Tests

A second set of pricers was written from published formulas, with no code in common with the library (`challenger.py`).
13 of 17 criteria pass.

| Criterion | Limit | Measured | Result |
|---|---:|---:|---:|
| Formula: published prices | 1e-08 | 0.0000000006 | pass |
| Formula: library against the challenger, SPY's parameters | 1e-06 | 0.000000004 | pass |
| Formula: 2,000 random sets in a market's range, worst | 1 bp of vol | 0.01 bp of vol | pass |
| Formula: 2,000 random sets in the whole box of the search, worst of those priced | 1 bp of vol | 0.53 bp of vol | pass |
| Calibration: fit error above another optimiser's | 0.01 vol point | 0.0005 vol point | pass |
| Calibration: known parameters found again | 0.001 | 0.000000 | pass |
| Calibration: exotics' move for a noise of 0.2 vol point on every quote | 0.5 | 0.16 | pass |
| Fit to SPY's vols, root mean square | 0.5 vol point | 0.37 vol point | pass |
| **Fit to SPY's vols**, worst | 1 vol point | 1.47 vol point | **fail** |
| **Plain options against the surface**, worst price | 1 | 5.3 | **fail** |
| Exotics: simulation against the exact price | 0.25 | 0.11 | pass |
| Exotics: one run of the site, distance to the exact price in its own errors | 3 | 0.8 | pass |
| Exotics: one deviation of one run | 0.5 | 0.15 | pass |
| **Exotics in stressed markets**: simulation, many paths, against the exact price | 0.5 | 1.0 | **fail** |
| Delta of the site: put and forward start | 1 % | 0.1 % | pass |
| Delta of the site: cliquet | 1 % | 0.1 % | pass |
| **Planted mistakes no test sees** | 0 | 1 | **fail** |

These limits were written after a first run of the formula, of the exotics and of the fit. Only those of §10 were fixed before anything
was run.

### 6.1 Is the challenger right?

- Its characteristic function solves the model's two differential equations, integrated numerically: the largest gap is
  8e−11. This test uses no complex logarithm, where Heston formulas usually go wrong.
- Its prices are the published ones (Fang and Oosterlee, at 1 and 10 years).
- The variance at a future date has a known law, so the forward-start call and the cliquet are single integrals, exact to many digits.
- The down-and-in put is solved by finite differences; a finer grid moves it by 0.0007. A separate simulation, which draws
  the variance from its exact law, gives 42.50 ± 0.12, against 42.59.

### 6.2 The formula

On SPY's parameters, 84 options from one week to four years and from 60 % to 140 % of the spot differ by
4e−09 at most, per 1,000. The same comparison on
random parameters, in basis points of vol:

| | Sets | Refused | Over 1 bp | Worst |
|---|---:|---:|---:|---:|
| A market's range | 2000 | 0 | 0 | 0.01 |
| The whole box the calibration may search | 2000 | 41 | 0 | 0.53 |

With a very high vol of vol and a Feller ratio under 0.01, the 8,192 terms are not enough, and the library refuses the price. **The first campaign
of this file**, on commit `8e491e512c`, got 29 wrong prices there instead, the worst by 272 bp of vol, and no warning (issue #851, repaired since). The fit of SPY is
far from that region.

### 6.3 The calibration

Another optimiser, on errors in vol, finds a fit of the same quality (0.374 vol point against
0.374) with close parameters, and moves the three exotics by 0.02 at most. Vols made with known parameters
give them back to one part in a million. A random error of 0.2 point on every quote moves $\kappa$ by
0.14, but the exotics by 0.16 at most: errors on the parameters compensate.

### 6.4 The fit

The errors of the model, in vol points:

| Expiry, years | Root mean square | Worst | at strike / forward |
|---|---:|---:|---:|
| 0.05 | 0.75 | −1.47 | 92 % |
| 0.07 | 0.45 | +0.67 | 98 % |
| 0.08 | 0.43 | +0.65 | 95 % |
| 0.11 | 0.12 | −0.22 | 89 % |
| 0.15 | 0.26 | +0.34 | 110 % |
| 0.21 | 0.22 | −0.41 | 104 % |
| 0.29 | 0.31 | −0.55 | 105 % |
| 0.36 | 0.36 | −0.46 | 95 % |
| 0.46 | 0.32 | −0.44 | 100 % |
| 0.61 | 0.25 | −0.37 | 100 % |
| 0.79 | 0.20 | +0.32 | 127 % |
| 1.03 | 0.16 | −0.22 | 76 % |
| 1.53 | 0.34 | +0.65 | 112 % |
| 2.03 | 0.56 | +1.03 | 114 % |

The misfit is at both ends: a few weeks, and two years. What it costs on plain options, model less surface:

| Call, strike / spot | 0.25 y | 0.5 y | 1 y | 2 y |
|---|---:|---:|---:|---:|
| 70 % | +0.1 | +0.2 | −0.2 | −0.2 |
| 80 % | +0.2 | −0.1 | −0.4 | +0.4 |
| 90 % | +0.0 | −0.6 | −0.6 | +1.5 |
| 100 % | −0.6 | −1.2 | −0.3 | +3.2 |
| 110 % | −0.3 | −0.8 | +0.3 | +4.9 |
| 120 % | +0.0 | +0.1 | +0.3 | +5.3 |

At one year, where the three exotics end, the model is within 0.6. **At two years it is not usable for an option the market quotes.** The surface gives those
prices directly.

### 6.5 The three exotics

| Product | Exact | Library, 1.6 million paths | Gap | One run of the site | One deviation of one run |
|---|---:|---:|---:|---:|---:|
| Down-and-in put | 42.59 | 42.61 ± 0.02 | +0.01 | 42.56 ± 0.12 | 0.11 |
| Forward-start call | 77.48 | 77.48 ± 0.05 | +0.00 | 77.63 ± 0.18 | 0.15 |
| Capped cliquet | 68.95 | 69.06 ± 0.01 | +0.11 | 68.97 ± 0.06 | 0.05 |

The site's own route was run from the product's name to its answer, only the database being replaced by the frozen market.
The gap of the cliquet is real, small, and comes from the time step:

| Steps a year | Forward-start call | Capped cliquet |
|---|---:|---:|
| 4 | +0.93 ± 0.03 | +5.47 ± 0.01 |
| 8 | +0.36 ± 0.02 | +3.51 ± 0.02 |
| 16 | +0.16 ± 0.05 | +1.55 ± 0.02 |
| 32 | +0.04 ± 0.06 | +0.45 ± 0.01 |
| 64 | +0.02 ± 0.06 | +0.11 ± 0.01 |
| 252 | +0.00 ± 0.06 | +0.03 ± 0.02 |

## 7. Rival models

Moves from the model, with each rival's error on the same vols:

| Model | Misfit, vol points | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|---:|
| **The model** | 0.37 | **42.6** | **77.5** | **69.0** |
| Heston, mean reversion halved | 0.56 | +0.3 | −1.7 | −0.6 |
| Heston, mean reversion doubled | 0.57 | −0.6 | +1.0 | +0.2 |
| Heston, vol of vol a third lower | 0.66 | +0.1 | −0.4 | −1.0 |
| Heston, vol of vol a third higher | 0.48 | −0.2 | +0.3 | +0.3 |
| Heston, correlation weaker by 0.1 | 0.86 | −2.8 | −1.5 | −2.3 |
| Heston, correlation stronger by 0.1 | 0.95 | +2.0 | +2.7 | +0.8 |
| Heston, fitted to expiries up to one year | 0.41 | +0.6 | +1.2 | −0.1 |
| Heston, fitted to expiries from three months | 0.68 | −0.1 | −0.9 | −0.7 |
| Local vol | given back | −1.1 | +1.7 | −8.1 |
| Stochastic local vol | given back | +1.4 | −0.2 | −0.1 |
| Rough Bergomi | 0.51 | −3.5 | −4.9 | −2.4 |
| Black-Scholes at the money, dismissed | no smile | −28.5 | +2.8 | −16.6 |

- **Heston with one parameter held elsewhere.** Halving or doubling $\kappa$ misses the vols by 0.57 point, against 0.37 at best:
  the quotes prefer the fit, but not by much, because $\xi$ makes up for part of it. The three exotics then move by 1.7 at most.
- **Local vol** gives every vanilla back and puts the cliquet 8.1 lower. In local vol the smile fades with time, and a
  capped quarterly return lives on the future smile. Smiles have not been seen to fade because a year went by: this is an argument for Heston, not
  a measurement.
- **Stochastic local vol** gives the vanillas back and has Heston's future smile. It is the better model where it runs. It confirms the
  forward-start call and the cliquet, and puts the put higher.
- **Rough Bergomi** misses the vols by more than Heston and is lower on all three.

### 7.1 With jumps in the spot

Bates (1996) is Heston plus jumps of log-normal size at random times. Every line below is fitted again to the vols of the surface from one week to the
last expiry of this file, so the vanillas are the same and the move is what the jumps do to the exotic. In the last two lines the jumps are imposed and only Heston's
five parameters are fitted: the jumps Bakshi, Cao and Chen (1997) found in S&P 500 options, and a crash that is our own choice.

| Model | Jumps a year | Log-size of one, %: mean ± spread | Misfit, vol points | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|---:|---:|---:|
| Heston, no jump | 0 |  | 0.37 | 42.7 ± 0.08 | 77.5 ± 0.05 | 69.0 ± 0.02 |
| **Bates, the site's fit** | 0.75 | +1.3 ± 3.2 | 0.36 | +0.1 ± 0.11 | +0.0 ± 0.10 | −0.6 ± 0.03 |
| Bates, number of jumps held | 0.10 | −2.8 ± 6.2 | 0.37 | −0.1 ± 0.11 | +0.0 ± 0.08 | +0.1 ± 0.03 |
| Bates, number of jumps held | 0.30 | +0.2 ± 4.7 | 0.37 | +0.0 ± 0.11 | +0.0 ± 0.08 | −0.2 ± 0.03 |
| Bates, number of jumps held | 1.00 | +1.2 ± 3.1 | 0.36 | +0.1 ± 0.12 | +0.0 ± 0.10 | −0.8 ± 0.02 |
| Bates, number of jumps held | 3.00 | +0.9 ± 2.2 | 0.35 | +0.1 ± 0.10 | −0.2 ± 0.07 | −1.8 ± 0.02 |
| Bates, jumps of Bakshi, Cao and Chen (1997) held | 0.59 | −5.0 ± 7.0 | 0.40 | −1.6 ± 0.12 | −0.1 ± 0.11 | +1.3 ± 0.03 |
| Bates, a 20 % crash every ten years held | 0.10 | −20.0 ± 10.0 | 0.39 | −1.3 ± 0.10 | +0.2 ± 0.08 | +1.5 ± 0.03 |

- **The vols do not ask for jumps, and do not rule them out.** The best fit gains 0.01 vol point on Heston. It finds small jumps, up as well
  as down. Large falls fit almost as well: the quotes cannot tell them from a random vol.
- **The cliquet moves, and its sign depends on which jumps.** Frequent small jumps lower it and large falls raise it. Our reading: a quarter's return is capped and floored,
  so it pays for the middle of the law of a quarter, whose shape the jumps change.
- **The put knocked in at 70 % is cheaper with large falls** and does not move with small ones, within the noise.
- **The forward-start call at the money hardly moves**: 0.2 at most, near the noise.

## 8. Greeks

One run of the site gives every sensitivity. The table shows the mean of four runs, with one deviation between runs in brackets, against bumps of the exact
prices. A level already struck, the first quarter's or the barrier, stays where it is.

| Move of the price | Down-and-in put, exact | site | Forward-start call, exact | site | Capped cliquet, exact | site |
|---|---:|---:|---:|---:|---:|---:|
| Spot + 1 % | −1.61 | −1.62 (0.01) | +0.77 | +0.77 (0.00) | +1.61 | +1.61 (0.01) |
| Today's variance + 0.01 | +1.71 | +1.70 (0.01) | +0.36 | +0.37 (0.01) | −0.03 | −0.03 (0.02) |
| Long-run variance + 0.01 | +5.92 | +5.91 (0.04) | +6.32 | +6.31 (0.04) | −0.26 | −0.28 (0.02) |
| Mean reversion + 1 | +1.65 | +1.65 (0.04) | +3.43 | +3.43 (0.04) | −0.55 | −0.58 (0.04) |
| Vol of vol + 0.1 | −0.40 | −0.38 (0.01) | −1.05 | −1.05 (0.01) | +0.41 | +0.42 (0.01) |
| Correlation + 0.1 | −1.48 | −1.48 (0.02) | +0.74 | +0.76 (0.02) | −3.14 | −3.17 (0.01) |

**The site's figures are right within their noise**, with one remark: the cliquet's
sensitivity to the vol of vol keeps a bias of 4 %, more than noise explains.

**The first campaign failed here.** On commit `8e491e512c` the second run took 64 steps a year, too few for Euler's scheme when the variance often
touches zero: the cliquet's delta was 5.7 % too low and its sensitivity to the long-run variance had the wrong sign (issue #888). That run now
takes 504 steps.

**The put's noise was eight times as large** while its thresholds were smoothed: 3.8 % of the delta for one deviation of one run, against
0.5 % since they are integrated (issue #747, pull request #1033: the library's commit named at the top gives the first figure).

**The delta has two answers.** With $\rho$ = −0.75, a fall in the spot comes with a rise of the variance. The site gives the first line and says that the smile
moves with the spot. A trader who hedges with the spot alone needs the second:

| Exact prices | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|
| Spot + 1 %, variance unchanged | −1.61 | +0.77 | +1.61 |
| Spot + 1 %, variance moving with it as the model expects | −3.69 | +0.34 | +1.65 |
| Every implied vol up by 1 point at the money, model fitted again | +5.02 | +2.98 | +0.79 |

The last line is the move for one more vol point: every implied vol is scaled up and down by 2 %, the model fitted again, and the move divided by that of
the one-year vol at the money.

## 9. Stress

The library at the site's step against the exact prices, one change at a time from the fit of SPY:

| Change | Feller ratio | Down-and-in put | gap | Forward-start call | gap | Capped cliquet | gap |
|---|---:|---:|---:|---:|---:|---:|---:|
| Vol of vol doubled | 0.05 | 34.7 | −0.02 ± 0.05 | 64.1 | +0.23 ± 0.10 | 69.5 | +1.00 ± 0.03 |
| Vol of vol halved | 0.74 | 43.0 | −0.01 ± 0.06 | 86.5 | −0.02 ± 0.04 | 62.9 | +0.03 ± 0.02 |
| Correlation −0.95 | 0.18 | 45.3 | −0.01 ± 0.05 | 75.7 | +0.03 ± 0.06 | 76.6 | −0.08 ± 0.03 |
| Correlation 0 | 0.18 | 27.0 | +0.10 ± 0.08 | 80.1 | +0.13 ± 0.12 | 50.7 | −0.11 ± 0.03 |
| Variances times 4 (vol doubled) | 0.18 | 112.1 | −0.05 ± 0.05 | 129.2 | +0.25 ± 0.16 | 69.5 | +0.10 ± 0.04 |
| Variances divided by 4 (vol halved) | 0.18 | 9.9 | −0.03 ± 0.04 | 50.0 | +0.06 ± 0.04 | 63.7 | +0.06 ± 0.02 |
| Mean reversion divided by 8 | 0.02 | 25.2 | −0.03 ± 0.04 | 48.2 | +0.03 ± 0.07 | 56.5 | −0.11 ± 0.02 |
| Vol of vol doubled, mean reversion divided by 4 | 0.01 | 19.3 | +0.04 ± 0.04 | 43.5 | +0.09 ± 0.08 | 54.9 | −0.17 ± 0.02 |

The scheme holds, except for the cliquet when the vol of vol doubles: 1.0 too high. Between the fit and that point, at the mean
reversion of the fit:

| Vol of vol | Feller ratio | Capped cliquet | Gap |
|---|---:|---:|---:|
| 1.8 | 0.15 | 69.6 | +0.22 ± 0.03 |
| 2 | 0.12 | 70.1 | +0.36 ± 0.03 |
| 2.25 | 0.10 | 70.4 | +0.69 ± 0.03 |
| 2.5 | 0.08 | 70.4 | +0.90 ± 0.03 |
| 3 | 0.05 | 70.0 | +0.98 ± 0.03 |
| 4 | 0.03 | 67.8 | +0.87 ± 0.03 |

The gap passes 0.5 a little above a vol of vol of 2, hence the condition of §1. The last line of the table before shows that a slow reversion removes
the error: the condition is then stricter than needed.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each. The limits
were fixed before. On the library as it is, 0 of 22 comparisons give an alarm.

| Mistake | Seen by |
|---|---|
| Formula: today's variance used as the long-run one | formula on SPY, random parameters, known parameters found again, fit error, the three exotics |
| Formula: first term of the series not halved | formula on SPY, random parameters, known parameters found again, fit error, the three exotics |
| Formula: series cut too close to the centre | formula on SPY, random parameters, known parameters found again |
| Formula: number of terms never increased | formula on SPY, random parameters, known parameters found again, fit error, the three exotics |
| Calibration: every error divided by the first quote's vega | fit error |
| Calibration: first screening of the starting points cut to two iterations | **nobody** |
| Simulation: variance's atom at zero forgotten in the martingale correction | forward, 12 steps a year, the three exotics |
| Simulation: factor 2 lost in the variance of the variance | 12 steps a year, the three exotics |
| Simulation: first step's carry used at every step | forward, 12 steps a year, the three exotics |
| Simulation: spot's own noise not reduced by the correlation | 12 steps a year, the three exotics |

9 of 10 are seen. The one that is not proves little: only the screening of the starting points is cut, and the two best
then go on to the end, to the same fit. It was meant to be a worse mistake than it is. Mistake 8 is seen on the products, and still better by the check
at 12 steps a year, borrowed from the first file. The mistakes and the checks have the same author.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): among plausible alternatives, the value a firm is 90 %
confident to exit at. The reserve is the distance to it. The 11 alternatives are the lines of §7 except Black-Scholes,
with equal weights; the 90 % point is the second worst.

| Per 1,000 | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|
| Lowest alternative | −3.6 | −4.9 | −8.1 |
| Highest alternative | +2.0 | +2.7 | +0.8 |
| Reserve for the holder, 90 % point | 2.8 | 1.7 | 2.4 |
| Reserve for the seller, 90 % point | 1.4 | 1.7 | 0.3 |

**For the holder of a cliquet this file recommends more**: the whole distance to local vol, 8.1, in place of the 90 % point. No quote settles
the future smile, and local vol is a price some desks would trade at. The table of §1 carries that figure.

**What the reserve does not cover:** the error on the vols (multiply the last line of §1's table by it), the noise of one run, jumps (§7.1: up to 1.5 against the seller of a cliquet, more than the
seller's reserve, and 1.6 against the holder of the put, less than the holder's), hedging costs,
the issuer's credit.

## 12. Worst errors found

Per 1,000, largest first. The second and the fourth were found by the first campaign, on commit `8e491e512c`, and have been repaired since.

| Error | Size | Now |
|---|---:|---|
| Plain options at two years priced off the surface | 5.3 | remains: use the surface; the site prints the fit error |
| Cliquet's sensitivities from an Euler run with too long a step | 5.7 % of the delta, wrong sign on the long-run variance | repaired (issue #888); 0.1 % of the delta |
| Cliquet's price when the vol of vol doubles | 1.0 | remains: refuse over a vol of vol of 2 |
| Formula cut at 8,192 terms without a word | 272 bp of vol, far from any market | repaired (issue #851): the price is refused |

## 13. Run it again

```bash
pip install . scipy                                 # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.heston.run                     # every section, about eight minutes on 4 cores
python -m validation.heston.run exotics             # one section
python -m validation.heston.planted build           # the copy with the planted mistakes
python -m validation.heston.planted                 # and the checks on it, two minutes
python -m validation.render                         # writes the numbers into this document
```

The market is `benchmarks/data/slv_spy_2026-12-04.txt`: smoothed vols and forwards, no quote. `api/tests/test_validation_files.py` and `api/tests/test_validation_heston_bermudan.py` run in the continuous
integration: they fail if this document no longer matches its results, or if the library no longer gives the fit and the prices recorded with them. They do not
cover the sensitivities.

## Sources

- S. Heston, "A closed-form solution for options with stochastic volatility", *Review of Financial Studies* 6(2), 1993.
- A. Lewis, *Option Valuation under Stochastic Volatility*, Finance Press, 2000.
- H. Albrecher, P. Mayer, W. Schoutens and J. Tistaert, "The little Heston trap", *Wilmott Magazine*, 2007.
- F. Fang and C. Oosterlee, "A novel pricing method for European options based on Fourier-cosine series expansions", *SIAM Journal on
  Scientific Computing* 31(2), 2008.
- L. Andersen, "Simple and efficient simulation of the Heston stochastic volatility model", *Journal of Computational Finance* 11(3), 2008.
- D. Bates, "Jumps and stochastic volatility: exchange rate processes implicit in Deutsche Mark options", *Review of Financial Studies* 9(1), 1996.
- G. Bakshi, C. Cao and Z. Chen, "Empirical performance of alternative option pricing models", *Journal of Finance* 52(5), 1997, table III.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
