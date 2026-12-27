# WP 39: rates with a smile

| | |
|---|---|
| **Status** | *In progress* (2026-12-27): lot 1 delivered, Cheyette with a constant volatility, which returns the library's Hull-White prices. Not on the API nor on the site: at a constant volatility it adds nothing there to Hull-White. The next lots wait for the maintainer's decision |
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
0.13 % too high on these four, more on long maturities (issue #883).

## 5. What is not done

- A volatility that depends on the state (local, then stochastic) and the
  published parameter sets that check it. A further regressor will then be
  needed in the exercise rule: the swap's value no longer describes the state.
- Calibration to swaptions, greeks, the GPU, the bindings, the API and the
  site.
- The forward market model, and the Bermudan priced under both.
