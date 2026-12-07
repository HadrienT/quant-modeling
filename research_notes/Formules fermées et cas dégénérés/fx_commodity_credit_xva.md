# Closed forms, benchmark tables and degenerate cases: FX, commodity, credit, xVA

Conventions used in these notes:
- **Links**: a free copy comes first when one exists, then the paid link (DOI resolver, publisher page or ISBN page). DOIs marked "(DOI verified)" were checked against the Crossref API on 2026-12-05. Anything not checked is marked **unverified**.
- **Equation and table numbers** are given only when I read them in the document. Otherwise the item says "eq. number not verified".
- **Already in kbase**: the knowledge-base list (`kbase_docs.txt`) holds none of the core references below. The near misses are "FX Smile in the Heston Model", "Pricing FX Options under Intermediate Currency", "CVA and vulnerable options in stochastic volatility models", "MVA: Initial Margin Valuation Adjustment by Replication and Regression", "XVA Analysis From the Balance Sheet", "A note on a PDE approach to option pricing under xVA", "A Finite Element Approach to ... Leland's Model" and "Two-factor capital structure models for equity and credit". None of these is proposed again. Green-Kenyon MVA (SSRN 2432281) is the kbase "MVA ..." paper, so it is excluded.
- Derivations written under "Inferences" are my own algebra. They are meant as test oracles, and should be checked against the cited paper when it is ingested.

## FX: Garman-Kohlhagen, quoting conventions, vanna-volga, quanto, symmetry identities

### Takeaway
GK 1983 and Grabbe 1983 are the two original FX option papers; both are paywalled, with DOIs verified. Wystup's FX conventions material is the best source for test cases: Reiswich-Wystup's smile-construction paper is free on EconStor, and its conventions companion appeared in J. Derivatives 2010. For vanna-volga, the openly available reference is Bossens-Rayée-Skantzos-Deelstra (arXiv 0904.1074); Castagna-Mercurio 2007 is Risk-only. Note that Wikipedia misattributes the title "Vanna-Volga methods applied to FX derivatives" to Castagna-Mercurio. Put-call symmetry comes from Bates (1988) and was generalized by Carr-Ellis-Gupta 1998 and Carr-Lee 2009, both with free NYU copies.

### Cited Findings
**Original pricing papers**
- **Garman, M.B. & Kohlhagen, S.W. (1983). "Foreign currency option values." *Journal of International Money and Finance* 2(3), 231–237.**
  - Gives: the European FX option formula (BS with dividend yield = foreign rate).
  - Tests: GK(S,K,r_d,r_f,σ,T) ≡ BS(S,K,r=r_d,q=r_f,σ,T) to machine precision; put-call parity C − P = S e^{−r_f T} − K e^{−r_d T}.
  - Links: paywalled, https://doi.org/10.1016/s0261-5606(83)80001-1 (DOI verified) — [Crossref record](https://doi.org/10.1016/s0261-5606(83)80001-1).
- **Grabbe, J.O. (1983). "The pricing of call and put options on foreign exchange." *Journal of International Money and Finance* 2(3), 239–253.**
  - Gives: FX options with stochastic domestic and foreign bond prices (forward-based formula), plus American FX early-exercise bounds.
  - Tests: with deterministic rates it reduces to GK.
  - Links: paywalled, https://doi.org/10.1016/s0261-5606(83)80002-3 (DOI verified) — [DOI](https://doi.org/10.1016/s0261-5606(83)80002-3).

**Quoting conventions and smile construction**
- **Reiswich, D. & Wystup, U. (2009/2012). "FX volatility smile construction."**
  - Versions: CPQF Working Paper No. 20, Frankfurt School of Finance & Management (2009); published in *Wilmott* 2012(60), 58–69.
  - Gives:
    - delta conventions (spot, forward, premium-adjusted);
    - ATM conventions (ATM-forward, delta-neutral straddle);
    - risk reversal / butterfly (strangle) quotes, including the broker "market strangle";
    - the Malz formula;
    - a new smile-construction formula.
  - Tests:
    - round-trip strike ↔ delta for each convention;
    - the ATM DNS strike K = F·exp(+½σ²T) without premium adjustment and K = F·exp(−½σ²T) with it (standard result; verify the equation number in the paper);
    - reconstructing the 25-delta RR/BF quotes from the fitted smile.
  - Links: free working paper https://www.econstor.eu/bitstream/10419/40186/1/613825101.pdf (the link is listed on EconPapers; I did not open the PDF) — [EconPapers](https://econpapers.repec.org/RePEc:zbw:cpqfwp:20), [IDEAS](https://ideas.repec.org/p/zbw/cpqfwp/20.html). Paid: https://doi.org/10.1002/wilm.10132 (DOI verified).
- **Reiswich, D. & Wystup, U. (2010). "A guide to FX options quoting conventions." *The Journal of Derivatives* 18(2), 58–68.**
  - Gives: the companion paper with closed forms for every delta type (spot / forward / premium-adjusted spot / premium-adjusted forward), and the strike-from-delta inversions (non-unique for premium-adjusted call deltas).
  - Tests: delta ↔ strike inversion; bounds of the premium-adjusted delta.
  - Links: paid, https://doi.org/10.3905/jod.2010.18.2.058 (DOI verified). Free copy: not found.
- **Clark, I.J. (2011). *Foreign Exchange Option Pricing: A Practitioner's Guide*. Wiley.**
  - ISBN 9780470683682; online version dated 2 Jan 2012 by Crossref.
  - Gives: FX forward / CIP, conventions, GK, local and stochastic vol, barriers and touches in FX, quanto, multi-currency.
  - Links: book only, https://doi.org/10.1002/9781119208679 (DOI verified). Chapter and equation numbers not verified.
- **Wystup, U. *FX Options and Structured Products*. Wiley.**
  - Editions: 1st ed. 2006 (ISBN 9780470011454) and 2nd ed. 2017 (ISBN 9781118471067).
  - Gives: closed forms for FX barriers, one-touch / no-touch, double-touch, digitals, quanto and compound options, plus vanna-volga, with numerical examples in FX quoting.
  - Tests: use the book's tabulated examples as golden values (table numbers not verified).
  - Links: book only, https://doi.org/10.1002/9781118673355 (1st ed., DOI verified); https://doi.org/10.1002/9781119192183 (2nd ed., DOI verified).

**Vanna-volga**
- **Castagna, A. & Mercurio, F. (2007). "The vanna-volga method for implied volatilities." *Risk*, January 2007.**
  - Gives: the first systematic formulation of VV, the three-strike replication weights, and the first- and second-order approximations of the implied vol.
  - Tests: VV returns the three pillar vols exactly at K1, K2, K3 (an identity by construction); VV collapses to flat vol when the three vols are equal.
  - Links: paywalled, no DOI — https://www.risk.net/risk-magazine/technical-paper/1506580/the-vanna-volga-method-implied-volatilities. The thesis on core.ac.uk credits it as the first systematic formulation: [core.ac.uk](https://core.ac.uk/download/213933099.pdf).
- **Bossens, F., Rayée, G., Skantzos, N.S. & Deelstra, G. (2010). "Vanna-Volga methods applied to FX derivatives: from theory to market practice." *Int. J. Theor. Appl. Finance* 13(8), 1293–1324.**
  - Gives: VV for vanillas and first-generation exotics (barriers, touches), and the "survival-probability" weighting used in market practice.
  - Links: free arXiv 0904.1074 — https://arxiv.org/abs/0904.1074. Paid: https://doi.org/10.1142/s0219024910006212 (DOI verified); SSRN https://doi.org/10.2139/ssrn.1380063. The authorship correction (Wikipedia credits Castagna-Mercurio with this title) comes from the arXiv record: [arXiv](https://arxiv.org/pdf/0904.1074).

**Put-call symmetry**
- **Carr, P., Ellis, K. & Gupta, V. (1998). "Static hedging of exotic options." *Journal of Finance* 53(3), 1165–1190.**
  - Gives: put-call symmetry (generalizing Bates 1988): with zero carry, C(K) = (K/F) · P(F²/K), plus static hedges of barriers by vanillas, valid when local vol is symmetric in ln(S/F).
  - Tests:
    - PCS on BS/GK at zero carry (or using the forward);
    - a down-and-out call priced as a static vanilla portfolio when r_d = r_f.
  - Links: free https://engineering.nyu.edu/sites/default/files/2019-03/Carr-static-hedging-of-exotic-options.pdf. Paid: https://doi.org/10.1111/0022-1082.00048 (DOI verified).
- **Carr, P. & Lee, R. (2009). "Put-call symmetry: extensions and applications." *Mathematical Finance* 19(4), 523–560.**
  - Gives: PCS under unified local/stochastic vol and time-changed Lévy models, and the conditions on the correlation.
  - Tests: PCS holds in Heston only with ρ = 0 and zero carry, which gives a degenerate-case test for the Heston engine.
  - Links: likely free at https://engineering.nyu.edu/sites/default/files/2019-01/CarrMathematicalFinanceOct2009-a.pdf (the filename suggests the Carr-Lee paper; I did not confirm it is this one). Paid: https://doi.org/10.1111/j.1467-9965.2009.00379.x (DOI verified).
- **Bates, D. (1988).** The search did not confirm the original PCS citation ("The crash premium: Pricing the stock market crash of 1987" or "the skewness premium"). Bates is credited for introducing PCS in 1988 according to [Carr-Ellis-Gupta](https://engineering.nyu.edu/sites/default/files/2019-03/Carr-static-hedging-of-exotic-options.pdf). Exact citation: **unverified**.

**Quanto**
- **Reiner, E. (1992). "Quanto mechanics." *Risk* 5(3), 59–63.**
  - Gives: the quanto option formula with drift adjustment −ρσ_Sσ_X.
  - Status: **unverified** (Crossref has no record; Risk back issue). Search link: https://search.worldcat.org/search?q=Reiner+1992+Quanto+mechanics+Risk.
  - Closed forms for quanto and composite options are also in Wystup's book (above) and in Clark Ch. on multi-currency (chapter not verified).

**QuantLib test suite**
- QuantLib's FX and commodity test files were not inspected in this pass. The CDS file is covered in the credit section below.

### Inferences
- **GK = BS(q = r_f).** Compare the library GK pricer against the BS pricer with q = r_f across a grid of inputs, at relative tolerance 1e-14.
- **Currency reversal (foreign-domestic symmetry).**
  - Identity: C_dom(S, K; r_d, r_f, σ) = S·K·P_for(1/S, 1/K; r_f, r_d, σ), where P_for is the price in foreign currency of a put on the inverse rate. Similarly P_dom(S, K) = S·K·C_for(1/S, 1/K).
  - Why it holds: change of numeraire, and the vol of 1/S equals the vol of S.
  - Test: an exact identity in GK; under Heston with inverted correlation ρ → −ρ (and adjusted θ, κ under the foreign measure) as a stochastic-vol test.
- **CIP forward.** F = S·exp((r_d − r_f)T), or with curves F = S·DF_f(T)/DF_d(T). The FX-forward engine must match this exactly, and the option engine must satisfy C − P = DF_d(F − K).
- **Black-76 = GK with r_f = r_d** (options on futures, since the futures carry no drift).
- **ATM-DNS identities** (no premium adjustment):
  - K_DNS = F·e^{σ²T/2};
  - the spot delta at K_DNS is ½·e^{−r_f T};
  - with premium adjustment, K = F·e^{−σ²T/2}.
- **Quanto degenerate cases.**
  - ρ = 0: the quanto price equals the BS price at the domestic rate, converted at the fixed rate.
  - σ_X = 0: the quanto equals the ordinary option.

### Gaps
- No free copy found for GK 1983, Grabbe 1983, Castagna-Mercurio 2007, Reiswich-Wystup JoD 2010, or Reiner 1992.
- The equation and table numbers inside Wystup's book, Clark's book and Reiswich-Wystup were not verified. Neither were QuantLib's FX test values.
- JPMorgan / Bloomberg FX convention docs: not searched.

## Commodity: Black-76, Gibson-Schwartz, Schwartz 1997, Schwartz-Smith, Miltersen-Schwartz, Asian

### Takeaway
All the originals have verified DOIs. The only free primary copy is Schwartz-Smith 2000, on J. Smith's Dartmouth page. I read it and verified the following:
- futures formula eq. (9);
- the closed-form European option on futures (Sec. 3.2);
- Table 1, which maps Schwartz-Smith to Gibson-Schwartz parameters;
- Table 2, the ML estimates usable as golden parameters.

### Cited Findings
- **Black, F. (1976). "The pricing of commodity contracts." *Journal of Financial Economics* 3(1–2), 167–179.**
  - Gives: the Black-76 option on forwards/futures.
  - Links: paywalled, https://doi.org/10.1016/0304-405x(76)90024-6 (DOI verified).
- **Gibson, R. & Schwartz, E.S. (1990). "Stochastic convenience yield and the pricing of oil contingent claims." *Journal of Finance* 45(3), 959–976.**
  - Gives: the two-factor spot + mean-reverting convenience yield model.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1990.tb05114.x (DOI verified).
- **Schwartz, E.S. (1997). "The stochastic behavior of commodity prices: implications for valuation and hedging." *Journal of Finance* 52(3), 923–973.**
  - Gives: three models with closed-form futures prices:
    - one-factor: ln S follows an OU process;
    - two-factor: S plus convenience yield, i.e. Gibson-Schwartz;
    - three-factor: adds a stochastic (Vasicek) rate.
  - Also: Kalman estimation on oil, copper and gold.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1997.tb02721.x (DOI verified); JSTOR via [EconPapers](https://econpapers.repec.org/RePEc:bla:jfinan:v:52:y:1997:i:3:p:923-73). The one-factor ln-OU description is per [arXiv 2501.15596](https://arxiv.org/pdf/2501.15596). Equation numbers not verified.
- **Schwartz, E. & Smith, J.E. (2000). "Short-term variations and long-term dynamics in commodity prices." *Management Science* 46(7), 893–911.** Verified in the free PDF:
  - dynamics: dχ = −κχ dt + σ_χ dz_χ (eq. 1) and dξ = μ_ξ dt + σ_ξ dz_ξ (eq. 2), with ln S = χ + ξ;
  - futures price: ln F_{T,0} = e^{−κT}χ_0 + ξ_0 + A(T) (eq. 9), where A(T) contains the risk premia λ_χ and μ*_ξ;
  - option: the European call on a futures contract is e^{−rt}[F_{T,0} N(d) − K N(d − σ_X(t,T))], with d = [ln(F/K) + ½σ_X²]/σ_X, a closed form in Sec. 3.2. The variance is σ_X²(t,T) = e^{−2κ(T−t)}(1−e^{−2κt})σ_χ²/(2κ) + σ_ξ² t + 2e^{−κ(T−t)}(1−e^{−κt})ρσ_χσ_ξ/κ (the extracted text is garbled but matches this structure; re-check the exponent placement against the PDF);
  - equivalence: Schwartz-Smith is exactly equivalent to Gibson-Schwartz (Sec. 4, eqs. 10–13, parameter map in Table 1);
  - Kalman state-space form: eqs. (14)–(15);
  - Table 2 ML estimates, futures data / Enron data: κ 1.49 / 1.19; σ_χ 28.6% / 15.8%; λ_χ 15.7% / 1.4%; μ_ξ −0.25%(sign garbled in extraction) / −0.86%(sign garbled); σ_ξ 14.5% / 11.5%; μ*_ξ 1.15% / 1.61%; ρ_χξ 0.300 / 0.189.
  - Links: free https://jimsmith.host.dartmouth.edu/wp-content/uploads/2022/04/Short-term_Long-term_Model.pdf. Paid: https://doi.org/10.1287/mnsc.46.7.893.12034 (DOI verified).
- **Ames et al., "On the Parameter Estimation in the Schwartz-Smith's Two-Factor Model", arXiv 2108.01881.**
  - Gives: a recent re-estimation study, a source of further parameter sets.
  - Links: free https://arxiv.org/pdf/2108.01881 (authors not verified).
- **Miltersen, K.R. & Schwartz, E.S. (1998). "Pricing of options on commodity futures with stochastic term structures of convenience yields and interest rates." *JFQA* 33(1), 33–59.**
  - Gives: a Gaussian HJM-type closed form for options on futures (Black-type formula with an integrated variance), and the futures-versus-forward distinction.
  - Tests: with deterministic rates and convenience yield it reduces to Black-76.
  - Links: paywalled, https://doi.org/10.2307/2331377 (DOI verified; Crossref shows first page 33, the end page 59 is unverified).
- **Turnbull, S.M. & Wakeman, L.M. (1991). "A quick algorithm for pricing European average options." *JFQA* 26(3), 377–389.**
  - Gives: moment-matched lognormal approximation for arithmetic Asian options, widely used for commodity APOs.
  - Tests: TW is exact for the geometric-Asian moment structure; tolerance against MC per the paper's tables (table numbers not verified).
  - Links: paywalled, https://doi.org/10.2307/2331213 (DOI verified).
- **Clewlow, L. & Strickland, C. (2000). *Energy Derivatives: Pricing and Risk Management*. Lacima Publications.**
  - Gives: the one-factor forward-curve model (Clewlow-Strickland), Schwartz models, swaptions, Asian / swing options on energy.
  - Links: **ISBN unverified**; search https://search.worldcat.org/search?q=Clewlow+Strickland+Energy+Derivatives+Pricing+and+Risk+Management. Related free SSRN paper: Clewlow & Strickland (1999), "Valuing energy options in a one factor model fitted to forward prices", https://doi.org/10.2139/ssrn.160608 (DOI verified via Crossref).

### Inferences
**Schwartz-Smith degenerate cases** (from eq. 9 and Sec. 3.2):
- σ_χ = 0 and χ_0 = 0: ln F_{T,0} = ξ_0 + μ*_ξ T + ½σ_ξ²T. The model is GBM in the long-term factor, and the option equals Black-76 with σ = σ_ξ.
- κ → ∞ with σ_χ²/(2κ) → 0: the short-term factor vanishes, which gives the same GBM limit.
- T → ∞: the futures volatility tends to σ_ξ, the "term structure of futures vol" check behind Fig. 3 in the paper.
- t → 0: the option tends to intrinsic value.
- Martingale check: E*[F_{T,t}] = F_{T,0} (stated in Sec. 3.2), which suits an MC test of the simulated futures.

**Schwartz 1997**
- One-factor model with κ → 0: GBM.
- Gibson-Schwartz to Schwartz-Smith: the Table 1 parameter map must give identical futures and option prices in both parameterizations.

**Black-76**
- Black-76 = GK(r_f = r_d) = BS(q = r) on the futures price.
- Put-call parity: C − P = DF(F − K).

### Gaps
- No free copy found for Black 1976, Gibson-Schwartz 1990, Schwartz 1997, Miltersen-Schwartz 1998, or Turnbull-Wakeman 1991.
- Not verified: the Clewlow-Strickland ISBN; the equation numbers in Schwartz 1997; the arXiv 2108.01881 authors.
- QuantLib commodity tests were not inspected.

## Credit: structural (Merton, Black-Cox, Longstaff-Schwartz, Leland), reduced form, CDS / ISDA standard model

### Takeaway
All the structural and reduced-form originals have verified DOIs; none has a verified free copy, apart from Duffie's related draft. For CDS, the best golden values are QuantLib's `test-suite/creditdefaultswap.cpp`, which I read:
- 20 Markit upfront values for the ISDA engine (trade date 2009-05-21);
- an accrual-rebate table taken from cdsmodel.com;
- a closed-form flat-curve protection leg.

The ISDA model source and test examples are free on cdsmodel.com.

### Cited Findings
**Structural models**
- **Merton, R.C. (1974). "On the pricing of corporate debt: the risk structure of interest rates." *Journal of Finance* 29(2), 449–470.**
  - Gives: equity as a call on firm value V with strike D, debt = riskless bond − put, and a closed-form credit spread.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1974.tb03058.x (DOI verified; JSTOR 10.2307/2978814).
- **Black, F. & Cox, J.C. (1976). "Valuing corporate securities: some effects of bond indenture provisions." *Journal of Finance* 31(2), 351–367.**
  - Gives: first-passage default to an exponential barrier, with closed forms via barrier-option formulas.
  - Note: a 2007 correction exists (Lin, *RQFA* 29, 173–180, https://doi.org/10.1007/s11156-007-0028-9, DOI verified).
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1976.tb01891.x (DOI verified).
- **Longstaff, F.A. & Schwartz, E.S. (1995). "A simple approach to valuing risky fixed and floating rate debt." *Journal of Finance* 50(3), 789–819.**
  - Gives: first passage with Vasicek rates, a semi-closed form (series) for default probability, and correlation between rates and the firm.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1995.tb04037.x (DOI verified).
- **Leland, H.E. (1994). "Corporate debt value, bond covenants, and optimal capital structure." *Journal of Finance* 49(4), 1213–1252.**
  - Gives: closed forms for perpetual risky debt, yield spreads and endogenous default under constant volatility.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1994.tb02452.x (DOI verified). Working paper RPF-233 (Berkeley), no download found — [IDEAS](https://ideas.repec.org/p/ucb/calbrf/rpf-233.html).

**Reduced-form models**
- **Jarrow, R.A. & Turnbull, S.M. (1995). "Pricing derivatives on financial securities subject to credit risk." *Journal of Finance* 50(1), 53–85.**
  - Gives: the constant-intensity reduced form, and the risky zero = riskless zero × (δ + (1−δ)·Q(τ>T)) under recovery of treasury.
  - Links: paywalled, https://doi.org/10.1111/j.1540-6261.1995.tb05167.x (DOI verified).
- **Duffie, D. & Singleton, K.J. (1999). "Modeling term structures of defaultable bonds." *Review of Financial Studies* 12(4), 687–720.**
  - Gives: recovery of market value, which yields discounting at r + λL; affine closed forms.
  - Links: paywalled, https://doi.org/10.1093/rfs/12.4.687 (DOI verified). Related free Duffie draft on fractional recovery of par: https://web.stanford.edu/~duffie/par.pdf (a different paper).
- **Lando, D. (1998). "On Cox processes and credit risky securities." *Review of Derivatives Research* 2, 99–120.**
  - Gives: the Cox-process (doubly stochastic) framework; risky claims priced as default-free claims with an adjusted short rate.
  - Links: paywalled, https://doi.org/10.1007/bf01531332 (DOI verified).
- **Lando, D. (2004). *Credit Risk Modeling: Theory and Applications*. Princeton UP.**
  - Gives: a textbook treatment of Merton, Black-Cox, Leland and intensity/affine models.
  - Links: book, https://doi.org/10.1515/9781400829194 (DOI verified).
- **Cox, J.C., Ingersoll, J.E. & Ross, S.A. (1985). "A theory of the term structure of interest rates." *Econometrica* 53(2), 385–407.**
  - Gives: the CIR bond formula P = A(T)e^{−B(T)r}. With r replaced by λ it gives the closed-form survival probability Q(τ>T) under CIR intensity.
  - Links: paywalled, https://doi.org/10.2307/1911242 (DOI verified; end page 407 not verified by Crossref).

**CDS valuation papers and books**
- **O'Kane, D. & Turnbull, S. (2003). "Valuation of credit default swaps." Lehman Brothers Fixed Income Quantitative Credit Research, April 2003.**
  - Gives: the market-standard CDS model (premium leg with accrued-on-default, protection leg, piecewise-flat hazard bootstrap) and the credit triangle.
  - Status: one search source credits the April 2003 Lehman report to O'Kane alone and says a fuller version came later. A claimed *Finance and Stochastics* 2004 publication could not be confirmed (Crossref returns instead Jamshidian 2004, "Valuation of credit default swaps and swaptions", F&S 8, 343–371, https://doi.org/10.1007/s00780-004-0122-y). Treat the authorship and journal as **unverified**.
  - Links: unofficial copy on Scribd (https://www.scribd.com/document/783981393/Valuation-of-credit-default-swaps). No publisher link.
- **O'Kane, D. (2004). "Credit spreads explained." Lehman QCR.**
  - Links: free copy https://www.sfu.ca/~rjones/econ482/readings/OKane_2004_CreditSpreadsExplained.pdf (course-hosted copy).
- **O'Kane, D. (2008). *Modelling Single-name and Multi-name Credit Derivatives*. Wiley.**
  - ISBN 9780470519288. Ch. 3 ("Single-name credit modelling") pp. 29–57.
  - Gives: the CDS pricing equations, credit triangle, survival-curve bootstrap, and the CDS-bond basis.
  - Links: book, Ch. 3 https://doi.org/10.1002/9781119201960.ch3 (DOI verified). The whole-book DOI 10.1002/9781119201960 is inferred from the chapter DOIs and **unverified**.
- **Chen, R.-R., Fabozzi, F.J. & O'Kane, D. (2008). "Credit default swaps valuation."** In *Handbook of Finance*. Wiley.
  - Links: https://doi.org/10.1002/9780470404324.hof003047 (DOI verified; authors per Crossref).

**ISDA CDS Standard Model**
- The model is ISDA-copyright source code, free under an open-source license.
  - Its "Standard CDS Examples" document (free) lists contacts at GS, Barclays, JPMorgan and Markit, and states that the upfront ↔ spread converter uses a single flat hazard rate.
  - The 2012 Markit "Numerical Fix" note corrects accrual-on-default for small or negative rates.
  - Links: https://cdsmodel.com/; https://www.cdsmodel.com/assets/cds-model/docs/Standard%20CDS%20Examples.pdf; https://www.cdsmodel.com/assets/cds-model/docs/20121115_ISDA%20CDS%20Standard%20Model%20-%20Numerical%20Fix.pdf.
  - The FinCAD summary confirms the piecewise-constant hazard (exponential-segment survival curve) — [FinCAD](https://fincad.com/resources/resource-library/article/modeling-assumptions-behind-isda-cds-standard-model).
- **"JPMorgan (2001) Par credit default swap spread approximation from default probabilities"**: not found; **unverified**.
- **OpenGamma, White, R. "The pricing and risk management of credit default swaps, with a focus on the ISDA model"**: cited by QuantLib's IsdaCdsEngine documentation ([QuantLib annotated source](https://rkapl123.github.io/QLAnnotatedSource/d3/dfb/class_quant_lib_1_1_isda_cds_engine.html)). No PDF located; URL **unverified**.

**QuantLib `test-suite/creditdefaultswap.cpp`** (read from https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/creditdefaultswap.cpp):
- `testCachedValue`:
  - inputs: flat hazard 0.01234 (Act/360), flat rate 6% (Act/360), R = 0.4, notional 10,000, coupon 1.20%, semiannual, 10Y, eval date 2006-06-09;
  - expected (mid-point engine): NPV 295.0153398, fair spread 0.007517539081, tolerance 1e-7;
  - no external source cited.
- `testIsdaEngine`:
  - inputs: trade date 2009-05-21; Markit USD deposit and swap rates listed in the file; flat hazard implied from conventional spreads 0.001 / 0.1; R = 0.2 / 0.4; coupon 1%; notional 1e7; maturities 20-Jun-2010/11/12/16/19;
  - expected: 20 Markit upfront values, e.g. 2010 / 10 bp / R=0.4 → −97776.11889 and 2019 / 1000 bp / R=0.4 → 4042340.999;
  - tolerance 1e-6 with at-par coupons, otherwise 1e-3.
- `testAccrualRebateAmounts`:
  - accrual rebates on 1e7 at 100 bp, maturity 2014-06-20, "taken from various test results on the ISDA CDS model website";
  - expected: e.g. trade date 2009-03-18 → 24166.67; 2009-03-19 → 0.00; 2009-03-20 → 277.78;
  - tolerance 0.01.
- `testIsdaCalculatorReconcileSingleQuote`:
  - inputs: EUR, 2021-07-26, conventional spread 67.13 bp, R = 0.4, coupon 1%, notional 1e6, maturity 2026-06-20;
  - expected: NPV −16070.7 and accrual 1000 (Markit), tolerance 1e-3.
- `testForwardStartingProtection`: uses the closed-form flat-curve protection leg (1−R)·N·h/(h+r)·(e^{−(h+r)t1} − e^{−(h+r)t2}).
- Source for all of the above — [QuantLib creditdefaultswap.cpp](https://raw.githubusercontent.com/lballabio/QuantLib/master/test-suite/creditdefaultswap.cpp).

### Inferences
**Merton**
- With L = D·e^{−rT}/V_0, the debt value is D·e^{−rT}[N(d2) + N(−d1)/L].
- The spread is s = −(1/T)·ln(N(d2) + N(−d1)/L).
- Limits:
  - σ_V → 0 with L < 1 gives s → 0;
  - T → 0 with L < 1 gives s → 0;
  - equity + debt = V_0 exactly;
  - debt + put = riskless bond (an identity).

**Black-Cox**
- With the barrier → 0 (or barrier = D only at T), it recovers Merton.
- The survival probability is the BS no-touch probability, a reflection-principle closed form, so it doubles as a test of the barrier-pricing routines.

**Flat-hazard CDS**
- With continuous premium payment, a flat hazard λ, flat rate r and payment at default, the protection leg is (1−R)λ/(λ+r)·(1 − e^{−(λ+r)T}) and the risky annuity is (1 − e^{−(λ+r)T})/(λ+r).
- So the par spread is exactly λ(1−R): the credit triangle is exact in this limit.
- With discrete quarterly premiums plus accrual-on-default, the deviation is O(Δt). This is a convergence test.

**Hazard implied from a quote**
- Bootstrap(price(λ)) = λ, a round trip; see QuantLib `testImpliedHazardRate` for the monotonicity checks.

**CIR intensity**
- The survival probability equals the CIR bond price with r → λ.
- With σ = 0 it gives the deterministic OU-mean integral; with κ = 0 and σ = 0 it gives the flat-hazard exponential.

**Jarrow-Turnbull with δ = 0**
- The risky zero is P(0,T)·e^{−λT}.
- Duffie-Singleton RMV with constant λ, L gives P(0,T)·e^{−λLT}, which coincides with the credit triangle at the yield level.

### Gaps
- No free copies verified for Merton, Black-Cox, Longstaff-Schwartz, Leland, Jarrow-Turnbull, Duffie-Singleton 1999, or Lando 1998.
- O'Kane-Turnbull: authorship and published version unresolved.
- The JPMorgan 2001 note and the OpenGamma ISDA paper could not be located.
- The cdsmodel.com "documentation.html" test-case pages were not opened.

## xVA closed forms: Gregory, Sorensen-Bollier, Brigo-Masetti, Piterbarg, Burgard-Kjaer, Green-Kenyon-Dennis

### Takeaway
Two papers carry the verified closed forms:
- **Brigo-Masetti (free on Imperial)**: under independence of default and rates, the CVA of a single IRS is a default-probability-weighted strip of swaptions. Equations (5.4)–(5.6) are verified; the paper also has Vodafone CDS calibration tables.
- **Burgard-Kjaer (SSRN 1605307)**: the PDE / Feynman-Kac decomposition V = V_riskfree + CVA + DVA + FVA.

Further sources:
- Green-Kenyon-Dennis KVA is free on arXiv (1405.0515).
- Piterbarg 2010 and Gregory's book are paid. Gregory 4th ed. is ISBN 9781119508977; the 3rd ed. DOI is verified. The appendix formula numbers were not verified.

### Cited Findings
- **Brigo, D. & Masetti, M. (2005). "Risk neutral pricing of counterparty risk."** In Pykhtin (ed.), *Counterparty Credit Risk Modeling*, Risk Books, Ch. 10. The version read is dated 8 Nov 2005. Verified in the free PDF:
  - general pricing formula: Prop. 4.1 / eqs. (4.1)–(4.2), with proof (4.3)–(4.6). The defaultable claim value is the default-free value minus LGD × E[1_{τ≤T} D(t,τ)(NPV(τ))⁺].
  - single payer IRS under independence of τ and rates: IRS_D = IRS − EL (5.3), with EL = LGD·∫ SWAPTION(t; s, T_b, K, S(t;s,T_b), σ_{s,T_b}) dQ(τ≤s) (5.4). Discretized: LGD·Σ (Q(τ>T_{i−1}) − Q(τ>T_i))·SWAPTION_{i,b} (5.5), and an alternative bracket with SWAPTION_{i−1,b} (5.6).
  - portfolios with netting: Sec. 6 (drift freezing, three-moment matching) and numerical tests in Secs. 7–8.
  - equity return swap with the AT1P / SVBAT1P first-passage model: Part III, with Vodafone CDS quotes of 10 March 2004 in Table 1, stripped CDS values in Table 2 and calibrations in Tables 3–7.
  - Links: free https://www.ma.imperial.ac.uk/~dbrigo/chapter_counterparty_riskmag.pdf. Book (paid): Risk Books, ISBN not verified.
- **Brigo, D. & Pallavicini, A. "Counterparty risk under interest-rate / default correlation."**
  - Gives: extends Brigo-Masetti to correlated rates and default (CIR++ intensity with G2++ rates); includes a European swaption section.
  - Test: the correlation → 0 limit must recover (5.5).
  - Links: free https://www.ma.imperial.ac.uk/~dbrigo/counterpartycorr.pdf (journal version not verified).
- **Brigo, D., Pallavicini, A. & Papatheodorou, V. (2011). "Arbitrage-free valuation of bilateral counterparty risk for interest-rate products: impact of volatilities and correlations." *IJTAF* 14(6), 773–802.**
  - Links: free arXiv 0911.3331 — https://arxiv.org/abs/0911.3331. Paid: https://doi.org/10.1142/s0219024911006759 (DOI verified).
- **Brigo, D. & Chourdakis, K. (2009). "Counterparty risk for credit default swaps: impact of spread volatility and default correlation." *IJTAF* 12(7), 1007–1026.**
  - Links: SSRN https://doi.org/10.2139/ssrn.1133559. Paid: https://doi.org/10.1142/s0219024909005567 (both DOIs verified).
- **Brigo, D., Capponi, A. & Pallavicini, A. (2014). "Arbitrage-free bilateral counterparty risk valuation under collateralization and application to credit default swaps." *Mathematical Finance* 24(1), 125–146.**
  - Links: paywalled, https://doi.org/10.1111/j.1467-9965.2012.00520.x (DOI verified; issue number not verified). Free version: probably on arXiv, not verified.
- **Brigo, D., Morini, M. & Pallavicini, A. (2013). *Counterparty Credit Risk, Collateral and Funding*. Wiley.**
  - ISBN 9780470748466.
  - Links: book, https://doi.org/10.1002/9781118818589 (DOI verified).
- **Sorensen, E.H. & Bollier, T.F. (1994). "Pricing swap default risk." *Financial Analysts Journal* 50(3), 23–33.**
  - Gives: the original "swap default cost as a strip of swaptions weighted by default probabilities" result, on which Brigo-Masetti's (5.4) builds.
  - Links: paywalled, https://doi.org/10.2469/faj.v50.n3.23 (DOI verified); [CFA page](https://rpc.cfainstitute.org/research/financial-analysts-journal/1994/pricing-swap-default-risk).
- **Burgard, C. & Kjaer, M. (2011). "Partial differential equation representations of derivatives with bilateral counterparty risk and funding costs." *Journal of Credit Risk* 7(3), 75–93.**
  - Gives:
    - a semi-replication PDE with two close-out cases (close-out at the risky value, which makes the PDE nonlinear, versus close-out at the risk-free value, which keeps it linear);
    - in the linear case, a Feynman-Kac decomposition V = V_riskfree + CVA + DVA + FVA with explicit integrals of E[V⁺], E[V⁻] against default intensities and funding spreads.
  - A later addendum fixes a notation error; results unchanged.
  - Links: free SSRN https://doi.org/10.2139/ssrn.1605307. Paid: https://doi.org/10.21314/jcr.2011.131 (both DOIs verified). Slides: [Kjaer CASS 2012](https://www.city.ac.uk/__data/assets/pdf_file/0005/118481/CASS_15Feb2012_Kjaer.pdf).
- **Piterbarg, V. (2010). "Funding beyond discounting: collateral agreements and derivatives pricing." *Risk*, February 2010.**
  - Gives:
    - a derivative collateralized at rate r_C is discounted at r_C, an uncollateralized one at the funding rate r_F;
    - collateral rules also adjust forwards and implied vols.
  - Reprinted in Risk Books' *Landmarks in XVA*.
  - Links: paywalled, no DOI — https://www.risk.net/derivatives/1596576/funding-beyond-discounting-collateral-agreements-and-derivatives-pricing; [Landmarks](https://www.risk.net/landmarks-in-xva/5538661/funding-beyond-discounting-collateral-agreements-and-derivatives-pricing). The content summary follows the Risk.net abstract.
- **Green, A., Kenyon, C. & Dennis, C. (2014). "KVA: capital valuation adjustment by replication." *Risk*, December 2014.**
  - Gives: extends Burgard-Kjaer with a capital term K(t) and a cost of capital γ_K. KVA = −∫ γ_K K(t) e^{−∫(r+λ_B+λ_C)} dt (structure; equation numbers not verified).
  - Links: free arXiv 1405.0515 — https://arxiv.org/abs/1405.0515 (the arXiv listing names Green & Kenyon; the PDF adds Dennis); UCL copy https://discovery.ucl.ac.uk/10140255/1/2014-12%20RISK%20kva.pdf; SSRN https://doi.org/10.2139/ssrn.2400324 (DOI verified). Paid: https://www.risk.net/risk-magazine/technical-paper/2382886/kva-capital-valuation-adjustment-by-replication.
- **Gregory, J. *The xVA Challenge: Counterparty Risk, Funding, Collateral, Capital and Initial Margin*. Wiley.**
  - Editions: 4th ed. 2020, print ISBN 9781119508977, eText 9781119509004 ([MSU catalog / retailer listings](https://www.booktopia.com.au/the-xva-challenge-jon-gregory/book/9781119508977.html)). 3rd ed. 2015, ISBN 9781119109419, https://doi.org/10.1002/9781119109440 (DOI verified via chapter records).
  - Gives (per the user's brief): appendix closed forms for EE / EPE / PFE of a normal process, a forward, an FX forward and a swap, and the simple CVA formula CVA ≈ LGD·Σ EE(t_i)·PD(t_{i−1},t_i). **Appendix and formula numbers not verified.**
  - Links: book only; Wiley 4th ed. via ISBN 9781119508977.

### Inferences
**Normal exposure** V_t = μt + σ√t Z:
- EE(t) = μt·N(μ√t/σ) + σ√t·φ(μ√t/σ).
- With μ = 0: EE = σ√t/√(2π) ≈ 0.3989σ√t, and PFE_α = σ√t·Φ⁻¹(α).
- EPE over [0,T] with μ = 0: (2/3)·σ√T/√(2π).

**Forward contract under GBM**
- With deterministic rates, the forward's value at t is V_t = DF(t,T)·(F_t,T − K).
- So the discounted EE is E[D(0,t)V_t⁺] = DF(0,T)·Black(F_0,T, K, σ, expiry t, undiscounted). It is a Black call that expires at t, not at T, discounted to T.
- Exact test: the MC EE profile against this formula for each t.

**Long option with no intermediate cash flows**
- The discounted exposure is the option's discounted value, a martingale, so E[D(0,t)V_t⁺] = V_0 for all t.
- With independent default, CVA = LGD·V_0·PD(0,T) exactly.
- This is the cleanest CVA unit test; it holds for any model, so it also works as an MC-engine test.

**IRS CVA under Hull-White with independent default**
- Use Brigo-Masetti (5.5) with Jamshidian / HW closed-form swaptions as the oracle for the exposure engine: CVA_MC → Σ LGD·ΔPD_i·Swaption_HW(T_i).
- Analogue for an FX forward under GK: CVA = LGD·Σ ΔPD_i·GK-option(T_i).

**DVA symmetry**
- With the counterparty's PD and LGD swapped in, DVA_A = CVA_B for the mirror trade.

**Burgard-Kjaer degenerate cases**
- Zero funding spread and zero intensities: V = V_riskfree.
- Close-out at the risk-free value with constant intensities: the linear decomposition, which a PDE engine can check against direct quadrature of E[V⁺], E[V⁻].

**Piterbarg**
- Fully collateralized with r_C = r: standard discounting.
- With a constant spread r_F − r_C = s, a non-collateralized trade's price is the collateralized one × e^{−sT} for a single cash flow at T, which serves as an FVA unit test.

### Gaps
- Gregory 4th ed. appendix numbering and exact formulas: not verified; book only.
- Not opened: the full text of Piterbarg 2010 (paywalled) and Sorensen-Bollier 1994 (CFA paywall).
- Free version of Brigo-Capponi-Pallavicini: not checked.
- Brigo-Masetti book ISBN and the Brigo-Pallavicini journal version: not verified.
- No published benchmark table of exposure values (EE/EPE numbers) found in an open source. The Brigo-Masetti Sec. 7–8 tables (IRS-portfolio CVA, drift-freezing versus MC) are the nearest open golden values; their individual numbers were not extracted.
