# WP 25, lot M10b: a training that does not fail, and smaller extreme losses

Written on 2026-12-31, **before** the tuning of section 5, the count of section
4 (H0) and any run on the test paths. Section 7 lists what had been seen. A
later change is a dated amendment at the end. Same product, costs, paths, hedges
and statistics as [M10](25-ml-m10-protocol.md) unless said otherwise.

## 1. Question

[M10](25-ml.md) left two defects. Two trainings of 45 failed, and each made a
hypothesis fail. And the network, with the lowest CVaR 95 %, lost more than the
exact programme in the worst path of a thousand. Can the first be prevented, and
the second reduced, without giving up the gain on the CVaR 95 %?

## 2. What the literature fixes

"KB" is the project's knowledge base (collection `quant`).

| Choice | Source |
|---|---|
| Clip the norm of the gradient against a jump of the loss | Pascanu, Mikolov, Bengio 2013, algorithm 1 ([arXiv 1211.5063](https://arxiv.org/abs/1211.5063)); in this field Sridi, Bilokon 2023, §4.5.2 (KB `arxiv-2309.07843`), where the failure depends on the seed as here; Itkin 2019, §4.2 (KB `arxiv-1906.03507`) |
| Start Adam with a small rate: its first steps rest on an estimate of the gradient's scale from few batches | Liu et al. 2020 ([arXiv 1908.03265](https://arxiv.org/abs/1908.03265)) |
| A higher CVaR level gives smaller extreme losses | Buehler et al. 2018, §5.2 (KB `arxiv-1802.03042`), without costs |
| Weighting two CVaR levels is still a coherent, spectral measure | Acerbi, Simonetti 2002 ([arXiv cond-mat/0203607](https://arxiv.org/abs/cond-mat/0203607)); Fissler, Ziegel 2015, §5 (KB `arxiv-1503.08123`) |
| A gradient made of few tail paths is unstable; at 99 % it needs special care | Zhang, Godin 2026 ([arXiv 2609.02014](https://arxiv.org/abs/2609.02014)), who cut their rates a thousandfold |
| Bring the hard part of an objective in once the solution has its shape | the curriculum of Rohan et al. 2026, §3.1 (KB `arxiv-2605.06688`), for another problem; its use here is ours |

Not in the KB: the three arXiv papers given by link.

## 3. The change

- **Stable start**: the rate rises over the first 100 iterations; the norm of
  each gradient is clipped at 1. For every network of this lot.
- **Risk "mix"**: half CVaR 95 %, half CVaR 99 %. The training minimises the CVaR
  95 % during its first third, moves linearly to the mix over the second and
  keeps it to the end.

Nothing else changes: network, batches of 2,048, rate 0.02, 6,000 iterations.

## 4. Hypotheses and criteria

New training seeds, 101 to 105. Every rule is tuned again on the mix, with the
grids of M10; "HN" is Hodges-Neuberger. Intervals as in M10.

| | Hypothesis | Success if |
|---|---|---|
| H0 | The stable start prevents the band that never trades. 150 new seeds (2000 to 2149), each trained with and without it for the first 150 iterations of the full schedule, entropic risk, cost 1 % | fewer seeds stop trading with it than without, one-sided McNemar test at 2.5 %; and the upper end of its failure rate, Clopper-Pearson at 95 %, is at most 5 % |
| H1 | No final training of the 45 fails | none has a validation risk more than 0.1 above the median of its five seeds |
| H2 | The training finds the known optimum (H1 of M10, failed there at 1 %) | upper end of network less optimum at most 0.03 at each cost |
| H3 (main) | On the mix, the network beats HN tuned on the mix | upper end below 0 at each cost, Holm |
| H4 | The extreme losses are smaller than those of M10's networks: CVaR 99.9 %, same test paths, for the network and for the one that sees its P&L | same, both groups of seeds counted in the error; Holm over the costs, for each network |
| H5 | The gain on the CVaR 95 % is kept | network less HN tuned **on the CVaR 95 %**: upper end at most 0.03 at each cost |
| H6 | The extreme losses are no longer larger than the exact programme's: CVaR 99.9 %, HN tuned on the mix | upper end below 0, Holm |
| H7 | Seeing the P&L improves the mix | as H4 of M10 |

H1 alone proves little: with M10's rate of 2 in 45, no failure would have a
probability of 13 % without any fix. H0 is the test of the fix for the first kind
of failure. **The second kind, a jump late in the training, was seen once and
not reproduced: clipping is the usual answer to it, and this lot cannot show that
it was the cure.**

Reported without criterion: for every hedge the CVaR 95, 99 and 99.9 %, the worst
path and the standard deviation.

A failed hypothesis is reported as failed. No criterion moves afterwards.

## 5. Paths and tuning

| Set | Draws | Used for |
|---|---|---|
| Training | new at each iteration | gradients only |
| Validation | 100,000 paths, seed 1 | every setting |
| Test | 400,000 paths, seed 20261231, never drawn before | **one** run, all hedges together. Twice M10's: a CVaR 99.9 % rests on one path in a thousand |

Tuning: the barrier whose delta centres the band, 124, 128 or 132. Chosen by the
sum of the validation mix at 0.05 % and 1 %, training seed 0, 3,000 iterations.

## 6. Limits known in advance

Those of M10. The weight one half, the 100 iterations, the clip at 1 and the
shape of the ramp were fixed on one training seed each, not tuned. M10's networks
were trained on another risk: H4 measures the whole change, not one part of it.

## 7. Already seen (exploratory: evaluation seed 2, training seed 99 or 1000 to 1039)

- Stopped trading after 150 iterations, 40 seeds: 5 as in M10, 7 with the clip
  alone, 1 with the warm-up alone, 0 with both.
- CVaR 95 / 99 / 99.9 %, premium received, 100,000 paths, 2,000 iterations (3,000
  with the ramp), one training each:

| Training | Cost 0.2 % | Cost 1 % |
|---|---|---|
| CVaR 95 % only | 2.00 / 2.59 / 4.28 | 3.53 / 4.20 / 5.85 |
| Mix from the start | 2.04 / 2.43 / 3.31 | 3.68 / 4.11 / 4.73 |
| CVaR 99 % only | 2.10 / 2.42 / 3.14 | 3.72 / 4.11 / 4.68 |
| **Mix brought in by the ramp** | 2.02 / 2.41 / 3.33 | 3.56 / 4.03 / 4.89 |
| Mix from the start, centred on 132 | | 3.57 / 4.02 / 4.77 |
| HN, aversion 2 | 2.11 / 2.54 / 3.21 | 3.59 / 4.09 / 4.75 |
| HN, aversion 2.83 | 2.14 / 2.49 / 3.05 | 3.61 / 4.02 / 4.57 |

- At 1 %, mix from the start: 6,000 iterations, batches of 8,192, a clip at 5, a
  longer warm-up without clip, a weight of a quarter gave a CVaR 95 % of 3.66 to
  3.69, above HN's. Starting from HN's own band gave 3.71.

**So H3 is expected to pass at 0.2 % and to be close at 1 %; H4 to pass; H6 to
fail, at 0.2 % and 1 % at least.** Nothing was seen at 0.05 %, nor for the network
that sees its P&L.

## Amendments

**2026-12-31, after the tuning, before any final training.** The grid chose the
centre 124, M10's (validation mix, premium not deducted, training seed 0):

| Centre | Cost 0.05 % | Cost 1 % | Sum |
|---|---|---|---|
| **124** | 4.6656 | 6.6709 | **11.3365** |
| 128 | 4.6664 | 6.7332 | 11.3996 |
| 132 | 4.6792 | 6.7269 | 11.4061 |

One training seed each. No criterion changes.
