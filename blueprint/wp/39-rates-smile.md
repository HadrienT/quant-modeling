# WP 39: rates with a smile

| | |
|---|---|
| **Status** | *In progress* (2026-12-27): lot 1 delivered, Cheyette with a constant volatility, which returns the library's Hull-White prices; lot 2 delivered, a stochastic volatility with its smile and its calibration, which returns the parameters published in arXiv 2608.29423 (§6, with what does not come back). C++ only: not on the API nor on the site. What remains is in §7 |
| **Depends on** | WP 21 (curves, swaptions, Hull-White on the curve), WP 16 (simulation timeline) |
| **Unlocks** | Bermudan swaptions under a model that fits the swaption smile |

## 1. Why

The library's rates model, one-factor Hull-White, is Gaussian: every strike of
a swaption has about the same normal volatility. The market's smile is out of
its reach, and a Bermudan's price depends on it. The Cheyette (quasi-Gaussian)
model keeps Hull-White's bond formula and lets the volatility depend on
anything; the price of that freedom is a second state variable.

## 2. The model

`models/rates/cheyette.hpp`, risk-neutral measure, r(t) = f(0, t) + x(t):

    dx = (y - a x) dt + sigma_r dW        dy = (sigma_r^2 - 2 a y) dt
    P(t, T | x, y) = P(0, T) / P(0, t) exp(-G x - G^2 y / 2),   G = (1 - e^{-a(T-t)}) / a

(Cheyette 1992; Ritchken & Sankarasubramanian 1995; written as in Brongers
2026, arXiv 2608.29423, eq. 2.17, 2.18 and 4.2.) Lot 1 takes a constant
sigma_r: y is then deterministic, equal to Hull-White's Var[x(t)], and the
model is Hull-White.

Three choices:

- **y is a state, not its closed form.** Replacing it would make the comparison
  with Hull-White a comparison of a formula with itself, and would have to be
  undone at the next lot.
- **The step freezes the volatility, not the drift.** Over a step, (x, the
  integral of x) is Gaussian given (x, y) and is drawn exactly
  (`CheyetteModel::Step`). At a constant volatility there is no time-step bias
  at any step length, so an error found later comes from the volatility alone.
- **A zero or negative mean reversion** is accepted: the functions of a dt go
  through their series where the closed form cancels (`vasicek_series.hpp`).
  `HullWhiteCurveModel` refuses |a| < 1e-6. One so negative that the bonds
  overflow is an error at pricing.

## 3. The engine

`engines/mc/swaption_lsm.hpp`: European and Bermudan swaptions by Monte Carlo
on any `ISimulationModel` that gives df(T) and a numeraire. The swap left at an
exercise date is a combination of bonds (`swap_as_bonds`, now in
`engines/analytic/swap.hpp`, shared with the Hull-White engine). The exercise
rule is Longstaff-Schwartz, a degree-4 polynomial in the swap's value, fitted
on 50,000 independent paths: a Bermudan price is a lower bound.
`CheyetteSwaptionEngine` applies it to the context's `CheyetteModel`. Scripts
run on `CheyetteSimModel` as on any other model (C++ only: it has no name in
the script model factory).

## 4. What was checked

All in `tests/testCheyette.cpp`; each figure is what the test measured when
written. Curve from 3 % to 4.5 %, single curve and 25 bp of projection basis.

| Against | Result |
|---|---|
| The Hull-White hybrid's paths (WP 21 §6), same normals, a from -2 % to 40 %, dates to 12 years | the bank account and every bond equal to 1e-12, path by path |
| Hull-White's closed-form Europeans, 24 cases (1 and 5 years into 7, strikes 3 %, 4.5 %, 6 %, payer and receiver, both curves) | largest gap 0.071 bp of the notional, at most 0.6 standard error, on 65,536 paths |
| Hull-White's Bermudan lattice, 1 year into 9, 9 dates, a = 3 %, sigma = 1 %, 131,072 paths | within 0.5 standard error (table) |
| The same lattice, receiver with a 20 bp spread, exercised between coupon dates | 0.019769 against 0.019761, standard error 0.000019 |
| Ho-Lee (a = 0), by hand | the step's moments to rounding |
| One 5-year step against 1.7 + 3.3 years | same mean and covariance |

| Bermudan | Lattice, 3,201 points | Cheyette | Std. error | Lattice, 401 points (its default) |
|---|---|---|---|---|
| Payer 4 % | 0.092023 | 0.092018 | 0.000030 | 0.092052 |
| Payer 5 % | 0.055204 | 0.055194 | 0.000021 | 0.055239 |
| Receiver 4 % | 0.015713 | 0.015721 | 0.000027 | 0.015733 |
| Receiver 5 % | 0.039313 | 0.039303 | 0.000025 | 0.039330 |

The lattice is refined because its default grid is too coarse here: 0.03 % to
0.13 % too high on these four, more on long maturities. That was the lattice of the day: issue #883 has
since corrected it (#897).

## 5. Lot 2: a stochastic volatility

`models/rates/cheyette_sv.hpp`, Brongers (2026), arXiv 2608.29423, eq. 2.16 to
2.19 with L0 = 0 (risk-neutral measure):

    dx = (y - a x) dt + alpha sigma dW        dy = (alpha^2 sigma^2 - 2 a y) dt
    dsigma = (kappa1 + kappa2 sigma)(theta - sigma) dt + sigma (beta dW + eps dB)

W and B independent; alpha, beta and eps constant by time bucket. beta sets the
skew, eps the curvature. Bonds keep the formula of §2.

- **Simulation** (`CheyetteSvSimModel`): a splitting step of weak order two,
  three normals, 12 steps a year. At beta = eps = 0 and sigma at theta it is
  lot 1's model.
- **European swaptions** (`engines/analytic/cheyette_sv_swaption.hpp`): the
  paper's transform under the annuity measure, with the swap rate's loading
  frozen or expanded to first order (eq. 3.43 to 3.47). The
  volatility's equations are solved on a grid of ln sigma, the paper's
  reference; the polynomials of degree six ("E1") with which it calibrates its
  ordinary regimes are kept, to compare with its tables. One departure: the
  inversion subtracts a Gaussian price and integrates along the imaginary axis,
  where no moment can explode. A strike beyond 8 standard deviations takes a
  finer rule; beyond 64 it is refused.
- **Calibration** (`market/cheyette_sv_calibration.hpp`): Levenberg-Marquardt
  on (ln alpha, beta, ln eps) per bucket, price errors over the vega
  (eq. 4.16). A bucket that fewer than three quotes see is refused.
- **Exercise rule**: the volatility is a second regressor in
  `swaption_lsm.hpp` when the model has one. A higher price is a better lower
  bound: on the test's Bermudan it goes from 0.076286 to 0.077637, for a
  standard error of 0.00005.

| Checked in `tests/testCheyetteSv.cpp` | Result |
|---|---|
| No volatility of volatility, against lot 1 | one step converges to lot 1's exact step at order two; the engine's price is lot 1's, 0.029040 against 0.029041, standard error 0.000032 |
| No volatility of volatility, transform against Hull-White's closed form | at most 0.02 bp of volatility at first order, up to 1.2 bp with the frozen loading |
| One step's moments against a refined one | orders 2.88 to 3.03 for one step, so weak order two |
| Bonds and bank account on the paths | they reprice the curve |
| Transform at first order against the paths, normal volatility | on 2^22 paths, -0.06 to +0.02 bp in the ordinary regimes, up to -0.6 bp and -0.5 bp in the two stressed ones; the test repeats 5 years into 10 on 2^18 |
| sigma, theta and alpha rescaled; two equal buckets against one | same prices |

The transform is converged to 0.005 bp in the ordinary regimes and 0.02 bp in
the stressed ones, and takes 14 ms (1 year into 5) to 72 ms (5 into 10) for a
smile, one thread.

## 6. Against the published figures

Method of the paper: quotes simulated by the model itself (ours on 2^22 paths),
curve at 2.5 %, then calibrated with its E1 polynomials. Published values in
brackets; "fit" and "holdout" are root mean squared errors in bp.

| Regime, loading | alpha | beta | eps | Fit | Holdout |
|---|---|---|---|---|---|
| Moderate, frozen | 0.012009 [0.012009] | -0.02004 [-0.01995] | 0.16359 [0.16267] | 0.386 [0.377] | 0.323 [0.317] |
| Moderate, first order | 0.012002 [0.012002] | -0.04999 [-0.04994] | 0.17887 [0.17826] | 0.013 [0.015] | 0.011 [0.012] |
| Negative skew, frozen | 0.011979 [0.011980] | -0.17207 [-0.17207] | 0.29327 [0.29400] | 0.328 [0.314] | 0.272 [0.262] |
| Negative skew, first order | 0.012000 [0.012000] | -0.19664 [-0.19658] | 0.29481 [0.29495] | 0.042 [0.038] | 0.034 [0.032] |
| Moderate, non-flat curve, frozen | 0.012009 [not printed] | -0.02002 [-0.02016] | 0.16364 [0.16303] | 0.386 [0.378] | 0.323 [0.317] |
| Moderate, non-flat curve, first order | 0.012002 [not printed] | -0.04999 [-0.04987] | 0.17889 [0.17825] | 0.013 [0.014] | 0.011 [0.010] |

True values: (beta, eps) = (-0.05, 0.18) and (-0.20, 0.30). The published
parameters come back, within 0.6 % on eps. With our grid in place of the
polynomials the first-order loading returns (-0.0501, 0.1798) and
(-0.2003, 0.3002): the bias left in the paper's negative skew is its
polynomials'.

What does not come back, or only with a correction:

- **Two buckets.** The paper prints a boundary at five years. No quote of its
  panel expires later, so the second bucket would be free. At **three years**
  its betas come back, frozen (-0.0823, -0.1566) [-0.0823, -0.1566] and first
  order (-0.0995, -0.2140) [-0.0995, -0.2136], and so does its loading error
  (0.0277 [0.02765]; five years gives 0.0226). We read "five" as a misprint;
  the author has not confirmed it.
- **Two buckets, errors of fit: not recovered**, even at three years. Fit and
  holdout 0.101 and 0.082 [0.124 and 0.110] frozen, 0.011 and 0.009 [0.067 and
  0.066] first order. Not explained.
- **Errors of fit with one bucket** are near the paper's, not equal: 2 % to 5 %
  above with a frozen loading, and within 0.004 bp at first order, where the
  error itself is 0.01 to 0.04 bp. Not explained.
- **Loading errors (Table 4).** They come back in the three ordinary regimes.
  In the two stressed ones, on 1,600,000 paths of 64 steps a year, the frozen
  errors are close, the linear ones 6 % and 9 % above the paper's: **not
  recovered**. The linear error is the root of a fourth moment, heavy-tailed;
  whether that explains the gap was not established, and the tests do not
  assert these two figures.

| Stressed regime | Frozen, ours | Paper | Linear, ours | Paper |
|---|---|---|---|---|
| State dependence | 0.0597 +- 0.0001 | 0.0592 +- 0.0001 | 0.00874 +- 0.00007 | 0.0082 +- 0.0002 |
| Broad volatility | 0.0788 +- 0.0002 | 0.0787 +- 0.0004 | 0.0187 +- 0.0003 | 0.0171 +- 0.0003 |

## 7. What is not done

- Calibration to market quotes: lot 2 is checked on quotes simulated by the
  model. A joint calibration with Bermudans.
- Greeks, the GPU, the bindings, the API and the site.
- The forward market model, and the Bermudan priced under both.
