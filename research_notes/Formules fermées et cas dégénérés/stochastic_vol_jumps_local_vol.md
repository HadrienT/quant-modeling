# Closed forms, benchmarks and degenerate identities: stochastic vol, jumps, local vol, SLV

Conventions used in these notes:
- **Link status.** "free" = open copy found in this session; "paid" = DOI / publisher / ISBN page. "verified" means the URL or DOI came back from a search or fetch in this session. "UNVERIFIED" means it is cited from memory and must be checked before ingestion. No DOI below is invented: each one is either marked verified or flagged UNVERIFIED.
- **Already in kbase, so not proposed again** (checked against `kbase_docs.txt`): Andersen 2008 QE; Broadie-Kaya; Choi-Kwok 2023; Fang-Oosterlee *robust* and *stable* COS variants; Elices 2008 ("Models with time-dependent parameters using transform methods: application to Heston's model"); Guterding-Boenkost ("Heston with piecewise constant parameters, window barriers"); Janek et al. "FX Smile in the Heston Model"; Choi-Wu "equivalent CEV volatility of SABR"; Guyon-Henry-Labordère particle method; "Pricing of vanilla and first generation exotic options in the LSV framework: survey and new results"; Bayer-Friz-Gatheral; hybrid scheme (Bennedsen-Lunde-Pakkanen); "Turbocharging MC for rBergomi"; "Markovian approximation of rBergomi"; "Hierarchical adaptive sparse grids and QMC for rBergomi"; Gatheral-Jacquier SVI and SSVI; In 't Hout-Foulon ADI.
- **The original COS paper is NOT in kbase.** Only the two later robust/stable variants are. Fang-Oosterlee 2008 is proposed below.

## Heston: closed form, numerical pitfalls, time-dependent parameters, benchmark values and degenerate limits

### Takeaway
The Heston vanilla can be tested to 1e-12 relative accuracy against Alan Lewis' high-precision reference prices (reproduced verbatim in QuantLib's `hestonmodel.cpp`). Further fixed cases are Kahl-Jäckel's stress case (4.95212) and the Fang-Oosterlee COS values (5.785155435 at T=1, 22.318945791474590 at T=10). Three degenerate checks are available:
- ξ→0 gives Black-Scholes with the deterministic integrated variance.
- ρ=0 gives the Hull-White mixing formula.
- The second Heston probability P2 is the cash-or-nothing digital.

### Cited findings

**Primary formula papers**
- **Heston, S. L. (1993).** "A Closed-Form Solution for Options with Stochastic Volatility with Applications to Bond and Currency Options." *Review of Financial Studies* 6(2), 327–343.
  - Paid: https://doi.org/10.1093/rfs/6.2.327 (DOI from memory, UNVERIFIED in this session; widely cited).
  - It gives the call as S·P1 − K·e^{−rT}·P2, with P_j recovered by Fourier inversion of the characteristic functions.
  - Test: e^{−rT}·P2 is the price of a cash-or-nothing call, and S·P1 that of an asset-or-nothing call. Check these against a COS/Carr-Madan digital and against MC.
- **Albrecher, H., Mayer, P., Schoutens, W., Tistaert, J. (2007).** "The Little Heston Trap." *Wilmott Magazine* 2007(1), 83–92.
  - Free working version (2006): https://www.ma.imperial.ac.uk/~ajacquie/IC_Num_Methods/IC_Num_Methods_Docs/Literature/HestonTrap.pdf.
  - Author version: https://serval.unil.ch/fr/notice/serval:BIB_7042C88010EE — [search result](https://serval.unil.ch/fr/notice/serval:BIB_7042C88010EE).
  - It shows the second (rotated, e^{−dτ}) form of the characteristic function is continuous along the integration path, while Heston's original form has branch-cut discontinuities.
  - Test: long-maturity / high-ξ cases (e.g. the Kahl-Jäckel case below) priced with both forms. The "trap" form must match the reference.
- **Kahl, C., Jäckel, P. (2005).** "Not-so-complex logarithms in the Heston model." *Wilmott Magazine*, September 2005.
  - Free: Wilmott page https://wilmott.com/?p=1367 (verified as existing in search). A jaeckel.org PDF exists from memory (UNVERIFIED URL).
  - Gives the rotation-count fix for the complex log, plus Gauss-Lobatto integration of the Lewis-style integrand.
  - Test case, as used by QuantLib: S=100, K=200, T=10, v0=θ=0.16, κ=1, σ=2, ρ=−0.8, r=q=0 gives call = **4.95212**. QuantLib tolerances are 2e-5 for analytic/COS, 5e-2 for FD, 0.1 for QMC and 0.2 for MC — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp).
- **Lord, R., Kahl, C.** "Complex logarithms in Heston-like models."
  - SSRN working paper 2008, DOI 10.2139/ssrn.1105998 (verified), https://doi.org/10.2139/ssrn.1105998 — [EconBiz record](https://econbiz.de/Record/complex-logarithms-in-heston-like-models-lord-roger/10012725068).
  - Published in *Mathematical Finance* 20(4), 2010 (journal volume/issue from memory, UNVERIFIED).
  - It proves which formulation is continuous for which parameters, and that the rotation-count algorithm picks the correct branch.
  - Companion paper: Lord & Kahl, "Why the rotation count algorithm works," Tinbergen Institute TI 2006-065/2, free at https://core.ac.uk/download/19187526.pdf — [search result](https://core.ac.uk/download/19187526.pdf).
- **Lewis, A. L. (2000).** *Option Valuation under Stochastic Volatility* (book, Finance Press).
  - Paid/book-only. Publisher page: http://www.financepress.com (UNVERIFIED URL). Wolfram library entry: https://library.wolfram.com/infocenter/Books/3512/ (from search, verified as existing).
  - It is the "fundamental transform" approach: a single integral along Im(k)=1/2.
- **Lewis, A. L. (2001).** "A simple option formula for general jump-diffusion and other exponential Lévy processes." SSRN 282110 (id from memory, UNVERIFIED).
  - It gives C = S − √(SK)·e^{−(r+q)T/2}/π ∫₀^∞ Re[e^{iuk} φ(u−i/2)]/(u²+1/4) du, which is the formula behind the Lewis reference prices.
- **Carr, P., Madan, D. (1999).** "Option valuation using the fast Fourier transform." *Journal of Computational Finance* 2(4), 61–73.
  - Paid: https://doi.org/10.21314/JCF.1999.043 (UNVERIFIED DOI).
  - It gives the damped-call FFT. Test: the FFT grid price must equal the Lewis/COS price for the same parameters.
- **Mikhailov, S., Nögel, U. (2003).** "Heston's stochastic volatility model: implementation, calibration and some extensions." *Wilmott Magazine*, July 2003.
  - Free copy on a course page: https://www.maths.univ-evry.fr/pages_perso/crepey/Finance/051111_mikh%20heston.pdf — [search result](https://www.maths.univ-evry.fr/pages_perso/crepey/Finance/051111_mikh%20heston.pdf).
  - It covers piecewise-constant (time-dependent) Heston via a recursive Riccati ODE solution across intervals.
  - Test, as in QuantLib: piecewise model with all pieces equal must match constant Heston to 1e-7 / 1e-9, and its characteristic function to 100·ε — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp).
  - **Elices 2008 is already in kbase, so it is not re-proposed.**

**Fang-Oosterlee 2008 (original COS paper)**
- **Citation.** Fang, F., Oosterlee, C. W. (2008). "A Novel Pricing Method for European Options Based on Fourier-Cosine Series Expansions." *SIAM J. Sci. Comput.* 31(2), 826–848.
  - Free published version: https://ir.cwi.nl/pub/13283/13283D.pdf.
  - Free preprint: https://mpra.ub.uni-muenchen.de/7700/1/MPRA_paper_7700.pdf — [search result](https://ir.cwi.nl/pub/13283/13283D.pdf).
  - DOI 10.1137/080718061 is from memory, UNVERIFIED.
- **Values read from the MPRA 7700 preprint text in this session** — [MPRA 7700](https://mpra.ub.uni-muenchen.de/7700/1/MPRA_paper_7700.pdf):
  - **GBM, eq. (50).** S0=100, r=0.1, q=0, T=0.1, σ=0.25, K=80/100/120. References come from Carr-Madan with adaptive integration; the prices are not printed in the text extract, so use the BS formula.
  - **Cash-or-nothing call, eq. (51), Table 3.** S0=100, K=120, r=0.05, q=0, T=0.1, σ=0.2. Reference **0.27330649649…**. The error decays from 2.46e-2 at N=40 to 2.79e-11 at N=140.
  - **Heston, eq. (52).** S0=K=100, r=q=0, κ(λ)=1.5768, ξ(η)=0.5751, θ(ū)=0.0398, v0(u0)=0.0175, ρ=−0.5711. Call = **5.785155435…** (T=1) and **22.318945791474590** (T=10), from Carr-Madan with N=2^18. Tables 4–5 give convergence; Table 6 covers 21 strikes K=50..150 at T=1.
    - Note: the MPRA text reads 5.785155435. Some later papers quote 5.785155450 (from memory, UNVERIFIED). Use a tolerance of about 1e-7, or recompute with Lewis at high precision.
  - **VG, eq. (54), Table 7, K=90.** Reference **19.09935472…** (T=0.1) and **10.993703186…** (T=1).
  - CGMY: the reference values are themselves COS with N=2^19 (Tables 8–9), so they are not independent.
- **Crisóstomo, R. (2014/2015).** "An Analysis of the Heston Stochastic Volatility Model: Implementation and Calibration using Matlab." CNMV Working Paper No. 58; arXiv:1502.02963.
  - Free: https://arxiv.org/abs/1502.02963 — [search result](https://arxiv.org/abs/1502.02963).
  - It reviews Heston/Lewis/Carr-Madan/COS implementations. The table numbers and values were not extracted (see gaps).

**Lewis high-precision reference prices**

The values below were posted by Alan Lewis on the Wilmott forum ("Heston – Reference Prices," Dec 2015) and are reproduced in QuantLib `testAlanLewisReferencePrices` at 1e-12 relative tolerance — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp); thread: https://forum.wilmott.com/viewtopic.php?p=772439 (the thread exists; the digits were not seen in the thread itself in this session).
- Parameters: S=100, T=1, r=0.01, q=0.02, v0=0.04, κ=4, θ=0.25, ξ=1, ρ=−0.5.
- K=80: put 7.958878113256768285, call 26.774758743998854221.
- K=100: put 17.055270961270109413, call 16.070154917028834278.
- K=120: put 29.811026202682471843, call 9.024913483457835636.
- QuantLib also checks trapezoid-rule convergence (Andersen-Piterbarg control-variate integrand) against the K=100 call. Errors are about 8.92e-2, 1.31e-4, 1.34e-7, 1.23e-10 and 1.24e-13 for n=10..50.
- These values are a good property test of exponential convergence.

**Other QuantLib Heston regression values** (internal, not from papers) — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp):
- COS test values: 9.364410588426075 (call K=120), 0.01036797658132471 (call K=250), 5.319092971836708 (put K=80), 0.01032681906278383 (put K=10); tolerance 1e-10.
- ATM put across all integration schemes: 10.147041515497.
- Heston FD barriers: down-and-out call K=90, B=95, rebate 3 gives 9.0246; down-and-in gives 7.7627.
- Discrete-dividend call K=95: 12.946.

**Degenerate checks in QuantLib**
- `testAnalyticVsBlack`: ξ≈0 (1e-4), ρ=0, against Black with σ=√θ (v0=θ). Tolerance 2e-7 analytic, 1e-3 FD.
- `testBlackCalibration`: calibrating to a flat 10% surface returns ξ≈0 and v0≈θ≈0.01.
- Both in [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp).

**Calibration regression**
- QuantLib calibrates to A. Sepp's DAX data set (13 strikes × 8 maturities, spot 4468.17).
- The expected SSE is 177.2 for Heston and 74.4 for the time-dependent model (κ split at t=0.25).
- These are internal regression numbers — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp).

### Inferences
- **ξ→0 identity, exact.** With ξ=0 the variance is deterministic: v(t) = θ + (v0−θ)e^{−κt}, so ∫₀^T v dt = θT + (v0−θ)(1−e^{−κT})/κ.
  - The Heston price must equal BS with σ_eff² = that integral divided by T, for any ρ.
  - This is derived directly from the SDE (standard; stated here as an inference). QuantLib only tests the special case v0=θ.
  - Implement it as a ξ=1e-6 test with κ≠0 and v0≠θ, so the non-trivial term is exercised.
- **ρ=0 identity.** The Heston price equals E[BS(σ² = (1/T)∫v)] (Hull-White mixing). Conditional MC on the CIR integrated variance must agree with the Fourier price within MC error. See the next section.
- **Barriers.** No exact closed form for general Heston barriers was found. The FD regression values above are QuantLib-internal, so treat them as cross-engine checks, not as a cited golden source.

### Gaps
- Heston (1993) RFS DOI not confirmed by a tool in this session.
- Crisóstomo (2014) and Rouah (2013) table values not extracted.
- Lord-Kahl 2010 journal pages not verified.
- Alan Lewis' own blog page with the reference prices not retrieved. Wikipedia states that such a blog post exists — [search summary](https://wikipedia.com/wiki/Heston_model).
- No verified closed form for Heston barriers / one-touch (a Lipton 2001 eigenfunction approach for special cases exists from memory, UNVERIFIED).

## Hull-White 1987 and Romano-Touzi 1997: mixing and conditioning formulas

### Takeaway
- For ρ=0, any SV price is the BS price averaged over the realised integrated variance (Hull-White 1987).
- For ρ≠0, conditioning on the variance path gives a BS price with an adjusted spot and a reduced variance (Romano-Touzi 1997; Willard 1997).
- These give both an exact identity test and a variance-reduced conditional MC estimator for Heston, SLV and rBergomi.

### Cited findings
- **Hull, J., White, A. (1987).** "The Pricing of Options on Assets with Stochastic Volatilities." *Journal of Finance* 42(2), 281–300.
  - Paid: https://doi.org/10.1111/j.1540-6261.1987.tb02568.x (DOI from memory, UNVERIFIED).
  - Gives C = E[BS(V̄)] when vol is independent of the spot, plus a series expansion in the moments of V̄.
- **Romano, M., Touzi, N. (1997).** "Contingent Claims and Market Completeness in a Stochastic Volatility Model." *Mathematical Finance* 7(4), 399–412, DOI 10.1111/1467-9965.00038 (verified).
  - Paid: https://doi.org/10.1111/1467-9965.00038 — [EconPapers](https://econpapers.repec.org/RePEc:bla:mathfi:v:7:y:1997:i:4:p:399-412).
  - Extends Bajeux-Rochet to correlated SV. Conditional on the vol path, the price is BS with spot S0·exp(ρ∫σdW^v − ½ρ²∫σ²dt) and variance (1−ρ²)∫σ²dt. The exact equation number was not verified.
- **Willard, G. A. (1997).** "Calculating prices and sensitivities for path-independent derivative securities in multifactor models." *Journal of Derivatives* 5(1).
  - Citation from memory, UNVERIFIED; no link found in this session.
  - It is the standard reference for the conditional-MC (mixing) estimator with correlation.

### Inferences
- Test 1: Heston with ρ=0. Fourier price equals the conditional MC mean of BS(∫v) within 3 standard errors, at a much smaller standard error than plain MC.
- Test 2: ρ≠0. The Romano-Touzi conditional estimator must agree with the Fourier price within MC error.
- Test 3: the same estimator for rough Bergomi, where no Fourier price exists. It cross-checks the plain-MC engine.

### Gaps
- Exact equation numbers in Romano-Touzi not verified.
- Free copies of Hull-White 1987 and Romano-Touzi not found.

## Jumps: Merton 1976, Bates 1996, Kou 2002, Kou-Wang 2004, and the λ→0 limits

### Takeaway
- **Merton.** The series formula is exact. Haug's Merton table (reproduced in QuantLib with corrections) is a ready golden set at 1e-2.
- **Bates.** Bates is Heston times a jump characteristic function. QuantLib checks the BS and Merton limits.
- **Kou.** Kou 2002 gives a closed-form European price (Hh functions). Kou-Wang 2004 gives Laplace-transform barrier and lookback prices.

### Cited findings

**Merton 1976**
- **Merton, R. C. (1976).** "Option pricing when underlying stock returns are discontinuous." *Journal of Financial Economics* 3(1–2), 125–144.
  - Paid: https://doi.org/10.1016/0304-405X(76)90022-2 (DOI from memory, UNVERIFIED).
  - Gives C = Σ_n e^{−λ'T}(λ'T)^n/n! · BS(S, K, r_n, σ_n), with λ' = λ(1+k), σ_n² = σ² + nδ²/T and r_n = r − λk + n·ln(1+k)/T.
- **Haug, E. G. (1998).** *The Complete Guide to Option Pricing Formulas*, McGraw-Hill, p. 9 (Merton jump-diffusion table). Book-only.
- **The Haug grid as reproduced in QuantLib `testMerton76`** — [QuantLib jumpdiffusion.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/jumpdiffusion.cpp):
  - Setup: S=100, r=0.08, q=0, total vol v=0.25.
  - Jump vol = v·√(γ/λ), diffusion vol = v·√(1−γ), mean log-jump = −½·jumpvol².
  - Grid: γ ∈ {0.25, 0.5, 0.75}, λ ∈ {1, 5, 10}, T ∈ {0.1, 0.25, 0.5}, K ∈ {80..120}, tolerance 1e-2.
  - QuantLib notes that Haug truncated the series at 11 terms. Some printed Haug values differ: e.g. γ=0.25, λ=10, T=0.5, K=80 is 23.61 in QuantLib against 23.28 in Haug.
  - Example values (γ=0.25, λ=1, K=100): 3.42 (T=0.1), 5.88 (T=0.25), 8.95 (T=0.5).
  - **Use the QuantLib-corrected values, not the printed Haug ones.**
- **Greeks:** QuantLib checks analytic Merton greeks against central finite differences (delta, gamma, rho and vega at 1e-4) — [QuantLib jumpdiffusion.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/jumpdiffusion.cpp).

**Bates 1996**
- **Bates, D. S. (1996).** "Jumps and Stochastic Volatility: Exchange Rate Processes Implicit in Deutsche Mark Options." *Review of Financial Studies* 9(1), 69–107.
  - Paid: https://doi.org/10.1093/rfs/9.1.69 (DOI from memory, UNVERIFIED).
  - Gives the Heston characteristic function times the Merton jump characteristic function.
- **QuantLib `batesmodel.cpp` degenerate tests** — [QuantLib batesmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/batesmodel.cpp):
  - (a) Black limit: ξ=1e-4, λ=1e-4, ρ=0, S=32, K=30 put, T=0.5, r=0.1, q=0.04, v0=θ=0.05. Tolerance 2e-7.
  - (b) Merton limit: ξ=1e-4, v0=θ=0.0433, λ=2, μ_J=−0.2, δ_J=0.2, K=95 put, T=1/3/5 against the Merton-76 series. Relative tolerance 2e-8.
  - QuantLib has no exact λ=0 versus Heston test (λ=1e-4 is used).
  - Its parameter sets are labelled by source: 't Hout case 1, Ikonen-Toivanen, Kahl-Jäckel, "equity case".
  - It calibrates to Sepp's DAX data with expected SSE 36.6 (internal regression value).
- **Sepp, A.** "Pricing European-Style Options under Jump Diffusion Processes with Stochastic Volatility: Applications of Fourier Transform." Cited by QuantLib as the source of the DAX data (bibliographic details and URL not verified here).

**Kou 2002 and Kou-Wang 2004**
- **Kou, S. G. (2002).** "A Jump-Diffusion Model for Option Pricing." *Management Science* 48(8), 1086–1101, DOI 10.1287/mnsc.48.8.1086.166 (verified in search).
  - Paid: https://doi.org/10.1287/mnsc.48.8.1086.166 — [INFORMS](https://pubsonline.informs.org/doi/fpi/10.1287/mnsc.48.8.1086.166).
  - Gives the closed-form European call via the Hh functions (the Υ function).
- **Kou, S. G., Wang, H. (2004).** "Option Pricing Under a Double Exponential Jump Diffusion Model." *Management Science* 50(9), 1178–1192, DOI 10.1287/mnsc.1030.0163 (verified).
  - Paid: https://doi.org/10.1287/mnsc.1030.0163 — [EconPapers](https://econpapers.repec.org/RePEc:inm:ormnsc:v:50:y:2004:i:9:p:1178-1192).
  - Gives analytic (Laplace-transform) prices for barrier and lookback options and a Barone-Adesi-Whaley-type American approximation.
  - Related free paper: Kou-Wang, "First passage times of a jump diffusion process," https://www.dam.brown.edu/people/huiwang/research/kou_wang_jump.pdf.
  - Related free paper: Kou-Petrella-Wang, Kyoto Economic Review (path-dependent options via Laplace transforms), https://repository.kulib.kyoto-u.ac.jp/dspace/bitstream/2433/24837/1/74.1.pdf — [search result](https://econpapers.repec.org/RePEc:inm:ormnsc:v:50:y:2004:i:9:p:1178-1192).

### Inferences
- **λ→0 identities.** Bates becomes Heston, Merton becomes BS, and Kou becomes BS.
  - These should be exact at λ=0, with no 1e-4 trick, if the code handles λ=0 explicitly.
  - Test λ=0 exactly, and also λ=1e-8 for continuity.
- **Jump-size → 0 identity.** Merton with δ_J→0 and μ_J→0 is BS with the same total variance.
- **Haug parametrisation identity.** In Haug's parametrisation, the γ→0 limit is BS with σ=0.25.
- **Kou-Wang barrier tests.** Kou-Wang barrier prices against the FD/MC engine. The Kou-Wang table numbers could not be verified, so values must be read off the paper before use.

### Gaps
- Kou 2002 / Kou-Wang 2004 table numbers and values not extracted (no free full text verified).
- Merton 1976 and Bates 1996 DOIs from memory.
- Sepp paper URL not verified.

## SABR, CEV and Bachelier: asymptotic formulas, exact special cases and limits

### Takeaway
- Hagan et al. 2002 is an asymptotic expansion (not exact). Obłój 2008 corrects its β→1 behaviour, and Paulot 2009 gives the second order.
- Exact SABR prices exist only for: ρ=0 (Antonov-Spector 2012; Antonov-Konikov-Spector 2013), β=1 (lognormal), and β=0 (normal SABR).
- ν→0 gives CEV, whose price is a closed form in noncentral χ² (Schroder 1989).
- β=1, ν=0 gives BS. β=0, ν=0 gives Bachelier.

### Cited findings

**Asymptotic formulas**
- **Hagan, P., Kumar, D., Lesniewski, A., Woodward, D. (2002).** "Managing Smile Risk." *Wilmott Magazine*, September 2002, 84–108 (pages from memory, UNVERIFIED).
  - No free URL verified in this session. Many copies circulate; Imperial's SABR notes at https://www.ma.imperial.ac.uk/~ajacquie/IC_AMDP/IC_AMDP_Docs/Code/SABR.pdf are a derivative document — [search result](https://www.ma.imperial.ac.uk/~ajacquie/IC_AMDP/IC_AMDP_Docs/Code/SABR.pdf).
  - Gives the implied-vol expansion, eq. (2.17a) from memory (UNVERIFIED equation number).
- **Obłój, J. (2008).** "Fine-tune your smile: Correction to Hagan et al." *Wilmott Magazine* (May 2008, from memory); arXiv:0708.0998 (v3, 18 Mar 2008).
  - Free: https://arxiv.org/abs/0708.0998v2 — [arXiv](https://arxiv.org/abs/0708.0998v2).
  - It shows the Hagan formula is inconsistent as β→1 and gives wrong prices for small strikes at long maturities; it recommends the Berestycki-Busca-Florent leading term — [ar5iv](https://ar5iv.arxiv.org/html/0708.0998).
  - Test: as β→1 the formula must converge to the β=1 expression continuously.
- **Paulot, L. (2009).** "Asymptotic implied volatility at the second order with application to the SABR model." arXiv:0906.0658 (id from memory, UNVERIFIED).

**Exact special cases**
- **Antonov, A., Spector, M. (2012).** "Advanced Analytics for the SABR Model." SSRN working paper (id not verified).
  - Gives an exact ρ=0 formula as a 2D integral of elementary functions, and an exact normal-SABR (β=0) formula — [Numerix summary](https://www.blog.numerix.com/node/211).
  - Exact SABR pricing is known only for ρ=0, β=1 and β=0 — [search summary citing a review](https://arxiv.org/pdf/1809.04035).
- **Antonov, A., Konikov, M., Spector, M. (2013).** "SABR spreads its wings." *Risk*, August 2013.
  - Paid: https://www.risk.net/2284866.
  - Free reprint: https://www.numerix.com/sites/default/files/file/2026-05/Numerix_Risk_Research_SABR_Spreads_Its_Wings.pdf — [search result](https://www.risk.net/derivatives/interest-rate-derivatives/2284866/sabr-spreads-its-wings).
  - Gives the exact ρ=0 price (2D integral) and a zero-correlation mimicking model for ρ≠0.
  - Follow-up: Antonov-Konikov-Spector (2015), "The free boundary SABR: natural extension to negative rates," *Risk*, https://www.risk.net/2423287.
- **Choi, J., Liu, C., Seo, B. K.** "Hyperbolic normal stochastic volatility model." *J. Futures Markets* (2019); arXiv:1809.04035.
  - Free: https://arxiv.org/pdf/1809.04035 (verified as existing in search).
  - Gives a closed-form normal SV family (Johnson SU) that contains normal SABR as a special case. The exact relation to β=0 SABR should be read in the paper (UNVERIFIED detail).

**CEV and Bachelier**
- **CEV.**
  - Cox, J. C. (1975), "Notes on option pricing I: constant elasticity of variance diffusions," Stanford working paper. Later published as Cox (1996), "The constant elasticity of variance option pricing model," *J. Portfolio Management* 23(1); citation from memory, UNVERIFIED, no DOI given.
  - Schroder, M. (1989), "Computing the Constant Elasticity of Variance Option Pricing Formula," *Journal of Finance* 44(1), 211–219, https://doi.org/10.1111/j.1540-6261.1989.tb02414.x (DOI from memory, UNVERIFIED). It gives the call in noncentral χ² CDFs.
  - Test: SABR with ν=1e-8 must equal CEV(σ=α, β).
- **Schachermayer, W., Teichmann, J. (2008).** "How close are the option pricing formulas of Bachelier and Black-Merton-Scholes?" *Mathematical Finance* 18(1), 155–170; arXiv:0711.1272.
  - Free: https://arxiv.org/pdf/0711.1272 — [arXiv / IDEAS](https://ideas.repec.org/a/bla/mathfi/v18y2008i1p155-170.html).
  - Shows the ATM Bachelier and BS prices differ by O((σ√T)³).
  - Test: |C_BS^ATM − C_Bach^ATM(σ_N = σS)| ≤ C·(σ√T)³ S, with the order checked in log-log.
- **Choi et al.** "A Black-Scholes user's guide to the Bachelier model." arXiv:2104.08686.
  - Free: https://arxiv.org/pdf/2104.08686 (verified as existing in search; author list from memory: Choi, Kwak, Tee, Wang, UNVERIFIED).
  - Gives Bachelier price and greeks formulas and the normal-vol inversion.

### Inferences
- **Degenerate tests.**
  - β=1, ν→0: Hagan vol equals α, so the price is BS(α).
  - β=0, ν→0: the price is Bachelier(α).
  - ν→0 with general β: the price is CEV (Schroder).
  - ρ=0: the Antonov-Spector exact price against SABR MC (a golden check of the MC engine). The Hagan formula should be within its asymptotic error, small for short T.
- **No published high-precision SABR price table was found.** Numerical values for golden tests must be generated from the exact ρ=0 formula.

### Gaps
- QuantLib `sabr*.cpp` / CEV test files not fetched; their reference sources are unknown.
- Antonov-Spector 2012 SSRN id not verified.
- Hagan 2002 page numbers and free URL not verified.
- Paulot arXiv id and Schroder DOI from memory.

## Rough Bergomi: benchmarks and the H=1/2 limit

### Takeaway
- The core rBergomi papers (Bayer-Friz-Gatheral, hybrid scheme, Turbocharging, Markovian approximation, sparse-grid/QMC) are already in kbase, and they are the only benchmark sources found.
- No independent published high-precision rBergomi price table was found.
- At H=1/2 the Volterra kernel is constant: V_t = ξ0(t)·exp(ηW_t − ½η²t). This is a lognormal variance without mean reversion, the k→0 limit of the one-factor Bergomi (2005) model.

### Cited findings
- **kbase coverage.** The kbase list contains "Hybrid scheme for Brownian semistationary processes," "Turbocharging Monte Carlo pricing for the rough Bergomi model," "Markovian approximation of the rough Bergomi model for Monte Carlo option pricing," "Hierarchical adaptive sparse grids and quasi Monte Carlo for option pricing under the rough Bergomi model," and "Multilevel Monte Carlo simulation for VIX options in the rough Bergomi model" (local file `kbase_docs.txt`; no URL).
- **Bergomi, L. (2005).** "Smile Dynamics II." *Risk*, October 2005. Citation from memory, UNVERIFIED; an SSRN version exists from memory, id not verified. It is the forward-variance one/two-factor model whose H=1/2, k→0 limit is the above.

### Inferences
- **Test at H=1/2 with ρ=0.**
  - V_T has an explicit lognormal law, and the integrated variance can be simulated exactly on a fine grid.
  - The rBergomi engine at H=0.5 must match a direct lognormal-variance simulation, and the Hull-White mixing estimator.
  - E[V_t] = ξ0(t) for all H, which is an exact martingale test of the Wick exponential.
- **Golden values.** Use the reference prices reported in the kbase sparse-grid / Markovian-approximation papers. Those values are not reproduced here.

### Gaps
- No arXiv-verified independent rBergomi benchmark table.
- Gassiat's paper on the martingale property of rBergomi (arXiv id from memory, UNVERIFIED) was not checked.

## Local volatility: Dupire, Derman-Kani, Gyöngy, Lee, Roper, Gatheral

### Takeaway
- The Dupire formula and the Gyöngy mimicking theorem are the theory behind two key tests:
  - LV from a flat BS surface returns σ.
  - LV built from Heston prices reprices Heston vanillas.
- Lee's moment formula and Roper's conditions give arbitrage and wing tests on any input surface.

### Cited findings

**Founding papers and books**
- **Dupire, B. (1994).** "Pricing with a Smile." *Risk* 7(1), 18–20 (citation from memory, UNVERIFIED). Paid/magazine; no free copy verified.
- **Derman, E., Kani, I. (1994).** "Riding on a Smile." *Risk* 7(2). Also Goldman Sachs QS note "The volatility smile and its implied tree" (1994).
  - Citation from memory, UNVERIFIED. The GS note is reputedly hosted on emanuelderman.com (URL UNVERIFIED).
- **Gatheral, J. (2006).** *The Volatility Surface: A Practitioner's Guide.* Wiley.
  - ISBN 978-0-471-79251-2 (from memory, UNVERIFIED). Book-only.
  - Ch. 1–2: Dupire in implied-variance form, i.e. local variance as a function of w(k,T).
  - Ch. 2–4: the Heston local-variance approximation and the Heston implied-vol asymptotics (chapter attribution from memory, UNVERIFIED).

**Mimicking and arbitrage theory**
- **Gyöngy, I. (1986).** "Mimicking the one-dimensional marginal distributions of processes having an Itô differential." *Probability Theory and Related Fields* 71, 501–516.
  - Paid: https://doi.org/10.1007/BF00699039 (DOI from memory, UNVERIFIED).
  - The mimicking process has σ_loc²(t,S) = E[σ_t² | S_t = S]. This is the basis of the LV-vs-SV equal-vanilla test and of the SLV leverage function L² = σ_Dup² / E[v | S].
- **Lee, R. W. (2004).** "The Moment Formula for Implied Volatility at Extreme Strikes." *Mathematical Finance* 14(3), 469–480.
  - Paid DOI from memory: 10.1111/j.0960-1627.2004.00200.x (UNVERIFIED). A free author copy is believed to be on R. Lee's UChicago page (URL UNVERIFIED).
  - limsup σ²T/|k| = β ∈ [0,2], with β = 2 − 4(√(p²+p) − p) and p the supremum of finite moments.
  - Test: SVI/Heston wing slopes ≤ 2. For Heston, the critical moment (Andersen-Piterbarg 2007, "Moment explosions in stochastic volatility models," *Finance and Stochastics* 11; citation from memory, UNVERIFIED) predicts the slope.
- **Roper, M. (2010).** "Arbitrage free implied volatility surfaces." University of Sydney working paper.
  - Free PDF on the Sydney maths site (URL UNVERIFIED).
  - Gives necessary and sufficient conditions on total implied variance (calendar monotonicity, butterfly) for a surface to be free of static arbitrage.

### Inferences
- **Flat surface.** Dupire on a flat BS surface (σ, r, q constant) must return σ everywhere. With time-dependent σ(t), it must return σ(t), the forward vol.
- **Heston surface.** Dupire from a Heston call grid gives an LV whose PDE/MC prices reproduce the Heston vanillas (Gyöngy) within discretisation error.
  - Forward-start or barrier prices must differ from Heston (a model-risk signal, not a bug).
- **SVI input.** The SVI local variance has a closed form via Gatheral's formula in w(k), so Dupire can be checked analytically, not by finite differences.
  - The SVI papers are in kbase; the formula is in Gatheral 2006, ch. 1 (UNVERIFIED chapter).

### Gaps
- None of the LV references' free URLs verified in this session (search budget).
- QuantLib local-vol test sources not fetched.

## SLV: Lipton 2002, Ren-Madan-Qian 2007, van der Stoep-Grzelak-Oosterlee 2014

### Takeaway
- SLV identities: a leverage function L≡1 gives pure SV (Heston).
- With the Gyöngy leverage L² = σ_Dup²/E[v|S], the SLV model reprices the vanillas that defined σ_Dup.
- If the market surface is itself Heston-generated with the same Heston parameters, L≡1.

### Cited findings
- **Lipton, A. (2002).** "The vol smile problem." *Risk*, February 2002. Citation and pages from memory, UNVERIFIED. Paywalled magazine; no link verified.
- **Ren, Y., Madan, D., Qian, M. Q. (2007).** "Calibrating and pricing with embedded local volatility models." *Risk*, September 2007. Citation from memory, UNVERIFIED; no link verified. It gives the forward Kolmogorov PDE calibration of the leverage function.
- **van der Stoep, A. W., Grzelak, L. A., Oosterlee, C. W. (2014).** "The Heston Stochastic-Local Volatility Model: Efficient Monte Carlo Simulation." *IJTAF* 17(7), 1450045, DOI 10.1142/S0219024914500459 (verified).
  - Free: https://ir.cwi.nl/pub/22747 (and the thesis https://ir.cwi.nl/pub/28585/Thesis_A_vd_Stoep).
  - Paid: https://doi.org/10.1142/S0219024914500459 — [CWI](https://ir.cwi.nl/pub/22747), [IDEAS](https://ideas.repec.org/a/wsi/ijtafx/v17y2014i07ns0219024914500459.html).
  - It treats the local-vol term as a compensator for imperfect Heston calibration, estimated by MC conditional-expectation binning.
- **Already in kbase:** Guyon-Henry-Labordère "Not so particular about calibration"; the LSV survey; the "Calibration of SLV models: inverse problem," FV-ADI and optimal-transport SLV papers.

### Inferences
- **Test 1: L≡1.** The SLV engine must reproduce Heston prices (Fourier) for vanillas and exotics.
- **Test 2: calibrated reprice.** Calibrate to a Heston-generated surface and check:
  - the calibrated L stays within tolerance of 1;
  - vanillas reprice within MC error;
  - exotic prices equal Heston exotic prices.
  - The maintainer memory notes the library already tests the exotic case (#432 lot 5).
- **Test 3: degenerate vol-of-vol.** ξ→0 with v0=θ makes the SLV reduce to pure LV. Prices must match the Dupire PDE.

### Gaps
- Lipton 2002 and Ren-Madan-Qian 2007 have no verified link or pages.

## Benchmark collections and model-risk references

### Takeaway
- QuantLib's test suite is the most accessible collection of numerical golden values. Its sources are traced above: Lewis, Kahl-Jäckel, Haug, 't Hout-Foulon parameter sets, Sepp DAX data.
- Books (Rouah, Andersen-Piterbarg, Gatheral) carry further tables but are paid.
- Schoutens-Simons-Tistaert 2004 is the standard model-risk reference.

### Cited findings
- **Rouah, F. D. (2013).** *The Heston Model and Its Extensions in Matlab and C#.* Wiley.
  - ISBN 9781118548257 (from the O'Reilly URL, verified as existing): https://oreilly.com/library/view/the-heston-model/9781118548257/chapter2.html — [search result](https://oreilly.com/library/view/the-heston-model/9781118548257/chapter2.html).
  - Book-only. Specific tables not extracted.
- **Andersen, L., Piterbarg, V. (2010).** *Interest Rate Modeling*, Vol. 1, Atlantic Financial Press.
  - ISBN from memory, UNVERIFIED. Book-only.
  - QuantLib's Heston control-variate integrand tests cite Corrado-Su (1996) and Rubinstein (1998) parameter sets — [QuantLib hestonmodel.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/hestonmodel.cpp).
- **Schoutens, W., Simons, E., Tistaert, J. (2004).** "A Perfect Calibration! Now What?" *Wilmott Magazine*, March 2004.
  - Citation from memory, UNVERIFIED. A search in this session found no copy.
  - Content as known from memory (UNVERIFIED): Heston, Bates, and Lévy models (VG, NIG, CGMY, Meixner) with SV clocks are calibrated to Eurostoxx 50; the paper then shows dispersion in exotic prices (barriers, lookbacks, cliquets).

### Inferences
- Use the QuantLib values as golden tests only with their stated tolerances, and record whether each is paper-sourced (Lewis, Kahl-Jäckel, Haug) or QuantLib-internal regression (FD barrier, DAX SSE).

### Gaps
- Schoutens-Simons-Tistaert link not found.
- Rouah and Andersen-Piterbarg table contents not extracted.
- QuantLib `sabr`, `cev` and `localvolatility` tests not fetched.
