# WP 41: Beyond multilevel RQMC, the study of issue #374

| | |
|---|---|
| **Status** | *Done* (2026-12-28): every lead of the issue is measured or shown to have lost its target. The study changed no production estimator; one loop got twice as fast with the same bits (#948). Then #949 moved the scripts' rough Bergomi to exponential factors, on the CPU and the card (section 6 (h)), which moves its prices by about 1 bp of vol. What is adopted has its own issue (section 1) |
| **Depends on** | WP 26 (§8 to §10, §26: multilevel, RQMC, conditioned payoffs), WP 23 (§13.4, §14.6, §14.8: exposures by regression), WP 33 (P4: SLV leverage by PDE), WP 22 (rough Bergomi), WP 27 (§14.15, §14.16: second order through a grid) |
| **Unlocks** | #946 (Bermudan exposure by a recursion on nodes), #947 (the regression's bias, a certificate), #948 (rough Bergomi calibration, faster loop: done with this study), #949 (rough Bergomi on the GPU, four factors: measured, 9 to 27 times faster than the direct sum; ported with six factors, section 6 (h)), #950 (a coarser level 0: measured, not adopted) |
| **Lead 1** | Numerical smoothing was studied first, in [WP 26, "§ #374 lead 1"](26-performance.md) (issues #747 and #748) |

The library went from plain Monte Carlo to variance reduction, the GPU, RQMC and multilevel RQMC. The
issue listed what could come next, each with the first measurement that decides. The rule of WP 26 §3
holds throughout: an approximation enters the estimator only inside a multilevel sum that corrects it.

All runs are on a CPU, four shared cores, one thread a run: costs are in path-steps or evaluations first,
in thread CPU time second. The GPU times, on one V100, are section 4's, section 2's on a coarser level 0 and section 6's (g).

## 1. The comparison

| Lead | What was measured | Verdict |
|---|---|---|
| 1. Numerical smoothing | WP 26 | **Adopted** for digitals and daily knock-outs (#747, #748); not for autocalls |
| 2. Nested multilevel for a CVA | Cost to a target error against today's regression, on a trade with a closed form and on a worst-of-three phoenix seen from both sides | **Not adopted as the exposure method**: one number, where the regression gives every date and metric. **Adopted as a check**: it measures the regression's bias to ± 0.5 % for about 10⁷ path-steps on two cases of three |
| 3. FP32 paths, FP64 correction | The correction's variance, its size against RQMC, the cost ratio r = c₃₂ / c₆₄ under which it pays | **Not adopted**: r = 0.58 to 0.65 on the V100, where only the largest runs would gain 1.5 times. The bar for a prototype was 0.50 |
| 4. Multi-index Monte Carlo | Read in the code | **No target left**: it refined the particle calibration, which the site replaced by the PDE (#454) |
| 5. Richardson weights (ML2R) | Bias by quadrature, cost at equal error, real runs, i.i.d. and RQMC | **Not adopted**: 2.5 to 10 times cheaper on log-Euler with a coarse level 0; the same cost, or dearer, in the page's set-up |
| 6. Randomised levels | Variance × work with the measured rates | **Not adopted**: 1.3 to 1.5 times MLMC's cost at best, and an unreliable error bar |
| 7a. Chebyshev interpolation | Three exposure profiles against direct revaluation, one PDE sweep, the regression | **Not adopted**: one backward solve already gives the whole axis. By-product **adopted**: the Hull-White Bermudan's continuation by a backward recursion on nodes (#946) |
| 7b. Markovian rough volatility | Smile error by number of factors, time step, cost, calibration, multilevel | **Ported for the scripts** (#949, six factors, CPU and card); the calibration keeps the hybrid scheme, 1.1 to 1.5 times slower on the CPU. In the study, four factors hold the smile within 1 bp, no history, and run 9 to 27 times faster than the direct sum on the V100 (#949) |
| 8a. A C¹ leverage in the strike | Repricing, exact gamma against the bump, tails, cost | **Not adopted**: the exact gamma has 3 to 11 times the bump's variance, at the same cost. The refusal of the exact second order stays |
| 8b, 8c. Leverage grid, cheaper estimators | Read in the code | **Obsolete** with the particles |
| 8d, 8e. Global smooth leverage, control variates | Papers read | **No case with two factors**; to reopen with stochastic rates or a multi-factor variance |
| 8f. Fokker-Planck calibration | - | **Delivered** (WP 33 P4, #456) |

What the leads share: four of them lose to something the library already has (the daily level 0, one PDE sweep,
the PDE leverage, the spot bump). The useful results are mostly by-products:

1. **The Bermudan's regression can go**: a recursion on 32 nodes builds in 0.04 s instead of 1.27 s, and
   divides the error of the expected exposure by 29 (#946). Today's error is of the size of the Monte Carlo's own,
   so the profiles shown are not wrong.
2. **The regression's bias on a scripted exposure is not visible in its own error bar.** On the phoenix seen from
   the coupon's side, four buckets on the first asset leave the CVA 22 % wrong. The engine takes no multi-asset script today,
   so nothing shown is affected; it is a warning for the day it does (#947).
3. **The page's level 0 is finer than it needs, but stays.** With monthly steps the page's rule would price the vanilla in 1.96 × 10⁷
   steps where the daily level 0 takes 8.29 × 10⁷. Measured since on SPY and the card (#950, section 2): 12 to 196 ms saved a
   run at 52 steps a year, for up to 1.7 times the error; at a tighter target only the phoenix still gains.
4. **Rough Bergomi's calibration sums its history one term at a time**; the simulation model already had the
   faster loop. Shared since, 72 to 36 ns a path-step at the calibration's 400 steps a year, with the same bits (#948).
5. **The 1 % spot bump is 4 % high** on a one-month gamma at K/F = 1.05 under SLV (section 7).

## 2. Lead 5: Richardson weights on the levels (ML2R)

**Status: studied, not adopted.** The weights do what the paper says and divide the cost by 2.5 to 10 where the scheme is log-Euler and level 0 is coarse. The Pricing page is in neither case: with Milstein before the dates and 252 steps a year on level 0, ML2R and MLMC cost the same at the 0.2 % target, and on the daily up-and-out ML2R is dearer. Nothing in the library changed; the prototype `benchmarks/ml2r_study.cpp` stays to measure it again.

**The method** (Lemaire & Pagès, `arxiv-1401.1177` v4, read for this study). ML2R is MLMC with the correction of level l multiplied by a fixed weight (their eq. 3 and 43): P̂ = mean(P_0) + Σ W_l mean(P_l − P_{l−1}), W_l = w_l + … + w_{R−1}. The w solve a Vandermonde system (eq. 11, closed form eq. 14) that cancels c_1 h^α … c_{R−1} h^{α(R−1)} in E[P_h] − E[P]. What is left is of order h^{αR} (eq. 13, 15), so fewer levels are needed. For α = 1, M = 2:

| Depth R | W_0 … W_{R−1} |
|---|---|
| 2 | 1, 2 |
| 3 | 1, 0.667, 2.667 |
| 4 | 1, 1.048, 0.381, 3.048 |
| 5 | 1, 0.997, 1.092, 0.203, 3.251 |

The price is the finest level's variance multiplied by 4 to 11. What the paper says of the choices:
- *β*: the gain over MLMC tends to infinity as ε → 0 when β < 1, is a factor log(1/ε) when β = 1, and the rate is the same, ε⁻², when β > 1 (Theorem 3.12 and its comments).
- *M*: with β < 1 the best asymptotic rate is at M = 2 (Theorem 3.12). In practice they minimise the predicted cost over M = 2..10 (eq. 56) and their tables use M = 4 to 10. The library couples at M = 2 only; other M were not measured.
- *α*: assumed known, the weights depend on it. Their 22 times (CPU time at the smallest ε, up to 61 at equal empirical RMSE) is a *continuous* barrier watched on the Euler grid, α = 0.5, β = 0.5 (§5.4.3). Our barriers are on fixed dates and α = 1 (measured below), so that figure does not carry over. They assume the expansion for the barrier, they do not prove it.

**Set-up.** `qm_mlmc_conditional_bench`'s skewed 5 × 3 local vol, its scripts, the library's `LevelSampler` and `QmcLevel`, one year. Level 0 is monthly for the vanilla (K = 100) and the digital (K = 100, pays 100), daily for the up-and-out (K = 100, B = 130, daily closes). "Conditioned" is `lastStepCall`, `lastStepDigital`, `knockOutAbove` with the coarse path conditioned on the fine one. Cost is the library's unit, model steps, fine plus coarse. "MLMC + RR" is a control: plain MLMC with the finest correction counted twice, which removes c_1 h alone.

**The bias without Monte Carlo.** One step of either scheme is an explicit function of one gaussian, so E[P_l] is a chain of one-dimensional integrals, computed by a backward recursion in ln S on the library's own time grid. The bias of any weighting of the levels is then known to about 1e-5 % of the price, far below every bias judged here.

**Checks.**
- Weights: eq. 14 against eq. 12, 7e-16; the terms h^α … h^{α(R−1)}, zero to 1.6e-15; the h^{αR} term against eq. 13, 7e-16 (R = 2..8, M = 2, 3, 4, α = 0.5, 1). `ml2r_study weights` exits non-zero if they fail.
- The recursion: halving its spacing moves E[P_3] by 5e-6 at most (digital, Milstein; about 1e-6 or less elsewhere). The two schemes, whose biases differ, extrapolate to the same price: digital 58.9064373 and 58.9064372, vanilla 10.9196582 twice, up-and-out 5.4564897 and 5.4564898.
- The recursion against the library's sampled levels: 208 level means, MC and RQMC, rms z 0.89, 5 above 2, the largest 2.82 (0.15 on another seed).

### (b) Is the bias a series in powers of h?

Bias in % of the price, level 0 / 1 / 2 / 3, then the residual of ML2R started at level 0:

| Product, scheme | MLMC, finest level 0 / 1 / 2 / 3 | ML2R R = 2 | R = 3 | R = 4 |
|---|---|---|---|---|
| digital, log-Euler | −1.46 / −0.69 / −0.33 / −0.16 | +0.083 | +0.0012 | −0.0003 |
| digital, Milstein before dates | −0.27 / −0.12 / −0.063 / −0.033 | +0.017 | −0.0078 | −0.0010 |
| vanilla, log-Euler | +0.86 / +0.45 / +0.23 / +0.12 | +0.042 | −0.0021 | −0.0002 |
| vanilla, Milstein before dates | −1.08 / −0.61 / −0.32 / −0.17 | −0.14 | −0.0031 | −0.0002 |
| up-and-out, log-Euler | −0.39 / −0.19 / −0.097 / −0.049 | −0.0004 | −1e-5 | −2e-5 |
| **up-and-out, Milstein before dates** | −0.39 / −0.092 / −0.020 / −0.0036 | **+0.21** | +0.0003 | −4e-5 |

- **Yes in practice on this surface, with α = 1, for the hard discontinuities too.** The R = 2 residual falls by about 4 a level once h is small enough. The higher orders do not follow 2^R cleanly (σ_loc is only C¹ in the strike and its slope in T breaks at 0.5), but by then the residual is under 0.01 %.
- **On the up-and-out under Milstein before dates, R = 2 is worse than no weight**: +0.21 % against −0.092 % for plain MLMC on the same two levels. On daily closes every level-0 step reaches a date, so level 0 is all log-Euler and one step in 2^l is on level l. The bias is then c_1 h + c_2 h² with c_2 dominant (it falls by 4.2 and 4.6 a level), and weights that kill c_1 amplify c_2. MLMC already gets nearly second order for free there.
- **A jump of σ_loc in T breaks the series under log-Euler.** On the same smile with σ_loc falling by a third at T = 0.37 (synthetic; market grids jump at each slice, § 26.5), the vanilla's log-Euler bias goes −1.05, −0.16, +0.21, +0.04, −0.04 % and ML2R's residual stays at 0.04 to 0.7 % at every depth tried, worse than plain MLMC with the same finest level in every case. Milstein before dates puts a step on the jump and the series is back (R = 3: −0.002 %).

### (c) Cost at equal error, i.i.d. draws

The cheapest estimator of each method, bias and variances known, over the depth and the start level: (Σ |W_l| √(V_l C_l))² / (ε² − bias²). MLMC's cost over ML2R's, above 1 when ML2R wins (levels of MLMC → ML2R):

| Product, estimator | β | 0.2 % | 0.05 % | 0.01 % |
|---|---|---|---|---|
| digital hard, log-Euler | 0.48 | **3.0** (2..4 → 0..1) | **4.9** | **12.6** |
| digital conditioned, log-Euler | 0.50 | **2.5** (0..4 → 0..1) | **3.7** | **9.1** |
| up-and-out hard, log-Euler | 0.60 | **1.4** (0..2 → 0..1) | **3.6** | **10.0** |
| up-and-out conditioned, log-Euler | 0.48 | **1.4** (0..2 → 0..1) | **2.5** | **5.4** |
| vanilla hard, log-Euler | 1.04 | 1.6 (0..4 → 0..1) | 1.8 | 2.4 |
| digital hard, Milstein before dates | 0.99 | 1.04 (0..1 → 0..1) | 2.1 | 2.5 |
| digital conditioned, Milstein before dates | 1.46 | 1.08 (0..2 → 0..1) | 1.2 | 1.2 |
| up-and-out hard, Milstein before dates | 1.01 | 0.96 (0..1 → level 1 alone) | 0.71 | 0.99 |
| up-and-out conditioned, Milstein before dates | 1.40 | **0.78** (0..1 → 0..2) | 0.92 | 1.06 |
| vanilla hard, Milstein before dates | 2.04 | 1.05 (0..6 → 0..2) | 1.07 | 1.06 |

The paper's ordering holds: the gain is where β < 1 and grows as ε falls; at β > 1 level 0 takes 70 to 86 % of MLMC's cost and little is left to win. The V_l carry 1 to 5 % on most levels used, 10 to 58 % on the finest hard ones, so the 0.01 % column of the hard rows is indicative. The control MLMC + RR equals ML2R wherever ML2R stops at R = 2, and is within 2 times elsewhere.

**Actual runs** of those plans (independent replicates, RMSE against the recursion's price, over the target):

| Case, target | MLMC: RMSE / target, steps a run | ML2R: RMSE / target, steps a run | Runs |
|---|---|---|---|
| digital cond., log-Euler, 0.2 % | 1.00 ± 0.05, 1.12e7 | 1.06 ± 0.06, 4.48e6 (**÷2.5**) | 200 |
| digital cond., log-Euler, 0.05 % | 1.03 ± 0.13, 3.90e8 | 0.97 ± 0.08, 1.05e8 (**÷3.7**) | 40 |
| digital hard, log-Euler, 0.2 % | 1.04 ± 0.09, 3.46e7 | 1.08 ± 0.09, 1.14e7 (**÷3.0**) | 100 |
| digital cond., Milstein, 0.2 % | 1.00 ± 0.06, 2.29e6 | 1.05 ± 0.05, 2.11e6 (÷1.08) | 200 |
| digital cond., Milstein, 0.05 % | 0.91 ± 0.10, 4.50e7 | 1.12 ± 0.14, 3.77e7 (÷1.19) | 40 |
| vanilla hard, Milstein, 0.2 % | 1.01 ± 0.06, 5.84e6 | 0.99 ± 0.07, 5.54e6 (÷1.05) | 100 |
| up-and-out cond., log-Euler, 0.2 % | 0.82 ± 0.08, 2.48e8 | 1.00 ± 0.10, 1.82e8 (÷1.37) | 30 |
| up-and-out cond., Milstein, 0.2 % | 0.86 ± 0.09, 1.93e8 | 0.92 ± 0.10, 2.48e8 (**×1.28**) | 30 |

Both methods land on the target, so the predicted ratios are real.

### (d) Under RQMC levels

32 digitally shifted Sobol replicates a level; each V_l(N) measured on 128 replicates (± 13 %) and fitted by a power law. The level-0 variance falls as N^−1.2 to N^−1.9, the corrections' as about N^−1. Conditioned estimators, MLMC's cost over ML2R's (* : some points past those measured, extrapolated):

| Product, scheme | 0.2 % | 0.05 % | Actual runs at 0.2 %, MLMC / ML2R: RMSE / target (steps) |
|---|---|---|---|
| digital, log-Euler | **6.2** | **10.6*** | 0.99 ± 0.07 (4.26e6) / 0.83 ± 0.07 (8.5e5) |
| vanilla, log-Euler | **2.8** | **4.7** | 0.92 ± 0.06 (1.17e6) / 0.81 ± 0.06 (4.3e5) |
| up-and-out, log-Euler | 1.5* | 5.3* | ML2R alone: 0.86 ± 0.07 (4.1e7) |
| digital, Milstein before dates | **0.83** | 2.4 | 0.95 ± 0.06 (1.46e5) / 0.93 ± 0.06 (1.86e5) |
| vanilla, Milstein before dates | 1.2 | 1.45 | 1.00 ± 0.07 (2.66e5) / 0.97 ± 0.06 (2.26e5) |
| up-and-out, Milstein before dates | **0.42** | 0.69* | 0.98 ± 0.09 (2.9e7) / 0.79 ± 0.09 (7.0e7) |

The weights pay more under RQMC than under plain Monte Carlo where they pay at all: Sobol makes level 0 cheap, so the corrections, whose number ML2R cuts, are the larger share. For the same reason they cost more on the up-and-out.

### What the page would see

The page runs Milstein before dates with **252 steps a year on level 0** (`DEFAULT_STEPS_PER_YEAR`), levels 0..2 and 1,024 points a replicate at least, and half the mean square to each error. The same rule, fed the exact bias:

| Conditioned, level 0 daily | Bias on level 0 alone | 0.2 %: MLMC / ML2R steps | 0.05 % | 0.01 % |
|---|---|---|---|---|
| digital | −0.014 % | 8.29e7 / 8.29e7, both at the floor | 1.00 | 1.00 |
| vanilla | −0.069 % | 8.29e7 / 8.29e7, both at the floor | 1.00 | 3.1 |
| daily up-and-out | −0.39 % | 1.07e8 / 1.40e8 (**ML2R ×1.3**) | 0.61 | 0.87 |

**ML2R is moot in production.** At the page's target both methods run the same levels and the same points: for the vanilla and the digital, the daily level 0 alone is already inside the target and the minimum run costs more than the target needs. The one product whose level-0 bias matters is the one where R = 2 fails.

**Verdict: not adopted.** What would change it:
1. *A coarser level 0.* With monthly steps the page's rule would need levels 0..4 for the vanilla with MLMC (1.96e7 steps) and 0..2 with ML2R (4.26e6, ÷4.6). Both are below the 8.29e7 of today's daily level 0, and most of that saving needs no weight. The coarser level 0 itself was measured first, on SPY's grid and the GPU: next section.
2. *A model held to log-Euler with β ≤ 1 and a smooth surface in T* (no Milstein step). ML2R, or simply doubling the last correction, is then worth 1.4 to 3 at 0.2 % and more below.
3. *Targets of 0.01 %*, for products without daily dates.

**Limits.**
- One synthetic surface; SPY's grid was not run. The jump test says log-Euler ML2R would be unsafe there.
- CPU step counts, no GPU time. The one-year products of the table only, no phoenix.
- Both methods were given the exact bias. A production ML2R needs its own bias test: the paper runs blind with constants set to 1 (§5.1), and the library's test, |Y_L| / (2^α − 1), measures the bias ML2R has just removed. That cost is not counted here and goes against ML2R.
- The bias past the recursion's finest level (7, or 4 on daily grids) is a polynomial in h through its last levels.
- The greedy doubling rounds points to powers of two, so the RQMC runs' step ratios differ from the fitted ones.

**Run** (one thread; target `qm_ml2r_study`): `ml2r_study weights`; `ml2r_study bias digital euler 8`, `bias vanilla euler 7 jump`, `bias ko before 4`; `ml2r_study mc digital euler 9 200000 200 cond 40`, `mc ko before 5 100000 30 cond 0`; `ml2r_study qmc digital euler 7 13 100 cond 100`, `qmc vanilla before252 4 11 0 cond`, `qmc ko before 3 12 40 cond`. Each prints its CPU cost or finishes in 1 to 10 minutes, except the digital's 40 runs at 0.05 % and the up-and-out's Monte Carlo runs (20 to 40 minutes). Every command line and its output: `benchmarks/results/2026-12-28-374-ml2r.txt`.

### A coarser level 0 (#950)

`benchmarks/multilevel_first_level.cpp`: the page's run as it is (Milstein before dates, a step at every maturity of the Dupire grid, 1,024 points a replicate and levels 0..2 at least), on SPY's production grid of 2026-12-04, with level 0 at 252, 52 and 12 steps a year. One V100, 24 seeds, median time of the engine's call; the error is the root mean square against a tighter run (ten times in the first table, five in the second), in % of the price. The host was shared (load 6 to 9), so differences of a few ms mean little.

| Target 0.2 % (the page's) | Price, ms: 252 / 52 / 12 | Price and risks, ms | Error, %: 252 / 52 / 12 |
|---|---|---|---|
| vanilla, 1 year | 26.6 / 14.8 / 13.7 | 104 / 71 / 78 | 0.052 / 0.090 / 0.144 |
| digital, 1 year | 29.9 / 8.2 / 3.6 | 111 / 40 / 26 | 0.065 / 0.062 / 0.090 |
| phoenix, 2 years | 60.9 / 15.9 / 6.3 | 278 / 81 / 43 | 0.027 / 0.027 / 0.041 |

| Target 0.05 % (8 seeds) | Price, ms | Price and risks, ms | Error, % |
|---|---|---|---|
| vanilla | 29.3 / 31.0 / 91.1 | 120 / 142 / 382 | 0.028 / 0.030 / 0.048 |
| digital | 38.3 / 44.7 / 20.9 | 146 / 204 / 130 | 0.038 / 0.014 / **0.058** |
| phoenix | 61.0 / 16.1 / 6.7 | 284 / 88 / 48 | 0.028 / 0.023 / 0.042 |

- **Time follows the steps; the vanilla pays for one more level.** Where a run stops at level 2, 52 steps a year is about 4 times faster: 3.6 on the digital, 3.8 on the phoenix, 4.0 on the vanilla's first run (28.2 to 7.1 ms). But the vanilla's bias test asks for level 3 on about half the seeds (13 of 24, counted on the CPU), so its median gains 1.8 only.
- **12 steps a year is out.** On the vanilla the corrections do not decay before level 3 (+0.069, +0.058, +0.063, +0.040, +0.021): the bias test reads a series that has not started converging. On the CPU, which starts with fewer points, the run stops at level 2 with 0.275 % of error for a target of 0.2 %, and an estimated bias of 0.084 %.
- **52 is safe at the page's target**, but it leaves a bias of about 0.09 % of the price on the vanilla, where 252 leaves 0.03 % (the reference completed by its next corrections). At 0.05 % it needs levels 3 and 4 on the vanilla and the digital, and loses what it had gained.
- The risks follow: the delta's spread between seeds goes from 0.0011 to 0.0020 on the vanilla, does not move beyond the noise of 24 seeds on the other two (0.0037 to 0.0045 on the digital, 0.029 to 0.025 on the phoenix).

**Verdict: not adopted, level 0 stays at 252 steps a year.** A request gains 12 to 45 ms on a price and 34 to 196 ms with its risks, out of the 0.3 to 0.8 s that WP 26 §10.3 measured for a whole request; in exchange every local vol price of the page moves and the vanilla's error grows 1.7 times. The minimum run of 252 steps already sits 3 to 7 times under the target, and that margin costs little on the card.

**What would change it**: many multilevel runs in a row (a book marked under local vol, a scenario grid), above all of products whose runs stop at level 2, where 52 is 4 times faster at the same error; or a page without a card: on four CPU threads 52 was 1.7 to 3 times faster on all three, within the target (the three products ran at once on four cores, so these ratios are rough).

**Limits.** One surface, one day, three products; the seeds' errors share a reference whose own standard error is 0.01 % of the price. The engine's call only: no API, no kernel compilation. **Run**: `qm_multilevel_first_level benchmarks/data/slv_spy_2026-12-04.txt gpu 24 2e-3 2e-4`, then `gpu 8 5e-4 1e-4`; `QM_BENCH_LEVELS=5 … cpu` for the corrections. Output: `benchmarks/results/2026-12-28-950-first-level.txt`.

## 3. Leads 2 and 6: nested multilevel for the CVA, and its randomised form

**Verdict.** Not adopted as the production exposure method: the regression gives every date, metric and
greek from one run, and nested MLMC gives one number. **Adopted as a check** (to build on demand): paired
with the fitted regression, it measures the regression's CVA bias to ±0.5 % (95 %) for about 10⁷ path-steps,
half a CPU second, on two of the three cases. Lead 6 is not adopted: finite variance, but no gain over MLMC.

### What it is

CVA = LGD Σ_i dPD_i D(t_i) E[V(t_i)⁺], V(t_i) = E[X_i | state(t_i)], X_i the discounted later flows. When V has
no closed form, today's engine regresses X_i on the state (§13.4, §14.6, §14.8). The nested estimator replaces V
by an average of 2^l inner paths; level l corrects 2^(l-1) to 2^l, and the coarse value is the average of the
positive parts of the two halves, so a correction is non-zero only when the halves disagree on the sign. If V
is never negative there is nothing to do: E[V⁺] = E[V] = E[X] by the tower property, without inner paths
or regression. That case is not measured.

| Source | Read | What it says |
|---|---|---|
| Haji-Ali & Spence 2023, arXiv 2308.07835 | yes | Eq. (5): the antithetic correction. Assumption 2.2: moments q > 2 of X, and P(\|V\| < x) ≤ ρx near 0 (bounded density at 0). Prop. 2.3: E\|Δ_l\|^p = O(2^(-q(p+1)l/(2(q+1)))), so β → 3/2 and a kurtosis ~ 2^(l/2) when X has all its moments; cost ε⁻². Without the antithetic: β = 1, ε⁻² (log ε)² |
| Lemaire & Pagès 2014, arXiv 1401.1177 | §4.2 | Prop. 4.3: β = 1 for a Lipschitz f (no antithetic); the weak expansion needs f 2R times differentiable. The positive part is not: ML2R's weights are not covered here |
| Rhee & Glynn 2012, arXiv 1207.2452 | yes | The randomised level; finite variance and finite expected cost need β > γ. It is the "sum" form; the single-term form Δ_κ/p_κ is eq. (12) of the next paper |
| Giles, Haji-Ali & Spence, arXiv 2301.05886 | §2.4 | The same nesting for CVA risk. Prop. 2.3: finite variance and cost, but only moments below 23/11 |
| Giles 2015, Acta Numerica §9 | **no** | people.maths.ox.ac.uk and cambridge.org are blocked from this machine. His 2013 survey (arXiv 1304.5472, §7.1) only mentions the averaging of the two halves |

### Set-up

`benchmarks/nested_mlmc_cva.cpp`, one thread. Hazard 2 %, LGD 60 %, quarterly dates.

- **a**: five yearly flows (S − 100) − 2 (S − 165)⁺ under Black-Scholes (vol 25 %). V is closed-form and changes
  sign twice; the CVA is a quadrature, so every bias is exact. The estimators only see the flows.
- **b**: a phoenix autocall on the worst of three assets, 12 dates, memory coupons, capital loss below 60 %,
  against a funding leg, seen from the coupon receiver. V⁺ is small (at most a few coupons) and X has a standard
  deviation of 24: the hard case.
- **c**: the same trade from the other side: the CVA is 26 times larger.

Nested MLMC draws one exposure date per outer path, with probability ∝ dPD_i D(t_i). The regression is the
library's `BucketedRegression` at its defaults (degree 2, 4 buckets on the first regressor, pilot = 4 × paths
between 20 000 and 200 000) with the regressors `script_future_value.cpp` would take: the state first, then the
script's variables (the worst performance, the missed coupons; a variable with at most four values is a regime).
The engine has no multi-asset scripts today, so in b and c "state first" extrapolates its rule: buckets on
asset 1. "Worst first" is the favourable ordering. Cost unit: one path-step (one move of the state to the next
date needed); then thread CPU time.

### Checks

- **a**: the exact CVA is 0.891769; the reference programme (plain nested, no telescoping, 1/K bias removed)
  gives 0.89188 ± 0.00022 (K = 1024) and 0.89144 ± 0.00022 (K = 4096).
- **b, c**: the same programme is the reference, both K pooled: b 0.0080701 ± 0.0000063 (**0.08 %**), c 0.21343 ±
  0.00008 (**0.04 %**). A second writing, E[1{V̂>0} X] + E[|V| 1{signs differ}], agrees within 1.2 of its errors.
- **A surprise, followed up.** The first 23 runs of a's 0.2 % plan had a mean of −0.108 ± 0.029 % where +0.05 % is planned.
  Two more seeds gave +0.061 ± 0.044 and −0.028 ± 0.030, 200 fresh runs +0.033 ± 0.014 (sd 0.191 %, 0.194 % predicted), and 200 runs
  with the library's Philox generator +0.038 ± 0.014 (+0.025 planned): a bad draw, not a bias. All runs are in the tables.

### Rates

| Case | α | β | γ | kurtosis of Δ_l | at l = 12 | β of 1{V > 0} |
|---|---|---|---|---|---|---|
| a | 1.00 | 1.49 | 1.00 | 2^(0.48 l) | 598 | 0.49 |
| b, c | 0.92 | 1.42 | 0.99 | 2^(0.41 l) | 246 | 0.40 |

(fits on l = 4 to 12.) They are the paper's 3/2 and 1/2, not quite reached in b and c. The bias with 2^l inner
paths is 104 % × 2^-l of the CVA in a, 81 % in c, **2 150 %** in b.

### Cost of one CVA

RMS error in % of the CVA; planned from the measured level table (whose cost is not counted), then run. Plain nested: one level, best inner count.

| Target | a: MLMC steps (measured rms, CPU) | plain nested | c: MLMC | plain nested | b: MLMC | plain nested |
|---|---|---|---|---|---|---|
| 1 % | 2.2e6 (1.01 %, 0.05 s) | 1.8e7 | 2.1e6 (1.01 %, 0.10 s) | 3.5e7 | 2.1e8 (1.5 % on 7 runs, 9.9 s) | 2.0e9 |
| 0.2 % | 6.4e7 (0.18 % on 69 runs, 1.4 s) | 2.0e9 | 5.9e7 (0.17 %, 2.9 s) | 3.9e9 | 6.0e9, planned only | > 4096 inner paths |
| 0.05 % | 1.1e9 (0.051 % on 12 runs, 24 s) | 1.3e11 | 1.0e9 (0.045 % on 4 runs, 49 s) | 2.2e11 | 1.0e11, planned only | > 4096 inner paths |

The regression, 60 replications of pilot and main run (30 at 200 000 paths, 16 at 10⁶, 8 with 800 000 pilot paths). Bias ± its standard error; rms includes the bias:

| Main / pilot paths | Steps | a: bias, rms, CPU | c, state first | c, worst first | b, state first | b, worst first |
|---|---|---|---|---|---|---|
| 20 000 / 80 000 | 2.0e6 (a), 6.7e5 | −0.39 ± 0.14, 1.18 %, 0.27 s | +1.17 ± 0.14, 1.60 % | +0.36 ± 0.14, 1.15 % | **+25.8 ± 0.6**, 26 % | +4.2 ± 0.6, 6.1 % |
| 200 000 / 200 000 | 8.0e6, 2.7e6 | −0.20 ± 0.10, 0.60 %, 0.88 s | +0.78 ± 0.09, 0.92 % | – | +23.6 ± 0.5, 24 % | – |
| 10⁶ / 200 000 (today's cap) | 2.4e7, 8.0e6 | −0.45 ± 0.09, 0.57 %, 1.3 s | +0.91 ± 0.12, 1.02 % | +0.07 ± 0.12, 0.47 % | +21.5 ± 0.6, 22 % | −0.8 ± 0.7, 2.8 % |
| 10⁶ / 800 000 (above the cap) | 3.6e7, 1.2e7 | −0.32 ± 0.08, 0.39 %, 4.3 s | +0.83 ± 0.07, 0.85 % | −0.02 ± 0.07, 0.19 % | +21.5 ± 0.3, 22 % | −0.9 ± 0.3, 1.3 % |

- **The regression's floor.** In a, with infinitely many main paths (quadrature given the fit), today's cap leaves
  a bias of −0.46 ± 0.06 % and 0.40 % of pilot noise, 0.6 % together. With no noise at all, the basis is
  0.37 % off; 8 buckets give 0.10 %, 16 give 0.02 %. In c the floor is 0.8 % with the state first.
- **At 1 %** both methods cost about the same steps in a and c, and MLMC less CPU (no fit). **Below about 0.6 % (a)
  and 0.9 % (c) the default regression never arrives**, and MLMC does.
- **But a better regression does too**: in c, worst first with 800 000 pilot paths has an rms of 0.19 % for
  1.2e7 steps, five times fewer than MLMC's 0.2 % (3.8 s of CPU against 2.9 s).
- In b the state-first basis is wrong by a fifth at any size: V⁺ is small, and four quadratics in asset 1
  spill over zero. That error is invisible in the run's own standard error.
- **Using the regression only for its sign**, E[1{V̂>0} X], with the main path's own flows, costs nothing more.
  Its bias is second order in V̂'s error and always negative: in a −0.014 % at today's cap, against −0.46 %. In
  c (state first) it gives −0.25 ± 0.06 % against +0.91 % at 10⁶ paths. It is noisier (1.6 % against 1.1 % of noise at
  20 000 paths in a) and does not save b (−6 %, state first). It is a lower bound of the CVA.

### Certifying a regression

E[V̂⁺ − V⁺] by the same corrections, with the level-0 term paired with V̂⁺ on the same outer path; the
corrections do not involve V̂. For ±0.5 % at 95 %, an rms of 0.25 %. One fit on 80 000 pilot paths; "true bias" by quadrature (a) or 10⁷
main paths (b, c):

| Regression | True bias | Estimated (mean of runs) | sd of one run | Steps, CPU | Unpaired |
|---|---|---|---|---|---|
| a | −0.317 % | −0.379 ± 0.023 % | 0.23 % | 8.5e6, 0.18 s | 4.0e7 |
| c, state first | +1.59 ± 0.06 % | +1.49 ± 0.03 % | 0.22 % | 1.0e7, 0.49 s | 3.7e7 |
| c, worst first | +0.68 ± 0.06 % | +0.45 ± 0.03 % | 0.25 % | 8.4e6, 0.40 s | 3.7e7 |
| b, worst first | +5.68 ± 0.10 % | +5.80 ± 0.14 % | 0.28 % | 2.1e9, 97 s | 3.8e9 |
| b, state first | +30.3 ± 0.1 % | not run | – | 3.1e9, planned | 3.8e9 |

The plan leaves a bias of −0.05 % in the estimate, on purpose; c worst first is still 2.5 standard errors low, its run at 0.1 % (+0.565 ± 0.034 %) 1.3.
Against the 2.0e6 (a) and 6.7e5 (c) steps of the 20 000-path run it checks, the certificate costs 4 and 13–15
times as much: a check to run on a new product or basis, not on every request. Coarser targets are cheap: ±2 % (rms 1 %) takes
4e5 steps in a and 5e5 in c, 1.7e8 in b (planned).

### Lead 6: the randomised level

β > γ, so p_l ∝ 2^(-(β+γ)l/2) = 2^(-1.25 l) has a finite variance (Σ 2^((1.25-1.5)l)) and a finite expected cost
(Σ 2^((1-1.25)l)); both series converge slowly. With E|Δ_l|^r ~ 2^(-(r+1)l/2), the moments of Δ_l/p_l are finite only for r < 7/3 (our derivation): the variance exists, **its
estimate has infinite variance**. Work × variance, %² × steps, levels above 12 extrapolated at the theoretical rates:

| | a | c | b |
|---|---|---|---|
| MLMC, without its bias term | 3.28e6 | 2.90e6 | 3.01e8 |
| Single term, p_l ∝ 2^(-1.25 l) | ×1.47 | ×1.52 | ×1.36 |
| Single term, p_l ∝ √(E Δ_l² / C_l) | ×1.07 | ×1.05 | ×1.02 |

The first row counts every level to infinity, as the unbiased estimator does. A real MLMC run stops at a bias it can afford:
its cost × ε² is 2.56e6 in a and 2.37e6 in c at 0.2 %, 2.08e8 in b at 1 %, so the best single term costs 1.37, 1.28 and 1.47 times as much, and p_l ∝ 2^(-1.25 l)
1.9 to 2.0 times.
Run without a cap on the level, both forms show no significant bias (a, three seeds pooled: −0.047 ± 0.034 % on 36 runs and −0.052 ±
0.024 % on 51, for a target of 0.2 %), the deepest draw had 2²⁵ inner paths, and one draw's sample kurtosis goes from 10³ to 10⁵. So the randomised form
matches MLMC at best and gives a less reliable error bar. Its use is elsewhere: an unbiased inner sampler when X itself needs a time discretisation.
Haji-Ali & Spence (§3.1) ask β₂ > 1 for it, which Euler's β = 1 does not give. Our inner paths are exact, so it was not measured.

### All metrics at once

The regression's one run gives EE, ENE and PFE at every date, CVA, DVA and the greeks. Nested MLMC would need, date by date, 1.8e7 steps (a),
8.9e6 (c) or 5.9e8 (b) for the EE profile at 1 % of its peak, against 2.0e6 and 6.7e5 for a default regression run,
whose own EE error was not measured here (0.7 to 0.9 % of the peak in §14.6). A PFE and a pathwise CVA delta hold 1{V > 0} or another
indicator instead of the positive part: β falls to 0.5 (0.49 and 0.40 measured on 1{V > 0}) below γ = 1, the cost becomes ε^-2.5 by the complexity theorem, and the randomised form has infinite variance. Neither was run.

### Limits, and what would change the verdict

- Exact inner transitions, one netting set per case, constant hazard, no collateral, no wrong-way risk. No variance reduction on
  the inner paths, nor V̂ as an inner control variate: it could lower MLMC's constant. No GPU figure.
- The optimal level counts come from a table (36 to 80 s of CPU here, far more than a run needs); an adaptive run would estimate them from a small pilot.
- b was run at 1 % only, on 4 to 7 runs.
- It would become a production candidate for a single CVA on a product whose regressors nobody can name, or if a regulator asked for an error below the basis's.
- Cheaper first steps, suggested by these numbers: 16 buckets and a higher pilot cap, the script's own variables ahead of the state, and the sign-only estimate beside today's as a warning light.

### Run

```
qm_nested_mlmc_cva a|b|c levels|run|reg|floor|cert|ref [scale] [seed]     # scale 1; `b ref 2`; `b cert 0.5`, `c cert 0.5`
```
Raw output: `benchmarks/results/2026-12-28-374-nested-cva.txt`.

## 4. Lead 3: FP32 paths corrected by an FP64 level

**What.** E[P₆₄] = E[P₃₂] + E[P₆₄ − P₃₂], both payoffs of the second term on the same draws. The first term takes the paths, the second a few. §8.7 measured this for Φ⁻¹ alone; here the whole path is in FP32: draw, local-vol lookup, `exp`, payoff.

**Sources, read on arxiv.org.**
- Giles & Sheridan-Methven, arXiv:2102.08164, §3.2: the two-level identity and its nested version, with cost C_AMLMC ∝ (Σ_l √(C̃_l V_l) + √((C_l + C̃_l) Ṽ_l))². They treat approximate normals; reduced arithmetic is future work there (§6).
- Haas & Giles, arXiv:2502.07123, eq. 9 to 12: the same estimator and cost for low-precision paths on FPGAs. Their 5 to 7× is an FPGA cost model, not a GPU's.
- Giles & Sheridan-Methven, arXiv:2012.09739 (v1), Lemma 2.6: E|X̂_N − X_N|² ≤ C N ϱ² for N Euler steps and unit roundoff ϱ. Their "factor 7" in single precision counts Φ⁻¹ cycles only and neglects the rest of the path (§3, Table 1).

**Gain.** With r = c₃₂/c₆₄ and ρ = V₁/V₀, plain FP64 cost over optimal two-level cost is 1 / (√r + √(ρ(1 + r)))². It is at most 1/r, so **a 1.5× gain needs r ≤ 0.667 even with a free correction**.

### Set-up

`benchmarks/fp32_levels_study.cpp`. One path template, `double` or `float`: log-Euler local vol with the C¹ lookup on §26's skewed 5 × 3 surface, and full-truncation Euler Heston (2κθ/ξ² = 0.19, near SPY's fits). S₀ = K = 100, one year. Products: call; digital paying 100; up-and-out call B = 130 on daily closes; digital conditioned on its last step. Draws are 32-bit words, as Sobol's. The tables use the variant with everything in FP32, Φ⁻¹ and bridge included; casting an FP64 normal instead changes no conclusion.

A digital or barrier *flips* when the two precisions fall on two sides of the threshold. That is too rare to count, so the flips' second moment comes from the paths ending within 1 of the threshold, weighted by their FP64 − FP32 gap ("window").

**Checks.**
- The FP64 instance equals `path_steps.hpp` bit for bit (20,000 paths × 252 steps, both models).
- Flat 20 % surface against Black-Scholes, 33.5 M paths: call +0.17 and digital +1.18 standard errors, in both precisions.
- FP32 plus correction against plain FP64, all on unrelated draws, 4.2 M paths: +0.44, +0.02, −1.13, +0.33 standard errors.
- The window against counted flips, 10⁸ paths of 12 steps: 15.7 and 15.6 expected, 16 (digital) and 20 (barrier) counted.
- An earlier 4 M-path version of the Black-Scholes check was 3.3 standard errors off. The generator passed on 12 other seeds and the check was enlarged to 16 seeds; it was noise.

### (a) The correction's variance

V₁ = E[(P₆₄ − P₃₂)²], i.i.d. paths; in brackets V₁/V₀.

| Model, steps | Call | Digital | Up-and-out | Digital, last step |
|---|---|---|---|---|
| Local vol, 12 | 1.0e-10 (6e-13) | 1.4e-3 (7e-7) | 9.7e-5 (1.4e-6) | 9.9e-10 (6e-13) |
| 63 | 4.8e-10 (3e-12) | 3.2e-3 (1.5e-6) | 2.0e-4 (3e-6) | 1.1e-8 (6e-12) |
| 252 | 1.9e-9 (1.2e-11) | 6.4e-3 (3e-6) | 3.8e-4 (6e-6) | 9.0e-8 (4e-11) |
| 1008 | 7.4e-9 (5e-11) | 1.3e-2 (6e-6) | 7.4e-4 (1.2e-5) | 7.3e-7 (4e-10) |
| Heston, 12 | 2.0e-9 (2e-11) | 2.4e-3 (1.2e-6) | 5.4e-5 (1e-6) | 2.3e-5 (1.3e-8) |
| 63 | 5.2e-5 (7e-7) | 2.8e-2 (1.4e-5) | 3.8e-4 (7e-6) | 5.6e-3 (3e-6) |
| 252 | 8.7e-3 (1.2e-4) | 1.5 (7.6e-4) | 2.1e-2 (4e-4) | 0.82 (4e-4) |
| 1008 | 6.4e-2 (8.5e-4) | 11.6 (5.9e-3) | 0.17 (3.3e-3) | 7.8 (4.1e-3) |

- **Local vol.** The call's V₁ grows like N, as Lemma 2.6 says; the flip probability like √N (1.6e-7 at 12 steps, 1.4e-6 at 1008).
- **The mean** of the smooth local-vol corrections is at most 1.2e-5 in absolute value, on prices of 11 and 59. The FP32 bias is far below any error we ask for; the correction level proves it, it does not repair anything visible.
- **Kurtosis** is 5 for the call and 6e6 for the digital at 12 steps. A pilot sees no flip and estimates a zero error, so an implementation needs the window estimate.
- **Heston.** At 252 steps the call's ratio is seven orders above local vol's. √v near its floor amplifies rounding: at ξ = 0.3 (2κθ/ξ² = 1.33) it falls back to 1.8e-11. This is the Euler step; Andersen's QE, used by our price runs (§20), was not measured.

### (b) Against RQMC, and the threshold on r

32 shifted Sobol replicates. V₀ is N Var[replicate mean] (±25 %); V₁ is the larger of the RQMC estimate and the table above's, since a flip does not become smoother under Sobol. Ranges are over N = 2¹⁰ to 2¹⁴ (2¹² at 1008 steps).

| Model, steps | Product | V₀ MC / RQMC | V₁/V₀ (RQMC) | Gain at r = 0.5 | **r for 1.5×** |
|---|---|---|---|---|---|
| Local vol, 252 | Call | 446 to 4027 | ≤ 7e-8 | 2.00 | **0.666** |
| | Digital | 38 to 51 | 1.2 to 1.5e-4 | 1.92 | **0.641** |
| | Up-and-out | 11 to 15 | 0.7 to 0.9e-4 | 1.94 | **0.647** |
| | Digital, last step | 157 to 250 | ≤ 1.4e-8 | 2.00 | **0.666** |
| Local vol, 1008 | Call | 450 to 1218 | ≤ 8e-8 | 2.00 | 0.666 |
| | Digital | 46 to 54 | ≤ 3.3e-4 | 1.88 | 0.630 |
| | Up-and-out | 10 to 19 | ≤ 1.0e-3 (one sampled flip) | 1.80 | 0.603 |
| Heston, 252 | Call / digital / up-and-out | 2 to 9 | 0.9 to 3.7e-3 | 1.79 / 1.64 / 1.72 | **0.599 / 0.548 / 0.576** |
| Heston, 1008 | Call / digital / up-and-out | 2 to 9 | 0.9 to 3.6e-2 | 1.43 / 1.13 / 1.37 | 0.475 / 0.354 / 0.453 |

**RQMC does not kill the lead under local vol**: it costs the hard payoffs 0.02 to 0.06 of threshold. It does hurt Heston on fine Euler grids. All gains at r = 1 … 0.25 are in the raw output.

### (c) With time-step multilevel (local vol)

Three layouts: a correction on every level; one global correction P₆₄ − P₃₂ on the finest; or a **switch**, where the top level takes P₆₄,L − P₃₂,L₋₁ and the levels below run in FP32, so no level is added. Sobol levels, 12 to 768 steps (up-and-out: 252 to 2016):

| r for 1.5× | Per level | Global | Switch |
|---|---|---|---|
| Call | 0.666 | 0.666 | 0.620 |
| Digital | 0.616 | 0.643 | 0.619 |
| Digital, last step | 0.666 | 0.667 | 0.567 |
| Up-and-out | 0.581 | 0.638 | 0.582 |
| **Every level at its minimum size** (7 levels) | **none** (gain 0.50 at r = 0.5) | **0.247** (0.99) | **0.497** (1.50) |

- One global correction beats one per level. The switch leaves the top level's variance unchanged (to about 1e-4 relative).
- **The last row matters most here.** Our GPU levels start at 32 × 1024 points (§10.1), so a correction level costs that whatever its variance. For a single-level run, a correction of 5 % of the paths lowers the threshold to 0.587, 10 % to 0.515, 20 % to 0.389.
- Only the per-level layout is exactly unbiased. The other two assume that P₃₂ on a grid has the same law as fine and as coarse path; its FP32 normals are built differently in the two roles. The defect was not measured; the FP32 biases of (a) suggest about 1e-5.

### (d) CPU time ratio, (e) sums

Thread CPU time, one core, AVX2. **CPU only: this says nothing of a V100.**

| | FP64, ns | FP32, ns | r |
|---|---|---|---|
| Φ⁻¹, scalar | 7.93 | 4.93 | 0.62 |
| Local-vol step, scalar | 33.75 | 32.60 | 0.97 |
| Local-vol step, 128 lanes, auto-vectorised | 4.92 | 2.94 | 0.60 |
| Heston step, scalar | 9.60 | 8.10 | 0.84 |

- **Sums across paths must stay in FP64.** Added in FP32, the digital's sum is off by 0.75 % at 2²¹ paths and 11 % at 2²⁴, the call's by 0.6 % at 2²⁴; a hit count stops at 2²⁴. Cast each payoff and add in FP64: one addition a path.
- **Φ⁻¹ in FP32 must read its tail from the word.** The 128 largest words give u = 1 as a float, hence an infinite normal, 3.0e-8 of the draws.

### (f) The ratio on the V100

`gpu_fp32_ratio.cu` on one V100 (2026-12-28, the card idle, clock not fixed: 1,245 MHz before the first run, 1,380 after; one run per variant, best of 9 launches each, so the spread between runs is not known). 2²⁰ paths, ns a path-step:

| Steps | FP64 | FP32 | **r** | r without `--fmad=false` |
|---|---|---|---|---|
| 12 | 0.0624 | 0.0364 | **0.583** | 0.590 |
| 63 | 0.0624 | 0.0396 | **0.635** | 0.643 |
| 252 | 0.0570 | 0.0361 | **0.634** | 0.648 |
| 1008 | 0.0599 | 0.0359 | **0.600** | 0.649 |

FP32 is not twice as fast: part of a path-step is integer work (Philox) and branches, the same in both. The FP32 mean is within 7e-5 of FP64's on the call up to 252 steps, and 5.8e-4 off (5e-5 of the price) at 1008, more than on the CPU; the cause was not looked for.

### Verdict

**Not adopted.** The variance does not stand in the way under local vol; the cost ratio does. The rule below was written before the measurement:

| r on the V100 | Decision |
|---|---|
| above 0.67 | closed: 1.5× is impossible |
| **0.50 to 0.67 (measured: 0.58 to 0.65)** | **pays 1.5× only on runs large enough for the correction to be about 1 to 10 % of the paths; not worth a second precision in the kernels** |
| below 0.50 | worth a prototype under local vol, with the switch layout: 1.5× even at the minimum level sizes |

Heston on daily Euler steps would need r ≤ 0.55 (digital); at 1008 steps, 0.35.

What would change it: a card whose FP64 runs far below half its FP32 rate, or levels allowed to be smaller than 32 × 1024 points.

**Limits.** One surface, S₀ = K, one Heston set; prices only, no greeks. r is taken as the same for all products and step counts. These are gains in kernel time, not request time: §10.1's 120 % call spent about 0.15 s of its 0.32 s in launches, so halving them would have given 1.3× (arithmetic on that table).

**Run** (`qm_fp32_levels_study`; raw output `benchmarks/results/2026-12-28-374-fp32.txt`):

```
g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off -fno-trapping-math -Iinclude \
    benchmarks/fp32_levels_study.cpp src/utils/data/sobol_directions.cpp -o fp32_levels_study
./fp32_levels_study check | time | floor | sum
./fp32_levels_study mc lv 252 1000000 ; mc heston 252 2000000 ; rqmc lv 252 14 ; levels rqmc 131072
```

On the card:

```
nvcc -ccbin g++-13 --gpu-architecture sm_70 -std=c++20 -O3 --fmad=false benchmarks/gpu_fp32_ratio.cu -o gpu_fp32_ratio
CUDA_VISIBLE_DEVICES=0 ./gpu_fp32_ratio 20
```

## 5. Lead 7, first half: Chebyshev interpolation along an exposure profile

**Status: studied. Chebyshev interpolation of a pricer: not adopted. One result to adopt from it, on the Hull-White Bermudan: replace the regression by a backward recursion on nodes** (the "dynamic" variant of the same authors, which a cubic spline does as well as Chebyshev polynomials). Nothing in the production code changed; the prototype is `benchmarks/chebyshev_exposure_study.cpp`, raw output in `benchmarks/results/2026-12-28-374-chebyshev.txt`.

**The lead.** A pricer called again and again with other parameters is called once at the n Chebyshev points cos(πk/N), N = n − 1, of the parameter's range, and read off the polynomial afterwards. Checked in the papers:
- Gaß, Glau, Mahlstedt & Mair (arXiv 1505.04648), Theorem 2.2 and Corollary 2.3: if the price is analytic in the parameters, the sup error is at most C ρ^−N, ρ > 1 given by the Bernstein ellipse the price extends to. Remark 5.1: an error ε at the nodes adds at most 2^D ε ∏(N_i + 1).
- Glau, Mahlstedt & Pötz (arXiv 1806.05579), Algorithm 1: the *dynamic* method applies it to a backward induction, V(t_u, x_k) = f(g, E[V(t_{u+1}, X) | x_k]) at the nodes. Proposition 3.1 sharpens the noise bound to ε Λ_N, Λ_N ≤ (2/π) log(N + 1) + 1 in one dimension (the Lebesgue constant).
- Glau, Pachon & Pötz (arXiv 1912.01280) apply that to exposures, a Hull-White Bermudan swaption included (§4.5); §3.5 gives the domain (4 to 5 standard deviations) and its splitting at a kink.

**What an exposure profile revalues today** (WP 23 §13.4, §14.6, §14.8, §14.16). Swaps, European swaptions, FX forwards, currency swaps and European equity options: closed forms on every path. Bermudan swaptions and rates scripts: regression on a pilot (4 buckets, degree 2, four pilot paths per main path). American, barrier and other equity options: refused in a netting set. **No PDE, lattice or Fourier pricer is called per path anywhere**, so there is no repeated call to replace today; the cases below are what the engine would do if it took such products, plus the Bermudan it has.

**Set-up.** 20,000 paths. Every method is compared with a reference on the same states, so the errors carry no noise of the main simulation; the regressions are the rms over 8 independent pilots (4 separate runs under Heston), hence known to about ±25 %. Errors are in % of the option's value today; EE is discounted, PFE at 97.5 %, both the largest gap over the dates; CVA in % of itself (hazard 2 %, LGD 60 %). CPU time is one thread's, on a shared machine: ratios count.

**Checks.** Local vol: the reference (one 3,200-cell sweep) equals dedicated 3,200-cell library solves within 1.6e-4 %, 800-cell ones within 1.6e-3 %. Hull-White: the reference (recursion on 801 graded nodes) gives 4.936680 today for the library's lattice's 4.936681, equals the lattice called at 352 simulated states within 3.7e-5 %, and the closed form of a one-date Bermudan at 2,800 states within 3.4e-7 %. Heston: the reference is direct COS revaluation of all 220,000 states; a second COS writing agrees within 1.4e-8 %.

### 1. The decay on one date

Largest error over the states, interpolation alone (node values from a 3,200-cell solve):

| Value as a function of ln S (local vol) | n = 8 | 16 | 24 | 32 | 64 |
|---|---|---|---|---|---|
| European put, 6 months left | 2.0 | 1.1e-2 | 1.0e-5 | 3.8e-6 | 2.8e-6 |
| Bermudan continuation, 6 months left | 2.3 | 4.8e-2 | 4.8e-3 | 1.4e-4 | 2.9e-6 |
| American put, 6 months left | 2.2 | 0.39 | 8.3e-2 | 9.8e-2 | 2.3e-2 |
| same, cut at the exercise boundary | 0.21 | 4.7e-5 | 8.3e-6 | 8.3e-6 | 8.3e-6 |
| up-and-out call, range across the barrier | 47 | 33 | 12 | 15 | 4.2 |
| same, range ending at the barrier | 5.9 | 1.6e-3 | 1.9e-5 | 1.4e-5 | 1.0e-6 |
| European put, 1 week left | 47 | 18 | 7.5 | 2.7 | 0.17 |
| same, cut at the strike (n in all) | 11 | 3.1 | 0.47 | 0.17 | 8.2e-4 |
| European put, 1 day left | 46 | 17 | 19 | 7.5 | 1.4 |
| same, cut at the strike (n in all) | 6.2 | 3.4 | 1.4 | 0.40 | 7.1e-3 |

- Smooth values decay geometrically, as the theorem says: the European gains a factor 1.9 a node from n = 8 to 16 and 2.4 from 16 to 24, down to the reference's own floor (a few 1e-6 %).
- The American value's second derivative jumps at the boundary: the decay falls to about n^−2 (÷17 from 16 to 64). Cutting there restores the geometric rate, but the boundary must be known first.
- A barrier inside the range ruins it; a range that ends at the barrier repairs it.
- Near maturity the value is still analytic, but its bend is σ√τ wide in a range set by the whole past: the rate collapses. Cutting at the strike divides the error by 4 to 7 at n = 8 and by 200 at n = 64, but 3 % remains at n = 16.
- **Range.** At 16 nodes, a range of ± 3 standard deviations leaves 75 of 20,000 states outside, where the polynomial is wrong by 720 % and a straight-line continuation by 31 %. At ± 5 nobody is outside (max 5e-2 %), at ± 8 the same 16 nodes give 1.9 %. The study uses the range of the simulated states, which removes extrapolation at the price of knowing the paths first.

### 2. A Bermudan put under local vol: the interpolant against one PDE solve

One year, monthly exercise, 11 exposure dates. Interpolants are built from dedicated 800-cell library solves; the PDE's own grid is read by a cubic spline.

| Method | PDE solves | Build (s) | V rms | EE | PFE | CVA | Delta, rms |
|---|---|---|---|---|---|---|---|
| Chebyshev, n = 8 a date | 88 | 1.47 | 6.1 | 19 | 82 | 3.3 | 4.7e-2 |
| Chebyshev, n = 16 | 176 | 2.94 | 0.57 | 2.1 | 12 | 0.46 | 8.8e-3 |
| Chebyshev, n = 32 | 352 | 5.88 | 1.6e-2 | 1.5e-2 | 0.21 | 4.6e-3 | 5.2e-4 |
| one solve a date, 800 cells | 11 | 0.185 | 7.5e-4 | 1.5e-2 | 5.2e-2 | 2.7e-3 | 1.5e-5 |
| **one backward sweep in all, 800 cells** | **1** | **0.016** | **1.6e-3** | **1.6e-2** | **5.2e-2** | **2.7e-3** | **1.1e-5** |
| one backward sweep, 100 cells | 1 | 0.0011 | 2.4e-2 | 8.4e-2 | 0.59 | 4.0e-3 | 1.8e-4 |
| regression, 80,000 pilot paths | 0 | 1.30 | 1.2 | 6.2 | 30 | 1.4 | 5.2e-2 |
| regression, 200,000 pilot paths | 0 | 3.27 | 0.84 | 4.6 | 21 | 0.53 | 3.6e-2 |

- Direct revaluation: 16.7 ms a call, 3,673 s for the 220,000 states (extrapolated from 264 calls). The interpolant breaks even at n paths, so against *direct revaluation* it wins at once (÷620 at n = 32).
- **Against the PDE itself it never does.** One solve gives V at every S, and one sweep at every date too: 352 solves against 1, 5.88 s against 0.016 s, for a larger V error (1.6e-2 against 1.6e-3 %). This does not depend on the number of paths or on n. Reading costs the same (46 to 48 ns an evaluation). Coarser solves at the nodes would make the interpolant cheaper, not change the count.
- The regression's 1.30 s is mostly its pilot's 20 M path-steps (1.16 s). The sweep replaces it at 1/80 of the cost and about 1/400 of the EE error. Where the EE and PFE errors exceed the V error, the likely cause is a path exercised on another date (counted in §4, not here).

### 3. A European put under Heston, state (S, v), by COS: where an interpolant does win

Feller ratio 0.5, 11 monthly dates. One library call prices all the S nodes of one variance (a strip of strikes). "Split" cuts S where the forward is the strike.

| Method | Calls | Total CPU, evaluation included (s) | V max | V rms | EE | PFE | CVA |
|---|---|---|---|---|---|---|---|
| direct, every state | 220,000 | 25.6 | – | – | – | – | – |
| Chebyshev 16 × 10 | 110 | 0.069 | 29 | 3.8 | 1.7 | 1.4 | 0.39 |
| Chebyshev 32 × 16 | 176 | 0.247 | 10 | 1.2 | 0.27 | 0.33 | 9.8e-3 |
| **Chebyshev, split, 2 × 8 × 10** | 220 | **0.056** | 9.3 | 1.4 | 0.12 | 3.6 | 2.5e-2 |
| **Chebyshev, split, 2 × 16 × 16** | 352 | **0.163** | 1.8 | 0.13 | 5.9e-3 | 0.21 | 4.1e-4 |
| one 2D PDE a date, 100 × 50 × 50 | 11 | 0.141 | 7.0 | 7.6e-2 | 5.4e-2 | 4.0e-2 | 2.2e-2 |
| one 2D PDE a date, 200 × 100 × 100 | 11 | 1.07 | 3.5 | 3.5e-2 | 1.5e-2 | 1.2e-2 | 5.5e-3 |
| regression on (ln S, v), 80,000 pilot paths (4 runs) | 0 | 0.83 to 0.84 | 230 to 290 | 3.8 to 4.2 | 0.5 to 1.3 | 4.6 to 7.7 | 0.28 to 0.99 |

A semi-analytic pricer returns one variance at a time, so nothing gives the surface for free: the interpolant is ÷157 to ÷460 against direct revaluation. It needs the cut at the strike. The 2D PDE is close behind at equal cost (better V rms and PFE, worse EE and CVA), and it also takes early exercise and barriers, which COS does not here.

### 4. The Hull-White Bermudan swaption, in the library's own exposure engine

Ten-year payer, exercise at years 1 to 9, the engine's 97 dates, the day before each exercise among them (#886). Each method is a `FutureValue` in `HullWhiteExposureEngine`, on the engine's own paths. "Other exercise date" counts the paths the method exercises on another date than the reference; V errors are on the other paths. All errors but the first column in % of the value today, CVA in % of itself.

| Method | Other exercise date (% of paths) | V rms | EE | PFE | CVA | Build (s) | Whole simulation (s) |
|---|---|---|---|---|---|---|---|
| **today: regression, 80,000 pilot paths** | 1.55 | 0.80 | 0.55 | 5.5 | 0.16 | **1.27** | **1.41** |
| regression, 200,000 pilot paths | 1.14 | 0.62 | 0.34 | 5.8 | 0.11 | 3.63 | 3.76 |
| Chebyshev from 16 lattice calls a date | 0.97 | 0.98 | 0.95 | 2.9 | 0.15 | 20.2 | 20.4 |
| Chebyshev from 32 lattice calls a date | 0 | 0.25 | 0.18 | 0.35 | 6.3e-3 | 40.3 | 40.6 |
| dynamic Chebyshev, n = 32 | 1.03 | 0.39 | 0.24 | 0.67 | 0.14 | 0.030 | 0.296 |
| dynamic Chebyshev, cut at the next boundary, 2 × 8 | 0.20 | 0.13 | 0.12 | 0.17 | 9.2e-2 | 0.019 | 0.256 |
| dynamic Chebyshev, cut, 2 × 16 | 0.010 | 1.4e-2 | 6.4e-3 | 1.8e-2 | 2.4e-4 | 0.037 | 0.283 |
| same recursion, cubic spline, 32 even nodes | 0.41 | 0.18 | 0.22 | 0.17 | 0.16 | 0.027 | 0.276 |
| **same recursion, cubic spline, 32 graded nodes** | **0** | **1.9e-2** | **1.9e-2** | **1.4e-2** | **1.2e-2** | **0.044** | **0.300** |
| same recursion, cubic spline, 128 graded nodes | 0 | 7.5e-5 | 7.5e-5 | 6.1e-5 | 4.8e-5 | 0.176 | 0.452 |

- **Interpolating the lattice pricer loses**: 14 ms a call, 88 dates; 20 s for the regression's accuracy. The lattice, like the PDE, already holds the whole x axis and throws it away.
- **The recursion wins**: no pilot, no noise. The state's transition is an exact Gaussian, so each node costs a 32-point Gauss-Legendre integral a piece: about 140,000 evaluations in all at 32 graded nodes. Against today: build ÷29, whole simulation ÷4.7, EE error ÷29.
- **The day before an exercise needs care.** The continuation there bends within one day's move. The study was first run on the engine's grid before #886, 60 dates without those days; on today's grid the same recursion was wrong by up to 0.3 % of the value, its 801-node reference included, because the integral of the date before stepped over the bend. Two changes repair it: the integral is cut at the exercise boundary carried back to each date, and the nodes are graded around it, x = c + w sinh(u), w the state's standard deviation until the exercise. The reference is then back within 3.7e-5 % of the lattice.
- **Chebyshev is not what wins.** Cut at the boundary, it does about as well as the graded spline.
- In proportion: the Monte-Carlo error of EE at 20,000 paths is up to 0.74 % of the value, so today's 0.55 % is of that size, not a wrong profile. The gains are the time, the PFE (5.5 %) and the 1.5 % of paths exercised on the wrong date.
- Range at n = 32 (Chebyshev, no cut): 3 to 5 standard deviations give an EE error of 0.14 to 0.24 %; 2 gives 0.54 %, 8 gives 0.87 %.

### 5. A pricer with Monte-Carlo noise

Black-Scholes put, 65,536 inner paths in all, noise in % of the value at the median state:

| Nodes | Λ | Node noise, rms | Interpolant's noise, rms | Largest sup / largest node error seen | Interpolation bias, rms |
|---|---|---|---|---|---|
| 8 | 2.20 | 1.42 | 1.57 | 1.49 | 2.99 |
| 16 | 2.69 | 2.02 | 2.16 | 1.71 | 6.5e-3 |
| 32 | 3.15 | 2.89 | 3.14 | 1.61 | below 1e-4 |

The noise passes through almost unchanged in rms (× 1.07 to 1.11) and stays under the bound Λ. Common draws at all the nodes lower the sup (3.4 against 5.7 % at 16 nodes), not the rms. The regression with the same 65,536 paths makes 2.21 %: **no gain over what we do**, and more nodes only divide the same budget.

### Verdict

| Product or grid | Worth an interpolant built from pricer calls? |
|---|---|
| swaps, European swaptions, FX, European equity options (engine today) | no: closed forms per path |
| Bermudan swaption (engine today) | no; the backward recursion on nodes, yes |
| American, Bermudan, barrier options, one factor (refused today) | no: one backward PDE sweep, read off by a spline |
| European options under Heston in an exposure (not in the engine) | yes, 2 × 8 × 10 to 2 × 16 × 16 nodes a date, if the engine ever simulates (S, v) |
| scripts with a path-dependent state | no: priced by Monte Carlo, the regression stays |
| the Portfolio page's stress tests | no: 9 scenarios (`SCENARIOS`, `api/app/portfolio_risk.py`), fewer than the nodes |
| its historical VaR | no: each day has its own curve, smile and maturity, not two or three parameters |
| the product risk profile | no: a handful of bumps, by Monte Carlo on common draws |

**Issue #946.** In `HullWhiteBermudanValue`, compute the continuation by the backward recursion on nodes (cubic spline, 32 graded nodes over ± 5 standard deviations) instead of `fit()` on a pilot. The regression stays for scripts, and as the test's second opinion.

**What would change it.** Heston or SLV states in the exposure engine (then §3), or an intraday risk grid asking hundreds of (spot, vol) points of one semi-analytic price.

**Limits.** One product per case, one market, long positions, one strike. The Heston paths are daily full-truncation Euler (every method is compared on the same states). The recursion was not tried under the historical measure (its range must then cover those scenarios), with two factors (an American equity option under stochastic rates needs a 2D recursion), nor on the GPU, whose kernel evaluates the regression's bucketed polynomials today. The verdicts on the last three rows of the table come from reading the code, not from a run.

**Run** (one thread; about 5 s, 80 s, 70 s, 7 min and 3 s of CPU):

```
g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off -Iinclude -I/usr/include/eigen3 \
    benchmarks/chebyshev_exposure_study.cpp build/libquantModeling.a -lpthread -o chebyshev_exposure_study
./chebyshev_exposure_study slices     # then: lv, heston, hw (or hwfast), noise; no argument runs all
```

## 6. Lead 7, second half: Markovian approximations of rough Bergomi

**Status: studied. Not adopted on the CPU; it is the form to use if rough Bergomi goes to the GPU.** Four exponential factors reproduce the library's smile to within 1 bp of vol from one week to one year (strikes from −2 to +1 sd), *provided the kernel stays exact over the latest step*. The study itself changed nothing in production; #949 then ported the form with six factors, on the CPU too since one simulation model serves both (h). Prototype: `benchmarks/markovian_rough_bergomi.cpp`.

**What it is.** Rough Bergomi's variance is V_t = ξ0 exp(η I_t − ½η² Var I_t), I_t = √(2H) ∫₀ᵗ K(t−s) dW_s, K(t) = t^(H−½). It is not Markovian: the hybrid scheme (Bennedsen, Lunde & Pakkanen, κ = 1) sums the whole past at each step. Replacing K by Σ wᵢ e^(−xᵢt) turns I into N Ornstein-Uhlenbeck factors, stepped exactly, at a cost linear in the steps.

**Sources read** (arxiv.org):
- Bayer & Breneis, 2108.05048: Proposition 1.1 (the N-factor SDE), Theorem 2.1 and Corollary 3.1 (L2 error in exp(−c√N)), §4.2 (fitted parameters), §4.3 (rough Bergomi).
- Bayer & Breneis, 2309.07023: Theorem 3.9 (L1 rate), Appendix F (BL2). Its weak-error theorem is for rough *Heston*; the scheme of 2310.04146 also (abstract read only).
- Teng & Li, 2512.00448, eq. 2.3 and Corollary 2.1: kernel exact over one step, exponentials beyond, for rough Bergomi. They credit the idea to Rømer's hybrid multifactor scheme, **which I could not read**.
- Harms, 1902.01471 (rate 2Hm/3 for an m-point rule); Abi Jaber & El Euch, 1801.10359 (Proposition 3.3); Abi Jaber, 1810.04868 (20 factors, r₂₀ = 2.5). Their node choices were not run: 2108.05048 Table 2 and 2309.07023 Tables 3-4 already show Harms' and Abi Jaber & El Euch's well behind.
- Weak rate in the time step: min(3H + ½, 1), Friz, Salkeld & Wagenhofer, 2212.01591 (abstract); H + ½ for the hybrid scheme, Gassiat, 2203.09298 (abstract).

**Rules compared**, all fitted once on [0, 1 year] and used at every maturity: **BB** (geometric Gauss, 2108.05048 §4.2, plus its node at 0), **GG** (geometric Gauss, 2309.07023), **OL2** (nodes and weights minimising the L2 error), **BL2** (the same with bounded nodes; my version, with the paper's published largest nodes as bounds and a ridge on the weights), **MS** (kernel exact over one step, L2-optimal exponentials on [Δt, 1]). MS draws exactly the hybrid scheme's normals: two for the variance, one for the spot.

**Set-up.** ξ0 = 0.04. Parameters from the repo's tests: (H, η, ρ) = (0.1, 1.9, −0.9) and (0.12, 1.8, −0.75), plus H = 0.05 as a stress. A year is 52 weeks; strikes at −2 to +2 standard deviations. *One noise for everything*: each step's integrals (dW, the power kernel at each lag, each exponential) are orthonormalised together, so the exact Gaussian law, the hybrid scheme and every rule run on the same Brownian path. Kernel error and time-step error are thus measured apart. European prices are conditional on W (Romano-Touzi), with mirror paths and E[X] = 1 as control. Every kernel uses its own variance in the exponent, so E[V_t] = ξ0 exactly.

**Checks**
- BB's L2 errors equal the paper's Table 2 to six digits (N = 2 to 32); Corollary 3.1's match its Table 1 to within 5e-4; OL2's largest nodes equal 2309.07023's Table 1 (N = 1 to 10, to rounding).
- The shared-noise covariance equals an independently integrated one to 3e-15. Prices against a dense 104 × 104 Cholesky on another seed: nine quotes within 2.2 combined standard errors.
- The plain loops that are timed give the same I as the shared-noise code to 4e-15.
- The library's own surface pricer, on another seed, is within 1.9 combined standard errors of the exact law on the same grid at all 28 quotes.

**(a) Kernel error**, H = 0.1, T = 1, in the paper's units (‖K‖₂ = 1.50). MS is measured on [1/520, 1], where it approximates.

| N | BB | GG | OL2 | BL2 | **MS** |
|---|---|---|---|---|---|
| 2 | 0.698 | 0.889 | 0.561 | 0.728 | **0.113** |
| 4 | 0.390 | 0.736 | 0.301 | 0.542 | **8.4e-3** |
| 8 | 0.212 | 0.616 | 0.115 | 0.299 | **4.5e-5** |
| 16 | 0.0988 | 0.467 | 0.0266 | – | – |

- On [0, T] the rates are the paper's: BB stays under its estimate (0.48 at N = 8, 0.25 at 16), and OL2's top node reaches 10^12.5 a year at N = 10, spent on a singularity far below the time step.
- Once the singular step is exact, each factor divides the error by about 3.7.

**(b) Smile error against the exact law**, 520 steps a year, H = 0.1, 30,000 mirrored pairs. Largest absolute error in bp of vol. "Range fitted" is −2 to +1 sd (the calibration's); the last column is +2 sd, where there is almost no vega.

| Scheme | 1w | 4w | 13w | 52w | range fitted | +2 sd |
|---|---|---|---|---|---|---|
| hybrid (own variance) | 1.1 | 0.7 | 0.7 | 0.4 | **1.1** | 1.7 |
| BB-16 | 27 | 29 | 25 | 15 | 29 | 46 |
| GG-16 | 49 | 78 | 93 | 105 | 105 | 258 |
| OL2-6 | 9.0 | 10.9 | 4.0 | 9.2 | 10.9 | 16 |
| OL2-8 | 1.9 | 2.7 | 3.3 | 4.2 | 4.2 | 9.1 |
| OL2-10 | 1.5 | 1.0 | 2.0 | 1.2 | 2.0 | 1.8 |
| BL2-10 | 14 | 18 | 20 | 23 | 23 | 37 |
| MS-2 | 13 | 2.5 | 17 | 2.1 | 17 | 11 |
| MS-3 | 1.0 | 1.8 | 0.2 | 0.4 | **1.8** | 2.3 |
| **MS-4** | 0.6 | 0.6 | 0.2 | 0.1 | **0.6** | 0.9 |
| MS-8 | 0.3 | 0.5 | 0.1 | 0.1 | 0.5 | 0.5 |

- Paired standard errors, largest over the strikes: under 1.1 bp for the hybrid and MS-3 to MS-8, up to 2.7 for OL2-10, 6.5 for BL2-10 and 12 for GG-16. They are largest at +2 sd. From MS-4 on, the error is not resolved from zero at most quotes.
- MS-4 against the hybrid scheme directly, on the same normals: at most 0.70 ± 0.07 bp in the fitted range.
- The other parameters agree. MS-4: 0.4 bp (H = 0.12) and 0.8 (H = 0.05); MS-3: 1.4 and 1.1. OL2-10 degrades to 12 bp at H = 0.05. At 260 and 104 steps a year, MS-4 is at 0.3 and 0.4 bp.
- *BL2 is far worse here than in its paper*, which prices rough Heston, where it is the best rule. Part may be my version of an algorithm the paper only sketches; I did not run the authors' code.

**(c) The time step is the real error**, not the factors. Exact kernel, vol at step h less vol at 1/4160 (60,000 pairs), bp; in brackets the largest paired se over the maturity's strikes, set by +2 sd:

| Steps a year | 1w, −1 / 0 / +1 sd | 13w, −1 / 0 / +1 sd | 52w, −1 / 0 / +1 sd |
|---|---|---|---|
| 52 | −293 / 168 / 640 (266) | −35 / 8 / 208 (321) | −9 / 6 / 128 (93) |
| 104 | −140 / 58 / 378 (273) | −19 / 3 / 132 (163) | −3 / 5 / 74 (29) |
| 416 | −40 / 5 / 141 (98) | −4 / 4 / 48 (20) | 0 / 1 / 23 (9) |
| 520 | −29 / 6 / 118 (89) | −4 / 2 / 35 (19) | 5 / 2 / 19 (8) |
| 2080 | −4 / 3 / 23 (13) | 2 / 3 / 7 (8) | 4 / 2 / 3 (5) |

- The production calibration runs at 400 steps a year. Near there, the one-week smile at +1 sd is about 140 bp from its limit: over 200 times MS-4's error. The factor scheme (exact transitions, left-point Euler on ln S) has the same time-step error as the hybrid one.
- Calibrated and priced on the same step, this error is absorbed by the parameters; priced on another step, it is not.
- Side finding: the library compensates with t^(2H) while its scheme's variance is slightly lower, so E[V_t] is 7.4e-4 below ξ0 at 400 steps a year (H = 0.1, η = 1.9): 0.7 bp of vol. Using the scheme's own variance removes it.

**(d) Cost**, one thread, eight paths carried together, ns of CPU a path-step (two runs within 2 %). The three normals cost 40 ns, or 20 when a mirror path shares them, as the library's pricer does.

| Steps | History: direct sum / FFT | MS-4 factors | Rest of the path | Whole path, direct / MS-4 (mirrored) | Library's surface pricer before #948 |
|---|---|---|---|---|---|
| 52 | 2.3 / 18 | 3.3 | 5 | 0.96 | 38 |
| 200 (the calibration: 400 a year, 6 months) | 6.7 / 22 | 3.3 | 5 | **1.12** | 73 |
| 260 | 9.5 / 46 | 3.3 | 5 | 1.22 | 87 |
| 520 | 17.5 / 39 | 3.3 | 5 | **1.51** | 152 |
| 1,040 | 41.7 / 51 | 3.2 | 5 | 2.35 | 286 |

- Multiply-adds a path-step: (n − 1)/2 for the history (260 at 520 steps), 4N = 16 for MS-4. State a path: n doubles against 4. The arithmetic falls 16 times at 520 steps, the time only 1.5 times: the normals and the exponential dominate.
- FFT is Eigen's kissfft, one path at a time; a better library would do better.
- **The library's surface pricer lost more elsewhere** (fixed since, #948). It summed the history one term at a time. The simulation model's eight independent sums (`far_field_sums`) were not in it. Shared now by both, and computed once for a path and its mirror: 72 to 36 ns at 200 steps, 40 to 32 at 52, prices and errors bit for bit the same. The plain loops put MS-4 at 29.

**(e) A path-dependent price.** Daily up-and-out call, one year, K = 1, B = 1.25, 520 steps, exact law 0.05585 ± 0.00023. Paired differences in bp of S0: hybrid +0.33 ± 0.37, MS-3 +0.47 ± 0.44, MS-4 +0.26 ± 0.33 (4e-4 of the price), BB-16 +6.6 ± 0.7, OL2-10 −0.07 ± 0.64, BL2-10 +5.2 ± 1.3.

**(f) Multilevel in the time step gains nothing.** The coupling is easy (the factors are exact at every date, the coarse level reads the same path), but Var[P_l − P_(l−1)] decays with β = 0.21 for the exact kernel, i.e. 2H (0.11 at H = 0.05). For the one-year at-the-money call, conditional on W, the first correction (1/52 to 1/104) has variance 6.5e-4 against 7.1e-4 for the price itself. A Markovian state does not change this: the roughness does. β rises to 1 only for a smooth kernel (BL2-3: 0.9 to 1.0), whose smile is 161 bp wrong.

**Calibration can stay as it is.** Parameter shift that absorbs each scheme's kernel error (linearised, 416 steps a year, 1 to 13 weeks, −2 to +1 sd):

| (0.1, 1.9, −0.9) | rms error, bp | ΔH | Δη | Δρ | rms left, bp |
|---|---|---|---|---|---|
| hybrid | 0.46 | −0.0006 | +0.0012 | −0.0012 | 0.24 |
| MS-3 | 0.93 | +0.0001 | −0.0007 | −0.0001 | 0.92 |
| **MS-4** | **0.25** | **−0.0003** | **−0.0010** | **−0.0007** | 0.15 |
| BL2-6 | 21 | −0.0045 | +0.030 | +0.035 | 4.7 |

The calibration test accepts 5e-3, 5e-2 and 2e-2, and `rough_vol.py` records a fit rmse of 50 bp on SPY. So parameters calibrated with the hybrid scheme can be used in MS-4 unchanged, **on the same time step**. MS depends on H and Δt: refitting its four nodes at a new H took 0.4 ms.

**(g) On the card** (#949, `benchmarks/gpu_rough_bergomi.cu`). One V100, 2¹⁹ mirrored pairs, one year, 28 quotes; both schemes on the same normals, each with its own variance in the exponent. The hybrid scheme's direct sum keeps its history in device memory. Best of 9 launches, at the best of three thread counts for each:

| Steps | Direct sum | MS-4 | Ratio at 2¹⁶ / 2¹⁷ / 2¹⁸ threads | Largest smile difference, −2 to +1 sd | at +2 sd |
|---|---|---|---|---|---|
| 200 | 82.5 ms (0.39 ns a path-step) | **9.2 ms** (0.044) | 7.9 / 9.6 / 10.2 | 1.00 ± 0.02 bp | 1.55 ± 0.27 bp |
| 520 | 635 ms (1.17 ns) | **23.7 ms** (0.044) | 23.3 / 26.8 / 27.7 | 0.68 ± 0.03 bp | 1.33 ± 0.39 bp |

- MS-4's cost a path-step does not depend on the number of steps; the direct sum's triples. At 200 steps the ratio is 9 where the CPU gave 1.1: on the card the history costs far more than the normals, presumably by its reads from device memory (not profiled).
- The difference is against the hybrid scheme, itself up to 1.1 bp from the exact law (table (b), at 520 steps): the 1.00 bp at 200 steps mixes the two errors, and is not MS-4's own.
- An FFT of the history was not tried on the card, and the times leave out the payoffs' reduction, the same for both.

**(h) The port** (#949). The script engine prices rough Bergomi with six factors (`engines/mc/rough_kernel_factors.hpp`), on the CPU and in the script's IR, from which the card's kernels and their adjoint are generated. Six rather than four because the page goes beyond a year: the fitted kernel's relative L2 error at H = 0.1 is 3.3e-4 at 365 daily steps, 9.7e-4 at 1,095, 2.4e-3 at 3,650 (the largest pointwise error, at a lag of one step, is about five times that). The compensator is the scheme's own variance, so E[V] = ξ0 whatever the fit. The hybrid scheme stays in the class (`set_kernel_terms(0)`) as the oracle, and in the surface calibration.

The last step before a payoff date is now integrated by Black's formula, for both schemes: a digital that ends the script has an unbiased delta, eta and rho without smoothing, where they read zero before. The library's digitals keep their second run, on the threshold smoothed over 3 % of the spot: it is about two to three times less noisy at the default maturity of one year, and nearly unbiased there. One run of 50,000 Sobol paths, with the standard deviation over 16 seeds (8 at three years; `benchmarks/results/2026-12-28-949-digital-greeks.txt`):

| Maturity | Greek | Last step | Smoothed at 3 % |
|---|---|---|---|
| 3 months | delta | 4.830 ± 0.060 | 4.831 ± 0.032 |
| 3 months | eta | 4.28 ± 0.16 | 3.64 ± 0.07 |
| 1 year | delta | 2.081 ± 0.050 | 2.110 ± 0.027 |
| 1 year | eta | 5.33 ± 0.38 | 5.26 ± 0.13 |
| 3 years | delta | 0.999 ± 0.031 | 1.007 ± 0.015 |
| 3 years | eta | 6.70 ± 0.55 | 6.33 ± 0.15 |

A script that tests the spot on the date of a `lastStep*()` changes its price: the expectation over the step is multiplied by an indicator of the same step, as already under the other models. `if spot() < 105 then pays lastStepCall(100)` at three months gives 0.786 where the payoff gives 0.760 (± 0.006). No library product does this.

What a request of the site becomes, 32,768 Sobol paths on a four-core machine without a card (`benchmarks/gpu_rough_script.cpp`, raw output in `benchmarks/results/2026-12-28-949-rough-script-cpu.txt`), spot 100:

| Script | Price, hybrid | Price, factors | Std error | Price, ms | Price and risks, ms |
|---|---|---|---|---|---|
| Vanilla 1y | 7.9662 | 7.9677 | 0.035 | 205 → 180 | 395 → 345 |
| Vanilla 2y | 12.0529 | 12.0554 | 0.075 | 563 → 288 | 948 → 653 |
| Digital 1y (pays 100) | 61.478 | 61.486 | 0.20 | 204 → 182 | 402 → 351 |
| Phoenix 2y | 100.547 | 100.536 | 0.058 | 564 → 291 | 923 → 641 |
| Phoenix 5y | 100.487 | 100.473 | 0.051 | 2,542 → 687 | 3,490 → 1,604 |

On one V100, 50,000 Sobol paths, median of 5 runs once the kernels are compiled, but one run for the CPU's risks (`benchmarks/results/2026-12-28-949-rough-script-gpu.txt`; the CPU's 16 threads share the machine, so its times move with the load). Prices, errors and risks print the same as the CPU's:

| Script | Price, CPU factors → card, ms | Price and risks, CPU factors → card, ms |
|---|---|---|
| Vanilla 1y | 543 → 25 | 358 → 26 |
| Vanilla 2y | 526 → 21 | 659 → 25 |
| Digital 1y | 448 → 25 | 352 → 27 |
| Phoenix 2y | 517 → 22 | 626 → 25 |
| Phoenix 5y | 946 → 37 | 1,507 → 43 |

Not covered by the kernels: the knock-out and survival functions of the language (the page renders a knock-out as a threshold on its dates instead, as before), the exact second order and Vibrato (refused with their reason), H as a risk (it is not a differentiated parameter).

### Verdict

- **N = 4, with the kernel exact over the latest step** (N = 3 already meets 2 bp in the fitted range). Pure exponential sums need 8 to 10 L2-optimal factors at H = 0.1, and more at H = 0.05.
- **CPU: not adopted by itself** (the scripts' CPU model follows the card's since (h)). 1.12 times at the calibration's 200 steps, 1.5 at 520. Porting `far_field_sums` to the surface pricer came first: larger, and exact (#948).
- **Multilevel: not adopted** (β = 2H).
- **GPU: the form to port.** The library had no rough Bergomi kernel on the card. MS-4 needs ln S, four factors and √V a path (six numbers, no history), three normals a step as today, and per step a table of the compensator and ξ0. The hybrid scheme needs n numbers a path: at 520 steps in double, 4.2 kB a path. **What would settle it**: on one V100, the time of a one-year surface at 200 and 520 steps, MS-4 against the direct sum with its history in device memory, at the same path count and with the smile checked within 1 bp. **Settled by (g)**: 9 and 27 times faster, within 1.00 and 0.68 bp from −2 to +1 sd. The port is (h).
- **What would change it**: finer grids (the gain grows with n, and (c) says short maturities need them), maturities well beyond a year, or cheaper normals.

**Limits.** One flat ξ0; three parameter sets, none a stored SPY fit; T ≤ 1 year. The time-step table is relative to 1/4160, not to the limit. +2 sd quotes are noisy in (c). European payoffs and one barrier; no greeks. CPU times are of plain loops on a shared four-core machine, not the production server. MS uses my L2-optimal nodes, not Teng & Li's quadrature.

**Run** (target `qm_markovian_rough_bergomi`): `kernel 0.1 520`; `smile 0.1 1.9 -0.9 520 30000`; `time 0.1 1.9 -0.9 4160 60000 0`; `dense 0.1 1.9 -0.9 400000`; `calib 0.1 1.9 -0.9 416 40000`; `cost 0.1 1.9 -0.9`; `library 0.1 1.9 -0.9 520 200000`. About a minute each. Raw output: `benchmarks/results/2026-12-28-374-markovian-rough-bergomi.txt`.

## 7. Leads 8 and 4: the SLV leverage

**Status: 8a not adopted.** Do not change the leverage's lookup to lift the refusal of the exact second order (`src/scripting/ir_ad.cpp:82`). 8f was delivered by another route; 8b, 8c, 8d, 8e and lead 4 have no target in production. Nothing in the library changed. Bench: `benchmarks/slv_leverage_smoothness.cpp` (target `qm_slv_leverage_smoothness`); raw output: `benchmarks/results/2026-12-28-374-slv-leverage.txt`.

### What changed since the comment of 2026-11-25

The site no longer calibrates with particles. `api/app/stochastic_vol.py` calls `calibrate_slv_leverage_pde` (since 2026-12-15, #454, WP 33 §13). No file of `api/app` or `src` calls the particle function `calibrate_slv_leverage`: it is reached only through its Python binding (`bind_market.cpp:426`), the tests and the benches. The particles themselves now use Muguruza's estimator with a Tikhonov penalty (`slv_calibration.hpp`, #432, #431).

| Lead | Status | What is left of it |
|---|---|---|
| 8b own spot grid | **Obsolete.** The PDE returns the leverage on its own spots S0 e^x, concentrated at the spot (#652, #662), not on the Dupire strikes | Nothing for two factors |
| 8c cheaper estimators of E[v given S] (bins, regression) | **Obsolete.** The PDE computes it from the density, with no sampling noise | A particle calibration in three or more dimensions |
| 8d fixed point with a global smooth leverage (Bayer et al., arXiv 2611.18214, read) | **No case here.** The paper itself says that a one-factor variance can use the 2D Fokker-Planck equation, which "becomes impractical for models with several factors" (§1). Its fit after five iterations is 3.6 to 4.7 bp by region at degrees (10, 12) (Table 1, SPX, two-factor Bergomi), another model and market than ours | The candidate if SLV gets a multi-factor or rough variance |
| 8e control variates (Cozma et al., arXiv 1701.06001, §3) | **Nothing transfers.** Their main control is the two-factor LSV calibrated by PDE, which is our whole model | Stochastic rates plus SLV, as WP 33 already notes |
| 8f Fokker-Planck PDE | **Delivered** (WP 33 P4, #456) | - |
| 4 MIMC on particles x steps | **Obsolete**: no particle system in production to refine | Same as 8c. The theory is thin there: Reisinger & Tsianni (arXiv 2504.14343) prove convergence in N without a rate, for a Feller ratio of at least 1 (Theorem 2; they observe about 0.40), and SPY's is 0.176 |

### Set-up

The frozen SPY market of 2026-12-04 (#454) and the site's calibration: 400 cells, concentration 0.5, 200 steps a year at power 2, one corrector pass, every second spot node kept (302 nodes x 815 columns). The time staircase is kept. Readings in the strike, on the same nodes:

- **lin**: today's linear reading;
- **her**: the C1 Hermite of `GridView::strike_hermite` (8a);
- **spl**: a natural C2 cubic spline;
- **all**: linear on all 602 nodes, for scale.

Second-order pathwise derivatives are propagated by hand through full-truncation Euler, for two steps: **held** (L read at the step's start) and **corr** (the site's `slv_step_leverage`, #672, which also reads the slope L').

A call's kink forbids a pathwise gamma. The payoff is therefore g(S) = E[(S e^(wZ - w²/2) - K)+], a call on the spot times an independent lognormal of width w (2 % at three months), in closed form. The paths, the bumps and the PDE all price this same g, so it biases no comparison. A second writing, the hard call's expectation over the last step (`lastStepCall`), is measured next to it.

Checks:

- the bench's lookups equal the library's (values to 9e-16);
- on her and spl with the held step, exact minus a 0.1 % bump is within 2.2 standard errors of 0 in every case;
- under Heston the deltas' v0 bump gives the PDE's vanna.

### 1. Repricing: the reading is worth 0.6 bp

107 options, 19 days to 4 years, same draws (65,536 paths, QE with the corrected leverage at 1/504), then the forward PDE with the leverage fixed:

| Implied-vol bp | rms | worst |
|---|---|---|
| her - lin, Monte Carlo (paired, standard error 0.02) | 0.60 | 2.2 (19 days, at the money) |
| her - lin, PDE | 0.64 | 2.3 |
| all - lin, PDE | 0.46 | 1.6 |
| lin - surface, PDE | 5.2 | 23.2 |

The Hermite does not bring the prices closer to the surface: by the PDE, the rms error goes from 5.17 to 5.48 bp (6.6 to 7.4 below 0.12 year). The Monte Carlo's own error against the surface (rms 9.7 bp) is within its noise (rms standard error 11.6).

### 2. Exact gamma against the bump: 3 to 10 times worse

T = 0.25, step 1/504, 2^20 paths, held step, payoff g. The bump is today's method: +-1 % on the spot, common draws, on the pathwise delta. The PDE is `solve_pde_2d` on 800 x 200 x 200.

| K/F | PDE (her) | Exact, her | Bump 1 %, her | Bump 1 %, lin (today) | Variance ratio, exact / bump (her) | Kurtosis, exact / bump |
|---|---|---|---|---|---|---|
| 0.95 | 0.003665 | 0.003608 ± 0.000100 | 0.003720 ± 0.000035 | 0.003686 ± 0.000034 | 8.2 | 85,000 / 201 |
| 1.00 | 0.007979 | 0.007840 ± 0.000094 | 0.007985 ± 0.000033 | 0.007938 ± 0.000032 | 8.1 | 107,000 / 219 |
| 1.05 | 0.010296 | 0.010145 ± 0.000086 | 0.010206 ± 0.000027 | 0.010179 ± 0.000026 | 10.3 | 151,000 / 344 |

One path carrying second order costs 46.8 ns a step and the bump's two first-order paths 50.8 (thread CPU), so variance x cost is **7.4 to 9.5 times worse** for the exact route. With the site's corrected step the variance ratio is 8.5 to 11.3. One path in a million holds 28 to 36 % of the exact gamma's sum of squares, and about 1 % of the bump's.

**The tail.** Hill's index on the 500 largest samples is 1.9 for the exact gamma (2.1 on a second seed at 1/252) and 3.0 to 3.2 for the bump. A finite variance needs more than 2, so the exact gamma's error bar cannot be trusted. The variance ratio, by step and by maturity (K/F = 0.95 / 1.00 / 1.05):

| | Held step | Corrected step (the site's) |
|---|---|---|
| Three months, 1/52 | 2.1 / 2.1 / 2.1 | 9.1 / 9.4 / 9.5 |
| Three months, 1/252, seed 7 | 5.2 / 5.5 / 5.4 | 13.8 / 14.6 / 19.8 |
| Three months, 1/252, seed 8 | 4.9 / 4.9 / 5.3 | 9.4 / 7.8 / 9.1 |
| Three months, 1/504 | 8.2 / 8.1 / 10.3 | 8.5 / 8.6 / 11.3 |
| One month, 1/504 | 4.7 / 4.5 / 3.2 | 5.6 / 5.5 / 3.7 |
| One year, 1/504 (2^17 paths) | 4.9 / 5.2 / 4.9 | 4.1 / 4.2 / 4.4 |

The exact route never wins. On the held step the ratio grows as the step shrinks; on the corrected one it is large at every step. The spread between the two seeds is the tail itself.

**The cause is not the one the issue feared.** The variance path does not depend on S0, so the floor never enters gamma. With L = 1 (Heston, same draws, the variance on its floor on 24 % of the steps) the exact gamma has variance 4e-5 to 1.2e-4, kurtosis 1.7 to 8, and matches the bump's. The leverage's own slope and curvature make the tail. The floor does ruin two other quantities:

- **the exact v0-vanna**: variance 2e12 to 5e14 under Heston and SLV alike, Hill's index 0.7. No reading of L changes it. Bumping v0 by 10 % on the pathwise delta (#311's route) works: Heston -0.860 ± 0.013, 0.205 ± 0.015, 2.958 ± 0.013, against the PDE's -0.861, 0.217, 2.981;
- **the last-step writing**: a gamma variance of 3.1 at the money (against 0.0092 for g), 75 % of the sum of squares on one path. This is #372's defect, and it is there with L = 1 too.

The vanna to a relative shift of the whole leverage behaves as gamma: variance ratio 6.8 to 7.6.

**In favour of the exact route**: a 1 % bump is biased where gamma bends fast (one month, K/F = 1.05: 0.009887 ± 0.000019 against the PDE's 0.009493, +4 %). A 0.1 % bump removes that bias and still has a lower variance than the exact estimator on the Hermite, so the exact route does not win there either.

### 3. Lifting the refusal without 8a would be wrong

Exact second order on lin with L'' = 0 inside the cells, held step at 1/504, gap to the PDE's gamma on lin:

| K/F | One month | Three months | One year |
|---|---|---|---|
| 0.95 | **-39 %** (± 0.3) | **-14 %** (± 0.5) | -2 % (± 1.0) |
| 1.00 | -10 % (± 0.3) | -0.1 % (± 0.3) | -0.3 % (± 1.1) |
| 1.05 | +4 % (± 0.3) | +12 % (± 0.3) | +3 % (± 1.1) |

Its variance is the lowest of all, so nothing on screen would show the error. **The refusal is right.**

**A Hermite would not be enough either on today's step.** The corrected step (#672) reads L', so with a C1 leverage the step still has a kink at each node. At one month, exact minus a 0.1 % bump is +0.00028 ± 0.00003 at the money (+2 %) and -0.00025 ± 0.00001 at K/F = 1.05 (-3 %). With the C2 spline both are within 1.7 standard errors of 0. The change 8a proposed (Hermite plus tangent rules) would have shipped a small bias.

### 4. Roughness

| t | Range of L | Largest slope in ln S | Slope jump of lin at a node (rms) | L'' in ln S, her (rms / max) | Jump of her's L'' at the nodes (rms) |
|---|---|---|---|---|---|
| 0.05 | 0.94 to 1.28 | 6.3 | 1.61 | 260 / 1,029 | 297 |
| 0.10 | 0.87 to 1.14 | 7.6 | 1.63 | 240 / 780 | 252 |
| 0.25 | 0.92 to 1.17 | 4.4 | 0.46 | 59 / 200 | 49 |
| 1.00 | 0.91 to 1.12 | 1.4 | 0.08 | 8.7 / 29 | 3.3 |

Over two standard deviations around the forward. From 0.1 year on, the second differences change sign 3 to 10 times over 28 to 117 nodes: the curve is steep, not noisy. Below that the grid (0.74 % between nodes) does not resolve the curvature, whose jumps at the nodes are as large as itself. This is where the exact gamma's tail comes from, and the spline does not cure it (rms 241 at t = 0.05).

### 5. Cost of the lookup

Thread CPU, hinted searches: value and slope 12.8 ns on two nodes, 21.3 ns on four with precomputed node slopes. A QE step goes from 50.8 to 65.3 ns, **+28 %** (+29 % on another run). On the GPU, each lookup would load four nodes instead of two and the adjoint write four instead of two; no time is given, none was measured.

### Verdict

Changing the lookup would make every SLV step dearer, move prices by 0.6 bp in no useful direction, and unlock an estimator with 3 to 11 times the variance of the bump the site already runs, for the same time (at 1/504). **Not adopted; keep the refusal.** The reason in its message is accurate.

What would change it: an estimator that tames the tail (for example a likelihood-ratio weight on the first steps), measured against the bump; it would also need a C2 reading. Separately, one cheap thing is worth a look: the 1 % spot bump's +4 % bias on short out-of-the-money gammas.

### Limits

- One market, one day. A flatter leverage would have a lighter tail.
- Independent draws, not the site's Sobol points; the bump might gain more or less from them than the exact route.
- g is smoothed by 1 to 3 %. The hard call adds its own difficulty to both routes.
- Tail indices rest on 500 samples (about ± 0.09). They sit near 2, so "infinite variance" is likely, not proven.
- Cozma's and Ögetbil's papers were read in the sections cited only.

### Run

```
g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off -Iinclude -I/usr/include/eigen3 \
  benchmarks/slv_leverage_smoothness.cpp build/libquantModeling.a -lpthread -o slv_leverage_smoothness
F=benchmarks/data/slv_spy_2026-12-04.txt
./slv_leverage_smoothness $F check        # also rough, cost
./slv_leverage_smoothness $F reprice paths=65536
./slv_leverage_smoothness $F greeks paths=1048576          # T=0.25, 1/504; dt=, seed=, heston=1
./slv_leverage_smoothness $F greeks T=0.08493150684931507 delta=0.01 paths=1048576
./slv_leverage_smoothness $F greeks T=1 delta=0.03 paths=131072
./slv_leverage_smoothness $F pde          # the reference; delta=0 for the hard call
```
