# WP 34 — Literature reference corpus: published values and identities as tests

| | |
|---|---|
| **Status** | *Done* (2026-12-17). All fifteen lots (0 to 14) are on `main` and the tracking issue #481 is closed; #505 (Heston QE realised-variance step bias, 0.06 standard error of the page's price) was measured three times and closed as not adopted (§ #505 batch 16); #714's remainder, #746 (HHW approximation at BENCHOP-SLV 3), is done (§ #769, § #746 item 2); its exact route is right at a small vol of vol too (§ #852), its calibration keeps iterations for the exact route (§ #862), and a series cut too early (§ #851) or a stand-in too far from the model below xi 0.05 (§ #854) is refused; the model prices on the GPU too (§ #751) and has first-order adjoint risks, QE's own path differentiated (§ #749). History of the lots: Lot 0: corpus format, the C++ runner `testLiteratureCorpus` and the migration of the 64 literature cases of AgenticEnv (Hull 11e, Longstaff-Schwartz 2001) done; the 5 trinomial and PDE cases flagged for #410 and #411 pass since those fixes and lost the flag. qmharness reads the corpus from the repo (AgenticEnv PR #113). Lot 1 (model-free identities) done: `testModelFreeIdentities` checks Merton's bounds, parity, strike convexity and homogeneity on the analytic, CRR, trinomial, PDE and Monte Carlo engines, Reiss-Wystup, Breeden-Litzenberger, the Black-Scholes PDE residual of vanilla, digital and barrier prices, and the Black-76 and Bachelier implied-vol round trips. It found no discrepancy. Its Black-76 round trip, which Newton from 0.2 met only to 1e-10 · F / vega, now runs on Jäckel's Let's Be Rational (#483): every invertible point within 2 eps (sigma + price / vega) of a 50-digit oracle, NaN only where the time value is lost under one ulp of the price, 2.3 times faster than the old solver. The trinomial tree satisfied parity only to its discretisation error, because it matched the log-price moments rather than the forward; since #484 it matches the forward exactly and parity holds to 1e-13. Lot 2 (Americans) done: an independent oracle written from Andersen-Lake-Offengenden 2016 (`tests/support/american_put_alo.hpp`) reproduces the paper's Tables 2 and 3 to their last digit, and holds the engines in `testAmericanOracle`. It found that Longstaff-Schwartz's "finite difference" column is low by up to 0.0087 (the 0.01 band of those corpus cases is the reference's, not the engines'), that Ju 1998's 40 TRUE values are good to 3e-4 (pinned in `ju_1998.yaml`), and measured the engines: PDE 3.6e-5 at 1000 x 1000 (order ~2), CRR 4.7e-4 and trinomial 9.7e-4 at 2000 steps (order one, oscillating), LSM 2 to 6 standard errors low (Bermudan and policy bias). Issues #486 (an ALO engine) and #484 (trinomial) hold what the papers announce better. #488 is done: an opt-in Andersen-Broadie dual bound of the LSM rule (`engines/mc/lsm_dual.hpp`, `PricingSettings::lsm_dual_paths`, off by default) brackets the exact Bermudan and the American on all 20 Longstaff-Schwartz puts (gap 0.007 to 0.096 with 1000 x 500 paths, about 11 to 43 s a row on 8 threads, `qm_lsm_dual_bench`); an exact Bermudan oracle (`tests/support/bermudan_put.hpp`) shows the 50-date Bermudan 0.003 to 0.009 below the American, the rest of the LSM's shortfall being its rule. The exercise-frequency Richardson extrapolation removes the Bermudan gap on exact Bermudans (to 1.5 %) but not on LSM prices (within 2 s.e. of the American on 12 of 20 rows: the rule's shortfall does not fall with more dates), so it is not exposed. #487 is done: the binomial engine also builds Leisen-Reimer and BBSR lattices, and BBSR is the American default (4.1e-4 at 250 steps against CRR's 5.5e-4 at 2000, its error falling on all 20 puts); Leisen-Reimer only halves CRR's error on these Americans, not the 9-10x of its paper, though it is of order 2 on Europeans. The corpus runner now prints and records how much of its tolerance each case uses. Not done in lot 2: the Broadie-Detemple grid, BENCHOP problem 1, Ju's deltas (Table 5) and the perpetual limit, left for a later pass with the Greeks. Lot 3 (barriers, digitals, lookbacks) done: two oracles written from the papers, `tests/support/discrete_barrier_oracle.hpp` (discrete single barriers by a density recursion, 1e-9 against Fusai-Abrahams-Sgarra 2006's ten digits) and `tests/support/lookback_oracle.hpp` (Goldman-Sosin-Gatto and Conze-Viswanathan closed forms, discrete lookbacks by the Lindley recursion, 5e-6 against Broadie-Glasserman-Kou 1999 Table 3), hold the engines in `testBarrierLookbackLiterature`. Findings in the papers, each confirmed by an independent recomputation: Fusai et al. Table III's footnote gives sigma = 0.1 where its source (Fusai-Recchioni 2007) and a Monte Carlo say 0.2; their continuity-correction column uses beta = 0.5826, the library the exact -zeta(1/2)/sqrt(2 pi); BGK 1997's "True" column is good to 1e-3; BGK 1999 Table 4 is good to 1.5e-4 with one row 5.9e-4 off, and its Table 2 "analytic" value 1.1e-6 low; Conze-Viswanathan Table II prints 18.92 for 18.926. Engines: Monte Carlo on dates within 2 standard errors of the exact discrete barrier and lookback prices; the PDE at second order in space but dominated by its time steps per monitoring interval (#489, fixed: at least 32 steps an interval and a grid concentrated at the barrier, so the registry's defaults hold Fusai's rows to 1.3e-4 where they left up to 2.8e-2); the Analytic discrete barrier was the BGK shift, up to 16 % off near the spot (#490), and is now an exact backward quadrature of the transition density (`engines/analytic/discrete_barrier.hpp`), on every Fusai row to 6e-11 and the oracle to 1e-7 on all sixteen kinds of contract; the PDE digital beats Pooley-Vetzal-Forsyth (1.8e-6 at 400 cells against their 7e-6 at 641) with exact delta and gamma, and the Analytic digital, which returned no greeks, has its closed-form ones since #491. The Hull lookback corpus cases now pin the exact discrete prices at 1095 dates with a 3.5-standard-error tolerance (was 0.02, about 20). Not done in lot 3: Carr-Lee put-call symmetry and BENCHOP's barrier problem, left for the pass with the Greeks; there is no double-barrier engine outside the PDE, whose Kunitomo-Ikeda and Fusai double knock-out tests pass. Lot 4 (Asians) done: an oracle written from Vecer 2001-2002, `tests/support/asian_vecer_oracle.hpp` (the one-dimensional PDE of the replicating strategy, continuous or on any fixing dates, with dividends, Richardson in space), reproduces Linetsky 2004's ten decimals to 2.2e-10 and all 15 cells of Cerny-Kyriakou 2011 Table 3 within their seven-decimal rounding, and holds the engines in `testAsianLiterature`. Finding in the papers: Cerny-Kyriakou's Table 3 states neither the rate nor whether S0 counts in the average; the oracle identifies r = 0.1 and 51 points, S0 included (other conventions miss by more than 0.1). Engines: the Monte Carlo (arithmetic with a geometric control, geometric, and local vol on a flat surface) within 1.4 standard errors of the exact discrete prices on its round(252 T) dates; the Analytic geometric price is the Kemna-Vorst closed form to 1e-12, and its five greeks, once wrong (delta 0.547 for 0.528, rho 66.6 for 27.0), differentiate it since #492; the Analytic arithmetic engine is Turnbull-Wakeman, 0.12 % to 2.6 % too high on Linetsky's cases; since #493 it is kept as a labelled approximation, and the default of `POST /price/option/asian` is a PDE engine written from Vecer (2001, 2002) in the library (`engines/pde/asian_vecer.hpp`), on the Monte Carlo's own fixing dates: Linetsky to 7e-10, Cerny-Kyriakou within their seven decimals, the oracle on the round(252 T) dates to 2.3e-9 relative, about 20 ms a price and 200 ms with its five greeks, checked against central differences of the oracle and by put-call parity. Hull Example 26.3 (5.62) is Turnbull-Wakeman itself; the exact price is 5.5616. Not done in lot 4: geometric Asians under Heston (Kim et al. 2016: no Heston Asian engine in the registry), Rogers-Shi and Curran bounds (the exact oracle makes them redundant as checks). Lot 5 (Heston) done: an oracle written from Lewis 2001 with the little-trap characteristic function (`tests/support/heston_lewis_oracle.hpp`, adaptive Gauss-Kronrod) reproduces Lewis's 18-digit reference prices to 3e-14 and holds the engines in `testHestonLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: Lewis's prices, known only through QuantLib's transcription, are right to 1.5e-17; Kahl-Jaeckel's 4.95212 % is 4.9521147 % (good to their 1e-6 integration tolerance); Fang-Oosterlee's T = 1 value 5.785155435 is good to 6e-10, their T = 10 value 22.318945791474590 is 3.2e-10 off (Carr-Madan noise), and the 5.785155450 later papers quote is 1.9e-8 off; BENCHOP prints problem 4's parameters but not its reference prices (recomputed). Identities: xi -> 0 is Black-Scholes on the integrated variance at the theoretical orders (O(rho xi), O(xi^2) at rho = 0); put-call symmetry holds at rho = 0 and zero carry, and fails otherwise. Engines: COS on a wide range (L = 30, N = 2048) equals the oracle to 1.2e-10 on all 12 cases, and since #471 so does its default: the range is Fang-Oosterlee's (49), L sqrt(c2 + sqrt(c4)) with L = 14 and c4 by finite differences, and N doubles from 160 until the characteristic function's tail is below 1e-12, so all 12 cases hold 1e-10 (the old L = 10 on sqrt(c2) missed Fang-Oosterlee's own case by 3.0e-4 and Kahl-Jaeckel's by 2.1e-4); the 2D PDE meets BENCHOP's 1e-4 target at 400 x 200 x 200 (1.4e-5); QE Monte Carlo and the site's scripted Monte Carlo (QE, 64 steps a year) within 2 standard errors, the scripted Euler of the adjoint runs too; the 16-batch RQMC standard error is noisy, its z tails heavier than Gaussian (#494). Not done in lot 5: Hull-White and Romano-Touzi mixing (conditional Monte Carlo), Carr-Madan (no such engine), Heston digitals (P2). Lot 6 (jumps) done: oracles written from the papers, `tests/support/jump_diffusion_oracle.hpp` (Merton's Poisson series with its delta and gamma, the digital, and Lewis's Fourier integral for Merton, Kou and Bates on `tests/support/lewis_fourier.hpp`, now shared with lot 5's Heston oracle), hold the three jump models in `testJumpLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: d'Halluin-Forsyth-Vetzal 2005's eleven Merton "exact" values (call, put, digital put) and three Kou calls are right to six decimals (their own PDE stops 3.4e-5 short on Kou); Patel-Mehra 2018 Table 2 is right except the gamma at S = 100, truncated (0.048825 for 0.0488257); Kou 2002's footnote value 9.14732 is right; BENCHOP problem 5 prints parameters only (recomputed), and its formula (A13) equals the lambda (1 + k) series to 1e-31. Identities: Merton series = Fourier to 1e-11; lambda = 0 is Black-Scholes; Kou with eta1, eta2 -> infinity tends to Black-Scholes at order 1/eta^2; Bates with xi -> 0 is Merton at O(rho xi), O(xi^2) at rho = 0. Engines: Merton Monte Carlo (exact steps) within 1.6 standard errors of all eight cases and its AAD delta matches Patel-Mehra's; Kou Monte Carlo within 1.5 standard errors of the published cases, and its AAD jump_prob_up risk is exact (the inverse CDF is continuous at the side boundary); Bates Monte Carlo (full-truncation Euler, 1/50) within 1 standard error of the oracle. Discrepancies: the AAD jump_intensity risk of the three jump models missed the jump count, 25.9 for 16.4 on BENCHOP problem 5; since #495 the first-order adjoint engines add the count's likelihood-ratio score, and the risk is within 0.7 standard errors of the oracle's central difference on Merton, Kou and Bates (the second-order engine refuses a jump model); the Kou model applied at most 10 jumps per step and prices a European in one step, so at lambda T = 7 its spot was no longer a martingale (99.799 for 100); since #496 the budget is sized so that P(N > budget) < 1e-16, and the mean is 100.017 (se 0.04). Not done in lot 6: Kou-Wang 2004's American, lookback and up-and-in tables and the American puts of d'Halluin et al. and Patel-Mehra (no jump engine for early exercise or continuous monitoring), Petrella-Kou 2004 (not fetched), Haug's Merton grid (not in the kbase), Kou's Hh closed form (the 40-digit Fourier recomputation and Kou's own value stand in for it). Lot 7 (local vol and SLV) done: `testLocalVolLiterature` holds the library to BENCHOP-SLV (von Sydow et al. 2019, tables A3-A6: Heston and QLSV calls and continuous double no-touch, Feller violated). The reference values are read from the journal article's text layer and ingested in the kbase (`von-sydow-et-al-2019-benchopslv-article`, AgenticEnv PR #115). QLSV is the library's SLV with leverage 0.01 S, and the leverage grid represents it exactly on two strike nodes. Findings in the papers: A3 is right to 3e-14 (Lewis). QLSV's spot is a strict local martingale (vol 0.01 S^2 sqrt(v); E[S_T] = 124.75 for S0 = 125), so the A5 calls are the parity value P + S0 - K, which every PDE with a linear far boundary computes, and not E[(S_T - K)+]: the Monte Carlo call sits 0.24 below A5, by the martingale defect, while the puts agree. Identities: SLV with a constant leverage c is Heston with (c^2 v0, kappa, c^2 theta, c xi, rho) (PDE within 4.3e-5 relative, Monte Carlo within 0.2 standard error). Gyongy's round trip (Dupire's formula on exact Heston prices, then the library's 1D local-vol PDE) gives Heston back to 2.1e-5 at the money and 1.1e-3 in the wings; a coarse grid gave 0.036. Black-Scholes as a flat surface was already covered by `LocalVolMC.FlatSurfaceMatchesBSCall` and `DupireFromSVI.RecoversTheConstantVolatilityOfAFlatSurface`. Engines: the 2D PDE at the production grid (400 x 200 x 200) meets all twelve cases within 3.2e-4 on calls and 6.7e-5 on double no-touch, except the QLSV call at S0 = 125 (since #497, which sizes the x domain by the leverage: every call within 7.7e-5, the QLSV call at S0 = 125 included, and the double no-touch within 8.4e-5, A4 at S0 = 125). The SLV Monte Carlo (QE, 1/100) is within 1.2 standard errors on the Heston calls, and within 0.7 on the QLSV puts at 1/400. Discrepancies: the 2D PDE's x domain ignores the leverage, so the QLSV call at S0 = 125 floors at -2.22e-4 until the domain widens (#497, pinned; since #497 the domain widens by the leverage on the body of the distribution, with cells added at the same spacing, and that call is within 4.7e-7 at the default grid (-9.6e-6 at 800 x 400 x 400), the calls within 7.7e-5 and their tolerance down from 2e-4 to 1e-4 (`QlsvCallConvergesOnTheLeveragedDomain`; WP 33 §12). The PDE converged at first order in v when Feller is violated; since #498 the v grid's sinh concentration tightens by min(1, nu)^(3/2), nu = 2 kappa theta / xi^2, which restores second order and cuts the A3 ATM call's error at the default grid from 2.9e-4 to 7.7e-5, and the call tolerance from 5e-4 to 2e-4 (#498). Not done in lot 7: the double no-touch by Monte Carlo (continuous monitoring: survival bridges run only under Black-Scholes and local vol, and the daily knock-out bias is #467), the scripted SLV route, and calibrated SLVs (already tested in `testSLVPDE` and `testSLVHestonExotics`). Lot 8 (SABR, CEV, Bachelier, rough Bergomi) done: two oracles written from the papers, `tests/support/sabr_oracle.hpp`, hold the library in `testSABRLiterature`: Antonov-Spector 2012's exact SABR price at rho = 0 (a two-dimensional integral, 10 ms) and Cox-Schroder's CEV price (Poisson sums of incomplete gamma functions), both with the forward absorbed at 0 and both backed by a 40-digit mpmath recomputation. Published values: BENCHOP-SLV problem 1 (tables A1 and A2, from the article's text layer). Antonov-Spector reproduces set I (rho = 0, T = 2), which BENCHOP computed by another exact formula, to 2e-16. Set II (rho = -0.6, T = 10) is an ADI value with no independent route. Identities: CEV at beta = 0 is the absorbed Bachelier, by reflection (3e-16). SABR tends to CEV at O(nu^2). Hagan 2002's implied vol is exact to O(T^2): against the exact price its vol error falls by 4.2 to 4.4 when T halves, and the same holds against CEV at nu = 0. At beta = 0 Hagan's formula is the Bachelier price without the boundary (Choi et al. 2022), to better than O(T^2). Schachermayer-Teichmann's at-the-money bound holds, and the gap follows the series of Phi to x^6. Rough Bergomi: E[V_t] = xi0(t), flat or on a curve, read through the log contract (0.1 standard error). At H -> 1/2 and rho = 0 the hybrid engine equals Hull-White mixing on our own lognormal variance (0.5 standard error). The hybrid scheme's own variance of W^alpha falls 0.05 % short of t^(2H), so E[V_T] is 0.1 % low, below any test's resolution. The discretised spot is a martingale step by step whatever rho, so Gassiat's martingale condition cannot show in the engine. Engines: the arbitrage-free PDE at nu = 0 is CEV at second order (3.7e-6 at 400 points). Discrepancies: Hagan 2002 and the arbitrage-free PDE carry their asymptotic error onto BENCHOP. That is +1.9 % to +2.4 % (Hagan) and +1.6 % to +2.1 % (PDE, converged in its grid) on set I, and +17 % to +36 % and +8 % to +20 % on set II. The library had no accurate SABR pricer at long maturities (#500, gaps pinned); since #500 it solves SABR by its 2D PDE in (F, ln alpha) (BENCHOP-SLV set I within 0.73 bp of vol, the exact rho = 0 price within 0.8 bp at 10 and 20 years, Antonov-Spector's Monte Carlo within 9 bp), and since #632 that PDE is a registry pricer (forward option, SABR, PDE) shown on the Rates page next to Hagan's swaption price, with a warning past 5 bp of lognormal vol between them; since #632's second part, our own GPU Monte Carlo of the 18 Antonov-Spector tables (2e7 paths a table, the call through the put and parity, standard errors 0.5 to 1.4 bp of vol, `qm_sabr_antonov_spector_mc_bench`) puts the paper's values outside 3 of its standard errors in 13 of 54, by up to 7.8 bp (table 1 at K = 0.4 6.6 bp below, table 18 at K = 1.6 7.8 bp above, both repeated on independent seeds), while the PDE is within 2.9 bp of it everywhere: the residuals are the paper's Monte Carlo, and `testSABRLiterature` holds the PDE to our Monte Carlo at 1 bp + 3 standard errors (the paper's tables keep 10 bp). A PDE-above-MC gap of 1.5 to 2.9 bp at beta = 0.3, rho = -0.8, T = 20, seen on independent seeds and at half the step, is #690. The PDE's profile (#632): 85 to 61 ms per strike with the same bits (the x-line solves four lines at a time, the mixed term's x-derivatives once per row, fused passes); at rho = 0 the y direction dominates its error, at rho != 0 the default grid is balanced, so the two-scale x grid #632 proposed has no cheap gain and was not made. The SABR Monte Carlo's Euler step on the forward, floored at 0, was biased high at first order in the step: +0.42 % on set I and +3.6 % to +4.0 % on set II at the default 1/50, 5 to 8 standard errors (#499). It now steps the forward conditionally on the vol path, by the exact absorbed-CEV transition (a Bessel process in F^(1-beta), its distribution function inverted on one gaussian): exact at rho = 0 up to the trapezoid on the integrated variance, within 3 standard errors of both sets at the default step; at rho != 0 the correlation shift leaves a first-order error, +1.9e-4 (+0.4 %) on set II at 1/50. The step costs about 0.55 µs against 0.03 µs for Euler (15 s for the largest distribution of `/simulation`, 20k paths over 5 years). The maintainer decided on 2026-12-13 to keep the most accurate scheme on the CPU, as the oracle, and to seek performance on the GPU (#600). The bias at rho != 0 is gone since #601 (a Strang split of the correlation shift: +1.6e-6 at the money of set II at 1/50, std error 1.6e-5 on 64M GPU paths, where the Lie split left +1.9e-4); since #602 `simulate_sabr_paths` (the `/simulation` page's paths) takes the same step. `SABRSimModel.AtmPriceMatchesHaganBlack76` passes only through its 0.3 absolute band, which hides this bias. Not done in lot 8: the Antonov-Spector tables (Monte Carlo values to two decimals of vol at rho != 0, soft references at most), Bergomi 2005's values (two-factor model, not in the library), rough Bergomi below H = 1/2 against an exact Cholesky simulation of W^alpha, and the CEV Monte Carlo at beta = 0. The scripted route has no SABR model. Lot 9 (multi-asset and quanto) done: oracles written from the papers, `tests/support/multi_asset_oracle.hpp`, hold the library in `testMultiAssetLiterature`: Margrabe, Stulz's min and max (bivariate normal, and an independent integration over one asset), spreads of up to three assets by conditional Black and nested Gauss-Kronrod, baskets of any size by Choi 2018's rotation (exact in the first factor, Gauss-Hermite on the rest), and Deelstra-Liinev-Vanmaele 2004's comonotonic upper and conditional lower bounds. Published values: Choi 2018 tables 4-9 (Dempster-Hong spread, a correlation sweep, Krekel's four-asset basket over strike, correlation and volatility, the G-7 basket) to their seven decimals, Li-Zhou-Deng 2010's three-asset spreads to four decimals, Deelstra et al.'s 24 LBFA1 lower bounds to four decimals; BENCHOP problem 6 is Margrabe. Since #502 the library has its own analytic engine for these (`engines/analytic/multi_asset.hpp`, a separate implementation the oracles hold): Margrabe, Stulz's calls and puts on the min and max through Genz 2004's bivariate normal (within 1e-14 of the oracle's integral), and any basket or spread by Choi's rotation, every real crossing of the strike found in the first factor, adaptive Gauss-Hermite on the rest; it meets every published value above, Choi's G-7 basket in 0.2 to 1 s. Since #606 it also prices calls and puts on the min or the max of three assets (Johnson 1987, a trivariate normal by Plackett's reduction as Genz 2004, within 3e-16 of the oracle's integration), meets Boyle-Tse 1990's Johnson values (Tables 2-7) to half a unit of their third decimal but for two printed values off by 0.9e-3 and 1.0e-3 where the oracle agrees with the engine, and the Pricing page offers Analytic for the basket call, the outperformance option and the three-asset worst-of and best-of calls (each asset at its smile's vol at k x its spot, deltas and vegas by bumps). Findings in the papers: Li-Zhou-Deng's text gives sigma = 0.5 for the three-asset table, which only sigma = 0.6 reproduces; Deelstra et al. print LBFA1 = 11.3112 for 11.3113 once, and their two-decimal Monte Carlo column is off by up to 0.033, four values below their own lower bound. Krekel's correlation and volatility sweeps need 35 Gauss-Hermite nodes a dimension to reach Choi's seven decimals (17 miss by 2e-5). Identities: min + max = the two vanillas, the puts by parity, the spread at K = 0 is Margrabe, lower <= exact <= upper and all three equal at rho = 1, one asset is Black-Scholes, the quanto at rho = 0 is Black on the foreign forward and its calls minus puts a quanto forward. Engines: the basket Monte Carlo (script route) within 3 standard errors on every published case, BENCHOP problem 6, one asset and perfect correlation; worst-of and best-of calls and puts within 3 standard errors of Stulz; the quanto Monte Carlo engine and a simulation on the two domestic tradables X and S X both match the analytic quanto. No library discrepancy. Issues opened: the analytic quanto rejected fx_vol = 0 and vol = 0, two valid limits (fixed in #501, with the Black-Scholes engine's sigma = 0 limit, NaN before); the library prices baskets, spreads and rainbows only by Monte Carlo, where Choi, Margrabe and Stulz give exact prices (#502). Not done in lot 9: Krekel et al. 2004's own tables (not in the kbase), Hurd-Zhou 2010's Fourier spreads under stochastic vol and variance gamma (no such model for two assets), Deelstra et al.'s Table 3 (its strike is not printed), and Kirk's approximation (not in the library). Lot 10 (variance and volatility swaps) done: an oracle written from the papers, `tests/support/variance_swap_oracle.hpp`, holds the library in `testVolDerivativesLiterature`: exact discrete variance strikes under Black-Scholes, Heston and Bates from the moments of the variance (integrated on the triangle u <= w, where the covariance kinks; Choi-Kwok 2023 eq. 49 to 1e-17), and volatility strikes by the Laplace transform of the realised variance, E sqrt(V) = (1 / 2 sqrt(pi)) int (1 - L(s)) s^(-3/2) ds (fixed Gauss-Legendre panels with an analytic tail; continuous Heston, Merton and Bates, discrete Black-Scholes with log-normal jumps). Published values: Broadie-Jain 2008 Tables 3, 5 and 6 and the VIX of eq. 6.4, Demeterfi-Derman-Kamal-Zou 1999 Tables 1 and 2. Findings in the papers: Broadie-Jain's Table 5 has five misprints, each recomputed two ways (Black-Scholes weekly and daily variance strikes 13.33 and 13.27 for 13.393 and 13.287, the monthly volatility strike 13.54 for 13.582, J weekly 13.39 for 13.402, J monthly volatility 12.80 for 12.831; the printed Black-Scholes daily volatility strike exceeds sqrt(K_var), against Jensen). Their SVJ values follow from a jump mean a = -0.1389, not the printed -0.12 (13.056 % continuous instead of 13.261 %); with it the volatility strike, the VIX and Table 6 come out without further fitting, but the monthly discrete strike prints 14.06 % where the paper's own Table 3 has 13.891 and the oracle 13.909 (a Monte Carlo of the model: 13.902 +- 0.11). DDKZ Table 1 uses T = 90 / 365, not the T = 0.25 the text states (419.8671 to 5e-5); its Table 2 exact column is right without skew and wrong with it: it lands on the paper's own approximation Sigma0^2 (1 + 3 T b^2) instead of the replication (30.12 for 30.22 and 33.45 for 32.33 at b = 0.1 and 0.3). Identities: the discrete strike tends to the continuous one at order 1 / n (Broadie-Jain Prop. 4.2); the log contract replicated from the library's COS Heston prices is the expected variance to 5e-15; at rho = 0 the ATM-forward implied vol <= the volatility strike <= sqrt(K_var). Engines: the Black-Scholes variance swap Monte Carlo within 3 standard errors on its schedule (daily, monthly, with a dividend), the volatility swap Monte Carlo against the exact discrete Laplace value, the site's scripted Heston Monte Carlo (QE, `realised_swap`, on the GPU) within 3 standard errors of Broadie-Jain's SV strike monthly, weekly and daily at 252 steps a year. Discrepancies: the Analytic Black-Scholes variance swap priced the continuous strike sigma^2 whatever its observation dates, while the Monte Carlo prices the schedule (#504, fixed: it adds sum mu^2 dt_i^2 / T, exact for any schedule); the scripted Heston QE carries a second-order step bias on realised variance, -1.3e-6 (7e-5 relative, 4 standard errors at 4 million paths) at the route's 64 steps a year (#505, pinned with its series; three corrections tried and not adopted, section 10 and § #505 batch 16). Not done in lot 10: discrete Heston and SVJ volatility strikes (Monte Carlo only, no Laplace route for the discrete Heston sum) and DDKZ Table 3 (delta skew). The J, SV and SVJ engines came with #506: analytic variance swaps (discrete and continuous) under Heston, Bates and Merton, volatility swaps under Black-Scholes and Merton (discrete and continuous) and Heston and Bates (continuous), written apart from the oracle (the moments of v in closed form, a trapezoidal rule in log u on the transform); every Broadie-Jain value above is now the engine's, within 1e-13 (variance) and 1e-12 (volatility) of the oracle, Choi-Kwok to 1e-14, and a Merton Monte Carlo of the templates within 3 standard errors. Found then: the oracle's discrete jump volatility strike lost 1.5e-9 to the rounding of 1 - sum p_k near s = 0 (fixed; checked at 40 digits). Lot 11 (rates and hybrids) done: an oracle written from the papers, `tests/support/short_rate_oracle.hpp`, holds the library in `testRatesLiterature`. It covers CIR bond options through the non-central chi-square CDF (Cox-Ingersoll-Ross 1985, Brigo-Mercurio eq. 3.78), summed from the Poisson mode so that short expiries do not underflow, and coupon-bond options by Jamshidian's decomposition. It also covers Vasicek's bond with ln A as a series, stable down to the Ho-Lee limit a = 0; Henrard 2009's exact Hull-White swaption (Theorem 2) and his corrector approximation (Theorem 4); Black-Scholes under Hull-White rates (Rabinovitch 1989 after Merton 1973); and Heston-Hull-White at zero rate correlations, by Lewis's integral. A 40-digit mpmath recomputation backs every value; for CIR it uses a second route, the payoff integrated against the T-forward density. Published values: Fusai-Roncoroni 2008 Table 6.25 (CIR coupon-bond options, to all eight digits); Hull-White 1990 Tables 1 and 2, CIR rows (bond options and caps, two decimals, page images re-read); Rabinovitch 1989 Table 1 (all 28 prices); Hull-White 1996 Exhibit 10 (1.8093, on the DM curve of Exhibit 3, which needs 3 x 365 and 9 x 365 days); BENCHOP-SLV Table A7 (to 1e-11). Findings in the papers: Fusai-Roncoroni's Table 5.16 has no exact column (its PDE is off by up to 1.1e-3, Sankaran's approximation by up to 3.2e-2). Hull-White 1990's CIR values run a few 1e-4 high, so three bond-option cells round up across a boundary (1.24 for 1.2348, 2.21 for 2.2043, 0.60 for 0.5944). The 4- and 5-year at-the-money caps print 2.63 and 3.32 for 2.6230 and 3.3118, and 3.32 contradicts the table's own implied volatility (14.65 % gives 3.3145). The caps include the first period, fixed today. Rabinovitch's eq. (8) subtracts 2 rho sigma delta, so his rho is the stock-bond correlation, though the text defines it with the short rate. One of his values (10.83) sits 5e-6 past the rounding boundary. BENCHOP-SLV Table A7's caption says Heston, but the values are problem 3's Heston-Hull-White. Identities: Henrard's Theorem 2 equals the library's Hull-White swaption to 3e-16 on four shapes and strikes 300 bp either side. His corrector stays within his stated 0.025 % of Black volatility (5.6e-5 at worst). A one-period payer swaption on Hull-White fitted to a Vasicek curve equals Vasicek's caplet, (1 + K d) puts on the bond (1e-12). Cap - floor = the forward swap (1e-14). Vasicek tends to Ho-Lee at order a. sigma -> 0 gives intrinsic forward values. Heston-Hull-White tends to Black-Scholes under Hull-White at order xi, and to Heston as sigma_r -> 0 (Grzelak-Oosterlee 2011). Engines: the Gaussian analytic bond options equal Jamshidian's formula to 1e-13. The curve-fitted Hull-White closed form reproduces Hull-White 1996 Exhibit 10. The equity-rates hybrid (exact Gaussian steps) is within 2.6 standard errors of the closed form on all 14 of Rabinovitch's rows, rho = +-1 included. Discrepancies: the registry lists analytic CIR bond options, caplets and caps; all three threw until #515, and now price the CIR 1985 closed form through a library non-central chi-square (`utils/special_functions.hpp`), equal to the oracle to 1e-13. Vasicek's ln A cancelled two O(1/a) terms: 1.5e-9 relative at a = 1e-4, 2.9e-4 at 1e-6, and not finite at 1e-8, in `VasicekModel`, `HullWhiteModel` and `VasicekSimModel`, whose step variance of the integrated rate also lost digits as 1/(a dt)^2 (1.5 % at a = 0.01 on a daily step). Since #516 all three evaluate the functions of a tau by series (`models/rates/vasicek_series.hpp`) and are exact down to Ho-Lee. The short-rate Monte Carlo steps r by Euler (CIR with reflection) and is biased high at first order in the step: z = 19 (CIR) and 10.5 (Vasicek) at the default 1/252, at 1,000,000 paths (#517, pinned with its series). The Hull-White Bermudan lattice is 2.9e-4 off Exhibit 10 at its default grid, as close as Hull and White's own 500-step tree, but its error is not monotone because the kink falls between nodes (#518). BENCHOP-SLV problem 3 (Heston-Hull-White) is priced since #519 by the script model `heston_hull_white` (Heston by QE under curve-fitted Hull-White, CPU, prices only), within 0.4 standard errors of Table A7 at 2^21 paths (`testHestonHullWhite`). With the rates correlations set (rho_{S,r} = -0.5, rho_{v,r} = 0.5, issue 616 item 3) and Feller badly violated, the step converged at a log-log slope near 0.3: measured 2026-12-17 with coupled levels (the coarse step's normals the sums of the fine ones, 2^24 to 2^26 paths, a 10-year at-the-money put near 32.36), switching each correction off in turn, the variance-rates coupling (z_v's Gaussian copula through QE's map) carries it: without its correction the price moves by -0.065, -0.071, -0.049 per halving from dt = 0.3125 to 0.078; the equity-rates trapezoid weighs little there (beta = -0.058) but dominates at rho_{S,v} = 0 (beta = -0.58: 0.008, 0.037, 0.051 without it). With both corrections (since 139feda2) the bias, summed from the level differences of three independent runs, is 0.20, 0.118, 0.046, 0.020, 0.0105 at dt = 2.5 to 0.156, a slope of 1.06, the two halvings below dt = 0.078 moving it by 0.0009 and 0.0011 +- 0.002; the Feller-satisfied and uncorrelated controls converge at first order with or without the corrections. The corrections' table was itself off near 0 and at QE's switch of branch, where both factors jump (up to 1.7 % and 5.3 % on problem 3, 38 % at xi = 2): it is now graded towards 0 and keeps each branch's limit at the switch (within 0.03 %, 0.3 % at xi = 2, `CouplingTableMatchesTheOneStepMomentsOfQe`), which moves prices by 0.001 at most at dt <= 0.3125 on the same paths (0.005 at dt = 2.5). Not done in lot 11: Hull-White 1990's extended-Vasicek rows (they need a time-dependent mean reversion fitted to CIR's B(0, T), which the library lacks), Hull-White 1996's tree exhibits (tree-specific), and Schrager-Pelsser's approximation (Henrard measures it against his corrector). Not done either: QuantLib's high-precision Vasicek, G2++ and futures-convexity values (not kbase documents; the Ho-Lee identity and the stable oracle cover the first), and Gurrieri et al.'s calibrations (market data). Curve repricing by the curve-fitted Hull-White model is already in `testRates` and `testHybrid`. Lot 12 (FX and commodity) done: `testFxCommodityLiterature` and `tests/literature/hull_11e_fx_commodity.yaml` (Hull Examples 17.2, 20.1, 18.7), with an independent oracle in `tests/support/fx_commodity_oracle.hpp` (Garman-Kohlhagen, the four FX delta types, strike from delta, delta-neutral strikes, Hagan at beta = 1, Schwartz-Smith eq. (9) and section 3.2, Gibson-Schwartz). The library's Garman-Kohlhagen engine and delta reproduce Clark 2011's EURUSD 1Y market (ATM 1.3620, market strangle strikes 1.5449 and 1.2050, Table 3.8 to six decimals) and Reiswich-Wystup 2012's one-month EURUSD and USDJPY strangles (0.0254782 and 1.67072, the USDJPY strikes 94.55 and 87.00 found with the premium-adjusted delta Delta - V / S); the library's Hagan formula reproduces Clark's SABR smile (Table 3.7, risk reversal -0.60 %). Paper findings: Reiswich-Wystup 2012's tau = 0.0849 is 31/365 (with 0.0849 both prices miss by 1.9e-4 relative), and their Table 4 gives USDJPY's ATM as the pips delta-neutral strike 90.86 where premium-adjusted deltas give 90.52; Clark's Table 3.6 differs from its exact Table 3.8 by 1-2e-6 on identical inputs; Schwartz-Smith's section 3.2 mean drops lambda_chi's term of E*[chi_t] (the option formula is unaffected); their Table 2 mu_xi is -1.25 % and -3.86 % (the survey's extraction had lost digits). Identities: Garman-Kohlhagen = Black-Scholes with q = r_f (price and Greeks, 1e-13), currency reversal, covered interest parity, the Garman-Kohlhagen PDE on the engine's Greeks (1e-14), Black-76 = Black-Scholes with q = r on the forward, Schwartz-Smith futures = Gibson-Schwartz through Table 1, futures martingale, Schwartz-Smith -> Black-76 as sigma_chi -> 0; `SchwartzSmithSimModel` matches eq. (9) and section 3.2 by Monte Carlo on both Table 2 sets (|z| < 1.4). Issues opened: the commodity Black-76 Greeks were taken in the forward, with theta and rho wrong (rho with the wrong sign), and are spot Greeks since #523; no FX quoting conventions in the library (#524: since in `market/fx_conventions.hpp`, the four delta types, ATM conventions, strike from delta and the SABR and Reiswich-Wystup parabolic smiles from market strangle and risk reversal, `testFxConventions`); Schwartz-Smith is reached by no pricer and has no closed forms nor lambda_chi (#525: since `SchwartzSmithModel`, `CommodityFuture` and `CommodityFutureOption` priced in the registry analytically and by Monte Carlo, lambda_chi explicit in both models, `testSchwartzSmith`). Not done in lot 12: vanna-volga (Bossens et al. 2010; no library engine), Amin-Jarrow two-currency options (left to lot 14 with the cross-currency xVA model), Miltersen-Schwartz. Lot 13 (credit) done: O'Kane 2008 section 7.8's seasoned CDS (the risky PV01 4.2082, the full and clean mark-to-market, the accrued, the replication spread) from the printed discount and survival columns, Merton 1974's Table 1 (60 term premia, read from the page since the kbase missed it), the ISDA "Standard CDS Examples" schedule and coupons on the library's dates, and the Markit 2012 numerical-fix test case; identities in `testCreditLiterature`: the flat-hazard closed forms and the credit triangle, O'Kane's coupon-accrued adjustment, the bootstrap round trip, Merton's risk structure (eqs. (23)-(26), Figure 3), equity = call and debt + put = riskless bond on the vanilla engine, and Black-Cox's survival and stock (oracle `tests/support/credit_oracle.hpp`) against the Reiner-Rubinstein barrier engine. Paper findings: Merton's Table 1 rounds R - r up to the next basis point (59 of 60 cells); O'Kane's RPV01 is his section 6.6.1 approximation (4.6e-5 above the exact one), his replication spread 206.3 bp is protection / RPV01 of the seasoned trade (a new contract's breakeven is 215.4 bp), and his survival column is not the bootstrap of his quotes at R = 40 % before 2Y. Issues opened: no ISDA standard CDS conventions (dated IMM schedule, ACT/360 premium, step-in, seasoned contracts, upfront) (#528, fixed: `instruments/credit/standard_cds.hpp` builds the dated standard contract, `value_dated_cds` gives the full, dirty and clean values, the accrued and the points upfront, `bootstrap_standard_cds_curve` takes IMM-dated quotes and the converter goes both ways; the section 7.8 and "Standard CDS Examples" tests run on it, lot 13's hand construction of the seasoned trade is gone, and the IMM-dated bootstrap of O'Kane's quotes puts the steps at 0.67, 1.17, 2.17 years and matches his survival column's forward rates after 2Y to 0.07 %); the accrued-on-default piece integral loses up to 8 digits just above its Taylor switch, 8.7e-9 relative at x = 1.3e-4, negligible on a price (#529, fixed: the series now runs to |x| <= 1, 7e-16 across the sweep); no Black-Cox model although the barrier engine prices it (#530). Not done in lot 13: Jarrow-Turnbull 1995's binomial example (recovery of Treasury, not modelled), Leland 1994 and Longstaff-Schwartz 1995 (no such models). Lot 14 (xVA and regulatory capital) done: no paper prints an exposure or a CVA reproducible from stated inputs (Gregory's examples come from his spreadsheets and vendor simulations, Brigo-Masetti's tables from a LIBOR market model), so the lot is identities, in `testXvaLiterature`, with the continuous integrals and the two-currency forward variance in `tests/support/xva_oracle.hpp`. Brigo-Masetti 2005 eq. (5.5) and Sorensen-Bollier 1994 on the Hull-White exposure engine, in Gregory 2020 §15.6.1's set-up (a = 0.01, σ = 1 %, notional 1,000, quarterly flows): at every coupon date EE* is the co-terminal payer swaption, ENE* minus the receiver, EFV* the forward swap (within 4 standard errors at 20,000 paths), and the CVA and DVA are the swaption strips. The same for an FX forward on the two-currency engine: EE* is an FX option on the delivery-date forward, whose variance, integrated from the model's stated dynamics, equals the model's Black volatility to 1e-13. Burgard-Kjaer 2011 section 5: CVA + DVA + FCA converge at order one to their eq. (50) (Richardson twice: 1e-8, the n^-3 term), DVA + FCA at s_F = (1 - R_B) λ_B merge into eq. (51)'s closed form, a sold option has no CVA and no funding cost, s_F = 0 leaves the bilateral CVA. Piterbarg 2010 eq. (3.2): the ColVA on the collateralised value gives V e^{-(r_C - r) T} back for forwards and options, both signs of the spread (1e-12 after extrapolation). Gregory's Table 21.4 (text layer read) checks the signs of the twelve xVA Greeks of a 10-year receiver swap on the adjoint risks; his inputs are not printed, so the numbers are not a check. SA-CCR: the five CRE99 worked examples (BCBS 279 Annex 4) were already in `testSaCcr`; their final EADs are images in the kbase, so every example was recomputed from CRE52's formulas in a separate script, which reproduces all the printed figures, and `testSaCcr` now pins the unrounded values to 1e-9 instead of the half-unit of print. No library discrepancy, no issue opened. Observation: the library's FCA, as Burgard-Kjaer's, funds the risk-free value V⁺; Piterbarg's uncollateralised discounting at r_F differs at second order (V(e^{-s_F T} - 1) against -s_F T V), a modelling choice, not a defect. Not done in lot 14: the swaption strip on the GPU exposure engine (CI has no GPU; the CPU and GPU engines are already held together by their own tests), Brigo-Pallavicini 2007's correlated case (the wrong-way-risk model is not theirs; its zero-dependence limit is in `testWrongWayRisk`), Green-Kenyon's KVA and MVA by replication (structure only, no value). Every lot of the plan is now written (decision D2). The 16-batch RQMC standard error of the scripted Monte Carlo, found noisy by lot 5 (#494), measured over 300 seeds (§7): unbiased, with the t(15) tails its 15 degrees of freedom give; the tests keep 3.5 SE, the batch count is the maintainer's decision. The QE step-bias test reads the scheme's expectation from a deterministic recursion and runs in 12 s instead of 1023 s on the CI (§ #726). |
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
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 (corrected, "§ #770") | 0.4 | -151 to -114 | -318 to -274 |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 (corrected, "§ #770") | 0.6-0.8 | +84 to +116 | -167 to -156 |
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

### § #726: the bias test on a deterministic recursion (2026-12-17)

`HestonQeTimeStepBiasOnAMonthlyVarianceSwap` ran four Monte Carlo runs of 4 million paths, 1023 to 1125 s on
the CI's CPU. It now reads the scheme's E[sum of squared returns] from a backward recursion
(`tests/support/qe_variance_swap_oracle.hpp`, a test oracle, generalising `benchmarks/heston_qe_505_rv.cpp`):
the library's `qe_variance_step` on quadrature nodes exact for polynomials in V' (Gauss-Hermite on the
quadratic branch, the atom plus Gauss-Laguerre on the exponential one, Andersen 2008 §3.2 and Proposition 9),
h, q and R on a grid in V read by cubic Lagrange interpolation. An affine surrogate of the step (the
martingale correction's first two cumulants) keeps h, q and R quadratic in V, computed in closed form and on
the grid: both agree to 1e-13, which checks the machinery; the QE value moves by 6e-14 relative when the grid
and the quadratures are refined. A Monte Carlo of the engine (600,000 paths at 16 steps a year) then checks
the recursion within its standard error. The test takes 12 s.

Two findings. `price_by_script` prices every step halved (its bias estimate, WP 26 §9.4), so the site's
"64 steps a year" price is read on 128 steps a year; the recursion must use the refined grid, which also
explains the "4 times smaller bias on BatesSimModel" of § 10 (the bench used Broadie-Jain's option
parameters, kappa = 1.15, against the variance-swap paper's kappa = 6.21 of the test, and unhalved steps). And
the bias is second order once the step is small (ratios 2.1, 3.6, 3.5, 3.8 from 16 to 32, 64, 128 and 252
steps a year), consistent with the dt^3 a step of Var(ln S' | V) above; the Monte Carlo alone read it as first
order. In the template's price: 1.783, 0.832, 0.2335, 0.0664, 0.0177 (exact 2709.969). The engine on the CPU,
4 million paths: 1.830 +- 0.059 and 1.789 +- 0.052 at 16 (seeds 7, 8), 0.310 +- 0.075 at 64 (seed 7); #505's first measurement (GPU tree,
2026-12-10) read 2.10.

## § #505 batch 16: the third cumulant, measured and not adopted; the route's bias explained (2026-12-17)

**The route against BatesSimModel, explained (no bug).** Section 10 found the trapezoid's bias on the
site's route (-1.03e-5 at 16 steps a year, -1.3e-6 at 64) 4 to 6 times larger than on BatesSimModel over
equal months (-2.3e-6, -2.0e-7). Two differences account for all of it, and neither is in the step:

- *Parameters.* The pinned test (`HestonQeTimeStepBiasOnAMonthlyVarianceSwap`) uses Broadie-Jain 2008's SV
  set (v0 = 0.1011², κ = 6.21, θ = 0.019, ξ = 0.31, ρ = -0.70). #505's body, and batch 15's benches after
  it, quoted another set (v0 0.0194, κ 1.15, θ 0.0348, ξ 0.39, ρ -0.64; "BK" below). κ is 5.4 times larger
  in the test, and the step's error grows with κ dt.
- *Grid.* `price_by_script` prices on the halved grid: its bias estimate (WP 26 §9.4,
  `run_with_bias` in `src/engines/mc/script_engine.cpp`) runs every step halved and returns that price, so
  "16 a year" on the route is `refine_steps(add_monitoring_steps(dates, 1/16), 2)`, four steps a month. The
  Python `price_script` and the Pricing page do not halve unless `bias_estimate` is set.

With both, the deterministic recursion (`benchmarks/heston_qe_505_b16.cpp`, mode `rec`, the library's own
step, 1600 z-nodes x 6000 V-nodes) reproduces the route: on the test's set and the template's calendar
dates, halved, E[RV] error -1.02e-5, -4.72e-6, -1.23e-6, +0.29e-6 at 16, 32, 64, 252 a year; the CPU route
(`price_by_script`, 4M paths, seed 7) gives -1.050e-5 ± 0.034e-5 at 16. #505's first numbers were on twelve
equal months (lot 10's schedule): the recursion gives -1.04e-5, -4.82e-6, -1.17e-6 there, times the
discount 0.9686, against the issue's -1.03e-5, -4.6e-6 to -4.9e-6, -1.3e-6 to -1.4e-6, all within one
standard error. The CPU and the GPU agree on the route (16 a year, 4M paths, seed 7: 2708.13854228875 on
both, 2e-15 relative, the bias runs side by side on the two cards), so the GPU tree adds nothing. The
"2.10 against 1.78" of #726 is the same thing in npv units: 12 equal returns annualised by 21 against the
template's 14 calendar returns annualised by 18. Without halving, the recursion on BatesSimModel's grid
(-3.54e-5 at 16, calendar) matches its Monte Carlo (-3.57e-5 ± 0.04e-5). The bias is second order in dt
(#726's ratios 2.1, 3.6, 3.5, 3.8), as section 10's dt³-per-step variance gap says.

**Derivation** (`benchmarks/heston_qe_505_cumulants.py`, sympy: Heston's conditional cumulant generating
function A + B V by the Riccati series in dt, against the scheme's with Andersen's quadratic law of V').
The step's κ₂ gap is batch 15's. Its third cumulant is right to O(dt²) and off at dt³:

  κ₃(exact) - κ₃(QE) = dt³ L³ ξ / 8 [V (2Lρ²ξ - Lξ - 6κρ³ + 4κρ) + θ (6κρ³ - 2κρ) - ρ³ξ²],

the -ρ³ξ² and part of the θ term coming from QE's own law of V', whose κ₃ is off by ξ⁴(4κθ - ξ²) dt³ / 8.
The γ split (Andersen 2008, §4.2, `andersen-2008-heston-qe`: γ₁ = γ₂ = ½ is the central choice, "a more
sophisticated approach could be based on moment-matching") moves K₄ = γ₂ dt L²(1-ρ²) by D and κ₃ by
3 K₂ D Var(V'), κ₂ by D (E[V'] - V): δ = γ₂ - ½ must be O(dt), and the κ₂ shift is O(dt³), absorbed exactly
in batch 15's variance term. δ is a function of V (∝ 1/V through the θ and ξ² terms), clamped to [-½, ½]
so that K₃, K₄ >= 0.

**Variants** (bench only: `benchmarks/heston_qe_505_shadow.py` writes a copy of `path_steps.hpp` whose step
dispatches on a variant; `heston_qe_505_step_cumulants.py` checks one step's κ₂, κ₃ against the Riccati
moments): 0 the trapezoid; 1 batch 15; 2 batch 15 + the asymptotic split; 3 as 2 in QE's quadratic branch
only; 4 κ₂ and κ₃ matched exactly given V in both branches (Heston's moments by RK4 on the Riccati
u-expansion, QE's κ₃(V') from the branch's own law); 5 as 4 in the quadratic branch, 1 in the exponential.

One step, relative error of κ₃ (variant 0 -> 2): Broadie-Jain-type BK at 64 a year, V = θ: -8.3e-4 ->
-2.3e-5; SPY at 64, V = θ (ψ = 0.67): +2.5e-2 -> +2.3e-3; but SPY at 64, V = 0.2 θ (ψ = 2.4, exponential
branch): +3.5e-3 -> -1.1e-1. Where SPY's variance lives (2κθ/ξ² = 0.18) the dt series is not small: ψ ≈
ξ² dt / V is of order one at 64 a year. Variant 4 matches κ₂ and κ₃ exactly at every V.

**Variance swap** (recursion, twelve equal months, E[RV] error):

| case, steps/yr | 0 (trapezoid) | 1 (batch 15) | 2 (asymptotic split) | 4 (exact κ₂, κ₃) |
|---|---|---|---|---|
| BK, 16 | -2.29e-6 | +0.24e-6 | +0.12e-6 | +0.04e-6 |
| BK, 64 | -1.97e-7 | +0.84e-7 | +0.76e-7 | +0.73e-7 |
| SPY, 16 | -9.12e-5 | +6.87e-5 | +1.21e-5 | -0.10e-5 |
| SPY, 64 | -1.36e-5 | +0.35e-5 | -0.17e-5 | -0.22e-5 |

The exact match removes the variance swap's bias (SPY at 16 from -9.1e-5 to -1.0e-6).

**European prices** at 64 a year, the design of section 10 (BatesSimModel, Sobol 16 replicates, bridge,
2^26 paths, seed 7, COS; variant 0 reproduces #505's table to the digit; old values for SPY 1y and BK from
that table), in implied-vol bp, "worse" = |new| > |old| + SE:

| cell | old | 2 (asymptotic) | 4 (exact) | SE |
|---|---|---|---|---|
| SPY 1y 100 % | -0.38 | -0.66 | -0.26 | 0.08 |
| SPY 1y 110 % | -0.30 | +1.57 | +0.49 | 0.07 |
| SPY 1y 120 % | -0.24 | +3.81 | +1.09 | 0.05 |
| SPY 1y 130 % | +0.06 | +0.63 | +0.53 | 0.09 |
| SPY 3m 90 % | -1.05 | -2.35 | -1.53 | 0.03 |
| SPY 3m 110 % | +0.23 | +2.32 | +1.54 | 0.04 |
| SPY 3m 120 % | -0.86 | -2.43 | -1.55 | 0.12 |
| worse beyond SE, 27 cells (BK 1y, 3m; SPY 1y, 3m) | | 15 | 10 | |

On SPY 3m at 64 a year: variant 1 is worse in 1 cell of 7 (batch 15's), 3 in 5, 5 in 5. BK is level within
its noise for every variant (2 cells at 3m by about 2 SE, on rounded old values).

**Verdict: not adopted.** Matching the third cumulant, asymptotically or exactly per step, makes SPY's call
wing worse than the trapezoid, by more than batch 15's variance term did: the trapezoid's accuracy there is
a cancellation between its κ₂, κ₃ and higher-cumulant errors (QE's own κ₄ of V' is off at every step), and
fixing the low cumulants exposes the rest. Correcting the per-step moments does not converge to a better
law; what would is an exact or higher-order sampler of (V', ∫V) — Broadie-Kaya, or Choi-Kwok 2023's
Poisson-conditioned step (`arxiv-2301.02800`, §3.5: exact V', ∫V by its conditional mean) — a new scheme
rather than a correction, with the CPU tape and GPU kernels to follow.

**Recommendation: close #505 as won't fix.** The bias is below the site's Monte Carlo error by one to two
orders: the page's default Heston request (SPY 1y ATM call, 64 a year, QE, 50,000 Sobol paths; 2026-12-04
fit; `price_script` with the page's settings) reports a standard error of 0.163 (6.2 bp of vol), against the step's bias of -0.0105 (-0.38 bp, 0.06
SE). A variance swap on SPY at 64 a year is biased by -1.36e-5 on E[RV] = 0.0532 (2.6e-4 relative) against
a standard error of about 7e-5 at 50,000 paths (scaled from the 2^26-path run's; 0.2 SE); on Broadie-Jain's set the route's -1.2e-6 is
7e-5 relative. Users who want less can raise the steps: the bias falls as dt². No library code changed.

### § #733: five slow Monte Carlo tests on the CI's CPU (2026-12-17)

The CI's `build-test` job (run 49918684627) spent 143 s on
`HestonVarianceSwapScriptedOnBroadieJain`, 108 s and 82 s on the two scripted Heston tests of
`testHestonLiterature` and 195 s and 96 s on two `testLsmDual` tests. Each is now cut without loosening a
threshold:

- **Broadie-Jain variance swaps** (`testVolDerivativesLiterature`): the question "does QE at daily steps
  price the exact discrete strike?" goes to the recursion of § #726 on each schedule (bias 0.0177, 0.00455 and
  0.00054 in the template's price, monthly, weekly, daily, all low), against the bound the three 200,000-path
  runs used to give it (3 of their standard errors: 2.9, 0.24, 0.040). The Monte Carlo then checks the script
  route against the recursion at the steps it runs: the monthly and weekly swaps on their own dates (12 and 52
  steps a year; standard errors 0.59 and 0.071, below the daily-step runs'), the daily one at daily steps on
  65,536 paths (0.043, against 0.0133 before: the one check that lost resolution).
- **Scripted Heston on the Pricing route** (`testHestonLiterature`): 200,000 paths instead of 400,000, the
  scripting page's default and the count of § 7's 300-seed study, which `rqmc_z` rests on. At seed 7 the QE
  margins read 0.34, 0.70, 0.73 and 0.84 of the 4.45-SE tolerance (0.02 to 0.42 at 400,000); § 7's mean
  errors over 300 seeds at this count bound any bias far tighter than one run. The Euler test asserts nothing.
- **Inner controls of the dual** (`testLsmDual`): `LsmDualBound::path_gaps` gives the gap path by path, so the
  plain and controlled gaps, on the same outer paths and sub-paths, are compared by the standard error of their
  paired differences (0.0029 and 0.0052 at 300 outer paths, against 0.0032 and 0.0068 in quadrature). The long
  row (T = 2, 100 dates) keeps the former threshold on 180 outer paths.
- **The script route's dual bound** (`testLsmDual`): the opt-in plumbing on a 16 x 40 bound (40 sub-paths:
  enough pairs for the controls' coefficients, which a 16-path bound leaves at zero, so that the control
  flag's effect shows), the bracket of the daily Bermudan on one 100 x 200 bound instead of two 300 x 200
  ones: same inner count, so the same upward bias, gap 0.055 +- 0.0075 (0.049 +- 0.0040 before).

| Test | CI before | Server before | Server after (loaded) | Server after (quiet) |
|---|---|---|---|---|
| `LsmDual.ScriptRouteIsOptIn` | 195 s | 212 s | 25 s | 29 s |
| `LsmDual.InnerControlStaysAboveTheBermudanWithASmallerGap` | 96 s | 61 to 87 s | 31 s | 28 s |
| `HestonEngines.ScriptedMonteCarloAsTheSitePricesIt` | 108 s | 132 s | 41 s | 41 s |
| `HestonEngines.ScriptedEulerBiasAsTheGreeksRunsStepIt` | 82 s | 92 s | 31 s | 23 s |
| `VolDerivativesEngines.HestonVarianceSwapScriptedOnBroadieJain` | 143 s | 263 s | 44 s | 37 s |

(Server: "before" five at once under a load of 35 to 57 on 56 cores; "after" one at a time, loaded at 35 to 50, quiet at 3.)

**The resolution kept, label `long`** (maintainer's decision of 2026-12-17). Two of the cuts lost resolution: the daily
variance swap's Monte Carlo (standard error 0.0133 → 0.043) and the Bermudan bracket of `LsmDual.ScriptRouteIsOptIn`
(0.0054 → 0.0083). Their full-resolution twins stay, in suites named `*Long`, which CMake labels `long`. The CI leaves
them out (`ctest -LE long`), and so does level 1 of `scripts/test_affected.py`; its `--pr` level runs them.
- `VolDerivativesEnginesLong.HestonDailyVarianceSwapScriptedAtFullResolution`: 200,000 paths at daily steps,
  −214.909 ± 0.0133 against the recursion's −214.886.
- `LsmDualLong.ScriptRouteBracketsTheBermudanAtFullResolution`: one 300 × 200 bound, price 4.4821 ± 0.0036, upper
  4.5313 ± 0.0054, Bermudan 4.4843; 48 s.

## § #722 Heston-Hull-White at ρ_{S,v} = 0: first order after all; Rao-Blackwellised order tests (2026-12-17)

**Status:** *Done* for item 1 (no defect: the order is 1, now pinned by a test) and for the test times of
#733 (the four Heston-Hull-White tests). Item 2 (adjoint greeks, MLMC, GPU twin) *set aside*, with a
measured reason each, in issues #749, #750 and #751. Nothing the site shows moves:
`generate_path` was refactored (the variance step now shared with the new conditional law), and prices are
the same to the last bit (checked on two cases, 17 digits).

**The tool.** Given the variance draws z_v of every step, the scheme's other draws (z_{r⊥}, z_⊥, z_x,
z_I) enter linearly: Y = ln(S_T / (S0 B_T)) and Z = −∫r are jointly Gaussian given the variance path,
their moments a 3 × 3 covariance recursion on (Y, Z, x)
(`HestonHullWhiteSimModel::conditional_terminal_law`), and an option at T is a Margrabe exchange of two
lognormals (`conditional_option`): a Rao-Blackwellised estimator of the scheme's own price. Checked by
fixing one variance path and simulating 2^20 inner paths: the five moments and the payoff agree within
their noise; and against the full simulation in `ConditionalLawIsTheSimulations`. Four controls of known
mean cut the rest of the noise (the conditional deflated spot, mean S0 e^{-qT} since the scheme's
discounted spot is a martingale; the conditional discount factor, mean P(0, T); V_T, whose mean QE matches;
Andersen's trapezoid of ∫v, mean the trapezoid of E[v]). Coupled levels: a coarse step's z_v is the
normalised sum of the fine ones it spans (`benchmarks/heston_hull_white_order.cpp`).

**Item 1, measured** (BENCHOP-SLV problem 3, put K = 100, T = 10; coarse minus fine price, standard errors
in brackets; raw output in the benchmark's comment):

| dt (coarse) | 0.625 | 0.3125 | 0.156 | 0.078 | 0.039 |
|---|---|---|---|---|---|
| ρ_{S,v} = 0, ρ_{S,r} = −0.5, ρ_{v,r} = 0.5 (2^23, controls) | 0.0184 (4) | 0.0179 (4) | 0.0117 (4) | 0.0061 (4) | 0.0021 (4) |
| same draws, plain coupled differences | 0.0177 (14) | 0.0183 (12) | 0.0110 (12) | 0.0058 (12) | 0.0038 (13) |
| ρ_{S,v} = −0.9, same rates correlations (#616's case, 2^22) | 0.0261 (9) | 0.0085 (9) | 0.0062 (8) | 0.0033 (8) | |
| ρ_{S,v} = −0.9, no rates correlation (2^22) | −0.0030 (6) | −0.0068 (6) | −0.0029 (6) | −0.0019 (6) | 0.0000 (5) |
| ρ_{S,v} = 0, ξ = 0.15 (Feller 1.8), rates correlated (2^22) | −0.0007 (1) | 0.00087 (6) | 0.00059 (3) | 0.00026 (2) | 0.00009 (1) |

(units of the last digit in brackets: 0.0184 (4) is 0.0184 ± 0.0004; the Feller row's in 1e-5.) The slope at
ρ_{S,v} = 0 is 0.91 on the first three differences from dt = 0.3125 and 1.01 on all four: first order. #722's
reading (0.022, 0.013, 0.015, 0.008 ± 0.002-0.003 from 0.3125 to 0.039, "order about 1/2") came from plain
coupled differences, whose noise is three times the controlled one's; ours on the same draws agree with
both. The suspect, the cap load² ≤ (1 − ρ_{S,v}²) m₂ in `generate_path`, never binds: counted on an
instrumented copy, 0 of 8e9 steps (2^23 paths at dt = 0.156 to 0.0195). By Cauchy-Schwarz the plain
trapezoids satisfy m₁² ≤ m₂; the factor (up to 1.9 near 0) can break it only where V and V' are both near 0,
where both sides vanish. No paper treatment is needed; it stays as a guard of the martingale correction.
For the record, Mickel and Neuenkirch (kbase `arxiv-2106.10926`) prove weak order ν − ε (ν = 2κθ/ξ², here
0.04) for Euler-type steps when ν ≤ 1: QE's moment matching and the coupling table are what keep this case
at first order.

**What the tool also showed.** `TimeStepErrorConvergesFasterThanFirstOrder` (ρ_{S,r} = ρ_{v,r} = 0, Feller 1.33, against the
Lewis oracle; an independent Python quadrature of the same integral gives 38.866615): the errors are
−0.0393, −0.0292, −0.0116, −0.0037, −0.0013, −0.0003 (± 0.0002 to 0.0007) from dt = 1 to 1/32, faster than
first order from 1/2 on (slope 1.50 to 1.57 on 1/2 to 1/8), where the old simulated reading (−0.032, −0.015,
−0.0083, standard error 0.0034) suggested 1. The test, renamed `TimeStepErrorConvergesFasterThanFirstOrder`, now bounds the
slope by [1.25, 1.85] instead of [0.75, 1.25]: over 16 seeds (101 to 116) the slope ranges from 1.41 to 1.76,
mean 1.54, standard deviation 0.12, and the bounds sit about 2.5 standard deviations either side
(maintainer's decision of 2026-12-17; a first proposal of [0.75, 2] was rejected as too loose), above first
order and below the second order of QE's own variance gap (O(dt³) a step, §10).

**#733, test times** (CI's figures before; after, this server, 8 threads, shared and ~1.3 times slower than
the CI):

| test | before (CI) | after (server) | how |
|---|---|---|---|
| `CorrelatedTimeStepErrorIsFirstOrderWithFellerViolated` | 247.6 s | 2.9 s | P(dt) − P(1/32) on coupled draws, Rao-Blackwellised, 2^18 paths; same assertions; errors 0.197, 0.119, 0.052, 0.025, slope 1.02 |
| `H1HwApproximatesTheVarianceRatesCoupling` | 166.9 s | 3.9 s | the model's price Rao-Blackwellised, 2^17 paths (standard error 0.003 to 0.009, the old 2^20 run's order) |
| `ReproducesBenchopSlvProblem3` | 153.6 s | 1.7 s | Rao-Blackwellised, 2^17 paths: standard error 0.004 to 0.006, against the 0.014 to 0.030 bound |
| `TimeStepErrorConvergesFasterThanFirstOrder` | 85.7 s | 3.6 s | Rao-Blackwellised, 2^20 paths |
| `FirstOrderWithoutSpotVarianceCorrelation` (new, #722) | | 27.2 s | three successive differences from one fine run at dt = 0.039, 2^21 paths, slope > 0.8 |
| `ConditionalLawIsTheSimulations` (new) | | 2.9 s | the conditional price against the simulation, four options |

**Item 2, set aside** (each with its issue):

- *Adjoint greeks* (#749; done since by differentiating QE's own path, § #749). The repository's answer for Heston is a QE price run plus an Euler adjoint
  run (WP 26 §10, `pricing_service._qe_price_euler_risks`), because QE's branch switch and its atom at 0 have
  no pathwise derivative. Heston-Hull-White would need its own Euler twin templated on the number type (the
  exact Hull-White part differentiable in a, σ_r and the curve; the coupling table has no Euler analogue),
  and Euler's weak order is ν − ε at ν ≤ 1 (Mickel-Neuenkirch): at the site's fits (ν < 0.25) its greeks
  would carry a bias the bump greeks do not. A decision, not a lot to finish here.
- *MLMC* (#750). The variance of the coupled level differences does not fall with dt when Feller is
  violated, so a multilevel estimator costs what plain Monte Carlo costs, plus its coarse levels. Standard
  error of the coupled difference on item 1's case, and Giles' β fitted over the four halvings (the
  difference's variance falls as dt^β; β > 1 is what makes the finest level cheap):

  | dt (coarse) | 0.625 | 0.3125 | 0.156 | 0.078 | 0.039 | β |
  |---|---|---|---|---|---|---|
  | plain, ν = 0.04 (2^23 paths) | 0.00139 | 0.00123 | 0.00118 | 0.00120 | 0.00126 | 0.07 |
  | Rao-Blackwellised + 4 controls, ν = 0.04 (2^23) | 0.00047 | 0.00043 | 0.00041 | 0.00040 | 0.00040 | 0.12 |
  | plain, ξ = 0.15, ν = 1.8 (2^22) | 0.00076 | 0.00041 | 0.00022 | 0.00012 | 0.00006 | 1.8 |

  QE's inversion (the exponential branch's atom at 0, its uniform through Φ) does not couple on summed
  increments, as WP 26 §10 found for Heston. SPY's fits sit at ν < 0.25 (§9), on the wrong side. This
  measured β is the reason #750's acceptance asks for to close it without a multilevel estimator; what would
  reopen it is a scheme whose levels couple there (Euler levels under a QE top level, WP 26 §10).
- *GPU twin* (#751; since built, § #751). At the time no stochastic-rates model ran on the GPU (`DeviceModel::Kind` has Black-Scholes,
  local vol, Heston and SLV): the twin is a new device kind (rates state, five draws a step, the coupling
  tables in device memory), not a port.

## § #718 SABR Monte Carlo: the shift's crossing of 0 given the vol path (2026-12-17)

**Problem.** After #690 the SABR scheme (Strang split: half correlation shift, absorbed Bessel
step, half shift) still left the absorbed mass of Antonov-Spector's table 10 (beta 0.3, rho -0.8,
T = 20) short of an independent Euler reference with a bridge test (0.30644 ± 7e-5 at step 1/1000,
4e7 paths; 0.30648 ± 7e-5 in #690): by 1.8e-3, 7.7e-4 and 4.3e-4 at steps 1/2, 1/5 and 1/12.5.
The issue blamed the split's Bessel dimension, 1 - 2c / (1 - rho²) instead of 1 - 2c.

**Diagnosis (GPU prototype of the step, 1e7 paths a run).** The dimension is not the cause: at
nu = 0 the split meets the exact CEV absorbed mass within one standard error at 1/5 (0.30446 against
0.30469, se 2.3e-4), and the same shortfall appears at beta = 0, where the Bessel step is the
absorbed Brownian motion of the right dimension (rho -0.8, nu 0.3, T = 20: 2.8e-3, 1.05e-3 and
0.1e-3 short at 1/2, 1/5 and 1/12.5, the forward's mean off by +3.1e-3 and +1.2e-3, first order in
the step). The error is the crossing test of #690, which took each half shift for a Brownian motion
with the vol frozen over the half step: within a half step the vol rises as the forward falls
(rho < 0), so the shift's path dips further than a frozen-vol bridge says.

**Fix.** Given the vol path the shift's path is Y_a + rho (alpha_t - alpha_a) / nu, a function of
the vol alone. It touches 0 exactly when W2 meets a straight line in t, and the vol's path between
its known points is a Brownian bridge: the crossing probability is that of a bridge and a level
(kbase `arxiv-1906.11002` eq. 2.4, Gerstner, Harrach & Roth 2019;
`beaglehole-et-al-1997-going-extremes-correcting-simulation`), exp(-2 L_a L_b / h) with
L = ln(1 - nu Y / (rho alpha)) / nu at the half's two ends (`sabr_step.hpp`, `shift_crossing`; it
tends to #690's formula as nu -> 0). Second item: at an observed date the last half shift's chance
used to wait for the next step's draw, and at the last date it was never decided (1.4e-4 of the mass
at 1/5, 1.1e-5 at 1/50 on table 10). Each step now draws a fourth gaussian (an extra of the Brownian
layout, not a factor), used at observed dates only to decide that chance (`decide_pending`). This
decision is not continuous in the parameters (an absorbed path jumps from F to 0, F being next to 0
then); the decisions between dates stay on the next step's draw, continuous.

**Results.** Table 10 through `gpu/sabr.hpp` at 1/5: 0.30645 and 0.30635 (seeds 1 and 1001, se
1.5e-4) against 0.30579 and 0.30589 before: the acceptance (within 3 se of the Euler reference) is
met with 1 se. At 1/2 the prototype is 3.7e-4 short (it was 1.8e-3): what is left is the split's own
error next to 0, small enough not to pursue. New property test: at beta = 0 and |rho| = 1 the forward
is a function of the vol and its absorbed mass is the first passage of a drifted Brownian motion,
met within 1.6 standard errors at two dates at steps of 1/4 with nu = 0.8 (#690's formula: 73 and 130
standard errors off). The 18 tables rerun at 1/50, 2e7 paths each: the 2D PDE within 1 bp + 2 se of
our Monte Carlo everywhere, 1.7 bp at most, 49 % of the bound (70 % before); every value moved within
its noise (2.1 bp at most), since the fourth draw changes the stream. Cost: +7 % on the GPU, +5 % on
the CPU.

**Set aside** (measured on the prototype at 1/5 on table 10): the shift's halves as Bessel processes
of the model's dimension driven by the vol's increment, exact at nu = 0, gave 0.30558 with the mean
off by 1e-3 (its coupling to the vol is wrong next to 0) at three quantiles a step; the split in the
other order (Bessel halves around the shift, the shift's crossing decided by the second Bessel draw)
gave 0.30563 with the mean off by 1e-3.

**Displayed numbers.** The Pricing page prices SABR only analytically or by PDE: unchanged. The
Simulation page's SABR paths and smile change stream (the fourth draw): at its defaults (F 100,
alpha 2, beta 0.5, rho -0.4, nu 0.5, T = 1, 60 steps, 10,000 paths, seed 1) the smile moves by 1.6
to 40 bp of vol against standard errors of 22 to 158 bp; on 3e6 paths the old and new laws agree
within 1.1 standard errors at the five strikes 70 to 130 (absorbed mass 5e-5, so the fix itself
moves nothing there).

## 11. Heston-Hull-White: H1-HW linear in v (§ #714, 2026-12-17)

**Status:** *Done*, then superseded as the default by the exact route ("§ #769"):
H1-HW's linear extension (`HestonHullWhiteApproximation::H1Linear`) meets #714's
acceptance on every case measured except BENCHOP-SLV problem 3, whose gap
shrinks five-fold but stays 7 to 30 bp, and #616's case at xi 1. It now starts
the exact route's polish and stays selectable as the comparison; the API's
`feller_rates_approximation` warning described below is gone.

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
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 (corrected, "§ #770") | 0.4 | -151 to -114 | -29.6 to -21.1 |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 (corrected, "§ #770") | 0.6-0.8 | +84 to +116 | +7.5 to +23.0 |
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

### § #746 item 3: the multi-start search at rho_{v,r} = 0 (2026-12-17)

At rho_{v,r} != 0, H1-HW's characteristic function integrates a time-dependent
coefficient numerically, and the eight starts of the multi-start search paid it
(4 to 5 times the closed form's cost, §11). The optimum moves little with
rho_{v,r} (SPY: kappa 3.05 at 0, 3.17 at -0.29, the other parameters by under
1 %), so `calibrate_heston_hull_white` now runs the search on H1-HW at
rho_{v,r} = 0 (closed form) and Levenberg-Marquardt polishes its winner on the
approximation and the rho_{v,r} asked for, as #714 already did for the linear
stand-in at rho_{v,r} = 0. The polish's start is clamped into its own rho_{S,v}
band (`lower_bounds`, `upper_bounds`), which depends on rho_{v,r}. H2-HW keeps
its single-stage fit.

`qm_heston_hull_white_h2 fit 18 1 <dump>` (new mode: the calibration alone, min
of three), the site's stored surfaces (chain_iv + eSSVI, as of 2026-12-16;
a = 0.03, sigma_r = 1 %), one quiet run on the shared server:

| surface, rho_{v,r} = -0.29 | CPUs | H1-HW before | after | linear before | after |
|---|---|---|---|---|---|
| SPY, 104 quotes | 56 | 2.34 s | 1.01 s | 3.88 s | 1.79 s |
| SPY | 2 (the API container's) | 8.95 s | 2.73 s | 10.89 s | 4.27 s |
| AAPL, 86 quotes | 56 | 1.67 s | 0.67 s | 2.31 s | 1.05 s |
| AAPL | 2 | 5.72 s | 1.78 s | 6.89 s | 2.43 s |

The fits are the same: every printed digit of (v0, kappa, theta, xi, rho) and of
the implied-vol RMSE agrees on SPY (linear: kappa 3.20560, RMSE 51.1495 bp
before and after), and on AAPL the linear fit's kappa moves from 3.67013 to
3.67011 (RMSE 76.7730 bp both), inside Levenberg-Marquardt's tolerance. The
fits at rho_{v,r} = 0 are unchanged (the same code path for H1-HW; the linear
stand-in already searched on H1-HW at 0). The polish takes a few more
iterations (SPY H1-HW 6 -> 12) but each is one start's, not eight's.
`HestonHullWhiteH1.CalibrationUnderRatesRecoversTheParameters` (rho_{v,r} =
-0.2, both approximations, RMSE < 1e-6) covers the new path.

## § #746 item 1 Heston-Hull-White past the Feller bound: the exact route (2026-12-18)

**Status:** *Done*: candidate E below (partial Fourier transform in ln F, finite differences
in v) prices every measured cell of #746 item 1 inside #714's acceptance (1 paired s.e. +
5 bp at T = 10). It is in C++ and is the calibration's final stage since #769 ("§ #769"
below); this section is the research it comes from. Prototypes, raw outputs and the method's details:
`benchmarks/research/746-hhw-feller/` (README).

**Why an exact route exists.** Under the T-forward measure the short rate drops out of the
forward: only s(t) = sigma_r B(t, T) is left (Grzelak & Oosterlee 2012, kbase
`grzelak-oosterlee-2012-cross-currency-models-stochastic`, §2.2 Lemma 2.2), and (ln F, v) is
a two-dimensional Markov diffusion whose coefficients depend on (t, v) only (the dynamics of
`heston_hull_white_h1.hpp`'s doc comment). So phi(u) = E^T[e^{iu ln(F_T/F_0)}] = g(T, v0),
g the solution of a one-dimensional complex parabolic PDE in v with g(0, v) = 1, which keeps
every sqrt(v) term as it is: the partial Fourier transform in the log-price "leaves a
one-dimensional parabolic equation ... with a complex first-order coefficient" (Leung &
Lorig 2026, `arxiv-2602.00858` §7, for their short-rate-dependent volatility). Grzelak &
Oosterlee write the same backward PDE for the forward characteristic function
(`grzelak-oosterlee-2012-cross-currency-models-stochastic` §2.3, "contains non-affine
sqrt(v) terms so that it is non-trivial to find the solution") and linearise it; here it is
solved numerically instead. Written g = exp(A_c + C_c v) h with (A_c, C_c) Heston's closed
form, h solves a PDE whose potential is s sqrt(v) [rho_vr xi (iu - 1) C_c + iu (iu - 1)
rho_sr]: h = 1 when both correlations are 0. At v = 0 the PDE itself is kept, every sqrt(v)
term and the diffusion gone: in 't Hout & Toivanen 2015 (`arxiv-1504.01022` §2.2) recall the
proof that the Heston PDE is fulfilled at v = 0 and that a violated Feller condition is not
critical in the numerical solution; Lucic 2008 (SSRN 1191962, §2): the origin is then
instantaneously reflecting; Haentjens & in 't Hout 2011, `arxiv-1111.4087`, solve the
full 3D HHW PDE with Feller violated. (A first version cited Andersen, Itkin & Kazbek 2026,
`arxiv-2606.27335` §2.2, for this; that paper states it only where Feller holds, and asks for
an absorbing or reflecting choice otherwise: corrected in #769.) Crank-Nicolson, 20 steps graded towards tau = 0,
power-4 grid in v on [0, 8] (the sinh grid of in 't Hout & Foulon, `arxiv-0811.3427`,
converges more slowly here), Richardson on M = 50 and 100 cells. Discretisation checks: on
pure Heston (no control) second-order convergence to the closed form, 0.005 bp at M = 800;
Heston and linear controls converge to the same prices; the shipped Richardson setting is
within 0.2 bp of M = 800 (`results/convergence.txt`).

**Accuracy**, implied-vol error in bp against the recorded Monte Carlo of §9 (C++ model, QE,
dt = 1/48, 2^21-2^22 paths); E-R the Richardson setting a port would ship, E-ref M = 800;
last column the independent Monte Carlo (below) minus E-ref, with its s.e.
(`results/table.txt`, `results/mc_summary.txt`):

| Case, T = 10 | MC s.e. | H1-HW | linear (#714) | C: linear, T-fwd regression | E-R | E-ref | indep. MC minus E |
|---|---|---|---|---|---|---|---|
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 | 0.7-1.2 | -152 to -117 | -30.6 to -23.4 | +2.6 to +5.9 | -3.3 to -0.9 | -3.1 to -0.7 | +0.7 (0.6) |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 | 0.7-2.2 | +84 to +115 | +7.3 to +21.6 | +63 to +71 | -1.0 to +0.9 | -1.2 to +0.7 | -0.3 to -0.0 (0.7-0.9) |
| #616, xi 1 (Feller 0.12), rho_{v,r} -0.5 | 0.7-0.8 | +16.7 to +44.4 | -1.7 to +7.4 | +1.6 to +10.3 | +0.3 to +1.8 | +0.2 to +1.8 | -0.8 to -0.3 (0.4-0.6) |
| #616, xi 1, rho_{v,r} +0.5 | 0.5-1.2 | +5.3 to +41.8 | +1.1 to +5.5 | -0.4 to +1.1 | -0.3 to +0.5 | -0.3 to +0.4 | -0.8 to -0.1 (0.2) |
| #616, xi 0.5 (Feller 0.48), rho_{v,r} -0.5 | 0.4-0.5 | -4.5 to +33.8 | -3.7 to +3.1 | -2.1 to +5.5 | +0.4 to +0.8 | +0.4 to +0.7 | -0.4 to -0.3 (0.5-0.6) |
| #616, xi 0.5, rho_{v,r} +0.5 | 0.3-0.6 | +11.1 to +24.0 | +1.2 to +1.8 | -2.0 to +0.2 | -0.4 to +0.1 | -0.5 to +0.0 | -0.3 to +0.1 (0.1) |
| Table 4.1, rho_{x,r} 0.8 (control, Feller 0.58) | 0.3-1.2 | -18.9 to +24.5 | -2.1 to +1.2 | -2.4 to +0.6 | -0.4 to +0.2 | -0.5 to +0.1 | not run |

The H1-HW and linear columns are the prototype's re-implementation (`affine.py`), equal to
§11's recorded C++ values to 0.06 bp except one case (anomaly 2 below). #714's acceptance
(|E - MC| <= 1 s.e. + 5 bp) holds on every cell; the worst is BENCHOP-SLV 3's at-the-money
cell, -3.3 bp against a 0.87 bp s.e., where the recorded Monte Carlo itself looks ~2.4 bp
high (anomaly 1).

**The independent Monte Carlo** (`mc_forward.py`). Conditional (Romano-Touzi mixing) Monte
Carlo under the T-forward measure: only (v, W_v) is simulated; given W_v's path, ln F_T is
Gaussian with mean and variance built from int v, int s sqrt(v), int sqrt(v) dW_v and
int s dW_v, and the call is Black's formula averaged over paths (the conditioning of
Broadie & Kaya as Choi & Kwok 2023, `arxiv-2301.02800` §2.1, restate it). The variance by
full-truncation Euler (Lord, Koekkoek & van Dijk, as cited in `arxiv-2609.21301` §1), dt
from 1/50 to 1/800, 2^21 paths, a control variate on the forward's martingale property
(exact in the scheme). A different measure, scheme and code from the C++ reference. Its
Euler bias, measured on the same scheme at sigma_r = 0 against Heston's closed form: +11 to
+13 bp at dt = 1/50, +0.3 to +1.2 bp at 1/800 (Feller 0.04); at 1/800 it sits within 0.85
bp of E on every cell, the BENCHOP cells within 0.75 bp.

**Candidates not retained.**
- *(a) Broadie-Kaya conditioning inside the COS density.* Given the variance path ln F_T is
  Gaussian, but its moments need (v_T, int v, int s sqrt(v), int s dW_v) jointly. Broadie &
  Kaya's transform covers (v_T, int v) of a CIR process only (Choi & Kwok 2023 §2.1), and
  under Q^T the variance is not CIR (drift - rho_vr xi s sqrt(v)). The conditioning
  therefore needs an inner Monte Carlo: it is the independent reference above, 70 to 650 s
  per maturity in numpy and dt <= 1/400 for 1 bp. Not a closed form.
- *(b) A piecewise basis for sqrt(v).* The exponential-affine transform needs drift and
  covariance affine on the whole state space (Duffie, Pan & Singleton 2000, the form
  Grzelak & Oosterlee 2011 §3.2 use, `grzelak-oosterlee-2011-heston-model-stochastic-interest`);
  a stand-in affine only piecewise in v breaks it, and the transform then needs a numerical
  solve in v: candidate E, without the approximation.
- *C, the linear stand-in regressed under the T-forward law of v* (the stand-in lives in the
  T-forward dynamics, #714 regresses under the risk-neutral law). Closes one BENCHOP pair
  and wrecks the mirror (+63 to +71 bp): the linear family's prices swing by ~50 bp for a
  0.01-0.02 shift of the intercept a(t), so no choice of projection measure is robust.
- *D, a first-order Duhamel correction around the linear stand-in.* Needs
  E[sqrt(v_t) e^{iu x_t + C v_t}] under the stand-in, via the Laplace representation of
  sqrt: ~600 Riccati solves per u, more than E's whole PDE, and still first order. Not
  implemented.

**Cost.** Stand-alone C++ of E's inner loop (`ffd_kernel_bench.cpp`, -O3 -march=native
-fcx-limited-range, scalar complex, one core of the loaded shared server): 26 ns per (u,
node, step). The PDE is needed only for u below ~4.3 at T = 10 (64 of 160 COS terms; beyond,
the linear stand-in's phi changes the price by <= 0.04 bp, `results/cos_terms.txt`; with 32
terms, up to 1.6 bp). Richardson 50 + 100 cells x 20 steps on 64 u: 5.1 ms per maturity,
plus the linear stand-in's phi on the other terms (~1.3 ms): ~6.4 ms per maturity against
~3.5 ms for the linear stand-in alone (§11: 21 ms for 6 maturities). A 100-quote surface on
~10 maturities: ~65 ms on one core, the u values independent (threads or SIMD across u).
Calibration-grade as a polish: keep the multi-start on H1-HW and the Levenberg-Marquardt
polish on the linear stand-in, then 2 to 3 Levenberg-Marquardt iterations on E (5 Jacobian
columns threaded): ~1 s more per fit.

**What a C++ port involves.** (1) A characteristic function that solves the PDE for a
vector of u at once (Heston's closed-form C_c and A_c as control, power-4 grid, boundary
rows eliminated to keep the systems tridiagonal, Crank-Nicolson on the graded mesh,
Richardson M/2M, cubic interpolation at v0 or v0 on a node), and `cos_prices` taking the
precomputed phi on its u-grid instead of a per-u callback; (2) the cutoff in u past which
the linear stand-in's phi is used, set from |phi_E - phi_lin| at the last solved terms;
(3) property tests: h = 1 exactly at rho_{S,r} = rho_{v,r} = 0, second-order convergence on
pure Heston without control, put-call parity, |phi| <= 1, agreement with the linear stand-in
where §11 found it accurate, and the cells above against the Monte Carlo; (4)
`HestonHullWhiteApproximation` gains the exact route, used by the calibration's final
polish and by the quotes it prices; the API's `feller_rates_approximation` warning can then
go.

**Anomalies found.**
1. The recorded C++ Monte Carlo (QE, dt = 1/48) looks ~2.4 bp high at BENCHOP-SLV 3's
   at-the-money cell (rho_{S,r} -0.5): recorded minus E +3.10 +- 0.87 bp, independent MC
   (dt 1/800) minus E +0.73 +- 0.56, a 2.3-sigma difference; the mirror case's +1.18 against
   -0.13 is within noise. **Resolved (#770): that run's noise, not a bias of the QE step**;
   the §9 and §11 tables are corrected ("§ #770").
2. The prototype's linear stand-in, converged in its mesh and tables, differs from §11's
   recorded C++ errors by 0.56 to 0.79 bp on BENCHOP-SLV 3's mirror case (+6.70 / +14.24 /
   +20.83 against +7.29 / +14.88 / +21.64) and by at most 0.06 bp everywhere else. That case
   has the largest uncapped b(t) near t = 0 (from 2.5, the tangent at v0); the C++'s 12/24
   interval mesh there was the first suspect. **Resolved (#770): the C++ is right, the
   prototype was off.** In C++, 12/24 intervals against 16384 plain ones move both BENCHOP
   cases by at most 0.025 bp (`HestonHullWhiteH1Linear.MeshResolvesTheRegressionNearTimeZero`,
   bound 0.03). In Python the mesh is converged too; its COS interval is not, +-10 standard
   deviations of a variance proxy, which cuts this case's fat left tail: at 28 it gives
   +7.25 / +14.85 / +21.58, within 0.06 bp of the C++
   (`results/linear_reference_check.txt`). The prototype's E column carries the same
   truncation on that case (about 0.15 bp).
3. Full-truncation Euler is +11 to +13 bp biased at dt = 1/50 on BENCHOP-SLV 3's variance:
   any Euler-based reference there needs dt <= 1/400.

## § #770 BENCHOP-SLV 3's Monte-Carlo reference, corrected (2026-12-19)

**Status:** *Done*. Nothing in the library was wrong; the recorded reference was.

**Is the QE step (dt = 1/48) 2.4 bp high at the at-the-money cell? No.** The same scheme,
Rao-Blackwellised given the variance's draws with its four controls (§ #722), has a fifth of the
plain run's standard error. Price minus the exact route ("§ #769"; 800 cells, 320 steps), rho_{S,r}
-0.5, K = F, 1 bp = 0.0104:

| Estimator | paths | minus exact |
|---|---|---|
| recorded, plain, seed 3 | 2^21 | +0.0321 (0.0091) |
| plain, 24 other seeds | 24 x 2^20 | +0.0049 (0.0037) |
| Rao-Blackwellised, dt 1/48, five seeds | 5 x 2^20 | +0.0012 (0.0017) |
| Rao-Blackwellised, dt 1/192 | 2^20 | +0.0030 (0.0040) |
| conditional T-forward MC, Euler dt 1/1600, four seeds | 4 x 2^21 | +0.0070 (0.0029) |

The coupled level differences say the same: -0.0012, -0.0040 and -0.0015 (0.0018 each) from dt 1/48
to 1/384. The recorded value reproduces and its standard error is the spread seen across seeds: seed
3 is a 3.5-sigma draw, one of the 21 cells. The Euler reference stays +0.7 (0.3) bp off at 1/1600 as
it was at 1/800: at a Feller ratio nu = 0.04 its weak order is nu - eps (Mickel & Neuenkirch, § #722), so
a smaller step buys little, and the Rao-Blackwellised QE is the better reference here.

The corrected prices (2^20 paths, seed 77) replace the recorded ones in the tables of §9 and §11 and in the
tests; the exact route is within 0.4 bp on the first case and 1.2 bp (1.6 s.e.) on its mirror:

| K | rho_{S,r} -0.5, rho_{v,r} +0.5 | rho_{S,r} +0.5, rho_{v,r} -0.5 |
|---|---|---|
| 75.297 | 60.00598 (0.00298) | 63.80149 (0.00586) |
| 125.496 | 46.56526 (0.00386) | 51.15449 (0.00703) |
| 200.793 | 34.08399 (0.00430) | 38.93709 (0.00751) |

**Is the linear stand-in's 12/24-interval mesh 0.6 to 0.8 bp off on the mirror case? No**: 0.025 bp;
the prototype's COS interval was too short (anomaly 2 above). Raw numbers:
`benchmarks/results/2026-12-19-770-hhw-reference.txt`.

## § #769 Heston-Hull-White's exact characteristic function, in C++ (2026-12-19)

**Status:** *Done*. `HestonHullWhiteApproximation::Exact` is the default of
`calibrate_heston_hull_white`, of the Python binding (`hull_white_approximation="exact"`) and so
of the site. H1-HW, its linear extension and H2-HW stay selectable. The API's
`feller_rates_approximation` and `rho_variance_approximation` warnings are gone: the fit prices
with the model the Monte Carlo simulates. Wall times are to be measured on a quiet machine
(commands below).

**The PDE, checked against the paper and not only the prototype.** Grzelak & Oosterlee 2012
(`grzelak-oosterlee-2012-cross-currency-models-stochastic`, Lemma 2.2 and §2.3) reduced to one
currency (eta_f = 0; their B_d is minus ours) gives the potential, the drift and the cross term of
"§ #746 item 1" term by term. Leung & Lorig 2026 (`arxiv-2602.00858` §7) is the same partial
transform.

**The solver** (`engines/analytic/heston_hull_white_exact.hpp`). phi = Heston's closed form x
exp(1/2 iu (iu - 1) int s^2) x h, h by Crank-Nicolson in v_j = v_max (j/M)^4 and tau_n = T (n/N)^2,
eight values of u at a time; Richardson from (50 cells, 10 steps) and (100, 20), both refined
together. v_max follows the law of v instead of the prototype's fixed 8: with c = xi^2 (1 -
e^{-kappa T}) / (4 kappa), the scale of v_T's noncentral chi-square, v_max = (sqrt(max(v0, E v_T))
+ 4 sqrt(c))^2. `cos_prices` takes phi already computed on its grid (`COSGrid`), range and number of
terms from the linear stand-in. Blocks of u are solved until 2 |phi - phi_linear| / (pi u) < 1e-7
*and* |phi_linear(u)| < e^{-2}; the linear stand-in serves beyond. The second condition matters: the
gap is nil at u = 0 and grows first, and without it the rule stopped too early at short maturities
(0.4 to 0.6 bp at SPY's fit, T = 0.5).

**Properties held by tests** (`testHestonHullWhiteExact`): h = 1 to 1e-8 without rates
correlations, and BENCHOP-SLV 3's published prices to 2e-8; order 2.00 to 2.01 on pure Heston without
the closed-form factor at a Feller ratio of 0.04; |phi| <= 1 up to u = 400 and put-call parity; shipped
grid within 0.13 bp of a converged one on BENCHOP-SLV 3 and 0.005 bp on SPY-like fits; the cutoff
under 0.005 bp; every cell below.

**Accuracy**, implied-vol error in bp against the Monte Carlo of §9 (BENCHOP-SLV 3: "§ #770"), T = 10:

| Case | MC s.e. | linear (#714) | exact |
|---|---|---|---|
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} +0.5 | 0.4 | -29.6 to -21.1 | +0.2 to +0.3 |
| BENCHOP-SLV 3, rho_{S,r} +0.5, rho_{v,r} -0.5 | 0.6-0.8 | +7.5 to +23.0 | +1.1 to +1.2 |
| #616, xi 1, rho_{v,r} -0.5 | 0.7-0.8 | -1.7 to +7.4 | +0.2 to +1.7 |
| #616, xi 1, rho_{v,r} +0.5 | 0.5-1.2 | +1.1 to +5.5 | -0.3 to +0.4 |
| #616, xi 0.5, rho_{v,r} -0.5 or +0.5 | 0.3-0.6 | -3.7 to +3.1 | -0.5 to +0.7 |
| Table 4.1, rho_{x,r} 0.8 | 0.3-1.2 | -2.1 to +1.2 | -0.5 to +0.1 |

#714's acceptance, 1 s.e. + 5 bp, holds on every cell, the worst by 1.7 bp.

**Small vol of vol.** Below xi = 0.05, the calibration's lower bound, the centred scheme for h
loses its digits: up to 10 bp at 0.01, no price at 0.001 on some cases (0.09 bp at 0.05 then, 0.03 since
"§ #852", which has the reason). The linear stand-in is within 0.1 bp of the solve at 0.05 on this section's market point
(up to 14 bp off elsewhere with a small kappa and theta over a long T, #854), and its error shrinks with xi,
so it is the route below (`kHhwExactMinVolOfVol`), and the solver itself refuses.
`MeetsTheLinearStandInAsTheVolOfVolVanishes` holds both sides of the switch.

**The calibration** runs in three stages: the multi-start on H1-HW at rho_{v,r} = 0, the polish on the
linear stand-in, then the exact route. The last stage does not run Levenberg-Marquardt on the exact route,
whose finite-difference Jacobian costs five more surfaces per iteration. It measures the gap
exact - stand-in per quote, refits the stand-in plus that gap, and measures the gap again until no quote's
moved by more than 0.001 bp: one or two rounds on SPY and AAPL, so two or three exact surfaces. The fixed
point has the exact route's residuals and neglected only the gap's derivative in the parameters (added since,
"§ #789"): no quote's
vol is more than 0.09 bp from the exact route's own fit run to convergence, on either surface at
rho_{v,r} = 0 and -0.29 (`TheExactFitOnTheGapIsTheFullExactFit` holds 0.2 bp on a synthetic surface missed
by 37 bp). When the gap has not settled in six rounds the exact route's own Levenberg-Marquardt takes over:
it was seen on SPY at rho_{v,r} = +0.5 only, where the stand-in's fit stalled on rho_{S,v}'s bound, and no
longer since #789 ("§ #789").
SPY's stored surface as of 2026-12-16, 104 quotes, sigma_r = 1 %: RMSE 51.89 ->
51.86 bp at rho_{v,r} = 0 and 51.13 -> 51.11 at -0.29, kappa 3.110 -> 3.120 and 3.207 -> 3.215, the
other parameters by under 0.1 %. AAPL: 76.84 -> 76.83 and 76.74 -> 76.72 bp. On the site's fits the gain is
small, as expected; it is the regime of the old warning that changes.

**Time** (2026-12-19, quiet machine, two pinned cores, the page's request cold, the server's data reads
included; before is Levenberg-Marquardt on the exact route):

| Request | Total before | Total now | of which calibration, before and now |
|---|---|---|---|
| SPY 2027-12-17 | 18.4-18.6 s | 15.0-15.1 s | 13.5-13.6 -> 9.9-10.2 s |
| SPY 2031-12-19 | 19.6 s | 17.0 s | 13.0 -> 10.1 s |
| AAPL 2027-12-17 | 4.7 s | 5.2 s | 3.2 -> 3.7 s (one run each) |

The price moves by 0.001 on 628 and 633. To time it again: `build/qm_heston_hull_white_h2 cost 18 1` (per maturity and per
surface, every route) and `build/qm_heston_hull_white_h2 fit 18 1 <dumped surface>` (the whole
calibration), also under `taskset -c 0,1` for the API container's two CPUs.

## § #789 Bounds in Levenberg-Marquardt: an active set (2026-12-20)

**Status:** *Done*: the optimiser (#795), then the gap's slope in the exact stage, which closes the issue's 0.1 bp.

`levenberg_marquardt()` solved for every parameter, then clamped the step to the box. With one parameter on
its bound the others compensated a move that was not made, and the convergence test read the full gradient,
which is not zero at a constrained optimum. Even a linear fit stopped away from its constrained minimum
(`MeetsTheFirstOrderConditionsOfABoxConstrainedMinimum`). Now a parameter on a bound whose gradient points
outwards is held there, the normal equations are solved on the others, a parameter the step takes past a
bound is put on it and the others solved again, and convergence is read on the gradient of the parameters not
held. When no bound is met the iterates are the old ones to the bit.

SPY, stored surface of 2026-12-16, 104 quotes, a = 0.03, sigma_r = 1 %, rho_{S,r} = 0.2765,
rho_{v,r} = +0.5 (the data now gives 67.9 bp where the issue reads 73.1): 101 iterations, not converged, in
29.2 s before; 21 iterations, converged, in 4.2 s now (five processes at once in both runs), implied-vol RMSE
67.881 -> 67.832 bp, one quote's vol moving by 21 bp. The other 29 Heston and Heston-Hull-White fits of the
comparison (SPY, AAPL, GOOGL, MSFT, TSLA, NVDA; rho_{v,r} = -0.5, -0.29, 0, +0.5 and deterministic rates) and
the six rough Bergomi fits are identical to the bit, and so is every slice of the production eSSVI surface.
The raw SVI slices move (`QM_VOL_SURFACE=svi`, the rollback, and the slices eSSVI leaves out): most stop at
their 200-iteration cap before and after, a separate matter.

**The exact stage.** The optimiser is within 0.004 bp of the stand-in's own optimum, but the exact route's fit
was still 0.43 bp from its own on SPY at rho_{v,r} = +0.5: "§ #769" held the gap exact - stand-in constant
during a refit, and the gradient then misses slope(gap)^T r, large where the residuals r are (72 bp there) and
felt where the valley is flat. The gap is now linear in the parameters. Its slope is measured once, at the
stand-in's optimum, by one-sided differences of 1 % on the PDE's coarser grid without Richardson (a fifth of the
cells x steps): it corrects a correction. Largest move of one quote's vol to the exact route's own converged
fit, in bp:

| Surface | rho_{v,r} | gap constant | slope, full grid | **slope, coarse grid** |
|---|---|---|---|---|
| SPY | -0.5 / -0.29 / 0 / +0.5 | 0.016 / 0.034 / 0.066 / 0.430 | 0.002 / 0.004 / 0.006 / 0.007 | 0.004 / 0.005 / 0.011 / 0.014 |
| AAPL | same | 0.086 / 0.077 / 0.070 / 0.078 | 0.001 / 0.003 / 0.001 / 0.001 | 0.004 / 0.004 / 0.005 / 0.006 |
| TSLA | same | 0.073 / 0.061 / 0.048 / 0.036 | 0.005 / 0.006 / 0.004 / 0.001 | 0.005 / 0.004 / 0.006 / 0.004 |

Bumps of 0.1 % to 3 % keep every case under 0.032 bp; at 10 % the worst is 0.064. On SPY the refitted gap is the
predicted one to 0.001 bp at the first round, so the slope mostly pays for itself. Whole calibration on two
cores, range of three runs: SPY 6.1-7.8 s before, 6.1-7.6 s after; AAPL 3.4-3.9 s before, 3.6-4.1 s after.

The API says so when this fit has not converged (warning `heston_hull_white_fit`); it did not before.

## § #794 Raw SVI slices: the quasi-explicit reduction (2026-12-21)

**Status:** *Done*. `calibrate_svi_slice()` no longer runs five-parameter Levenberg-Marquardt.

**Observed.** On the stored chains of 2026-12-16 (`QM_OPTION_DATA=chain_iv QM_VOL_SURFACE=svi`), 95 of the
140 slices of SPY, AAPL, GOOGL, MSFT, TSLA and NVDA ended not converged, most at the 200-iteration cap: raw
SVI's a, b and sigma trade off along a flat valley when the quoted range shows little curvature, so the slice
returned depended on the path. The 15 starts were also ranked by unweighted RMSE while each minimised a
weighted cost.

**Method.** De Marco & Martini's quasi-explicit reduction (Zeliade 2009; cited by Bossu 2014, "Focus on SVI
model fitting", kbase `bossu-2014-advanced-equity-derivatives-volatility`; the same two-step routine in Teng &
Li 2025 §4.3, kbase `arxiv-2512.00448`): with y = (k - m)/sigma, w = a + d y + c sqrt(y^2 + 1) is linear in
(a, c = b sigma, d = rho b sigma). For fixed (m, sigma):
- the weighted implied-vol cost is minimised over (a, c, d) by Gauss-Newton on sqrt(w/T), each step a linear
  least squares in total variance with weights weight/(2 T v0)^2 (the first step, at the market's variances, is
  the usual vega reweighting), solved exactly on the polytope of the old bounds (a in its box, 0 <= c <= b_max
  sigma, |d| <= 0.999 c) by enumerating its faces (42 small KKT solves), with backtracking so the cost never rises;
- the profile is minimised over (m, ln sigma) by Nelder-Mead from the three best points of a 5 x 4 grid.

The parameter domain is the old one exactly: Zeliade's own set adds the slope bound c + |d| <= 4 sigma
(Rogers-Tehranchi), which would change which slices are admissible; it is not added here. The cost and the
bounds are the objective's, and candidates are ranked by that cost, arbitrage-free ones first.

**Measured** (same chains, same quotes and weights, cost recomputed in Python from each slice's quotes):

| | before | after |
|---|---|---|
| slices not converged | 95 of 140 | **0** |
| weighted cost lower / equal / higher than before | | **89 / 51 / 0** (best -16 %, median -0.4 %) |
| butterfly arbitrage-free | 140 | 140 |
| slices in the surface | 68 | 68 (the same) |
| mean implied-vol RMSE | 39.3 bp | 38.6 bp |
| `calibrate_vol_surface`, SPY, svi / essvi | 3.68 / 4.10 s | **1.65 / 1.80 s** |
| `calibrate_vol_surface`, TSLA, svi / essvi | 0.45 / 0.46 s | 0.32 / 0.35 s |

Largest move of a slice's vol on its own quotes: 351 bp on SPY's 7-day slice (outside the surface), 121 bp on
the SPY slice at T = 0.427 that the issue saw move by 57 bp when only the bounds' handling changed; both towards
a lower cost. Under eSSVI (production) the raw slices still give the short slices' reports and the calendar
flags, so those move too; the eSSVI surface itself does not read them.

**Tests** (`testSVICalibration.cpp`): the linear fit beats 200,000 feasible points of its polytope; on a
noisy flat-valley slice the search converges, Levenberg-Marquardt started at its result and from each of the
old 15 starts finds no lower cost (1e-9 relative); the fit does not depend on the quotes' order (1e-7 in vol);
the noiseless slice is now recovered to 1e-6 in vol, where the old test allowed 2e-3.

## § #746 item 2 The calibration against the model at SPY's fit (2026-12-19)

**Status:** *Done*. The criterion that replaces #714's (maintainer, 2026-12-17): **at the fitted
parameters, the calibration's price minus the Monte-Carlo model's is under 1 paired standard error +
1 bp of implied vol.** Held by `CalibrationRouteMatchesTheModelAtSpysFittedParameters`.

**The exact route meets it; the linear stand-in did not**, contrary to what the decision assumed (2.2 bp at
T = 2 is over 1 s.e. + 1 bp). SPY's surface of 2026-12-16 fitted by the exact route, Rao-Blackwellised
Monte Carlo at dt = 1/96, 2^21 paths, six strikes per expiry, errors in bp:

| rho_{v,r} | T | s.e. | exact | linear | linear, cells over |
|---|---|---|---|---|---|
| 0 | 0.925 | 0.10-0.44 | -0.5 to +0.1 | -0.7 to +1.0 | 0 |
| 0 | 2 | 0.07-0.40 | -0.5 to +0.1 | -1.0 to +2.05 | 1 (K/F 1.316, s.e. 0.07) |
| -0.29 | 0.925 | 0.09-0.43 | -0.4 to +0.2 | -0.7 to +0.8 | 0 |
| -0.29 | 2 | 0.06-0.40 | -0.5 to +0.1 | -1.1 to +1.24 | 1 (K/F 1.147, s.e. 0.15) |

Above the forward, where the standard error is 0.06 to 0.15 bp, the exact route is within 0.15 bp. At
each route's own fit against the plain Monte Carlo (four seeds of 2^18 paths, s.e. 0.4 to 1.5 bp, 16 cells per
rho_{v,r}), the linear stand-in is over on 4 and 2 cells; the exact route on one each, K/F 1.33 at T = 0.925
(+2.6 and +2.3 bp for a s.e. of 1.2 and 1.1), the plain run's noise: +0.08 and +0.04 (0.10) above.

## § #829 Heston-Hull-White: where the affine approximations have no price (2026-12-23)

**Status:** *Done* for H1-HW, H1-linear and H2-HW. The exact route had the same defect in its last terms, corrected
next ("§ #840").

**Observed.** `h1hw_cos_prices` and its two siblings returned 3e20, 1e149, 0 or NaN for admissible parameters.

**Cause.** The approximations replace sqrt(v) by a stand-in that stays at some m > 0 when v reaches 0. With
s = sigma_r B, ln F and v then have, at v = 0, the covariance matrix [[s^2 + 2 rho_{S,r} s m, xi rho_{v,r} s m],
[., 0]], which is not positive semi-definite when rho_{v,r} != 0 or s < -2 rho_{S,r} m. Grzelak & Oosterlee
2011's own matrix, (A.1), has the defect where sigma_t < rho_{x,r}^2 E[sqrt(sigma_t)]^2. The transform is then
not that of a distribution. For H1-HW (derived here; checked against an independent integration of the ODEs,
and by `TheTransformGrowsWhereTheStandInDoesNotVanishWithV`):

    ln|phi(u)| ~ -sqrt(1 - rho_{S,v}^2) (v_0 + kappa theta T) / xi u - Q u^2 / 2,
    Q = int_0^T s^2 + 2 (rho_{S,r} - rho_{S,v} rho_{v,r}) s E[sqrt(v_t)] dt.

For Q < 0, |phi| falls, turns and grows. `cos_grid` doubles the number of terms until the last is negligible, so
it steps over the turn, goes to its cap of 8192 and sums terms that grow. The NaN are inf - inf past the turn.
The floor at the intrinsic value hid the negative sums. Neither the range, nor a branch of the logarithm, nor an
overflow before the turn plays a part.

**Guard.** A put's cosine coefficients are at most 4 / ((b - a) u^2), which bounds what a set of terms is worth.
The tolerance is 1 bp of implied vol at the money. While the terms regained above the smallest modulus are worth
less, the price is the old one to the bit. Past it the series stops at the turn if it had converged there to the
same tolerance; otherwise `HestonHullWhiteApproximationRefused` names the regime. A put outside its no-arbitrage
bounds by more than the tolerance is refused too: some transforms decay and still give a negative put.

The bounds alone would not do: on one market set (H1-linear, T = 0.17) all seven calls were inside them, 3772 bp of
vol from the exact price at the worst strike, 1.7 bp once stopped at the turn
(`CorrectsAWrongPriceInsideItsBounds`).

9000 random sets of prices per route and family (three seeds, 1500 parameter sets, calls and puts; "market":
xi 0.1 to 2, T 0.1 to 10, |rho_{S,r}| <= 0.6, |rho_{v,r}| <= 0.5; "wide": the calibration's box and beyond):

| Family | Route | Identical | Stopped at the turn | Refused | Before: outside the bounds |
|---|---|---|---|---|---|
| market | H1 | 8190 | 438 | 372 | 778 |
| market | H1-linear | 8730 | 206 | 64 | 234 |
| market | H2 | 8758 | 110 | 132 | 228 |
| wide | H1 | 8200 | 360 | 440 | 728 |
| wide | H1-linear | 8740 | 188 | 72 | 228 |
| wide | H2 | 8492 | 114 | 394 | 420 |

**What the guard does not see.** It tests the transform, not the approximation. Against the exact transform (the
PDE on every term), on 6000 market sets, the worst of seven strikes to four deviations, in bp of vol at the money
(median / 90 % / largest):

| Route | Identical | Stopped at the turn | Refused, had it been stopped at the turn |
|---|---|---|---|
| H1 | 0.6 / 7.4 / 132 | 5.9 / 16 / 49 | 13 / 40 / 86 |
| H1-linear | 0.07 / 1.7 / 31 | 1.8 / 7.9 / 23 | 3.4 / 7.8 / 20 |
| H2 | 0.05 / 1.8 / 113 | 3.7 / 13 / 57 | 21 / 54 / 164 |

So the error passes 1 bp before the guard acts (H1: 2537 of the 5775 sets it prices), 10 bp too (515), and
1 vol point on 3 sets for H1 and 1 for H2, whose transforms decay as a distribution's does. No criterion for
those was found in the cause. The exact route is the answer, and the default.

The largest errors still returned without a word, in bp of implied vol, from an independent review:

| Family | Series | H1 | H1-linear | H2 |
|---|---|---|---|---|
| market | whole | 113 | 56 | 74 |
| market | stopped at the turn | 63 | 16 | 28 |
| wide | whole | 919 | 256 | 840 |
| wide | stopped at the turn | 93 | 50 | 179 |

These approximations are not for use in the wide family, and the guard does not say so. Some prices there also break
the convexity between strikes by more than 5 bp: 6 of 1,929 for H1, 13 of 1,905 for H2, none in the market family.

**Calibration.** A refused trial point has infinite residuals: Levenberg-Marquardt never steps there, reads the
slope from the other side, and returns such a start unconverged. Before, NaN residuals gave a zero gradient and
the first start came back "converged". On an ordinary surface (v0 0.04, kappa 1.5, theta 0.05, xi 0.6, rho -0.7;
a 1, sigma_r 2.5 %, rho_{S,r} -0.4, rho_{v,r} -0.3) the default calibration ended there, 142 bp from the
surface; it now ends at 1e-4 bp. A fit whose last point is refused throws, with the regime.

A fit can be held at the edge of the refused region: the long steps are refused, a tiny one passes, and the step
tolerance took that for convergence (an H1-linear fit 316 bp from its surface, whose parameters are priced and miss
by 4.4 bp). `converged` is now false when the last iteration met a point without a value, as a trial or as a bump
(`CalibrationReport::met_no_value`). The fit is no better; it says so.

A maturity where the exact route gives a put outside its no-arbitrage bounds has no value either. Quotes left without
a price are counted, and the site shows a warning that names their maturities.

Where none of the eight starts has an H1-HW price, the fit goes on from the first one with H1-linear, then the exact
route. If neither has a price next to it, that guess came back as the fit (7 % of vol, sigma_r 1 %, rho_{S,r} -0.8:
kappa 1, xi 0.3, 117 bp, under the site's limit of 400 bp). It is now refused, as is a fit held within 5 % of a
start. Starting the exact route from the other guesses was not tried: a fit on it alone takes more than the 20 s a
pricing may.

On 15 site-like surfaces (5 maturities x 8 strikes, rho_{S,r} -0.60 to 0.28, two cores), repriced by the exact route of
"§ #840": before #829, 7 fits were at 75 to 392 bp and 2 failed. After #829 the parameters were right, with 8 or 16 of
the 40 quotes unpriced on 7 of the surfaces; "§ #840" has the result once these have a price.

The other calibrations on the same Levenberg-Marquardt, on random synthetic targets: 40 rough Bergomi, 120
Hull-White and 16 Heston are identical to the bit. Of 1,200 SABR smiles, 3 moved, all to a lower RMSE, and 1 kept its
parameters but no longer says "converged"; they are absurd smiles, whose trial steps have no value.

## § #840 Exact Heston-Hull-White: the last terms of the series (2026-12-23)

**Status:** *Done*; the PDE's own grid at a small vol of vol followed in "§ #852", the cap on the number of terms in
"§ #851" and the stand-in alone below xi = 0.05 in "§ #854".

**Observed.** `hhw_exact_cos_prices`, the default route, returned NaN, 0 or 1e170 on 44 of 3,000 random market sets and
26 of 3,000 wide ones, and prices up to 145 bp of vol off inside their bounds.

**Cause.** It solves the PDE until its transform and the linear stand-in's agree, then finishes on the stand-in's. That
one need not be a distribution's ("§ #829"): it can turn and grow, and the last terms had no guard.

**Fix.** While what the stand-in regains above its smallest modulus is worth less than `cutoff_tolerance` (1e-7 of
strike x discount factor, bounded as in "§ #829"), the price is the old one to the bit. Past it, the series stops at the
turn if 4 |phi| / (pi u) is worth less than that there (derived here). If not, the PDE goes on from the turn, until its
last term is; under xi = 0.05, where there is no PDE, the price is refused.

Going on with the PDE in every case was tried first. It is worse: at a small xi its default grid grows too at a large u,
and one of 20,000 sets of the calibration's box was 4.3 bp off (xi 0.056, T 0.61; 0.0004 bp now). The PDE is still
needed past the turn on 27 of 40,000 sets (20,000 over the box, 20,000 with xi under 0.15).

**What the grid cannot price.** The bad PDE of #852 also acts before the hand-over, where #840 stops hiding it: NaN
became 63 for a call on F = 1 (xi 0.05, T 8.13). `hhw_exact_cos_prices` now refuses a put outside its no-arbitrage
bounds, and one that the PDE's Richardson step alone, (fine - coarse) / 3, moves by more than 1 bp of vol at the money:
the grid has not converged there. The two solves exist already, so the test costs one more sum of the series. The
calibration takes such a maturity for unpriced.

Against 200 cells and 40 steps, on random sets where the PDE is weakest (xi 0.05 to 0.12, rho_{S,r} -0.95 to -0.1):
of the 48 found inside their bounds and more than 0.5 bp off, up to 44 bp, 36 are refused. The 12 that pass are 0.5 to
2.0 bp off. Of 3,000 market sets none is refused; of 3,000 wide ones 17 are, 7 of them more than 1 bp off and 10 less
than 0.7 bp off, mostly over 10 to 25 years: a price lost for an error that the extrapolation had mostly removed. The
test does not see the cap on the terms (#851), nor an error common to both solves: one wide set over 0.05 years passes
5.9 bp off. "§ #852" deals with the grid itself.

**Prices.** The same 6,000 sets, seven strikes to four deviations, against the PDE on every term with a range that reads
no approximation, in bp of vol at the money:

| Family | Identical | Moved | Moved: worst before | Moved: worst now | Identical: 99 % / worst |
|---|---|---|---|---|---|
| market | 2950 | 50 | NaN | 0.0018 | 0.0005 / 0.0023 |
| wide | 2952 | 31 | NaN | 0.0008 | 0.025 / 33 |

- Eleven of the moved sets were inside their bounds, and gave no sign of the error: 145, 127, 0.7, 0.2 and 0.08 bp for
  the worst five. They are now within 2e-4 bp.
- A Monte Carlo conditional on the variance's path, which uses no Heston-Hull-White transform, agrees on these: 0.05,
  0.11 and 0.04 bp from it on the first three, for standard errors of 0.09, 0.20 and 0.03. On the sets furthest from it
  its difference halves with four times the steps: its own bias.
- Against 200 cells and 40 steps in place of 50 and 10, the 81 moved sets are within 0.022 bp.
- The 33 bp, on a set that did not move, is the cap of 8192 terms (vol of vol 3.9 over 29 years, #851).
- Under xi = 0.05, 16 of 16,000 wide sets were NaN: 8 have a price, 8 are refused.

**Calibration.** On the 15 site-like surfaces of "§ #829" every quote has a price and every fit converges: 27 to 75 bp,
1.8 to 15.4 s on two cores (seven had 8 or 16 of 40 quotes unpriced). So do the 48 random surfaces, in 18.8 s at most
(six had not converged). The quiet surfaces (6 to 8 % of vol, rho_{S,r} -0.6 to -0.8), refused or stopped before, fit
to 11 to 16 bp, but two of the four take over 30 s, more than the 20 s a pricing may (#846).

Of 38 surfaces priced by the model at a start's parameters or within 10 % of them (rho_{S,r} -0.8 to -0.2, vol 7 to
30 %), 37 come back at 0.00 bp and none is refused as a starting guess. Five took 51 to 181 s. The last one stops at its
iteration cap after 192 s, 7 bp away, and says so. That refusal still serves: of 2,606 random quiet surfaces under
strong rates (sigma_r up to 6 %), 21 have no price at the first start on any route; 19 are refused, 2 are fitted. The
default grid is 1.1 to 103 bp off at each of these 21 starts.

**The guard in the calibration** never fired in these fits. Over the calibration's whole box 161 of 12,000 random sets
trip it, 16 of them for a put outside its bounds.

**Below xi = 0.05** the linear stand-in is used alone. It is exact in the limit only: 12 bp off a Monte Carlo at xi
0.0386, T 14.5 (#854). The calibration does not go there.

## § #852 Exact Heston-Hull-White: the PDE at a small vol of vol (2026-12-23)

**Status:** *Done* for xi >= 0.05; the cap on the number of terms, which is behind the last 4 refusals of the box, is in
"§ #851" and the stand-in alone below 0.05 in "§ #854". Left: silent errors up to 0.23 bp at short maturities, kept as they are (below). Set aside: extrapolating the slope of ln h
to the midpoint and a domain tilted by Heston's transform, no measurable gain.

**Observed.** On the default grid (50 cells, 10 steps, extrapolated) the PDE for h was 1 to 100 bp of vol off, or grew
without bound, on part of the calibration's box: small xi, strong rho_{S,r}, long T. A finer grid cured some sets and made
others worse. Since #840 most of them were refused.

**Cause 1: h is a bad unknown.** Along the mean path of v, ln h is about iu (iu - 1) rho_{S,r} int s sqrt(v), tens of
units from one end of the grid to the other. A cell sees h change by a factor, and Crank-Nicolson multiplies by
(1 + z/2) / (1 - z/2) where the solution multiplies by e^z: the wrong sign past z = 2.

**Cause 2: rounding.** Next to v = 0 only kappa theta h_v is left and the difference weights reach M^4 / v_max. A solution
near 1 then carries noise worth 0.2 to 0.6 bp where kappa theta is far above xi^2 v (T 0.05, v0 far under theta).
Both solves of the extrapolation carry it, so its step did not show it.

**Fix.**
- The linear solve carries h - 1, with the potential as a source. The noise is gone, at no cost.
- `logarithm`: the PDE for w = ln h, the Cole-Hopf transformation (E, Han & Jentzen 2017, arXiv 1706.04702, Lemma 4.2,
  for the heat equation; our terms are derived in the header). w is smooth, of order u^2. Its w_v^2 is linearised at the
  slope of the step's start: one tridiagonal solve a step, second order (2.000 to 2.018 measured on Heston's
  closed form). As xi -> 0 it meets the deterministic-variance limit, a closed form, with an error in xi^2.
- ln h is not used everywhere: its equation is not linear, and at a large u on a fine grid it can overflow where h does
  not.
- So the ordinary route is the linear one. When the Richardson step moves a put by more than 0.1 bp of vol at the money,
  the series is solved for ln h, on 1, 2 then 4 times the grid, then for h on 4 times; the smallest step is kept. Over
  0.3 bp there is no price (#840's bar was 1 bp), nor for a put more than 1 bp outside its bounds.
- The series stops once its terms are worth less than `cutoff_tolerance` where the stand-in never meets the PDE. It ran
  to 8192 terms: 0.5 s a maturity, and sometimes no price, since the PDE's far terms can grow. On one set of the weak
  corner the best step is 2.7 bp without the stop and 0.04 bp with it, the price 5e-5 bp from a converged one
  (`TheSeriesStopsWhereItsTermsAreWorthNothing`).

**Refusals and accuracy.** The bar is now 0.3 bp (1 bp before): of 1,657 weak or drawn sets read closely, only one had no
grid under it. Errors in bp of vol at the money, seven strikes to four deviations, against the PDE without the control on
200 or 400 cells, or ln h on 200. **The error was not measured on every set**: only where the first step was over 0.05 bp,
and on 1 set in 100 besides, with the code before its last simplification (which moved 3,000 sets by 0.02 bp at most, one
by 0.09):

| Family | Sets | Refused before | Refused now | Sets measured | Worst error of those |
|---|---|---|---|---|---|
| market | 3,000 | 0 | 0 | 208 | 0.06 |
| weak corner (xi 0.05 to 0.12, rho_{S,r} -0.95 to -0.1) | 3,000 | 83 over 1 bp | 0 | 603 | 0.16 |
| the calibration's whole box (#840's 12,000 sets) | 12,000 | 161 | 4 | 418, of other draws | 0.18 |

- The review measured every set of fresh draws on the final code, with no selection: 129 market and 371 weak-corner sets,
  no confirmed error over 0.1 bp.
- The 4 refusals were refused before too, and all come from the cap on the terms (#851): the stand-in gives a range so
  wide (half-width 760 to 51,000 in ln F) that the series stops at 8192 terms, and a put leaves its bounds. With 65,536
  terms all four have a price.
- **Silent errors go a little past 0.18 bp.** The step does not see an error that both solves share. In a corner drawn on
  purpose (T 0.01 to 0.3, v0 far under theta, sigma_r 2 to 10 %) the review found 14 confirmed errors over 0.1 bp in 1,025
  sets, for steps of 0.015 to 0.1 bp, all at xi 0.05 to 0.15. The worst is 0.23 bp (xi 0.075, kappa 8.3, T 0.27, step 0.06;
  300 to 800 cells agree to 0.01 bp). They come from the 50 cells, not from the time steps: 200 cells with the same 10
  steps leave 0.01 bp, 40 steps on 50 cells change nothing. A Monte Carlo confirms the 0.18 bp of the table (xi 0.10,
  kappa 7, T 0.036, step 0.007).
- h on 4 times the grid is the last resort where ln h overflows. One set of the box has a step of 1.1 bp without it, 0.06
  with it, and a price 0.002 bp from the converged one (`TheSolveForHOnTheFinestGridIsTheLastResort`). A series that is not
  finite counts as not converged (`ASeriesThatIsNotFiniteHasNotConverged`).
- `PricesTheMonteCarloModelAtASmallVolOfVol` holds six sets against a Monte Carlo conditional on the variance's path
  (1600 steps, 5.1 million paths), which uses no transform of the model: within 1 standard error at the hard ones, and
  within 0.08 bp where the standard error is negligible.
- One set (xi 0.166, rho_{S,r} -0.95, T 1.8) had a best step of 0.5 to 0.7 bp and was 1.3 bp from the Monte Carlo,
  seven standard errors. It passed the bar of 1 bp; it is refused now, and is the reason for the lower bar.
- On 1,500 market sets the median move is nil, 99 % move by less than 0.03 bp, the most by 0.11 bp, towards the converged
  price.

**Calibration.** On two cores, before and after (noisy machine; best of three runs for the first line):

| Surfaces | Before | Now |
|---|---|---|
| 15 site-like ("§ #829"), in all, same RMSE | 119 s | 107 s |
| 4 quiet (6 to 8 % of vol, "§ #840"), one run, same RMSE | 16 to 44 s | 5 to 6 s |
| 24 random, site-like rate vol, best of four, identical fits | 78.8 s | 81.6 s |
| 48 random in the weak corner, 8 at a time | up to 190 s, 11 refused, others up to 120 bp off | 0.6 to 15 s, none refused, 47 converged |

On ordinary surfaces there is no visible slowdown: +4 % on the 24, -10 % on the 15, both within the machine's noise.

Two of the 48 stay far above their noise of 3 bp:
- One at 18 bp (14 before the change), not converged. The search on the approximation uses the whole budget of 100
  iterations and leaves one to the exact route, which needs 5 to reach 2.4 bp from there (fixed in "§ #862").
- One at 33 bp, theta at its lower bound of 1e-4, converged whatever the budget. It looks like a local minimum: on the way
  to the true parameters the residual rises from 31 to 34 bp, then falls to 7.
The surface that `AStartingGuessIsNotAFit` saw refused now fits.

**Cost.** A price is solved again on 2 % of the market sets. Where the series runs to its cap of terms (#851) and the step
is over 0.1 bp (large xi, 13 years and more) the finer grids cost 3 to 15 s a maturity, for 0.5 to 1 s before
(23 s on the worst set of the box, on a loaded machine).

## § #862 Heston-Hull-White calibration: iterations kept for the polish (2026-12-27)

**Status:** *Done*.

**Observed.** The search on H1-HW and the two polishes (linear stand-in, then exact route) shared one budget of 100
iterations. A search that used it all left one iteration to each polish: 18.0 bp on the surface of the issue, where the
exact route's optimum is at 2.37 bp.

**Fix.** Each polish gets what the search left, and at least 20 iterations (or `max_iterations` if the caller asks for less).

**Measured** on 4 cores of a cloud machine (gcc 13, fits run one at a time). RMSE in bp of the exact route's fit on the
issue's surface, by the least number of iterations a polish gets:

| `max_iterations` | 1 (before) | 5 | 10 | 20 (now) |
|---|---|---|---|---|
| 20 | 38.16 | 2.374, not converged | 2.374 | 2.374 |
| 50 | 18.07 | 2.374 | 2.374 | 2.374 |
| 100 | 2.374 | 2.374 | 2.374 | 2.374 |

On this build the default budget is enough for that surface (86 iterations in all); the run that ends at 18 bp takes 1.0 s
with a budget of 50 and 2.1 s now.

On 48 other random surfaces of the weak corner (xi 0.06 to 0.16, rho_{S,r} -0.95 to -0.75, 3 bp of noise), at the default
budget: one ran out before, at 10.8 bp, and reaches 2.9 bp now, in 3.5 s instead of 2.4 s. All 48 converge (47 before) and
the 47 others end at the same RMSE to 0.01 bp.

## § #851 COS series: a price the cap on the terms leaves unfinished is refused (2026-12-27)

**Status:** *Done*. Set aside: going on past 8192 terms, and a narrower range where the linear stand-in's is far too wide
(the refusals of "§ #852" that come from it stay refusals).

**Observed.** `cos_grid` doubles the number of terms up to `max_terms` = 8192 and said nothing when the last term still
counted. With a vol of vol of 2 to 4 and Feller violated a hundredfold the price was tens of bp of vol off, inside its
bounds: 43, 29 and 10 bp under Heston on the issue's three sets (at rho = -0.5), against 262,144 terms.

**Estimate.** A put's cosine coefficients behave as 2 / ((b - a) u^2). With U the last u, m = |phi(U)| and l the
exponential rate of |phi| read between U / 2 and U, what is left out is at most m / (pi U) min(1, 1 / (l U)) of strike x
discount factor (`cos_truncation_error`, derived in the header). Where an approximation's transform turns, it is read at
the turn. Heston, 8192 terms against 131,072, seven strikes to four deviations:

| Random sets | At the cap | Error over 1 bp | Refused (estimate over 1 bp) | Error over the bar, not refused |
|---|---|---|---|---|
| market (xi 0.1 to 2, T 0.1 to 10), 60,000 | 685 | 0 | 2 | 0 |
| the calibration's box and beyond (T 0.02 to 30), 20,000 | 1,775 | 209 | 331 | 0 |

The estimate was above every error over 0.3 bp. The largest ratio of error to estimate in the test is 0.84.

**Bar.** 1 bp of vol at the money for Heston and the affine routes (their guard's own bar, "§ #829"), 0.3 bp for the exact
route (its grid's, "§ #852"). `heston_cos_prices` throws `COSSeriesNotConverged`, the others their usual refusal. A
Heston-Hull-White calibration takes the maturity for one without a value; a Heston one first goes on to 65,536 terms.
Without that the review of the change found fits held at the edge of the refused region (xi over 2.5, kappa down to 0.05).
On eight surfaces made there (7 maturities to 5 years, noise of 0.1 % of the vol) the RMSE is 0.8 to 1.6 bp, against 1.4
to 3.4 bp before the change and 4 to 12 bp without the extra terms, in 3 to 17 s against 2 to 10 s before. `cos_prices` on a bare transform does not know the maturity, so it
does not refuse: its callers read `cos_truncation_error`.

**Unchanged elsewhere.** 2,000 market sets, three strikes, four routes (Heston, H1-HW, linear, exact): same bits, same
refusals. 48 random Heston-Hull-White calibrations (24 site-like, 24 in the weak
corner): same fits.

## § #854 Exact Heston-Hull-White below xi = 0.05: the stand-in is refused where it may be wrong (2026-12-27)

**Status:** *Done*, by a refusal. Set aside: a PDE for xi < 0.05 (below).

**Observed.** Below xi = 0.05 the exact route prices with the linear stand-in alone: 12 bp of vol off on two of the
issue's sets, without a warning.

**Estimate.** `H1LinearHWCharacteristicFunction::vol_error_estimate`: the standard deviation of what the regression of
sqrt(v) on v leaves, integrated in absolute value over the option's life as a part of the variance of ln F, plus the
error of the stand-in's own time mesh on that variance (up to 3 bp at a large kappa T). Over 0.3 bp there is no price.

**Measured** on random sets (xi 1e-4 to 0.05, T 0.05 to 20), against a Monte Carlo conditional on the variance's path with
its xi = 0 limit for control:
- 82 sets with an estimate of 0.02 to 0.5 bp: no error above its estimate by more than two standard errors, the closest
  at 0.99 of it.
- It is cautious where the regression is what fails: 37 for an error of 12 bp, 43 for 12, 15 for 5 on the issue's sets.
- 375 sets of 6,000 are refused.

**The PDE for ln h was tried there and not adopted.** Where v_0 is well above 0 or theta small it is right: within 1.2
standard errors of the Monte Carlo on nine sets, the issue's three among them, where the stand-in is 3 to 20 bp off. But
with v_0 far below theta or a large kappa T, almost without diffusion, it can be 4 to 37 bp off while its two grids agree
to 0.02 to 0.3 bp: xi 0.0008, v0 0.13, kappa 4.0, theta 0.37, T 2.4, for one. It would need a sign of its own error first.
The calibration's lower bound is 0.05: it is not concerned.

## § #751 Heston-Hull-White on the GPU: the CPU model's paths (2026-12-27)

**Status:** *Done* for prices. The adjoint stays on the CPU (§ #749), no knock-out step (the CPU model has none either), no
multilevel (#750).

**What runs.** `HestonHullWhiteSimModel::describe_device` describes the model as
`DeviceModel::Kind::HestonHullWhite`: per step the Hull-White coefficients of `init` (Cholesky factors, decay,
means) and which coupling table it reads; the tables of `detail::HhwCouplingTable`, one per distinct step
length; per date the discount, bond and forward terms. The step is written with the IR builder
(`src/scripting/ir_path.cpp`), so the CUDA kernel is generated and `script_jit_kernel.cu` did not change. QE's
variance draw is shared with Heston's and SLV's step. Two operations were added to the IR: `Floor`, and `ThetaAt`,
a parameter read at a computed index, for the table lookup.

**The state** is (D, v, x, I), D = S exp(-I) with x the rate's factor and I its integral. D over the date's
1 / P(0, t) is the deflated spot, which is what the kernel's spot control reads, so that control needed no case of
its own.

**Tests.**
- `HestonHullWhiteIr` (CPU, `tests/testHestonHullWhiteIr.cpp`): the generated blocks run on the host against
  the CPU model on the same draws, seven markets (Feller violated, a variance started at 0, no rates correlation,
  the variance and the rate tied, a carry curve, steps past the end of the coupling table) by six products, 4,000 paths each: every path within
  1e-11 relative. Removing the loading's cap, the table's cell at QE's switch or its closed form past the end each
  fails it.
- `GpuHestonHullWhite` (`tests/gpu/testGpuHestonHullWhite.cpp`): prices and errors against the CPU engine's at
  `cpu_gpu_tolerance.hpp`, the spot control, and an American put under one fitted rule.

**Results on the server** (2026-12-27, one V100, two CPU threads, `qm_heston_hull_white_gpu_bench 50000 52 2 5` at
3194133, machine shared). Both devices give the same ten decimals on every row. `rule` is the exercise rule's
fit, on the CPU in both cases; `first` includes the kernel's compilation when the cache does not hold it.

| Product | Rule (ms) | CPU (ms) | GPU (ms) | GPU, first (ms) |
|---|---|---|---|---|
| European call, 1 y | 0 | 344.9 | 2.8 | 482 |
| Asian call, 1 y | 0 | 431.4 | 3.3 | 5063 |
| American put, 1 y | 873 | 503.5 | 3.2 | 5328 |
| European call, 5 y | 0 | 1733.6 | 12.7 | 15.0 |
| Asian call, 5 y | 0 | 2200.3 | 15.2 | 16.1 |
| American put, 5 y | 4134 | 2490.2 | 14.4 | 15.2 |

So a request that names no device now goes to the GPU when the server has one (`pricing_service._device`), as
under Heston and SLV. A script shape seen for the first time waits about 5 s for its kernel. An American keeps
its rule on the CPU, which is then nearly all of its time.

**One defect the GPU test found.** With a variance started at 0, prices differed by 5e-11 to 3e-10: where the
loading is capped, the spot's own noise is sqrt(total - load^2) = 0, and each device took the root of its own
rounding residue, 1e-8 of the loading. Both now set it to exactly 0 there
(`HestonHullWhiteIr.AtTheLoadingsCapTheSpotsOwnNoiseIsOut`); the tolerance did not move.

**Refused by name:** adjoint greeks and knock-outs under this model. There is no interpreter version: with
`QM_SCRIPT_JIT=0` an `auto` request stays on the CPU and says so.

## § #749 Heston-Hull-White's adjoint risks: QE's own path (2026-12-27)

**Status:** *Done* for the first order, on the CPU's tape. No second order and no GPU adjoint.

**Which path.** Heston's greeks come from an Euler run beside the QE price, whose bias is of order nu - eps far below
Feller. The maintainer chose on 2026-12-27 to differentiate the QE scheme that gives the price instead, on the
condition that its risks stay within 3 standard errors of bumps. `HestonHullWhiteAadModel<T>`
(`models/hybrid/heston_hull_white_aad_model.hpp`) is that scheme on a differentiable number: its path is the pricing
model's to 1e-10, so the risks are those of the price shown. Risks: spot, div, v0, kappa, theta, xi, the three
correlations, sigma_r, the curve's factors, the mean reversion. The coupling table enters by its slopes in
(kappa, theta, xi), a node held on its branch.

**What a path's derivative could miss.**

- *QE's atom at 0*: nothing, V' reaches 0 continuously.
- *QE's switch of branch*: V' jumps between two laws of equal mean and variance. The missing term,
  E[delta(psi - psi_c) dpsi/dp (f_exp - f_quad)] for a parameter p, was estimated on its own: each path within 0.15 of the switch run
  again on both branches with the same draws. On 1M paths of BENCHOP-SLV problem 3 it is 0.02 +- 0.16 of a put's v0
  risk of 41, 0.0004 +- 0.001 of 0.5 for kappa, 0.0004 +- 0.016 of 14.5 for theta, 0.006 +- 0.015 of -1.2 for xi. It is
  not corrected. At 4 steps a year a review saw it (xi risk of a bond times the vol, 4 paired standard errors), not at 24
  or 64.
- *Rare paths*. This is what failed the first version. A step from a small V multiplies dV by about V' / E[V'], of mean 1
  and second moment 1 + psi; on BENCHOP's problem psi reaches 25, and a path that stays there has an enormous
  derivative. On two seeds of 16M paths the v0 risk of the put had a standard error of 0.59, then 1.50, and against
  bumps two v0 risks and one xi risk of 48 were 3.2 to 4.0 "standard errors" away: errors that did not see the paths they missed.

**The remedy.** Where psi at V = 0, xi^2 / (2 kappa theta), is above 7, the exponential branch is differentiated by its
law: V' held at its value, the density's score times the payoff (the engines' `add_path_score`, #495), and the move of
the draw that gives this V', which the rate's noise reads. The derivative restarts from 0 at each such step. Both ways
have the same mean; which is less noisy depends on the market (put's risks, standard errors, 1M paths, 400k for the first and last rows):

| psi at V = 0 | v0, path | v0, score | theta, path | theta, score | xi, path | xi, score |
|---|---|---|---|---|---|---|
| 3.9 (SPY's shape) | 0.31 | 1.2 | 0.36 | 1.1 | 0.035 | 0.16 |
| 5 | 0.28 | 0.68 | 0.21 | 0.53 | 0.053 | 0.15 |
| 7 | 0.51 | 0.76 | 3.2 | 0.49 | 0.35 | 0.13 |
| 10 | 2.3 | 0.79 | 0.94 | 0.45 | 0.26 | 0.11 |
| 15 | 1.1 | 0.77 | 1.1 | 0.40 | 0.12 | 0.087 |
| 25 (BENCHOP) | 3.3 | 0.97 | 4.1 | 0.28 | 0.44 | 0.094 |

Below 7 a rare path can still weigh on the risks to kappa, theta and xi (review:
at kappa 0.05, theta 0.70, xi 0.55, one seed of six at 20,000 paths gave a kappa risk of 43 +- 25 for 70).

**Weighing the score.** The score's mean is 0, so the engines weigh it by the payoff less its mean over the batch's
earlier paths (`centres_path_score`, this model only: the jump models keep their figures). Without it a note paying
100 - put had a v0 error of 16.6 where the put has 2.0 (review, 65,536 paths, psi 25); with it, the put's.

**Against bumps** (`benchmarks/heston_hull_white_risks.cpp`; central bumps of 1 % on the same draws, 0.1 % of the spot;
12 parameters by a put, a call at 120, an Asian call and a digital of 5 % spread, one year, 64 steps):

| Market | Paths | Worst of 48 paired gaps, in standard errors |
|---|---|---|
| BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} 0.5 | 8M | 2.62 (div, call) |
| SPY's shape, rho_{S,r} 0.2, rho_{v,r} -0.2 (bumps of 0.1 %) | 16M | 2.34 (theta, call) |

SPY's shape is v0 0.0165, kappa 3.05, theta 0.0535, xi 1.132, rho -0.76: near the site's fits, not one of them.

**Cost.** 50,000 Sobol paths asked (65,536 run), two CPU threads: price 0.33 s and adjoint 1.9 s at one year, 1.6 s and
9.5 s at five.

**On the site.** `greeks_method="aad"` prices as without greeks, on the GPU when there is one, then runs the adjoint on
the CPU under the same exercise rule, on at most 65,536 paths and 11.5M path-steps (32,768 paths at 5 years); the
diagnostics say how many. The second order is refused by name, the page hides its switch.

**Tests.** `HestonHullWhiteAad`: the path equals the pricing model's, a path's derivative equals its bump (below the
threshold), a note has its put's errors, the mean equals bumps on the same draws on both markets, the tape equals forward mode, the engine's price is
the price run's. API: `api/tests/test_script_heston_hull_white.py`.
