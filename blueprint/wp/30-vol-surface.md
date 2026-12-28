# WP 30 — An implied-vol surface free of static arbitrage (eSSVI)

| | |
|---|---|
| **Status** | *Done*. E1 (the eSSVI surface, its Dupire grid, the binding's `surface_model="essvi"`), E3 (market vega through the eSSVI calibration), E4 (the surface and its local vol on spaced pillars, §5.1) and E2 (`QM_VOL_SURFACE`, production on eSSVI) done on 2026-11-26, after WP 31 cleaned the quotes. Issue #381. The grid's strikes below the lowest quote (#880): §5.2. A third surface, Andreasen-Huge without its gamma spike (#917), off by default: §7 |
| **Depends on** | WP 08 (stored option chains, quote cleaning), WP 16 (the local-vol and SLV script models that read the grid) |
| **Issue** | #381 |

## 1. Why

SPY's local-vol grid had holes: cells where Dupire's local variance came out
negative or infinite and were filled from a neighbour. The cause is the surface,
not Dupire. Each maturity is fitted on its own by raw SVI, and
`select_surface_slices` keeps a slice on its arbitrage checks, not on its fit:

| Slice | What the fit did |
|---|---|
| 0.849y | `sigma` at its floor 0.02, `m` = 102.5 %: the curvature sits on one strike |
| 1.562y, 2.06y | `b` = 5 and `rho` = −0.989, both at their bounds |

Repriced against the cleaned quotes it was calibrated on, the production surface
misses by up to **+21.5 % of the call price** (1.56y, 105 % moneyness), +11.7 % at 1.06y and
+13 % at 2.06y. Patching the slice selection would hide this. The fix is a surface
that cannot produce such a slice: one free of static arbitrage by construction,
whose parameters cannot run off to their bounds.

## 2. The surface

**One slice: eSSVI** (Gatheral & Jacquier 2014, eq. 4.1, with `rho` per maturity
as in Hendriks & Martini 2019):

    w(k) = 1/2 (theta + rho psi k + sqrt(psi^2 k^2 + 2 rho psi theta k + theta^2))

Here `theta` is the at-the-money total variance, `psi = theta phi(theta)` the
at-the-money skew and `k = ln(K/F)`. It is an SVI slice with `b = psi/2`,
`m = -rho theta/psi`, `sigma = theta sqrt(1-rho^2)/psi` and
`a = theta (1-rho^2)/2`. The API and the front end keep reporting raw SVI.

**No butterfly arbitrage** (Gatheral & Jacquier, Theorem 4.2):
`psi (1+|rho|) < 4` and `psi^2 (1+|rho|) <= 4 theta`.

**No calendar arbitrage** between slices `i < j` (Hendriks & Martini 2019, in
the corrected statement of Pasquazzi 2023, Proposition 4.14). With
`theta_j > theta_i`, the slices do not cross if and only if two things hold:

- the necessary condition `|rho_j psi_j - rho_i psi_i| <= psi_j - psi_i`, that is
  `psi_j >= max(psi_i (1-rho_i)/(1-rho_j), psi_i (1+rho_i)/(1+rho_j))`;
- and either `phi_j <= phi_i` with `phi = psi/theta`, or a quadratic condition.

Corbetta, Cohort, Laachir & Martini (2019, §2.2) state the necessary condition
alone as sufficient, and it is not. `testESSVI` has two slices that meet it and
the butterfly bounds, yet cross by 93 % of `theta` at `k = -0.58`. The first
version of this lot followed Corbetta et al. and had the same gap.

The calibration keeps the `phi`-non-increasing branch, `psi_j <= psi_i theta_j/theta_i`,
for three reasons:

- Under this branch, the interpolation below provably stays arbitrage-free:
  `psi/theta` of two linear functions of `T` is monotone between its ends.
- It never empties the feasible set: `rho_j = rho_i` with `psi_j = psi_i` is
  always in it.
- An equity skew's `phi` decays in `T` like a power anyway.

A random sweep in the test checks the slice pairs it admits on `w` itself, out
to `|k| = 10`.

**Calibration, slice by slice in maturity order** (Corbetta et al.'s robust
search). `rho` is sampled on a grid, then refined by golden section. For each
`rho`, `psi` is found by Brent inside its feasible interval: the butterfly bounds
above it, the calendar bound from the slice before below it. The objective is
weighted least squares in implied vol. There is no starting point to guess. A
slice whose feasible set is empty is left out and reported.

**The at-the-money term structure first.** This departs from Corbetta et al.,
who anchor `theta` on one quote. Two SPY expiries a fortnight apart (0.814y and
0.849y) quote at-the-money variances that contradict each other. Fitting them
one after the other is arbitrage-free, but it forces a forward variance near
zero between them: a 1 % local vol, a hole by another name. So:

1. Each maturity's `theta` is estimated first, by a local weighted quadratic on
   the seven quotes nearest the money, together with its standard error.
2. `theta` is then the integral of a piecewise-constant forward variance
   `f_j >= v_min` (`min_forward_vol` = 5 %) that minimises
   `sum_i (theta_i - theta_hat_i)^2 / se_i^2 + lambda sum_j (f_j - f_{j-1})^2 / d̄_j`.
   The weight `lambda` is scaled to the data's units, with
   `forward_smoothing` = 0.1. This is a convex quadratic under lower bounds,
   solved exactly by coordinate descent (`monotone_theta`).
3. The slices are fitted with `theta` fixed on that curve.

A maturity that contradicts its neighbours is outvoted by them. An isotonic
regression would instead pool them on a flat stretch at the minimum forward
variance, which is the hole again.

**Between and beyond slices** (Corbetta et al., §5): `theta`, `psi` and
`rho psi` are interpolated linearly in `T`, which keeps both conditions. Before
the first slice, `theta` and `psi` scale with `T/T_1`. Past the last slice,
`theta` grows at the last segment's slope while `psi` and `rho` are held.

**Dupire.** `sigma_loc^2 = w_T / g(k)`, with `w_T`, `w_k` and `w_kk` all
analytic. It is positive wherever the conditions hold, so the grid needs no
fallback cell.

Code: `market/essvi.hpp`, `src/market/essvi.cpp`; the Dupire grid is a template
shared with `SVISurface` (`dupire_from_svi.cpp`);
`calibrate_vol_surface(..., SurfaceModel::ESSVI)`; and the binding argument
`surface_model="essvi"`.

## 3. Measured on SPY

The stored chain has 20 slices. The local-vol grid of each surface is used to
reprice calls on 15 points (0.35y to 2.06y, strikes at 95 %, 100 % and 105 % of
spot), against the Black price of the cleaned quotes each surface was fitted
on. The error is relative, in % of the call price.

| | Production SVI (7 slices kept) | eSSVI, necessary calendar condition only (first draft) | eSSVI, `phi` non-increasing (this lot) |
|---|---|---|---|
| Slice fit, mean rmse | 2.26 vol points | 2.08 | 2.06 |
| Worst repricing error, ≤ 1.06y | +11.7 % (1.06y, 105 %) | −3.5 % (0.60y, 105 %) | −3.9 % (0.60y, 105 %) |
| Worst repricing error, 1.56–2.06y | +21.5 % (1.56y, 105 %) | −4.3 % | −3.6 % |
| Other points | | within ±1 % up to 1.06y | within ±1 % up to 1.06y |
| Local vol, smallest (92–108 %, T > 0.1) | 0.061 | 0.068 | 0.078 |
| Local-vol roughness, max \|S² ∂²σ/∂S²\| | 263 | 65 | 57 |
| Grid cells filled from a neighbour | yes | none | none |

On SPY, the `phi` bound is active on 5 of the 20 slices (0.26y, 0.81y, 0.85y,
1.56y, 2.06y), and it costs nothing in fit. The errors left are 3–4 % of a call
price, on the out-of-the-money 0.6y call and at the long end, where quotes are
widest. They barely move with `forward_smoothing` between 0.1 and 1, so they
come from the slices' shape, not from the smoothing.

## 4. Market vega through the calibration (E3)

The vega by quoted option (`api/app/market_vega.py`) needs dV/d(each quoted
implied vol). The adjoint Monte Carlo gives dV/dσ_loc on the grid, and
`essvi_superbucket` (`src/market/essvi_superbucket.cpp`) takes it back through
the four maps of the calibration, last to first:

| Map | Differentiated by |
|---|---|
| Dupire: (θ, ρ, ψ) per slice → σ_loc | the analytic local variance on an AAD tape, with the grid's fills and clamps replayed |
| Each slice's fit: (its quotes, θ, the slice before) → (ρ, ψ) | the implicit function theorem on its KKT conditions, active set included: butterfly bounds, the ρ bound, and the calendar bounds, which move with the slice before. A slice's risk therefore also flows into the slices before it |
| The term structure: (θ̂, weight) → θ | the QP's KKT system on its active set, where some forward variances sit at the floor |
| The at-the-money estimates: quotes → (θ̂, standard error) | linear in w = iv²T; the residual spread by W-orthogonality |

**The implicit function theorem is exact.** It uses the fits' full Hessians
(analytic second derivatives of the implied vol in θ, ρ and ψ), and adds the
active bounds' curvature weighted by their Lagrange multipliers.

The SVI superbucket uses the Gauss-Newton Hessian, which drops the
residual-weighted terms. A slice held on a calendar bound away from its quotes
has large residuals, and there the Gauss-Newton version was 4–16 % off the
bump-and-recalibrate value. The exact version agrees with it to 10⁻⁶–1.5·10⁻⁴,
which is the bump's own noise, in both test scenarios:
- noise with contradicting slices;
- the φ bound active, forward variances at the floor, and a slice left out.

The SVI superbucket keeps its Gauss-Newton Hessian, which carries the same
first-order error on badly fitted slices.

Every quote of every slice that entered the calibration gets a row. A slice
left out of the surface still moved the term structure. The binding reruns the
calibration and refuses to differentiate it if it does not give back the
reported slices, for example when the settings differ.

**On SPY**, for a one-year at-the-money call (200,000 paths, 4.2 s either way):

| | SVI | eSSVI |
|---|---|---|
| Total vega per vol point | 2.730 ± 0.002 | 2.690 ± 0.003 |
| Bucketed on the slices bracketing 1y | 0.85y: 0.34, 1.06y: 2.53 | 0.81y: 0.45, 0.85y: 0.06, 1.06y: 1.50, 1.16y: 0.89 |

The eSSVI vega spreads to the next expiry, 1.16y. Its at-the-money quote moves
θ at 1.06y through the smoothed term structure. That is the price of the
smoothing: a quote outvoted by its neighbours also lends them its risk.

## 5. Lots

| Lot | Content | Status |
|---|---|---|
| E1 | eSSVI slice, conditions, calibration, term-structure smoothing, surface, Dupire grid; `surface_model` in the binding; `tests/testESSVI.cpp` (slice equals SVI with exact derivatives; noiseless recovery; contradicting quotes still give an arbitrage-free surface whose grid needs no fallback) | Done |
| E2 | `market_snapshot._local_vol_market` on eSSVI behind `QM_VOL_SURFACE=svi\|essvi` (code default `svi`, production `essvi`), the surface model in the calibration's cache key; the Vol tab, the pricers, the market vega and the Heston/SLV calibrations follow it | Done (§5.1): on clean data (WP 31 §5.10) after E4; median move against SVI 0.57 % over the library |
| E4 | The surface's pillars: every feasible slice fitted, only those spaced by 25 % in maturity (`essvi_surface_pillars`, as SVI's selection) build the surface, its Dupire grid and the superbucket's | Done (§5.1): SPY's eSSVI local vol reprices its surface within 0.8 % from 3 months to 2 years |
| E3 | Market vega (superbucket) through the eSSVI calibration, §4 below: `essvi_superbucket`, the binding's `surface_model`, `api/app/market_vega.py` reading the market's surface; `tests/testESSVISuperbucket.cpp`, `api/tests/test_market_vega.py` on both surfaces | Done |

### 5.1 E4 and E2, measured on SPY 2026-11-26 (clean data, WP 31)

**What E4 found.** On WP 31's clean quotes the eSSVI surface reprices the market (the one-year put at S0 to +0.1 %, the fair variance above half the forward exactly), but its local vol priced that put 3.5 % low and a three-month put 20 % out of the money 41 % low. The surface had forty pillars, SPX's expiries a few days apart at the short end:
- Dupire's dw/dT between two pillars a day apart is the difference of two fits' noise over a day: the one-year local vol at k = −0.2 jumped between 0.31 and 0.18 from one column to the next;
- `local_vol_maturities` needs two columns per segment; forty segments and fifty columns made it fall back to equal steps from 0.081 y, so the first month's put wing (local vol about 0.9) was read as the 0.081 y column's 0.31.

**The fix.** `essvi_surface_pillars`: every feasible slice is still fitted (each fit is conditioned on the one before it) and reported; only the shortest, then each one at least 25 % longer than the last kept, and the longest, build the surface. SVI's slice selection already used that spacing for the same reason. On SPY: 15 pillars, the grid aligned on them from 0.026 y.

**Local vol against its own surface** (200k paths, 252 steps a year; Black price on the surface, in %):

| T | k = −0.2 put | −0.1 put | 0.0 call | +0.1 call |
|---|---|---|---|---|
| 0.25, before E4 | −41.0 | −21.3 | −5.1 | −9.9 |
| 0.25, after | −0.0 | +0.6 | +0.8 | +3.9 |
| 1.0, before | −13.9 | −6.9 | −1.6 | +3.8 |
| 1.0, after | −0.1 | +0.2 | +0.2 | +0.6 |
| 2.0, after | −0.1 | +0.1 | +0.1 | +0.2 |

SVI's local vol on the same data: within 1.3 % on the puts and at the money, +3.9 % on the three-month call at k = +0.1 and +5.0 % on the one-year one. The short call wing past the quoted band (where the grid is flat and the surface extrapolates) is the remaining gap of both.

**Against the market** (WP 31 §5.10's references, one-year products):

| | fair variance | P(S_T < S0) | put at S0 |
|---|---|---|---|
| market | 0.054–0.062 | 0.337 | 45.89 |
| SVI: local vol / Heston / SLV | 0.058 / 0.058 / 0.060 | 0.339 / 0.328 / 0.340 | −1.3 / −3.4 / −2.2 % |
| eSSVI after E4 | 0.058 / 0.060 / 0.060 | 0.331 / 0.330 / 0.331 | −0.3 / −2.6 / −1.3 % |

**E2's rehearsal**: every tracked ticker calibrates in the same time as on SVI; the 39 single-underlying library products price under `auto` with no error; the median move against SVI is 0.57 %, the largest the SLV variance products (−8 %) and the SLV barriers (+5 %).

### 5.2 The grid below the lowest quoted strike (#880, 2026-12-27)

The local-vol grid stopped at the lowest quoted strike, 60 % of the spot at best (`K_MIN`), and the local vol is flat
below it, where the eSSVI surface goes on rising. An autocall's protection sits right there. Under eSSVI
`calibrate_vol_surface` now carries the strikes down to `kESSVIGridKMin` = -1.3 in log-moneyness, about 30 % of the
spot, at the same spacing: SPY's grid goes from 100 strikes to 162, and the 100 do not move. It never goes further
below the lowest quote than the quoted range is wide, so a chain quoted on a narrow range is not extrapolated far.
SVI, whose wings are only trusted where they are quoted, keeps its bands.

SPY, frozen market of 2026-12-04, finite differences (no simulation noise), notes of
`docs/validation/autocall-slv.md` (PR #882), per 1,000 of notional:

| | Local vol, before | after | SLV, before | after |
|---|---:|---:|---:|---:|
| Athena, 3 years, protection 60 % | 960.68 | 961.21 | 969.52 | 969.93 |
| Phoenix, 2 years | 999.53 | 1000.21 | 1010.16 | 1010.68 |
| Digital 60 %, 3 years | 771.81 | 775.15 | 771.85 | 775.19 |
| Put 60 %, 1 / 2 / 3 years, gap to the surface in bp of vol | -26 / -35 / -43 | +1.3 / +0.4 / +0.1 | | |

On synthetic eSSVI surfaces of single stocks, quoted on +-0.6 in log-moneyness, the one-year 60 % put under local vol
(Monte Carlo, 252 steps a year) goes from 127 to 17 bp low at a 60 % vol, and from 103 to 14 at 45 %. No real single
stock was measured. The adjoint of a local-vol price costs the same on both grids (1.0 to 1.1 s, 16,384 paths, CPU).
The displayed surfaces still start at the lowest quoted strike.

## 6. Sources

- J. Gatheral, A. Jacquier, *Arbitrage-free SVI volatility surfaces*,
  Quantitative Finance 14(1), 2014.
- S. Hendriks, C. Martini, *The extended SSVI volatility surface*, Journal of
  Computational Finance 22(5), 2019.
- J. Corbetta, P. Cohort, I. Laachir, C. Martini, *Robust calibration and
  arbitrage-free interpolation of SSVI slices*, Decisions in Economics and
  Finance 42, 2019 (arXiv:1804.04924).
- L. Pasquazzi, *eSSVI surface calibration*, 2023 (arXiv:2304.02106): the
  corrected calendar proposition, Appendix, Proposition 4.14.
- A. Mingone, *No arbitrage global parametrization for the eSSVI volatility
  surface*, 2022 (arXiv:2204.00312).

All but Hendriks & Martini are in the knowledge base.

## 7. Andreasen-Huge without the spike (#917, off by default)

`surface_model="andreasen_huge"` (`QM_VOL_SURFACE=andreasen_huge`), `market/andreasen_huge.hpp`. **Production stays on
eSSVI**: the maintainer's decision on #478 and #479. This surface is in the library so that it can be measured on whole
products.

**The spike.** Andreasen & Huge (*Volatility interpolation*, Risk, March 2011) step the normalised calls from one
expiry to the next by one implicit step of the forward equation, with a volatility `theta(x)` fitted to the quotes.
From the payoff, that step gives a Laplace density, and Dupire on it gives, with a flat `theta`, `x = ln(K/F)` and
`a = sqrt(2 / (theta^2 T))`:

    sigma_loc^2(T, x) = theta^2 (1 + a |x|) / 2

a V at the spot, on a flat market with exact quotes. The gamma of a one-year call on a 0.25 % bump is then about 1.8
times the one on a 4 % bump.

**The fix.** Each interval is solved to convergence: Crank-Nicolson, 30 steps graded in `t^2` from the payoff (the first
four as two implicit halves), then 8 per interval, on `dx` = 0.0025. The fitted `theta_i(x)` is then the local vol
itself, constant in `T` between two expiries, and no Dupire quotient is taken. It is positive, so the surface is free of
static arbitrage.

**The fit**, expiry after expiry: levels at quantiles of the quoted strikes (one per five quotes, 3 to 12), linear in
`x`, flat past the end nodes; least squares on price errors over vegas, plus 0.2 times the second differences of the log
levels. The expiries are at least 25 % apart, from 0.01y, and the longest is always there.

**The grid** covers every node of every expiry, at most 1 % of log-moneyness apart, with at least three columns per
interval on average and one on each side of every discrete dividend: it may be larger than the 100 x 50 asked for. The slices still report their own SVI fits, which the vanilla
marks and Heston read, from 0.05y as elsewhere: under this surface those marks and the local vol both follow the quotes,
but they are not one surface.

**Vega by quote** (`andreasen_huge_superbucket`): from `dV/dsigma_loc` straight to the levels, then last expiry to
first, each fit by the implicit function theorem (Hessian and cross derivatives by central differences of the fit's
adjoint gradient) and the forward equation's adjoint, which carries an expiry's risk to the ones before it. Tested
against moving a quote and recalibrating.

Measured with the Python prototype of #917 (`research_notes/` at commit 89627ca, not on `main`) on 15 real chains (5 tickers, 3 dates), median error in bp of implied vol:

| | Fit | Strikes left out | Expiries left out | Short expiries |
|---|---:|---:|---:|---:|
| eSSVI | 152 | 149 | 81 | 133 |
| Andreasen-Huge, one step (smoothing 0.5) | 42 | 41 | 50 | 48 |
| Andreasen-Huge, converged (smoothing 0.2) | 27 | 28 | 50 | 43 |

Gamma on 0.25 % over gamma on 4 %, one-year at-the-money call, converged: SPY 0.93, TSLA 0.99, NVDA 0.99. A smoothing
of 0.1 fits a little closer and gives 0.86 on SPY.

### 7.1 The C++ surface on real chains (SPY, TSLA, NVDA, 2026-12-04, V100, at f21c672)

Fit to every quote, vega-weighted rms in bp of implied vol, from the forward PDE on the grid that prices
(`research_notes/479-gpu/fit479.py` at 89627ca):

| | SPY, eSSVI / this | TSLA, eSSVI / this | NVDA, eSSVI / this |
|---|---:|---:|---:|
| 0.05 to 0.25y | 86.1 / 32.9 | 89.4 / 41.0 | 143.1 / 51.8 |
| 0.25 to 1y | 47.5 / 14.7 | 34.8 / 18.6 | 37.0 / 28.8 |
| past 1y | 20.2 / 11.2 | 19.3 / 19.5 | 22.2 / 17.8 |

| | SPY | TSLA | NVDA |
|---|---:|---:|---:|
| Page path, 18 local-vol requests, eSSVI / this, s | 2.04 / 2.47 | 2.05 / 2.33 | 2.12 / 2.29 |
| SLV calibration, eSSVI / this, one run each, s | 10.3 / 15.5 | 7.3 / 9.8 | 6.5 / 7.5 |

Market vega of a one-year at-the-money SPY call: 2.688 +- 0.003 on eSSVI (6,675 quotes), 2.745 +- 0.002 here (3,208
quotes: only the fitted expiries have rows).

**Against the prototype**, 11 of 54 local-vol prices differed by more than two standard errors. Two causes:

- *The expiries.* On the same quotes and expiries the two fits give the same local vol: at most 1.5 bp apart on average
  between 80 and 120 % at every maturity probed. The prototype drops what is past 2.1y, so on TSLA and NVDA it fits
  2.03y where the C++ keeps the longest, 2.13y: 64 and 112 bp apart on average at 1.9y. The two fit the quotes past one
  year about as well (17.9 and 19.5 bp on TSLA, 17.4 and 17.8 on NVDA). On SPY the largest gap, 42 bp, is at one of the
  fitted expiries and was not looked into.
- *The grid, a defect of the C++, corrected since.* On SPY, whose dividends make the forward jump inside an interval,
  the grid's columns blended the two sides: 8 bp off on average at six months and 1 to 3 bp of implied vol at the money
  against the same surface on 800 x 800. TSLA, with no dividend, was within 0.4 bp from 0.1y on. The grid now has a
  column on each side of an ex-date. On a simulated chain with quarterly dividends of 0.3 %, the average error at one
  year goes from 5.9 to 0.2 bp, and the at-the-money implied vol's at three months from 0.7 to 0.2.

eSSVI's own 50 columns show the same effect on that chain, unchanged here: at most 2.7 bp of local vol on average (at
one year) and 0.9 bp of implied vol at the money, against 800 columns. Not measured on real chains.

The real-chain figures above are those of the grid before that correction. **Not measured**: the corrected grid on real chains, and
the SLV prices against a reference (the prototype's use eSSVI's Heston fit).
