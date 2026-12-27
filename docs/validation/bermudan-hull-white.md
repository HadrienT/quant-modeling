<!-- Written by validation/render.py from validation/bermudan_hull_white/. Do not edit here. -->

# Bermudan swaptions under Hull-White: validation file

| | |
|---|---|
| **Model** | One-factor Hull-White: a normal short rate that reverts to today's curve, two parameters fitted to European swaptions |
| **Products** | Bermudan swaptions on a fixed swap in dollars (SOFR): the right to enter, on any yearly date, what is left of the swap |
| **Tested on** | The USD market of 2026-09-30 kept in the repository, two trades at the money, and 61 past days for the calibration |
| **Code** | `quant-modeling`, library last changed in commit `340b6dc8aa` |
| **Unit** | Every price is in basis points of the swap's notional: 100 is 1 % |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| Value **at the money**, swaps up to 10 years, on a day when every quoted vol is fitted within 10 bp | **accept under conditions** | two independent methods agree to 0.0015; what is left is model risk, held in reserve |
| The same on **another day** | **refuse** | the quotes disagree with the model, and one of them moves the prices by up to 9; 43 of 61 past days meet the condition |
| Strikes **away from the money** | **refuse** | the quotes hold no smile: at 100 bp from the forward, an equally valid model is 44 away |
| Swaps **over 10 years** | **indicative only** | the arithmetic is right up to 30 years, but the quotes stop at swaps of ten years and no reserve was measured beyond |
| **Hedging** | **refuse** | the rate sensitivity depends by 14 to 15 % on whether vols follow the rates, which no hedge was tested to settle, and the site gives no vega by quote |

| bp of notional | 6-year payer | 10-year receiver |
|---|---:|---:|
| Value on the test market | 270.6 | 492.8 |
| of which the choice of the date | 68.3 | 133.6 |
| Reserve for the holder (§11) | 12.9 | 31.9 |
| Reserve for the seller (§11) | 7.1 | 23.3 |
| Move for 1 bp more on every quoted vol (§8) | 2.4 | 4.6 |

The arithmetic is right. Two things are not under control: the quotes that enter the calibration, and the mean reversion,
which European swaptions barely determine and on which the choice of the date depends.

**Conditions of use**

1. Read the fit before the price. Refuse the price when the worst quote is missed by more than 10 bp of vol. The site
   prints that error as information and refuses nothing.
2. Hold the reserve of §11.
3. Stay at the money: no strike more than a few basis points from the forward.
4. Correct for the contract's notice period and day count, which the pricing page names but does not price (§5): up to 3.8 together.
5. Run this file again for another currency. Only dollars were tested, on one curve.

13 of 18 criteria pass (§6). Each failure of the model or of the site is behind a refusal or a condition
above; the last one is about the tests themselves (§10).

## 2. Scope

**The 6-year payer.** One year from now, and every year after for five dates, the holder may enter a swap that ends in
six years: they pay 4.854% a year and receive SOFR. They may enter once. The rate is today's forward rate
for the swap of five years that starts in one year.

**The 10-year receiver.** The same with a swap that ends in ten years, nine dates, and a holder who receives
4.902% and pays SOFR.

**Use:** the value and the risks of such a right, held or sold, without collateral or default.

**Out of scope, and not tested here:** swaps whose notional changes, callable bonds, a fee paid on exercise, settlement in cash,
currencies other than the dollar, the default of either party (the xVA has its own file).

## 3. The model

$$r(t) = f(0,t) + x(t),\qquad dx = (y(t) - a\,x)\,dt + \sigma\,dW,\qquad y(t) = \sigma^2\,\frac{1 - e^{-2at}}{2a}$$

$f(0,t)$ is today's forward rate, so today's curve is given back whatever $a$ and $\sigma$. A discount bond seen from $t$ is

$$P(t,T) = \frac{P(0,T)}{P(0,t)}\exp\!\left(-G\,x(t) - \tfrac12 G^2 y(t)\right),\qquad G = \frac{1 - e^{-a(T-t)}}{a}$$

**Calibration.** $a$ (between 0.0001 and 1) and $\sigma$ minimise the sum of squared errors on the normal vols of at-the-money
European swaptions, all with the same weight. On the test market, 11 vols give $a$ = 0.0463 and
$\sigma$ = 122.3 bp a year.

**Pricing.** A European has a closed form (Jamshidian). The Bermudan is solved backward from the last date on at least 401 equally spaced
values of $x$: at each date, the larger of the swap and of the value of waiting. The point where the holder becomes indifferent is located and
added. Between two points the value is a cubic that never crosses such a point, and the expectation to the previous date is exact for such a function.

The site has a second route, the product `bermudan-swaption` of its script library: the same model, simulated on
50,000 paths, the decision to exercise estimated by regression (Longstaff and Schwartz).

**What $a$ does.** With a high $a$ the rates of two distant dates are little related, so waiting is worth more. Two values of
$a$ can give the same Europeans, with a $\sigma$ that changes in time, and disagree on the Bermudan. This is the heart of the file.

## 4. Inputs

| Input | Source | Observed? |
|---|---|---|
| Swap curve, 15 maturities | median rate of the swaps traded in the day and published by DTCC | yes |
| Vols of European swaptions | median, over ten days, of the vols implied by the premiums DTCC publishes. A median may rest on three trades | **trades, not quotes**: those whose premium may be that of two options are left out |
| Mean reversion $a$ | read off how the vol changes with the length of the swap | **indirectly**: no traded price isolates it |
| Vols away from the money | none | **no** |

The test market was built by the site on 2026-09-30, with the rules of that time. It holds 11 vols, none for an expiry
over 2 years, so the Bermudans' later dates rest on the model alone. The past days of §6.5 use today's
stricter rules (issue #887), which find 14 to 24 vols a day; the vols of single days are not shown, because they are derived from DTCC's data.

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| The mean reversion, and rates driven by more than one factor | the largest item at the money | §7, and the reserve of §11 |
| The smile: vols that depend on the strike | 44 at 100 bp from the money | below |
| The contract's own conventions | up to 3.8 | below |
| Bid-offer, cost of the hedge | **not measured** | DTCC publishes trades, not a bid and an offer |
| Default of either party, collateral | **not measured here** | the xVA's own file |
| Payment two days after each period, holidays | **not measured** | the pricing page counts whole years |

**The smile.** A normal rate has a flat normal vol. The rival below has a lognormal rate, whose $\sigma(t)$ was chosen to give the
model's own at-the-money Europeans back. The two agree at the money and nowhere else:

| Swaption | Strike less forward, bp | Model | Lognormal rate | Gap |
|---|---:|---:|---:|---:|
| 6-year payer | −200 | 854 | 838 | −16 |
| 6-year payer | −100 | 514 | 494 | −20 |
| 6-year payer | +0 | 271 | 273 | +3 |
| 6-year payer | +100 | 128 | 153 | +25 |
| 6-year payer | +200 | 56 | 89 | +33 |
| 10-year receiver | −200 | 125 | 64 | −61 |
| 10-year receiver | −100 | 257 | 213 | −44 |
| 10-year receiver | +0 | 493 | 492 | +0 |
| 10-year receiver | +100 | 878 | 917 | +40 |
| 10-year receiver | +200 | 1418 | 1464 | +46 |

Neither is the truth. The quotes do not say which is closer, so a strike away from the money has no price here. The site warns
of it (issue #889).

**The conventions.** The pricing page takes every year as exactly 1 and lets the holder decide on the very date of the swap. A contract
asks for a notice, often of several days. Moves of the price:

| Left out | 6-year payer | 10-year receiver |
|---|---:|---:|
| The holder gives a week's notice | −1.5 | −1.9 |
| Coupons count actual days over 360, as SOFR swaps do | −0.6 | −1.9 |

The site shows a note with these two omissions (issue #890). The strike is the forward rate each time. SOFR swaps pay on actual days over 360, and the curve is built again on the same reading.

## 6. Tests

A second set of pricers was written from the published formulas, with no code in common with the library (`challenger.py`):
the curve, the closed form, the Bermudan by finite differences under another probability measure than the library's lattice, the
calibration by another optimiser, and the rivals of §7. 13 of 18 criteria pass.

| Criterion | Limit | Measured | Result |
|---|---:|---:|---:|
| Discount curve gives the swap quotes back | 0.001 bp of rate | 0.000 bp of rate | pass |
| Europeans: library against the formula rewritten | 0.01 | 0.000 | pass |
| Bermudans up to 10 years: library against finite differences | 0.01 | 0.0015 | pass |
| Limit cases with a known value | 0.01 | 0.000001 | pass |
| Bermudans up to 30 years: the same | 0.01 | 0.0012 | pass |
| Far markets and strikes, 6-year payer and 10-year receiver | 0.01 | 0.0040 | pass |
| Calibration: library against another optimiser | 0.1 bp of vol | 0.000 bp of vol | pass |
| Calibration: known parameters found again | 0.1 bp | 0.000 bp | pass |
| Fit to the 11 vols of the test market, worst error | 10 bp of vol | 9.4 bp of vol | pass |
| **Fit on past days**: share of days with a worst error above 10 bp of vol | 10 % | 30 % | **fail** |
| **One quote**: move of either trade on past days when the worst one is removed | 2 | 9 | **fail** |
| **Strikes 100 bp away**: other models with the same at-the-money vols | 5 | 44 | **fail** |
| **Conventions left out**: notice period, day count | 1 | 1.9 | **fail** |
| The site's other route (simulated script): bias | 1 | 0.05 | pass |
| The same: one deviation of one run | 1 | 0.16 | pass |
| Rate sensitivity and vega of the site against finite differences | 1 % | 0.00 % | pass |
| Gamma of the site: the same | 1 % | 0.0 % | pass |
| **Planted mistakes no test sees** | 0 | 1 | **fail** |

The limits on the Europeans, the curve, the fit, the quotes and the conventions were written before the campaign, but after a first look at
the fit of the test market and at the history of the fits. The limit on the smile was set with the results in view: read that row as a
measure, not as a test. The limits on the Bermudans, on the limit cases and on the far markets were 0.25, 1, 0.05 and 1 in the first campaign. They
were tightened to 0.01 after the lattice was repaired (§6.3), with its new results known.

### 6.1 Curve and Europeans

The two discount curves agree to the last digits of the machine. So do the closed forms, over ten strikes from 200 bp below the forward to
200 bp above: the largest gap is under 0.000000001.

### 6.2 Bermudans

| Swaption | Strike less forward, bp | Library | Challenger | Gap |
|---|---:|---:|---:|---:|
| 6-year payer | −200 | 854.45 | 854.45 | −0.0001 |
| 6-year payer | −100 | 513.87 | 513.87 | +0.0008 |
| 6-year payer | +0 | 270.59 | 270.59 | +0.0009 |
| 6-year payer | +100 | 128.37 | 128.37 | +0.0001 |
| 6-year payer | +200 | 56.33 | 56.33 | −0.0005 |
| 10-year receiver | −200 | 125.48 | 125.48 | −0.0013 |
| 10-year receiver | −100 | 257.11 | 257.11 | −0.0006 |
| 10-year receiver | +0 | 492.75 | 492.75 | +0.0008 |
| 10-year receiver | +100 | 877.59 | 877.59 | +0.0015 |
| 10-year receiver | +200 | 1418.50 | 1418.50 | +0.0004 |

The challenger's own grid counts as much as the library's here: a grid twice as fine moves it by 0.0007.

### 6.3 Longer swaps

| Swaption | Library | Challenger | Gap |
|---|---:|---:|---:|
| 6-year payer | 270.6 | 270.6 | +0.0009 |
| 6-year receiver | 271.3 | 271.3 | +0.0007 |
| 10-year payer | 518.4 | 518.4 | +0.0012 |
| 10-year receiver | 492.8 | 492.8 | +0.0009 |
| 15-year payer | 815.1 | 815.1 | +0.0012 |
| 15-year receiver | 703.3 | 703.3 | +0.0009 |
| 20-year payer | 1037.9 | 1037.9 | +0.0010 |
| 20-year receiver | 876.9 | 876.9 | +0.0007 |
| 30-year payer | 1306.1 | 1306.1 | +0.0003 |
| 30-year receiver | 1156.8 | 1156.8 | +0.0002 |

**The first campaign failed here.** It measured a price up to 2.3 too high at 30 years, on commit `8e491e512c`: the lattice joined its points
by straight lines, above a convex function. The same defect had been reported in issue #883. The library now draws cubics between the exercise
boundaries, and the gap is gone. A copy of the library that reads the number of points from outside shows what is left, against the same challenger:

| Lattice points | 6-year payer | 10-year payer | 30-year payer |
|---|---:|---:|---:|
| 51 | +0.000 | −0.053 | −4.169 |
| 101 | +0.004 | +0.003 | −0.255 |
| 201 | +0.001 | +0.002 | −0.013 |
| 401 | +0.001 | +0.001 | +0.000 |
| 801 | +0.001 | +0.001 | +0.001 |

The site uses 401 points or more.

### 6.4 Limit cases

| Case | Library | Known value |
|---|---:|---:|
| Payer, one date: the European | 180.27 | 180.27 |
| Payer, strike 1,000 bp in the money: the swap | 4156.49 | 4156.49 |
| Payer, strike 100 bp in the money, no vol: the best forward swap | 415.65 | 415.65 |
| Receiver, one date: the European | 359.12 | 359.12 |
| Receiver, strike 1,000 bp in the money: the swap | 6836.28 | 6836.28 |
| Receiver, strike 100 bp in the money, no vol: the best forward swap | 683.63 | 683.63 |

With no vol at all, the right is worth the best of the forward swaps. Far in the money, the holder enters at once.

### 6.5 The calibration

The library finds the same two parameters as another optimiser, and finds known parameters again from vols made with them. What
the model misses on the test market:

| European swaption | Model less quote, bp of vol | In price, bp |
|---|---:|---:|
| 0.25 y into 5 y | +9.4 | +8.0 |
| 0.25 y into 10 y | +6.3 | +9.7 |
| 0.5 y into 10 y | +3.4 | +7.3 |
| 1 y into 1 y | −1.0 | −0.4 |
| 1 y into 2 y | +2.6 | +1.8 |
| 1 y into 5 y | +1.5 | +2.5 |
| 1 y into 10 y | −0.8 | −2.4 |
| 2 y into 1 y | −4.8 | −2.3 |
| 2 y into 2 y | −4.4 | −4.2 |
| 2 y into 5 y | −4.6 | −10.2 |
| 2 y into 10 y | −7.7 | −30.7 |

The errors have a shape: the model is too high at short expiries and too low at two years. Two constants cannot bend.

**Past days.** The site's calibration was run again on each day from 2026-09-28 to 2026-12-24, on DTCC's public files, with
the site's own code:

| Over 61 days | Lowest | Median | Highest |
|---|---:|---:|---:|
| Mean reversion a | 0.021 | 0.034 | 0.047 |
| Volatility σ, bp a year | 102 | 114 | 119 |
| Fit error, root mean square, bp of vol | 2.8 | 4.0 | 9.4 |
| Fit error, worst quote, bp of vol | 6 | 9 | 28 |
| 6-year payer at the money | 237 | 260 | 270 |
| 10-year receiver at the money | 450 | 481 | 494 |

On 43 of 61 days every quote is fitted within 10 bp. On the others the worst quote is typically
0.84 times the model's vol and rests on 8 trades (medians). Removing the worst quote of each day
and fitting again measures how much one quote weighs: the 6-year payer moves by −6.2 to
+3.8, and the 10-year receiver by −9.1 to
+4.4. 57 of 61 days then pass the limit.

**The first campaign was much worse**: 11 days of 61 passed, and one quote moved the prices by up to 26 and 32. The premium of two options was often read as
one, which doubles a vol. The site now leaves out the trades whose premium is ambiguous, and any vol far from the level of the others (issue #887).

The calibration itself has no such guard. One vol doubled at a time in the test market moves the two trades by −2 to +61, and the
solver reports a success each time. The site shows the fit error and refuses nothing.

### 6.6 The simulated script

| 6-year, at the money | Challenger | Site, mean | Gap | One run, one deviation |
|---|---:|---:|---:|---:|
| Payer | 272.7 | 272.6 | −0.05 ± 0.04 | 0.16 |
| Receiver | 273.0 | 273.0 | −0.04 ± 0.04 | 0.16 |

The mean is over 16 runs. The dates are those of the script's calendar, so the prices are not those of §6.2. Its price is a lower bound in theory; the
loss is within the noise here.

## 7. Rival models

Every rival gives back the model's own European for each exercise date, so that only the link between dates differs. Moves from the
model:

| Model | 6-year payer | 10-year receiver |
|---|---:|---:|
| **The model** | **270.6** | **492.8** |
| One factor, mean reversion −2.0 % | −8.8 | −28.5 |
| One factor, mean reversion 0.1 % | −6.0 | −19.6 |
| One factor, mean reversion 2.0 % | −3.5 | −11.4 |
| One factor, mean reversion 10.0 % | +7.1 | +23.3 |
| One factor, mean reversion 15.0 % | +13.6 | +45.0 |
| Two factors, reversions 0.07 and 2.00, correlation −0.7, fitted to the quotes | −6.3 | −6.1 |
| Two factors, reversions 0.02 and 0.50, correlation −0.7, chosen by hand | −12.9 | −31.9 |
| Two factors, reversions 0.01 and 0.20, correlation −0.5, chosen by hand | −5.8 | −20.7 |
| Two factors, reversions 0.00 and 0.30, correlation −0.8, chosen by hand | −17.2 | −47.9 |
| Lognormal short rate | +2.6 | −0.4 |
| Lognormal short rate shifted by 3 % | +1.6 | +0.2 |

- **Mean reversion.** It is the main risk. The past fits went from 0.021 to 0.047 in three months.
- **Two factors.** With a second source of risk the rates of different maturities no longer move together. Fitted to the same quotes it does
  better (1.8 bp of vol on average, against 5.0) and is lower on both trades. Its second
  mean reversion stopped at the bound of the search, so the quotes do not determine it. The three sets chosen by hand are lower still: when
  two factors are plausible, the model is too high.
- **Lognormal short rate.** At the money it changes little. It is a rival for other strikes (§5).

## 8. Greeks

| Move of the price, bp | 6-year payer | 10-year receiver |
|---|---:|---:|
| Rates + 1 bp, site | +1.81 | −3.30 |
| the same, challenger | +1.81 | −3.30 |
| the same, model fitted again to unchanged vols | +1.78 | −3.36 |
| the same, vols following the rates (lognormal) | +2.09 | −2.84 |
| Gamma for 1 bp, site | +0.0091 | +0.0187 |
| the same, challenger | +0.0091 | +0.0187 |
| σ + 1 bp, site | +2.24 | +4.00 |
| the same, challenger | +2.24 | +4.00 |
| Every quoted vol + 1 bp, model fitted again | +2.40 | +4.56 |

**The site's figures are right for the question they answer**: the curve moves, $a$ and $\sigma$ do not. Its gamma agrees too: it is
0.009 on a price of 271.

**The question has another answer.** When rates rise, do normal vols stay or rise with them? If they follow the rates, the
sensitivity differs by 14 to 15 %. The site holds the vols, and says so. Which choice hedges
better has to be tested on past days, and was not.

**The site's vega moves $\sigma$, which nobody trades.** The hedge is made of European swaptions. The price's sensitivity to each
quote, the model fitted again, is not on the site:

| Quote moved by 1 bp of vol | 6-year payer | 10-year receiver |
|---|---:|---:|
| 0.25 y into 5 y | 0.25 | 0.34 |
| 0.25 y into 10 y | 0.13 | 0.62 |
| 0.5 y into 10 y | 0.12 | 0.63 |
| 1 y into 1 y | 0.35 | 0.09 |
| 1 y into 2 y | 0.32 | 0.18 |
| 1 y into 5 y | 0.23 | 0.40 |
| 1 y into 10 y | 0.11 | 0.66 |
| 2 y into 1 y | 0.32 | 0.18 |
| 2 y into 2 y | 0.28 | 0.26 |
| 2 y into 5 y | 0.20 | 0.47 |
| 2 y into 10 y | 0.09 | 0.72 |

The weights come from the least squares, not from the trade: the 6-year payer is as sensitive to a one-year swap as to its own five-year
one. A trader would hedge it with the Europeans of its own dates.

## 9. Stress

| Market | Library | Challenger | Gap |
|---|---:|---:|---:|
| Rates + 200 bp | 254.5 | 254.5 | +0.0008 |
| Rates − 400 bp | 307.6 | 307.6 | +0.0010 |
| Rates − 600 bp (negative) | 329.1 | 329.1 | +0.0010 |
| Curve steeper by 5 bp a year | 282.8 | 282.8 | +0.0009 |
| Vol divided by 4 | 65.9 | 65.9 | +0.0002 |
| Vol doubled | 546.7 | 546.7 | +0.0018 |
| Vol times 4 | 1108.8 | 1108.8 | +0.0040 |
| No mean reversion | 302.9 | 302.9 | +0.0009 |
| Mean reversion 1 | 57.3 | 57.3 | +0.0002 |
| First exercise in one week | 220.4 | 220.4 | +0.0009 |
| Strike 300 bp out of the money | 22.9 | 22.9 | −0.0003 |
| Strike 300 bp in the money | 1250.1 | 1250.1 | −0.0002 |
| Receiver, vol doubled | 973.9 | 973.9 | +0.0012 |

The two methods agree everywhere, negative rates included. The model does not break in a far market. What breaks is its input (§6.5).

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the checks of §6 were run on each at the same
limits. On the library as it is, 0 of 29 comparisons give an alarm.

| Mistake | Largest gap to the challenger | Seen by |
|---|---:|---|
| Drift of the rate under the pricing measure dropped | 68.958 | Europeans, Bermudan by PDE, limit cases, calibration |
| Variance of the rate with a decay of a in place of 2a | 1.688 | Europeans, Bermudan by PDE, limit cases, calibration |
| Convexity term of a bond forgotten | 26.704 | Europeans, Bermudan by PDE, limit cases |
| Exercising enters the swap half a year late | 139.253 | Bermudan by PDE, limit cases |
| Lattice cut at three standard deviations, not eight | 0.001 | **nobody** |
| Cubic drawn across the exercise boundary | 0.093 | Bermudan by PDE, limit cases |
| Exercise boundary not located between two points | 0.042 | Bermudan by PDE, limit cases |
| Calibration stopped too early | 0.001 | calibration |
| First exercise date dropped | 79.829 | Bermudan by PDE, limit cases |
| Variance between two dates with a decay of a in place of 2a | 5.046 | Europeans, Bermudan by PDE, limit cases, calibration |

9 of 10 are seen. The one that is not moves no price here by more than a hundredth: outside three standard deviations the lattice
extends its last line, which is close to the true value. Mistakes 5 and 6 replace two of the first campaign that moved no price at all; the lattice
has been rewritten since. The mistakes and the checks have the same author, which is the weak point of this section.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101, Article 11): among plausible alternatives, the value a firm is
90 % confident to exit at. The reserve is the distance to it. The alternatives are the 11 rivals of §7, with equal weights;
the 90 % point is the second worst.

| bp of notional | 6-year payer | 10-year receiver |
|---|---:|---:|
| Lowest alternative | −17.2 | −47.9 |
| Highest alternative | +13.6 | +45.0 |
| Reserve for the holder, 90 % point | 12.9 | 31.9 |
| Reserve for the seller, 90 % point | 7.1 | 23.3 |

**The weights are a judgement.** Most of the alternatives are lower than the model, so the holder needs more than the seller. The rivals
were chosen by the author; no traded Bermudan was available to say which one the market uses. One known price of a Bermudan would be worth more
than this whole section.

**What the reserve does not cover:** the error on the vols (multiply the last line of §1's table by it), a quote that is wrong (§6.5), the smile,
the conventions, the cost of hedging, default.

## 12. Worst errors found

In basis points of notional, largest first. All but the bad fit were found by the first campaign, on commit `8e491e512c`, and were repaired
or flagged on the site before this one.

| Error | Size | Now |
|---|---:|---|
| A strike away from the money priced without a smile | 44 at 100 bp | the site warns (issue #889); the error remains |
| One wrong vol among the quotes, priced all the same | 26 and 32 on the two trades | ambiguous trades left out (issue #887); up to 9 |
| A bad fit priced without a refusal | up to 9 on past days | condition 1 of §1 |
| Notice period and day count left out | 3.8 | the site says so (issue #890); the error remains |
| Lattice too coarse for long swaps | 2.3 at 30 years | repaired (issue #883); 0.0012 |

The model risk itself, up to 48 on the 10-year receiver, is not an error: it is what no quote settles.

## 13. Run it again

```bash
pip install . scipy                                             # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.bermudan_hull_white.run                    # every section, about five minutes on 4 cores
python -m validation.bermudan_hull_white.run lattice            # one section
python -m validation.bermudan_hull_white.planted build          # the copy with the planted mistakes
python -m validation.bermudan_hull_white.planted                # and the checks on it, under a minute
python -m validation.render                                     # writes the numbers into this document
```

Section `history` downloads DTCC's public files and reads them with the code of the `data-ingest` repository, expected next to this one
(`QM_DATA_INGEST`). DTCC keeps the files for a limited time: later runs will find other days. `api/tests/test_validation_files.py` and `api/tests/test_validation_heston_bermudan.py` run in
the continuous integration: they fail if this document no longer matches its results, or if the library no longer gives the prices recorded with
them.

## Sources

- J. Hull and A. White, "Pricing interest-rate-derivative securities", *Review of Financial Studies* 3(4), 1990.
- F. Jamshidian, "An exact bond option formula", *Journal of Finance* 44(1), 1989.
- D. Brigo and F. Mercurio, *Interest Rate Models: Theory and Practice*, 2nd ed., Springer, 2006, chapters 3 and 4.
- F. Black and P. Karasinski, "Bond and option pricing when short rates are lognormal", *Financial Analysts Journal* 47(4), 1991.
- F. Longstaff and E. Schwartz, "Valuing American options by simulation", *Review of Financial Studies* 14(1), 2001.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Article 11 and Annex.
