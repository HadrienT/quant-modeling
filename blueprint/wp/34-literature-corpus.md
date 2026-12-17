# WP 34 — Literature reference corpus: published values and identities as tests

| | |
|---|---|
| **Status** | *In progress* (2026-12-10). Lot 0: corpus format, the C++ runner `testLiteratureCorpus` and the migration of the 64 literature cases of AgenticEnv (Hull 11e, Longstaff-Schwartz 2001) done; the 5 trinomial and PDE cases flagged for #410 and #411 pass since those fixes and lost the flag. qmharness reads the corpus from the repo (AgenticEnv PR #113). Lot 1 (model-free identities) done: `testModelFreeIdentities` checks Merton's bounds, parity, strike convexity and homogeneity on the analytic, CRR, trinomial, PDE and Monte Carlo engines, Reiss-Wystup, Breeden-Litzenberger, the Black-Scholes PDE residual of vanilla, digital and barrier prices, and the Black-76 and Bachelier implied-vol round trips. It found no discrepancy. Its Black-76 round trip, which Newton from 0.2 met only to 1e-10 · F / vega, now runs on Jäckel's Let's Be Rational (#483): every invertible point within 2 eps (sigma + price / vega) of a 50-digit oracle, NaN only where the time value is lost under one ulp of the price, 2.3 times faster than the old solver. The trinomial tree satisfied parity only to its discretisation error, because it matched the log-price moments rather than the forward; since #484 it matches the forward exactly and parity holds to 1e-13. Lot 2 (Americans) done: an independent oracle written from Andersen-Lake-Offengenden 2016 (`tests/support/american_put_alo.hpp`) reproduces the paper's Tables 2 and 3 to their last digit, and holds the engines in `testAmericanOracle`. It found that Longstaff-Schwartz's "finite difference" column is low by up to 0.0087 (the 0.01 band of those corpus cases is the reference's, not the engines'), that Ju 1998's 40 TRUE values are good to 3e-4 (pinned in `ju_1998.yaml`), and measured the engines: PDE 3.6e-5 at 1000 x 1000 (order ~2), CRR 4.7e-4 and trinomial 9.7e-4 at 2000 steps (order one, oscillating), LSM 2 to 6 standard errors low (Bermudan and policy bias). Issues #486 (an ALO engine) and #484 (trinomial) hold what the papers announce better. #488 is done: an opt-in Andersen-Broadie dual bound of the LSM rule (`engines/mc/lsm_dual.hpp`, `PricingSettings::lsm_dual_paths`, off by default) brackets the exact Bermudan and the American on all 20 Longstaff-Schwartz puts (gap 0.007 to 0.096 with 1000 x 500 paths, about 11 to 43 s a row on 8 threads, `qm_lsm_dual_bench`); an exact Bermudan oracle (`tests/support/bermudan_put.hpp`) shows the 50-date Bermudan 0.003 to 0.009 below the American, the rest of the LSM's shortfall being its rule. The exercise-frequency Richardson extrapolation removes the Bermudan gap on exact Bermudans (to 1.5 %) but not on LSM prices (within 2 s.e. of the American on 12 of 20 rows: the rule's shortfall does not fall with more dates), so it is not exposed. #487 is done: the binomial engine also builds Leisen-Reimer and BBSR lattices, and BBSR is the American default (4.1e-4 at 250 steps against CRR's 5.5e-4 at 2000, its error falling on all 20 puts); Leisen-Reimer only halves CRR's error on these Americans, not the 9-10x of its paper, though it is of order 2 on Europeans. The corpus runner now prints and records how much of its tolerance each case uses. Not done in lot 2: the Broadie-Detemple grid, BENCHOP problem 1, Ju's deltas (Table 5) and the perpetual limit, left for a later pass with the Greeks. Lot 3 (barriers, digitals, lookbacks) done: two oracles written from the papers, `tests/support/discrete_barrier_oracle.hpp` (discrete single barriers by a density recursion, 1e-9 against Fusai-Abrahams-Sgarra 2006's ten digits) and `tests/support/lookback_oracle.hpp` (Goldman-Sosin-Gatto and Conze-Viswanathan closed forms, discrete lookbacks by the Lindley recursion, 5e-6 against Broadie-Glasserman-Kou 1999 Table 3), hold the engines in `testBarrierLookbackLiterature`. Findings in the papers, each confirmed by an independent recomputation: Fusai et al. Table III's footnote gives sigma = 0.1 where its source (Fusai-Recchioni 2007) and a Monte Carlo say 0.2; their continuity-correction column uses beta = 0.5826, the library the exact -zeta(1/2)/sqrt(2 pi); BGK 1997's "True" column is good to 1e-3; BGK 1999 Table 4 is good to 1.5e-4 with one row 5.9e-4 off, and its Table 2 "analytic" value 1.1e-6 low; Conze-Viswanathan Table II prints 18.92 for 18.926. Engines: Monte Carlo on dates within 2 standard errors of the exact discrete barrier and lookback prices; the PDE at second order in space but dominated by its time steps per monitoring interval (#489, fixed: at least 32 steps an interval and a grid concentrated at the barrier, so the registry's defaults hold Fusai's rows to 1.3e-4 where they left up to 2.8e-2); the Analytic discrete barrier was the BGK shift, up to 16 % off near the spot (#490), and is now an exact backward quadrature of the transition density (`engines/analytic/discrete_barrier.hpp`), on every Fusai row to 6e-11 and the oracle to 1e-7 on all sixteen kinds of contract; the PDE digital beats Pooley-Vetzal-Forsyth (1.8e-6 at 400 cells against their 7e-6 at 641) with exact delta and gamma, and the Analytic digital, which returned no greeks, has its closed-form ones since #491. The Hull lookback corpus cases now pin the exact discrete prices at 1095 dates with a 3.5-standard-error tolerance (was 0.02, about 20). Not done in lot 3: Carr-Lee put-call symmetry and BENCHOP's barrier problem, left for the pass with the Greeks; there is no double-barrier engine outside the PDE, whose Kunitomo-Ikeda and Fusai double knock-out tests pass. Lot 4 (Asians) done: an oracle written from Vecer 2001-2002, `tests/support/asian_vecer_oracle.hpp` (the one-dimensional PDE of the replicating strategy, continuous or on any fixing dates, with dividends, Richardson in space), reproduces Linetsky 2004's ten decimals to 2.2e-10 and all 15 cells of Cerny-Kyriakou 2011 Table 3 within their seven-decimal rounding, and holds the engines in `testAsianLiterature`. Finding in the papers: Cerny-Kyriakou's Table 3 states neither the rate nor whether S0 counts in the average; the oracle identifies r = 0.1 and 51 points, S0 included (other conventions miss by more than 0.1). Engines: the Monte Carlo (arithmetic with a geometric control, geometric, and local vol on a flat surface) within 1.4 standard errors of the exact discrete prices on its round(252 T) dates; the Analytic geometric price is the Kemna-Vorst closed form to 1e-12, and its five greeks, once wrong (delta 0.547 for 0.528, rho 66.6 for 27.0), differentiate it since #492; the Analytic arithmetic engine is Turnbull-Wakeman, 0.12 % to 2.6 % too high on Linetsky's cases; since #493 it is kept as a labelled approximation, and the default of `POST /price/option/asian` is a PDE engine written from Vecer (2001, 2002) in the library (`engines/pde/asian_vecer.hpp`), on the Monte Carlo's own fixing dates: Linetsky to 7e-10, Cerny-Kyriakou within their seven decimals, the oracle on the round(252 T) dates to 2.3e-9 relative, about 20 ms a price and 200 ms with its five greeks, checked against central differences of the oracle and by put-call parity. Hull Example 26.3 (5.62) is Turnbull-Wakeman itself; the exact price is 5.5616. Not done in lot 4: geometric Asians under Heston (Kim et al. 2016: no Heston Asian engine in the registry), Rogers-Shi and Curran bounds (the exact oracle makes them redundant as checks). Lot 5 (Heston) done: an oracle written from Lewis 2001 with the little-trap characteristic function (`tests/support/heston_lewis_oracle.hpp`, adaptive Gauss-Kronrod) reproduces Lewis's 18-digit reference prices to 3e-14 and holds the engines in `testHestonLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: Lewis's prices, known only through QuantLib's transcription, are right to 1.5e-17; Kahl-Jaeckel's 4.95212 % is 4.9521147 % (good to their 1e-6 integration tolerance); Fang-Oosterlee's T = 1 value 5.785155435 is good to 6e-10, their T = 10 value 22.318945791474590 is 3.2e-10 off (Carr-Madan noise), and the 5.785155450 later papers quote is 1.9e-8 off; BENCHOP prints problem 4's parameters but not its reference prices (recomputed). Identities: xi -> 0 is Black-Scholes on the integrated variance at the theoretical orders (O(rho xi), O(xi^2) at rho = 0); put-call symmetry holds at rho = 0 and zero carry, and fails otherwise. Engines: COS on a wide range (L = 30, N = 2048) equals the oracle to 1.2e-10 on all 12 cases, and since #471 so does its default: the range is Fang-Oosterlee's (49), L sqrt(c2 + sqrt(c4)) with L = 14 and c4 by finite differences, and N doubles from 160 until the characteristic function's tail is below 1e-12, so all 12 cases hold 1e-10 (the old L = 10 on sqrt(c2) missed Fang-Oosterlee's own case by 3.0e-4 and Kahl-Jaeckel's by 2.1e-4); the 2D PDE meets BENCHOP's 1e-4 target at 400 x 200 x 200 (1.4e-5); QE Monte Carlo and the site's scripted Monte Carlo (QE, 64 steps a year) within 2 standard errors, the scripted Euler of the adjoint runs too; the 16-batch RQMC standard error is noisy, its z tails heavier than Gaussian (#494). Not done in lot 5: Hull-White and Romano-Touzi mixing (conditional Monte Carlo), Carr-Madan (no such engine), Heston digitals (P2). Lot 6 (jumps) done: oracles written from the papers, `tests/support/jump_diffusion_oracle.hpp` (Merton's Poisson series with its delta and gamma, the digital, and Lewis's Fourier integral for Merton, Kou and Bates on `tests/support/lewis_fourier.hpp`, now shared with lot 5's Heston oracle), hold the three jump models in `testJumpLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: d'Halluin-Forsyth-Vetzal 2005's eleven Merton "exact" values (call, put, digital put) and three Kou calls are right to six decimals (their own PDE stops 3.4e-5 short on Kou); Patel-Mehra 2018 Table 2 is right except the gamma at S = 100, truncated (0.048825 for 0.0488257); Kou 2002's footnote value 9.14732 is right; BENCHOP problem 5 prints parameters only (recomputed), and its formula (A13) equals the lambda (1 + k) series to 1e-31. Identities: Merton series = Fourier to 1e-11; lambda = 0 is Black-Scholes; Kou with eta1, eta2 -> infinity tends to Black-Scholes at order 1/eta^2; Bates with xi -> 0 is Merton at O(rho xi), O(xi^2) at rho = 0. Engines: Merton Monte Carlo (exact steps) within 1.6 standard errors of all eight cases and its AAD delta matches Patel-Mehra's; Kou Monte Carlo within 1.5 standard errors of the published cases, and its AAD jump_prob_up risk is exact (the inverse CDF is continuous at the side boundary); Bates Monte Carlo (full-truncation Euler, 1/50) within 1 standard error of the oracle. Discrepancies: the AAD jump_intensity risk of the three jump models missed the jump count, 25.9 for 16.4 on BENCHOP problem 5; since #495 the first-order adjoint engines add the count's likelihood-ratio score, and the risk is within 0.7 standard errors of the oracle's central difference on Merton, Kou and Bates (the second-order engine refuses a jump model); the Kou model applied at most 10 jumps per step and prices a European in one step, so at lambda T = 7 its spot was no longer a martingale (99.799 for 100); since #496 the budget is sized so that P(N > budget) < 1e-16, and the mean is 100.017 (se 0.04). Not done in lot 6: Kou-Wang 2004's American, lookback and up-and-in tables and the American puts of d'Halluin et al. and Patel-Mehra (no jump engine for early exercise or continuous monitoring), Petrella-Kou 2004 (not fetched), Haug's Merton grid (not in the kbase), Kou's Hh closed form (the 40-digit Fourier recomputation and Kou's own value stand in for it). Lot 7 (local vol and SLV) done: `testLocalVolLiterature` holds the library to BENCHOP-SLV (von Sydow et al. 2019, tables A3-A6: Heston and QLSV calls and continuous double no-touch, Feller violated). The reference values are read from the journal article's text layer and ingested in the kbase (`von-sydow-et-al-2019-benchopslv-article`, AgenticEnv PR #115). QLSV is the library's SLV with leverage 0.01 S, and the leverage grid represents it exactly on two strike nodes. Findings in the papers: A3 is right to 3e-14 (Lewis). QLSV's spot is a strict local martingale (vol 0.01 S^2 sqrt(v); E[S_T] = 124.75 for S0 = 125), so the A5 calls are the parity value P + S0 - K, which every PDE with a linear far boundary computes, and not E[(S_T - K)+]: the Monte Carlo call sits 0.24 below A5, by the martingale defect, while the puts agree. Identities: SLV with a constant leverage c is Heston with (c^2 v0, kappa, c^2 theta, c xi, rho) (PDE within 4.3e-5 relative, Monte Carlo within 0.2 standard error). Gyongy's round trip (Dupire's formula on exact Heston prices, then the library's 1D local-vol PDE) gives Heston back to 2.1e-5 at the money and 1.1e-3 in the wings; a coarse grid gave 0.036. Black-Scholes as a flat surface was already covered by `LocalVolMC.FlatSurfaceMatchesBSCall` and `DupireFromSVI.RecoversTheConstantVolatilityOfAFlatSurface`. Engines: the 2D PDE at the production grid (400 x 200 x 200) meets all twelve cases within 3.2e-4 on calls and 6.7e-5 on double no-touch, except the QLSV call at S0 = 125 (since #497, which sizes the x domain by the leverage: every call within 7.7e-5, the QLSV call at S0 = 125 included, and the double no-touch within 8.4e-5, A4 at S0 = 125). The SLV Monte Carlo (QE, 1/100) is within 1.2 standard errors on the Heston calls, and within 0.7 on the QLSV puts at 1/400. Discrepancies: the 2D PDE's x domain ignores the leverage, so the QLSV call at S0 = 125 floors at -2.22e-4 until the domain widens (#497, pinned; since #497 the domain widens by the leverage on the body of the distribution, with cells added at the same spacing, and that call is within 4.7e-7 at the default grid (-9.6e-6 at 800 x 400 x 400), the calls within 7.7e-5 and their tolerance down from 2e-4 to 1e-4 (`QlsvCallConvergesOnTheLeveragedDomain`; WP 33 §12). The PDE converged at first order in v when Feller is violated; since #498 the v grid's sinh concentration tightens by min(1, nu)^(3/2), nu = 2 kappa theta / xi^2, which restores second order and cuts the A3 ATM call's error at the default grid from 2.9e-4 to 7.7e-5, and the call tolerance from 5e-4 to 2e-4 (#498). Not done in lot 7: the double no-touch by Monte Carlo (continuous monitoring: survival bridges run only under Black-Scholes and local vol, and the daily knock-out bias is #467), the scripted SLV route, and calibrated SLVs (already tested in `testSLVPDE` and `testSLVHestonExotics`). Lot 8 (SABR, CEV, Bachelier, rough Bergomi) done: two oracles written from the papers, `tests/support/sabr_oracle.hpp`, hold the library in `testSABRLiterature`: Antonov-Spector 2012's exact SABR price at rho = 0 (a two-dimensional integral, 10 ms) and Cox-Schroder's CEV price (Poisson sums of incomplete gamma functions), both with the forward absorbed at 0 and both backed by a 40-digit mpmath recomputation. Published values: BENCHOP-SLV problem 1 (tables A1 and A2, from the article's text layer). Antonov-Spector reproduces set I (rho = 0, T = 2), which BENCHOP computed by another exact formula, to 2e-16. Set II (rho = -0.6, T = 10) is an ADI value with no independent route. Identities: CEV at beta = 0 is the absorbed Bachelier, by reflection (3e-16). SABR tends to CEV at O(nu^2). Hagan 2002's implied vol is exact to O(T^2): against the exact price its vol error falls by 4.2 to 4.4 when T halves, and the same holds against CEV at nu = 0. At beta = 0 Hagan's formula is the Bachelier price without the boundary (Choi et al. 2022), to better than O(T^2). Schachermayer-Teichmann's at-the-money bound holds, and the gap follows the series of Phi to x^6. Rough Bergomi: E[V_t] = xi0(t), flat or on a curve, read through the log contract (0.1 standard error). At H -> 1/2 and rho = 0 the hybrid engine equals Hull-White mixing on our own lognormal variance (0.5 standard error). The hybrid scheme's own variance of W^alpha falls 0.05 % short of t^(2H), so E[V_T] is 0.1 % low, below any test's resolution. The discretised spot is a martingale step by step whatever rho, so Gassiat's martingale condition cannot show in the engine. Engines: the arbitrage-free PDE at nu = 0 is CEV at second order (3.7e-6 at 400 points). Discrepancies: Hagan 2002 and the arbitrage-free PDE carry their asymptotic error onto BENCHOP. That is +1.9 % to +2.4 % (Hagan) and +1.6 % to +2.1 % (PDE, converged in its grid) on set I, and +17 % to +36 % and +8 % to +20 % on set II. The library had no accurate SABR pricer at long maturities (#500, gaps pinned); since #500 it solves SABR by its 2D PDE in (F, ln alpha) (BENCHOP-SLV set I within 0.73 bp of vol, the exact rho = 0 price within 0.8 bp at 10 and 20 years, Antonov-Spector's Monte Carlo within 9 bp), and since #632 that PDE is a registry pricer (forward option, SABR, PDE) shown on the Rates page next to Hagan's swaption price, with a warning past 5 bp of lognormal vol between them; since #632's second part, our own GPU Monte Carlo of the 18 Antonov-Spector tables (2e7 paths a table, the call through the put and parity, standard errors 0.5 to 1.4 bp of vol, `qm_sabr_antonov_spector_mc_bench`) puts the paper's values outside 3 of its standard errors in 13 of 54, by up to 7.8 bp (table 1 at K = 0.4 6.6 bp below, table 18 at K = 1.6 7.8 bp above, both repeated on independent seeds), while the PDE is within 2.9 bp of it everywhere: the residuals are the paper's Monte Carlo, and `testSABRLiterature` holds the PDE to our Monte Carlo at 1 bp + 3 standard errors (the paper's tables keep 10 bp). A PDE-above-MC gap of 1.5 to 2.9 bp at beta = 0.3, rho = -0.8, T = 20, seen on independent seeds and at half the step, is #690. The PDE's profile (#632): 85 to 61 ms per strike with the same bits (the x-line solves four lines at a time, the mixed term's x-derivatives once per row, fused passes); at rho = 0 the y direction dominates its error, at rho != 0 the default grid is balanced, so the two-scale x grid #632 proposed has no cheap gain and was not made. The SABR Monte Carlo's Euler step on the forward, floored at 0, was biased high at first order in the step: +0.42 % on set I and +3.6 % to +4.0 % on set II at the default 1/50, 5 to 8 standard errors (#499). It now steps the forward conditionally on the vol path, by the exact absorbed-CEV transition (a Bessel process in F^(1-beta), its distribution function inverted on one gaussian): exact at rho = 0 up to the trapezoid on the integrated variance, within 3 standard errors of both sets at the default step; at rho != 0 the correlation shift leaves a first-order error, +1.9e-4 (+0.4 %) on set II at 1/50. The step costs about 0.55 µs against 0.03 µs for Euler (15 s for the largest distribution of `/simulation`, 20k paths over 5 years). The maintainer decided on 2026-12-13 to keep the most accurate scheme on the CPU, as the oracle, and to seek performance on the GPU (#600). The bias at rho != 0 is gone since #601 (a Strang split of the correlation shift: +1.6e-6 at the money of set II at 1/50, std error 1.6e-5 on 64M GPU paths, where the Lie split left +1.9e-4); since #602 `simulate_sabr_paths` (the `/simulation` page's paths) takes the same step. `SABRSimModel.AtmPriceMatchesHaganBlack76` passes only through its 0.3 absolute band, which hides this bias. Not done in lot 8: the Antonov-Spector tables (Monte Carlo values to two decimals of vol at rho != 0, soft references at most), Bergomi 2005's values (two-factor model, not in the library), rough Bergomi below H = 1/2 against an exact Cholesky simulation of W^alpha, and the CEV Monte Carlo at beta = 0. The scripted route has no SABR model. Lot 9 (multi-asset and quanto) done: oracles written from the papers, `tests/support/multi_asset_oracle.hpp`, hold the library in `testMultiAssetLiterature`: Margrabe, Stulz's min and max (bivariate normal, and an independent integration over one asset), spreads of up to three assets by conditional Black and nested Gauss-Kronrod, baskets of any size by Choi 2018's rotation (exact in the first factor, Gauss-Hermite on the rest), and Deelstra-Liinev-Vanmaele 2004's comonotonic upper and conditional lower bounds. Published values: Choi 2018 tables 4-9 (Dempster-Hong spread, a correlation sweep, Krekel's four-asset basket over strike, correlation and volatility, the G-7 basket) to their seven decimals, Li-Zhou-Deng 2010's three-asset spreads to four decimals, Deelstra et al.'s 24 LBFA1 lower bounds to four decimals; BENCHOP problem 6 is Margrabe. Since #502 the library has its own analytic engine for these (`engines/analytic/multi_asset.hpp`, a separate implementation the oracles hold): Margrabe, Stulz's calls and puts on the min and max through Genz 2004's bivariate normal (within 1e-14 of the oracle's integral), and any basket or spread by Choi's rotation, every real crossing of the strike found in the first factor, adaptive Gauss-Hermite on the rest; it meets every published value above, Choi's G-7 basket in 0.2 to 1 s. Since #606 it also prices calls and puts on the min or the max of three assets (Johnson 1987, a trivariate normal by Plackett's reduction as Genz 2004, within 3e-16 of the oracle's integration), meets Boyle-Tse 1990's Johnson values (Tables 2-7) to half a unit of their third decimal but for two printed values off by 0.9e-3 and 1.0e-3 where the oracle agrees with the engine, and the Pricing page offers Analytic for the basket call, the outperformance option and the three-asset worst-of and best-of calls (each asset at its smile's vol at k x its spot, deltas and vegas by bumps). Findings in the papers: Li-Zhou-Deng's text gives sigma = 0.5 for the three-asset table, which only sigma = 0.6 reproduces; Deelstra et al. print LBFA1 = 11.3112 for 11.3113 once, and their two-decimal Monte Carlo column is off by up to 0.033, four values below their own lower bound. Krekel's correlation and volatility sweeps need 35 Gauss-Hermite nodes a dimension to reach Choi's seven decimals (17 miss by 2e-5). Identities: min + max = the two vanillas, the puts by parity, the spread at K = 0 is Margrabe, lower <= exact <= upper and all three equal at rho = 1, one asset is Black-Scholes, the quanto at rho = 0 is Black on the foreign forward and its calls minus puts a quanto forward. Engines: the basket Monte Carlo (script route) within 3 standard errors on every published case, BENCHOP problem 6, one asset and perfect correlation; worst-of and best-of calls and puts within 3 standard errors of Stulz; the quanto Monte Carlo engine and a simulation on the two domestic tradables X and S X both match the analytic quanto. No library discrepancy. Issues opened: the analytic quanto rejected fx_vol = 0 and vol = 0, two valid limits (fixed in #501, with the Black-Scholes engine's sigma = 0 limit, NaN before); the library prices baskets, spreads and rainbows only by Monte Carlo, where Choi, Margrabe and Stulz give exact prices (#502). Not done in lot 9: Krekel et al. 2004's own tables (not in the kbase), Hurd-Zhou 2010's Fourier spreads under stochastic vol and variance gamma (no such model for two assets), Deelstra et al.'s Table 3 (its strike is not printed), and Kirk's approximation (not in the library). Lot 10 (variance and volatility swaps) done: an oracle written from the papers, `tests/support/variance_swap_oracle.hpp`, holds the library in `testVolDerivativesLiterature`: exact discrete variance strikes under Black-Scholes, Heston and Bates from the moments of the variance (integrated on the triangle u <= w, where the covariance kinks; Choi-Kwok 2023 eq. 49 to 1e-17), and volatility strikes by the Laplace transform of the realised variance, E sqrt(V) = (1 / 2 sqrt(pi)) int (1 - L(s)) s^(-3/2) ds (fixed Gauss-Legendre panels with an analytic tail; continuous Heston, Merton and Bates, discrete Black-Scholes with log-normal jumps). Published values: Broadie-Jain 2008 Tables 3, 5 and 6 and the VIX of eq. 6.4, Demeterfi-Derman-Kamal-Zou 1999 Tables 1 and 2. Findings in the papers: Broadie-Jain's Table 5 has five misprints, each recomputed two ways (Black-Scholes weekly and daily variance strikes 13.33 and 13.27 for 13.393 and 13.287, the monthly volatility strike 13.54 for 13.582, J weekly 13.39 for 13.402, J monthly volatility 12.80 for 12.831; the printed Black-Scholes daily volatility strike exceeds sqrt(K_var), against Jensen). Their SVJ values follow from a jump mean a = -0.1389, not the printed -0.12 (13.056 % continuous instead of 13.261 %); with it the volatility strike, the VIX and Table 6 come out without further fitting, but the monthly discrete strike prints 14.06 % where the paper's own Table 3 has 13.891 and the oracle 13.909 (a Monte Carlo of the model: 13.902 +- 0.11). DDKZ Table 1 uses T = 90 / 365, not the T = 0.25 the text states (419.8671 to 5e-5); its Table 2 exact column is right without skew and wrong with it: it lands on the paper's own approximation Sigma0^2 (1 + 3 T b^2) instead of the replication (30.12 for 30.22 and 33.45 for 32.33 at b = 0.1 and 0.3). Identities: the discrete strike tends to the continuous one at order 1 / n (Broadie-Jain Prop. 4.2); the log contract replicated from the library's COS Heston prices is the expected variance to 5e-15; at rho = 0 the ATM-forward implied vol <= the volatility strike <= sqrt(K_var). Engines: the Black-Scholes variance swap Monte Carlo within 3 standard errors on its schedule (daily, monthly, with a dividend), the volatility swap Monte Carlo against the exact discrete Laplace value, the site's scripted Heston Monte Carlo (QE, `realised_swap`, on the GPU) within 3 standard errors of Broadie-Jain's SV strike monthly, weekly and daily at 252 steps a year. Discrepancies: the Analytic Black-Scholes variance swap priced the continuous strike sigma^2 whatever its observation dates, while the Monte Carlo prices the schedule (#504, fixed: it adds sum mu^2 dt_i^2 / T, exact for any schedule); the scripted Heston QE carries a step bias on realised variance, -1.3e-6 (8e-5 relative, 4 standard errors at 4 million paths) at the site's 64 steps a year (#505, pinned with its series; two corrections tried and not adopted, section 8). Not done in lot 10: discrete Heston and SVJ volatility strikes (Monte Carlo only, no Laplace route for the discrete Heston sum) and DDKZ Table 3 (delta skew). The J, SV and SVJ engines came with #506: analytic variance swaps (discrete and continuous) under Heston, Bates and Merton, volatility swaps under Black-Scholes and Merton (discrete and continuous) and Heston and Bates (continuous), written apart from the oracle (the moments of v in closed form, a trapezoidal rule in log u on the transform); every Broadie-Jain value above is now the engine's, within 1e-13 (variance) and 1e-12 (volatility) of the oracle, Choi-Kwok to 1e-14, and a Merton Monte Carlo of the templates within 3 standard errors. Found then: the oracle's discrete jump volatility strike lost 1.5e-9 to the rounding of 1 - sum p_k near s = 0 (fixed; checked at 40 digits). Lot 11 (rates and hybrids) done: an oracle written from the papers, `tests/support/short_rate_oracle.hpp`, holds the library in `testRatesLiterature`. It covers CIR bond options through the non-central chi-square CDF (Cox-Ingersoll-Ross 1985, Brigo-Mercurio eq. 3.78), summed from the Poisson mode so that short expiries do not underflow, and coupon-bond options by Jamshidian's decomposition. It also covers Vasicek's bond with ln A as a series, stable down to the Ho-Lee limit a = 0; Henrard 2009's exact Hull-White swaption (Theorem 2) and his corrector approximation (Theorem 4); Black-Scholes under Hull-White rates (Rabinovitch 1989 after Merton 1973); and Heston-Hull-White at zero rate correlations, by Lewis's integral. A 40-digit mpmath recomputation backs every value; for CIR it uses a second route, the payoff integrated against the T-forward density. Published values: Fusai-Roncoroni 2008 Table 6.25 (CIR coupon-bond options, to all eight digits); Hull-White 1990 Tables 1 and 2, CIR rows (bond options and caps, two decimals, page images re-read); Rabinovitch 1989 Table 1 (all 28 prices); Hull-White 1996 Exhibit 10 (1.8093, on the DM curve of Exhibit 3, which needs 3 x 365 and 9 x 365 days); BENCHOP-SLV Table A7 (to 1e-11). Findings in the papers: Fusai-Roncoroni's Table 5.16 has no exact column (its PDE is off by up to 1.1e-3, Sankaran's approximation by up to 3.2e-2). Hull-White 1990's CIR values run a few 1e-4 high, so three bond-option cells round up across a boundary (1.24 for 1.2348, 2.21 for 2.2043, 0.60 for 0.5944). The 4- and 5-year at-the-money caps print 2.63 and 3.32 for 2.6230 and 3.3118, and 3.32 contradicts the table's own implied volatility (14.65 % gives 3.3145). The caps include the first period, fixed today. Rabinovitch's eq. (8) subtracts 2 rho sigma delta, so his rho is the stock-bond correlation, though the text defines it with the short rate. One of his values (10.83) sits 5e-6 past the rounding boundary. BENCHOP-SLV Table A7's caption says Heston, but the values are problem 3's Heston-Hull-White. Identities: Henrard's Theorem 2 equals the library's Hull-White swaption to 3e-16 on four shapes and strikes 300 bp either side. His corrector stays within his stated 0.025 % of Black volatility (5.6e-5 at worst). A one-period payer swaption on Hull-White fitted to a Vasicek curve equals Vasicek's caplet, (1 + K d) puts on the bond (1e-12). Cap - floor = the forward swap (1e-14). Vasicek tends to Ho-Lee at order a. sigma -> 0 gives intrinsic forward values. Heston-Hull-White tends to Black-Scholes under Hull-White at order xi, and to Heston as sigma_r -> 0 (Grzelak-Oosterlee 2011). Engines: the Gaussian analytic bond options equal Jamshidian's formula to 1e-13. The curve-fitted Hull-White closed form reproduces Hull-White 1996 Exhibit 10. The equity-rates hybrid (exact Gaussian steps) is within 2.6 standard errors of the closed form on all 14 of Rabinovitch's rows, rho = +-1 included. Discrepancies: the registry lists analytic CIR bond options, caplets and caps; all three threw until #515, and now price the CIR 1985 closed form through a library non-central chi-square (`utils/special_functions.hpp`), equal to the oracle to 1e-13. Vasicek's ln A cancelled two O(1/a) terms: 1.5e-9 relative at a = 1e-4, 2.9e-4 at 1e-6, and not finite at 1e-8, in `VasicekModel`, `HullWhiteModel` and `VasicekSimModel`, whose step variance of the integrated rate also lost digits as 1/(a dt)^2 (1.5 % at a = 0.01 on a daily step). Since #516 all three evaluate the functions of a tau by series (`models/rates/vasicek_series.hpp`) and are exact down to Ho-Lee. The short-rate Monte Carlo steps r by Euler (CIR with reflection) and is biased high at first order in the step: z = 19 (CIR) and 10.5 (Vasicek) at the default 1/252, at 1,000,000 paths (#517, pinned with its series). The Hull-White Bermudan lattice is 2.9e-4 off Exhibit 10 at its default grid, as close as Hull and White's own 500-step tree, but its error is not monotone because the kink falls between nodes (#518). BENCHOP-SLV problem 3 (Heston-Hull-White) is priced since #519 by the script model `heston_hull_white` (Heston by QE under curve-fitted Hull-White, CPU, prices only), within 0.4 standard errors of Table A7 at 2^21 paths (`testHestonHullWhite`). With the rates correlations set (rho_{S,r} = -0.5, rho_{v,r} = 0.5, issue 616 item 3) and Feller badly violated, the step converged at a log-log slope near 0.3: measured 2026-12-17 with coupled levels (the coarse step's normals the sums of the fine ones, 2^24 to 2^26 paths, a 10-year at-the-money put near 32.36), switching each correction off in turn, the variance-rates coupling (z_v's Gaussian copula through QE's map) carries it: without its correction the price moves by -0.065, -0.071, -0.049 per halving from dt = 0.3125 to 0.078; the equity-rates trapezoid weighs little there (beta = -0.058) but dominates at rho_{S,v} = 0 (beta = -0.58: 0.008, 0.037, 0.051 without it). With both corrections (since 139feda2) the bias, summed from the level differences of three independent runs, is 0.20, 0.118, 0.046, 0.020, 0.0105 at dt = 2.5 to 0.156, a slope of 1.06, the two halvings below dt = 0.078 moving it by 0.0009 and 0.0011 +- 0.002; the Feller-satisfied and uncorrelated controls converge at first order with or without the corrections. The corrections' table was itself off near 0 and at QE's switch of branch, where both factors jump (up to 1.7 % and 5.3 % on problem 3, 38 % at xi = 2): it is now graded towards 0 and keeps each branch's limit at the switch (within 0.03 %, 0.3 % at xi = 2, `CouplingTableMatchesTheOneStepMomentsOfQe`), which moves prices by 0.001 at most at dt <= 0.3125 on the same paths (0.005 at dt = 2.5). Not done in lot 11: Hull-White 1990's extended-Vasicek rows (they need a time-dependent mean reversion fitted to CIR's B(0, T), which the library lacks), Hull-White 1996's tree exhibits (tree-specific), and Schrager-Pelsser's approximation (Henrard measures it against his corrector). Not done either: QuantLib's high-precision Vasicek, G2++ and futures-convexity values (not kbase documents; the Ho-Lee identity and the stable oracle cover the first), and Gurrieri et al.'s calibrations (market data). Curve repricing by the curve-fitted Hull-White model is already in `testRates` and `testHybrid`. Lot 12 (FX and commodity) done: `testFxCommodityLiterature` and `tests/literature/hull_11e_fx_commodity.yaml` (Hull Examples 17.2, 20.1, 18.7), with an independent oracle in `tests/support/fx_commodity_oracle.hpp` (Garman-Kohlhagen, the four FX delta types, strike from delta, delta-neutral strikes, Hagan at beta = 1, Schwartz-Smith eq. (9) and section 3.2, Gibson-Schwartz). The library's Garman-Kohlhagen engine and delta reproduce Clark 2011's EURUSD 1Y market (ATM 1.3620, market strangle strikes 1.5449 and 1.2050, Table 3.8 to six decimals) and Reiswich-Wystup 2012's one-month EURUSD and USDJPY strangles (0.0254782 and 1.67072, the USDJPY strikes 94.55 and 87.00 found with the premium-adjusted delta Delta - V / S); the library's Hagan formula reproduces Clark's SABR smile (Table 3.7, risk reversal -0.60 %). Paper findings: Reiswich-Wystup 2012's tau = 0.0849 is 31/365 (with 0.0849 both prices miss by 1.9e-4 relative), and their Table 4 gives USDJPY's ATM as the pips delta-neutral strike 90.86 where premium-adjusted deltas give 90.52; Clark's Table 3.6 differs from its exact Table 3.8 by 1-2e-6 on identical inputs; Schwartz-Smith's section 3.2 mean drops lambda_chi's term of E*[chi_t] (the option formula is unaffected); their Table 2 mu_xi is -1.25 % and -3.86 % (the survey's extraction had lost digits). Identities: Garman-Kohlhagen = Black-Scholes with q = r_f (price and Greeks, 1e-13), currency reversal, covered interest parity, the Garman-Kohlhagen PDE on the engine's Greeks (1e-14), Black-76 = Black-Scholes with q = r on the forward, Schwartz-Smith futures = Gibson-Schwartz through Table 1, futures martingale, Schwartz-Smith -> Black-76 as sigma_chi -> 0; `SchwartzSmithSimModel` matches eq. (9) and section 3.2 by Monte Carlo on both Table 2 sets (|z| < 1.4). Issues opened: the commodity Black-76 Greeks were taken in the forward, with theta and rho wrong (rho with the wrong sign), and are spot Greeks since #523; no FX quoting conventions in the library (#524: since in `market/fx_conventions.hpp`, the four delta types, ATM conventions, strike from delta and the SABR and Reiswich-Wystup parabolic smiles from market strangle and risk reversal, `testFxConventions`); Schwartz-Smith is reached by no pricer and has no closed forms nor lambda_chi (#525: since `SchwartzSmithModel`, `CommodityFuture` and `CommodityFutureOption` priced in the registry analytically and by Monte Carlo, lambda_chi explicit in both models, `testSchwartzSmith`). Not done in lot 12: vanna-volga (Bossens et al. 2010; no library engine), Amin-Jarrow two-currency options (left to lot 14 with the cross-currency xVA model), Miltersen-Schwartz. Lot 13 (credit) done: O'Kane 2008 section 7.8's seasoned CDS (the risky PV01 4.2082, the full and clean mark-to-market, the accrued, the replication spread) from the printed discount and survival columns, Merton 1974's Table 1 (60 term premia, read from the page since the kbase missed it), the ISDA "Standard CDS Examples" schedule and coupons on the library's dates, and the Markit 2012 numerical-fix test case; identities in `testCreditLiterature`: the flat-hazard closed forms and the credit triangle, O'Kane's coupon-accrued adjustment, the bootstrap round trip, Merton's risk structure (eqs. (23)-(26), Figure 3), equity = call and debt + put = riskless bond on the vanilla engine, and Black-Cox's survival and stock (oracle `tests/support/credit_oracle.hpp`) against the Reiner-Rubinstein barrier engine. Paper findings: Merton's Table 1 rounds R - r up to the next basis point (59 of 60 cells); O'Kane's RPV01 is his section 6.6.1 approximation (4.6e-5 above the exact one), his replication spread 206.3 bp is protection / RPV01 of the seasoned trade (a new contract's breakeven is 215.4 bp), and his survival column is not the bootstrap of his quotes at R = 40 % before 2Y. Issues opened: no ISDA standard CDS conventions (dated IMM schedule, ACT/360 premium, step-in, seasoned contracts, upfront) (#528, fixed: `instruments/credit/standard_cds.hpp` builds the dated standard contract, `value_dated_cds` gives the full, dirty and clean values, the accrued and the points upfront, `bootstrap_standard_cds_curve` takes IMM-dated quotes and the converter goes both ways; the section 7.8 and "Standard CDS Examples" tests run on it, lot 13's hand construction of the seasoned trade is gone, and the IMM-dated bootstrap of O'Kane's quotes puts the steps at 0.67, 1.17, 2.17 years and matches his survival column's forward rates after 2Y to 0.07 %); the accrued-on-default piece integral loses up to 8 digits just above its Taylor switch, 8.7e-9 relative at x = 1.3e-4, negligible on a price (#529, fixed: the series now runs to |x| <= 1, 7e-16 across the sweep); no Black-Cox model although the barrier engine prices it (#530). Not done in lot 13: Jarrow-Turnbull 1995's binomial example (recovery of Treasury, not modelled), Leland 1994 and Longstaff-Schwartz 1995 (no such models). Lot 14 (xVA and regulatory capital) done: no paper prints an exposure or a CVA reproducible from stated inputs (Gregory's examples come from his spreadsheets and vendor simulations, Brigo-Masetti's tables from a LIBOR market model), so the lot is identities, in `testXvaLiterature`, with the continuous integrals and the two-currency forward variance in `tests/support/xva_oracle.hpp`. Brigo-Masetti 2005 eq. (5.5) and Sorensen-Bollier 1994 on the Hull-White exposure engine, in Gregory 2020 §15.6.1's set-up (a = 0.01, σ = 1 %, notional 1,000, quarterly flows): at every coupon date EE* is the co-terminal payer swaption, ENE* minus the receiver, EFV* the forward swap (within 4 standard errors at 20,000 paths), and the CVA and DVA are the swaption strips. The same for an FX forward on the two-currency engine: EE* is an FX option on the delivery-date forward, whose variance, integrated from the model's stated dynamics, equals the model's Black volatility to 1e-13. Burgard-Kjaer 2011 section 5: CVA + DVA + FCA converge at order one to their eq. (50) (Richardson twice: 1e-8, the n^-3 term), DVA + FCA at s_F = (1 - R_B) λ_B merge into eq. (51)'s closed form, a sold option has no CVA and no funding cost, s_F = 0 leaves the bilateral CVA. Piterbarg 2010 eq. (3.2): the ColVA on the collateralised value gives V e^{-(r_C - r) T} back for forwards and options, both signs of the spread (1e-12 after extrapolation). Gregory's Table 21.4 (text layer read) checks the signs of the twelve xVA Greeks of a 10-year receiver swap on the adjoint risks; his inputs are not printed, so the numbers are not a check. SA-CCR: the five CRE99 worked examples (BCBS 279 Annex 4) were already in `testSaCcr`; their final EADs are images in the kbase, so every example was recomputed from CRE52's formulas in a separate script, which reproduces all the printed figures, and `testSaCcr` now pins the unrounded values to 1e-9 instead of the half-unit of print. No library discrepancy, no issue opened. Observation: the library's FCA, as Burgard-Kjaer's, funds the risk-free value V⁺; Piterbarg's uncollateralised discounting at r_F differs at second order (V(e^{-s_F T} - 1) against -s_F T V), a modelling choice, not a defect. Not done in lot 14: the swaption strip on the GPU exposure engine (CI has no GPU; the CPU and GPU engines are already held together by their own tests), Brigo-Pallavicini 2007's correlated case (the wrong-way-risk model is not theirs; its zero-dependence limit is in `testWrongWayRisk`), Green-Kenyon's KVA and MVA by replication (structure only, no value). Every lot of the plan is now written (decision D2). The 16-batch RQMC standard error of the scripted Monte Carlo, found noisy by lot 5 (#494), measured over 300 seeds (§7): unbiased, with the t(15) tails its 15 degrees of freedom give; the tests keep 3.5 SE, the batch count is the maintainer's decision. H1-HW's linear extension (#714, section 11): the calibration's stand-in for sqrt(v) in the rates cross terms is its regression on v, within 2.2 bp of the Monte-Carlo model on SPY-like fits and Table 4.1 (H1-HW up to 25 bp), 7.4 bp at xi = 1 (H1-HW 44 bp); BENCHOP-SLV 3 (Feller ratio 0.04) stays off by 7 to 31 bp, flagged by an API warning. |
| **Depends on** | the kbase `quant` collection, where the papers were ingested on 2026-12-09; no other work package |
| **Unlocks** | every engine checked by CI against a published value or an exact identity, with the source traced to a page or an equation; the discrepancies found become issues |
| **Tracking** | #481 |

## 1. Why

On 2026-12-05 a survey looked for every closed form, degenerate case and published reference value that bears on a product or model of the library. Its report sits in AgenticEnv (`documents/research/closed-form-oracles/report.md`). The papers it selected were then fetched and ingested in the kbase: 48 open copies on 2026-12-08, and 132 of the 191 paywalled ones on 2026-12-09. Their tables were read by a vision model and cross-checked against the text pipeline, and each paper's manifest entry says how many table values stayed unconfirmed.

Until now the library used this literature in three ways, none of them enough:

| Where | What | Limit |
|---|---|---|
| `~/AgenticEnv/benchmarks/golden/*.yaml` | about 160 qmharness cases (Hull 11e, Longstaff-Schwartz 2001, Heston after Cui et al. and Choi-Kwok) | outside this repository: **CI never runs them**; only the local Stop hook does |
| `tests/*.cpp` | a few values copied by hand, a paper named in a comment | no locator (table, page), no provenance status, nothing that says which values come from where |
| `tests/*.cpp` property tests | parity, monotonicity, convergence slopes | written case by case, not from the list of identities the literature gives |

The survey's conclusion is the plan of this work package: two layers, and **the second matters more than the first**.

1. **Published values (golden layer).** A value printed in a paper, pinned with its tolerance and its provenance. Worth it where the value is independent: Lewis's Heston prices, Andersen-Lake-Offengenden, Linetsky, Fusai-Abrahams-Sgarra, Broadie-Glasserman-Kou, Ju, Broadie-Jain, BENCHOP and BENCHOP-SLV, the Markit CDS examples.
2. **Identities (property layer).** Two outputs of our own code that a paper proves equal, or a bound or a convergence order. They scale to models with no closed form: McDonald-Schroder put-call symmetry for every American engine, Carr-Lee put-call symmetry for barriers under Heston, Gyöngy for local vol and SLV, Hull-White and Romano-Touzi mixing for Heston, Jamshidian and Henrard for rates, Brigo-Masetti for the CVA of a swap.

## 2. Decisions

| # | Decision | Taken |
|---|---|---|
| D1 | The corpus lives **in this repository**, in `tests/literature/`, and CI runs it. qmharness reads it from here instead of keeping its own copy. The production cases (those that run through `api/app` on a stored market) stay in AgenticEnv for now. | maintainer, 2026-12-09 |
| D2 | **One domain per lot**, each in its own PR, with a stop for review at each lot boundary. | maintainer, 2026-12-09 |
| D3 | A library value that misses a published one is **never** fixed by loosening the tolerance. The case gets `known_issue` pointing at a GitHub issue, as #467 and #471 already do. | this WP, following the qmharness rule |
| D4 | A closed form the library lacks (Stulz, Antonov-Spector at ρ = 0, Linetsky, Andersen-Lake-Offengenden) enters first as a **test oracle** in `tests/support/`. It moves into the library only when a product needs it, through its own issue. | this WP |
| D5 | No value read by the vision model is pinned without a second check: the PDF page read again, or the value recomputed by an independent route (a closed form, a parity, a converged engine). The case records which check was made. | this WP |

### 2.1 How a table value is checked (D5)

No one reads the tables by hand: the maintainer decided on 2026-12-09 that the agent writing a lot does the checks itself, as safely as it can. Every value goes through these steps before it is pinned:

1. **Read.** Take the value from the kbase text (`kb_get_section`). This is the vision model's transcription, the step that can be wrong.
2. **Re-read the page.** Open the page image of the PDF itself (`/srv/knowledge/documents/{oracles,classics}/<doc_key>.pdf`), rendered to PNG with PyMuPDF since poppler is not installed, or compare against the PDF's own text layer when it is born digital (an extraction independent of the vision model). Compare digit by digit: the value, its row and column headers (the inputs), and the paper's setup paragraph (rate, dividend, day count, number of steps). Any difference means the value is not pinned until step 3 settles it.
3. **Recompute** wherever an independent route exists: a closed form, an engine converged far below the printed digits, or the same value in a second paper. "Independent" excludes the engine the case tests: a case that checks the PDE is never confirmed by the PDE.
4. **Values the manifest flags as unconfirmed** (the vision model and the text layer disagreed) need step 3. Re-reading the page is not enough for them.
5. **Record** in `checked`: `pdf` (step 2), `recomputed` (step 3), `both`, or `text` for a value taken from the text layer of a born-digital PDF and re-read. A value that passed neither step 2 nor step 3 is not pinned. The lot report lists it.
6. **Say what the reference is worth.** A printed value carries its own error (rounding, and the method that produced it: Ju's "TRUE" is a 10,000-step tree, Longstaff-Schwartz's a finite difference grid). Measure it against an independent oracle when one exists, and write in the case file how much of the tolerance is the reference's and how much the engine's: a band the reference forces must not hide the engine, which is then held to the oracle in its own test.
7. **When our engine disagrees** with a checked value, repeat step 2 for that value before opening the issue. Then the case gets `known_issue` (D3).

## 3. Corpus format

One YAML file per source or per closely related group of sources, in `tests/literature/`. A case keeps the qmharness `CaseSpec` fields (so both readers share the files) and adds a mandatory `provenance` block:

```yaml
- id: ju1998_put_S100_q004
  family: golden
  instrument: EquityAmericanOption
  model: black_scholes
  method: pde
  engine: pde
  inputs: {option_type: put, spot: 100.0, strike: 100.0, rate: 0.08, dividend: 0.04, vol: 0.2, maturity_years: 3.0}
  expected: {price: 8.9438}   # the "TRUE" column, as published
  tolerance: {abs: 1.0e-4}    # the source's 4 decimals; tighter for a value printed with more digits
  provenance:
    doc_key: ju-1998-pricing-american-option-approximating
    locator: "Table 2, row (100, 0.04), column TRUE"
    status: IND        # IND | HAUG | ERRATUM | RECOMP | QL-HP | QL-REG | UNV (report §"ready values")
    checked: pdf       # pdf | recomputed | both
  known_issue: null
  tags: [american, literature]
```

Rules enforced by the runner:
- `provenance` is required, and `doc_key` must name a document of the kbase (checked against a list exported with the corpus).
- `status: QL-REG` or `UNV` is refused in `family: golden`: such a value is a cross-engine check at most (the report's rule).
- `checked` is required (D5).

## 4. Runners

| Reader | What it runs | Where |
|---|---|---|
| `tests/testLiteratureCorpus.cpp` (GoogleTest) | every case whose `(instrument, model, method)` has a C++ dispatch entry, i.e. every engine of the library, including those the Python bindings do not expose (Heston COS, SABR, short-rate models, credit, xVA) | `ctest`, so CI and `scripts/test_affected.py` |
| qmharness (`qm_run`) | the cases its Python API table can price | local, the Stop hook |

The C++ runner parses YAML with `yaml-cpp` (one line in `vcpkg.json`), creates one GoogleTest instance per case so that `gtest_discover_tests` gives each case its own ctest entry, and prices through `default_registry()` or through the engine's own entry point. A `known_issue` case that still fails is skipped with the issue in its message; one that now passes fails, asking for the `known_issue` to be dropped, so a fix never goes unnoticed.

Identities are ordinary GoogleTest property tests in the domain's test file, each with the source (`doc_key`, equation or section) in a comment, and, where an identity holds on every engine, a parameterised suite over the registry's pairs.

## 5. Lots

Each lot: extract the domain's tables from the kbase (`kb_get_section`), check each value (D5), write the cases and the identity tests, run them, open an issue per discrepancy, and update this table. The source list of each lot is the survey's table for its area; the main independent values are named here.

| Lot | Domain | Main published values | Main identities |
|---|---|---|---|
| 0 | Infrastructure | migration of the literature cases of AgenticEnv (Hull 11e, Longstaff-Schwartz 2001) | — |
| 1 | Model-free identities on every engine | — | Merton 1973 bounds, parity and strike convexity; homogeneity and Reiss-Wystup; Breeden-Litzenberger; BS-PDE residual on Greeks; implied-vol round trip (Jäckel) |
| 2 | Americans | Andersen-Lake-Offengenden 2016 (its Tables 1-2 give the early-exercise *premium*, American − European, not the price); Ju 1998 Tables 2 and 5 (prices and deltas); Broadie-Detemple 1996 grid; BENCHOP problem 1 | McDonald-Schroder symmetry on tree, PDE and LSM; call with q = 0 = European; perpetual limit; tree orders (CRR, Leisen-Reimer) |
| 3 | Barriers, digitals, lookbacks | Fusai-Abrahams-Sgarra 2006 (exact discrete barrier, 10 to 10⁶ dates); Broadie-Glasserman-Kou 1997 and 1999; Kunitomo-Ikeda double barriers; BENCHOP barrier | in + out = vanilla; digital identities; Carr-Lee put-call symmetry; BGK shift order; Rannacher and Pooley-Vetzal-Forsyth slopes on the PDE |
| 4 | Asians and single-asset exotics | Linetsky 2004 (the seven standard cases); Kim et al. 2016 (geometric under Heston) | one fixing = European; σ → 0; geometric ≤ arithmetic; Rogers-Shi and Curran bounds; discrete → continuous at O(1/N) |
| 5 | Heston and stochastic-vol mixing | Lewis 18-digit prices; Kahl-Jäckel; Fang-Oosterlee COS; BENCHOP problem 4 | ξ → 0 = BS with integrated variance; Hull-White and Romano-Touzi mixing; Lewis = COS = Carr-Madan; ρ = 0 symmetric smile; #471 |
| 6 | Jumps | BENCHOP problem 5; Patel-Mehra reference values (Merton European and American); Kou-Wang | λ = 0 gives the diffusion; Merton series = Fourier = MC |
| 7 | Local vol and SLV | BENCHOP-SLV (QLSV and Heston calls and double no-touch, Feller violated) | Dupire on a flat surface; Gyöngy round trip Heston → Dupire → reprice; SLV with L ≡ 1 = Heston |
| 8 | SABR, CEV, Bachelier, rough Bergomi | Antonov-Spector exact price at ρ = 0 (generated, D4) | β = 1 and β = 0 limits; ν → 0 = CEV; Schachermayer-Teichmann order 3; rough Bergomi E[V_t] = ξ₀(t) and H = ½ |
| 9 | Multi-asset and quanto | Stulz 1982; Margrabe; BENCHOP spread | max + min parities; one asset = BS; ρ = 1 limits; Deelstra and comonotonic bounds; quanto limits |
| 10 | Volatility derivatives | Broadie-Jain 2008 Tables 3 to 7; Demeterfi-Derman-Kamal-Zou Table 1 | strike replication; Heston K_var closed form; ATM IV ≤ vol strike ≤ √K_var |
| 11 | Rates and hybrids | Henrard 2009, Jamshidian; Fusai-Roncoroni CIR bond options; BENCHOP-SLV Heston-Hull-White | curve repricing; Ho-Lee limit; caplet = bond put; cap − floor = swap; BS + HW = Black on the forward |
| 12 | FX and commodity | Clark 2011 and Reiswich-Wystup conventions; Schwartz-Smith | Garman-Kohlhagen = BS with q = r_f; currency reversal; Schwartz-Smith → Black-76 |
| 13 | Credit | ISDA CDS Standard Model examples; O'Kane §7.8 | credit triangle; bootstrap round trip; Merton structural parities; Black-Cox |
| 14 | xVA and regulatory capital | Gregory 2020 §15.6 and Table 21.4 (as soft checks); BCBS SA-CCR worked examples (collection `regulation`) | normal exposure closed forms; option martingale CVA = LGD·V₀·PD; Brigo-Masetti swaption strip; Burgard-Kjaer and Piterbarg limits |

The survey also lists what has **no** published oracle (mountain ranges, autocalls, correlation and dispersion swaps, Heston barriers): those keep only degenerate reductions and cross-engine checks, never a golden value.

## 6. Acceptance

- Every case and every identity test cites a kbase `doc_key` with a locator.
- No value from a table read by the vision model is pinned without the check of D5.
- CI runs the corpus; a lot is done when its cases pass or carry a `known_issue` with an open issue.
- This work package's status row says which lots are done and which discrepancies they found.

## 7. The scripted Monte Carlo's RQMC standard error over 300 seeds (#494, 2026-12-15)

Lot 5 saw, on 12 seeds of Fang & Oosterlee's Heston case, errors 1.2 times the
reported standard error and three |z| above 2. The script engine's Sobol route
reports the SE of B randomised-QMC batches (`PricingSettings::mc_rqmc_batches`,
16): if the batch means are independent and near-Gaussian, the SE is unbiased
in variance but carries B - 1 degrees of freedom, and (price - exact) / SE
follows a Student t(B - 1).

`benchmarks/rqmc_se_study.py` (driving `build/qm_rqmc_se_study`) prices, on the
Pricing page's route -- `price_by_script`, Heston, variance by QE at 64 steps
a year (priced with the steps halved, as the route does), Sobol, the CPU,
200,000 paths -- three cases of `testHestonLiterature` with exact values from
Lewis's formula, 300 seeds each, at B = 16, 32 and 64 and the same total
paths. Raw runs: `benchmarks/results/2026-12-15-rqmc-se-study.csv`.

| Case | B | Mean error (± its SE) | Spread of the price | RMS reported SE | Spread / RMS SE | SE's relative spread (chi theory) |
|---|---|---|---|---|---|---|
| Fang-Oosterlee T = 1 | 16 | -9.6e-05 ± 2.1e-04 | 3.70e-03 | 3.85e-03 | 0.96 | 0.174 (0.183) |
| | 32 | -3.0e-05 ± 2.3e-04 | 4.07e-03 | 4.25e-03 | 0.96 | 0.117 (0.127) |
| | 64 | +3.8e-04 ± 2.5e-04 | 4.28e-03 | 4.33e-03 | 0.99 | 0.091 (0.089) |
| BENCHOP S = 100 | 16 | +7.0e-06 ± 8.5e-05 | 1.47e-03 | 1.43e-03 | 1.03 | 0.170 (0.183) |
| | 32 | +1.3e-05 ± 9.9e-05 | 1.71e-03 | 1.69e-03 | 1.02 | 0.123 (0.127) |
| | 64 | +1.3e-04 ± 9.6e-05 | 1.67e-03 | 1.73e-03 | 0.96 | 0.092 (0.089) |
| Lewis call K = 100 | 16 | -2.1e-04 ± 3.9e-04 | 6.76e-03 | 6.66e-03 | 1.02 | 0.163 (0.183) |
| | 32 | -1.5e-04 ± 4.0e-04 | 6.96e-03 | 7.80e-03 | 0.89 | 0.125 (0.127) |
| | 64 | +3.0e-04 ± 4.2e-04 | 7.28e-03 | 7.77e-03 | 0.94 | 0.087 (0.089) |

Tails of the centred z (price minus the seeds' mean, over SE), the three cases
pooled (900 runs per B), against N(0, 1) and t(B - 1):

| B | P(\|z\| > 2) | N | t | P(\|z\| > 3) | N | t | P(\|z\| > 3.5) | N | t |
|---|---|---|---|---|---|---|---|---|---|
| 16 | 0.0644 | 0.0455 | 0.0639 | 0.0089 | 0.0027 | 0.0090 | 0.0022 | 0.0005 | 0.0032 |
| 32 | 0.0533 | 0.0455 | 0.0543 | 0.0033 | 0.0027 | 0.0053 | 0 | 0.0005 | 0.0014 |
| 64 | 0.0411 | 0.0455 | 0.0498 | 0.0033 | 0.0027 | 0.0039 | 0 | 0.0005 | 0.0009 |

What it says:

- **The SE is not biased low.** The seeds' spread over the RMS reported SE is
  0.89 to 1.03 (its own sampling error at 300 seeds is about 4 %); lot 5's 1.2
  was twelve seeds. The SE's seed-to-seed spread is the chi theory's,
  1 / sqrt(2 (B - 1)): the batches behave as independent Gaussian replicates.
- **No discretisation bias is visible** at 64 steps a year (halved by the
  route): every mean error is within 1.6 of its standard error.
- **The tails are t(15)'s, not a Gaussian's**, at B = 16: three times the
  Gaussian's rate beyond 3, as t(15) predicts. A "3.5 standard errors" check
  on a 16-batch SE fails a correct engine with probability 0.32 %, not 0.05 %;
  the same false-alarm rate as 3.5 Gaussian SEs needs 4.42 SEs at B = 16,
  3.89 at 32, 3.67 at 64.
- **More batches cost precision at equal paths.** Each batch is a smaller
  Sobol set, so the price's true spread grows: +10 % / +16 % (Fang-Oosterlee),
  +16 % / +13 % (BENCHOP), +3 % / +8 % (Lewis) at 32 / 64 batches against 16,
  i.e. 6 to 35 % more paths for the same error.

Decisions (2026-12-15, unattended run): the tests keep their 3.5 SEs. Moving
them to the t(15) quantile at the Gaussian's false-alarm rate would widen
every 16-batch check by 26 %; they are fixed-seed and pass, so the only effect
would be to loosen them. The batch count and what the site displays are left
to the maintainer. Recommendation: keep 16 batches -- the more accurate
estimator at a given number of paths, and an SE that is unbiased, so the
number shown is defensible as a standard error -- and, wherever the site turns
it into an interval, use the t(15) quantile (2.13 SEs for 95 %, not 1.96).

## 8. Heston-Hull-White's variance-rate correlation from VIX (#665, 2026-12-16)

rho_{v,r} is 0 by default (decided with #616). The question: does history give
an estimate that beats 0? `benchmarks/rho_vr_vix_study.py` estimates it with
rho_{S,r}'s estimator (`xva_equity._correlation`: Pearson correlation of
weekly Friday-close changes, 95 % Fisher-z interval). The variance proxy is
VIX^2 (FRED `VIXCLS`, in data-ingest's `macro.fred_series_latest` since 1990):
(VIX / 100)^2 is the 30-day variance swap rate, affine in v under Heston. No
data-ingest issue is needed. VIX is the S&P 500's variance: a proxy for an
index, not for a single stock. Raw output:
`benchmarks/results/2026-12-16-665-rho-vr-vix.txt`.

Estimates as of 2026-12-14 (weekly changes of VIX^2 against weekly changes of
the rate):

| Rate | 1 y | 2 y | 3 y | 5 y | Full (1990-) |
|---|---|---|---|---|---|
| 5-year yield (DGS5, rho_{S,r}'s series) | -0.22 [-0.46, 0.06] | **-0.29 [-0.46, -0.11]** | -0.23 [-0.37, -0.07] | -0.12 [-0.23, 0.01] | -0.16 [-0.20, -0.11] |
| 3-month bill (DTB3) | -0.11 [-0.38, 0.16] | -0.11 [-0.30, 0.08] | -0.10 [-0.25, 0.06] | -0.05 [-0.17, 0.07] | -0.11 [-0.15, -0.06] |
| Fed funds (DFF) | 0.02 [-0.26, 0.29] | -0.03 [-0.22, 0.17] | 0.01 [-0.14, 0.17] | -0.00 [-0.12, 0.12] | 0.03 [-0.02, 0.07] |

Stability, 100 rolling 2-year windows stepped by a quarter since 2002, and an
out-of-sample test: at 96 quarterly dates, the RMSE of a forecast of the next
52 weeks' realised correlation by 0, by the trailing 2-year estimate and by the
expanding (all history to date) estimate. rho_{S,r} (SPY against DGS5, the
adopted default) is the reference:

| Pair | Rolling 2 y: mean (sd), range | Interval excludes 0 | Forecast RMSE: 0 / trailing 2 y / expanding |
|---|---|---|---|
| v, DGS5 | -0.26 (0.14), -0.49 .. +0.22 | 79 % | 0.330 / **0.219** / 0.255 |
| v, DTB3 | -0.14 (0.13), -0.47 .. +0.10 | 27 % | 0.190 / 0.217 / **0.152** |
| v, DFF | +0.01 (0.12), -0.30 .. +0.31 | 15 % | **0.147** / 0.197 / 0.154 |
| S, DGS5 (rho_{S,r}, adopted) | +0.25 (0.23), -0.36 .. +0.53 | 77 % | 0.372 / **0.289** / 0.294 |

Effect on prices, rho_{v,r} = 0 against the estimates, on common random numbers
(the move's standard error is the spread of per-seed differences):

- BENCHOP-SLV problem 3 (xi = 1, rho_{S,v} = -0.9, rho_{S,r} = 0, Vasicek
  sigma = 0.09; QE, 16 steps a year, Sobol, 8 seeds x 2^18 paths), ATM call:
  T = 1: +0.068 at -0.29 (12.30, +55 bp; 93 move SEs), T = 5: +0.065 (+17 bp),
  T = 10: +0.095 (+17 bp), and S0 = 125: +0.169 (+22 bp); +0.22 (the highest
  rolling value) moves them by -0.05 to -0.16. The move is not discretisation:
  at T = 1 it is 0.067, 0.065, 0.064 at 16, 32, 64 steps a year.
- SPY, the site's route (`pricing_service.price_script`, chain_iv + eSSVI,
  government curve, a = 0.03, sigma_r = 0.01, rho_{S,r} historical = 0.28,
  Heston refitted by H1-HW at each rho_{v,r}; 4 seeds x 2^18 paths), ATM
  calls (K = 696): 1 y +0.115 (+17 bp, 10 move SEs, 2.4 single-run SEs),
  2 y +0.18 (+17 bp), 5 y +0.39 (+20 bp) at -0.29; about +10 bp at -0.16.
  In vol terms 0.04 (1 y) to 0.07 (5 y) vol point, against the fit's 0.52 vol
  point RMSE. The fit barely moves (xi 1.13 -> 1.15, kappa 3.05 -> 3.17, IV
  RMSE 0.0052 -> 0.0051), so the price move on a vanilla the fit reprices is
  the coupling H1-HW misses at xi = 1.13 (it is exact only at 0), and every
  SPY price at the default would carry the strong `rho_variance_approximation`
  warning (xi > 0.5).

Decision (unattended run, left for the maintainer to confirm): **rho_{v,r}
stays 0.** Against the 5-year yield the trailing 2-year estimate beats 0 out of
sample (RMSE 0.22 against 0.33, a gain like rho_{S,r}'s), but Hull-White's r is
the short rate, and against it no window beats 0 (the bill's trailing estimate
is worse than 0, fed funds is uncorrelated). Which series stands for r decides
the sign of the conclusion, the price effect is below 0.1 vol point on SPY,
and a nonzero default would put the H1-HW warning on every price while making
the fit inconsistent with the Monte-Carlo by about as much as the effect
itself. To adopt it anyway: the DGS5 2-year estimate, wired like rho_{S,r}'s
(`heston_hull_white.historical_spot_rate_correlation`, a `rho_variance_historical`
switch), for index underlyings only, ideally after H2-HW (Grzelak and Oosterlee
§4.3) closes the calibration gap. The response's source string and the
`rho_variance` field description now say this instead of "no stored history".

## 9. Heston-Hull-White: H1-HW against H2-HW (#664, 2026-12-17)

**Status:** *Set aside*: H2-HW is implemented and measured, not adopted as the
calibration's characteristic function; `calibrate_heston_hull_white` keeps
H1-HW by default (`HullWhiteRatesForEquity::approximation`). Nothing the site
shows moves.

Grzelak & Oosterlee 2011 (kbase `grzelak-oosterlee-2011-heston-model-stochastic-interest`,
§4.1-4.3) replace sqrt(v) in the non-affine cross terms either by its mean
(H1-HW, §3, what the calibration uses since #616) or by a Gaussian process y
driven by the variance's Brownian motion with sqrt(v)'s first two moments
(H2-HW, (4.7)-(4.8), Lemma 4.2). `H2HWCharacteristicFunction`
(`engines/analytic/heston_hull_white_h1.hpp`) implements it under the
T-forward measure, extended to rho_{v,r} the way H1-HW is (every sqrt(v)
becomes y), with the exact moments of sqrt(v) instead of the paper's normal
approximation (4.9), which has no real value once 4 kappa theta / xi^2 < 1/2
(SPY's fits, BENCHOP-SLV problem 3). The ODE in E (the coefficient of y) is
integrated by the exponential trapezoid with Richardson extrapolation on a
mesh graded at both ends: 128 intervals are within 1.3e-7 of 4096.

Measured against the Monte-Carlo model (`heston_hull_white`, QE, dt = 1/48,
2^21 or 2^22 paths), implied-vol error in bp
(`benchmarks/heston_hull_white_h2.cpp`, raw output in
`benchmarks/results/2026-12-17-664-h2-hw.txt`):

| Case (T = 10 unless stated) | MC s.e. | H1-HW | H2-HW |
|---|---|---|---|
| Table 4.1, rho_{x,r} = 0.2, K = 40 to 260 | 0.3-0.5 | -5.7 to +7.2 | -0.0 to +0.6 |
| Table 4.1, rho_{x,r} = 0.8, K = 40 to 260 | 0.3-1.2 | -18.9 to +24.5 | -4.3 to +2.7 |
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 | 0.7-1.2 | -152 to -117 | -319 to -276 |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 | 0.7-2.2 | +84 to +115 | -168 to -157 |
| #616's case (sigma_r 3 %, rho_{S,r} 0.3), xi 0.5, rho_{v,r} -0.5 | 0.4-0.5 | -4.5 to +33.8 | -18.4 to -15.0 |
| same, xi 1, rho_{v,r} -0.5 | 0.7-0.8 | +16.7 to +44.4 | -21.3 to -10.6 |
| same, rho_{v,r} +0.5, xi 0.5 or 1 | 0.3-1.2 | +5.3 to +41.8 | no price |
| SPY-like (sigma_r 1 %, rho_{S,r} 0.278), T = 2 and 10: the 30 cells H2-HW prices | 0.2-1.4 | -10.1 to +14.4 | -1.4 to +6.8 |
| SPY-like, xi 1, T = 10, rho_{v,r} 0 or +0.5 | 0.5-1.7 | -7.5 to +23.3 | no price |

SPY-like: SPY's Heston fit of 2026-11-18 with rho_{S,v} -0.65, Hull-White
a = 0.03, sigma_r = 1 % (the API's defaults), SPY's historical rho_{S,r}
(0.278 on 2026-12-15), xi in {0.5, 1}, rho_{v,r} in {-0.5, 0, 0.5}, strikes
F exp(-/+1.5 x 0.2 sqrt(T)) and F. Table 4.1: the paper's parameters, K = 40,
100, 160, 260. The paper's own printed errors (fractions of the price, with
their Monte Carlo's deviations as large as the errors) cannot be reproduced
digit for digit; its ordering is (H1-HW biased up at high strikes for
rho_{x,r} = 0.8, H2-HW within noise), and `testHestonHullWhite.cpp` checks it.

Why it is not adopted, against #664's rule (close the gap at a comparable cost):

1. **H2-HW's function is not a characteristic function everywhere.** Where
   Var[sqrt(v_t)] stops growing (kappa t large, or v0 > theta), psi = 0, the
   coefficient E grows like u^2 undamped, and 1/2 psi^2 E^2 near t = 0
   outgrows Heston's decay: |phi(u)| > 1 from u = 19 to 36 on SPY's fit at
   xi 1 and T = 10, from u = 14 to 23 on #616's case at rho_{v,r} = +0.5. COS then
   returns no price at all (overflow), as the "no price" rows show. The
   paper's (4.9) moments do not help (they are not even real there).
2. **It does not close the gap where the gap is largest.** BENCHOP-SLV 3
   (Feller ratio 0.04): both approximations miss by 1 to 3 vol points, H2-HW
   by 1.5 to 2.1 times H1-HW's; the paper itself notes (§4.1) that at long
   maturities its normal stand-in for sqrt(v) is only as good as the degrees
   of freedom 4 kappa theta / xi^2 are large (0.08 here). On #616's rho_{v,r} case, H2-HW turns H1-HW's +44 bp into
   -21 bp, not into noise.
3. **Cost** (one thread; the results file's run, other runs on the shared
   server gave x2.9 to x4.6 per u and x235 per calibration). Per u, H2-HW
   costs 12.6-14.5 us against H1-HW's 3.4-4.2 us (x3.1 to x4.3), its set-up
   140-233 us against 19-23 us. A 30-quote surface takes 33 ms against
   1.25 ms (x26: more COS terms, presumably, since COS doubles them while
   |phi(omega_N)| / omega_N^2 > 1e-12 and H2-HW's tail is slower; not
   instrumented) and a whole calibration 25.8 s against 0.087 s (x296), on
   #616's case with rho_{v,r} = 0.

Where it gives prices (the site's sigma_r = 1 %, except xi 1 at T = 10), H2-HW
is the more accurate (SPY-like: within 7 bp where H1-HW reaches 14 bp on the
same cells, 23 bp on all), but those H1-HW errors are already of the order of
a long-dated quote's bid-ask. A lead for later, if
rho_{v,r} matters: a mean-reverting y (an Ornstein-Uhlenbeck process can
match a *decreasing* Var[sqrt(v)], which a driftless-in-y Gaussian cannot),
which would keep psi > 0 and the function bounded.

## 10. The QE step's bias on realised variance: a second correction, not adopted (#505, 2026-12-17)

**Rule** (agreed on #505 after the first attempt, 5584da24): adopt a new step only if it is not worse than
Andersen's trapezoid beyond the standard error, on European prices and on the variance swap, at 64 steps
a year and above.

**Diagnosis.** QE draws V' with the exact conditional mean and variance, so the step's Var(ln S' | V) =
K₂² s² + K₃ V + K₄ m depends on V' only through them. Expanded in dt against the exact CIR moments (sympy),
the gap is O(dt³) a step: exact - QE = dt³ L² (a V + b θ), a = ((Lξ - 4κρ)² - 4κ²)/48,
b = κ(Lρξ - 3κρ² + κ)/12. The c² = (κρ/ξ - ½)² term the first attempt carried as a Gaussian residual does
not survive: the trapezoid has Var(E[∫v | V, V']) right at dt³, and the bridge's own variance cancels
against the covariance terms. The mean is right to O(dt³); Cov(ln S', V' | V) is off by
-c κ ξ² (V - θ) dt³ / 12, which, corrected in the slope K₂ as well, moved E[RV] by 1e-8 at 64 steps a year (9e-7 of 6.9e-5 on SPY at 16).

**Prototype** (branch `batch15/505-qe-dt3-prototype`, commit ded75b2c): `mc::qe_variance_dt3` adds that
term to the Gaussian variance on V (no change to V' or its draw), floored at -K₃ V so that the variance stays
positive for any V' and the martingale correction stays exact, and none past κ dt = 0.5, where the series
overshoots. The relative error of Var(ln S' | V) at V = θ and 64 steps a year falls from 1.7e-5 to 2.5e-7
(Broadie-Jain) and from 2.8e-4 to 1.4e-5 (SPY's 2026-12-04 fit), and its order from dt² to dt³.

**Variance swap**, E[sum of 12 monthly squared log-returns] minus the exact value, BatesSimModel without
jumps, equal months, steps of 1/(12 ceil(n/12)). "Recursion" is a deterministic backward recursion on a
V grid (benchmarks/heston_qe_505_rv.cpp; grid error about 1e-7 at 64 steps, more at 252); "MC" is
benchmarks/heston_qe_505.cpp, 2^26 Sobol paths (2^24 at 252):

| steps/yr | Broadie-Jain old, recursion (MC ± SE) | Broadie-Jain new, recursion (MC ± SE) | SPY old, recursion (MC ± SE) | SPY new, recursion (MC ± SE) |
|---|---|---|---|---|
| 16 | -2.29e-6 (-2.38e-6 ± 0.17e-6) | +0.24e-6 (+0.15e-6 ± 0.17e-6) | -9.10e-5 (-9.05e-5 ± 0.19e-5) | +6.88e-5 (+6.94e-5 ± 0.19e-5) |
| 32 | -1.02e-6 (-0.99e-6 ± 0.13e-6) | +0.11e-6 (+0.14e-6 ± 0.13e-6) | -4.42e-5 (-4.32e-5 ± 0.19e-5) | +2.59e-5 (+2.69e-5 ± 0.19e-5) |
| 64 | -2.0e-7 (+0.8e-7 ± 2.0e-7) | +0.8e-7 (+3.6e-7 ± 2.0e-7) | -1.34e-5 (-0.97e-5 ± 0.19e-5) | +0.37e-5 (+0.74e-5 ± 0.19e-5) |
| 252 | +2.2e-7 (+2.8e-7 ± 5.2e-7) | +2.5e-7 (+3.0e-7 ± 5.2e-7) | -3.5e-6 (+5.6e-6 ± 5.0e-6) | -2.2e-6 (+6.9e-6 ± 5.0e-6) |

The new step is better at every step count on the recursion (Broadie-Jain by 10 times at 16, SPY by 3.6
times at 64, overshooting there). On the Monte Carlo alone, Broadie-Jain at 64 reads as worse beyond the
standard error (+3.6e-7 against +0.8e-7, SE 2.0e-7): the same draws, the difference new - old (+2.8e-7)
equals the recursion's, whose old value is -2.0e-7; the old step's Monte Carlo there was 1.4 SE high. On
the site's route (`price_by_script`, CPU, 4 million paths, seed 7, calendar months), the new step's bias
is +1.6e-6 (z +3.3) at 16 steps, -9e-7, -5.5e-7 and -4.8e-7 (|z| < 1) at 32, 64 and 252, against the
trapezoid's -1.03e-5, -4.7e-6, -1.3e-6 and -3e-7 of #505's first measurement (on the GPU tree; the same
schedule on BatesSimModel gives the trapezoid a 4 times smaller bias at 16, a difference not explained).

**European prices**, the design of #505's first measurement (BatesSimModel without jumps, Sobol 16
replicates and Brownian bridge, 2^26 paths, seed 7, COS reference, out-of-the-money puts below 100 %, calls
at and above; error in implied-vol bp; the old step reproduces that comment's table to the digit). New
worse beyond the standard error at 64 steps a year and above in 3 of 56 cells, all SPY call wings at 64:

| case | K | old bp | new bp | SE bp |
|---|---|---|---|---|
| SPY, T = 1, 64/yr | 130 % | +0.06 | +0.47 | 0.09 |
| SPY, T = 1, 64/yr | 140 % | +0.25 | +0.78 | 0.17 |
| SPY, T = 0.25, 64/yr | 110 % | +0.23 | +0.52 | 0.04 |

Elsewhere the new step is level or better: SPY, T = 1, 64/yr, 80 % to 120 %: -0.33, -0.45, -0.38, -0.30,
-0.24 bp become +0.04, -0.10, -0.06, -0.03, +0.02 bp (SE 0.05 to 0.09); SPY, T = 0.25, 64/yr: 80 %, 90 %,
100 %, 120 %: -0.47, -1.05, -0.69, -0.86 become -0.11, -0.74, -0.46, -0.31; Broadie-Jain and every 252
cell within the noise of the old. The pattern is a level shift of about +0.3 to +0.5 bp: the trapezoid's
missing variance offset, in the SPY call wing, an error of the other sign that the correction exposes. The
step's third and fourth cumulants are off at O(dt³) a step, which the variance term does not touch (by
quadrature against the Riccati series of Heston's one-step cumulants, Broadie-Jain at V = θ: the third
-8.3e-4 relative at 64 steps a year, -2.1e-4 at 252; the fourth +2 % at every step, a wrong leading
coefficient). At 4 and 16 steps a year the new step is worse in 1 to 5 cells of 7 per case (SPY most).

**Verdict: not adopted** under the rule. What remains: either match the step's third cumulant at O(dt³)
as well (the split of the Gaussian variance between V and V', Andersen's γ₁ / γ₂, moves it by
3 K₂ δ Var(V') without touching the variance's mean), then measure the wings again; or decide whether the
SPY wing cells, whose old accuracy is a cancellation, should bind. Displayed prices would move by the
level shift: on the Pricing page's default Heston request (SPY, European call, strike 1, T = 1; here the
2026-12-04 fit, not the live market) +0.32 bp of implied vol, +0.013 % of the price.

## 11. Heston-Hull-White: H1-HW linear in v (§ #714, 2026-12-17)

**Status:** *Done*, with one case left off and flagged: `calibrate_heston_hull_white`
now prices each quote with H1-HW's linear extension (`HestonHullWhiteApproximation::H1Linear`,
the new default of `HullWhiteRatesForEquity::approximation`). It meets #714's
acceptance on every case measured except BENCHOP-SLV problem 3, whose gap
shrinks five-fold but stays 7 to 31 bp; the API warns there
(`feller_rates_approximation`). What remains is #714's follow-up issue.

**Method.** Grzelak & Oosterlee 2011 (kbase
`grzelak-oosterlee-2011-heston-model-stochastic-interest`, §3) make the model
affine by projecting its non-affine terms on their first moments: H1-HW
replaces sqrt(v_t) in the cross terms rho_{S,r} sigma_r B sqrt(v) and
rho_{v,r} xi sigma_r B sqrt(v) by E[sqrt(v_t)], its L2 projection on the
constants. The linear stand-in projects on {1, v_t} instead:
sqrt(v_t) ~ a(t) + b(t) v_t, b = Cov(sqrt v, v) / Var v,
a = E sqrt v - b E v. The model stays affine in v with time-dependent
coefficients, so the characteristic function still solves Riccati equations;
the v-coefficient's equation gains b(t) terms. The moments are exact for CIR:
E[sqrt v] (as for H1-HW) and E[v^{3/2}] from the noncentral chi-square's
Poisson mixture (`heston_sqrt_variance_moments`, `models/equity/heston.hpp`;
40-digit mpmath references to 1e-13). Where rho_{S,r} < 0, b is capped at
1 / (2 |rho_{S,r}| sigma_r B) so the forward's instantaneous variance stays
increasing in v (a refitted to keep the mean). At t = 0 the projection is the
tangent of sqrt at v_0. Hybrid search in the kbase (both strategies, after the
embedder came back) finds no paper with this projection: the corpus holds
H1-HW and H2-HW (§9) and Grzelak-Oosterlee's cross-currency paper (2012),
which uses the same "first moments" device. It is our extension, held by the
Monte-Carlo model, not by a published table.

**Numerics.** The Riccati equation is stepped exactly on each interval with
frozen coefficients (Bernoulli form about the root nearer the current value,
cancellation-free roots), on a mesh graded at both ends; Richardson in
log phi from 12 and 24 intervals is within 0.025 bp of implied vol of 1024
plain intervals on every test case (`MeshConvergesAtSecondOrderAndPutCallParityHolds`:
second order, parity to 1e-10 F). With both correlations at 0 it is
Heston's function on the forward (BENCHOP's published 2e-8). Unlike H2-HW
it stays a characteristic function: |phi(u)| <= 1 + 1e-12 up to u = 400
on the cases where H2-HW's exceeds 1.

**Accuracy** against the Monte-Carlo model, implied-vol error in bp, the same
recorded Monte Carlo as §9 (raw output in
`benchmarks/results/2026-12-17-714-h1-linear.txt`):

| Case (T = 10 unless stated) | MC s.e. | H1-HW | linear in v |
|---|---|---|---|
| Table 4.1, rho_{x,r} = 0.2, K = 40 to 260 | 0.3-0.5 | -5.7 to +7.2 | -0.3 to +0.5 |
| Table 4.1, rho_{x,r} = 0.8, K = 40 to 260 | 0.3-1.2 | -18.9 to +24.5 | -2.1 to +1.2 |
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 | 0.7-1.2 | -152 to -117 | -30.6 to -23.4 |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 | 0.7-2.2 | +84 to +115 | +7.2 to +21.6 |
| #616's case (sigma_r 3 %), xi 0.5, rho_{v,r} -0.5 or +0.5 | 0.3-0.6 | -4.5 to +33.8 | -3.7 to +3.1 |
| same, xi 1, rho_{v,r} -0.5 or +0.5 | 0.5-1.2 | +5.3 to +44.4 | -1.7 to +7.4 |
| SPY-like (sigma_r 1 %), xi 0.5 and 1, T = 2 and 10, rho_{v,r} -0.5, 0, +0.5 | 0.2-1.7 | -10.0 to +23.3 | -1.7 to +2.1 |

The rho_{v,r} coupling (`H1HwApproximatesTheVarianceRatesCoupling`, xi 0.5,
rho_{v,r} -0.5 to +0.5): the Monte Carlo's price move -0.992, H1-HW's -0.890
(90 %), the linear stand-in's -0.944 (95 %). `TracksTheMonteCarloWhereH1HwDoesNot`
holds every cell above to 2 s.e. + 1 bp + its own bound and to a quarter of
H1-HW's error.

**Against #714's acceptance.** (1) BENCHOP-SLV 3 within 1 paired s.e. + 5 bp
at T = 10: not met (7 to 31 bp, Feller ratio 0.04, sigma_r 9 %); #616's xi = 1
case (ratio 0.12, sigma_r 3 %) misses it too, by up to 7.4 bp. A linear
stand-in cannot follow sqrt(v) where v sits near 0 most of the time; this is
the regime §9's H2-HW also failed. The fallback is the warning: the API adds
`feller_rates_approximation` (severity warning) when the fitted
2 kappa theta / xi^2 < 0.25 and sigma_r >= 3 %, with the measured gaps
(`api/app/heston_hull_white.py`, `approximation_warning`). Every measured
case off by more than 4 bp lies in that region; SPY's fits (ratio 0.25 to
0.28, sigma_r 1 %) do not. (2) SPY's 1-year at-the-money call moving under 1
paired s.e. between the fits at rho_{v,r} = 0 and -0.29: not met by either
approximation, and not an approximation gap. Refitted on SPY's stored
surface of 2026-12-16 (104 quotes, 2^18 paths x 4 seeds), the call moves by
+0.113 (8.3 s.e.) with H1-HW fits and +0.100 (7.7 s.e.) with linear fits,
on 69.7; the move, about 3.7 bp of implied vol, is the fit's own residual
moving at that quote (-37.2 to -33.9 bp: Heston fits SPY to 52 bp RMSE),
while the approximation's error against the Monte Carlo there is 0.3 bp. The
criterion measures the fit, not the approximation.

**What the site sees** (rho_{v,r} = 0 by default, #665; sigma_r ~1 %): on
SPY's stored surface the fit's approximation error against the Monte Carlo,
at T ~ 1 and 2, drops from 12.8 bp (H1-HW) to 2.2 bp, AAPL's from 6.8 to 1.4
bp; the fitted parameters move little (SPY kappa 3.049 -> 3.109, xi 1.132 ->
1.136, v0, theta and rho by under 0.2 %) and the fit's RMSE improves from 52.3
to 51.9 bp (AAPL 77.1 -> 76.9). Displayed prices move: SPY's 1-year
at-the-money call, Monte Carlo of each fit on the same paths, +0.080 (paired
s.e. 0.0014) on 69.72, +0.11 % or about 3 bp of vol. No warning appears on
the site's defaults.

**Cost.** Per u, 8 to 14 us against H1-HW's 4.6 to 6.8 (one thread); a
30-quote surface 21 ms against 1.8 ms at rho_{v,r} = 0, 19 ms against 8.9 at
+0.5. To keep the calibration within a few seconds, the multi-start search
runs on H1-HW and Levenberg-Marquardt polishes its winner on the linear
stand-in, the Jacobian's five columns on separate threads
(`LevenbergMarquardtSettings::jacobian_threads`, bit-identical fits); the
polished parameters equal the full multi-start's on the stand-in to the
printed digit, SPY and AAPL. SPY's calibration, on the loaded shared server:
0.8 s -> 2.3 s on 56 CPUs, 3.1 s -> 5.7 s on 2 (the API container's), at
rho_{v,r} = 0; 4.0 -> 5.5 s and 14.4 -> 17.2 s at -0.29 (H1-HW's own
numerical integral dominates there). The fit is cached per surface and
correlations.
