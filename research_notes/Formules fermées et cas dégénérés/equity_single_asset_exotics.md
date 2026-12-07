# Closed-form, semi-analytic and benchmark references: single-asset equity exotics under Black-Scholes

Scope: single-asset equity products under Black-Scholes, with constant or time-dependent r, q and sigma. For each reference: citation, what it gives, link, and the test it enables. Free links come first; when no free copy was found, the paid DOI or publisher link is given instead.

How these notes were checked:
- Every DOI below was checked against the Crossref API (api.crossref.org) on 2026-12-05. The Crossref record agreed on authors, title, journal, volume and pages unless a line says otherwise.
- References marked "DOI: none / unverified" are magazine articles (Risk) or books. I found no Crossref record for them, and no DOI was invented.
- Benchmark values marked "(QL)" were read directly from the current QuantLib test suite (github.com/lballabio/QuantLib, `test-suite/*.cpp`, master, fetched 2026-12-05), together with the page or table of the source that QuantLib cites. Values were copied digit for digit.
- Already in the knowledge base, so not re-proposed: Andersen-Lake-Offengenden, "High Performance American Option Pricing" (listed under topic numerical-american); Longstaff-Schwartz 2001; Hull 11e exotics; Haug-type examples (partly).

## European vanilla, time-dependent parameters, discrete dividends, forwards and futures

### Takeaway
The vanilla closed forms are fully citable: BS 1973, Merton 1973 (continuous yield and deterministic time-dependent parameters) and Black 1976. Under time-dependent parameters the identity is to replace r, q and sigma² by their averages over [0,T]. For discrete cash dividends there is no exact closed form under the "piecewise lognormal" (spot-drop) model. The usable golden references are the escrowed-dividend adjustments (Haug-Haug-Lewis 2003, Bos-Vandermark 2002), Vellekoop-Nieuwenhuis 2006 for benchmark values, and Healy 2021 (arXiv, free), which shows that the problem is exactly a vanilla basket option.

### Cited findings
- **Black & Scholes (1973)**, "The Pricing of Options and Corporate Liabilities", *Journal of Political Economy* 81(3), 637-654. Gives the closed-form European call and put. Paid: https://doi.org/10.1086/260062 — [Crossref-verified DOI](https://doi.org/10.1086/260062)
- **Merton (1973)**, "Theory of Rational Option Pricing", *Bell Journal of Economics and Management Science* 4(1), 141-183. Gives the continuous dividend yield, the stochastic or time-dependent interest rate generalisation, the down-and-out call (first barrier formula) and the perpetual American put. Paid: https://doi.org/10.2307/3003143. A free copy is reported on DSpace@MIT as a working paper, but I did not verify the URL. — [DOI](https://doi.org/10.2307/3003143)
- **Black (1976)**, "The pricing of commodity contracts", *Journal of Financial Economics* 3(1-2), 167-179. Gives the option on a forward or future (Black-76). Paid: https://doi.org/10.1016/0304-405X(76)90024-6 — [DOI](https://doi.org/10.1016/0304-405x(76)90024-6)
- Golden European values (QL, `europeanoption.cpp`, citing Haug 1998 pp. 2-8), with (type, K, S, q, r, T, sigma) → price at tolerance 1e-4:
  - (Call, 65, 60, 0, 0.08, 0.25, 0.30) → 2.1334
  - (Put, 95, 100, 0.05, 0.10, 0.5, 0.20) → 2.4648
  - (Put, 19, 19, 0.10, 0.10, 0.75, 0.28) → 1.7011
  - (Call, 19, 19, 0.10, 0.10, 0.75, 0.28) → 1.7011 (a put-call parity check at the money-forward)
  - (Call, 1.60, 1.56, 0.08, 0.06, 0.5, 0.12) → 0.0291
  - (Put, 70, 75, 0.05, 0.10, 0.5, 0.35) → 4.0870
  - Haug p.24, European column: (Call, 100, 90, 0.10, 0.10, 0.10, 0.15) → 0.0205; (Call, 100, 100, …, 0.15) → 1.8734; (Call, 100, 110, …, 0.15) → 9.9413; (Call, 100, 90, …, 0.25) → 0.3150; (Call, 100, 100, …, 0.25) → 3.1217

  — [QuantLib europeanoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/europeanoption.cpp)
- Dividend European known value (QL, `dividendoption.cpp`, citing Hull, *Options, Futures and Other Derivatives* 5th ed., p. 253, Exercise 12.8): expected 3.67 at tolerance 1e-2. QuantLib also tests the escrowed-dividend model, a cash-dividend European engine against FD, a zero-strike call with cash dividends (whose value must equal S minus the PV of the dividends: an exact identity), and start and end limits. — [QuantLib dividendoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/dividendoption.cpp)
- **Haug, Haug & Lewis (2003)**, "Back to basics: a new approach to the discrete dividend problem", *Wilmott Magazine* 2003(5), 37-47. Gives the exact integral for a single cash dividend in the spot-drop model, the escrowed and forward adjustment approximations with their biases, and numerical tables. Paid: https://doi.org/10.1002/wilm.42820030514. The search found no free copy; a 2003 working paper at math.ku.dk is cited elsewhere (unverified). Reprinted in Haug, *Derivatives: Models on Models* (Wiley 2007), ch. 3. — [DOI](https://doi.org/10.1002/wilm.42820030514); [search result on the book reprint](https://www.safaribooksonline.com/library/view/derivatives-models-on/9780470013229/18_c03.html)
- **Bos & Vandermark (2002)**, "Finessing fixed dividends", *Risk* 15(9), 157-158 (the issue and page numbers are from memory, unverified). Gives a volatility and spot adjustment that splits each dividend into near and far parts. DOI: none / unverified; publisher: risk.net (paid). Also **Bos, Gairat & Shepeleva (2003)**, "Dealing with discrete dividends", *Risk* 16(1), 109-112 (unverified), and **Frishling (2002)**, "A discrete question", *Risk* 15(1). — [risk.net "A discrete question"](https://www.risk.net/node/1530290)
- **Vellekoop & Nieuwenhuis (2006)**, "Efficient Pricing of Derivatives on Assets with Discrete Dividends", *Applied Mathematical Finance* 13(3), 265-284. Gives a lattice algorithm with benchmark tables for European and American options with cash dividends; often used as golden values. Paid: https://doi.org/10.1080/13504860600563077 — [DOI](https://doi.org/10.1080/13504860600563077)
- **Healy (2021)**, "The Pricing of Vanilla Options with Cash Dividends as a Classic Vanilla Basket Option Problem", arXiv:2106.12971. Shows that the piecewise-lognormal cash-dividend European option is exactly a BS basket option, so any basket approximation applies. The Curran-based approximation matches second- and third-order dividend approximations for a single dividend and is the most accurate with many dividends. Free: https://arxiv.org/abs/2106.12971 — [arXiv](https://arxiv.org/abs/2106.12971)
- Le Floc'h (2024), "Stochastic Expansion for the Pricing of Asian and Basket Options", arXiv:2402.17684. Applies to cash dividends through Healy's reduction and compares against published cash-dividend approximations. Free. — [arXiv](https://arxiv.org/pdf/2402.17684)

### Inferences
- Time-dependent BS identity test: with piecewise-constant r(t), q(t), sigma(t), the analytic, PDE and MC prices must equal BS with r̄ = (1/T)∫r, q̄ = (1/T)∫q and σ̄² = (1/T)∫σ². This follows from Merton 1973 and is exact to machine precision for the analytic engine.
- Forward or future with continuous yield: F = S·exp((r−q)T). With discrete cash dividends: F = (S − Σ D_i·P(0,t_i))/P(0,T). Both are exact identities (no-arbitrage), and the call-put parity C − P = P(0,T)(F − K) gives the test.
- The cash-dividend golden values should come from a high-resolution PDE in the spot-drop model, cross-checked against Healy's basket reduction, because the escrowed model is a different model, not an approximation of the same one.

### Gaps
- I did not verify the exact table numbers in Haug-Haug-Lewis 2003 or Vellekoop-Nieuwenhuis 2006 (paywalled).
- I did not verify a free DSpace URL for Merton 1973.

## American vanilla

### Takeaway
The analytic approximations (BAW 1987, BS 1993/2002, Ju-Zhong 1999) each have published or Haug-reproduced values in QuantLib, so they are golden for the approximation engines, not for the true price. True-price golden values come from the Kim / Carr-Jarrow-Myneni integral equation solved by the Andersen-Lake-Offengenden spectral method (already in the kbase; QuantLib reproduces its high-precision example) and from the Broadie-Detemple 1996 and Ju 1998 tables.

### Cited findings
- **Barone-Adesi & Whaley (1987)**, "Efficient Analytic Approximation of American Option Values", *Journal of Finance* 42(2), 301-320. Paid: https://doi.org/10.2307/2328254. Golden values (QL, `americanoption.cpp`, from Haug 1998 p.24, reproduced to the 2nd digit by Haug's VBA), with (K=100, q=0.10, r=0.10) and (S, T, sigma) → call:
  - T=0.10: (90, 0.15) → 0.0206; (100, 0.15) → 1.8771; (110, 0.15) → 10.0089; (90, 0.25) → 0.3159; (100, 0.25) → 3.1280; (110, 0.25) → 10.3919; (90, 0.35) → 0.9495; (100, 0.35) → 4.3777; (110, 0.35) → 11.1679
  - T=0.50: (90, 0.15) → 0.8208; (100, 0.15) → 4.0842; (110, 0.15) → 10.8087; (90, 0.25) → 2.7437; (100, 0.25) → 6.8015; (110, 0.25) → 13.0170; (90, 0.35) → 5.0063

  — [QuantLib americanoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/americanoption.cpp)
- **Bjerksund & Stensland (1993)**, "Closed-form approximation of American options", *Scandinavian Journal of Management* 9 (Suppl.), S87-S99. Paid: https://doi.org/10.1016/0956-5221(93)90009-H. **Bjerksund & Stensland (2002)**, "Closed form valuation of American options", NHH Discussion Paper 2002:9: a two-period flat boundary that is also a lower bound. Free: http://hdl.handle.net/11250/163705. Golden values (QL), with (type, K, S, q, r, T, sigma):
  - Haug 1998 p.27: (Call, 40, 42, 0.08, 0.04, 0.75, 0.35) → 5.2704
  - Haug VBA: (Put, 40, 36, 0, 0.06, 1, 0.20) → 4.4531
  - Degenerate low vol: (Call, 100, 100, 0.05, 0.05, 1, 0.0021) → 0.08032314; and an ITM call at sigma=1e-4 → intrinsic 10.0
  - Very large vol: (Put, 100, 110, 0.05, 0.05, 1, sigma=10) → 99.20350 (QdFp high precision; CRR with 4001 steps gives 99.20338)

  — [NHH repository](https://openaccess.nhh.no/nhh-xmlui/handle/11250/163705); [DOI 1993](https://doi.org/10.1016/0956-5221(93)90009-h); [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/americanoption.cpp)
- **Ju & Zhong (1999)**, "An Approximate Formula for Pricing American Options", *Journal of Derivatives* 7(2), 31-40. Paid: https://doi.org/10.3905/jod.1999.319140. Golden values (QL, at tolerance 1e-3), with (K, S, q, r, T, sigma):
  - Exhibit 3, short-dated puts: (35, 40, 0, 0.0488, 0.0833, 0.2) → 0.006; (35, 40, 0, 0.0488, 0.3333, 0.2) → 0.201; (35, 40, 0, 0.0488, 0.5833, 0.2) → 0.433; (40, 40, 0, 0.0488, 0.0833, 0.2) → 0.851; (45, 40, 0, 0.0488, 0.5833, 0.4) → 7.367
  - Exhibit 6, long-dated calls with q=0.07, r=0.03, T=3, sigma=0.2, K=100: S=80 → 2.605; 90 → 5.182; 100 → 9.065; 110 → 14.430; 120 → 21.398

  These are Ju-Zhong's own approximation values. The 0.0488 puts are the Geske-Johnson / Broadie-Detemple set. — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/americanoption.cpp)
- **Kim (1990)**, "The Analytic Valuation of American Options", *Review of Financial Studies* 3(4), 547-572. Gives the early-exercise premium integral equation. Paid: https://doi.org/10.1093/rfs/3.4.547 — [DOI](https://doi.org/10.1093/rfs/3.4.547)
- **Carr, Jarrow & Myneni (1992)**, "Alternative Characterizations of American Put Options", *Mathematical Finance* 2(2), 87-106. Paid: https://doi.org/10.1111/j.1467-9965.1992.tb00040.x — [DOI](https://doi.org/10.1111/j.1467-9965.1992.tb00040.x)
- **Andersen, Lake & Offengenden**, "High Performance American Option Pricing", SSRN 2547027 (free: https://papers.ssrn.com/sol3/papers.cfm?abstract_id=2547027). **Already in the kbase.** QuantLib reproduces its high-precision example: Put, S=K=100, q=0.05, sigma=0.25, T=1 year (Act/365). For r=0.05 the converged value is 0.10695270 (the (l,m,n)=(65,8,32) FP-A result is 0.1069527028247546 at tolerance 1e-11). For r=0.075 it is 0.36711112 (0.3671112309062572). Follow-up: **Andersen & Lake (2021)**, "Fast American Option Pricing: The Double-Boundary Case", *Wilmott* 2021(116), 30-41 (negative rates, two exercise boundaries); paid: https://doi.org/10.1002/wilm.10969. — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/americanoption.cpp); [DOI](https://doi.org/10.1002/wilm.10969)
- **Broadie & Detemple (1996)**, "American Option Valuation: New Bounds, Approximations, and a Comparison of Existing Methods", *Review of Financial Studies* 9(4), 1211-1250. Gives the standard comparison tables (binomial with 10,000+ steps as "true" values) over a grid of calls and puts with dividends, and RMS errors for BAW and the other methods. Paid: https://doi.org/10.1093/rfs/9.4.1211 — [DOI](https://doi.org/10.1093/rfs/9.4.1211)
- **Ju (1998)**, "Pricing an American Option by Approximating Its Early Exercise Boundary as a Multipiece Exponential Function", *Review of Financial Studies* 11(3), 627-646 (the Crossref title contains a typo, "Pricing by American Option…"). Gives benchmark tables reusing the Broadie-Detemple grid. Paid: https://doi.org/10.1093/rfs/11.3.627 — [DOI](https://doi.org/10.1093/rfs/11.3.627)
- **Carr (1998)**, "Randomization and the American Put", *Review of Financial Studies* 11(3), 597-626. Gives Canadization with Richardson extrapolation and tables. Paid: https://doi.org/10.1093/rfs/11.3.597; free working paper on SSRN at https://doi.org/10.2139/ssrn.715 (1996 version). — [DOI](https://doi.org/10.1093/rfs/11.3.597)
- **Perpetual American**: Merton 1973 (above) gives the perpetual put P = (K/(1−β))·((β−1)/β · S/K)^β… with β the negative root of ½σ²β(β−1) + (r−q)β − r = 0. McKean (1965), "Appendix: A free boundary problem for the heat equation arising from a problem in mathematical economics", *Industrial Management Review* 6(2), 32-39, is the companion to Samuelson's paper. DOI: none found (the Crossref search returned an unrelated paper); the MIT Sloan Management Review archive is paid and unverified.

### Inferences
- Tests to derive:
  - The American call with q=0 must equal the European call (exact).
  - The American price must be at least max(European, intrinsic).
  - At large T the price must converge to the perpetual closed form (Merton 1973).
  - Under r↔q, S↔K, the American put-call symmetry C(S,K,r,q) = P(K,S,q,r) holds (McDonald-Schroder 1998; citation not verified here).
  - PDE and tree convergence go to the ALO 1e-8 value.

### Gaps
- I did not transcribe the full Broadie-Detemple 1996 table (paywalled).
- McDonald-Schroder put-call symmetry: citation not verified.

## Barriers (single, double, partial, discrete monitoring)

### Takeaway
Single-barrier closed forms (Merton 1973; Rubinstein-Reiner 1991, with Haug's tables reproduced in QuantLib), double barriers (Ikeda-Kunitomo series, Geman-Yor and Pelsser Laplace transforms) and partial-time barriers (Heynen-Kat) all have golden values. For discrete monitoring, the BGK 1997 shift is a test of the approximation, and Fusai-Abrahams-Sgarra 2006 and Fusai-Recchioni 2007 give exact reference values.

### Cited findings
- **Rubinstein & Reiner (1991)**, "Breaking down the barriers", *Risk* 4(8), 28-35 (the pages are commonly cited; not verified). Gives the 8 standard knock-in and knock-out formulas with rebates. DOI: none; Risk archive, paid. Golden values (QL `barrieroption.cpp`, Haug 1998 p.72), with S=100, q=0.04, r=0.08, T=0.5, sigma=0.25, rebate 3:
  - DownOut call, H=95: K=90 → 9.0246; K=100 → 6.7924; K=110 → 4.8759
  - DownOut, H=100 = S: → 3.0000 (rebate only; a degenerate case)
  - UpOut call, H=105: K=90 → 2.6789; K=100 → 2.3580; K=110 → 2.3453
  - The full table (in options and puts) is in the file.

  — [QuantLib barrieroption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/barrieroption.cpp)
- Other barrier golden sets in QuantLib:
  - El Babsiri & Noel (1998), "Simulating Path-Dependent Options: A New Approach", *Journal of Derivatives* 6(2): DownIn values such as sigma=0.10, S=100, H=90 → 0.07187.
  - Beaglehole, Dybvig & Zhou (1997), *Financial Analysts Journal* 53(1): DownOut → 5.477.
  - **Gao, Huang & Subrahmanyam (2000)**, "The valuation of American barrier options using the decomposition technique", *Journal of Economic Dynamics and Control* 24(11-12), 1783-1827, Tables 1-2 (American up-and-out put, K=45, H=50, r=4.88%; Ritchken lattice with 10,000+ steps); paid: https://doi.org/10.1016/S0165-1889(99)00093-7.
  - **Dai & Kwok (2004)**, "Knock-in American options", *Journal of Futures Markets* 24(2), 179-192 (down-and-in calls, K=100, r=10%, q=9%, sigma=30%, T=1; 10,000-step binomial); paid: https://doi.org/10.1002/fut.10101.

  — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/barrieroption.cpp)
- **Kunitomo & Ikeda (1992)**, "Pricing Options with Curved Boundaries", *Mathematical Finance* 2(4), 275-298. Gives the double-barrier series with exponential curved barriers. Paid: https://doi.org/10.1111/j.1467-9965.1992.tb00033.x. Golden values (QL `doublebarrieroption.cpp`, Haug 2007 p.156ff), with KnockOut call, K=100, S=100, q=0, r=0.1:
  - L=50, U=150: T=0.25 → sigma 0.15: 4.3515, 0.25: 6.1644, 0.35: 7.0373; T=0.5 → 6.9853, 7.9336, 6.5088
  - L=60, U=140, T=0.25: 4.3505 (sigma 0.15), 5.8500 (sigma 0.25)

  — [DOI](https://doi.org/10.1111/j.1467-9965.1992.tb00033.x); [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/doublebarrieroption.cpp)
- **Geman & Yor (1996)**, "Pricing and Hedging Double-Barrier Options: A Probabilistic Approach", *Mathematical Finance* 6(4), 365-378. Gives the Laplace transform in maturity. Paid: https://doi.org/10.1111/j.1467-9965.1996.tb00122.x — [DOI](https://doi.org/10.1111/j.1467-9965.1996.tb00122.x)
- **Pelsser (2000)**, "Pricing double barrier options using Laplace transforms", *Finance and Stochastics* 4(1), 95-104. Gives an analytic inversion, including double-barrier binaries. Paid: https://doi.org/10.1007/s007800050005 — [DOI](https://doi.org/10.1007/s007800050005)
- **Heynen & Kat (1994)**, "Partial barrier options", *Journal of Financial Engineering* 3(3/4), 253-274 (citation from memory; no Crossref record found, so it is unverified and has no DOI). Gives partial-time (window) start and end barriers. QuantLib `partialtimebarrieroption.cpp` tests the analytic engine (call, H=100, r=0.1, sigma=0.25, T=1), in-out parity and put-call symmetry. Related, verified: Heynen & Kat (1995), "Lookback options with discrete and partial monitoring of the underlying price", *Applied Mathematical Finance* 2(4), 273-284; paid: https://doi.org/10.1080/13504869500000014. — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/partialtimebarrieroption.cpp)
- **Broadie, Glasserman & Kou (1997)**, "A Continuity Correction for Discrete Barrier Options", *Mathematical Finance* 7(4), 325-349. Shifts the barrier H → H·exp(±β σ √Δt) with β = −ζ(1/2)/√(2π) ≈ 0.5826, with an error of o(1/√m). Free full text (third-party mirror): https://typeset.io/pdf/a-continuity-correction-for-discrete-barrier-options-2pxvxd95sj.pdf; paid: https://doi.org/10.1111/1467-9965.00035. Howison & Steinberg (2005) confirm the correction by matched asymptotics; free: https://people.maths.ox.ac.uk/howison/papers/discbarrier.pdf. — [search result](https://typeset.io/pdf/a-continuity-correction-for-discrete-barrier-options-2pxvxd95sj.pdf); [DOI](https://doi.org/10.1111/1467-9965.00035)
- **Fusai, Abrahams & Sgarra (2006)**, "An exact analytical solution for discrete barrier options", *Finance and Stochastics* 10(1), 1-26. Uses a Wiener-Hopf reduction to give exact discrete single-barrier prices and Greeks, and compares against the literature. Paid: https://doi.org/10.1007/s00780-005-0170-y (the Manchester eprint, https://eprints.maths.manchester.ac.uk/683/, is restricted). Follow-up: Green, Fusai & Abrahams (2010), *Mathematical Finance*; free: https://openaccess.city.ac.uk/id/eprint/5994/. — [Manchester eprint record](https://eprints.maths.manchester.ac.uk/683/); [DOI](https://doi.org/10.1007/s00780-005-0170-y)
- **Fusai & Recchioni (2007)**, "Analysis of quadrature methods for pricing discrete barrier options", *Journal of Economic Dynamics and Control* 31(3), 826-860. Gives high-precision discrete single and double barrier tables. Paid: https://doi.org/10.1016/j.jedc.2006.03.002 — [DOI](https://doi.org/10.1016/j.jedc.2006.03.002)
- Petrella & Kou (2004), "Numerical pricing of discrete barrier and lookback options via Laplace transforms", *Journal of Computational Finance* 8(1), 1-37. Gives discrete barrier and lookback benchmarks. Paid: https://doi.org/10.21314/JCF.2004.114 — [DOI](https://doi.org/10.21314/jcf.2004.114)

### Inferences
- Exact identities to derive:
  - In + out = vanilla (with rebate handling).
  - H→0 for a down-out gives the vanilla.
  - S at the barrier gives the rebate (as in the 3.0000 rows above).
  - Double barrier with L→0 and U→∞ reduces to single-barrier or vanilla.
  - Discrete monitoring with m→∞ converges to continuous at rate 1/√m, and to second order after the BGK shift; the BGK error vs the FAS exact value must shrink.

### Gaps
- I did not extract the BGK 1997 table numbers or values (the typeset.io mirror was not fetched).
- I did not extract the FAS 2006 table values (paywalled).

## Digitals, gap, one-touch, binary barriers

### Takeaway
All 28 Reiner-Rubinstein binary-barrier cases have Haug values in QuantLib, at both 1998 and 2007 page references. Haug's printed values for two cases are wrong (QuantLib uses the VBA values).

### Cited findings
- **Rubinstein & Reiner (1991)**, "Unscrambling the binary code", *Risk* 4(9), 75-83 (unverified pages). Gives the 28 binary barrier types. DOI: none; Risk, paid.
- QuantLib `digitaloption.cpp` (Haug 1998):
  - Cash-or-nothing, p.88: (Put, K=80, S=100, q=0.06, r=0.06, T=0.75, sigma=0.35) → 2.6710.
  - p.90 (asset-or-nothing) and p.95 cases 1-12 (one-touch and binary barrier) are also covered.
  - Note in the file: "Haug value is wrong here, Haug VBA code is right" for (Put, 100, 105, 0, 0.10, 0.5, 0.20) → 64.8426 and (Call, 100, 95, …) → 77.7017.

  — [QuantLib digitaloption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/digitaloption.cpp)
- QuantLib `binaryoption.cpp`: cash-or-nothing barrier (Haug 2007 p.180, cases 13, 14, 17, 18, 21, 22, 25, 26) and asset-or-nothing barrier (cases 15, 16, 19, 20, 23, 24, 27, 28). `doublebinaryoption.cpp`: Haug 2007 p.181 (double-barrier cash-or-nothing, the Hui 1996 type). — [binaryoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/binaryoption.cpp); [doublebinaryoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/doublebinaryoption.cpp)

### Inferences
- Identities:
  - Asset-or-nothing minus K × cash-or-nothing = vanilla call.
  - Cash call + cash put = DF.
  - One-touch + no-touch = DF·cash (no-touch paid at expiry).
  - The digital is the limit of a call spread as ε→0 (a PDE and MC convergence test).
  - The gap option reduces to the vanilla when the trigger equals the strike.

### Gaps
- Gap option: original citation (Rubinstein 1991 "Exotic options"?) not verified; Haug 2007 has it.

## Lookbacks

### Takeaway
The continuous floating (Goldman-Sosin-Gatto 1979) and fixed (Conze-Viswanathan 1991) lookbacks have closed forms. BGK 1999 gives the discrete shift and a set of values that QuantLib uses.

### Cited findings
- **Goldman, Sosin & Gatto (1979)**, "Path Dependent Options: 'Buy at the Low, Sell at the High'", *Journal of Finance* 34(5), 1111-1127. Paid: https://doi.org/10.2307/2327238 — [DOI](https://doi.org/10.2307/2327238)
- **Conze & Viswanathan (1991)**, "Path Dependent Options: The Case of Lookback Options", *Journal of Finance* 46(5), 1893-1907. Paid: https://doi.org/10.2307/2328577 — [DOI](https://doi.org/10.2307/2328577)
- **Broadie, Glasserman & Kou (1999)**, "Connecting discrete and continuous path-dependent options", *Finance and Stochastics* 3(1), 55-82. Gives the discrete lookback correction (shift of the max by β σ √Δt). Paid: https://doi.org/10.1007/s007800050052.
- Golden values (QL `lookbackoptions.cpp`, citing BGK 1999 pp. 70-74), floating strike, with (type, minmax, S, q, r, T, sigma) at tolerance 1e-4:
  - (Call, 100, 100, 0, 0.05, 1, 0.3) → 23.7884
  - (Call, 100, 100, 0, 0.05, 0.2, 0.3) → 10.7190
  - (Call, 100, 110, 0, 0.05, 0.2, 0.3) → 14.4597
  - (Put, 100, 100, 0, 0.10, 0.5, 0.3) → 15.3526
  - (Put, 110, 100, 0, 0.10, 0.5, 0.3) → 16.8468
  - (Put, 120, 100, 0, 0.10, 0.5, 0.3) → 21.0645
  - Haug 1998 pp. 61-62: (Call, min 100, S=120, q=0.06, r=0.10, T=0.5, sigma=0.3) → 25.3533

  Fixed strike (Haug 1998 pp. 63-64), with S=max=100, q=0, r=0.10, T=0.5:
  - K=95: sigma 0.1/0.2/0.3 → 13.2687 / 18.9263 / 24.9857
  - K=100 → 8.5126 / 14.1702 / 20.2296
  - K=105 → 4.3908 / 9.8905 / 15.8512

  QuantLib also tests the r=q limit (where the formula is 0/0) and partial lookbacks. — [QuantLib lookbackoptions.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/lookbackoptions.cpp); [DOI](https://doi.org/10.1007/s007800050052)

### Inferences
- MC with m monitoring dates must converge to continuous at rate O(1/√m). Applying the BGK shift to the continuous formula must match fine-grid MC to O(1/m).
- The r=q case must be handled as a limit (as QuantLib does).

### Gaps
- I did not verify whether the BGK 1999 values are the discrete or the continuous column (QuantLib uses them as continuous analytic values).

## Asians

### Takeaway
The geometric Asian has an exact form (Kemna-Vorst). For the continuous arithmetic Asian, the seven Fu-Madan-Wang / Linetsky cases are the universal golden set; QuantLib checks them to 6 digits. The discrete arithmetic approximations (TW, Levy, Curran, Ju) have Haug and Levy values in QuantLib, and the discrete geometric has Kim et al. 2016 tables.

### Cited findings
- **Kemna & Vorst (1990)**, "A pricing method for options based on average asset values", *Journal of Banking & Finance* 14(1), 113-129. Paid: https://doi.org/10.1016/0378-4266(90)90039-5. QL continuous geometric (Haug pp. 96-97): S=80, K=85, q=−0.03, r=0.05, sigma=0.2 → 4.6922. The T=90 days (Act/360) and put type follow Haug's example and are not re-verified line by line. Discrete geometric (Kim, Kim, Kim & Wee 2016, Tables 1-3, below). — [DOI](https://doi.org/10.1016/0378-4266(90)90039-5)
- **Turnbull & Wakeman (1991)**, "A Quick Algorithm for Pricing European Average Options", *Journal of Financial and Quantitative Analysis* 26(3), 377-389. Paid: https://doi.org/10.2307/2331213. QL (Haug Table 4-28, p.201), discrete arithmetic with S=100, b=0, r=0.05, first fixing 1/52, T=0.5, 26 fixings, flat vol 0.2: call K=80 → 19.5152, put K=80 → 0.0090, call K=90 → 10.1437, put K=90 → 0.3906, call K=100 → 3.2700. The table also has upward and downward vol term-structure variants. — [QuantLib asianoptions.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/asianoptions.cpp)
- **Levy (1992)**, "Pricing European average rate currency options", *Journal of International Money and Finance* 11(5), 474-491. Paid: https://doi.org/10.1016/0261-5606(92)90013-N. QL Levy engine (Haug pp. 99-100), with (S, A_running, K, q, r, sigma, T days, elapsed days):
  - (Call, 6.80, 6.80, 6.90, 0.09, 0.07, 0.14, 180, 0) → 0.0944; the put → 0.2237
  - (Call, 100, 100, 95, 0.05, 0.1, 0.15, 270, 0/90/180) → 7.0544 / 5.6731 / 5.0806
  - K=100, sigma=0.15 → 3.7845 / 1.9964 / 0.6722
  - K=105, sigma=0.35 → 5.4071 / 2.1359 / 0.1552

  The MC discrete arithmetic data come from Levy (1997), "Asian options", in Clewlow & Strickland (eds.), *Exotic Options: The State of the Art*. — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/asianoptions.cpp)
- **Curran (1994)**, "Valuing Asian and Portfolio Options by Conditioning on the Geometric Mean Price", *Management Science* 40(12), 1705-1711. Paid: https://doi.org/10.1287/mnsc.40.12.1705 — [DOI](https://doi.org/10.1287/mnsc.40.12.1705)
- **Rogers & Shi (1995)**, "The value of an Asian option", *Journal of Applied Probability* 32(4), 1077-1088. Gives a 1D PDE and a lower bound with tight error. Paid: https://doi.org/10.2307/3215221 — [DOI](https://doi.org/10.2307/3215221)
- **Thompson (2002)**, "Fast narrow bounds on the value of Asian options", working paper, Judge Institute, Cambridge (no Crossref record; unverified, no link found). Gives upper and lower bounds that tighten Rogers-Shi.
- **Geman & Yor (1993)**, "Bessel Processes, Asian Options, and Perpetuities", *Mathematical Finance* 3(4), 349-375. Gives the Laplace transform of the continuous arithmetic Asian. Paid: https://doi.org/10.1111/j.1467-9965.1993.tb00092.x — [DOI](https://doi.org/10.1111/j.1467-9965.1993.tb00092.x)
- **Fu, Madan & Wang (1998/99)**, "Pricing continuous Asian options: a comparison of Monte Carlo and Laplace transform inversion methods", *Journal of Computational Finance* 2(2), 49-74 (Crossref year 1998). Source of the 7 test parameterisations. Paid: https://doi.org/10.21314/JCF.1998.024 — [DOI](https://doi.org/10.21314/jcf.1998.024)
- **Linetsky (2004)**, "Spectral Expansions for Asian (Average Price) Options", *Operations Research* 52(6), 856-867. Gives a Whittaker-function series with 10+ digit benchmark values (the series is slow at low vol). Paid: https://doi.org/10.1287/opre.1040.0113.
  - Linetsky values as printed by Willems (Table 1, arXiv:1802.01307), with K=2, q=0, (r, sigma, T, S0):
    1. (0.02, 0.10, 1, 2.0) → 0.05599
    2. (0.18, 0.30, 1, 2.0) → 0.2184
    3. (0.0125, 0.25, 2, 2.0) → 0.1723
    4. (0.05, 0.50, 1, 1.9) → 0.1932
    5. (0.05, 0.50, 1, 2.0) → 0.2464
    6. (0.05, 0.50, 1, 2.1) → 0.3062
    7. (0.05, 0.50, 2, 2.0) → 0.3501
  - QuantLib (`asianoptions.cpp`, testVecerEngine) checks the same cases to 6 digits: 0.055986, 0.218388, 0.172269, 0.193174, 0.246416, 0.306220, 0.350095.
  - The 10-digit values (e.g. 0.2464156905) are from my memory of Linetsky's table and are NOT verified.

  — [ar5iv Willems](https://ar5iv.labs.arxiv.org/html/1802.01307); [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/asianoptions.cpp); [EconPapers record](https://econpapers.repec.org/RePEc:inm:oropre:v:52:y:2004:i:6:p:856-867)
- **Willems (2019)**, "Asian Option Pricing with Orthogonal Polynomials", *Quantitative Finance* (the arXiv page says forthcoming). Free: https://arxiv.org/abs/1802.01307. — [ar5iv](https://ar5iv.labs.arxiv.org/html/1802.01307)
- **Vecer (2001)**, "A new PDE approach for pricing arithmetic average Asian options", *Journal of Computational Finance* 4(4), 105-113. Gives a 1D PDE for both fixed and floating strike and discrete or continuous averaging (a natural fit for the 1D PDE engine). Paid: https://doi.org/10.21314/JCF.2001.064. Vecer (2002), "Unified pricing of Asian options", *Risk* 15(6) (unverified; no DOI). — [DOI](https://doi.org/10.21314/jcf.2001.064)
- **Zhang (2001)**, "A semi-analytical method for pricing and hedging continuously sampled arithmetic average rate options", *Journal of Computational Finance* 5(1), 59-79. Gives high-precision tables including low vol. Paid: https://doi.org/10.21314/JCF.2001.060 — [DOI](https://doi.org/10.21314/jcf.2001.060)
- **Ju (2002)**, "Pricing Asian and basket options via Taylor expansion", *Journal of Computational Finance* 5(3), 79-103. Paid: https://doi.org/10.21314/JCF.2002.088 — [DOI](https://doi.org/10.21314/jcf.2002.088)
- **Dewynne & Shaw (2008)**, "Differential equations and asymptotic solutions for arithmetic Asian options: 'Black-Scholes formulae' for Asian rate calls", *European Journal of Applied Mathematics* 19(4), 353-391. Paid: https://doi.org/10.1017/S095679250800750X — [DOI](https://doi.org/10.1017/s095679250800750x)
- **Lord (2006)**, "Partially Exact and Bounded Approximations for Arithmetic Asian Options", *Journal of Computational Finance* 10(2) (journal details from memory, unverified). Free SSRN: https://doi.org/10.2139/ssrn.678041. **Černý & Kyriakou (2011)**, "An improved convolution algorithm for discretely sampled Asian options", *Quantitative Finance* (unverified volume). Free SSRN: https://doi.org/10.2139/ssrn.1323252. Gives high-precision discrete arithmetic benchmarks. — [SSRN Lord](https://doi.org/10.2139/ssrn.678041); [SSRN Černý-Kyriakou](https://doi.org/10.2139/ssrn.1323252)
- **Kim, Kim, Kim & Wee (2016)**, "A recursive method for discretely monitored geometric Asian option prices", *Bulletin of the Korean Mathematical Society* 53(3), 733-749. Paid or open (KMS journals are usually open access, unverified): https://doi.org/10.4134/BKMS.b150283. QuantLib uses Tables 1-3 for the Heston discrete geometric case; at K=90/100/110 and days 30…1095 the prices are 10.2732 … 7.3315. These are **Heston** values, out of scope for BS but useful for the Heston engine. QuantLib also cites Albrecher-Mayer-Schoutens 2008 and Zeng-Kwok 2013 Table 4 for Heston arithmetic Asians: K=60…140 → 42.5990, 29.3698, 18.2360, 10.0565, 4.9609. — [QuantLib](https://github.com/lballabio/QuantLib/blob/master/test-suite/asianoptions.cpp); [DOI](https://doi.org/10.4134/bkms.b150283)

### Inferences
- Identities:
  - The geometric average price is at most the arithmetic one (a Jensen bound), and the arithmetic price is at least Rogers-Shi or Curran's lower bound.
  - With one fixing at T the Asian equals the European.
  - As sigma→0 the price is the discounted intrinsic value of the deterministic average.
  - The discrete Asian converges to the continuous one as N→∞ at O(1/N).
  - The geometric Asian is a geometric control variate for MC (Kemna-Vorst).
  - Fixed/floating symmetry (Henderson-Wojakowski 2002; not verified here).

### Gaps
- 10-digit Linetsky values: not verified (paywalled).
- Henderson-Wojakowski symmetry citation: not verified.
- Thompson 2002: no link found.

## Forward-start, cliquet, compound, chooser, power, autocallable/Phoenix

### Takeaway
The forward-start (Rubinstein 1991), simple chooser (Rubinstein 1991) and compound (Geske 1979) options all have Haug values in QuantLib. Autocallables have no true closed form under BS beyond a sum of multi-variate normal digitals. Deng-Mallett-McCann 2011 is the citable reference and provides no golden table that I verified.

### Cited findings
- Forward start: Rubinstein (1991), "Pay now, choose later", *Risk* 4(2) (unverified; no DOI). QL `cliquetoption.cpp`: S=60, q=0.04, r=0.08, sigma=0.30, reset at 90 days, maturity 360 days (Act/360), call with moneyness 1.1 → 4.4064 (Haug p.37), tolerance 1e-4. — [QuantLib cliquetoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/cliquetoption.cpp)
- Simple chooser: Rubinstein (1991), "Options for the undecided", *Risk* 4(4) (unverified; no DOI). QL: S=50, K=50, q=0, r=0.08, sigma=0.25, choose at 90 days, expiry at 180 days (Act/360) → 6.1071, tolerance 3e-5 (Haug pp. 39-40). — [QuantLib chooseroption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/chooseroption.cpp)
- **Geske (1979)**, "The valuation of compound options", *Journal of Financial Economics* 7(1), 63-81. Paid: https://doi.org/10.1016/0304-405X(79)90022-9. QL (Haug 2007), put-on-call with mother K=50, daughter K=520, S=500, q=0.03, r=0.08, T1=0.25, T2=0.5, sigma=0.35 → 21.1965, tolerance 1e-3. The call-on-call, call-on-put and put-on-put values with the same parameters (17.5945 / 18.7128 / 15.2601) come from sitmo.com, not from a paper. — [QuantLib compoundoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/compoundoption.cpp); [DOI](https://doi.org/10.1016/0304-405x(79)90022-9)
- **Deng, Mallett & McCann (2011)**, "Modeling autocallable structured products", *Journal of Derivatives & Hedge Funds* 17(4), 326-340. Covers BS valuation by decomposition and MC, and model risk. Paid: https://doi.org/10.1057/jdhf.2011.25; reprinted in the Palgrave book *Derivatives and Hedge Funds* (2016), https://doi.org/10.1057/9781137554178_16. — [DOI](https://doi.org/10.1057/jdhf.2011.25)
- Power options: Heynen & Kat (1996), "Pricing and hedging power options", *Financial Engineering and the Japanese Markets* 3, 253-261 (unverified; no DOI found). Closed form under BS: S^n is lognormal with modified drift and vol n·σ (the Haug 2007 chapter on power options).

### Inferences
- Tests:
  - A forward start reset at t=0 is the vanilla.
  - The forward-start price is linear in S (exact homogeneity).
  - The chooser equals call(K,T) + put(K·e^{−(r−q)(T−t)}, t) adjusted for q (Rubinstein decomposition, an exact identity).
  - Compound parity: call-on-call − put-on-call = C_BS(T2) − K1·DF(T1). With the sitmo values: 17.5945 − 21.1965 should equal C_BS(K=520) − 50·e^{−0.08·0.25}. This is a check of the sitmo numbers themselves, worth running.
  - An autocallable with a single observation date reduces to a digital plus a down-and-in put.
  - A Phoenix whose coupon barrier is at 0 is a strip of cash flows: closed-form limits.

### Gaps
- I found no verified published golden table for autocallables or Phoenix under BS.
- The Rubinstein 1991 Risk citations (issue and pages) and Heynen-Kat 1996 are not verified.

## Reference books (paid, for consolidated formulas)
- Haug, E.G. (2007), *The Complete Guide to Option Pricing Formulas*, 2nd ed., McGraw-Hill. This is the source of most QuantLib golden values (the 1998 1st-ed. pages are cited above alongside 2007 pages). ISBN 978-0-07-138997-6 is from memory, unverified; publisher page: https://www.mhprofessional.com (search the title). There is no DOI (the Crossref hit was a Wilmott review, https://doi.org/10.1002/wilm.42820030106).
- Zhang, P.G. (1998), *Exotic Options: A Guide to Second Generation Options*, 2nd ed., World Scientific (ISBN not verified).
- Kwok, Y.K. (2008), *Mathematical Models of Financial Derivatives*, 2nd ed., Springer (the DOI 10.1007/978-3-540-68688-0 is from memory, unverified).
- Clewlow & Strickland (eds.) (1997), *Exotic Options: The State of the Art*, Thomson (contains Levy "Asian options"; ISBN unverified).
- Leisen & Reimer (1996), "Binomial models for option valuation — examining and improving convergence", *Applied Mathematical Finance* 3(4), 319-346, https://doi.org/10.1080/13504869600000015. Gives the tree convergence order, for tree-engine tests.
