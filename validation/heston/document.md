# Heston on one equity index: validation file

| | |
|---|---|
| **Model** | Heston: a spot whose variance is random, reverts to a mean, and is correlated with the spot. Five parameters fitted to the implied vols |
| **Products** | European options; down-and-in put, forward-start call and locally capped cliquet, one year, as the site's library writes them |
| **Tested on** | SPY, market of 2026-12-04, products struck that day at a spot of {{ inputs.spot | .2f }} |
| **Code** | `quant-modeling`, library last changed in commit `{{ inputs.run.commit }}` |
| **Unit** | Every price is per 1,000 of the spot, or of the notional for the cliquet: 1.00 is 0.1 % |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value of the **three exotics**, one year | **accept under conditions** | the simulation agrees with exact prices to {{ exotics.cliquet.gap | .2f }} at worst; what is left is model risk, held in reserve |
| Value of a **European option** | **refuse: read the implied vol surface** | the formula is right, the fit is not perfect: up to {{ vanillas.worst | .1f }} away from the surface at two years |
| **Hedging** the three | **refuse** | the site's figures are right for a delta whose variance stays put; with the variance following the spot the put's delta is {{ table put_delta_ratio }} times as large, and no hedge was tested to choose |

| Per 1,000 | Down-and-in put | Forward-start call | Capped cliquet |
|---|---:|---:|---:|
| Value on the test market | {{ inputs.prices.put | .1f }} | {{ inputs.prices.forward | .1f }} | {{ inputs.prices.cliquet | .1f }} |
| Reserve for the holder (§11) | {{ reserve.put.holder_reserve | .1f }} | {{ reserve.forward.holder_reserve | .1f }} | {{ table cliquet_to_local_vol }} |
| Reserve for the seller (§11) | {{ reserve.put.seller_reserve | .1f }} | {{ reserve.forward.seller_reserve | .1f }} | {{ reserve.cliquet.seller_reserve | .1f }} |
| Move for one vol point more (§8) | {{ greeks.put.vega_refitted | .1f }} | {{ greeks.forward.vega_refitted | .1f }} | {{ greeks.cliquet.vega_refitted | .1f }} |

**Conditions of use**

1. Hold the reserve of §11.
2. Read the fit before the price. Refuse the price when the vols are missed by more than 0.5 point (root mean square) or when the
   expiries the product depends on are missed by more than 1 point.
3. Refuse a cliquet when the vol of vol $\xi$ is over 2 (§9). The site itself refuses a price whose formula has not converged (§6.2).
4. One run is enough for the put's delta: one deviation is {{ table put_delta_noise }} % of it (§8).
5. Run this file again on another underlying or another day. One market and three products on their first day were tested.

{{ table criteria_count }} criteria pass (§6). Each failure of the model or of the site is behind a refusal or a condition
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
{{ inputs.quotes }} points of the smoothed implied vols, from {{ inputs.first | .2f }} to {{ inputs.last | .2f }} years. The fit of this
market, made by the site's own code:

| $v_0$ | $\kappa$ | $\theta$ | $\xi$ | $\rho$ | Feller ratio |
|---:|---:|---:|---:|---:|---:|
| {{ inputs.heston.v0 | .4f }} | {{ inputs.heston.kappa | .2f }} | {{ inputs.heston.theta | .4f }} | {{ inputs.heston.xi | .2f }} | {{ inputs.heston.rho | .2f }} | {{ inputs.feller | .2f }} |

A Feller ratio below 1 means that the variance reaches zero. Here it is far below, and it spends much of its time there.

**Pricing.** A European is a sum of cosines of the characteristic function (Fang and Oosterlee), the number of terms doubled from 160
until the last one is negligible, up to 8,192. The exotics are simulated: {{ inputs.steps_per_year }} steps a year, Andersen's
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

The market file was frozen for the first validation file, with a fit on longer expiries ($\kappa$ = {{ inputs.frozen.kappa | .2f }},
$\xi$ = {{ inputs.frozen.xi | .2f }}). The site no longer uses the expiries beyond SPY's last forward, and this file uses the fit the site makes now.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| The exact shape of the smile, which five parameters cannot follow | up to {{ vanillas.worst | .1f }} on a plain option | §6.4 |
| Another future smile | the largest item on the cliquet, {{ table cliquet_to_local_vol }} | §7 |
| Jumps in the spot | {{ jumps.summary.cliquet.low | +.1f }} to {{ jumps.summary.cliquet.high | +.1f }} on the cliquet, {{ jumps.summary.put.low | +.1f }} to {{ jumps.summary.put.high | +.1f }} on the put, {{ table jumps_forward }} at most on the forward-start call | §7, Bates fitted to the same vols |
| Rates that move | **not measured here** | the autocalls' file found 0.3 at most on a three-year note, no more than its noise |
| Dividends paid in cash | **not measured** | the forward carries them as a yield |
| Bid-offer, cost of the hedge | **not measured** | needs option quotes with their spreads |

## 6. Tests

A second set of pricers was written from published formulas, with no code in common with the library (`challenger.py`).
{{ table criteria_count }} criteria pass.

{{ table criteria_table }}

These limits were written after a first run of the formula, of the exotics and of the fit. Only those of §10 were fixed before anything
was run.

### 6.1 Is the challenger right?

- Its characteristic function solves the model's two differential equations, integrated numerically: the largest gap is
  {{ formula.riccati_gap | .0e }}. This test uses no complex logarithm, where Heston formulas usually go wrong.
- Its prices are the published ones (Fang and Oosterlee, at 1 and 10 years).
- The variance at a future date has a known law, so the forward-start call and the cliquet are single integrals, exact to many digits.
- The down-and-in put is solved by finite differences; a finer grid moves it by {{ exotics.put_grid_move | .4f }}. A separate simulation, which draws
  the variance from its exact law, gives {{ exotics.put_simulated.price | .2f }} ± {{ exotics.put_simulated.se | .2f }}, against {{ exotics.put.exact | .2f }}.

### 6.2 The formula

On SPY's parameters, {{ formula.spy_options }} options from one week to four years and from 60 % to 140 % of the spot differ by
{{ formula.spy_gap | .0e }} at most, per 1,000. The same comparison on
random parameters, in basis points of vol:

| | Sets | Refused | Over 1 bp | Worst |
|---|---:|---:|---:|---:|
| A market's range | {{ random.market.sets }} | {{ random.market.refused }} | {{ random.market.over_1bp }} | {{ random.market.worst.error_bp | .2f }} |
| The whole box the calibration may search | {{ random.box.sets }} | {{ random.box.refused }} | {{ random.box.over_1bp }} | {{ random.box.worst.error_bp | .2f }} |

With a very high vol of vol and a Feller ratio under 0.01, the 8,192 terms are not enough, and the library refuses the price. **The first campaign
of this file**, on commit `8e491e512c`, got 29 wrong prices there instead, the worst by 272 bp of vol, and no warning (issue #851, repaired since). The fit of SPY is
far from that region.

### 6.3 The calibration

Another optimiser, on errors in vol, finds a fit of the same quality ({{ calibration.own_rmse | .3f }} vol point against
{{ calibration.library_rmse | .3f }}) with close parameters, and moves the three exotics by {{ table own_move }} at most. Vols made with known parameters
give them back to {{ table recovered }}. A random error of 0.2 point on every quote moves $\kappa$ by
{{ calibration.noise_sd.kappa | .2f }}, but the exotics by {{ calibration.noise_price_sd.put | .2f }} at most: errors on the parameters compensate.

### 6.4 The fit

The errors of the model, in vol points:

{{ table by_expiry }}

The misfit is at both ends: a few weeks, and two years. What it costs on plain options, model less surface:

{{ table vanillas }}

At one year, where the three exotics end, the model is within {{ table one_year_vanilla }}. **At two years it is not usable for an option the market quotes.** The surface gives those
prices directly.

### 6.5 The three exotics

{{ table exotics }}

The site's own route was run from the product's name to its answer, only the database being replaced by the frozen market.
The gap of the cliquet is real, small, and comes from the time step:

{{ table steps }}

## 7. Rival models

Moves from the model, with each rival's error on the same vols:

{{ table rivals }}

- **Heston with one parameter held elsewhere.** Halving or doubling $\kappa$ misses the vols by {{ table kappa_misfit }} point, against {{ inputs.fit_rmse | .2f }} at best:
  the quotes prefer the fit, but not by much, because $\xi$ makes up for part of it. The three exotics then move by {{ table kappa_move }} at most.
- **Local vol** gives every vanilla back and puts the cliquet {{ table cliquet_to_local_vol }} lower. In local vol the smile fades with time, and a
  capped quarterly return lives on the future smile. Smiles have not been seen to fade because a year went by: this is an argument for Heston, not
  a measurement.
- **Stochastic local vol** gives the vanillas back and has Heston's future smile. It is the better model where it runs. It confirms the
  forward-start call and the cliquet, and puts the put higher.
- **Rough Bergomi** misses the vols by more than Heston and is lower on all three.

### 7.1 With jumps in the spot

Bates (1996) is Heston plus jumps of log-normal size at random times. Every line below is fitted again to the vols of the surface from one week to the
last expiry of this file, so the vanillas are the same and the move is what the jumps do to the exotic. In the last two lines the jumps are imposed and only Heston's
five parameters are fitted: the jumps Bakshi, Cao and Chen (1997) found in S&P 500 options, and a crash that is our own choice.

{{ table jumps }}

- **The vols do not ask for jumps, and do not rule them out.** The best fit gains {{ table jumps_gain }} vol point on Heston. It finds small jumps, up as well
  as down. Large falls fit almost as well: the quotes cannot tell them from a random vol.
- **The cliquet moves, and its sign depends on which jumps.** Frequent small jumps lower it and large falls raise it. Our reading: a quarter's return is capped and floored,
  so it pays for the middle of the law of a quarter, whose shape the jumps change.
- **The put knocked in at 70 % is cheaper with large falls** and does not move with small ones, within the noise.
- **The forward-start call at the money hardly moves**: {{ table jumps_forward }} at most, near the noise.

## 8. Greeks

One run of the site gives every sensitivity. The table shows the mean of four runs, with one deviation between runs in brackets, against bumps of the exact
prices. A level already struck, the first quarter's or the barrier, stays where it is.

{{ table greeks }}

**The site's figures are right within their noise**, with one remark: the cliquet's
sensitivity to the vol of vol keeps a bias of {{ table cliquet_xi_gap }} %, more than noise explains.

**The first campaign failed here.** On commit `8e491e512c` the second run took 64 steps a year, too few for Euler's scheme when the variance often
touches zero: the cliquet's delta was 5.7 % too low and its sensitivity to the long-run variance had the wrong sign (issue #888). That run now
takes 504 steps.

**The put's noise was eight times as large** while its thresholds were smoothed: 3.8 % of the delta for one deviation of one run, against
{{ table put_delta_noise }} % since they are integrated (issue #747, pull request #1033: the library's commit named at the top gives the first figure).

**The delta has two answers.** With $\rho$ = {{ inputs.heston.rho | .2f }}, a fall in the spot comes with a rise of the variance. The site gives the first line and says that the smile
moves with the spot. A trader who hedges with the spot alone needs the second:

{{ table deltas }}

The last line is the move for one more vol point: every implied vol is scaled up and down by 2 %, the model fitted again, and the move divided by that of
the one-year vol at the money.

## 9. Stress

The library at the site's step against the exact prices, one change at a time from the fit of SPY:

{{ table stress }}

The scheme holds, except for the cliquet when the vol of vol doubles: {{ table stress_worst }} too high. Between the fit and that point, at the mean
reversion of the fit:

{{ table cliquet_limit }}

The gap passes 0.5 a little above a vol of vol of 2, hence the condition of §1. The last line of the table before shows that a slow reversion removes
the error: the condition is then stricter than needed.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks were run on each. The limits
were fixed before. On the library as it is, {{ table planted_alarms }} comparisons give an alarm.

{{ table planted }}

{{ table planted_count }} are seen. The one that is not proves little: only the screening of the starting points is cut, and the two best
then go on to the end, to the same fit. It was meant to be a worse mistake than it is. Mistake 8 is seen on the products, and still better by the check
at 12 steps a year, borrowed from the first file. The mistakes and the checks have the same author.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): among plausible alternatives, the value a firm is 90 %
confident to exit at. The reserve is the distance to it. The {{ reserve.alternatives }} alternatives are the lines of §7 except Black-Scholes,
with equal weights; the 90 % point is the second worst.

{{ table reserve }}

**For the holder of a cliquet this file recommends more**: the whole distance to local vol, {{ table cliquet_to_local_vol }}, in place of the 90 % point. No quote settles
the future smile, and local vol is a price some desks would trade at. The table of §1 carries that figure.

**What the reserve does not cover:** the error on the vols (multiply the last line of §1's table by it), the noise of one run, jumps (§7.1: up to {{ jumps.summary.cliquet.high | .1f }} against the seller of a cliquet, more than the
seller's reserve, and {{ table jumps_put_holder }} against the holder of the put, less than the holder's), hedging costs,
the issuer's credit.

## 12. Worst errors found

Per 1,000, largest first. The second and the fourth were found by the first campaign, on commit `8e491e512c`, and have been repaired since.

| Error | Size | Now |
|---|---:|---|
| Plain options at two years priced off the surface | {{ vanillas.worst | .1f }} | remains: use the surface; the site prints the fit error |
| Cliquet's sensitivities from an Euler run with too long a step | 5.7 % of the delta, wrong sign on the long-run variance | repaired (issue #888); {{ table cliquet_delta_gap }} % of the delta |
| Cliquet's price when the vol of vol doubles | {{ table stress_worst }} | remains: refuse over a vol of vol of 2 |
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
