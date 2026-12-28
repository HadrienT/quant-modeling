<!-- Written by validation/render.py from validation/cva/. Do not edit here. -->

# CVA and DVA of a netting set of rate trades: validation file

| | |
|---|---|
| **Model** | One-factor Hull-White rates, a deterministic hazard rate for each party, Monte Carlo exposure |
| **Products** | Netting sets of dollar interest rate swaps and swaptions facing one counterparty, with or without daily collateral |
| **Tested on** | SOFR swaps and swaptions traded and published by DTCC, market of 2026-12-24; rating-average credit spreads of 2026-12-23 |
| **Code** | `quant-modeling`, library last changed in commit `3a761fa997`; the Bermudans of §6.6 were run again at `f451b7cba3`, which changed how they are valued |
| **Unit** | Dollars, seen from the bank, for trades of 10 million unless stated. A CVA is a cost, so it is negative; "+3 %" on a CVA means a larger cost |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| CVA and DVA **without collateral**, swaps and European swaptions | **accept under conditions** | a second calculation with no simulation agrees to 0.3 % at worst; what is left is in the inputs |
| CVA and DVA **under a daily collateral agreement** | **indicative only** | the arithmetic is right, but the figure is set by two assumptions: 25 bp of jump in the 10-year rate at the default multiply it by 3.1, and the length of the margin period moves it by −30 % to +44 % (§7.3) |
| **Bermudan** swaptions and cancellable swaps, without collateral | **accept under the same conditions** | the arithmetic agrees within 0.39 %; the reserve is the general rule of condition 1, and the value of the option has [its own file](bermudan-hull-white.md) and conditions |
| **Wrong-way risk** | **scenario only, not a price** | its one parameter is chosen by the user and no quote fixes it (§6.4) |
| **Hedging** with the sensitivities | **indicative only** | they are the right derivatives of the model, checked on one swap; no hedge was ever tested, and a rating average cannot be traded |

| CVA in dollars | The model, no noise | Reserve to hold on top (§11) | With the reserve |
|---|---:|---:|---:|
| 10-year payer swap | −28,203 | 5,690 | −33,894 |
| bought swaption, 1 year into 10 | −26,744 | 5,007 | −31,751 |
| sold swaption, 1 year into 10 | −6,908 | 1,641 | −8,549 |
| four payer swaps, 2 to 20 years | −123,662 | 23,459 | −147,122 |
| balanced book, 5 swaps and an option | −18,999 | 3,277 | −22,277 |
| 10-year payer swap, collateral called daily | −3,137 | none proposed (§7.3) | indicative |

A CVA is negative: a more negative figure is a larger cost.

**This file found three defects, all fixed since** and measured again here:

| Error on the CVA | Quotes fitted before (issue #887) | Dates before (issue #886) | Dates now |
|---|---:|---:|---:|
| 10-year payer swap | +6.2 % | −3.0 % | +0.1 % |
| bought swaption, 1 year into 10 | +5.2 % | −3.1 % | +0.1 % |
| sold swaption, 1 year into 10 | +7.7 % | −3.0 % | +0.1 % |
| four payer swaps, 2 to 20 years | +3.7 % | −2.0 % | +0.1 % |
| balanced book, 5 swaps and an option | +4.8 % | −2.8 % | +0.1 % |
| 10-year payer swap, collateral called daily | +7.6 % | +29.0 % | +0.3 % |

"+" means a cost that was too large. The third one, in wrong-way risk, is in §6.4. The figures shown on the site before these fixes should not be compared with those of
this file.

**Conditions of use**

1. Hold the reserve of §11, 17 to 24 % of the CVA on the five sets. For any other set without collateral, Bermudans included, hold 25 %: the largest one
   measured, rounded up, which is an extrapolation. It uses the volatility of a rating average: a single name needs more. No reserve is proposed for the DVA.
2. Look at the fit of the swaption vols that day. It misses the quotes by 4.3 bp here; past 5 bp, look for a bad quote first. Two of them once moved the CVA or the DVA by
   up to 8 % on the five sets, 12 % on a Bermudan.
3. Do not use the rating average for a name whose own spread is known. A spread 30 % higher makes the CVA of the swap
   27 % larger, far more than any change of rate model in §7.1.
4. Use the most paths the page offers, 20,000: one deviation is then 0.9 % of the CVA, against
   1.8 % at the 5,000 it starts with.
5. When swaps offset each other, add 10 % of the CVA of these swaps taken alone: one factor flatters them (§7.1). On the balanced book that is
   211 dollars, not 10 % of the whole. The figures above do not include it.
6. Run this file again on another day, and on trades already under way or struck away from the market. One market was tested, with new trades.

12 of 14 criteria pass (§6). The failures are: noise of one run at the page's 5,000 paths, one deviation; planted mistakes the first checks missed. The first has its condition above. The second is a planted mistake the first checks
missed (§10), and says how small an error can still hide in the code.

## 2. Scope

**CVA** (credit valuation adjustment) is what the bank loses, on average and in today's money, if the counterparty defaults while it
owes the bank money. **DVA** is the mirror image: the counterparty's loss on the bank's own default. All the trades under one
netting agreement count as one amount. The **use** examined is the value of these two adjustments for such a netting set, in dollars.

Five netting sets are priced, all struck at the market:

- a payer swap (pay fixed, receive floating) of 10 years, 10 million;
- a bought, then a sold, swaption: 1 year into a 10-year payer swap, 10 million, physically settled, premium already paid;
- four payer swaps of 2, 5, 10 and 20 years, 10 million each: every trade loses together;
- a balanced book: pay 10 years (10 M), receive 10 years (8 M), pay 5 years (6 M), receive 7 years (6 M), receive 2 years (10 M), and a bought
  swaption 2 years into 10 (5 M).

Two more are priced for the exercise rule (§6.6), 10 million each: a bought right to enter, on any of the dates 1, 2, ... 9 years, what is left of a payer swap ending
in 10 years, struck at the forward rate; and the 10-year payer swap with the bank's right to cancel it on those same dates.

Coupons are annual on both legs. The counterparty is rated BBB, the bank A. Loss given default is 60 % for both.

**Out of scope, and not tested here:** FVA, MVA and KVA, regulatory capital and initial margin, netting sets with a second currency
or equity options, amortising or basis trades, scripted products. The site shows some of these: **this file says nothing
about them.**

## 3. The model

**Rates.** One curve discounts and projects. With $B(u) = (1-e^{-au})/a$ and $x$ a Gaussian state, $dx = (y(t) - ax)\,dt + \sigma\,dW$ from $x_0 = 0$
under the risk-neutral measure (the simulation uses the measure of the bond that matures at the last date, which adds a drift), with $y(t) = \sigma^2(1-e^{-2at})/(2a)$ its variance, the price at $t$ of one dollar at $T$ is

$$P(t,T) = \frac{P(0,T)}{P(0,t)}\,\exp\!\left(-B(T-t)\,x_t - \tfrac12 B(T-t)^2\,y(t)\right).$$

So one random number moves the whole curve. The mean reversion $a$ and the volatility $\sigma$ are fitted by least squares to 20
at-the-money swaption vols, all with the same weight. On this market $a$ = 4.05 % and
$\sigma$ = 1.151 %. Two parameters for 20 quotes leave an error of 4.3 bp of vol (root mean square), on vols near 100 bp.

**Exposure.** The state is drawn from its exact Gaussian law at each date of the grid (weekly for a month, monthly for two years, quarterly after,
with the day before each payment and, under collateral, two dates around the end of the margin period it opens:
70 dates for 10 years, 90 under collateral). In each scenario every trade is valued by its closed form. A European
swaption becomes its swap, or nothing, at expiry. A Bermudan is worth, in each scenario, what the lattice that prices it gives there, and is exercised where the swap is worth more.
With $V$ the value of the netting set and $C$ the collateral held, the exposure is $(V - C)^+$ for the CVA and $(V - C)^-$ for the DVA.

**Credit.** Each party has a constant hazard rate, read from one five-year spread at 40 % recovery: 121 bp for the
counterparty, 80 bp for the bank, that is 2.005 % and 1.326 % a year. Default is
independent of rates. With $S_C$ and $S_B$ the two survival probabilities, $D$ the discount factor and LGD the loss given default,

$$\mathrm{CVA} = -\,\mathrm{LGD}\sum_i \overline{E\!\left[D\,(V-C)^+\right]}_i\;S_B(t_{i-1})\,\left(S_C(t_{i-1}) - S_C(t_i)\right).$$

The bar is the mean of the values at the two ends of the period. The DVA is the same sum with the two parties exchanged and $(V-C)^-$: it is positive. The bank's survival is there because
only the **first** default counts.

**Collateral.** Called every day, both ways. When a party defaults, the last call that was honoured is 10 business days old (the margin
period of risk): the exposure at $t$ is $V(t)$ less the collateral called at $t$ minus 10 days. A coupon that falls between the two dates is
either paid or withheld; the site's default, "paid", is what is tested unless stated.

**Wrong-way risk** (Hull and White, 2012). The hazard rate becomes $\exp(\alpha(t) + bV(t))$, and $\alpha$ is solved at each date so that the
credit default swap of each period keeps its market spread, each scenario counting with its discount factor. A positive $b$ makes default likelier when the counterparty owes more. Here $b$ is quoted
for 10 million: $b = 10$ makes the hazard rate about 10 % higher when the netting set gains 1 % of 10 million.

## 4. Inputs

| Input | Source | Observed? |
|---|---|---|
| Curve | median rates of the SOFR swaps traded that day, 1 to 30 years | yes |
| Swaption vols | medians of 212 trades over ten days; from 3 to 26 trades per point | yes, but trades, not dealer quotes |
| Counterparty's spread | the average of BBB dollar bonds (ICE BofA), taken as a five-year default swap spread | **a proxy**: no name behind it |
| The bank's spread | the same for A | **a proxy** |
| Spreads beyond or before five years | none: the hazard rate is flat | **assumed** |
| Recovery, 40 % | convention | **assumed** |
| Margin period of risk, 10 business days | convention for a daily call | **assumed** |
| Dependence between default and rates | none, or the user's $b$ | **assumed** |

| Expiry into tenor, years | Trades | Median, bp | Quartiles, bp | Model of the site |
|---|---:|---:|---:|---:|
| 0.25 into 10 | 4 | 92.3 | 92 to 93 | 99.7 |
| 0.5 into 10 | 12 | 93.3 | 93 to 94 | 99.2 |
| 0.5 into 30 | 4 | 81.0 | 80 to 82 | 78.5 |
| 1 into 1 | 18 | 123.8 | 123 to 125 | 115.7 |
| 1 into 2 | 6 | 119.0 | 118 to 119 | 113.4 |
| 1 into 5 | 8 | 104.5 | 105 to 105 | 107.2 |
| 1 into 10 | 25 | 94.5 | 93 to 95 | 98.1 |
| 1 into 30 | 6 | 83.3 | 83 to 83 | 77.7 |
| 2 into 1 | 26 | 117.6 | 117 to 119 | 113.2 |
| 2 into 2 | 16 | 111.9 | 112 to 112 | 111.0 |
| 2 into 5 | 4 | 100.3 | 100 to 100 | 104.9 |
| 2 into 10 | 22 | 93.3 | 93 to 95 | 96.0 |
| 3 into 1 | 3 | 111.0 | 110 to 111 | 111.0 |
| 3 into 5 | 7 | 98.1 | 98 to 99 | 102.8 |
| 3 into 10 | 11 | 92.0 | 92 to 93 | 94.1 |
| 5 into 5 | 8 | 95.7 | 94 to 96 | 99.0 |
| 5 into 10 | 6 | 91.7 | 91 to 93 | 90.7 |
| 7 into 10 | 4 | 90.3 | 90 to 90 | 87.7 |
| 10 into 5 | 4 | 93.2 | 93 to 93 | 90.9 |
| 10 into 10 | 18 | 88.4 | 88 to 90 | 83.5 |

**The quotes were the first defect.** The site used to fit 22 points, two of them doubtful. In those two, trades that report the premium of one option and trades that
report that of a straddle were mixed: the 3-year option into a 1-year swap came out at 215.9 bp, about twice its neighbours. Both parameters bent for them, $a$ to 5.06 %
and $\sigma$ to 1.280 %, for an error of 23.0 bp. The CVA or the DVA of the sets moved by up to 8 %. Trades whose
premium can be read two ways are now left out (issue #887).

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| Default that depends on rates | +20 % on the swap at a correlation of +0.5, for the volatility of a rating average; twice the CVA or more for the harsher $b$ of §6.4 | §7.2, and the reserve of §11 |
| The credit curve's slope | +18 % or −12 % for a hazard rate 1.5 times higher or lower after five years | §7.2 |
| A second factor of the curve | the 10-year swap: −1.2 % to −0.8 %. The offsetting swaps of the book, without its option: 10 % **more** | §7.1 |
| The smile of swaptions | the lognormal line of §7.1 moves the CVA by less than 1 % from the normal one | only at the money is quoted; the smile itself was **not measured** |
| A jump of rates at the default | under collateral, x 3.1 for 25 bp; without collateral **not measured** | §7.3; no quote says how large the jump is |
| The length of the margin period, 10 days | −30 % to +44 % for 5 and 20 days | §7.3 |
| Replacement of the trades at a price other than the model's (close-out) | **not measured** | the loss is taken on the risk-free value |
| Both parties defaulting together | **not measured** | the two defaults are independent |
| Day counts, payment lags, calendars | **not measured** | years are whole here |
| The mean reversion's effect on the date a Bermudan is exercised | **not measured** on the CVA | it is the first model risk of the option's own value: [its file](bermudan-hull-white.md) |
| Bid-offer of the hedge | **not measured** | needs dealer quotes |

## 6. Tests

A second calculation was written from the published formulas, with no code in common with the library (`challenger.py`). It
builds its own curve, fit and hazard rates from the quotes, and finds the library's (§6.1). The comparisons of §6.2 to §6.6 then start from the library's $a$, $\sigma$ and
hazard rates, so that only the CVA is compared. Without collateral it has **no random number at all**: the expected
exposure is an integral over a Gaussian law. Where the whole path matters (collateral, wrong-way risk) it runs a simulation of its own. Its Bermudans are solved on a
grid. Its own simulation and its own integral agree to 0.3 %.

12 of 14 criteria pass.

| Criterion | Limit | Measured | Unit | Result |
|---|---:|---:|---:|---:|
| Curve, Hull-White fit and hazard rates rebuilt by the challenger | 0.01 | 0.002 | % | pass |
| Until it expires, a paid option is worth its price | 0.5 | 0.34 | % | pass |
| CVA and DVA on the same dates: no collateral, collateral, wrong-way | 1 | 0.53 | % | pass |
| The same comparisons and the stressed markets | 3.5 | 2.40 | standard errors | pass |
| Bermudan options: CVA | 1 | 0.04 | % | pass |
| Bermudan options: DVA | 1 | 0.39 | % | pass |
| Sensitivities against bumps of the challenger | 2 | 0.99 | % | pass |
| Announced standard error against the spread of 200 seeds | 15 | 3.54 | % | pass |
| Noise of one run at the page's 5,000 paths, one deviation | 1 | 1.77 | % of the CVA | **fail** |
| Dates: CVA and DVA without collateral against fine dates | 1 | 0.22 | % | pass |
| Dates: CVA and DVA under collateral against fine dates | 1 | 0.56 | % | pass |
| Dates: CVA and DVA of the Bermudan options against fine dates | 1 | 0.86 | % | pass |
| Fit of the swaption vols | 5 | 4.29 | bp of vol | pass |
| Planted mistakes the first checks missed | 0 | 1.00 | mistakes | **fail** |

**How far to trust these limits.** They were written after a first look at the comparisons on this same market, and before the mistakes of §10 were
planted, so they are weaker evidence than limits set blind. Three rows about the defects changed when these were fixed: the effect of the doubtful quotes
and the error of the wrong-way rule are gone, since the challenger now applies the same quotes and the same rule, and the dates are now judged on the DVA and on the Bermudans too. A first run also failed the DVA of the bought
Bermudan: one seed had given it. Forty seeds give 0.39 %: most of it was noise. The announced error also failed once, at 20,000 paths, in an intermediate run
not kept here that read the spread from 50 seeds, which know it to 10 %; 200 seeds settle it. The comparisons with a simulation of the challenger
now use several seeds too, so that its own noise is counted.

### 6.1 The same inputs, and cases known without a model

From the raw quotes, the challenger finds the library's curve, $a$ and $\sigma$, and hazard rates. The site shows the
same ones.

- Asked on 2026-12-27 for the CVA of the 10-year swap, the site gives −27,568.25, with 10,000 paths on its
  graphics cards. The library used in this file, on the processor and the same paths, gives −27,568.25. So this file tests what the site serves.
  The figure without noise is −28,203: that one run is 1.9 of its own standard errors away.
- A bought option can only be an asset: its average discounted exposure before expiry must be its price. It is, to 0.34 %, for a noise of 0.35 %.
- A counterparty that never defaults costs 0. Two opposite trades cost 0.
- The CVA seen by one party is the DVA seen by the other: gap 0.
- Without volatility the CVA is a plain sum: −1,751.4, against −1,751.4 from the library.

### 6.2 Without collateral

Library, mean of 16 runs of 50,000 paths, against the integral on the same dates. The standard error is that of the mean, read from the spread of the runs; the integral has none.

| Dollars | Challenger | Library | Standard error | Gap | In standard errors |
|---|---:|---:|---:|---:|---:|
| 10-year payer swap: CVA | −28,203 | −28,215 | 32 | +0.04 % | 0.4 |
| 10-year payer swap: DVA | 17,630 | 17,638 | 16 | +0.05 % | 0.5 |
| bought swaption, 1 year into 10: CVA | −26,744 | −26,740 | 42 | −0.01 % | 0.1 |
| bought swaption, 1 year into 10: DVA | 4,571 | 4,558 | 14 | −0.30 % | 0.9 |
| sold swaption, 1 year into 10: CVA | −6,908 | −6,888 | 22 | −0.30 % | 0.9 |
| sold swaption, 1 year into 10: DVA | 17,694 | 17,692 | 28 | −0.01 % | 0.1 |
| four payer swaps, 2 to 20 years: CVA | −123,662 | −123,702 | 134 | +0.03 % | 0.3 |
| four payer swaps, 2 to 20 years: DVA | 71,385 | 71,422 | 55 | +0.05 % | 0.7 |
| balanced book, 5 swaps and an option: CVA | −18,999 | −19,012 | 23 | +0.07 % | 0.6 |
| balanced book, 5 swaps and an option: DVA | 2,446 | 2,451 | 6 | +0.18 % | 0.7 |

The options of the sets are all rights to pay. A bought right to receive, 1 year into 10, was compared too: CVA −25,230 against −25,193 (0.9 standard errors), DVA 5,645 against 5,633 (0.7 standard errors).

The site also shows what each trade adds to the CVA of the book. The trade is removed and the CVA computed again. Positive: the trade reduces the cost. These amounts do
not add up to the CVA, because the trades offset each other:

| What the trade adds to the CVA of the book | Challenger | Library | Standard error |
|---|---:|---:|---:|
| payer 10 years, 10 M | 7,286 | 7,367 | 99 |
| receiver 10 years, 8 M | 21,299 | 21,189 | 64 |
| payer 5 years, 6 M | 11 | 20 | 19 |
| receiver 7 years, 6 M | 7,009 | 6,977 | 26 |
| receiver 2 years, 10 M | 184 | 183 | 4 |
| bought swaption 2 into 10, 5 M | −16,874 | −16,786 | 52 |

### 6.3 Under collateral

Library at 100,000 paths, against the challenger's simulation, on the same dates. The challenger is the
mean of 16 runs of 8,192 paths. The standard error counts both sides.

| Dollars | Challenger | Library | Standard error | Gap | In standard errors |
|---|---:|---:|---:|---:|---:|
| swap, no threshold: CVA | −3,137 | −3,132 | 2 | −0.14 % | 2.4 |
| swap, no threshold: DVA | 2,030 | 2,031 | 1 | +0.07 % | 1.1 |
| swap, threshold 100,000: CVA | −5,060 | −5,047 | 11 | −0.26 % | 1.2 |
| swap, threshold 100,000: DVA | 3,022 | 3,028 | 6 | +0.19 % | 1.0 |
| swap, minimum transfer 100,000: CVA | −3,487 | −3,483 | 2 | −0.11 % | 1.6 |
| swap, minimum transfer 100,000: DVA | 2,210 | 2,211 | 1 | +0.04 % | 0.7 |
| swap, only the counterparty posts: CVA | −1,573 | −1,568 | 4 | −0.32 % | 1.3 |
| swap, only the counterparty posts: DVA | 18,576 | 18,598 | 61 | +0.12 % | 0.4 |
| swap, payments withheld: CVA | −2,978 | −2,973 | 2 | −0.16 % | 2.3 |
| swap, payments withheld: DVA | 1,931 | 1,933 | 1 | +0.09 % | 1.3 |
| swap, only the bank pays: CVA | −3,166 | −3,162 | 2 | −0.14 % | 2.3 |
| swap, only the bank pays: DVA | 1,909 | 1,911 | 1 | +0.09 % | 1.3 |
| book, no threshold: CVA | −1,030 | −1,026 | 3 | −0.39 % | 1.4 |
| book, no threshold: DVA | 694 | 693 | 2 | −0.12 % | 0.5 |
| book, threshold 100,000: CVA | −5,171 | −5,158 | 11 | −0.26 % | 1.2 |
| book, threshold 100,000: DVA | 1,098 | 1,099 | 4 | +0.08 % | 0.2 |
| book, minimum transfer 100,000: CVA | −2,101 | −2,097 | 3 | −0.16 % | 1.1 |
| book, minimum transfer 100,000: DVA | 1,409 | 1,410 | 2 | +0.03 % | 0.2 |
| book, only the counterparty posts: CVA | −810 | −807 | 3 | −0.44 % | 1.4 |
| book, only the counterparty posts: DVA | 2,980 | 2,983 | 18 | +0.11 % | 0.2 |

So the rule is applied correctly on the dates it is given. The library's figures all come from one seed, so the lines share their noise: gaps of the same sign are one observation, not ten.
The mean of 200 seeds (§6.7) is −3,136, against −3,137 for the challenger. §6.5 is about the dates.

### 6.4 Wrong-way risk

Library at 100,000 paths, against the mean of 8 simulations of 16,384 paths of the challenger. The standard error counts both sides.

| Dollars | Challenger | Library | Standard error | Gap | In standard errors | CVA over the independent one | The former rule (issue #896), against this one |
|---|---:|---:|---:|---:|---:|---:|---:|
| swap, b = −10 | −8,474 | −8,429 | 41 | −0.53 % | 1.1 | 0.30 | −7.4 % |
| swap, b = 10 | −60,836 | −60,628 | 236 | −0.34 % | 0.9 | 2.16 | +7.5 % |
| swap, b = 20 | −88,336 | −88,105 | 327 | −0.26 % | 0.7 | 3.13 | +11.5 % |
| book, b = −10 | −12,419 | −12,357 | 49 | −0.50 % | 1.3 | 0.65 | −2.4 % |
| book, b = 10 | −29,499 | −29,428 | 136 | −0.24 % | 0.5 | 1.55 | +3.7 % |
| book, b = 20 | −42,671 | −42,632 | 202 | −0.09 % | 0.2 | 2.24 | +7.8 % |

Both calculations apply the same rule, and agree. **That rule is new.** The library used to set the average survival over the paths as they are drawn, under the measure of the
last date, to the market's. The credit default swap from which the hazard rate was read then lost its quoted spread as soon as $b$ was not zero. The last column gives what the former rule
did to the CVA: up to 11 %. Now the default swap of each period keeps its spread, and so does the five-year one (issue #896).

The larger message is the column before: $b = 10$ multiplies the CVA of a single swap by 2.2, and nothing
on this market says whether $b$ is 0 or 10. Read as a random hazard rate, $b = 10$ is a harsh case: on the swap it gives the hazard a volatility of 73 % over the first year, all of it
tied to the value of the trade. The reserve of §11 is milder: 27 %, half tied to rates.

### 6.5 The dates

Between two dates of the grid the exposure is not computed. Here is the challenger alone, by integral without collateral and by its simulation with it: the library's dates against the
limit of finer and finer ones. No library figure is in this table, only its choice of dates is judged.

| Dollars | Dates | CVA, fine dates | CVA, library's dates | Gap | DVA, gap | Dates before issue #886: CVA | DVA |
|---|---:|---:|---:|---:|---:|---:|---:|
| 10-year payer swap | 70 | −28,171 | −28,203 | +0.1 % | +0.2 % | −3.0 % | −3.2 % |
| bought swaption, 1 year into 10 | 75 | −26,714 | −26,744 | +0.1 % | +0.2 % | −3.1 % | −2.9 % |
| sold swaption, 1 year into 10 | 75 | −6,900 | −6,908 | +0.1 % | +0.2 % | −3.0 % | −3.0 % |
| four payer swaps, 2 to 20 years | 120 | −123,502 | −123,662 | +0.1 % | +0.2 % | −2.0 % | −2.4 % |
| balanced book, 5 swaps and an option | 80 | −18,977 | −18,999 | +0.1 % | +0.2 % | −2.8 % | −2.7 % |
| 10-year payer swap, collateral | 90 | −3,128 | −3,137 | +0.3 % | +0.3 % | +29.0 % | +28.9 % |
| balanced book, collateral | 104 | −1,026 | −1,030 | +0.4 % | +0.6 % | +23.3 % | +60.0 % |

The library's dates are good to 0.6 %.

**They were the second defect** (issue #886). Each period used to count for the exposure at its last date, which is often a coupon date. Without collateral, the value
just before the coupon was never seen, and the CVA was 2.0 to 3.3 % too small. With collateral, a coupon paid between the last call and the default makes a peak of exposure that lasts 10
days. It was applied to a whole quarter, and the CVA was 23 to 29 % too large. The library now has a date on each side of these jumps, and takes the mean of the two ends of a
period.

The fine dates are regular, 48 and 96 a year without collateral, 50 and 100 with it, each period taken at its end; the limit supposes that the error halves with the step. The collateral
lines are means of 8 simulations, and know the gap to 0.3 %.

### 6.6 Bermudans

| Dollars | Challenger | Library | Standard error | Gap | In standard errors |
|---|---:|---:|---:|---:|---:|
| Bermudan, 1 to 9 years: CVA | −37,696 | −37,711 | 20 | +0.04 % | 0.8 |
| Bermudan, 1 to 9 years: DVA | 926 | 929 | 3 | +0.39 % | 1.4 |
| cancellable swap: CVA | −33,293 | −33,307 | 20 | +0.04 % | 0.6 |
| cancellable swap: DVA | 73 | 73 | 0 | −0.12 % | 1.2 |

Mean of 40 runs of 50,000 paths; the standard error is that of the mean. The value today of the Bermudan is 508,653 in the library and 508,657 on the challenger's grid.
The DVA of the bought Bermudan is small and noisy: it exists only after an exercise, when rates have fallen since. Seen from the other party it is the CVA of a sold Bermudan, so that one is noisy too.

The dates and the former quotes, measured by the challenger on these trades:

| Error from | Dates now: CVA | DVA | Dates before: CVA | DVA | Quotes before: CVA | DVA |
|---|---:|---:|---:|---:|---:|---:|
| Bermudan, 1 to 9 years | +0.1 % | +0.3 % | −3.2 % | −2.7 % | +6.7 % | +12.3 % |
| cancellable swap | +0.1 % | +0.9 % | −3.3 % | −20.5 % | +6.5 % | +8.8 % |

The DVA of the cancellable swap is about 73 dollars, so its percentages weigh little. A sold Bermudan's CVA carries the errors of the bought one's DVA.

### 6.7 Noise

| One run, 10,000 paths unless stated | Mean of 200 seeds | Deviation | In % of the CVA | Announced |
|---|---:|---:|---:|---:|
| swap, no collateral, 5,000 paths | −28,198 | 500 | 1.8 % | 484 |
| swap, no collateral | −28,197 | 342 | 1.2 % | 342 |
| swap, no collateral, 20,000 paths | −28,197 | 245 | 0.9 % | 242 |
| book, no collateral | −18,990 | 253 | 1.3 % | 246 |
| swap, collateral | −3,136 | 6 | 0.2 % | 6 |
| swap, wrong-way b = 10 | −60,774 | 734 | 1.2 % | 728 |

At 10,000 paths, one deviation is a little more than the limit of 1 %. The
error printed beside the CVA is honest: it is within 4 % of the spread really observed.

## 7. Rival models

### 7.1 Of the rate

All on the library's dates, so that only the model changes.

| Model of the rate | CVA of the swap | Against the first line | CVA of the book | CVA of the swap, collateral | Error on the quotes, bp |
|---|---:|---:|---:|---:|---:|
| the site's model | −28,203 | +0.0 % | −18,999 | −3,136 | 4.3 |
| mean reversion 0.01 % | −27,959 | −0.9 % | −19,768 | −2,971 | 11.6 |
| mean reversion 3 % | −28,253 | +0.2 % | −19,263 | −3,106 | 5.0 |
| mean reversion 10 % | −27,056 | −4.1 % | −17,155 | −3,193 | 12.6 |
| fitted to swaptions ending in 9 to 13 years | −26,664 | −5.5 % | −18,686 | −2,854 | 10.8 |
| volatility by period | −28,128 | −0.3 % | −18,941 | −3,145 | 4.0 |
| two factors, correlation 0.95 | −27,866 | −1.2 % |  |  | 2.9 |
| two factors, correlation 0.90 | −27,861 | −1.2 % |  |  | 2.9 |
| two factors, correlation 0.80 | −27,986 | −0.8 % |  |  | 3.4 |
| the quoted vol of each remaining swap, normal | −26,963 | −4.4 % |  |  | 0 by construction |
| the same, lognormal | −26,761 | −5.1 % |  |  | 0 by construction |

- **Volatility by period** and **two factors** keep the swap within a few percent of the site's model. They are not needed for it.
- **The strip** is Sorensen and Bollier's: the CVA of a swap is a sum of options on what is left of it, each at its own quoted vol. It fits
  the quotes by construction and is the best rival for one swap. It cannot price a book, which is why the site cannot use it.
- **A mean reversion of 10 %** is dismissed: it misses the quotes by 13 bp.

One factor moves every rate together, so a book of offsetting swaps looks better hedged than it is. Two factors show it:

| The book without its option | Correlation of the 2- and 10-year rates | CVA | Against one factor |
|---|---:|---:|---:|
| one factor | 1.00 | −2,125 |  |
| two factors | 0.95 | −2,214 | +4.2 % |
| two factors | 0.90 | −2,256 | +6.2 % |
| two factors | 0.80 | −2,336 | +9.9 % |

The swaptions do not fix the correlation between rates; these three values are assumptions. 0.80 is a low one, so that line is meant as an extreme. On this book the amounts are small. On a large book of curve trades
the 10 % would matter.

### 7.2 Of the default

| Credit of the counterparty | CVA of the swap | Move |
|---|---:|---:|
| the site: flat hazard rate, recovery 40 % | −28,203 |  |
| recovery 20 %, same spread | −28,819 | +2.2 % |
| recovery 60 %, same spread | −27,024 | −4.2 % |
| spread x 0.7 | −20,261 | −28.2 % |
| spread x 1.3 | −35,734 | +26.7 % |
| hazard rate after 5 years x 1.5 | −33,210 | +17.8 % |
| hazard rate after 5 years x 0.67 | −24,758 | −12.2 % |

The last two lines keep the five-year spread. **The credit input is the first risk of this figure**, ahead of anything in the rate model.

Now a hazard rate that is itself random and correlated with rates, with the quoted credit default swap given back at every date. Its logarithm follows a Gaussian process that returns to its mean at
20 % a year. Its volatility of 27 % is that of the weekly moves of the BBB
average since October 2023; a single name moves more, and 80 % is shown as an example of one.

| Vol of the hazard rate | Correlation with rates | CVA of the swap | Against independence |
|---|---:|---:|---:|
| 27 % | 0 | −28,219 | +0.1 % |
| 27 % | −0.09 | −27,316 | −3.1 % |
| 27 % | −0.50 | −23,152 | −17.9 % |
| 27 % | +0.50 | −33,881 | +20.1 % |
| 80 % | 0 | −28,250 | +0.2 % |
| 80 % | −0.09 | −25,760 | −8.7 % |
| 80 % | −0.50 | −15,474 | −45.1 % |
| 80 % | +0.50 | −45,449 | +61.1 % |

Without correlation, a random spread changes nothing: the model is right to leave it out. With it, the size is large either way.
Over 160 weeks the correlation measured between the BBB average and long rates is −0.09 ± 0.08: **not distinguishable from zero**. That
is the argument for the site's default. But an average of hundreds of issuers says little about one, and the sign that hurts depends on the direction of the trades.

The 20 % of mean reversion is an assumption too. At a correlation of +0.5 and the volatility of the average:

| Return to the mean, a year | Rise of the CVA of the swap |
|---|---:|
| none | +33 % |
| 5 % | +29 % |
| 20 % | +20 % |
| 50 % | +12 % |
| 100 % | +7 % |

A shock that lasts costs more: without any return to the mean the rise is 33 %, not 20 %.

### 7.3 Of the collateral

The 10-year swap under collateral, by the challenger. No call covers what happens during the margin period, so its length sets the figure:

| Margin period, business days | CVA in dollars | Against 10 days |
|---|---:|---:|
| 5 | −2,187 | −30 % |
| 10 | −3,136 | +0 % |
| 20 | −4,511 | +44 % |

The model also lets rates move at the default as on any other day: 20 bp over ten days, one deviation of the 10-year rate. The default of a large counterparty can move them at once. Here the
10-year rate jumps up at the default, whatever the date, which is the side that hurts this swap:

| Jump of the 10-year rate, bp | CVA in dollars | Times the figure shown |
|---|---:|---:|
| 0 | −3,136 | 1.0 |
| 10 | −5,332 | 1.7 |
| 25 | −9,707 | 3.1 |
| 50 | −18,302 | 5.8 |

Nothing on this market gives the size of that jump, nor its side. This is why the collateralised figure is indicative only, and why no reserve is proposed for it: 29 dollars, the rule of §11 on this
swap, would hide the question.

## 8. Sensitivities

The library differentiates its own simulation (adjoint method). The challenger moves the quote by 2 bp, builds the curve, the fit and the hazard
rate again, and recomputes its integral. The library figure is the mean of 12 runs of 20,000 paths and the standard error is read from their spread. Per basis point:

| Dollars, swap without collateral | CVA: challenger | CVA: library | Standard error | DVA: challenger | DVA: library |
|---|---:|---:|---:|---:|---:|
| every swap rate +1 bp | −198.5 | −198.3 | 0.2 | −156.3 | −156.5 |
| every swaption vol +1 bp | −277.6 | −277.3 | 0.7 | 183.7 | 184.1 |
| counterparty spread +1 bp | −213.0 | −212.8 | 0.5 | −11.7 | −11.7 |
| 10-year swap rate +1 bp | −400.8 | −400.1 | 0.4 | −268.0 | −268.2 |
| 5-year swap rate +1 bp | 23.3 | 23.1 | 0.0 | 13.9 | 13.9 |
| 0.25-year into 10-year vol +1 bp | −14.0 | −14.0 | 0.0 | 9.3 | 9.3 |
| 5-year into 10-year vol +1 bp | −14.1 | −14.1 | 0.0 | 9.3 | 9.3 |

The derivatives are right to 1.0 %, with the calibration included. What they do not say:

- the exposure to vol goes through a model with two parameters for 20 quotes, so the split between expiries follows the fit, not the market;
- the spread sensitivity is to a rating average, which no instrument hedges;
- the cross effect, rates and spread moving together, is not shown;
- **no hedge was tested**: nobody has checked that trading these amounts reduces the moves of the CVA from day to day.

## 9. Stress

| Dollars | Challenger | Library | Standard error | Gap | In standard errors |
|---|---:|---:|---:|---:|---:|
| volatility x 2, swap | −55,522 | −55,236 | 228 | −0.51 % | 1.3 |
| volatility x 2, book | −36,705 | −36,598 | 163 | −0.29 % | 0.7 |
| volatility x 0.3, swap | −9,080 | −9,034 | 32 | −0.50 % | 1.4 |
| volatility x 0.3, book | −6,409 | −6,382 | 24 | −0.42 % | 1.1 |
| mean reversion 0.01 %, swap | −33,812 | −33,645 | 135 | −0.49 % | 1.2 |
| mean reversion 0.01 %, book | −23,787 | −23,693 | 102 | −0.39 % | 0.9 |
| mean reversion 50 %, volatility x 3, swap | −19,636 | −19,532 | 54 | −0.53 % | 1.9 |
| mean reversion 50 %, volatility x 3, book | −10,476 | −10,442 | 29 | −0.32 % | 1.1 |
| rates +3 %, swap | −116,463 | −116,289 | 155 | −0.15 % | 1.1 |
| rates +3 %, book | −66,338 | −66,187 | 104 | −0.23 % | 1.5 |
| rates −6 % (negative), swap | −138 | −140 | 5 | +1.62 % | 0.4 |
| rates −6 % (negative), book | −12,720 | −12,722 | 2 | +0.02 % | 1.4 |
| counterparty hazard 50 % a year, swap | −156,239 | −155,966 | 590 | −0.17 % | 0.5 |
| counterparty hazard 50 % a year, book | −114,641 | −114,576 | 308 | −0.06 % | 0.2 |
| both hazards 50 % a year, swap | −69,277 | −69,229 | 260 | −0.07 % | 0.2 |
| both hazards 50 % a year, book | −60,579 | −60,590 | 112 | +0.02 % | 0.1 |

The two methods stay together in every case, negative rates and a counterparty close to default included. The widest gap is 1.6 %, on a CVA of 138 dollars: 0.4 standard errors. No market tried here breaks the arithmetic. Only the swap and the book were stressed, without collateral, wrong-way risk or early exercise. The limits of the model are in what it assumes, not in what it computes.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the same checks were run on each. A mistake counts as seen when a
gap exceeds four standard errors plus 0.2 % of the challenger's figure; the announced error has its own check, a gap of 30 % with the spread of 100 seeds. On the library as it is, 0 checks give an alarm.

| No. | Mistake | Seen, by how many checks | Largest gap |
|---|---:|---:|---:|
| 1 | the other party's survival forgotten in the CVA and the DVA | yes, by 9 | balanced DVA, +16.2 % |
| 2 | the path's discount factor replaced by today's | yes, by 10 | balanced DVA, +14.7 % |
| 3 | convexity term forgotten in the bonds of a swap | yes, by 9 | bought swaption CVA, −6.5 % |
| 4 | drift of the simulation's measure forgotten | yes, by 10 | balanced CVA, +16.3 % |
| 5 | coupon in progress valued as if rates had followed today's curve | yes, by 9 | wrong-way CVA, −25.8 % |
| 6 | swaption worth nothing after its expiry | yes, by 4 | bought swaption DVA, −100.0 % |
| 7 | the two thresholds of the collateral agreement exchanged | yes, by 2 | one-way threshold CVA, +682.6 % |
| 8 | wrong-way risk: hazard level solved without each path's past survival | yes, by 1 | wrong-way CVA, −17.2 % |
| 9 | swaption revalued with the time left as of today | yes, by 1 | option before expiry, +26.5 % |
| 10 | standard error computed as if dates were independent | yes, by 1 | none |

10 of 10 are seen. "None" means the mistake leaves the CVA alone: it falsifies only the error printed beside it.

**The honest count is 9 of 10.** In the first run, mistake 9 passed every check: the gaps were 1.4 % on the bought swaption and 1.7 % on the book, within the allowance above for
runs of 100,000 paths. The first check of §6.1, taken date by date, was then added. On its most significant date the gap goes from +0.1 % to +26.5 %. A mistake of that size elsewhere in the
code could still be missed.

The mistakes and the checks have the same author, which is the weak point of this section.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101). Its Article 12 on unearned credit spreads sends the model part of a CVA to the
model risk adjustment of Article 11: take the plausible models, and find the value a firm is 90 % confident to exit at.

**On one swap, the choice of rate model adds little.** 8 models of §7.1 get the same weight: those that miss the quotes by less than twice what the site's model does
(3 are left out), and the two strips. With so few models, the 90 % point is the last one on each side. On the cost side it is 50 dollars more, which is not in the reserve below; on the other side it
would allow a CVA 1,442 dollars smaller. **For a book of offsetting swaps this is not true**: §7.1 shows one factor too low by up to 10 % on it, hence
condition 5.

**The dependence between default and rates does add.** No quote gives it, history cannot tell it from zero, and it can cost a
quarter of the CVA. The reserve proposed is the rise of the CVA at a correlation of +0.5 or −0.5, whichever costs more, with the volatility of the BBB average.
It is a cost to add, and §1 gives it for the five sets: 17 to 24 %.

**These are judgements, not a 90 % point.** Three choices make the figure, and nothing measured here fixes them: the correlation of 0.5, where history says zero; the volatility, where a single name at 80 %
would cost 61 % on the swap; and the mean reversion of 20 %, where slower or faster returns give 7 to 33 % (§7.2). Another reader may defend zero, on the history, or the harsher $b$ of §6.4. When a
firm adds up its adjustments, the Annex counts half of each (Method 1); that is for a portfolio, not one netting set.

**What the reserve does not cover:** the spread itself, which is an uncertain input
(±30 % on it is worth more than this reserve), recovery and slope, the noise of one run, funding, the DVA, everything marked "not measured" in §5, and all that is under collateral (§7.3).

## 12. Worst errors found

| Error | Size | What to do |
|---|---:|---|
| Under collateral, a coupon's 10-day peak was applied to a whole quarter | CVA 23 to 29 % too large, DVA up to 60 % | fixed (issue #886) |
| Wrong-way risk: the quoted credit default swap was not given back | up to 11 % | fixed (issue #896) |
| Two doubtful swaption quotes bent the whole fit | up to 12 %, on the DVA of a Bermudan | fixed (issue #887) |
| Without collateral, the exposure before each coupon was never seen | CVA 2.0 to 3.3 % too small, the small DVA of a cancellable swap 21 % | fixed (issue #886) |
| Noise of one run at the page's 5,000 paths | 1.8 % (one deviation) | more paths |

What is left rests on choices, not errors: the spread (27 % for 30 % of it), the dependence (17 to 24 %) and, under collateral, the jump at the default (x 3.1 for 25 bp).

## 13. Run it again

```bash
pip install . scipy                                      # the library, from the repository's root
export PYTHONPATH=. OPENBLAS_NUM_THREADS=1
python -m validation.cva.run                             # every section, about 40 minutes on 4 cores
python -m validation.cva.run exposure                    # one section
python -m validation.cva.planted build                   # the copy with the planted mistakes
python -m validation.cva.planted                         # and the checks on it, 3 minutes
python -m validation.render                              # writes the numbers into this document
```

The market is `validation/cva/market.json`: medians of published trades and public averages.
`api/tests/test_validation_files.py` runs in the continuous integration: it fails if this document no longer matches its results, or if a short run
of the library no longer gives the figures recorded with them.

## Sources

- J. Hull and A. White, "Pricing interest-rate-derivative securities", *Review of Financial Studies* 3(4), 1990.
- O. Cheyette, "Term structure dynamics and mortgage valuation", *Journal of Fixed Income* 1(4), 1992.
- E. Sorensen and T. Bollier, "Pricing swap default risk", *Financial Analysts Journal* 50(3), 1994.
- J. Hull and A. White, "CVA and wrong-way risk", *Financial Analysts Journal* 68(5), 2012.
- J. Gregory, *The xVA Challenge*, 4th edition, Wiley, 2020.
- Commission Delegated Regulation (EU) 2016/101 on prudent valuation, Articles 9, 11 and 12 and Annex.
