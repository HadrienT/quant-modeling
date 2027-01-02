# Local vol on one equity index: validation file

| | |
|---|---|
| **Model** | Local vol (Dupire): one source of noise, a volatility that is a fixed function of the spot and of time, read from today's option prices |
| **Products** | European options; American put, up-and-out call, down-and-in put, one-touch and Asian call, one year, as the site's library writes them |
| **Tested on** | SPY, market of 2026-12-04, products struck that day at a spot of {{ inputs.spot | .2f }} |
| **Code** | `quant-modeling`, library last changed in commit `{{ inputs.run.commit }}` |
| **Unit** | Every price is per 1,000 of the spot, or of the payout for the one-touch: 1.00 is 0.1 % |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of a **European option** on a quoted strike, one month to two years | **accept** | the model gives the smoothed surface back to {{ vanillas.worst | .2f }} at worst. The surface itself was not compared with raw quotes here |
| Value of the **five products** | **accept under conditions** | the site is within {{ products.touch.gap | .2f }} of prices computed apart; what is left is model risk, held in reserve. For the one-touch that risk is large: ask for the stochastic local vol price beside it |
| Value of a product whose **strike is set later** (forward start, cliquet) | **refuse: use stochastic local vol**, tested in the [autocalls' file](autocall-slv.md) | the model expects the smile to lose {{ forward_smile.fall | x100 .0f }} % of its slope in 21 months (§6.6) |
| **Hedging** with the site's delta | **refuse** | the site's delta is right for the model, but the model moves the smile about twice as much as the S&P 500 does (§8) |

{{ table values }}

**Conditions of use**

1. Hold the reserve of §11, and add its line for the quotes.
2. Do not read the error the site announces as the error of the price. It estimates the solver's error, not that of the grid of local vols (§6.4).
3. Refuse a barrier or touch product of less than three months: the grid of local vols is too coarse there, and the one-touch of one month is {{ table short_touch }} off (§9).
   Refuse a one-touch whose level is at 99 % of the spot or nearer.
4. Use the grid, not the simulation, where the site offers both: 252 steps a year put the one-touch {{ simulation.touch_252.gap | .1f }} too high (§6.5).
5. Expiries beyond two years were not tested, nor strikes outside 60 % to 120 % of the spot.
6. Run this file again when the one-year vol at the money is above 30 %, a threshold of our choice: vols doubled, near 39 %, were the only stressed market that failed (§9). Run it again also on another underlying or another day. One market, and products on their first day, were tested.

{{ table criteria_count }} criteria pass (§6). Of the failures, the announced error, the simulation, the terms and the stressed markets are behind a condition above; the Asian call's delta and the theta behind
the refusal to hedge; the site's calibration and the mistake nobody saw are explained in §6.2 and §10.

## 2. Scope

**American put.** The right to sell at today's spot, at any of the daily closes of one year.

**Up-and-out call.** In one year it pays the rise of the spot, unless one of {{ inputs.closes }} daily closes was at or above 130 % of its
initial level.

**Down-and-in put.** In one year it pays the fall of the spot, only if one of the daily closes was at or below 70 % of the initial level.

**One-touch.** Pays a fixed amount in one year if one of the daily closes was at or below 80 % of the initial level.

**Asian call.** In one year it pays the rise of the average of twelve monthly closes above the initial level.

**Where the site uses local vol.** It is the model of the finite-difference grid, the default method of the Pricing page for the first four. Asked to choose a model
for a simulation (`auto`), the site takes local vol for {{ inputs.chosen_count.local_vol }} of its library's products on one underlying, those that
depend on the last spot only, and stochastic local vol for the {{ inputs.chosen_count.slv }} others. The Asian call is tested for a user who picks local vol by hand. **So the page has two defaults for the same barrier product**, local vol
on the grid and stochastic local vol by simulation; the first rival of §7 is the distance between them.

**Out of scope, and not tested here:** autocalls (their file is [autocall-slv.md](autocall-slv.md)), several underlyings, a single stock, dividends paid in
cash, digital options, a product already under way, any day other than 2026-12-04.

## 3. The model

With $F(t)$ the market's forward, under the pricing measure:

$$dS/S = (r - q)\,dt + \sigma(S,t)\,dW$$

There is one function $\sigma$ that gives back every European price. With $w(k,T)$ the implied variance times the expiry and $k = \ln(K/F)$ (Gatheral, eq. 1.10):

$$\sigma^2 = \frac{\partial_T w}{\left(1 - \dfrac{k\,\partial_k w}{2w}\right)^2 - \dfrac{(\partial_k w)^2}{4}\left(\dfrac{1}{w}+\dfrac14\right) + \dfrac{\partial_{kk} w}{2}}$$

**What the site does.** It fits {{ inputs.expiries }} expiries of SPY by an arbitrage-free formula (eSSVI), computes $\sigma$ on a grid of
{{ inputs.strikes }} strikes by {{ inputs.columns }} dates, then reads it between the nodes: a cubic in the strike, a straight line in time. The strikes go from
{{ inputs.k_low | x100 .0f }} % to {{ inputs.k_high | x100 .0f }} % of the spot; past them $\sigma$ is held flat.

**Pricing.** The first four products are solved on a grid of {{ inputs.cells }} cells, Crank-Nicolson, {{ inputs.steps_per_date }} time steps at least between two dates. The Asian call is
simulated. The sensitivities come from the same grid, by differentiating the scheme itself.

## 4. Inputs

The spot is {{ inputs.spot | .2f }}, the one-year forward {{ inputs.forward | .2f }}, and one dollar in one year is worth {{ inputs.discount | .4f }} today.

{{ table smile }}

| Input | Source | Observed? |
|---|---|---|
| Implied vols | SPY's listed options, smoothed by eSSVI | yes, between the quoted strikes |
| Vols past the quoted strikes | the same formula, carried on | **no** (§7.1) |
| Vols between two expiries | eSSVI's rule in time | **no** (§7.1) |
| Forward and discount | S&P 500 index options, SPY's projected dividends | yes, the dividends are a projection |
| The smile on a later day | follows from $\sigma(S,t)$ | **no**: the model chooses it (§6.6) |

The surface has no arbitrage where it is quoted: on 200 dates and 400 strikes each, the implied density stays above 0 (the denominator of the formula of §3 is never below {{ inputs.lowest_density | .2f }}) and the variance
grows with the expiry everywhere.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| A volatility with its own noise | {{ table slv_touch_range }} on the one-touch with the plain options given back, {{ table rough_touch }} if it is rough | §7 |
| Jumps in the spot | {{ table jumps_on_heston }} on the one-touch | §7, Bates less Heston, both fitted to the same vols |
| A smile that keeps its slope with time | not separated from the line above; it matters most when the strike is set later | §6.6 |
| Dividends paid in cash | **not measured** | the forward carries them as a yield |
| Random rates | **not measured here** | the autocalls' file found 0.3 at most on a three-year note |
| Bid-offer, cost of the hedge | **not measured** | needs option quotes with their spreads |

## 6. Tests

A second set of pricers was written from published formulas, with no code in common with the library (`challenger.py`): the formula above on the
fitted expiries ("the surface's formulas" below), with no grid of local vols, then its own finite differences, and a simulation as a third opinion. {{ table criteria_count }} criteria pass.

{{ table criteria_table }}

These limits were written after a first run. Only those of §10 were fixed before, and two checks were added to them after the first try, as said there.

### 6.1 Is the challenger right?

- Under a flat vol, products with twelve dates have an answer by successive integrals. The gaps are
  {{ challenger.up_out.gap | .0e }} (up-and-out call), {{ challenger.down_out.gap | .0e }} (down-and-out put) and {{ challenger.no_touch.gap | .0e }} (no-touch).
- It gives the options of the surface back to {{ challenger.surface_bp | .2f }} bp of vol.
- A finer grid moves the five products by {{ table own_refined }} at most.
- Its simulation agrees with its grid, within the noise (table of §6.4).

### 6.2 From the quotes to the local vol

On the {{ surface.frozen.nodes }} nodes within the quoted strikes and the {{ surface.frozen.past_band }} outside, the library's local vol is ours to
{{ surface.frozen.nodes_worst | .0e }} vol point. Between the nodes, half of the points are within {{ surface.frozen.between_median | .3f }} vol point,
99 % within {{ surface.frozen.between_99 | .2f }}, and the worst is {{ surface.frozen.between_worst | .2f }} off.

The site's whole calibration was also run on vols read on this surface, which its formula can fit exactly. It misses one by {{ surface.quotes_worst_bp | .0f }} bp at worst, on the
shortest expiries: **a fail against our limit**. The code says why: it first smooths the at-the-money variance from one expiry to the next, so that two expiries that contradict each other do
not make a local vol near zero. The price of that choice is {{ table refit_worst }} at most on the five products, on top of the gaps of §6.4.

### 6.3 Plain options

What the model is for: the price of each option less the surface's, and in brackets the same in bp of vol. Calls from 100 % up, puts below.

{{ table vanillas }}

### 6.4 The five products

The site's own route was run from the product's name to its answer, only the database being replaced by the frozen market.

{{ table products }}

- **The solver is right**: on the same grid of local vols, both sides agree to {{ table solver_worst }}.
- **For the American put, the down-and-in put and the one-touch, the error that remains comes from the grid of local vols**, {{ products.touch.gap | .2f }} on the one-touch. For the up-and-out call it is the
  solver's.
- **The site does not announce it.** It announces {{ products.touch.announced | .3f }} for the one-touch, the solver's error alone.

One run of the Asian call has a noise of {{ noise.deviation | .2f }}, and the site announces {{ noise.announced | .2f }}. The mean of {{ noise.runs }} runs is {{ noise.gap | +.3f }} ± {{ noise.se | .3f }} from ours.

### 6.5 The simulation as a check

The site offers a simulation as a check of its grid. The table is for the plain simulation, at a fixed number of steps a year. The site's multilevel method, which combines several step lengths to remove this bias,
is the one that prices the Asian call in §6.4. ± is one standard error, here and below.

{{ table simulation }}

These gaps hold that of the grid of local vols too (§6.4). Shorter steps bring the one-touch and the Asian call closer. They do not help the American put: a simulation finds its exercise
rule by regression, and a rule that is not the best one gives a price too low. A user who compares the two methods on the one-touch must not blame the grid.

### 6.6 The smile the model expects later

Three-month options struck at the spot of a later day, priced by our simulation and turned into implied vols:

{{ table forward_smile }}

**The slope goes from {{ forward_smile.rows.0.slope | .1f }} points today to {{ forward_smile.rows.3.slope | .1f }} in 21 months.** We read this as a defect of the model: nothing suggests that a market's smile flattens because time goes by. That is a judgement, not a measurement of this file. Products whose
strike is set later live on this slope, hence the refusal of §1. The [Heston file](heston.md) measures it on a cliquet.

## 7. Rival models

Moves from the model. Each rival is fitted to the same options; the misfit is its error on them.

{{ table rivals }}

- **Stochastic local vol** gives the plain options back exactly as local vol does, and puts all five products higher, by {{ table slv_moves }}. Nothing in the quotes
  says which is right. If this is the right model, the page's default prices are too low. Of the three
  levels of vol of vol tried, the middle one does not give the middle move on the one-touch.
- **Heston** and **Bates** miss the vols by {{ table heston_misfit }} point or so, so part of their moves is the misfit, not the dynamics.
- **Jumps**, compared with Heston, move the one-touch by {{ table jumps_on_heston }}. Our reading: a fall that jumps past a level does not spend days near it.
- **Rough Bergomi** has the largest misfit, {{ table rough_misfit }} point, and the largest move, {{ table rough_touch }} on the one-touch. Its volatility is random too, and it goes the other way. It sets the holder's reserve there.

### 7.1 Other readings of the same quotes

{{ table surfaces }}

The choices the quotes leave open move a price by {{ table surfaces_worst }} at most. The quotes themselves count more: an error of 0.2 vol point on each expiry, drawn at random, moves the one-touch
by {{ surfaces.touch.noise | .1f }}.

## 8. Greeks

The site's figures against bumps of our prices. When the spot moves, the local vol stays the same function of the spot, and the strikes and
barriers keep their value in dollars.

{{ table greeks }}

**The site's figures are right for the model, with one defect.** The first date of the grid of local vols is {{ first_column.days | .1f }} days away, and the vol of that date stands for every day before. At today's spot it
reads {{ first_column.today_grid | .1f }} % where the formula gives {{ first_column.today | .1f }} %. Doing the same in our own formula gives most of the deltas' gaps:

{{ table first_column }}

The rest of the Asian call's gap shrinks with the step of its simulation: {{ first_column.asian_steps.126 | .1f }} % at 126 steps a year, {{ first_column.asian_steps.252 | .1f }} % at the site's 252,
{{ first_column.asian_steps.504 | .1f }} % at 504. The theta reads the vol of today and is the most affected: {{ table touch_theta_gap }} % too small for the one-touch. The up-and-out call's gamma and theta
are near zero, and their relative error is large.
The page gives no gamma and no theta for the Asian call, and its vega only node by node; the table shows the sum.

**The delta has several answers.** Under local vol, when the spot falls by 1 %, the one-year at-the-money vol rises by {{ greeks.ratio.model | .1f }} times what the slope of the smile alone would say (our prices, spot moved by ± 1 %). On S&P 500
options of six months to one year, from 2013 to 2026, the ratio that hedged best was {{ greeks.ratio.measured | .2f }} (`quant-research`, `studies/hedging/note.md`).

{{ table deltas }}

The second line is interpolated between the other two. Against the second line, the site's delta is too large by {{ table delta_too_large }} of itself on the two puts and the one-touch, and too small by
{{ table delta_too_small }} on the two calls. No hedge of these products was tested: the
study is on plain options.

## 9. Stress

**Other markets.** The library's solver against ours, both on the same grid of local vols. In brackets, the gap. When the spot moves, the product is struck again at the new spot: no position
already open was stressed.

{{ table stress_markets }}

**Harder terms**, on the market of the day:

{{ table stress_terms }}

Terms not named are those of §2. Two things come out:

- **Short products suffer from the grid of local vols**, which has two dates only before the first expiry. The one-month one-touch is {{ table short_touch }} off, and the solver alone, or the error
  announced, show nothing of it.
- **Near the spot, the solver's own error grows**, to {{ table terms_worst }} for a level at 99.5 %. There the site announces an error of the right size.

With vols doubled the solver's gap reaches {{ table market_worst }}.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each. On the library as it is,
{{ table planted_alarms }} comparisons give an alarm.

{{ table planted }}

{{ table planted_count }} are seen. The one that is not moves no compared price by more than {{ table harmless }}: the local vol jumps at an expiry, and reading it on the wrong side for one
time step is nearly nothing.

**A first run saw only seven.** Two of the three others also left the prices alone: a year of weekly or daily dates hides what one date does. Comparisons on products with four dates were added, and
the forgotten exercise date was planted again, because the first attempt, badly written, removed no date. The limits of the other checks did not change. The mistakes and the checks have the same author.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): among plausible alternatives, the value a firm is 90 %
confident to exit at. The reserve is the distance to it. The {{ reserve.alternatives }} alternatives are the lines of §7 except Black-Scholes,
with equal weights. With so few, the 90 % point is the worst one.

{{ table reserve }}

The holder's reserve on the one-touch rests on rough Bergomi alone; without it, it would be {{ table touch_without_rough }}.

The line for the quotes is the 90 % point of a normal error whose deviation is the noise line of §7.1: 0.2 vol point on each expiry is our assumption, not a measured bid-offer.

**What the reserve does not cover:** the gaps of §6.4, hedging costs, the issuer's credit.

## 12. Worst errors found

Per 1,000, largest first.

| Error | Size | Now |
|---|---:|---|
| Grid of local vols, one-month one-touch | {{ table short_touch }} | remains, not announced: refused (issue #1089) |
| Simulation at 252 steps a year, one-touch | {{ simulation.touch_252.gap | .1f }} | remains: read the grid |
| Touch level 0.5 % from the spot | {{ table terms_worst }} | remains: announced, and refused |
| Vols doubled, down-and-in put | {{ table market_worst }} | remains: condition 6 |
| The site's calibration on vols it can fit | {{ surface.quotes_worst_bp | .0f }} bp of vol, {{ table refit_worst }} on a product | a choice of the code (§6.2) |
| Grid of local vols, one-year one-touch | {{ products.touch.gap | .2f }} | remains, and not announced |
| First days of the grid of local vols | {{ table asian_delta_gap }} % of the Asian call's delta, {{ table grid_delta_gap }} % at most on the others | remains: see §8 (issue #1089) |

## 13. Run it again

```bash
pip install . scipy                                 # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.local_vol.run                  # every section, {{ table run_minutes }} minutes on 4 cores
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
