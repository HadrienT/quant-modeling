# Model-independent identities, degenerate/limit theorems and benchmark-value collections (test oracles)

Scope note. Checked against `kbase_docs.txt`: none of the references below is in the knowledge base
(the KB holds related but different items: "Improved Frechet bounds and model-free pricing of multi-asset
options", the Reisinger-Whitley CN time-change paper arXiv 1210.5487, Modified Craig-Sneyd convergence,
Andersen 2008, Broadie-Kaya, Fang-Oosterlee COS, Longstaff-Schwartz, Hull 11e, etc.).

Link-status legend used throughout:
- **[verified this session]**: the link or DOI was seen in a search result or fetched during this research.
- **[DOI from memory, unverified]**: bibliographic data recalled from the literature, not re-checked online in
  this session. The DOI is given so the maintainer can resolve it by hand; if it does not resolve, search by title.
- Free copy listed first when one exists; otherwise the paid DOI / publisher page.

---

## Q1. No-arbitrage and model-free relations

### Takeaway
A small set of model-independent identities (Merton 1973 bounds and strike-convexity, Breeden-Litzenberger
density, Carr-Madan spanning, put-call parity and its American / symmetry variants, in+out=vanilla,
digital = limit of call spread, static barrier replication under put-call symmetry) can be run as property
tests against *every* (model, engine) pair; the Davis-Hobson / Carr-Madan 2005 conditions give a checkable
"no static arbitrage in a strike-maturity price grid" test for calibrated surfaces (local vol, SLV, Heston).

### Cited Findings

**Bounds, monotonicity, convexity, homogeneity**
- Merton, R.C. (1973). "Theory of rational option pricing." *Bell Journal of Economics and Management Science* 4(1):141-183. Gives the model-free bounds max(S e^{-qT} - K e^{-rT},0) <= C <= S e^{-qT}; C decreasing and convex in K, increasing in T (no dividends); American call on a non-dividend stock = European call; and (Theorem 9 / homogeneity section) degree-1 homogeneity of the price in (S,K) when returns are independent of the price level. Paid: https://doi.org/10.2307/3003143 [DOI from memory, unverified]. Tests: bounds, monotonicity in K and T, discrete strike-convexity C(K-h) - 2C(K) + C(K+h) >= 0 for every engine; C_American = C_European when q = 0; P(λS, λK) = λP(S,K) for BS / Heston / Merton-JD / Kou / Bates (not for local vol with absolute-level surface, nor SABR with β<1).
- Breeden, D.T. & Litzenberger, R.H. (1978). "Prices of state-contingent claims implicit in option prices." *Journal of Business* 51(4):621-651. Risk-neutral density q_T(K) = e^{rT} ∂²C/∂K². Paid: https://doi.org/10.1086/296025 [DOI from memory, unverified]. Tests: finite-difference second strike derivative of any engine's call prices is non-negative and integrates to 1 (and its first moment equals the forward); digital = -∂C/∂K.
- Carr, P. & Madan, D. (1998). "Towards a theory of volatility trading." In R. Jarrow (ed.), *Volatility: New Estimation Techniques for Pricing Derivatives*, Risk Books, pp. 417-427. Gives the spanning formula f(S_T) = f(F) + f'(F)(S_T - F) + ∫_0^F f''(K)(K-S_T)^+ dK + ∫_F^∞ f''(K)(S_T-K)^+ dK and the log-contract replication of the variance swap. Book chapter (paid, Risk Books); a free author copy is widely circulated on the NYU Tandon site but the exact URL was not verified in this session. Tests: price of any smooth European payoff (power, log contract) from a strike strip of vanilla engine outputs equals the direct engine price; variance-swap fair strike under any diffusion = 2/T e^{rT} [∫ P/K² + ∫ C/K²].
- Carr, P. & Madan, D.B. (2005). "A note on sufficient conditions for no arbitrage." *Finance Research Letters* 2(3):125-130. Sufficient conditions on a discrete (strike x maturity) grid of call prices (calendar spreads, butterfly spreads, vertical spreads non-negative) for existence of an arbitrage-free model. Paid: https://doi.org/10.1016/j.frl.2005.04.005 [DOI from memory, unverified]. Test: run the three discrete inequalities on every calibrated surface / every engine price grid.
- Davis, M.H.A. & Hobson, D.G. (2007). "The range of traded option prices." *Mathematical Finance* 17(1):1-14. Necessary and sufficient conditions on a finite set of call prices (multiple strikes and maturities) for absence of model-independent arbitrage. Paid: https://doi.org/10.1111/j.1467-9965.2007.00291.x [DOI from memory, unverified]. Test: same as above, the stricter version.
- Roper, M. (2010). "Arbitrage free implied volatility surfaces." Working paper, School of Mathematics and Statistics, University of Sydney. Conditions on the total-implied-variance surface w(k,T) (monotone in T, density non-negative, large-strike limit) for a call surface free of static arbitrage. Free working paper (University of Sydney preprint); exact URL not verified in this session. Test: implied-variance surface built by the local-vol pipeline satisfies ∂_T w >= 0 and Durrleman's g(k) >= 0.
- Lee, R.W. (2004). "The moment formula for implied volatility at extreme strikes." *Mathematical Finance* 14(3):469-480. Model-free: limsup σ²_imp(k) T/|k| ∈ [0,2], linked to the largest finite moment of S_T. Paid: https://doi.org/10.1111/j.0960-1627.2004.00200.x [DOI from memory, unverified]. Test: wing slope of total variance ≤ 2 for any model output; for Heston, slope matches the moment-explosion formula.
- Hobson, D.G. (1998). "Robust hedging of the lookback option." *Finance and Stochastics* 2(4):329-347. Model-free upper bound on the lookback (on the maximum) given the vanilla call prices at maturity (Azéma-Yor embedding). Paid: https://doi.org/10.1007/s007800050044 [DOI from memory, unverified]. Test: every engine's lookback price (BS, Heston, LV, SLV, JD) ≤ Hobson bound computed from the same model's vanilla strip.
- Hobson, D., Laurence, P. & Wang, T.-H. (2005). "Static-arbitrage upper bounds for the prices of basket options." *Quantitative Finance* 5(4):329-342. Comonotonic upper bound of basket calls from marginal vanillas. Paid: https://doi.org/10.1080/14697680500151343 [DOI from memory, unverified]. Test: basket / spread engine price ≤ comonotonic bound (complements the KB's "Improved Frechet bounds" paper).
- Rogers, L.C.G. & Shi, Z. (1995). "The value of an Asian option." *Journal of Applied Probability* 32(4):1077-1088. Lower bound for the arithmetic Asian (conditioning on a Gaussian factor) plus an error bound; standard golden table for continuous arithmetic Asians under BS. Paid: https://doi.org/10.2307/3215221 [DOI from memory, unverified]. Test: MC/PDE arithmetic Asian lies between Rogers-Shi lower bound and its upper bound; geometric Asian ≤ arithmetic Asian (AM-GM, model-free).

**Parity, symmetry and static replication**
- Put-call parity C - P = S e^{-qT} - K e^{-rT} (model-free, European); American bounds S e^{-qT} - K ≤ C_A - P_A ≤ S - K e^{-rT} (stated in Merton 1973 and in Hull's textbook, KB). Test: run on every engine incl. trees and PDE.
- McDonald, R. & Schroder, M. (1998). "A parity result for American options." *Journal of Computational Finance* 1(3):5-13. American put-call symmetry under GBM: C_A(S,K,T,r,q,σ) = P_A(K,S,T,q,r,σ). Paid: https://doi.org/10.21314/JCF.1998.008 [DOI from memory, unverified]. Test: exact identity between American call and put engines (tree, PDE with LCP, LSM) with r and q swapped — a sharp oracle for the new `lcp.hpp` PDE path. (Bjerksund-Stensland 1993 use the same transformation.)
- Carr, P., Ellis, K. & Gupta, V. (1998). "Static hedging of exotic options." *Journal of Finance* 53(3):1165-1190. Put-call symmetry C(K) = (K/F) P(F²/K) under symmetric (zero-drift-of-forward, symmetric-smile) dynamics; static replication of single barriers, lookbacks and down-and-in calls by vanillas. Free: https://engineering.nyu.edu/sites/default/files/2019-03/Carr-static-hedging-of-exotic-options.pdf [verified this session, link seen in search]; paid: https://doi.org/10.1111/0022-1082.00048 [DOI from memory, unverified]. Tests: when r = q, down-and-in call (H ≤ K) = (K/H) put at strike H²/K, model-independent across BS, Heston with ρ=0, SABR with β=1 ρ=0 — compare barrier engine vs vanilla engine.
- Carr, P. & Lee, R. (2009). "Put-call symmetry: extensions and applications." *Mathematical Finance* 19(4):523-560. Generalises PCS to local/stochastic volatility (with symmetry conditions, e.g. ρ = 0 in SV), time-changed Lévy processes, and arbitrary drift via power transforms; semi-static replication of single and double barriers. Free: https://engineering.nyu.edu/sites/default/files/2019-01/CarrMathematicalFinanceOct2009-a.pdf [verified this session]; journal record confirmed (vol. 19, issue 4, pp. 523-560) via https://econbiz.de/Record/put-call-symmetry-extensions-and-applications-carr-peter/10003937125 [verified]. Test: Heston (ρ=0, r=q) and Kou/Merton JD with symmetric jump law: barrier MC/PDE price = vanilla combination.
- Bowie, J. & Carr, P. (1994). "Static simplicity." *Risk* 7(8):45-49. Static replication of barrier options by (r=q) put-call symmetry. Magazine article, paid/archive only (Risk.net), no DOI. Test: as Carr-Ellis-Gupta.
- Derman, E., Ergener, D. & Kani, I. (1995). "Static options replication." *Journal of Derivatives* 2(4):78-95 (Goldman Sachs Quantitative Strategies note 1994). Static replication of barrier options by a portfolio of vanillas matched on the barrier at chosen times. Paid: https://doi.org/10.3905/jod.1995.407927 [DOI from memory, unverified]. Test: replication portfolio price converges to the analytic barrier price as the number of matching dates grows (BS).
- In + out = vanilla (model-free, for same barrier and monitoring): direct consequence of indicator decomposition; stated with tables in Haug (2007, ch. 4). Test: every barrier engine incl. discrete monitoring and MC/GPU.
- Digital = limit of call spread: cash digital = -∂C/∂K = lim (C(K-h) - C(K+h))/(2h); asset digital + K·cash digital = call. Model-free, follows from Breeden-Litzenberger. Test: any engine.
- Reflection principle identities for GBM barrier / one-touch / lookback closed forms (Reiner-Rubinstein 1991; Haug 2007 ch. 4): e.g. one-touch paid at hit for r=q. Covered by Haug tables (Q4).

### Inferences
- The most powerful cross-engine oracles are those that relate *two different products*: in+out = vanilla, American put-call symmetry (McDonald-Schroder), and PCS-based barrier replication (Carr-Ellis-Gupta / Carr-Lee). They test barrier and American engines against the much better-validated vanilla engine, and work for models with no closed-form barrier price (Heston ρ=0, symmetric JD).
- Strike-grid no-arbitrage checks (Carr-Madan 2005 / Davis-Hobson) are cheap and suit the calibration pipelines (Dupire, SLV, SVI) rather than pricing engines.

### Gaps
- Exact page / theorem numbers inside Merton (1973) for each bound were not re-verified online.
- Carr-Madan (1998) and Roper (2010) free-copy URLs not verified this session.
- DOIs marked "from memory" must be resolved by hand.

---

## Q2. Cross-model degenerate / limit theorems

### Takeaway
Two families: (i) *mimicking* theorems (Gyöngy, Brunick-Shreve, Dupire) that make local vol reproduce any
SV/SLV model's vanilla marginals — a test that calibrated LV equals the source model on vanillas but not on
path-dependents; (ii) *parameter-degenerate* reductions (Heston σ_v→0 ⇒ BS with deterministic variance;
Romano-Touzi / Hull-White mixing formula for ρ=0; jump intensity 0 ⇒ BS; SABR ν=0 ⇒ CEV/BS/Bachelier;
CRR ⇒ BS), each a cheap exact test.

### Cited Findings
- Gyöngy, I. (1986). "Mimicking the one-dimensional marginal distributions of processes having an Itô differential." *Probability Theory and Related Fields* 71(4):501-516. Any Itô process has a Markovian diffusion with the same one-dimensional marginals, with σ²_loc(t,x) = E[σ_t² | X_t = x]. Paid: https://doi.org/10.1007/BF00699039 [DOI from memory, unverified]. Test: SLV with leverage L² = σ²_Dupire / E[V|S] reprices vanillas exactly (the identity behind #432's SLV calibration); LV calibrated to Heston prices = Heston on vanillas.
- Brunick, G. & Shreve, S. (2013). "Mimicking an Itô process by a solution of a stochastic differential equation." *Annals of Applied Probability* 23(4):1584-1628. Extends Gyöngy to path functionals (running max, running average): a mimicking process matches the joint law of (X_t, path functional). Free: arXiv 1011.0111 [arXiv id from memory, unverified]; paid: https://doi.org/10.1214/12-AAP881 [DOI from memory, unverified]. Test: explains why LV ≠ Heston on barriers/Asians; a "matched" process including the running max should reproduce barrier prices.
- Dupire, B. (1994). "Pricing with a smile." *Risk* 7(1):18-20. Local vol from call prices, σ²(K,T) = 2(∂_T C + (r-q)K ∂_K C + qC)/(K² ∂²_K C). Magazine (paid, Risk.net), no DOI. Tests: flat surface ⇒ σ_loc = σ_BS; LV engine (PDE/MC) on an LV extracted from a BS / Heston price grid reproduces the input vanillas (round trip); Dupire forward PDE prices = backward PDE prices for all strikes.
- Hull, J. & White, A. (1987). "The pricing of options on assets with stochastic volatilities." *Journal of Finance* 42(2):281-300. For uncorrelated SV, the price is the BS price averaged over the integrated variance. Paid: https://doi.org/10.1111/j.1540-6261.1987.tb02568.x [DOI from memory, unverified]. Test: Heston ρ=0 price = E[BS(σ̄²)] computed by MC over integrated variance.
- Romano, M. & Touzi, N. (1997). "Contingent claims and market completeness in a stochastic volatility model." *Mathematical Finance* 7(4):399-412. Correlated SV price = E[BS(S_0·ξ, σ̄_eff)] with conditional (mixing) spot adjustment; establishes the "conditional Black-Scholes" representation used by the mixing MC method. Paid: https://doi.org/10.1111/1467-9965.00038 [DOI from memory, unverified]. Test: Heston (ρ≠0) analytic price = mixing-formula MC price (control variate / oracle for MC engine).
- Renault, E. & Touzi, N. (1996). "Option hedging and implied volatilities in a stochastic volatility model." *Mathematical Finance* 6(3):279-302. With ρ=0, the implied-volatility smile is symmetric in log-moneyness ln(K/F) and has its minimum at the money (forward). Paid: https://doi.org/10.1111/j.1467-9965.1996.tb00117.x [DOI from memory, unverified]. Test: Heston/SABR(β=1)/Bergomi with ρ=0: σ_imp(F e^{k}) = σ_imp(F e^{-k}).
- Heston σ_v → 0 limit: deterministic variance path v(t) = θ + (v_0 - θ)e^{-κt}, price = BS with σ̄² = (1/T)∫v. The QuantLib test-suite has a dedicated test checking every Heston engine (analytic, COS, PTD, PDF) converges to that limit (hestonmodel.cpp around lines 2732-3021 on master) — https://github.com/lballabio/QuantLib/blob/master/test-suite/hestonmodel.cpp [verified this session]. Its forward-option test also uses "equivalent flat Heston vs analytical BS" (forwardoption.cpp, line ~674) [verified].
- Jump models: λ = 0 ⇒ BS; Merton JD price = Poisson-weighted sum of BS prices (Merton 1976, *Journal of Financial Economics* 3(1-2):125-144, https://doi.org/10.1016/0304-405X(76)90022-2 [DOI from memory, unverified]); Bates λ=0 ⇒ Heston. Test: series vs Fourier vs MC vs PIDE.
- SABR degenerate cases: ν=0, β=1 ⇒ Black; ν=0, β=0 ⇒ Bachelier; ν=0 general β ⇒ CEV (exact formula via non-central χ²). Hagan, Kumar, Lesniewski & Woodward (2002), "Managing smile risk," *Wilmott Magazine* Sept 2002, pp. 84-108 — magazine, no free official copy verified; paid publisher page: https://www.wilmott.com (archive). Test: SABR MC/PDE with ν→0 vs closed-form Black/Bachelier/CEV.
- Cox, J.C., Ross, S.A. & Rubinstein, M. (1979). "Option pricing: a simplified approach." *Journal of Financial Economics* 7(3):229-263. Binomial price converges to BS as n→∞. Paid: https://doi.org/10.1016/0304-405X(79)90015-1 [DOI from memory, unverified]. Test: tree European → BS within O(1/n).
- Short-rate degenerate cases (standard, cited for completeness): Hull-White a→0 ⇒ Ho-Lee; Vasicek σ→0 ⇒ deterministic rate; CIR with σ→0 ⇒ deterministic; zero-coupon bond under HW fitted to the curve reprices the curve exactly (Hull & White 1990, *Review of Financial Studies* 3(4):573-592, https://doi.org/10.1093/rfs/3.4.573 [DOI from memory, unverified]).

### Inferences
- Gyöngy/Dupire round trip (Heston prices → Dupire LV → LV engine) is the single most valuable integration test across the LV, SLV and Heston engines: equal on vanillas to tolerance, systematically different on barriers (Brunick-Shreve explains the gap). This is the same structure as the SLV lot 5 test already in the repo ("SLV calibrated to a Heston surface prices exotics as Heston"), which uses the converse direction.
- Renault-Touzi symmetry (ρ=0) and Carr-Lee PCS are the same condition seen from two sides; one ρ=0 Heston fixture serves both tests.

### Gaps
- Brunick-Shreve arXiv id and Hull-White 1990 DOI not verified this session.
- No single paper found that tabulates "LV calibrated to Heston" vs Heston barrier prices as a golden table; BENCHOP-SLV (Q4) is the closest public benchmark.

---

## Q3. Convergence orders: trees, PDE with non-smooth payoffs, Monte Carlo, discrete monitoring

### Takeaway
Measured log-log convergence order is a better oracle than a single value: CRR O(1/n) with oscillation
(Diener-Diener), Leisen-Reimer O(1/n²) on odd n, Joshi's smooth trees; Crank-Nicolson on a kinked/digital
payoff loses second order for Greeks unless Rannacher-started (Rannacher 1984, Pooley-Vetzal-Forsyth 2003,
Giles-Carter 2006); Euler weak order 1 / strong order 1/2 (Kloeden-Platen, Talay-Tubaro); BGK continuity
correction β ≈ 0.5826 for discrete barriers and lookbacks.

### Cited Findings
**Trees**
- Leisen, D.P.J. & Reimer, M. (1996). "Binomial models for option valuation – examining and improving convergence." *Applied Mathematical Finance* 3(4):319-346. Shows CRR/JR/Tian are first order with oscillation; proposes the Peizer-Pratt-inversion tree with second-order (smooth) convergence for European options. Paid: https://doi.org/10.1080/13504869600000015 [DOI from memory, unverified]. Test: log-log slope ≈ -2 for LR European at odd n; QuantLib uses a LR deep-ITM test (extendedtrees.cpp, "Leisen-Reimer tree on a deep..." comment) [verified file content this session].
- Broadie, M. & Detemple, J. (1996). "American option valuation: new bounds, approximations, and a comparison of existing methods." *Review of Financial Studies* 9(4):1211-1250. Binomial Black-Scholes (BBS: European BS at the last step) and BBSR (Richardson-extrapolated) trees, plus large comparison tables of American prices (accurate reference values). Paid: https://doi.org/10.1093/rfs/9.4.1211 [DOI from memory, unverified]. Test: BBSR tree converges smoothly; American put golden values.
- Diener, F. & Diener, M. (2004). "Asymptotics of the price oscillations of a European call option in a tree model." *Mathematical Finance* 14(2):271-293. Exact asymptotic expansion of the CRR error, explaining the oscillating O(1/n) term. Paid: https://doi.org/10.1111/j.0960-1627.2004.00192.x [DOI from memory, unverified]. Test: the CRR error envelope matches the predicted leading coefficient.
- Joshi, M.S. (2009). "Achieving smooth asymptotics for the prices of European options in binomial trees." *Quantitative Finance* 9(2):171-176. Trees whose error has a smooth expansion in 1/n, so Richardson extrapolation works. Paid: https://doi.org/10.1080/14697680802043616 [DOI from memory, unverified]. Also Joshi (2010), "Achieving higher order convergence for the prices of European options in binomial trees," *Mathematical Finance* 20(1):89-103 (paid; DOI not recalled — unverified). QuantLib implements a Joshi4 tree and notes its asymptotic series up-probability diverges at extreme parameters (europeanoption.cpp ~line 1370) [verified file content].

**PDE with non-smooth payoffs**
- Rannacher, R. (1984). "Finite element solution of diffusion problems with irregular data." *Numerische Mathematik* 43(2):309-327. A few implicit-Euler steps before Crank-Nicolson restore second-order convergence with non-smooth initial data. Paid: https://doi.org/10.1007/BF01390130 [DOI from memory, unverified]. (Cited also in BENCHOP's references, seen in the extracted reference list [verified this session].)
- Pooley, D.M., Vetzal, K.R. & Forsyth, P.A. (2003). "Convergence remedies for non-smooth payoffs in option pricing." *Journal of Computational Finance* 6(4):25-40. Shows CN loses quadratic convergence (and gives oscillating gamma) on digital/kinked payoffs; remedies: Rannacher timestepping plus averaging the payoff over the cell / placing the strike midway between nodes. Free author copy is hosted on Forsyth's Waterloo page (URL not verified this session); paid: https://doi.org/10.21314/JCF.2003.101 [DOI from memory, unverified]. Test: digital and call on the 1D ln(S/F) PDE: order 2 with Rannacher + payoff smoothing, order < 2 / oscillating gamma without.
- Giles, M.B. & Carter, R. (2006). "Convergence analysis of Crank-Nicolson and Rannacher time-marching." *Journal of Computational Finance* 9(4):89-112. Fourier-based error analysis: Rannacher start (two backward-Euler half-steps) gives second order for value, delta and gamma; recommendations on grid/time-step ratios. Free: https://ora.ox.ac.uk/objects/uuid:06cd3a4b-1dff-4ef8-836c-3a01f7fc80fd [verified this session]; paid: https://doi.org/10.21314/jcf.2006.152 [verified this session]. Note: Reisinger & Whitley (arXiv 1210.5487, already in KB) dispute Giles-Carter's conjecture on square-root time-stepping [verified in search snippet].
- Starting-step and LCP references for the American PDE (Forsyth & Vetzal 2002 penalty method, *SIAM J. Sci. Comput.* 23(6):2095-2122, https://doi.org/10.1137/S1064827500382324 [DOI from memory, unverified]): quadratic convergence of penalty-CN for American puts with Rannacher start. Test for the new `lcp.hpp`: American put PDE vs BENCHOP Problem 1b reference values, order ≈ 2 in log-log.

**Monte Carlo**
- Kloeden, P.E. & Platen, E. (1992). *Numerical Solution of Stochastic Differential Equations*. Springer (Applications of Mathematics 23). Euler strong order 1/2, weak order 1; Milstein strong order 1. Paid book: https://doi.org/10.1007/978-3-662-12616-5 [DOI from memory, unverified]. Test: discretisation bias of Euler on GBM/Heston halves when Δt halves (weak), Milstein strong error slope 1.
- Talay, D. & Tubaro, L. (1990). "Expansion of the global error for numerical schemes solving stochastic differential equations." *Stochastic Analysis and Applications* 8(4):483-509. Weak error has an expansion C·Δt + O(Δt²), which justifies Richardson-Romberg extrapolation. Paid: https://doi.org/10.1080/07362999008809220 [DOI from memory, unverified]. Test: 2·V(Δt/2) - V(Δt) bias is O(Δt²).
- Broadie, M., Glasserman, P. & Kou, S. (1997). "A continuity correction for discrete barrier options." *Mathematical Finance* 7(4):325-349. Discrete barrier ≈ continuous barrier shifted by H·exp(±β σ √Δt), β = -ζ(1/2)/√(2π) ≈ 0.5826. Paid: https://doi.org/10.1111/1467-9965.00035 [DOI from memory, unverified]. Test: discretely monitored barrier MC/PDE vs corrected continuous closed form, error o(√Δt).
- Broadie, M., Glasserman, P. & Kou, S.G. (1999). "Connecting discrete and continuous path-dependent options." *Finance and Stochastics* 3(1):55-82. Same correction for lookbacks and others; tables of discrete lookback prices. QuantLib's lookbackoptions.cpp takes data from it ("Broadie, Glasserman & Kou, 1999, pg.70-74") [verified file content]. Paid: https://doi.org/10.1007/s007800050052 [DOI from memory, unverified].
- Beaglehole, D.R., Dybvig, P.H. & Zhou, G. (1997). "Going to extremes: correcting simulation bias in exotic option valuation." *Financial Analysts Journal* 53(1):62-68. Brownian-bridge correction for barrier MC; reference values used in QuantLib barrieroption.cpp `testBeagleholeValues` (e.g. down-and-out put, H=45, K=50, S=50, q=-0.05, r=0.10, T=1, σ=0.5 → 5.477) [verified file content]. Paid: https://doi.org/10.2469/faj.v53.n1.2057 [DOI from memory, unverified].

### Inferences
- For the PDE P1 work on this branch (lcp.hpp, time_stepping changes), the directly applicable oracles are Giles-Carter (order of value/delta/gamma under Rannacher) and Pooley-Vetzal-Forsyth (payoff smoothing), checked by a log-log slope test rather than a tolerance.

### Gaps
- Joshi 2010 DOI, Pooley-Vetzal-Forsyth free URL, and exact table numbers in Broadie-Detemple not verified.

---

## Q4. Greeks identities

### Takeaway
Greeks have model-free or model-class identities usable as tests independent of the bump size: the BS PDE
θ + (r-q)SΔ + ½σ²S²Γ = rV (holds for any BS-priced product, path-dependent included), vega = σ τ S² Γ,
Euler homogeneity S Δ_S + K ∂V/∂K = V for scale-invariant models, and likelihood-ratio / Malliavin weights
(Broadie-Glasserman 1996, Fournié et al. 1999) as an independent estimator against which AAD and finite
differences are compared.

### Cited Findings
- Black-Scholes PDE identity and vega-gamma relation: for European claims under BS, Vega = σ T S² Γ (equivalently S τ σ · S Γ) and Θ = rV - (r-q)SΔ - ½σ²S²Γ. Derivation: Merton 1973 (above) and any textbook; collected with all greek formulas in Haug (2007), ch. 2 (book, paid: McGraw-Hill, ISBN 978-0-07-138997-6 [ISBN from memory, unverified]). Test: compute θ, Δ, Γ from the engine (AAD or bumps) and check the PDE residual ≈ 0 for vanillas, barriers, Asians under BS; vega - σTS²Γ = 0 for European payoffs only.
- Reiss, O. & Wystup, U. (2001). "Efficient computation of option price sensitivities using homogeneity and other tricks." *Journal of Derivatives* 9(2):41-53. Systematic list of homogeneity-based greek relations (Euler: V = SΔ + K·∂V/∂K; Γ from dual gamma ∂²V/∂K²; space-time relations) for BS and for path-dependent products. Paid: https://doi.org/10.3905/jod.2001.319172 [DOI from memory, unverified]. Test: SΔ + K ∂_K V = V in BS/Heston/JD; S²Γ = K² ∂²_K V.
- Broadie, M. & Glasserman, P. (1996). "Estimating security price derivatives using simulation." *Management Science* 42(2):269-285. Pathwise and likelihood-ratio Monte Carlo greek estimators, with unbiasedness conditions. Paid: https://doi.org/10.1287/mnsc.42.2.269 [DOI from memory, unverified]. Test: pathwise MC delta = AAD delta to MC error; LR estimator for digitals where pathwise fails.
- Fournié, E., Lasry, J.-M., Lebuchoux, J., Lions, P.-L. & Touzi, N. (1999). "Applications of Malliavin calculus to Monte Carlo methods in finance." *Finance and Stochastics* 3(4):391-412. Malliavin integration-by-parts weights for delta, gamma, vega independent of payoff smoothness (BS weights e.g. Δ = e^{-rT} E[f(S_T) W_T/(S_0 σ T)]). Paid: https://doi.org/10.1007/s007800050068 [DOI from memory, unverified]. Test: digital and barrier delta via Malliavin weight vs AAD with smoothing vs analytic.
- Giles, M. & Glasserman, P. (2006). "Smoking adjoints: fast Monte Carlo Greeks." *Risk*, January 2006, pp. 88-92. Adjoint pathwise greeks equal forward pathwise greeks exactly (same estimator, different cost). Magazine; author copy on Giles's Oxford pages (URL not verified this session). Test: AAD delta = pathwise forward-mode delta to machine precision on the same paths.
- Symmetry relations: Carr-Lee / Carr-Ellis-Gupta PCS (Q1) imply greek symmetries (e.g. delta of call at K vs dual-delta of put at F²/K) — derivable, not tabulated.

### Inferences
- Because the repo has CPU-tape AAD as oracle (CLAUDE.md), the BS-PDE residual and Euler-homogeneity tests give a second, model-based oracle that catches errors common to the tape and the bumps (e.g. wrong carry in θ).

### Gaps
- No open-access copy verified for Reiss-Wystup or Giles-Glasserman in this session.

---

## Q5. Benchmark-value collections usable as golden references

### Takeaway
QuantLib's test-suite is the best machine-readable source: each file carries parameter rows and values with
the page of the book/paper they come from (Haug 1998/2007, Clewlow-Strickland, Levy, Kim-Wee, Ju 1999,
Gao-Huang-Subrahmanyam 2000, Beaglehole et al., Broadie-Glasserman-Kou, Derman et al. 1999, Glasserman p.462,
Lewis's Heston reference). BENCHOP (2015) and BENCHOP-SLV (2018/19) give six + two problem families with
published reference values and MATLAB code.

### Cited Findings

**BENCHOP**
- von Sydow, L., Höök, L.J., Larsson, E., Lindström, E., Milovanović, S., Persson, J., Shcherbakov, V., Shpolyanskiy, Y., Sirén, S., Toivanen, J., Waldén, J., Wiktorsson, M., Levesley, J., Li, J., Oosterlee, C.W., Ruijter, M.J., Toropov, A. & Zhao, Y. (2015). "BENCHOP – The BENCHmarking project in Option Pricing." *International Journal of Computer Mathematics* 92(12):2361-2379. DOI 10.1080/00207160.2015.1072172 [verified this session]. Free: https://faculty.haas.berkeley.edu/walden/HaasWebpage/benchop.pdf and https://uu.diva-portal.org/smash/get/diva2:848689/FULLTEXT01.pdf and https://ir.cwi.nl/pub/23947/23947B.pdf [all verified this session]. Problem sheet with reference values (Appendix B "Reference values"): https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/original/benchop.pdf [verified, downloaded]; MATLAB codes per method: https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/original.html [verified]. (Author list beyond von Sydow/Höök/Larsson is from memory, unverified.)
  - Six problems [verified from extracted paper text]: P1 BSM one asset — (a) European call with Δ, Γ, ν (and more), (b) American put, (c) up-and-out barrier call — two parameter sets "standard" and "challenging", K=100, evaluation points S = 90, 100, 110 (set I) and 97, 98, 99 (set II); P2 BSM with one discrete proportional dividend (European and American call), dividend at t = 0.4 with yield 0.03, T = 0.5; P3 BSM with local volatility (one explicit function, one from a parametrised implied surface via Dupire, Appendix A); P4 Heston European call, S = 90,100,110, V_0 = 0.0225, Feller satisfied; P5 Merton jump-diffusion European call (PIDE); P6 two-asset BSM spread call, evaluation points (S1,S2) = (100,90), (100,100), (100,110), (90,100), (110,100). Target relative error 10^-4 (exponent partly lost in extraction).
  - Reference values were computed by closed form where available (BS formulas, Appendix 1 eq. A1-A6) and for the American put via the early-exercise-premium decomposition (Kim/Carr-Jarrow-Myneni style integral, cited as "Theorem 1.1" of a reference) [verified from extracted Appendix 1 text].
  - Parameters recalled but NOT verified (symbols lost in PDF extraction): standard set σ=0.15, r=0.03, T=1; challenging set σ=0.01, r=0.10, T=0.25; barrier B=1.25K; Heston κ=2, θ=0.0225, σ_v=0.25, ρ=-0.5, r=0.03, T=1; Merton σ=0.15, r=0.03, λ=0.4, γ=-0.5, δ=0.4. Check against the problem sheet before use.
- von Sydow, L., Milovanović, S., Larsson, E., In 't Hout, K., Wiktorsson, M., Oosterlee, C.W., Shcherbakov, V., Wyns, M., Leitao, Á., Jain, S., Haentjens, T. & Waldén, J. (2019). "BENCHOP–SLV: the BENCHmarking project in Option Pricing – Stochastic and Local Volatility problems." *International Journal of Computer Mathematics* 96(10):1910-1923 (online 2018). DOI 10.1080/00207160.2018.1544368 [verified this session; listed as open access by Taylor & Francis]. Free: https://ir.cwi.nl/pub/28249/28249.pdf [verified]. Problem sheet: https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/SLV/benchop_slv_0622.pdf (dated June 30, 2017) [verified, downloaded]; unit tests: https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/SLV.html [verified]. Problems: (1) SABR stochastic-local volatility (forward-form SABR with 0 ≤ β ≤ 1) and (2) a quadratic local stochastic volatility (QLSV) model with S = 75, 100, 125, European calls and double-no-touch options [verified from page + search snippet]. Methods: MC with control/antithetics, MLMC, SGBM, multi-step SABR MC, Fourier-Gauss-Laguerre, ADI, RBF-FD, RBF-PUM; Fourier best where available, ADI best among PDE methods [verified]. (Co-author list beyond von Sydow/Larsson is from memory, unverified.) Test: SLV MC / Heston-ADI (WP 33 P3-P4) against these reference values.

**QuantLib test-suite** (https://github.com/lballabio/QuantLib/tree/master/test-suite, [verified this session, file contents read via the GitHub API])
- `europeanoption.cpp` — Haug 1998 *Option Pricing Formulas* pp. 2-8, 24, 27 (e.g. call K=65, S=60, q=0, r=0.08, T=0.25, σ=0.30 → 2.1334; call K=40, S=42, q=0.08, r=0.04, T=0.75, σ=0.35 → 5.0975), greeks by bump-vs-analytic, tree/PDE/MC engine cross-checks, Leisen-Reimer and Joshi4 trees.
- `americanoption.cpp` — Barone-Adesi-Whaley and Bjerksund-Stensland values from Haug 1998 pp. 24, 27 and VBA code; Ju (1999) "An approximate formula for pricing American options," *Journal of Derivatives* (Winter 1999), Exhibit 3 (e.g. put K=45, S=40, r=0.0488, T=0.5833, σ=0.4 → 7.367) and Exhibit 6 (long-dated calls with dividends, e.g. call K=100, S=80, q=0.07, r=0.03, T=3, σ=0.2 → 2.605; S=90 → 5.182).
- `barrieroption.cpp` — Haug 1998 p. 72 table (e.g. down-and-out call H=95, rebate 3, K=90, S=100, q=0.04, r=0.08, T=0.5, σ=0.25 → 9.0246; K=100 → 6.7924); Beaglehole-Dybvig-Zhou 1997; Gao, Huang & Subrahmanyam (2000), "The valuation of American barrier options using the decomposition technique," *Journal of Economic Dynamics and Control* 24:1783-1827, Tables 1-2 (American up-and-out put, K=45, H=50, r=4.88%, Ritchken lattice ≥10,000 steps).
- `doublebarrieroption.cpp` — Haug 2007 2nd ed. p. 156 ff.; Ikeda-Kunitomo engine.
- `digitaloption.cpp` / `binaryoption.cpp` — Haug 1998 pp. 88, 90, 95 (cash/asset-or-nothing, one-touch cases 1-12; two rows flagged "Haug value is wrong here, Haug VBA code is right": put K=100, S=105, r=0.10, T=0.5, σ=0.20 → 64.8426 and call K=100, S=95 → 77.7017) and Haug 2007 p. 180 (binary barrier cases 15-28).
- `lookbackoptions.cpp` — Haug 1998 pp. 61-64; Broadie-Glasserman-Kou 1999 pp. 70-74; Haug 2nd ed. pp. 146, 148 (partial-time lookbacks).
- `asianoptions.cpp` — Haug pp. 96-97 and 99-100; Haug Table 4-28 p. 201; Clewlow & Strickland (1998) *Implementing Derivatives Models* pp. 118-123; Levy (1997) "Asian Option"; Kim, Kim, Kim & Wee (2016) "A recursive method for discretely monitored geometric Asian option prices," *Bull. Korean Math. Soc.* 53:733-749, Tables 1-3; Kim & Wee (2014) "Pricing of geometric Asian options under Heston's stochastic volatility model," *Quantitative Finance* 14(10):1795-1809, Table 1 (Feller) and Table 4 (non-Feller); Ballestra, Pacelli & Zirilli (2007), *Journal of Banking & Finance*, sec. 4 (Heston arithmetic Asians); Zeng & Kwok (2013) Table 4 cited as higher-accuracy values.
- `jumpdiffusion.cpp` — Merton 76 calls vs Haug (S=100, r=0.08, T=0.5... rows with λ-related jump fraction 0.25/0.5/0.75); note: the QuantLib values (e.g. 23.61, 15.42, 9.03) differ from Haug's printed values (23.28, 15.20, 8.89) and the file comments that Haug assumes zero mean jump — treat Haug's Merton table with caution.
- `hestonmodel.cpp` — Alan Lewis reference price 16.070154917028834278... (Wilmott forum thread 90957; S, K and parameters in the test) for high-precision Heston; Wilmott forum "Heston or VG price check"; σ_v → 0 limit test of all Heston engines.
- `varianceswaps.cpp` — Demeterfi, Derman, Kamal & Zou (1999) "A guide to volatility and variance swaps" (Goldman Sachs QS note / *Journal of Derivatives* 6(4):9-32), with maturity corrected 0.25 → 0.246575.
- `margrabeoption.cpp` (Margrabe/exchange, Haug data), `basketoption.cpp` (Haug 1998 pp. 58-60, two-asset max/min (Stulz), plus a PyFENG 0.2.6 reference and "Table 2/Table 3" rows), `quantooption.cpp` (Haug pp. 105-106), `cliquetoption.cpp` (Haug p. 37 → 4.4064), `forwardoption.cpp` (Haug p. 37; flat-Heston = BS), `compoundoption.cpp` (Haug 2007), `chooseroption.cpp`, `twoassetbarrieroption.cpp` (Haug 1998), `partialtimebarrieroption.cpp`, `everestoption.cpp`, `himalayaoption.cpp` (MC), `dividendoption.cpp` (Hull 5th ed. p. 253), `mclongstaffschwartzengine.cpp` (American max-call on two assets, K=100, r=5%, q=10%, σ=20%, T=3; reference values "Glasserman 2004 Springer, p. 462").
- Caveat: the local copy fetched is QuantLib `master`; comments reflect the current upstream state.

**Books (golden tables; book-only)**
- Haug, E.G. (2007). *The Complete Guide to Option Pricing Formulas*, 2nd ed. McGraw-Hill. Closed forms with worked numerical examples and tables for ~all equity/FX/commodity exotics (barriers ch. 4, Asians, lookbacks, binaries, multi-asset, jump-diffusion). Paid book: https://www.mhprofessional.com (ISBN 978-0-07-138997-6 [from memory, unverified]). Test source: page-referenced values as reproduced in QuantLib above. Known errata: see QuantLib's "Haug value is wrong" rows.
- Zhang, P.G. (1998). *Exotic Options: A Guide to Second Generation Options*, 2nd ed. World Scientific. Closed forms and numerical tables for exotic options. Paid book: https://doi.org/10.1142/3800 [DOI from memory, unverified].
- Kwok, Y.-K. (2008). *Mathematical Models of Financial Derivatives*, 2nd ed. Springer. Closed forms (barrier, lookback, Asian, American perpetual), PDE derivations. Paid: https://doi.org/10.1007/978-3-540-68688-0 [DOI from memory, unverified].
- Fusai, G. & Roncoroni, A. (2008). *Implementing Models in Quantitative Finance: Methods and Cases*. Springer Finance. Worked numerical tables (PDE, MC, discrete barriers, Asians via Fourier). Paid: https://doi.org/10.1007/978-3-540-49959-6 [DOI from memory, unverified].
- Glasserman, P. (2003). *Monte Carlo Methods in Financial Engineering*. Springer (Applications of Mathematics 53). Worked examples, American max-option values p. 462 (used by QuantLib). Paid: https://doi.org/10.1007/978-0-387-21617-1 [DOI from memory, unverified].
- Clewlow, L. & Strickland, C. (1998). *Implementing Derivatives Models*. Wiley. Tables pp. 118-123 used by QuantLib for Asian MC. Paid book (Wiley), ISBN not verified.

**Implied-vol round trip**
- Jäckel, P. (2015). "Let's be rational." *Wilmott* 2015(75):40-53. Implied volatility from Black prices to machine precision in two Householder iterations; reference implementation in C with test harness. Free author copy and code: http://www.jaeckel.org/LetsBeRational.pdf (author's site; URL from memory, unverified); paid: https://doi.org/10.1002/wilm.10395 [DOI from memory, unverified]. Test: σ → price → σ round trip relative error ~1e-15 over |ln(F/K)| up to large, σ√T from 1e-8 to large; QuantLib `blackformula.cpp` also cites Gatheral, Matić, Radoičić & Stefanica for implied-vol tests [verified file content].

### Inferences
- Practical ingestion route: parse the QuantLib test-suite tables (parameter row + value + tolerance + page citation) into golden JSON fixtures; each row already names its printed source, which satisfies the "cited golden value" requirement. BENCHOP adds non-BS models (Heston, Merton, LV, spread) and BENCHOP-SLV adds SABR-SLV and QLSV double-no-touch, the only public benchmark found for SLV exotics.

### Gaps
- BENCHOP reference values (Appendix B of the problem sheet) are embedded as a rendered results table that the local text extraction could not read; numbers must be copied by hand from https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/original/benchop.pdf.
- BENCHOP-SLV reference values and exact parameters not extracted.
- Zhang (1998) and Kwok (2008) table numbers not verified; Fusai-Roncoroni tables not inspected.
- QuantLib `spreadoption.cpp` and `perpetualamericanoption.cpp` do not exist under those names on master.
