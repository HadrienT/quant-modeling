# WP 25, lot M9: protocol of the learned hedge

Written on 2026-12-29, **before** any run on the test paths and before the
tuning grid of section 4. Section 6 lists what had already been seen. The
results go to the M9 section of [`25-ml.md`](25-ml.md), negative ones included.
A later change of this file is a dated amendment at its end.

## 1. Question

A seller of a call pays proportional costs. Does a network trained on
simulated paths hedge better than the classical rules, on the same dates, and
how far is it from the true optimum where that optimum can be computed?

Setting, as in M8: spot and strike 100, volatility 20 %, three months, 64
dates, zero rates, Black-Scholes paths under the pricing measure, closing at
expiry free (the choice of Buehler et al.'s examples, section 2, "Hedging").

## 2. What the literature fixes

"KB" is the project's knowledge base (collection `quant`); the key is its
document.

| Choice | Source |
|---|---|
| P&L, indifference price `p(Z) = pi(-Z) - pi(0)`, `pi(0) = 0` for a martingale, so the price is the risk of the hedged position | Buehler, Gonon, Teichmann, Wood 2018, eq. 2.1, 3.2, prop. 3.10 (KB `arxiv-1802.03042`) |
| CVaR as the minimum of Rockafellar and Uryasev's objective | same, ex. 3.9; Crépey, Frikha, Louzi 2023, §2.2 (KB `arxiv-2304.01207`) |
| Entropic risk = certainty equivalent of exponential utility; trained without a threshold | same, §3.1 and §4.4 |
| One network for all dates with the time as an input; the position held as an input under costs | same, remarks 4.5 and 4.6, figure 5 |
| **Exact reference**: with exponential utility the optimal position does not depend on wealth; dynamic programming on (spot, position) | Hodges, Neuberger 1989, §2 and §3, eq. 7, 15 to 17 (KB `hodges-neuberger-1989-...`) |
| Classical rules to beat | Leland 1985, eq. 13; Whalley, Wilmott 1997, eq. 3.10 (KB) |
| A band as the last layer: trains faster, and is optimal for a *smooth* utility | Imaki et al. 2021, §4 and prop. 4.1 ([arXiv 2103.01775](https://arxiv.org/abs/2103.01775)). **Not in the KB**: read on arXiv |
| Adam, learning rate 0.005 to 0.01 with a cosine decay, two or three small hidden layers | Buehler §5.1; Abi Jaber, Gérard 2025, §3.2 (KB `arxiv-2508.02759`) |
| Independent test paths; several training seeds, mean and spread reported | Abi Jaber, Gérard §3.2; Aboussalah et al. 2024, §4.1.3 (KB `arxiv-2412.12213`, ten seeds); Imaki et al. §5.1 (five seeds) |

Two departures, on purpose:

- Imaki et al. centre their band on the Black-Scholes delta. Here the network
  is **not** given the delta: finding it without costs is hypothesis H2.
- Their proof needs a smooth utility and does not cover the CVaR. Under the
  CVaR the best policy may also depend on the P&L so far, which no policy here
  sees. The KB has nothing on that point. So **under the CVaR there is no exact
  reference**; there is one only under the entropic risk.

## 3. Hypotheses and criteria

`D` is a difference of risk on the **same** test paths, network minus
reference: negative means that the network is better. Its interval at 95 %
combines the spread over the 5 training seeds and the Monte-Carlo error of the
paired difference: `mean ± t(4) sqrt(s²/5 + e²)`, `t(4) = 2.776`.

| | Hypothesis | Success if |
|---|---|---|
| H1 | The training finds the optimum when it is known. Entropic risk, aversion 1, costs 0, 0.2 %, 1 % | the upper end of the interval of D against the dynamic programme is at most 0.02 (0.5 % of the premium) at each cost |
| H2 | Without costs the network finds the delta. CVaR 50 % (the level where Buehler et al., §5.2, find the two close) | mean absolute gap to the delta over paths and dates at most 0.02 at 64 dates; and the price minus Black-Scholes falls with 16, 32, 64, 128 dates, with a log-log slope in [-0.6, -0.4] |
| H3 | The price grows with the cost. CVaR 95 %, costs 0, 0.05 %, 0.2 %, 1 % | each step up is positive, by more than two standard errors |
| H4 (main) | With costs the network beats the best classical rule. CVaR 95 %, costs 0.05 %, 0.2 %, 1 % | the upper end of the interval of D is below 0, at 95 % after Holm's correction over the three costs |
| H5 | It is no worse than the delta (WP 25, M9) | the upper end of the interval of D against the daily delta is at most 0 |

"Best classical rule" in H4: the lowest CVaR on the validation paths among the
delta and Leland at their best interval and Whalley-Wilmott at its best
aversion. Reported next to it, without a pass mark: the dynamic programme with
its aversion chosen on the validation paths, a stronger rule than those three.

A failed hypothesis is reported as failed. No criterion moves afterwards.

## 4. Paths and tuning

| Set | Draws | Used for |
|---|---|---|
| Training | new at each iteration, seeds from 1,000,003 | gradients only |
| Validation | 100,000 paths, seed 1 | the settings of every rule, classical ones included, and of the network |
| Test | 200,000 paths, seed 20261229 | **one** run, at the end, all rules together |

Network settings, chosen once for every experiment by the sum of the
validation CVaR 95 % at costs 0 and 1 %, with training seed 0 and 2,000
iterations: band or direct output; batches of 512 or 2,048 paths; learning rate
0.005 or 0.02. Eight configurations, two hidden layers of 32. The chosen one is
then trained for 6,000 iterations with seeds 1 to 5. No seed is dropped.

## 5. Limits known in advance

One product, one model, one maturity, and a network trained in the very model
it is tested in: this says nothing of a wrong volatility, a barrier or an
autocall. The knowledge base has no source on how many seeds such a comparison
needs, nor on testing two trained policies; section 3 uses a plain
t-interval, which five seeds make wide.

## 6. Already seen (exploratory, on seed 2, which is not a set above)

Six short trainings (200 to 400 iterations) of the band network, on the day of
this protocol. At 1 %, CVaR 95 % less Black-Scholes was 3.19 against 3.485 for
the best classical rule of the M8 table. Without costs, 0.91 to 1.31 against
1.00 for the delta: the smaller batch with twice the iterations was the only
one below the delta, which is why the batch size is in the grid.
The dynamic programme's price was checked by simulation on seed 77: 4.4919
against 4.4901 ± 0.0022 at a cost of 0.2 %.

## Amendments

**2026-12-29, after the tuning, before any final training.** The grid chose
`band-2048-0.02` (validation CVaR 95 %, premium not deducted, training seed 0):

| Configuration | Cost 0 | Cost 1 % | Sum |
|---|---|---|---|
| band, 512, 0.005 | 4.8913 | 6.9187 | 11.8100 |
| band, 512, 0.02 | 4.8749 | 6.9159 | 11.7908 |
| band, 2048, 0.005 | 4.8865 | 6.9126 | 11.7991 |
| **band, 2048, 0.02** | 4.8727 | 6.9091 | **11.7818** |
| direct, 512, 0.005 | 4.9103 | 7.2724 | 12.1827 |
| direct, 512, 0.02 | 4.8663 | 7.1597 | 12.0260 |
| direct, 2048, 0.005 | 4.8858 | 7.2615 | 12.1473 |
| direct, 2048, 0.02 | 4.8636 | 7.1278 | 11.9914 |

One training seed each: the four band configurations are too close to rank with
confidence, the gap between band and direct at 1 % is not. No criterion changes.
The trainings may run on a GPU; paths and initial weights come from the CPU's
generator on every device.
