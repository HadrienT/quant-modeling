# WP 25, lot M10: protocol of the hedge of a barrier

Written on 2026-12-30, **before** the tuning of section 5 and before any run on
the test paths. Section 7 lists what had already been seen. The results go to
the M10 section of [`25-ml.md`](25-ml.md), negative ones included. A later
change of this file is a dated amendment at its end.

## 1. Question

A seller of an up-and-out call pays proportional costs. Near the barrier the
model delta jumps from a large short position to nothing. Does a trained network
hedge it better than the rules a desk uses, barrier shift included? And does it
do more than the exact computation, which on the call of
[M9](25-ml-m9-protocol.md) did as well as the network?

Setting: spot and strike 100, barrier 120 (two standard deviations away, as in
Clark's example), volatility 20 %, three months, 64 dates, zero rates,
Black-Scholes paths under the pricing measure. The barrier is watched on the
hedging dates, expiry included. Model price 2.879; 5.3 % of the paths knock out.

**At the barrier every hedge sells its position at that date's spot and pays the
usual cost**; at expiry closing is free, as in M8 and M9.

## 2. What the literature fixes

"KB" is the project's knowledge base (collection `quant`).

| Choice | Source |
|---|---|
| The product: a knock-out in the money at its barrier, whose delta is large, negative and discontinuous there | Clark 2011, §8.6 (KB `clark-2011-...`); Shreve 2004, §7.3.2 (KB `shreve-stochastic-calculus-finance-2`) |
| The position is closed when the barrier is touched | same two |
| **The desk's rule: hedge as if the barrier were further away**; "common industry practice" for Shreve, "barrier shifting" for Clark | same; Bouzoubaa, Osseiran 2010, §10.3.1; Bossu 2014, §1-1.3 (KB) |
| Discrete dates change the price of a barrier noticeably, so the model delta is computed for the 64 dates, by quadrature, not from the continuous formula | Broadie, Glasserman, Kou 1997 (KB `broadie-et-al-1997-...`); Gatheral 2006, ch. 9 (KB) |
| The width of Whalley and Wilmott's band depends on gamma squared, so it holds whatever its sign | Whalley, Wilmott 1997, eq. 3.10 (KB) |
| Leland's volatility is justified for a convex payoff. This one is not, and his equation is ill-posed for a Leland number of 1 or more | Wei, Erlangga, Zhumakhanova 2020, §1 (KB `arxiv-2010.13541`) |
| Exact optimum under exponential utility: dynamic programming on (spot, position) | Hodges, Neuberger 1989 (KB) |
| **Under the CVaR the state has to include the cost accumulated so far** | Bäuerle, Ott 2011, as used by Carpin, Chow, Pavone 2016 ([arXiv 1602.05130](https://arxiv.org/abs/1602.05130)) and Ugurlu 2015 ([arXiv 1501.02518](https://arxiv.org/abs/1501.02518), th. 2.2 and 2.3). **Not in the KB**; the original was not read |
| A band as the last layer, centred on the model delta | Imaki et al. 2021 ([arXiv 2103.01775](https://arxiv.org/abs/2103.01775)). Not in the KB |

Semi-static hedges with vanilla options (Carr, Ellis, Gupta 1998, KB) avoid most
of these costs. They need other instruments and are out of this lot: here every
hedge trades the underlying only.

The KB and a web search gave no published comparison of a learned hedge of a
barrier with the exact optimum under costs. That is not proof that none exists.

## 3. The hedges

| Hedge | Free settings, chosen on the validation paths |
|---|---|
| Delta | barrier shifted to one of 120, 121, 122, 124, 126, 128, 132, 136, 140, 150; one trade every 1, 2, 4, 8 or 16 dates |
| Leland | same, with his volatility for that interval; a heuristic here (section 2) |
| Whalley-Wilmott | same shifts; aversion 2^-4 to 2^6 |
| Hodges-Neuberger (dynamic programme) | aversion 2^(k/2) for k = -6 to 6, then the two neighbours of the best at a factor 2^(1/4) |
| Network | section 5 |
| Network that sees its P&L | the settings of the previous one, not tuned again |

The aversion of Hodges-Neuberger is refined because in M9 a coarse grid alone
gave the network a lead that was not there. Reported without a pass mark: the
model delta, every date, no shift.

Inputs of the network: those of M9 and the distance to the barrier, in standard
deviations at expiry and in standard deviations of the time left. The last one
adds the trading gains so far, without the costs paid.

## 4. Hypotheses and criteria

As in M9: `D` is a difference of risk on the same test paths, negative when the
first is better, with the interval `mean ± t(4) sqrt(s²/5 + e²)` over 5 training
seeds. H4 compares the two networks seed by seed (same training paths).

| | Hypothesis | Success if |
|---|---|---|
| H1 | The training finds the optimum when it is known. Entropic risk, aversion 0.3, costs 0, 0.2 %, 1 % | the upper end of D, network less dynamic programme, is at most 0.03 (1 % of the premium) at each cost |
| H2 (main) | The network beats the best classical rule, barrier shift included. CVaR 95 %, costs 0.05 %, 0.2 %, 1 % | the upper end of D is below 0, at 95 % after Holm's correction over the three costs |
| H3 | The network beats the tuned Hodges-Neuberger rule. Same risk and costs | same |
| H4 | Seeing the P&L improves the network. Same risk and costs | same |

"Best classical" is the lowest validation CVaR among the first three rows of
section 3. H2, H3 and H4 are each corrected over their three costs and not
across each other: H2 is the main one, H3 and H4 are secondary.

If H3 fails with an interval within ±0.03, the text says that the two are
equivalent for this purpose; if it is wider, that nothing can be said.

Reported without criterion, for every hedge: P&L distribution (histogram and
quantiles), CVaR 99 %, mean cost paid, and the learned band near the barrier
against the model delta and the exact band.

A failed hypothesis is reported as failed. No criterion moves afterwards.

## 5. Paths and tuning

| Set | Draws | Used for |
|---|---|---|
| Training | new at each iteration, seeds from 1,000,003 | gradients only |
| Validation | 100,000 paths, seed 1 | every setting |
| Test | 200,000 paths, seed 20261230, never drawn before | **one** run, at the end, all hedges together |

Network: two hidden layers of 32, batches of 2,048 paths, band. Grid: the band
centred on the delta of the call with its barrier at 120, 124 or 128; learning
rate 0.005 or 0.02. Chosen by the sum of the validation CVaR 95 % at 0.05 % and
1 %, training seed 0, 2,000 iterations. The chosen one is trained for 6,000
iterations with seeds 1 to 5, for every row of section 4. No seed is dropped.

## 6. Limits known in advance

One product, one barrier, one model with its volatility known, the underlying as
the only hedge. The barrier is watched once a day; watched continuously, the
position would be sold after an overshoot this lot does not have to pay. Costs
are proportional: near the barrier a real position also moves the market, which
is the other reason for the shift (Bouzoubaa and Osseiran). Free closing at
expiry favours whoever holds a large position then, the plain delta first.

## 7. Already seen (exploratory: evaluation seed 2, training seed 99)

- Tuned rules at 0.2 %, CVaR 95 % less premium, 50,000 paths: delta 2.66, Leland
  2.60, Whalley-Wilmott 2.48, Hodges-Neuberger 2.12.
- Networks at 0.2 %, 2,000 iterations, 100,000 paths, centred on the delta at
  124: 2.03, and 1.98 seeing its P&L. **So H2 and H3 are expected to pass at
  0.2 %**; nothing was seen at the two other costs.
- Entropic risk 0.3 at 0.2 %: 3.484 and 3.491 for two networks, 3.466 for the
  optimum.
- Without a centre the network stopped trading (five runs of six): a band that
  holds the starting position everywhere has no gradient. Raising the cost
  gradually did not cure it. Hence the centre, which M9 did without.
- The aversion 0.3 was chosen by looking at the size of the losses.

## Amendments

**2026-12-30, after the tuning, before any final training.** The grid chose
`124-0.02` (validation CVaR 95 %, premium not deducted, training seed 0):

| Centre, learning rate | Cost 0.05 % | Cost 1 % | Sum |
|---|---|---|---|
| 120, 0.005 | 4.8399 | 6.7777 | 11.6176 |
| 120, 0.02 | 4.5071 | 6.5681 | 11.0752 |
| 124, 0.005 | 4.6942 | 6.6630 | 11.3572 |
| **124, 0.02** | 4.4746 | 6.4802 | **10.9548** |
| 128, 0.005 | 4.7438 | 6.7014 | 11.4452 |
| 128, 0.02 | 4.5329 | 6.5757 | 11.1086 |

One training seed each. The higher rate wins at the three centres, so a still
higher one, or more iterations, might do better: the grid is not extended. No
criterion changes. The final trainings run on a GPU; paths and initial weights
come from the CPU's generator on every device.
