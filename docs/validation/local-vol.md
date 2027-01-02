<!-- Written by validation/render.py from validation/local_vol/. Do not edit here. -->

# Local vol on one equity index: validation file

| | |
|---|---|
| **Model** | Local vol (Dupire): one source of noise, a volatility that is a fixed function of the spot and of time, read from today's option prices |
| **Products** | European options; American put, up-and-out call, down-and-in put, one-touch and Asian call, one year, as the site's library writes them |
| **Tested on** | SPY, market of 2026-12-04, products struck that day at a spot of 728.08 |
| **Code** | `quant-modeling`, library last changed in commit `1c635320a3` |
| **Unit** | Every price is per 1,000 of the spot, or of the payout for the one-touch: 1.00 is 0.1 % |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of a **European option** on a quoted strike, one month to two years | **accept** | the model gives the smoothed surface back to 0.12 at worst. The surface itself was not compared with raw quotes here |
| Value of the **five products** | **accept under conditions** | the site is within 0.23 of prices computed apart; what is left is model risk, held in reserve. For the one-touch that risk is large: ask for the stochastic local vol price beside it |
| Value of a product whose **strike is set later** (forward start, cliquet) | **refuse: use stochastic local vol**, tested in the [autocalls' file](autocall-slv.md) | the model expects the smile to lose 74 % of its slope in 21 months (§6.6) |
| **Hedging** with the site's delta | **refuse** | the site's delta is right for the model, but the model moves the smile about twice as much as the S&P 500 does (§8) |

| Per 1,000 | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Value on the test market | 60.7 | 74.4 | 41.4 | 237.4 | 54.4 |
| Reserve for the holder (§11) | 3.6 | 0.0 | 2.4 | 21.9 | 0.8 |
| Reserve for the seller (§11) | 2.3 | 5.3 | 2.6 | 9.9 | 0.8 |
| To add for the quotes, either side (§11) | 0.5 | 0.7 | 0.6 | 2.2 | 0.2 |
| Move for one vol point more on every local vol (§8) | +4.2 | −3.0 | +4.2 | +18.0 | +2.6 |

**Conditions of use**

1. Hold the reserve of §11, and add its line for the quotes.
2. Do not read the error the site announces as the error of the price. It estimates the solver's error, not that of the grid of local vols (§6.4).
3. Refuse a barrier or touch product of less than three months: the grid of local vols is too coarse there, and the one-touch of one month is −1.4 off (§9).
   Refuse a one-touch whose level is at 99 % of the spot or nearer.
4. Use the grid, not the simulation, where the site offers both: 252 steps a year put the one-touch 1.2 too high (§6.5).
5. Expiries beyond two years were not tested, nor strikes outside 60 % to 120 % of the spot.
6. Run this file again when the one-year vol at the money is above 30 %, a threshold of our choice: vols doubled, near 39 %, were the only stressed market that failed (§9). Run it again also on another underlying or another day. One market, and products on their first day, were tested.

10 of 19 criteria pass (§6). Of the failures, the announced error, the simulation, the terms and the stressed markets are behind a condition above; the Asian call's delta and the theta behind
the refusal to hedge; the site's calibration and the mistake nobody saw are explained in §6.2 and §10.

## 2. Scope

**American put.** The right to sell at today's spot, at any of the daily closes of one year.

**Up-and-out call.** In one year it pays the rise of the spot, unless one of 246 daily closes was at or above 130 % of its
initial level.

**Down-and-in put.** In one year it pays the fall of the spot, only if one of the daily closes was at or below 70 % of the initial level.

**One-touch.** Pays a fixed amount in one year if one of the daily closes was at or below 80 % of the initial level.

**Asian call.** In one year it pays the rise of the average of twelve monthly closes above the initial level.

**Where the site uses local vol.** It is the model of the finite-difference grid, the default method of the Pricing page for the first four. Asked to choose a model
for a simulation (`auto`), the site takes local vol for 10 of its library's products on one underlying, those that
depend on the last spot only, and stochastic local vol for the 30 others. The Asian call is tested for a user who picks local vol by hand. **So the page has two defaults for the same barrier product**, local vol
on the grid and stochastic local vol by simulation; the first rival of §7 is the distance between them.

**Out of scope, and not tested here:** autocalls (their file is [autocall-slv.md](autocall-slv.md)), several underlyings, a single stock, dividends paid in
cash, digital options, a product already under way, any day other than 2026-12-04.

## 3. The model

With $F(t)$ the market's forward, under the pricing measure:

$$dS/S = (r - q)\,dt + \sigma(S,t)\,dW$$

There is one function $\sigma$ that gives back every European price. With $w(k,T)$ the implied variance times the expiry and $k = \ln(K/F)$ (Gatheral, eq. 1.10):

$$\sigma^2 = \frac{\partial_T w}{\left(1 - \dfrac{k\,\partial_k w}{2w}\right)^2 - \dfrac{(\partial_k w)^2}{4}\left(\dfrac{1}{w}+\dfrac14\right) + \dfrac{\partial_{kk} w}{2}}$$

**What the site does.** It fits 16 expiries of SPY by an arbitrage-free formula (eSSVI), computes $\sigma$ on a grid of
162 strikes by 50 dates, then reads it between the nodes: a cubic in the strike, a straight line in time. The strikes go from
29 % to 184 % of the spot; past them $\sigma$ is held flat.

**Pricing.** The first four products are solved on a grid of 800 cells, Crank-Nicolson, 32 time steps at least between two dates. The Asian call is
simulated. The sensitivities come from the same grid, by differentiating the scheme itself.

## 4. Inputs

The spot is 728.08, the one-year forward 756.44, and one dollar in one year is worth 0.9507 today.

| Strike / spot | 70 % | 80 % | 90 % | 100 % | 110 % | 120 % |
|---|---:|---:|---:|---:|---:|---:|
| Implied vol, one year | 30.4 % | 26.7 % | 23.0 % | 19.4 % | 16.0 % | 13.8 % |

| Input | Source | Observed? |
|---|---|---|
| Implied vols | SPY's listed options, smoothed by eSSVI | yes, between the quoted strikes |
| Vols past the quoted strikes | the same formula, carried on | **no** (§7.1) |
| Vols between two expiries | eSSVI's rule in time | **no** (§7.1) |
| Forward and discount | S&P 500 index options, SPY's projected dividends | yes, the dividends are a projection |
| The smile on a later day | follows from $\sigma(S,t)$ | **no**: the model chooses it (§6.6) |

The surface has no arbitrage where it is quoted: on 200 dates and 400 strikes each, the implied density stays above 0 (the denominator of the formula of §3 is never below 0.26) and the variance
grows with the expiry everywhere.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| A volatility with its own noise | +5.8 to +9.9 on the one-touch with the plain options given back, −21.9 if it is rough | §7 |
| Jumps in the spot | −9.0 to +0.2 on the one-touch | §7, Bates less Heston, both fitted to the same vols |
| A smile that keeps its slope with time | not separated from the line above; it matters most when the strike is set later | §6.6 |
| Dividends paid in cash | **not measured** | the forward carries them as a yield |
| Random rates | **not measured here** | the autocalls' file found 0.3 at most on a three-year note |
| Bid-offer, cost of the hedge | **not measured** | needs option quotes with their spreads |

## 6. Tests

A second set of pricers was written from published formulas, with no code in common with the library (`challenger.py`): the formula above on the
fitted expiries ("the surface's formulas" below), with no grid of local vols, then its own finite differences, and a simulation as a third opinion. 10 of 19 criteria pass.

| Criterion | Limit | Measured | Result |
|---|---:|---:|---:|
| Local vol at the grid's nodes, against the formula | 0.01 vol point | under 0.00001 vol point | pass |
| Local vol between the nodes, 99 % of points | 0.25 vol point | 0.14 vol point | pass |
| Plain options against the surface, worst price | 0.25 | 0.12 | pass |
| Plain options worth 0.1 or more, worst | 10 bp of vol | 6.1 bp of vol | pass |
| Site's price of the five products, against ours from the surface's formulas | 0.25 | 0.23 | pass |
| Solver alone, the same local vol grid on both sides | 0.05 | 0.021 | pass |
| **The site's calibration on vols it can fit**, worst quote | 10 bp of vol | 28 bp of vol | **fail** |
| **Gap beyond the error the site announces** | 0.05 | 0.22 | **fail** |
| Asian call: one deviation of one run of the site | 0.25 | 0.07 | pass |
| **Plain simulation, 252 steps a year**, as a check of the grid | 0.5 | 1.15 | **fail** |
| Site's delta: the four on the grid | 1 % | 0.7 % | pass |
| **Site's delta: Asian call** | 1 % | 1.8 % | **fail** |
| Site's vega | 1 % | 0.7 % | pass |
| Site's gamma, per 1 % squared | 0.05 | 0.023 | pass |
| **Site's theta**, per day | 0.01 | 0.040 | **fail** |
| **Stressed markets**, same local vol grid on both sides | 0.25 | 0.47 | **fail** |
| **Hard terms**, same local vol grid on both sides | 0.25 | 0.48 | **fail** |
| **Hard terms**, against ours from the surface's formulas | 0.25 | 1.43 | **fail** |
| **Planted mistakes no test sees** | 0 | 1 | **fail** |

These limits were written after a first run. Only those of §10 were fixed before, and two checks were added to them after the first try, as said there.

### 6.1 Is the challenger right?

- Under a flat vol, products with twelve dates have an answer by successive integrals. The gaps are
  −1e-04 (up-and-out call), 4e−05 (down-and-out put) and 3e−04 (no-touch).
- It gives the options of the surface back to 0.05 bp of vol.
- A finer grid moves the five products by 0.0009 at most.
- Its simulation agrees with its grid, within the noise (table of §6.4).

### 6.2 From the quotes to the local vol

On the 3596 nodes within the quoted strikes and the 4504 outside, the library's local vol is ours to
6e−07 vol point. Between the nodes, half of the points are within 0.007 vol point,
99 % within 0.14, and the worst is 0.26 off.

The site's whole calibration was also run on vols read on this surface, which its formula can fit exactly. It misses one by 28 bp at worst, on the
shortest expiries: **a fail against our limit**. The code says why: it first smooths the at-the-money variance from one expiry to the next, so that two expiries that contradict each other do
not make a local vol near zero. The price of that choice is 0.13 at most on the five products, on top of the gaps of §6.4.

### 6.3 Plain options

What the model is for: the price of each option less the surface's, and in brackets the same in bp of vol. Calls from 100 % up, puts below.

| Strike / spot | 1 month | 3 months | 6 months | 1 year | 18 months | 2 years |
|---|---:|---:|---:|---:|---:|---:|
| 60 % | +0.000 | −0.001 (−1.4) | +0.000 (−0.1) | +0.004 (+0.5) | +0.005 (+0.5) | not quoted |
| 70 % | +0.001 (+3.1) | −0.003 (−1.2) | +0.003 (+0.4) | +0.011 (+0.8) | +0.013 (+0.7) | +0.015 (+0.7) |
| 80 % | −0.001 (−1.0) | −0.006 (−1.0) | +0.012 (+1.0) | +0.022 (+1.0) | +0.023 (+0.8) | +0.025 (+0.8) |
| 90 % | −0.015 (−3.3) | −0.010 (−0.8) | +0.026 (+1.3) | +0.036 (+1.2) | +0.032 (+0.9) | +0.037 (+0.9) |
| 100 % | −0.070 (−6.1) | −0.017 (−0.9) | +0.032 (+1.2) | +0.051 (+1.4) | +0.043 (+1.0) | +0.052 (+1.0) |
| 110 % | not quoted | −0.005 (−0.5) | +0.043 (+2.0) | +0.071 (+1.9) | +0.063 (+1.3) | +0.077 (+1.4) |
| 120 % | not quoted | −0.002 (−1.4) | +0.018 (+3.0) | +0.088 (+3.6) | +0.107 (+2.6) | +0.119 (+2.3) |

### 6.4 The five products

The site's own route was run from the product's name to its answer, only the database being replaced by the frozen market.

| Product | Ours | Ours, simulated ± one standard error | Site | Gap | Gap of the solver alone | Error announced |
|---|---:|---:|---:|---:|---:|---:|
| American put | 60.64 | — | 60.69 | +0.05 | −0.002 | 0.006 |
| Up-and-out call | 74.41 | 74.45 ± 0.04 | 74.39 | −0.02 | −0.021 | 0.023 |
| Down-and-in put | 41.36 | 41.34 ± 0.11 | 41.43 | +0.07 | +0.002 | 0.002 |
| One-touch | 237.16 | 236.99 ± 0.32 | 237.38 | +0.23 | +0.005 | 0.005 |
| Asian call | 54.31 | 54.31 ± 0.02 | 54.35 | +0.05 | — | 0.07 (noise) |

- **The solver is right**: on the same grid of local vols, both sides agree to 0.02.
- **For the American put, the down-and-in put and the one-touch, the error that remains comes from the grid of local vols**, 0.23 on the one-touch. For the up-and-out call it is the
  solver's.
- **The site does not announce it.** It announces 0.005 for the one-touch, the solver's error alone.

One run of the Asian call has a noise of 0.07, and the site announces 0.07. The mean of 48 runs is −0.012 ± 0.011 from ours.

### 6.5 The simulation as a check

The site offers a simulation as a check of its grid. The table is for the plain simulation, at a fixed number of steps a year. The site's multilevel method, which combines several step lengths to remove this bias,
is the one that prices the Asian call in §6.4. ± is one standard error, here and below.

| Simulation less exact | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| 252 steps a year | −0.12 ± 0.03 | −0.05 ± 0.01 | +0.12 ± 0.01 | +1.15 ± 0.15 | +0.13 ± 0.00 |
| 1008 steps a year | −0.17 ± 0.03 | +0.00 ± 0.02 | +0.10 ± 0.01 | +0.48 ± 0.15 | +0.04 ± 0.00 |

These gaps hold that of the grid of local vols too (§6.4). Shorter steps bring the one-touch and the Asian call closer. They do not help the American put: a simulation finds its exercise
rule by regression, and a rule that is not the best one gives a price too low. A user who compares the two methods on the one-touch must not blame the grid.

### 6.6 The smile the model expects later

Three-month options struck at the spot of a later day, priced by our simulation and turned into implied vols:

| A three-month option struck | strike 90 % | 100 % | 110 % | 90 % less 110 %, points |
|---|---:|---:|---:|---:|
| Today | 25.2 % | 17.7 % | 13.1 % | 12.2 |
| In 3 months | 24.8 % | 19.3 % | 17.8 % | 7.0 |
| In 9 months | 24.6 % | 20.4 % | 19.9 % | 4.8 |
| In 21 months | 24.1 % | 20.8 % | 20.9 % | 3.1 |

**The slope goes from 12.2 points today to 3.1 in 21 months.** We read this as a defect of the model: nothing suggests that a market's smile flattens because time goes by. That is a judgement, not a measurement of this file. Products whose
strike is set later live on this slope, hence the refusal of §1. The [Heston file](heston.md) measures it on a cliquet.

## 7. Rival models

Moves from the model. Each rival is fitted to the same options; the misfit is its error on them.

| Model | Misfit, vol points | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|---:|
| **The model** | given back | **60.6** | **74.4** | **41.4** | **237.2** | **54.3** |
| **Stochastic local vol** | given back | +2.1 | +3.8 | +2.5 ± 0.1 | +7.7 ± 0.4 | +0.6 |
| Stochastic local vol, half the vol of vol | given back | +1.4 | +2.1 ± 0.1 | +1.8 ± 0.1 | +9.9 ± 0.4 | +0.3 |
| Stochastic local vol, a quarter more vol of vol | given back | +2.3 | +4.2 | +2.6 ± 0.1 | +5.8 ± 0.4 | +0.8 |
| Heston | 0.37 | +1.6 | +3.3 | +1.2 ± 0.1 | +2.3 ± 0.3 | −0.2 |
| Bates: jumps fitted | 0.36 | +1.7 ± 0.1 | +2.9 ± 0.1 | +1.3 ± 0.1 | +2.5 ± 0.3 | −0.4 |
| Bates: jumps of Bakshi, Cao and Chen (1997) | 0.40 | +1.6 ± 0.1 | +2.8 ± 0.1 | −0.4 ± 0.1 | −6.6 ± 0.3 | −0.3 |
| Bates: a crash imposed | 0.39 | +2.2 ± 0.1 | +4.5 ± 0.1 | −0.2 ± 0.1 | −3.7 ± 0.4 | +0.1 |
| Rough Bergomi | 0.51 | −3.6 ± 0.1 | +5.3 | −2.4 ± 0.1 | −21.9 ± 0.5 | −0.8 |
| Black-Scholes, dismissed | no smile | +1.6 | −38.2 | −27.2 | +123.0 | +1.5 |

- **Stochastic local vol** gives the plain options back exactly as local vol does, and puts all five products higher, by 0.6 to 7.7. Nothing in the quotes
  says which is right. If this is the right model, the page's default prices are too low. Of the three
  levels of vol of vol tried, the middle one does not give the middle move on the one-touch.
- **Heston** and **Bates** miss the vols by 0.37 point or so, so part of their moves is the misfit, not the dynamics.
- **Jumps**, compared with Heston, move the one-touch by −9.0 to +0.2. Our reading: a fall that jumps past a level does not spend days near it.
- **Rough Bergomi** has the largest misfit, 0.51 point, and the largest move, −21.9 on the one-touch. Its volatility is random too, and it goes the other way. It sets the holder's reserve there.

### 7.1 Other readings of the same quotes

| Another reading of the same quotes | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Local vol held flat past the last quoted strikes | −0.01 | +0.01 | −0.01 | −0.02 | +0.00 |
| Variance linear in time between two expiries | +0.00 | −0.05 | +0.00 | +0.00 | +0.00 |
| Each expiry fitted on its own (SVI) | −0.01 | −0.04 | −0.01 | −0.02 | +0.00 |
| 0.2 vol point of noise on each expiry, one deviation | 0.35 | 0.54 | 0.48 | 1.74 | 0.14 |

The choices the quotes leave open move a price by 0.05 at most. The quotes themselves count more: an error of 0.2 vol point on each expiry, drawn at random, moves the one-touch
by 1.7.

## 8. Greeks

The site's figures against bumps of our prices. When the spot moves, the local vol stays the same function of the spot, and the strikes and
barriers keep their value in dollars.

| Move of the price | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Spot + 1 %, local vol held: ours | −6.44 | +2.01 | −5.90 | −27.61 | +3.89 |
| Spot + 1 %, local vol held: site | −6.47 | +2.02 | −5.94 | −27.75 | +3.82 |
| The same move of the delta: ours | +0.395 | −0.054 | +0.488 | +1.571 | +0.521 |
| The same move of the delta: site | +0.394 | −0.045 | +0.488 | +1.548 | none |
| Every local vol + 1 point: ours | +4.19 | −3.01 | +4.22 | +18.04 | +2.56 |
| Every local vol + 1 point: site | +4.19 | −3.02 | +4.22 | +18.03 | +2.54 |
| Rate + 1 point: ours | −3.75 | +2.14 | −3.18 | −14.50 | +2.72 |
| Rate + 1 point: site | −3.76 | +2.11 | −3.18 | −14.52 | +2.73 |
| One day: ours | −0.070 | +0.005 | −0.118 | −0.251 | −0.260 |
| One day: site | −0.061 | +0.001 | −0.109 | −0.211 | none |

**The site's figures are right for the model, with one defect.** The first date of the grid of local vols is 9.5 days away, and the vol of that date stands for every day before. At today's spot it
reads 17.0 % where the formula gives 17.4 %. Doing the same in our own formula gives most of the deltas' gaps:

|  | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Price moved by the first days held | −0.04 | +0.01 | −0.05 | −0.19 | −0.05 |
| Site's delta, gap in % | +0.5 | +0.2 | +0.7 | +0.5 | −1.8 |
| Ours with the local vol of the first days held, gap in % | +0.5 | +0.4 | +0.6 | +0.5 | −1.0 |

The rest of the Asian call's gap shrinks with the step of its simulation: −2.5 % at 126 steps a year, −1.8 % at the site's 252,
−1.5 % at 504. The theta reads the vol of today and is the most affected: 16 % too small for the one-touch. The up-and-out call's gamma and theta
are near zero, and their relative error is large.
The page gives no gamma and no theta for the Asian call, and its vega only node by node; the table shows the sum.

**The delta has several answers.** Under local vol, when the spot falls by 1 %, the one-year at-the-money vol rises by 2.5 times what the slope of the smile alone would say (our prices, spot moved by ± 1 %). On S&P 500
options of six months to one year, from 2013 to 2026, the ratio that hedged best was 1.31 (`quant-research`, `studies/hedging/note.md`).

| Spot + 1 % | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Smile following the spot | −2.7 | +3.5 | −1.5 | −10.9 | +7.1 |
| Smile moving as measured on the S&P 500 | −4.7 | +2.7 | −3.8 | −19.7 | +5.4 |
| **Local vol, the site's** | −6.4 | +2.0 | −5.9 | −27.6 | +3.9 |

The second line is interpolated between the other two. Against the second line, the site's delta is too large by 28 % to 35 % of itself on the two puts and the one-touch, and too small by
34 % to 39 % on the two calls. No hedge of these products was tested: the
study is on plain options.

## 9. Stress

**Other markets.** The library's solver against ours, both on the same grid of local vols. In brackets, the gap. When the spot moves, the product is struck again at the new spot: no position
already open was stressed.

| Market | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Vols doubled | 134.0 (+0.07) | 56.4 (+0.24) | 127.4 (+0.47) | 414.3 (+0.02) | 99.8 (−0.11) |
| Vols halved | 25.1 (+0.00) | 58.8 (+0.00) | 2.0 (+0.00) | 38.9 (−0.01) | 32.9 (+0.01) |
| Smiles flatter by half | 58.7 (−0.01) | 51.0 (−0.01) | 32.9 (−0.01) | 218.3 (−0.01) | 53.0 (−0.04) |
| Spot down 20 %, local vol held, struck at the new spot | 143.5 (+0.00) | 16.6 (−0.02) | 130.4 (+0.10) | 505.6 (+0.01) | 124.2 (+0.01) |
| Spot up 20 %, local vol held, struck at the new spot | 50.3 (−0.01) | 34.6 (−0.01) | 11.6 (+0.03) | 118.0 (+0.01) | 54.1 (+0.00) |
| Rate up 5 points | 44.7 (−0.01) | 82.2 (−0.03) | 27.9 (+0.00) | 173.0 (−0.01) | 68.6 (−0.02) |
| Rate down 7 points | 95.4 (+0.01) | 56.7 (−0.01) | 69.1 (+0.01) | 355.3 (+0.01) | 36.9 (−0.02) |

**Harder terms**, on the market of the day:

| Product | Terms | Ours | Gap of the solver alone | Whole gap | Error announced |
|---|---|---:|---:|---:|---:|
| Up-and-out call | barrier 102 %, strike 90 % | 0.38 | +0.000 | −0.002 | 0.000 |
| Up-and-out call | barrier 100.5 %, strike 90 % | 0.11 | +0.001 | −0.002 | 0.000 |
| Down-and-in put | barrier 98 % | 57.92 | +0.001 | +0.048 | 0.001 |
| Down-and-in put | barrier 99.5 % | 57.93 | +0.001 | +0.048 | 0.001 |
| One-touch | level 98 % | 761.03 | −0.023 | −0.319 | 0.002 |
| One-touch | level 99 % | 821.34 | −0.112 | −0.172 | 0.544 |
| One-touch | level 99.5 % | 851.46 | −0.478 | −0.236 | 0.620 |
| One-touch | level 99.5 %, four dates | 503.31 | −0.372 | −0.446 | 0.404 |
| American put | four exercise dates | 59.83 | +0.000 | +0.046 | 0.002 |
| American put | strike 130 % | 300.17 | +0.000 | +0.000 | 0.000 |
| Up-and-out call | one month, 20 closes, barrier 105 % | 10.28 | −0.001 | +0.063 | 0.001 |
| One-touch | one month, 20 closes, level 95 % | 259.23 | −0.012 | −1.428 | 0.007 |
| American put | one month, every close | 19.57 | +0.000 | −0.070 | 0.000 |
| One-touch | three months, 62 closes, level 90 % | 233.04 | −0.006 | −0.231 | 0.004 |
| Up-and-out call | two years, every close, barrier 150 % | 113.76 | −0.059 | −0.083 | 0.083 |
| Down-and-in put | two years, every close | 61.60 | +0.007 | +0.046 | 0.010 |
| American put | two years, every close | 79.48 | −0.002 | +0.028 | 0.001 |

Terms not named are those of §2. Two things come out:

- **Short products suffer from the grid of local vols**, which has two dates only before the first expiry. The one-month one-touch is −1.4 off, and the solver alone, or the error
  announced, show nothing of it.
- **Near the spot, the solver's own error grows**, to 0.48 for a level at 99.5 %. There the site announces an error of the right size.

With vols doubled the solver's gap reaches 0.47.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each. On the library as it is,
0 of 21 comparisons give an alarm.

| Mistake | Seen by |
|---|---|
| Local vol: curvature of the smile counted for half | local vol, node by node, plain options, the four products on the grid, the Asian call, vega |
| Local vol: strikes measured from the spot, not the forward | local vol, node by node, plain options, the four products on the grid, the Asian call, vega |
| Local vol: column after an expiry read in the interval before | local vol, node by node, plain options, the four products on the grid, vega |
| Local vol: grid cut at the lowest quoted strike, flat below | plain options |
| Equation: local vol not read anew when an expiry is crossed | **nobody** |
| Equation: grid point on the barrier counted as fully alive | the four products on the grid, vega |
| Equation: no damped step after a barrier or exercise date | gamma near a barrier, four dates |
| Equation: last exercise date before expiry forgotten | four exercise dates |
| Simulation: second-order term with the wrong sign | the Asian call |
| Sensitivities: vol's factor lost in the adjoint | vega |

9 of 10 are seen. The one that is not moves no compared price by more than 0.027: the local vol jumps at an expiry, and reading it on the wrong side for one
time step is nearly nothing.

**A first run saw only seven.** Two of the three others also left the prices alone: a year of weekly or daily dates hides what one date does. Comparisons on products with four dates were added, and
the forgotten exercise date was planted again, because the first attempt, badly written, removed no date. The limits of the other checks did not change. The mistakes and the checks have the same author.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): among plausible alternatives, the value a firm is 90 %
confident to exit at. The reserve is the distance to it. The 8 alternatives are the lines of §7 except Black-Scholes,
with equal weights. With so few, the 90 % point is the worst one.

| Per 1,000 | American put | Up-and-out call | Down-and-in put | One-touch | Asian call |
|---|---:|---:|---:|---:|---:|
| Lowest alternative | −3.6 | +2.1 | −2.4 | −21.9 | −0.8 |
| Highest alternative | +2.3 | +5.3 | +2.6 | +9.9 | +0.8 |
| **Reserve for the holder**, 90 % point | 3.6 | 0.0 | 2.4 | 21.9 | 0.8 |
| **Reserve for the seller**, 90 % point | 2.3 | 5.3 | 2.6 | 9.9 | 0.8 |
| **To add for the quotes**, either side | 0.5 | 0.7 | 0.6 | 2.2 | 0.2 |

The holder's reserve on the one-touch rests on rough Bergomi alone; without it, it would be 6.6.

The line for the quotes is the 90 % point of a normal error whose deviation is the noise line of §7.1: 0.2 vol point on each expiry is our assumption, not a measured bid-offer.

**What the reserve does not cover:** the gaps of §6.4, hedging costs, the issuer's credit.

## 12. Worst errors found

Per 1,000, largest first.

| Error | Size | Now |
|---|---:|---|
| Grid of local vols, one-month one-touch | −1.4 | remains, not announced: refused (issue #1089) |
| Simulation at 252 steps a year, one-touch | 1.2 | remains: read the grid |
| Touch level 0.5 % from the spot | 0.48 | remains: announced, and refused |
| Vols doubled, down-and-in put | 0.47 | remains: condition 6 |
| The site's calibration on vols it can fit | 28 bp of vol, 0.13 on a product | a choice of the code (§6.2) |
| Grid of local vols, one-year one-touch | 0.23 | remains, and not announced |
| First days of the grid of local vols | 1.8 % of the Asian call's delta, 0.7 % at most on the others | remains: see §8 (issue #1089) |

## 13. Run it again

```bash
pip install . scipy                                 # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.local_vol.run                  # every section, about 40 minutes on 4 cores
python -m validation.local_vol.run products         # one section
python -m validation.local_vol.planted build        # the copy with the planted mistakes
python -m validation.local_vol.planted              # and the checks on it
python -m validation.render                         # writes the numbers into this document
```

The market is `validation/autocall_slv/market.txt`: smoothed vols and forwards, no quote. `api/tests/test_validation_files.py` and `api/tests/test_validation_local_vol.py` run in the
continuous integration: they fail if this document no longer matches its results, or if the library no longer gives the prices recorded with them.

## Sources

- B. Dupire, "Pricing with a smile", *Risk* 7(1), 1994.
- J. Gatheral, *The Volatility Surface*, Wiley, 2006, chapter 1.
- J. Gatheral and A. Jacquier, "Arbitrage-free SVI volatility surfaces", *Quantitative Finance* 14(1), 2014.
- J. Corbetta, P. Cohort, I. Laachir and C. Martini, "Robust calibration and arbitrage-free interpolation of SSVI slices", *Decisions in Economics and Finance* 42, 2019.
- D. Tavella and C. Randall, *Pricing Financial Instruments: The Finite Difference Method*, Wiley, 2000.
- P. Wilmott, J. Dewynne and S. Howison, *Option Pricing: Mathematical Models and Computation*, Oxford Financial Press, 1993.
- L. Bergomi, *Stochastic Volatility Modeling*, CRC Press, 2016, chapter 2, on the skew-stickiness ratio of local vol.
- G. Bakshi, C. Cao and Z. Chen, "Empirical performance of alternative option pricing models", *Journal of Finance* 52(5), 1997, table III.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
