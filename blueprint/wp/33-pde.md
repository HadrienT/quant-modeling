# WP 33 — Finite-difference PDE engines: vanillas and simple products, then SLV calibration

| | |
|---|---|
| **Status** | *In progress* (2026-12-08). **P0 done** (#458, PR #465). **P1**: early exercise and digitals done (PR #466); barriers (single and double, continuous and discrete, in and out), the spot frame for them, proportional dividends as forward jumps in the PDE, Reiner-Rubinstein and Broadie-Glasserman-Kou as oracles, and the Pricing page's PDE default under local vol (D6) done in lot P1b (§9); the market's ex-date pillars (data-ingest#41's schedule into the API's curve, §10) done in lot P1c, closing P1. **P2**: the forward solve as the exact adjoint and `sabr_pde` on it done (§11). **P3**: Heston 2D by ADI done (§12). **P4**: SLV backward pricing and the Fokker-Planck leverage calibration done (§13); the particle-count sweep of #454, measured on 2026-12-15 in §13, found the particles' seed noise falling as 1/√N and their bias not moving, and the site switched from the particles to the PDE leverage at 200 steps a year on 2026-12-15 (maintainer's decision after that sweep; §13). **G**: the batched 2D ADI on the GPU done for strips sharing an operator (§14). **Cash dividends** (§4.6's later lot): the engine side done in the 1D PDE under a flat vol for #566 (the jump condition and the American floor just before the drop, `PdeLocalVolInput::cash_dividend_times`), second order with a discretisation bias that is the error since #613 (§4.6), rho and dividend rho with the cash amounts held fixed since #618 (§15); the model side (Buehler's pure process for local vol, SLV, Monte Carlo, the 2D PDE) remains, the 2D solver refusing cash dividends. **Greeks by adjoint** (#568): vega, rho, dividend rho and the local-vol vega per surface node of the 1D engines and of the Vecer Asian from one backward sweep of the discrete scheme, the bumps kept as the oracle (§15); the 2D ADI's too (#614): the Heston parameters, rho, dividend rho and dV/dL per SLV leverage node from one backward sweep of the ADI scheme (§16). |
| **Depends on** | WP 30 (the local-vol grid, free of arbitrage), WP 31 (the market's forwards and projected discrete dividends), WP 32 (`ForwardCurve`; a new model takes it from day one), WP 17 (the tape, used as an oracle) |
| **Unlocks** | a deterministic engine for vanillas, Americans and barriers under local vol, as the site's default; a forward Dupire solver for repricing the surface; SLV leverage calibration with no seed noise (#456) |

## 1. Why

The library prices everything that is not a closed form with Monte Carlo or a tree. A PDE gives three things these do not:
- **no noise**: smooth Greeks, gamma included, read off the grid for free, which matters since second-order Greeks went on the Pricing page (#430);
- **speed** on low-dimensional problems: a 1D vanilla or American takes about a millisecond;
- **one forward solve for the whole surface**: the forward Dupire equation (Andreasen-Huge) prices every strike and maturity at once, and the forward Fokker-Planck equation of SLV gives E[v | S] with no particle noise.

What exists today:

| Piece | State |
|---|---|
| `engines/pde/european_vanilla.cpp` | The only PDE engine: Crank-Nicolson in 1D under Black-Scholes at constant vol. Its grid is fixed at ln(S/K) ∈ [−1, 1], so puts are up to 20 % off at high σ√T (#411). It has no Rannacher start, a uniform grid, and reads `vol_sigma()`, so it ignores the local-vol surface. |
| Registry | It declares `EquityAmericanVanillaOption × BlackScholes × PDEFiniteDifference`, but the adapter throws (`equity_vanilla_american.cpp`). |
| `models/equity/sabr_pde.hpp` | A second, isolated solver: forward Dupire in K for arbitrage-free SABR, Crank-Nicolson plus Rannacher, with a linear boundary instead of the paper's conservative flux. |
| SLV | Calibrated by particles (#432, Muguruza's estimator), with seed noise of about ±0.5 % in price at 50,000 particles (#454). The leverage sits on the Dupire grid (K, T). |
| Local vol | Priced by Monte Carlo only. A vanilla or an American under Dupire has no deterministic engine. |

So the existing engine is not extended. A generic core replaces `european_vanilla.cpp`, and later the solver inside `sabr_pde`.

## 2. Scope

In scope, in this order (decision D3):

| Phase | Content |
|---|---|
| **P0** | Generic 1D core: non-uniform grid, operators, time schemes, tridiagonal solver, product-agnostic boundaries, output interpolation, grid Greeks, discretisation-error estimate. European vanilla under Black-Scholes. Closes #411. |
| **P1** | 1D products under Black-Scholes and Dupire on a `ForwardCurve`: European, digital, American, Bermudan, single and double barriers (continuous and discrete monitoring), discrete dividends end to end (proportional at the ex-date, shared with Monte Carlo). On the site, the PDE becomes the default engine of these products under local vol. |
| **P2** | Forward Dupire solver: one solve gives C(K, T) over the whole surface. Uses: repricing of the surface, the Dupire grid's own error (6.6 bp rms today), a "target surface". `sabr_pde` moves onto the core with the conservative scheme. |
| **P3** | 2D Heston, backward: ADI (Douglas, Craig-Sneyd, modified Craig-Sneyd, Hundsdorfer-Verwer), sinh grids in S and v, the v = 0 boundary, vanillas, barriers, Americans (Ikonen-Toivanen splitting). |
| **P4** | SLV: (a) backward 2D pricing with the leverage, for exotics without MC noise; (b) the forward Fokker-Planck equation as the exact adjoint of the backward scheme, to calibrate the leverage (#456), with the Feller condition violated. |
| **G** | GPU lot at P3/P4 (decision D4): batched tridiagonal solves, ADI lines in a batch, many strikes or bumps at once. |

Out of scope:
- **Asians and lookbacks**: they need an extra state variable, and Monte Carlo already prices them.
- **PIDEs** (Merton, Kou, Bates jumps).
- **Three or more dimensions** (Heston-Hull-White, rates plus SLV): the particles stay needed there, possibly with the 2D PDE as a control variate (Cozma et al. 2017).

## 3. Decisions (maintainer, 2026-12-05)

- **D1. Products reach the engine as a `PdeProblem` built by a visitor.** No engine branches on an instrument type. Compiling scripts (WP 16) to a `PdeProblem` comes later, once its format has settled through P1.
- **D2. Discrete dividends are in P1, end to end: market data, curve and engine (§4.6).** The PDE and Monte Carlo share one model, a **proportional dividend at its projected ex-date**. Cash dividends (Bühler's pure process) are a later lot.
- **D3. Phases run P0 → P1 → P2 → P3 → P4.** Products and the forward/backward duality are proven in 1D before 2D. #456 comes last.
- **D4. CPU first; a GPU lot at P3/P4.** A single 1D PDE is bound by latency, so the GPU gains only on batches. This is an explicit exception to the "GPU first" priority of 2026-11-19, which is about Monte Carlo.
- **D5. `sabr_pde` moves onto the shared core in P2**, with the conservative flux scheme of Hagan et al. (2014) and Le Floc'h & Kennedy (2017).
- **D6. From P1, the Pricing page prices vanillas, Americans and barriers under local vol with the PDE by default.** The choice is made for the user and announced, and Monte Carlo stays selectable as a check.

## 4. Design

### 4.1 Three layers

1. **The model gives the generator's coefficients.** In 1D, `IPdeModel1D` gives the variance a(t, x), the drift b(t, x) and the short rate r(t) on the grid's coordinate. Black-Scholes and Dupire implement it in P0/P1, and every PDE model takes a `ForwardCurve` from day one (WP 32's rule). In 2D, `IPdeModel2D` adds the second coordinate's coefficients and the correlation (Heston in P3, SLV in P4).
2. **The instrument becomes a `PdeProblem` through a visitor**, as with Monte Carlo:
   ```
   PdeProblem {
     terminal payoff g(x)
     events: [(t_i, Event)]       // sorted; the time grid lands on every t_i exactly
       Event = ExerciseFloor(g)   // American (every step) or Bermudan (at t_i)
             | KnockOut(region, rebate)
                                  // continuous: a Dirichlet boundary on the barrier node
                                  // discrete: a projection at t_i
             | CashDividend(D)    // later lot (§4.6): V(S, t_i^-) = V(S - D, t_i^+), interpolated
     points of interest: strikes, barriers, spot   // where the grid concentrates and aligns
   }
   ```
   The engine sees payoffs, events and points, never a `VanillaOption`. These are Savine's event dates, so a script compiler can target the same structure later.
3. **The core** (`engines/pde/core/`): grid, operators, time stepping, solvers. It knows neither products nor models.

### 4.2 Grid

- **Coordinate.** x = ln(S/F(t)) in 1D. The forward curve removes the drift, so the grid does not move with the carry, and the coordinate matches the local-vol grid, which WP 30 builds in forward log-moneyness. A proportional dividend is a jump in F, so x does not jump and the dividend needs no event (§4.6).
- **Domain.** x₀ ± k σ̄√T with k ≈ 6, where σ̄ is the surface's largest vol over the horizon (Kangro & Nicolaides 2000). This is the fix for #411.
- **Concentration.** A sinh map around the points of interest. Barriers sit exactly on a node. The strike sits mid-cell, or the payoff is averaged over the cell (Pooley, Vetzal & Forsyth 2003).

### 4.3 Boundaries

"Linear in S" at both ends (Windcliff, Forsyth & Vetzal 2004): it depends on no product, so the engine stays generic. Dirichlet applies only on a barrier. In 2D, v = 0 takes the PDE itself (Ekström & Tysk 2010), which holds whether or not the Feller condition does, and v_max takes ∂V/∂v = 0.

### 4.4 Time stepping

- **Crank-Nicolson with a Rannacher restart** (two implicit half steps) at maturity **and after every event**, not only at maturity.
- **TR-BDF2** (Le Floc'h 2014) is the alternative: it is L-stable, needs no restart, and gives a cleaner gamma on Americans.

Both are implemented in P0. The default is picked on measurement: convergence order and the smoothness of gamma.

The time grid lands on every event. A square-root time change (Reisinger & Whitley 2012) is the option to test against Rannacher.

### 4.5 Americans

- **1D:** Brennan-Schwartz by default. It is O(N) and exact when the exercise boundary is single (Jaillet, Lamberton & Lapeyre 1990). Policy iteration (Reisinger & Witte 2010) is the general solver.
- **2D:** Ikonen-Toivanen splitting inside the ADI step (in 't Hout & Valkov 2016; Haentjens & in 't Hout 2013).

### 4.6 Discrete dividends

**Today.** The `ForwardCurve` has one pillar per option expiry, and ln F is linear in t between pillars. A dividend is therefore carry spread between the two expiries around its ex-date, not a jump on the ex-date. Vanillas are exact, because F(T) is right at every expiry. Products that observe or exercise between expiries (barriers, autocalls, Americans) are approximated, by about 0.3 % per quarter on SPY and more on a high-dividend stock.

**Model (decision D2): a proportional dividend at the projected ex-date.**
- The curve gets two pillars a second apart around each ex-date t_d. The forward jumps by F(t_d⁺)/F(t_d⁻) = 1 − D/F(t_d⁻). WP 32 F1 built and tested this pattern, and the pillars already reach the GPU.
- **Monte Carlo needs no code change**: every model steps on the curve's carry.
- **The PDE needs no dividend event**: on x = ln(S/F(t)), a proportional dividend moves F, not x.
- An American exercises just before the ex-date as it should, because the exercise value reads S = F(t)·eˣ.
- The forwards stay exactly those of `chain_iv`. Only the shape of the distribution differs from the cash dividends that `data-ingest`'s escrowed model assumes (the call/put IV gap was measured on that model in WP 31 §4.7).

**Data.** `data-ingest` projects discrete dividends (last amount, same frequency) for the American branch of `options.chain_iv` (WP 31 L3), but keeps them in memory only. It will store the schedule the forwards used (data-ingest#41). The API reads it and adds the ex-date pillars. A ticker with no stored schedule (SPX and XSP by parity, the continuous-yield fallback) keeps today's curve, and the response says which one applied.

**Later lot: cash dividends.** (Engine side in 1D, flat vol: done for #566, measured against exact integrals in `tests/testPDECashDividend.cpp`; second order and the discretisation bias the error since #613, below.)
- The engine side is the jump condition V(S, t_d⁻) = V(S − D, t_d⁺), interpolated on the grid (Vellekoop & Nieuwenhuis 2006), as a `CashDividend` event.
- **Convergence (#613, 2026-12-14).** Measured in log-log at 200, 400, 800 and 1600 cells (time steps half the cells, as the book valuation's 800 x 400) against 3200 and 6400 cells, on American calls and puts (S = 100, K = 90, 100, 110, r = 5 %, vol 25 %, T = 1) with one to four cash dividends of 2. With the jump interpolated linearly in y = e^x and the American floor just before the drop applied node by node, the error was second order only once the cells were well below D, its constant changing with the grid: the order between successive grids ranged from -3.7 to 7.1, the error of some puts changed sign between grids (a positive interpolation error against the scheme's negative one), and the reported `discretisation_bias` was 2.3 to 4.5 times the error at 400 cells with three or four dividends, and from -46 to 33 times over the set (of the wrong sign where the error crossed zero). Two changes restore it: the jump is interpolated by a cubic (Lagrange on the four nodes around the image, linear on the end cells), whose fourth-order error stays below the scheme's; and the floor at the ex-date is smoothed on the two nodes around each crossing of the continuation and the exercise value (the dual cell's mean of max(V − g, 0), V − g linear between nodes; Pooley, Vetzal & Forsyth 2003 do the same for a payoff's kink), since the kink it leaves, wherever it falls in its cell, starts the next march. Now: orders 2.02 to 2.05 on the calls and 1.68 to 1.79 on the puts (the American put's own, the same without dividends), and the bias within 0.80 to 1.6 of the error from 400 cells on (0.80 to 2.01 including 200 cells, whose bias rests on 100 and 50 cells); on Europeans 1.00 to 1.07. Against the exact integrals at 800 x 400 the price less its bias is within 6.5e-8 on Europeans and 6.8e-7 on American calls. The raw error at 800 x 400 is now the scheme's own, 3.8e-5 on the at-the-money European with D = 3 (it was under 3e-5 before only because the interpolation's error cancelled part of it). The book valuation's default grid (800 x 400) is unchanged.
- The model side: with cash dividends, a local-vol surface in ln(K/F) is consistent only through the pure process X = (S − D(t)) / (F(t) − D(t)), where D(t) is the present value of the dividends still to come (Bühler 2010). The local-vol and SLV Monte Carlo models and their GPU kernels would then simulate X and rebuild S.
- That lot changes PDE and MC together, so that they keep agreeing.

### 4.7 Outputs

- The price is interpolated at the spot (cubic in x).
- Δ, Γ and Θ come off the grid. Vega and rho come from bumps in P0/P1 (a PDE solve is cheap).
- **A discretisation-error estimate**: a second solve on a grid twice as coarse, with Richardson extrapolation as an option. It plays the role of Monte Carlo's standard error, so the page can show "PDE, error ≈ x bp" (rule: every displayed number is defensible).

### 4.8 Forward equations (P2, P4)

The forward operator is **the exact adjoint of the backward scheme** (Andreasen & Huge 2010; Itkin 2015; de Graaf, Kandhai & Reisinger 2016): the transposed matrices, with the factored ADI steps transposed in reverse order. Splitting the forward equation directly is unstable on a Dirac initial datum (in 't Hout & Wyns).

The scheme brings:
- mass conserved in the interior;
- a stable start from the Dirac;
- the work package's strongest test: Σᵢ pᵢ g(xᵢ) equals the backward price **to machine precision**.

The boundary flux is conservative: mass and forward preserved, as in Hagan et al. (2014) and Le Floc'h & Kennedy (2017). `clamped_mass` stays the reported diagnostic.

### 4.9 SLV calibration (P4)

L²(t, x) = σ²_Dupire(t, x) · ∫p dv / ∫v p dv, built step by step on the forward solve. With ADI, p(t_n) depends on L(t_n) and L(t_{n−1}). The fixed point, or the lag of Saporito, Yang & Zubelli (2017, appendix A), is measured, not assumed.

Feller is violated: SPY's ratio is 0.18. The density is singular at v = 0. The candidates are the dampened forward equation of Cozma, Mariapragassam & Reisinger (2017, §4), a grid stretched near 0, or Lucic's (2012) boundary conditions. The choice is made on measurement.

The leverage is calibrated on the step it is priced on (#432, lot 1). PDE leverage priced by QE at 1/504 is compared against the particle leverage.

### 4.10 AAD

`Real = double`, and the tape (`aad/number.hpp`) stays the oracle. A whole PDE on the tape is N_t × N_x nodes per solve: possible in 1D, heavy in 2D. The adjoint of a tridiagonal solve is the transposed solve, so the adjoint of the scheme is written by hand where calibration needs it (P2, P4) and checked against the tape on small grids. Greeks in P0/P1 are grid Greeks and bumps; since #568 the 1D parameter Greeks are the scheme's hand-written adjoint (§15), the bumps its oracle.

## 5. Lots

| Lot | Content | Accepted when | Issue |
|---|---|---|---|
| **P0** | Core 1D (grid, operators, CN + Rannacher, TR-BDF2, tridiagonal, linear boundaries, interpolation, grid Greeks, error estimate); `IPdeModel1D` for Black-Scholes on a `ForwardCurve`; European vanilla through the registry; `european_vanilla.cpp` deleted | #411's table within 1e-4 relative of the closed form at 400×200, at every (σ, T) of the table; second order in space and in time measured in log-log; put-call parity to 1e-10; the error estimate brackets the true error on a grid of (σ, T, K); qmharness `lsm2001_euro_put_S36_v40_T2_pde` loses `known_issue` | #458 |
| **P1** | `PdeProblem` and its visitor; Dupire on the WP 30 grid; digital, American, Bermudan, barriers (continuous and discrete); discrete dividends as ex-date pillars of the `ForwardCurve`, shared with Monte Carlo (the schedule from data-ingest#41); API engine choice, the default of D6, `page_requests.json` and warm-up | Longstaff-Schwartz 2001's American column (qmharness golden); `in + out = vanilla`; barriers against Reiner-Rubinstein under Black-Scholes (added in P1 as an analytic engine), discrete monitoring against Broadie-Glasserman-Kou; American ≥ European, monotone in the dividend; a Dupire vanilla reprices the surface within the grid's 6.6 bp floor; PDE and MC agree within MC's standard error on every product | #459 |
| **P2** | Forward Dupire as the adjoint of P1's backward scheme; one solve for the whole C(K, T); `sabr_pde` on the core with the conservative flux | Σ p g = backward price to 1e-12 on every product of P1 without events; mass and forward conserved to 1e-12; `sabr_pde`'s tests unchanged or tighter | #460 |
| **P3** | `IPdeModel2D`, Heston; Douglas, CS, MCS and HV; sinh grids; v = 0 boundary; vanillas, barriers, Americans | Vanillas against COS (`heston_cos.hpp`) within 1e-5 relative at a stated grid; second order measured; Americans against the literature's reference values (in 't Hout & Foulon 2010; Haentjens & in 't Hout 2013); Feller violated, the price still converges | #461 |
| **P4** | SLV backward pricing with the leverage; forward Fokker-Planck as P3's adjoint; leverage calibration; Feller handling | Heston surface ⇒ leverage ≡ 1 and exotics price as Heston, well inside the 1.5 % of `testSLVHestonExotics`; SPY repricing (`slv_repricing`) no worse than the particles at 50,000; no seed noise in the leverage risks; under one second on the CPU at production size | #462 (and #456) |
| **G** | GPU at P3/P4: batched tridiagonal (Thomas or PCR per thread, or cuSPARSE `gtsv2StridedBatch`), ADI lines in a batch, many strikes or bumps per launch | CPU/GPU within the WP 26 tolerances (1e-12 prices, 1e-10 risks); a measured gain on a batch at production size, recorded as `hpc-finance` requires | #463 |

## 6. Oracles already in place

- Closed forms: Black-Scholes and digital (`engines/analytic/`). No closed-form barrier exists yet: P1 adds Reiner-Rubinstein (continuous monitoring) and the Broadie-Glasserman-Kou shift for discrete monitoring as its oracle, as an analytic engine.
- Heston: COS (`heston_cos.hpp`), QE Monte Carlo.
- American: binomial and trinomial trees, LSM, AgenticEnv's golden cases from Longstaff & Schwartz (2001).
- SLV: `tests/testSLVHestonExotics.cpp`, `benchmarks/slv_heston_exotics.cpp` and `benchmarks/slv_repricing.cpp`.
- Every engine and model added here ships with its property test in `tests/` (convention).

## 7. Risks

1. **Dividend model mismatch.** `data-ingest` builds the forwards with cash dividends (an escrowed model), while P1 prices with proportional ones. The forwards agree exactly, but the distributions differ slightly. Measure the gap on an American and a barrier on a high-dividend stock. If it matters, the cash-dividend lot (§4.6) comes forward.
2. **Gamma on Americans.** Rannacher restarts only after events, so the kink along the exercise boundary remains. If the measured gamma is noisy, TR-BDF2 becomes the default (§4.4).
3. **The forward ADI's lag** (§4.9) may bias the leverage at short maturities. The particles showed their step error only before 0.15 years.
4. **Feller violation** in P3 and P4: mass conservation must be checked on every run.
5. **Site latency**: a PDE run is fast, but D6 changes the default route of three products, so warm-up and page requests move with it (issue #403).

## 8. References (in the kbase unless stated)

- Scheme, splitting, ADI: in 't Hout & Toivanen (2015); in 't Hout & Foulon (2010); Haentjens & in 't Hout (2011, 2013); in 't Hout & Welfert; Hundsdorfer & Verwer (2003).
- Non-smooth data, time stepping: Pooley, Vetzal & Forsyth (2003); Giles & Carter (2006); Reisinger & Whitley (2012); Le Floc'h (2014, 2021).
- Domain and boundaries: Kangro & Nicolaides (2000); Windcliff, Forsyth & Vetzal (2004); Ekström & Tysk (2010); Lucic (2012).
- Americans: Brennan & Schwartz (1977); Jaillet, Lamberton & Lapeyre (1990); Forsyth & Vetzal (2002); Ikonen & Toivanen (2004); Reisinger & Witte (2010); in 't Hout & Valkov (2016).
- Barriers and dividends: Zvan, Vetzal & Forsyth (2000); Vellekoop & Nieuwenhuis (2006); Bühler (2010), *Volatility and dividends* (not yet in the kbase).
- Forward equations and SLV: Andreasen & Huge (2010, 2011); Itkin (2015); de Graaf, Kandhai & Reisinger (2016); Hagan et al. (2014); Le Floc'h & Kennedy (2017); Ren, Madan & Qian (2007); Engelmann, Koster & Oeltz (2011); Wyns & du Toit (2017); Tian et al. (2015); Saporito, Yang & Zubelli (2017); Cozma, Mariapragassam & Reisinger (2017).
- GPU and AAD: Giles et al. (2014); Zhang, Cohen & Owens (2010); Capriotti, Jiang & Macrina (2015).

The list to ingest is AgenticEnv#108.

## 9. Lot P1b: what was built and measured (2026-12-07)

- **The spot frame.** A barrier fixed in S moves on x = ln(S/F(t)), so a problem with a knock-out is solved on x = ln(S/S0): the carry d ln F/dt enters as a drift, constant between the curve's pillars (the time grid lands on each), and a segment of the curve shorter than `kJumpSegment` (a proportional dividend's two pillars) moves the values by interpolation, linear in S. Problems without a knock-out keep ln(S/F(t)) and need nothing for a dividend. The model is still called on ln(S/F(t)), so local vol reads the same surface either way.
- **Grid.** `make_anchored_grid`: the sinh density summed over several centres (strike, barriers), cut at anchors (spot, discrete barriers) so that each sits on a node; a continuous barrier is an end of the domain with the rebate as a Dirichlet row.
- **Discrete monitoring** projects the values beyond a barrier onto the rebate on each date; the barrier node takes the mean of its two sides. Knock-ins are vanilla minus knock-out: in(g, R) = vanilla(g) - out(g - R, 0).
- **Oracles.** `engines/analytic/barrier.hpp`: Reiner-Rubinstein (Haug's A-E, the knock-out's rebate paid at maturity) and Broadie-Glasserman-Kou; registered as Barrier x Black-Scholes x Analytic, with Barrier x Black-Scholes x PDE beside it.
- **Measured** (`tests/testPDEBarrier.cpp`): the 16 single-barrier cases within 2e-4 of Reiner-Rubinstein at 800 x 400, second order in the grid; the double knock-out call within 2e-4 of Kunitomo-Ikeda; discrete down-and-out within 0.5 % of BGK. On a discrete up-and-out call BGK is 4.6 % off at 12 dates and 1.1 % at 52 (its known weakness when the payoff is large at the barrier); an exact simulation agrees with the PDE (3.0562 +- 0.0045 against 3.0606; 2.5940 +- 0.0041 against 2.5986). Under a skewed, term-structured local vol the continuous down-and-out matches Monte Carlo within its error. A European on a curve with a 3 % proportional dividend is Black on its forward to 2e-4 in both frames.
- **Site (D6).** `api/app/pde_library.py` prices eleven library products (European, digital and American calls and puts, up-and-out call, double knock-out call, down-and-in put, one-touch, double no-touch) on the script's own dates: the closes are the monitoring dates, the American's weekly schedule its Bermudan dates. The Pricing page opens these on a "PDE (local vol)" tab, Monte Carlo the next tab; the model choice says so. Grid: 400 x 400 for a European; with dates, 800 cells and 16 steps a date (400 at least), measured to leave under 1e-4 against 1600 x 8000 on the daily barriers (400 x 400 left 0.9 %), 40 to 100 ms. `page_requests.json` is unchanged: the warm-up compiles Monte-Carlo kernels, and the PDE compiles nothing.
- **Found on the way.** The library's Monte Carlo prices daily knock-outs high, 1.6 % on the double no-touch (15.354 +- 0.011 against 15.114 +- 0.035 by exact simulation and 15.126 by the PDE), 0.7 % on the double knock-out call: #467. *Resolved 2026-12-13: the references were low, not the Monte Carlo high.* Until WP 36 lot 3 the PDE and the exact simulation moved every date a day on; on the script's own dates an exact simulation (16M paths) gives 15.3463 +- 0.0089, the PDE 15.357 and the Monte Carlo 15.354 +- 0.011, the double knock-out call and the up-and-out call agreeing as well within two errors. `test_pde_library.py` holds the three to each other.

- **Daily exercise (#686, 2026-12-16).** Two findings on the daily American (248 dates). (1) The local-vol grid jumps in time at every expiry of the surface (two columns 1e-9 apart, `dupire_from_svi`), and the forward's dividend jumps move the vol on x; the time grid stepped across them, first order in time whatever the steps. `IPdeModel1D::time_jumps()` now lists them, the grid lands on each, and the segment after a jump reads the vol's right limit: second order again (`PDE1D.ALocalVolJumpInTimeKeepsSecondOrder`), local-vol prices moved by up to 1e-4 relative, toward their time limit. (2) The floor of steps after an exercise date that is nothing else is its own, `min_steps_per_exercise_interval` / `exercise_steps_per_cell` (32 at 800 cells), half the barrier's: the projection leaves a kink, and `benchmarks/pde_exercise_floor.cpp` measures a time error second order in the floor, at 32 a date under a quarter of the space error the price reports. The page's American PDE on SPY: 11.8 s to 6.9 s under local vol, 1.0 s to 0.65 s under Black-Scholes (two cores, greeks included).

## 10. Lot P1c: the market's dividends on the curve (2026-12-07)

- The API reads `options.chain_iv_dividends` (data-ingest#41: the cash dividends the American forwards were built with, ttm and amount) beside the expiries, and `MarketCurve.with_dividends` turns each into a proportional jump of the forward at its ex-date, two pillars a second apart (`DIVIDEND_GAP`). Between two expiries ln F is a line plus the drops, solved (fixed point on delta_i = D_i / F(t_i-)) so that it still passes through both expiries' forwards: every vanilla reprices as before, and the expiries' discounts are untouched (the dividend pillars take the log-linear discount).
- Everything on one underlying that reads the curve sees the drop on the ex-date: the PDE (as a jump in the spot frame, nothing in the forward frame), the Monte Carlo (through `CurveCarry`, no code change), the closed forms between expiries, the Dupire calibration (which reads the forwards at the slices only, unchanged).
- The market says which applied: `discrete_dividends` (how many, the first's size) or `continuous_dividends` (no stored schedule: SPX and XSP by parity, a ticker on the trailing yield).
- Tests: `api/tests/test_discrete_dividends.py` (expiries unchanged to 1e-14, each jump D / F(t-), the C++ curve reading them, PDE = Monte Carlo on the curve between expiries).
- Risk §7.1 (cash versus proportional) is not measured yet: the forwards agree exactly, the distributions differ slightly. The cash-dividend lot (§4.6) is left for later.

## 11. Lot P2: the forward solve (2026-12-08)

- `engines/pde/pde_forward_1d.hpp`. A plan of calendar steps (`forward_plan`: Crank-Nicolson, Rannacher's implicit half steps after the Dirac at 0 and before every maturity) is shared by both directions. Backward, u(t0) = A^-1 B u(t1) with A = I - theta h L(t0), B = I + (1 - theta) h L(t1); forward, p(t1) = B^T A^-T p(t0), a transposed solve and a transposed product. `solve_backward_on_plan` is the backward solve on the same grid and plan; `forward_calls` reads every call of a maturity off its density (the cell-averaged payoff, `core/payoff.hpp`, shared with the backward solver).
- Measured (`tests/testPDEForward.cpp`, skewed term-structured local vol on a curve with a 3 % proportional dividend): sum p g = the backward price to 1e-12 for calls and puts at four strikes and four maturities; mass and forward conserved to 1e-12 (the operator annihilates 1 and e^x, the frozen boundary rows absorbing what reaches them); no negative probability; flat vol gives Black on the forward to 2e-4 of F at 800 x 400; calls convex and decreasing in the strike.
- `sabr_pde` (D5) is now this forward solve of SABR's effective local vol D(F) sqrt(E) / F, its lower end at 1e-4 of the forward. At the same default settings its error against Black in the lognormal case went from 2.4e-3 to 3.7e-3 down to 3.6e-4 to 1.2e-3; `testSABRPDE`'s two Black tolerances were tightened tenfold (0.02 to 0.002, 0.03 to 0.003), the other five tests unchanged.
- Python: `pde_local_vol_calls` (every C(K, T) of a local-vol grid on the market's curve, with each maturity's mass and E[S_T]).
- **The Dupire grid's own error, without noise.** SPY on 2026-12-04, its stored grid priced by one 1600 x 1600 forward solve, implied vols against the SVI slices the grid is built from, at k = ln(K/F) in {-0.25, ..., 0.1} on the twelve slices from 0.05 to 2 years: 12.7 bp rms, 44 bp at worst. The error is systematic and short-dated: -20 to -44 bp at 0.066 y, -10 to -18 bp at 0.145 y, 2 to 5 bp beyond 0.35 y. It is the grid (its first time node and the flat extrapolation before it), not the PDE: mass and forward hold to 1e-15 on that market, dividend jumps included. #432's 6.6 bp rms floor was measured by Monte Carlo on a different date and set of strikes. Left as a finding for the Dupire grid (WP 30), not fixed here.

## 12. Lot P3: Heston in 2D by ADI (2026-12-08)

- `engines/pde/pde_solver_2d.hpp`: `solve_pde_2d(PdeProblem1D, PdeModel2D, PdeSettings2D)`, the products of P1 (payoffs, American and Bermudan exercise, knock-outs continuous and discrete, the spot frame and dividend jumps) under Heston, with a leverage L(t, S) hook that P4 uses (read at each step's midpoint; the time grid lands on its `breaks`, so the SLV staircase of `mc::leverage_staircase` is priced as the Monte Carlo prices it).
- Splitting: A1 the x-lines (the 1D martingale operator at a = L^2 v / 2, so 1 and e^x stay exact on each line), A2 the v-lines (central, upwinded where central would not be monotone; v = 0 takes the PDE itself, kappa theta U_v, forward difference, Ekström & Tysk; v_max takes U_v = 0), A0 the mixed term explicit (9-point). Douglas, Craig-Sneyd, modified Craig-Sneyd (default, theta = 1/3), Hundsdorfer-Verwer; damping by two implicit Douglas half steps after maturity and each event. Americans by Ikonen-Toivanen's splitting inside each step. Grids: x as in 1D (`make_anchored_grid`), v sinh-concentrated at 0 with alpha = V/500 and v0 on a node.
- `v_max`: max(5 max(v0, theta), 5), in 't Hout & Foulon's V = 5. Measured with xi = 0.9 (Feller ratio 0.1): V = 1 cut the variance's tail and moved out-of-the-money prices by 0.4 %; V = 3 or 5 agree with COS within 1e-4.
- Measured (`tests/testPDEHeston.cpp`): vanillas within 1e-3 of COS at 400 x 200 x 200 with Feller met and violated; an at-the-money call within **1e-5 relative** of COS at 800 x 400 x 400; second order (log2 of successive error ratios above 1.6 on 100x50x50 -> 400x200x200); the error decreasing with the grid with Feller violated; the four schemes within 2e-3 of COS; the American put within **2e-3 of Ikonen & Toivanen's references** at v0 = 0.0625 and 0.25 (the five spots of Clarke & Parrott's test), and above the European; a continuous down-and-out at vanishing vol-of-vol on Reiner-Rubinstein; a constant leverage c equal to Heston rescaled (v0 c^2, theta c^2, xi c).
- `price_pde_stoch_vol` (C++ and Python): the products of `PdeLocalVolInput` under Heston, or SLV with a leverage grid, with a half-grid error estimate.
- **Found:** `heston_cos_price` at its default truncation (L = 10) is 1.4 % low on a 120 call with xi = 0.9; L = 20 agrees with the PDE within 1e-4: #471.
- Cost: 0.3 s at 200 x 100 x 100, 1.4 s at 400 x 200 x 200 on one core, line solves not batched; the GPU lot (G) is where batching goes.
- **The leverage's domain (#497, 2026-12-14).** The x domain was sized on sqrt(max(v0, theta) T) whatever the leverage, so where L > 1 the spot's vol L sqrt(v) outran it: QLSV (L = 0.01 S, BENCHOP-SLV A5) floored at -2.2e-4 at S0 = 125. The solver now reads the leverage at F(t) e^{-sd}, F(t), F(t) e^{+sd} for t = 0, T/2, T, and when its largest value there exceeds 1 widens the half-width by it, adding cells so that the node density (the same centers and alpha) is unchanged at every x: the cells grow with the J-length of the wider domain, J = sum_k alpha asinh((x - c_k)/alpha) (the maintainer's decision: widen with nodes, dx constant). A leverage of at most 1 changes nothing. QLSV S0 = 125 (2n x n x n): 5.0e-5, 4.7e-7, -9.6e-6 at n = 100, 200, 400 (was -2.9e-4, -2.2e-4, -2.3e-4), for 21 % more x cells (485 for 400); S0 = 100: -1.11e-4 -> -5.2e-5 at n = 200. A bounded skew, L = 1 + 0.5 tanh((100 - S)/20), against a 1600 x 400 x 400 reference, at n = 200: 4.3e-5 -> 4.6e-5 (S0 = 75), -8.3e-5 -> -8.0e-5 (100), -8.9e-5 -> -8.6e-5 (125), for 15 % more cells. Two other rules were measured and dropped: widening alpha with the domain (the cells by the width) degraded the skew at S0 = 75 to 1.1e-4, the center being coarser; keeping alpha and scaling the cells by the width ratio was more accurate (1.9e-5, -3.8e-5, -6.6e-5 on the skew; 7e-6 on QLSV S0 = 125) for 46 % to 72 % more cells.

## 13. Lot P4: SLV by PDE (2026-12-08)

- **Backward pricing** with the leverage: `solve_pde_2d`'s leverage hook (P3), the leverage read as the Monte Carlo reads it (`mc::leverage_staircase`, bilinear in S, a staircase in t), the time grid on its columns.
- **The forward Fokker-Planck solve as the exact adjoint** (`pde::solve_forward_2d`): node masses from a Dirac at (S0, v0), each step the transpose of a backward ADI step. Douglas first, then the **modified Craig-Sneyd step transposed stage by stage** (reverse accumulation through its six stages): with SPY's mixed term (rho xi = -1.17) Douglas is first order in time and the leverage error followed it (0.043 rms after 0.15 y at 200 steps a year, unstable at 400 x 200 cells); MCS brought it to 0.012 and stable. Mass and forward are conserved to rounding (every operator annihilates 1 and e^x, the v = 0 boundary's adjoint keeping the mass that reaches it, Feller or not), and sum p g equals the backward solve on the same plan to 1e-12 (`testSLVPDE`).
- **Leverage step by step** (§4.9): L^2(x_i) = sigma_Dupire^2(t_mid, S_i) sum_j p_ij / sum_j v_j p_ij from p(t_n) (the lag), E[v | x] regularised toward the mean where a node has no mass (1e-6 of the largest node mass), held in [1e-3, 5] as the particles'. **The lag, measured:** one corrector pass (the leverage re-read from the step's mid masses) changed the rms by under 0.01 and cost twice: the error was the time scheme's, not the lag's; the corrector stays an option (`corrector_iterations`), off.
- **Feller** (SPY's ratio 0.18): handled by the adjoint of the v = 0 boundary (the PDE itself) with v sinh-concentrated at 0 (alpha = V/500) and V = 5; no dampened equation or Lucic boundary was needed: mass is conserved to 1e-15 and the leverage converges. The choice the WP left open is made on that measurement.
- **Time grid: the square-root change** (Reisinger & Whitley 2012), t_k = T (k/N)^2. The error sits at the short end, where the density leaves its Dirac. On SPY (`benchmarks/slv_repricing.cpp`, calibrator=pde, priced by QE at 1/504 on 2^20 paths), SLV - surface rms: uniform steps 31 bp at 100 a year, 20 at 200, 8.4 at 400 (4.2 s); square-root change 9.7 bp at 80 a year (**0.86 s**, the default), 9.2 at 100 (1.1 s), 8.6 at 100 with 240 x 80 cells. The particles (50,000, GPU, production settings): 6.6 bp on seed 1, 9.3 on seed 2. **The PDE sits at the top of the particles' seed range, at 1.2 times their time on the CPU against their GPU, with no seed noise.**
- **Heston surface => leverage 1** (`testSLVPDE`, SPY's Heston): rms of L - 1 within two standard deviations 0.042 before 0.15 y and 0.017 after (the particles' test accepts 0.05); the call and the weekly up-and-out (H = 130) at 0.22 % and 0.54 % of Heston with the default, 0.07 % and 0.08 % at 200 uniform steps a year (the particles' test accepts 1.5 %, their seed noise is about 0.5 %). 0.2 s on that grid.
- **Leverage risks without seed noise:** the calibration is deterministic (the same bits twice); a bumped recalibration moves only with its input.
- **Exotics under the production Monte Carlo** (`benchmarks/slv_heston_exotics.cpp case=spy calibrator=pde`: SPY's Heston, its Dupire surface, the PDE leverage priced by QE at 1/504, 8 seeds x 2^18 paths, SLV - Heston): at 80 steps a year (the default) call +0.095 %, up-and-out +0.670 %, down-and-in +0.014 %, forward-start -0.035 %, cliquet +0.161 %; at 200 steps a year +0.031, +0.121, -0.015, -0.088, +0.095 %, every product within 0.12 %, tighter than the particles' seed spread at 50,000 (#454: -0.45 to +0.52 % across products and seeds), for about 2 s of CPU at SPY's horizon. If the site switches, 200 a year is the better trade; the under-a-second acceptance holds only for the default.
- **Particle count against the PDE (#454, 2026-12-15;** `benchmarks/slv_particle_sweep.py`, `benchmarks/results/2026-12-15-454-slv-particle-sweep.md`): 50k / 200k / 1M particles × 8 calibration seeds, production's step (1/504) for the calibration and the pricing, against the PDE at 80 and 200 steps a year. The seed noise falls as 1/√N (ATM call's seed sd 0.165 / 0.081 / 0.038 % of Heston; SPY vanillas' rms seed sd 3.8 / 2.1 / 1.1 bp), the bias does not: at 1M the up-and-out sits at −0.48 ± 0.02 % of Heston (PDE 200: +0.10 %), and SPY's vanillas beyond 1.1 years keep a +4 to +5 bp signed bias at every count (rms 8.7 bp at 1M against 1.6 for the PDE 200). Under half a year the rms is alike (12-14 bp on SPY), not the errors: the particles leave the at-the-money options 15 to 24 bp low up to 0.2 years at 50k and at 1M (the PDE 200 within ±2 bp after 0.1 years), while every calibrator shares a dip at z = +0.5 (−28 to −35 bp at three to four weeks, #645). Time on a V100: 0.41 / 0.55 / 1.18 s on a 1.1-year grid, 0.88 / 1.27 / 3.45 s on SPY's 4-year fixture; the PDE 1.3 s (80) and 3.6 s (200) on one CPU thread. **#380's one-year bias (−17 to −26 bp on SPY, −55 to −62 on the flat case) is a step mismatch**: its bench calibrated at 0.02 and priced at 1/252; with those settings the particles give the same −15 to −27 and −42 to −68 bp at 50k and at 1M, and within −2.5 to +6 (SPY) and ±9 bp (flat) when calibrated and priced at 1/504 as production does. More particles buy noise only: 1M would cut production's seed noise by 4.5 for about 2.6 s more per market and day (cached); the PDE at 200 steps removes the noise and has the smaller bias for about 3.6 s of CPU.
- `calibrate_slv_leverage_pde` (C++ and Python) returns the particles' `SLVLeverageGrid`: K the grid's spots S0 e^x, T the steps' ends.
- **Switched on the site on 2026-12-15 (#454), at 200 steps a year.** The maintainer kept the particles on 2026-12-08, then chose the PDE after #454's sweep (`benchmarks/results/2026-12-15-454-slv-particle-sweep.md`: the particles' seed noise falls as 1/sqrt(N) but their bias does not, the PDE at 200 a year has the smaller bias and no seed). `stochastic_vol.py` now keeps the leverage's own spot grid (`leverage_K_grid`, 201 nodes) with its time grid, and every SLV price passes both. Measured through the API's path (`price_script`, QE at 1/504, 262,144 Sobol paths, SLV minus local vol on the same paths, % of the local-vol price; production's data, `QM_OPTION_DATA=chain_iv`, `QM_VOL_SURFACE=essvi`), SPY 2026-12-04 / 2026-12-14:
  - 3 months to 1 year, strikes 0.9 to 1.1: particles -0.52 to +0.12 %, PDE -0.01 to +0.20 % (+-0.06 to 0.21);
  - **one month at the money: PDE +0.99 % / +0.60 % (about 17 / 12 implied-vol bp), particles -0.17 % / +0.03 %.** The PDE's short-end error (the density leaving its Dirac, §13 above) is the price of the switch (#652); 0.95 at one month +0.21 / +0.18 % against +0.20 / +0.10 %;
  - calibration 2.2 s on one CPU thread (4-year grid) against 2.7 to 8.5 s for 50,000 particles on the CPUs (machine under load) (the GPU when the server has one: 0.9 s);
  - on the legacy Yahoo surface (`QM_OPTION_DATA=legacy`, production's rollback), whose Heston violates Feller harder (2 kappa theta / xi^2 = 0.08), the PDE missed the 1-year ATM call by +1.7 % and the 1.1 strike by +5.4 % where the particles stayed within 0.7 %: #651.
  - The GPU pricing kernels' lookups on the new grid (201 x about 300 points against 100 x 800) were not timed here (the binding used had no CUDA backend); on the CPU the PDE's grid prices 10 to 17 % faster.
- **The one-month gap is the spot grid (#652, 2026-12-15).** The frozen fixture of #454 is production's 2026-12-04 market (same Heston, same 100 x 50 Dupire grid); the PDE was high at the short end in both, the particles only happened to sit near local vol at the money (on 2026-12-04 they are -15 bp at 31 days K = 1.025 and +17 bp at 1.05). The forward grid is sized on the surface's horizon (six standard deviations of sqrt(v T) at T = 4 years: +-2.8 in ln S, centre cell 0.0117), so a one-month density (sd about 0.04) spans four cells and E[v | S] is averaged over too wide a band where the leverage moves fastest (v0 = 0.041 against a local vol of 0.15 at the money, rho = -0.75). SLV minus local vol, implied-vol bp, 15 options of 19 to 60 days, strikes 0.95 to 1.05 (`price_script`, QE at 1/504, 262,144 Sobol paths):

  | | 2026-12-04 rms | ATM 19 / 31 / 56 d | 2026-12-14 rms | ATM 21 / 36 / 60 d | calibration |
  |---|---|---|---|---|---|
  | particles 50k | 10.9 | +4.7 / -3.9 / -5.4 | 5.1 | +0.1 / +1.3 / +1.8 | 2.5 s (CPU) |
  | PDE 200 cells | 16.7 | +29.3 / +19.4 / +8.2 | 12.0 | +15.6 / +10.7 / +6.0 | 2.3 s |
  | PDE 400 cells, kept on every 2nd node | 9.3 | +14.1 / +8.8 / +3.1 | 4.3 | +5.0 / +3.3 / +1.5 | 4.7 s |
  | PDE 400 cells, all nodes | 7.9 | +10.7 / +7.0 / +2.2 | 3.8 | +4.5 / +2.8 / +1.2 | 4.7 s |
  | PDE 800 cells, all nodes | 6.3 | +5.1 / +3.3 / +0.5 | 2.3 | +1.6 / +0.7 / -0.1 | 9.5 s |

  Neither more time steps (800 a year: +1.15 % against +0.99 % at one month) nor more variance cells (200: +0.95 %) move it. Beyond three months the 400-cell grid changes nothing (91 days to 3 years, strikes 0.9 to 1.1, within 2.5 bp of the 200-cell grid). The site calibrates on 400 cells and keeps the leverage on every second spot node (`SLV_PDE_X_INTERVALS`, `SLV_PDE_SPOT_STRIDE`): the 400-cell grid nests the 200-cell one, so prices read a grid of the same size (all 401 nodes made a one-year call 45 % slower on the CPU, 2.49 s against 1.72). Local vol's own error against the market is the same size at this end (+9.5 bp at 31 days ATM, +18.7 at 19 days on 2026-12-04) and is common to both. Not done: a spot grid concentrated on the short end instead of the horizon (`x_concentration` is not exposed to `SLVPdeCalibrationSettings`), which would give the 800-cell figures at 400 cells' cost. #651 (the legacy surface) has another cause: 200, 400 and 800 cells leave its one-year ATM call at +13 bp.

## 14. Lot G: the 2D ADI on the GPU (2026-12-08)

- `gpu::adi_backward_batch` (`src/gpu/pde_adi.cu`): a batch of problems sharing one operator, the shape of a strip of strikes for a smile or a calibration (`pde::solve_pde_2d_strip`, `on_gpu`). The CPU builds the operator (`SplitOperator::export_to`) and the Thomas factorisation of every line, once per distinct step size, with its own arithmetic; the GPU runs the same steps as `mcs_backward` and `douglas_backward` (modified Craig-Sneyd, Douglas theta = 1 for the damping half steps): one thread a line for the substitutions, the batch index fastest in memory, nothing reduced across threads. Memory from the pool (`device_alloc`), the batch split to half the free memory; CPU-only builds throw `GpuUnavailable`.
- **CPU = GPU:** within 6e-15 relative on every strike (the WP 26 tolerance is 1e-12); the same bits twice, and whatever the batch around a strike (`tests/gpu/testGpuPdeAdi.cpp`); within 2e-3 of COS (L = 24) under SPY's Heston.
- **Measured** (`qm_gpu_pde_adi_bench`, SPY's Heston, puts, one V100 against one core of the server, 2026-12-08): 64 strikes at 200 x 100 x 100, 9.60 s -> 0.100 s (x96); 256 strikes, 37.8 s -> 0.340 s (x111); 64 strikes at 400 x 200 x 200, 77.3 s -> 0.622 s (x124).
- **Where the GPU time goes** (nsys, 64 strikes): the line solves 76 % (x-lines 46 %, v-lines 29 %), the stencil stages 21 %. At 64 problems a line launch has 6,400 threads, too few to hide a V100's latency: the lead for small batches is a parallel cyclic reduction across a line, or cuSPARSE (`libraries.md`: not adopted, not measured).
- **Not done:** early exercise and knock-outs in the batch (the Ikonen-Toivanen projection is per problem and would fit the same kernels), a time-dependent leverage (SLV: the factorisations then change every step), the forward (Fokker-Planck) solve on the GPU, and wiring a strip into the API. The CPU calibration of P4 already runs in under a second.

## 15. Greeks by the adjoint of the 1D scheme (2026-12-13, #568)

Discretise, then differentiate (Homescu 2011; Capriotti, Jiang & Macrina 2015, §4.2), by hand and without a tape: the grid and the time steps are frozen, so the adjoint differentiates the very discrete price a bump on the same grid reprices.

- **Core** (`engines/pde/core/adjoint.hpp`, `march_adjoint` in `core/time_stepping.hpp`): each implicit solve reversed by the transposed tridiagonal system, each explicit half step by the transposed operator; the operator's adjoint handed to its provider per use (`IOperatorProvider::adjoint`). Early exercise through its active set: Brennan-Schwartz by reverse mode of the algorithm itself (every `max` on the branch it took), policy iteration on the reduced system of its converged policy, a Bermudan's projection by its mask. Knock-outs, the spot frame's drift and a dividend's jump of the values (`shift_values_adjoint`) reversed too. A cash dividend's jump (#566) reversed by the transposed interpolation at its ex-date (`cash_dividend_values_adjoint`, the argument's clamp at zero on the branch it took), its sensitivity to the forwards on both sides of the drop booked as two uses of the curve, and the American floor just before the drop by its mask.
- **1D solver** (`solve_pde_1d(..., PdeSensitivities1D *, const Grid1D *frozen_grid)`): the operator's adjoint mapped back to the coefficients (`build_operator_adjoint`, the upwinding switch frozen) and to the model (`IPdeModel1D::coefficients_adjoint`: sigma, the nodes of a `GridLocalVol` through its own Hermite weights, the spot's move through its slope), the curve's uses (payoff at F(T), floors, drift, DF(T)) as weighted sums: rho = sum ℓ(t) dV/d ln F(t) - sum t dV/d ln DF(t), dividend rho = -sum ℓ(t) dV/d ln F(t), with ℓ(t) = d ln F(t)/d mu (`ForwardCurve::carry_sensitivity`) for a shift of the carry mu = r - q. **Definition with cash dividends (#618, 2026-12-14): rho and dividend rho hold the cash amounts fixed**, the desk's convention: the forwards are rebuilt at the shifted rate or yield, F(t) = e^{mu t} (S0 - sum_{t_i <= t} D_i e^{-mu t_i}), so ℓ(t) = t + sum_{t_i <= t} t_i D_i e^{-mu t_i} / (S0 - sum_{t_i <= t} D_i e^{-mu t_i}) on the curve's pillars, interpolated as ln F is; without cash dividends ℓ(t) = t, the forwards' parallel shift F(t) e^{(dr - dq) t}. The bump oracle reprices on `ForwardCurve::shifted_fixed_cash` (a curve from `cash_dividend_forward_curve` rebuilt from its own rate, yield, ex-dates and amounts; `shifted` otherwise). The parallel shift had scaled each amount by e^{dmu t_d} with the forwards; on a 3 dividend at six months that rho is 1.3 % to 1.8 % off the exact integral's, the fixed-amount one within 6.2e-6 (`PDECashDividend.RhoHoldsTheCashAmountFixed`). `price_local_vol_pde` reports vega and rho from it; `PdeBumps::by_bumping` keeps the bumps, now repriced on the frozen grids. `PdeLocalVolInput::risk_report` returns rate, div and `lvol[i,j]` per surface node in `risks`.
- **Vecer** (`asian_vecer.cpp`): the same sweep on each Richardson grid; Z0 depends on r and q and moves the nodes, so their tangents dz/dZ0 come from the sinh map by implicit differentiation, and the operator, the payoff and the cubic read at Z0 are differentiated along them. Theta from the PDE at t = 0 (u_t = -sigma^2/2 (Q - z)^2 u_zz), the continuous average's reweighting T/(T + h) included. `greeks_by_bumping` keeps the 12 bumped solves as the oracle.
- **Measured** (`testPDEAdjoint`, against Richardson-extrapolated central bumps on the frozen grid): European calls and puts, TR-BDF2, a digital, barriers (continuous, 12 dates, a dividend jump), a cash dividend before expiry (European and American call, the amount held fixed; the floor's smoothing at the ex-date reversed too), local vol: vega, rho and dividend rho within 1e-10 to 5e-9 relative; the local-vol vega per node within 1.3e-9 on 35 bumped nodes of 65, the buckets summing to the parallel vega to 1e-12. Americans agree to 3e-9 once the bump is 1e-6: the discrete price is only piecewise smooth (a node entering or leaving the exercise region at some parameter value), and a 1e-4 vol step crosses enough of those kinks to move a central difference by 4e-5 relative; a 1 vol point bump, as `price_local_vol_pde` used, differs from the exact derivative by up to 1.7e-3 relative on wing vanillas. Vecer: vega, rho, dividend rho within 1e-8 of the layout's bumps; theta within 2e-8 of the bumped maturity (8.5e-7 where Z0 meets the kink).
- **Cost**: a local-vol call at 400 x 200, the fine solve 9.0 ms, with all its greeks 31.9 ms (3.5x, whatever the 65 surface nodes); the operator now keeps its last two builds, which makes the local-vol forward solve itself about a quarter faster, bit for bit. Vecer on 252 fixings: 32 ms for the price, 95 ms with every greek (222 ms by the bumps); 12 fixings: 12, 32 and 85 ms.
- **Not done**: the 2D ADI's adjoint (Heston, SLV: #614, done since, §16); rho per curve pillar and the vega per Dupire input quote (the sensitivities are there per use of the curve and per node; mapping them through `log_forward_weights` and the calibration is the next step); `PDEEngine1D` (the registry's vanilla, digital and barrier routes) still reports no vega or rho, as before.

## 16. Greeks by the adjoint of the 2D ADI scheme (2026-12-14, #614)

The same discipline as §15 on `solve_pde_2d`: the grids and time steps frozen, the adjoint differentiates the discrete price that a bump on the same grids reprices.

- **Sweep** (`solve_pde_2d(..., PdeSensitivities2D *, const PdeGrid2D *frozen_grid)`): each step of the forward march is taped (its input, and an American's multiplier); the sweep runs them in reverse, each ADI step (Douglas, Craig-Sneyd, modified Craig-Sneyd, Hundsdorfer-Verwer) by reverse accumulation through its stages: every line solve (I - theta dt A_k) x = r transposed (r_bar = (I - theta dt A_k)^-T x_bar, A_k_bar += theta dt r_bar x^T), every explicit application A_k w by A_k^T and A_k_bar += out_bar w^T, the 9-point mixed term on its stencil. Ikonen-Toivanen's split after each American step reversed on the branches its two `max` took, the multiplier carried as a second state; a Bermudan's projection by its mask; knock-outs, the spot frame's drift per segment and a dividend's jump of the values (`shift_values_adjoint`, line by line) as in 1D. A step's stages are kept while the tape stays under 256 MB (the default 200 x 100 x 100 grid fits), and replayed from the step's input beyond.
- **Parameters**: A2 is the same matrix on every x line, so its adjoint is one tridiagonal summed over the lines, mapped to kappa, theta, xi through `build_A2`'s formulas on the upwinding branch it took (the v = 0 row kappa theta, the v_max ghost row); the mixed term's adjoint per node to rho and xi (rho xi L v); A1's, when a leverage or the spot frame's drift needs it, through `build_operator_adjoint` to a = L^2 v / 2 and b, then dV/dL per x node at the step's leverage time. v0 enters only through the read point: the value is read at v0 by the quadratic through the v anchor and its two neighbours (the node when v0 is on it, as when the grid is built), so dV/dv0 is that quadratic's slope, the grid's `dv0` as before.
- **Curve**: DF(T) at the read, the payoff at F(T) (central difference of the cell averages, the kinks moving), the floors (DF(t)/DF(T) and F(t), as in 1D), the spot frame's drift and jumps, and, with a leverage in the forward's frame, L(t, F(t) e^x) through a central difference of the hook in ln S: rho = sum t dV/d ln F(t) - sum t dV/d ln DF(t), dividend rho = -sum t dV/d ln F(t).
- **Leverage nodes**: `PdeModel2D::leverage_adjoint` maps dV/dL on the x nodes to the leverage's own parameters; `set_staircase_leverage` (now what `price_pde_stoch_vol` uses) sets the Monte Carlo's staircase (linear in K, the column before t, floored at 1e-4) with its adjoint, so dV/dL comes per (K, T) node.
- **Adapter**: `price_pde_stoch_vol` with `product.compute_greeks` and `product.risk_report` returns, times the notional, `v0`, `kappa`, `theta`, `xi`, `rho`, `rate`, `div` and, for SLV, `lev[i,j]` per node in `risks`, from the fine solve; the price is unchanged and nothing else moves without the report. No API change.
- **Measured** (`testPDEAdjoint2D`, against Richardson-extrapolated central bumps on the frozen grids, 80 x 40 x 40, Feller violated): Heston calls and puts, the four schemes, an up-and-out on a curve of pillars, the same with a 3 % proportional dividend, a continuous double knock-out with a rebate, an SLV call on a 5 x 3 staircase: v0, kappa, theta, xi, rho, rate and div within 1.5e-14 to 2.4e-9 relative, the 15 leverage nodes within 5.2e-10 (the last date column exactly 0: the staircase never reads it). Early exercise needs the 1 % step, as in 1D: at a theta step of 1e-4 the Bermudan's central difference is 1.3e-4 off, at 1e-6 it agrees to 1.6e-10; the American and the Bermudan then agree within 5.5e-9. Call-put parity holds in the greeks: the model's sensitivities of a call and a put agree to 1e-10, the curve's differ by those of DF (F - K).
- **Cost** (the thread's CPU clock, best of five, 200 x 100 x 100, the server under load): Heston 161 ms for the price, 429 ms with every greek (2.7x); SLV 221 and 682 ms (3.1x), whatever the number of leverage nodes; at 400 x 200 x 200, where the stages outgrow the budget, 2.6x and 3.0x. Keeping the stages saves the replay: 3.7 to 3.8x without. Under heavy load on the memory bus the ratio reached 4.4x; the test prints it and does not assert it.
- **Not done**: the leverage's sensitivity in the spot frame to the curve is nil by construction (L reads S0 e^x there); rho per curve pillar; the SLV calibration's own adjoint (dV per local-vol node through the Fokker-Planck calibration, `solve_forward_2d`), which would turn dV/dL into a vega per Dupire node.
