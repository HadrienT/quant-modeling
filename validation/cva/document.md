# CVA and DVA of a netting set of rate trades: validation file

| | |
|---|---|
| **Model** | One-factor Hull-White rates, a deterministic hazard rate for each party, Monte Carlo exposure |
| **Products** | Netting sets of dollar interest rate swaps and swaptions facing one counterparty, with or without daily collateral |
| **Tested on** | SOFR swaps and swaptions traded and published by DTCC, market of {{ inputs.as_of }}; rating-average credit spreads of {{ inputs.credit_as_of }} |
| **Code** | `quant-modeling`, results computed at commit `{{ planted.run.commit }}` |
| **Unit** | Dollars, seen from the bank, for trades of 10 million unless stated. A CVA is a cost, so it is negative; "+3 %" on a CVA means a larger cost |

## 1. Decision

| Use | Proposed | Why |
|---|---|---|
| CVA and DVA **without collateral**, swaps and European swaptions | **accept under conditions** | a second calculation with no simulation agrees to {{ table worst_gap }} at worst; what is left is in the inputs |
| CVA and DVA **under a daily collateral agreement** | **accept under conditions** | the same agreement, on dates now fine enough; a jump of rates at the default is not in the model, and would matter most here |
| **Bermudan** swaptions and cancellable swaps, without collateral | **accept under the same conditions** | the arithmetic agrees within {{ table bermudan_worst }}; the reserve of §11 was not measured on them, and the value of the option has [its own file](bermudan-hull-white.md) and conditions |
| **Wrong-way risk** | **scenario only, not a price** | its one parameter is chosen by the user and no quote fixes it (§6.4) |
| **Hedging** with the sensitivities | **indicative only** | they are the right derivatives of the model, checked on one swap; no hedge was ever tested, and a rating average cannot be traded |

{{ table headline }}

A CVA is negative: a more negative figure is a larger cost.

**This file first refused the collateralised figure.** It found three defects, all fixed since and measured again here:

{{ table fixed }}

"+" means a cost that was too large. The third one, in wrong-way risk, is in §6.4. The figures shown on the site before these fixes should not be compared with those of
this file.

**Conditions of use**

1. Hold the reserve of §11: {{ table dependence_worst }} of the CVA at most on these sets. It uses the volatility of a rating average: a single name needs more. No reserve is
   proposed for the DVA.
2. Look at the fit of the swaption vols that day. It misses the quotes by {{ inputs.rmse | .1f }} bp here; past 5 bp, look for a bad quote first. Two of them once moved the CVA or the DVA by
   up to {{ table quote_worst }}.
3. Do not use the rating average for a name whose own spread is known. A spread 30 % higher makes the CVA of the swap
   {{ table spread_up }} larger, far more than any change of rate model in §7.1.
4. Use the most paths the page offers, 20,000: one deviation is then {{ noise.single_swap_20000.percent | .1f }} % of the CVA, against
   {{ noise.single_swap_5000.percent | .1f }} % at the 5,000 it starts with.
5. Add {{ table two_factor_worst }} for a book of offsetting swaps: one factor flatters it (§7.1). The figures above do not include it.
6. Run this file again on another day, and on trades already under way or struck away from the market. One market was tested, with new trades.

{{ table criteria_count }} criteria pass (§6). The failures are: {{ table failures }}. The first has its condition above. The second is a planted mistake the first checks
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

So one random number moves the whole curve. The mean reversion $a$ and the volatility $\sigma$ are fitted by least squares to {{ table vol_count }}
at-the-money swaption vols, all with the same weight. On this market $a$ = {{ inputs.a | x100 .2f }} % and
$\sigma$ = {{ inputs.sigma | x100 .3f }} %. Two parameters for {{ table vol_count }} quotes leave an error of {{ inputs.rmse | .1f }} bp of vol (root mean square), on vols near 100 bp.

**Exposure.** The state is drawn from its exact Gaussian law at each date of the grid (weekly for a month, monthly for two years, quarterly after,
with the day before each payment and, under collateral, two dates around the end of the margin period it opens:
{{ date_grid.single_swap.dates }} dates for 10 years, {{ date_grid.single_swap_csa.dates }} under collateral). In each scenario every trade is valued by its closed form. A European
swaption becomes its swap, or nothing, at expiry. The decision to exercise a Bermudan comes from a regression on the paths.
With $V$ the value of the netting set and $C$ the collateral held, the exposure is $(V - C)^+$ for the CVA and $(V - C)^-$ for the DVA.

**Credit.** Each party has a constant hazard rate, read from one five-year spread at 40 % recovery: {{ inputs.spreads.0 | .0f }} bp for the
counterparty, {{ inputs.spreads.1 | .0f }} bp for the bank, that is {{ inputs.hazards.0 | x100 .3f }} % and {{ inputs.hazards.1 | x100 .3f }} % a year. Default is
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
| Swaption vols | medians of {{ table trade_count }} trades over ten days; from {{ table trade_range }} trades per point | yes, but trades, not dealer quotes |
| Counterparty's spread | the average of BBB dollar bonds (ICE BofA), taken as a five-year default swap spread | **a proxy**: no name behind it |
| The bank's spread | the same for A | **a proxy** |
| Spreads beyond or before five years | none: the hazard rate is flat | **assumed** |
| Recovery, 40 % | convention | **assumed** |
| Dependence between default and rates | none, or the user's $b$ | **assumed** |

{{ table vols }}

**The quotes were the first defect.** The site used to fit {{ former_quotes.count }} points, two of them doubtful. In those two, trades that report the premium of one option and trades that
report that of a straddle were mixed: the 3-year option into a 1-year swap came out at 215.9 bp, about twice its neighbours. Both parameters bent for them, $a$ to {{ former_quotes.a | x100 .2f }} %
and $\sigma$ to {{ former_quotes.sigma | x100 .3f }} %, for an error of {{ former_quotes.rmse | .1f }} bp. The CVA or the DVA of the sets moved by up to {{ table quote_worst }}. Trades whose
premium can be read two ways are now left out (issue #887).

## 5. What the model leaves out

| Omission | Size | How it is known |
|---|---|---|
| Default that depends on rates | +{{ reserve.sets.single_swap.dependence_percent | .0f }} % at a correlation of +0.5 | §7.2, and the reserve of §11 |
| The credit curve's slope | {{ table slope_moves }} for a hazard rate 1.5 times higher or lower after five years | §7.2 |
| A second factor of the curve | the 10-year swap: {{ table two_factor_swap }}. The book of offsetting swaps: {{ table two_factor_worst }} **more** | §7.1 |
| The smile of swaptions | the lognormal line of §7.1 moves the CVA by less than 1 % from the normal one | only at the money is quoted; the smile itself was **not measured** |
| A jump of rates or of the trade's value at the default | **not measured** | it would matter most under collateral |
| Replacement of the trades at a price other than the model's (close-out) | **not measured** | the loss is taken on the risk-free value |
| Both parties defaulting together | **not measured** | the two defaults are independent |
| Day counts, payment lags, calendars | **not measured** | years are whole here |
| The mean reversion's effect on the date a Bermudan is exercised | **not measured** on the CVA | it is the first model risk of the option's own value: [its file](bermudan-hull-white.md) |
| Bid-offer of the hedge | **not measured** | needs dealer quotes |

## 6. Tests

A second calculation was written from the published formulas, with no code in common with the library (`challenger.py`). It
builds its own curve, fit and hazard rates from the quotes. Without collateral it has **no random number at all**: the expected
exposure is an integral over a Gaussian law. Where the whole path matters (collateral, wrong-way risk) it runs a simulation of its own. Its Bermudans are solved on a
grid. Its own simulation and its own integral agree to {{ table second_method }}.

{{ table criteria_count }} criteria pass.

{{ table criteria_table }}

**How far to trust these limits.** They were written after a first look at the comparisons on this same market, and before the mistakes of §10 were
planted, so they are weaker evidence than limits set blind. Three rows about the defects changed when these were fixed: the effect of the doubtful quotes
and the error of the wrong-way rule are gone, since the challenger now applies the same quotes and the same rule, and the dates are now judged on the DVA and on the Bermudans too. A first run also failed the DVA of the bought
Bermudan, by 5.5 %: one seed had given it. Forty seeds give {{ bermudan.bermudan.dva.percent | .2f }} %: most of it was noise. The announced error also failed once, at 20,000 paths, in an intermediate run
not kept here that read the spread from 50 seeds, which know it to 10 %; 200 seeds settle it. The comparisons with a simulation of the challenger
now use several seeds too, so that its own noise is counted.

### 6.1 The same inputs, and cases known without a model

From the raw quotes, the challenger finds the library's curve, $a$ and $\sigma$, and hazard rates. The site shows the
same ones.

- Asked on {{ inputs.site_asked }} for the CVA of the 10-year swap, the site gives {{ table site_cva }}, with {{ inputs.site_paths | , }} paths on its
  graphics cards. The library used in this file, on the processor and the same paths, gives {{ table site_rerun }}. So this file tests what the site serves.
  The figure without noise is {{ table site_exact }}: that one run is {{ table site_errors }} of its own standard errors away.
- A bought option can only be an asset: its average discounted exposure before expiry must be its price. It is, to {{ degenerate.option_percent | .2f }} %, for a noise of {{ degenerate.option_error_percent | .2f }} %.
- A counterparty that never defaults costs {{ degenerate.never | .0f }}. Two opposite trades cost {{ degenerate.offset | .0f }}.
- The CVA seen by one party is the DVA seen by the other: gap {{ degenerate.mirror | .0f }}.
- Without volatility the CVA is a plain sum: {{ degenerate.no_vol_exact | ,.1f }}, against {{ degenerate.no_vol | ,.1f }} from the library.

### 6.2 Without collateral

Library, mean of 16 runs of 50,000 paths, against the integral on the same dates. The standard error is that of the mean, read from the spread of the runs; the integral has none.

{{ table exposure }}

The site also shows what each trade adds to the CVA of the book. The trade is removed and the CVA computed again. Positive: the trade reduces the cost. These amounts do
not add up to the CVA, because the trades offset each other:

{{ table incremental }}

### 6.3 Under collateral

Library at 100,000 paths, against the challenger's simulation, on the same dates. The challenger is the
mean of 16 runs of 8,192 paths. The standard error counts both sides.

{{ table collateral }}

So the rule is applied correctly on the dates it is given. §6.5 is about those dates.

### 6.4 Wrong-way risk

Library at 100,000 paths, against the mean of 8 simulations of 16,384 paths of the challenger. The standard error counts both sides.

{{ table wrong_way }}

Both calculations apply the same rule, and agree. **That rule is new.** The library used to set the average survival over the paths as they are drawn, under the measure of the
last date, to the market's. The credit default swap from which the hazard rate was read then lost its quoted spread as soon as $b$ was not zero. The last column gives what the former rule
did to the CVA: up to {{ table former_rule }}. Now the default swap of each period keeps its spread, and so does the five-year one (issue #896).

The larger message is the column before: $b = 10$ multiplies the CVA of a single swap by {{ wrong_way.single_swap.rows.1.ratio | .1f }}, and nothing
on this market says whether $b$ is 0 or 10.

### 6.5 The dates

Between two dates of the grid the exposure is not computed. Here is the challenger alone, by integral without collateral and by its simulation with it: the library's dates against the
limit of finer and finer ones. No library figure is in this table, only its choice of dates is judged.

{{ table date_grid }}

The library's dates are good to {{ table dates_worst }}.

**They were the second defect** (issue #886). Each period used to count for the exposure at its last date, which is often a coupon date. Without collateral, the value
just before the coupon was never seen, and the CVA was {{ table former_open }} too small. With collateral, a coupon paid between the last call and the default makes a peak of exposure that lasts 10
days. It was applied to a whole quarter, and the CVA was {{ table former_csa }} too large. The library now has a date on each side of these jumps, and takes the mean of the two ends of a
period.

The fine dates are regular, 48 and 96 a year without collateral, 50 and 100 with it, each period taken at its end; the limit supposes that the error halves with the step. The collateral
lines are means of {{ table csa_seeds }} simulations, and know the gap to {{ date_grid.balanced_csa.error_percent | .1f }} %.

### 6.6 Bermudans

{{ table bermudan }}

Mean of 40 runs of 50,000 paths; the standard error is that of the mean. The value today of the Bermudan is {{ bermudan.bermudan.library_today | ,.0f }} in the library and {{ bermudan.bermudan.today | ,.0f }} on the challenger's grid.
The DVA of the bought Bermudan is small and noisy: it exists only after an exercise, when rates have fallen since. Seen from the other party it is the CVA of a sold Bermudan, so that one is noisy too.

The dates and the former quotes, measured by the challenger on these trades:

{{ table bermudan_defects }}

The DVA of the cancellable swap is about {{ bermudan.cancellable.dva.challenger | ,.0f }} dollars, so its percentages weigh little. A sold Bermudan's CVA carries the errors of the bought one's DVA.

### 6.7 Noise

{{ table noise }}

At 10,000 paths, one deviation is a little more than the limit of 1 %. The
error printed beside the CVA is honest: it is within {{ table announced }} of the spread really observed.

## 7. Rival models

### 7.1 Of the rate

All on the library's dates, so that only the model changes.

{{ table rivals }}

- **Volatility by period** and **two factors** keep the swap within a few percent of the site's model. They are not needed for it.
- **The strip** is Sorensen and Bollier's: the CVA of a swap is a sum of options on what is left of it, each at its own quoted vol. It fits
  the quotes by construction and is the best rival for one swap. It cannot price a book, which is why the site cannot use it.
- **A mean reversion of 10 %** is dismissed: it misses the quotes by {{ rivals.one_factor.3.vol_error | .0f }} bp.

One factor moves every rate together, so a book of offsetting swaps looks better hedged than it is. Two factors show it:

{{ table two_factors }}

The swaptions do not fix the correlation between rates; these three values are assumptions. At 0.80 one of the two mean reversions sits at the limit given to the fit (200 %), so that line is an extreme. On this book the amounts are small. On a large book of curve trades
the {{ table two_factor_worst }} would matter.

### 7.2 Of the default

{{ table credit_model }}

The last two lines keep the five-year spread. **The credit input is the first risk of this figure**, ahead of anything in the rate model.

Now a hazard rate that is itself random and correlated with rates, with the quoted credit default swap given back at every date. Its volatility of {{ inputs.history.vol | x100 .0f }} % is that of the weekly moves of the BBB
average since October 2023; a single name moves more, and 80 % is shown as an example of one.

{{ table random_hazard }}

Without correlation, a random spread changes nothing: the model is right to leave it out. With it, the size is large either way.
Over {{ inputs.history.weeks }} weeks the correlation measured between the BBB average and long rates is {{ inputs.history.correlation_with_rate | .2f }} ± {{ inputs.history.correlation_error | .2f }}: **not distinguishable from zero**. That
is the argument for the site's default. But an average of hundreds of issuers says little about one, and the sign that hurts depends on the direction of the trades.

## 8. Sensitivities

The library differentiates its own simulation (adjoint method). The challenger moves the quote by 2 bp, builds the curve, the fit and the hazard
rate again, and recomputes its integral. The library figure is the mean of 12 runs of 20,000 paths and the standard error is read from their spread. Per basis point:

{{ table sensitivities }}

The derivatives are right to {{ table risks_worst }}, with the calibration included. What they do not say:

- the exposure to vol goes through a model with two parameters for {{ table vol_count }} quotes, so the split between expiries follows the fit, not the market;
- the spread sensitivity is to a rating average, which no instrument hedges;
- the cross effect, rates and spread moving together, is not shown;
- **no hedge was tested**: nobody has checked that trading these amounts reduces the moves of the CVA from day to day.

## 9. Stress

{{ table stress }}

The two methods stay together in every case, negative rates and a counterparty close to default included. The widest gap is {{ table stress_widest }}. No market tried here breaks the arithmetic. Only the swap and the book were stressed, without collateral, wrong-way risk or early exercise. The limits of the model are in what it assumes, not in what it computes.

## 10. Mistakes planted on purpose

Ten mistakes were written into a copy of the library, one switched on at a time, and the same checks were run on each. A mistake counts as seen when a
gap exceeds four standard errors plus 0.2 % of the challenger's figure. On the library as it is, {{ table false_alarms }} checks give an alarm.

{{ table planted }}

{{ table planted_count }} are seen. "None" means the mistake leaves the CVA alone: it falsifies only the error printed beside it.

**The honest count is {{ table first_count }}.** In the first run, mistake 9 passed every check: the gaps were {{ table missed_moves }}, within the allowance above for
runs of 100,000 paths. The first check of §6.1, taken date by date, was then added. On its most significant date the gap goes from {{ table option_check }}. A mistake of that size elsewhere in the
code could still be missed.

The mistakes and the checks have the same author, which is the weak point of this section.

## 11. Reserve

The rule is the European one for prudent valuation (Regulation (EU) 2016/101). Its Article 12 on unearned credit spreads sends the model part of a CVA to the
model risk adjustment of Article 11: take the plausible models, and find the value a firm is 90 % confident to exit at.

**On one swap, the choice of rate model adds little.** {{ reserve.rate_models.count }} models of §7.1 get the same weight: those that miss the quotes by less than twice what the site's model does
({{ reserve.rate_models.dropped }} are left out), and the two strips. With so few models, the 90 % point is the last one on each side. On the cost side it is {{ reserve.rate_models.cost | ,.0f }} dollars more, which is not in the reserve below; on the other side it
would allow a CVA {{ reserve.rate_models.benefit | ,.0f }} dollars smaller. **For a book of offsetting swaps this is not true**: §7.1 shows one factor too low by up to {{ table two_factor_worst }} on it, hence
condition 5.

**The dependence between default and rates does add.** No quote gives it, history cannot tell it from zero, and it can cost a
quarter of the CVA. The reserve proposed is the rise of the CVA at a correlation of +0.5 or −0.5, whichever costs more, with the volatility of the BBB average.
It is a cost to add, and §1 gives it for the five sets and for the collateralised swap: {{ table dependence }}.

**The 0.5 is a judgement, not a 90 % point.** Nothing measured here links the two, and the figure depends on it almost entirely. Another reader may defend zero, on the history. A single name is more
volatile than an average: at a volatility of 80 % the same 0.5 would cost {{ table single_name }} on the swap. When a firm adds up its adjustments, the Annex counts half of each (Method 1); that is for a portfolio, not one netting set.

**What the reserve does not cover:** the spread itself, which is an uncertain input
(±30 % on it is worth more than this reserve), recovery and slope, the noise of one run, funding, the DVA, and everything marked "not measured" in §5. Under
collateral the first of these is a jump of rates at the default.

## 12. Worst errors found

| Error | Size | What to do |
|---|---:|---|
| Under collateral, a coupon's 10-day peak was applied to a whole quarter | {{ table former_csa }} too much | fixed (issue #886) |
| Wrong-way risk: the quoted credit default swap was not given back | up to {{ table former_rule }} | fixed (issue #896) |
| Two doubtful swaption quotes bent the whole fit | up to {{ table quote_worst }} | fixed (issue #887) |
| Without collateral, the exposure before each coupon was never seen | {{ table former_open }} too little | fixed (issue #886) |
| Noise of one run at the page's 5,000 paths | {{ noise.single_swap_5000.percent | .1f }} % (one deviation) | more paths |

The figures that rest on a choice, not an error, are larger: the spread ({{ table spread_up }} for 30 % of it) and the dependence ({{ table dependence }}).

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
