# Rates: closed forms, semi-analytic formulas and benchmarks for short-rate and hybrid models

Scope: zero-coupon and fixed-rate bonds, bond options, caplets, caps and floors, swaps, European swaptions, cross-currency swaps; models Vasicek, CIR, Hull-White 1F (curve-fitted), two-currency Hull-White, Hull-White + equity hybrid.
Checked against `kbase_docs.txt`: no classic short-rate paper below is in the KB. The KB already holds Ametrano-Bianchetti (multi-curve bootstrapping), "ADI finite difference schemes for the Heston-Hull-White PDE", "A hybrid tree/finite-difference approach for Heston-Hull-White type models", "Monte Carlo ... under the Heston Hull-White Model", "Calibration of a Hybrid LSV Stochastic Rates Model" and Hull 11e (exotics). None of those is proposed again here.

Link policy: the free copy comes first when one exists; otherwise the paid link (a DOI resolver or the publisher page). Every DOI tagged "(DOI verified)" was resolved against the Crossref API on 2026-12-05, and title, journal, volume, issue, pages and year match the citation given. Anything not checked that way is marked UNVERIFIED.

---

## 1. Foundational short-rate papers (Vasicek, CIR, Jamshidian, Hull-White, Ho-Lee, BDT, BK)

### Takeaway
Every classic short-rate paper has a verified DOI, and all of them are paywalled; I found no authorized free copy of any. The formulas themselves (Vasicek and CIR zero-coupon bonds, the CIR bond option with the non-central chi-square, Jamshidian's ZCB option and coupon-bond decomposition, the Hull-White fitted θ(t)) are reproduced with full derivations in Brigo-Mercurio 2006 (ch. 3). Brigo-Mercurio is the practical single source for equation-level tests.

### Cited Findings
- **Vasicek, O. (1977)**, "An equilibrium characterization of the term structure", *Journal of Financial Economics* 5(2):177-188.
  - Gives the Ornstein-Uhlenbeck short rate and the closed-form ZCB price P = A·exp(−B r) with B = (1−e^{−aτ})/a.
  - Link: https://doi.org/10.1016/0304-405X(77)90016-2 (paid; DOI verified).
  - Test: ZCB closed form against MC/PDE/tree; the σ→0 deterministic limit.
- **Cox, J.C., Ingersoll, J.E., Ross, S.A. (1985)**, "A Theory of the Term Structure of Interest Rates", *Econometrica* 53(2):385-407.
  - Gives the square-root short rate, the ZCB in closed form, and the European ZCB option with the non-central χ².
  - Link: https://doi.org/10.2307/1911242 (paid, JSTOR; DOI verified).
  - Test: ZCB and bond option; positivity (Feller condition 2κθ ≥ σ²).
- **Jamshidian, F. (1989)**, "An Exact Bond Option Formula", *Journal of Finance* 44(1):205-209.
  - Gives the Vasicek ZCB option closed form and the decomposition of a coupon-bond option into a portfolio of ZCB options at the critical rate r*.
  - Link: https://doi.org/10.1111/j.1540-6261.1989.tb02413.x (paid; DOI verified).
  - Test: a coupon-bond option or swaption equals the sum of ZCB options struck at P(T, t_i; r*). With one cash flow, it reduces to the ZCB option.
- **Hull, J., White, A. (1990)**, "Pricing Interest-Rate-Derivative Securities", *Review of Financial Studies* 3(4):573-592.
  - Gives the extended Vasicek / extended CIR with time-dependent θ(t) fitted to the initial curve.
  - Link: https://doi.org/10.1093/rfs/3.4.573 (paid; DOI verified).
  - A typeset.io PDF copy exists ([search result](https://typeset.io/pdf/pricing-interest-rate-derivative-securities-38plaxysft.pdf)), but its licence is unconfirmed: do not rely on it.
  - Test: the curve-fitted model reprices every P(0,T) exactly.
- **Hull, J., White, A. (1993)**, "One-Factor Interest-Rate Models and the Valuation of Interest-Rate Derivative Securities", *JFQA* 28(2):235-254.
  - Link: https://doi.org/10.2307/2331288 (paid; DOI verified).
- **Hull, J., White, A. (1994)**, "Numerical Procedures for Implementing Term Structure Models I: Single-Factor Models", *Journal of Derivatives* 2(1):7-16.
  - Gives the trinomial tree construction (node spacing Δx = σ√(3Δt), branching switch at j_max, forward induction fitting α(t)).
  - Link: https://doi.org/10.3905/jod.1994.407902 (paid; DOI verified).
  - Its worked example (as reproduced in Hull's textbook: a = 0.1, σ = 0.01, Δt = 1 y) is the usual tree benchmark. The exact node values are UNVERIFIED here; transcribe them from the paper.
- **Hull, J., White, A. (1994)**, "Numerical Procedures for Implementing Term Structure Models II: Two-Factor Models", *Journal of Derivatives* 2(2):37-48.
  - Link: https://doi.org/10.3905/jod.1994.407908 (paid; DOI verified).
- **Hull, J., White, A. (1996)**, "Using Hull-White Interest Rate Trees", *Journal of Derivatives* 3(3):26-36.
  - Covers tree implementation details (it is the usual reference for tree implementations).
  - Link: https://doi.org/10.3905/jod.1996.407949 (paid; DOI verified).
- **Ho, T.S.Y., Lee, S.-B. (1986)**, "Term Structure Movements and Pricing Interest Rate Contingent Claims", *Journal of Finance* 41(5):1011-1029.
  - Link: https://doi.org/10.1111/j.1540-6261.1986.tb02528.x (paid; DOI verified).
  - Test: the Hull-White a→0 limit.
- **Black, F., Derman, E., Toy, W. (1990)**, "A One-Factor Model of Interest Rates and Its Application to Treasury Bond Options", *Financial Analysts Journal* 46(1):33-39.
  - Link: https://doi.org/10.2469/faj.v46.n1.33 (paid; DOI verified).
  - Its lognormal binomial tree example is a possible tree benchmark (values UNVERIFIED).
- **Black, F., Karasinski, P. (1991)**, "Bond and Option Pricing when Short Rates are Lognormal", *Financial Analysts Journal* 47(4):52-59.
  - Link: https://doi.org/10.2469/faj.v47.n4.52 (paid; DOI verified).
  - No closed form exists for this model: it is a tree/PDE cross-check only.
- **Heath, D., Jarrow, R., Morton, A. (1992)**, "Bond Pricing and the Term Structure of Interest Rates", *Econometrica* 60(1):77-105.
  - The DOI I tried (10.2307/2951677) did NOT resolve on Crossref: DOI UNVERIFIED.
  - Paid route: JSTOR / Econometrica.

### Inferences
- A one-factor Gaussian model admits closed forms for the ZCB, the ZCB option, the caplet (as a ZCB put) and the swaption (Jamshidian). Every analytic engine for Vasicek and Hull-White can therefore be unit-tested against these formulas at 1e-12, and the tree and PDE engines against the analytic engine.

### Gaps
- I could not confirm free authorized copies of Vasicek, CIR, Jamshidian 1989 or Hull-White 1990/1994 (author pages not found).
- The Hull-White 1994 tree example node values are not transcribed (they need the paper or Hull's book chapter).

---

## 2. Caps, floors, caplets, swaptions: Black, Bachelier, Jamshidian, Henrard, Schrager-Pelsser

### Takeaway
- Black 1976 gives the lognormal caplet and swaption.
- Henrard 2003 extends Jamshidian's formula to any separable-volatility one-factor HJM model, with explicit delta.
- Henrard 2009 (arXiv, free) gives the exact HW swaption formula (its Theorem 2) and a fast approximation with documented error levels.
- Schrager-Pelsser 2006 gives an affine-model swaption approximation; Henrard reports it degrades beyond about 100 bp from the money.

### Cited Findings
- **Black, F. (1976)**, "The pricing of commodity contracts", *Journal of Financial Economics* 3(1-2):167-179.
  - Gives the Black-76 formula, the basis of the market caplet and swaption formulas.
  - Link: https://doi.org/10.1016/0304-405X(76)90024-6 (paid; DOI verified).
- **Henrard, M. (2003)**, "Explicit bond option formula in Heath-Jarrow-Morton one factor model", *International Journal of Theoretical and Applied Finance* 6(1):57-72.
  - Gives an explicit formula for European options on coupon bonds and for swaptions in a one-factor HJM with deterministic volatility. It extends Jamshidian and gives an explicit delta.
  - Free working-paper version "Explicit bond option and swaption formula in Heath-Jarrow-Morton one factor model": [IDEAS / EconWPA 0310009](https://ideas.repec.org/p/wpa/wuwpfi/0310009.html). The journal listing is at [IDEAS](https://ideas.repec.org/a/wsi/ijtafx/v06y2003i01ns0219024903001785.html).
  - Paid: https://doi.org/10.1142/S0219024903001785 (DOI verified; the journal title omits "swaption").
- **Henrard, M. (2009)**, "Efficient swaptions price in Hull-White one factor model", arXiv:0901.1776. Free: [arXiv 0901.1776](https://arxiv.org/abs/0901.1776), [ar5iv](https://ar5iv.arxiv.org/html/0901.1776). Its formulas:
  - **Theorem 2 (exact)**: κ solves Σ c_i P(t,t_i) exp(−½α_i² − α_i κ) = 0. The receiver price is Σ c_i P(t,t_i) N(κ+α_i) and the payer price is −Σ c_i P(t,t_i) N(−κ−α_i).
  - For constant HW parameters: α_i² = (η²/(2a³)) (e^{−aθ} − e^{−a t_i})² (e^{2aθ} − 1).
  - **Theorem 3**: initial-freeze approximation.
  - **Theorem 4**: corrector approximation.
  - Accuracy evidence: the a-priori error limit is 0.025% against a market quote precision of 0.10%. Data are 4 July 2008 and 19 Dec 2008 market data with a = 0.02 and strikes up to 300 bp from the money. The paper has no value tables, only figures.
  - Timing: 1000 prices take 9.73 s exact versus 0.62 s with the corrector.
  - Test: the exact HW swaption against Jamshidian decomposition, tree and PDE. The coefficient c_i = 0 except for one cash flow reduces it to the ZCB option.
- **Schrager, D.F., Pelsser, A.A.J. (2006)**, "Pricing Swaptions and Coupon Bond Options in Affine Term Structure Models", *Mathematical Finance* 16(4):673-694.
  - Gives approximate swap-rate dynamics with affine volatility and a transform inversion for swaptions and coupon-bond options.
  - Free: SSRN preprint (2004) https://doi.org/10.2139/ssrn.630402 (DOI verified); the UvA repository record is at https://dare.uva.nl/id/1cedd77f-aca5-42f7-b500-033139b7db34.
  - Paid: https://doi.org/10.1111/j.1467-9965.2006.00289.x (DOI verified).
  - Test: an approximation tolerance band against the exact Jamshidian price (larger error expected far OTM, per [Henrard 2009](https://ar5iv.arxiv.org/html/0901.1776)).
- **OpenGamma quantitative research notes** (free PDFs, list at https://strata.opengamma.io/quant_research):
  - "Hull-White one factor model" (May 2012): https://quant.opengamma.io/Hull-White-One-Factor-Model-OpenGamma.pdf
  - "Swaption Pricing" (Apr 2011): https://quant.opengamma.io/Swaption-Pricing-OpenGamma.pdf
  - "Swap and Cap/Floors with Fixing in Arrears or Payment Delay" (Jun 2011): https://quant.opengamma.io/In-Arrears-and-Payment-Delay-Swaps-and-Caps-OpenGamma.pdf. It covers timing and payment-delay adjustments.
  - "Eight ways to strip your caplets" (Sep 2014): https://quant.opengamma.io/Caplet-Stripping-OpenGamma.pdf
  - The listing page shows no authors. The equation content of each PDF was NOT read: open each one before citing equation numbers.
- **QuantLib `capfloor.cpp`** (master, read 2026-12-05) cites no literature.
  - Identities tested at 1e-10: cap − floor = collar; cap − floor = payer swap; ATM cap rate = ATM floor rate, and a swap at that rate has NPV ≈ 0.
  - Cached Black values at 1e-11. Setup: 5% flat, 20 y, vol 20%, eval 14 Mar 2002. Cap 7% = 6.87630307745 (index fixings) or 6.87570026732 (par coupons). Floor 3% = 2.65796764715 or 2.65812927959.
  - The Hull-White cap engines use a = 0.05, σ = 0.01.
  - Source: [capfloor.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/capfloor.cpp).
- **QuantLib `swaption.cpp`** cites no literature.
  - Cached Black swaption at 1e-12. Setup: 5Y into 10Y, fixed 6%, vol 20%, 5% flat, eval 13 Mar 2002. Values: 0.036418158579 (par coupons) or 0.036421429684.
  - Payer and receiver monotonicity in strike; cash-settled annuity ratio at 1e-10.
  - There is no direct Black-versus-Bachelier price comparison.
  - Source: [swaption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/swaption.cpp).

### Inferences
- The caplet on a simply-compounded rate equals (1 + τK) puts on P(T, T+τ) struck at 1/(1+τK). Under Vasicek/HW the caplet is therefore exactly a ZCB put (Jamshidian 1989 / Brigo-Mercurio ch. 3). This is a strong analytic-vs-analytic test.
- A swaption whose underlying has a single fixed cash flow (one-period swap) is a caplet/floorlet on the same period. A coupon-bond option with one coupon is a ZCB option. Both follow from Henrard's Theorem 2 with n = 1.
- The Bachelier caplet/swaption has no dedicated primary paper in this list. The standard normal formula is in Brigo-Mercurio and Andersen-Piterbarg; QuantLib tests only delta consistency for it.

### Gaps
- No primary-source "Bachelier swaption" paper was located and verified. Bachelier (1900) is the historical source; the swaption form is textbook.
- OpenGamma PDF equation numbers were not checked.

---

## 3. Degenerate identities (one model reducing to another)

### Takeaway
Most identities follow directly from the closed forms. QuantLib's 2026 master test suite has high-precision reference values (60-digit arithmetic) for exactly these small-mean-reversion limits. These values can be taken as golden values, crediting QuantLib as the source.

### Cited Findings
- **Vasicek a → 0**:
  - Reference P(0,T) = exp(−r0 T + σ² T³/6), tested at 1e-12 with r0 = 0.05, a = 1e-12, σ = 0.01, T = 1.
  - A 15-row table of Vasicek ZCB prices just above the small-a cutoff, at 1e-14 relative. Example: r0 = 0.03, a = 1.5e-8, b = 0.03, σ = 0.01, λ = 0, T = 5 → 0.86250298709518503. Further: a = 0.05 → 0.8382610373371705 and a = 2.0 → 0.68657658594684234 (with r0 = 0.05, b = 0.04, σ = 0.02, λ = −0.3, T = 10).
  - Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **Vasicek bond option at small a** (r0 = 0.05, b = 0.05, σ = 0.02, λ = 0.1, option expiry 2 y, bond maturity 7 y, strike 0.9, tolerance 1e-13):

  | a | call | put |
  |---|---|---|
  | 1e-7 | 0.0061208618684224086 | 0.13114554144413559 |
  | 0.1 | 0.0015560169600970369 | 0.12618440799746233 |

  Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **Hull-White a → 0 (Ho-Lee limit)**, forward-start ZCB call. Setup: σ = 0.01, strike 0.9, option expiry 5 y, bond 7 to 10 y, 3% flat curve, tolerance 1e-13.

  | a | price |
  |---|---|
  | 1e-10 | 0.02583033167966132 |
  | 0.01 | 0.024721072199122764 |
  | 0.1 | 0.017614510032769554 |

  The full 9-row table is in the source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **G2++ with small a or b (one-factor limits)**. Setup: r = 0.03, σ = 0.01, η = 0.005, ρ = −0.5, t = 1, T = 5, x = 0.01, y = −0.01, tolerance 1e-14 relative. Selected rows of the 22-case ZCB table:

  | a | b | P(t,T) |
  |---|---|---|
  | 1e-9 | 0.1 | 0.88003659072582035 |
  | 0.1 | 1e-9 | 0.89274066161481982 |
  | 3.0 | 5.0 | 0.88573682792113109 |

  Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **CIR short-expiry bond options**. Model CIR(0.03, 0.04, 0.3, 0.1), bond maturity 1 y. Reference values come from "the closed formula and a 40-digit evaluation of the non-central chi-square", tolerance 1e-12:

  | Expiry | Strike | Call | Put |
  |---|---|---|---|
  | 1/52 | 0.90 | 0.0696854342991965 | 0 |
  | 1/365 | 0.97 | 6.19091004229057e-5 | 8.16319849046085e-4 |

  Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **A Hull-White model fitted to the curve reprices discount factors**. QuantLib checks extended CIR P(1.5, 2.5) = D(2.5)/D(1.5) on a 10% flat curve at 1e-6, and checks that HW r0 updates on a curve relink. Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).

### Inferences (math identities, derivable from the closed forms; cite Brigo-Mercurio ch. 3-4 when ingesting)
- Hull-White with a → 0 gives Ho-Lee: B(t,T) → T − t, and the ZCB-option variance becomes σ²(T−S)²(S−t).
- Vasicek or HW with σ = 0 is deterministic: bond options become intrinsic forward values, and caplets become max(F − K, 0)·τ·P.
- G2++ with η = 0 (or σ = 0) is Hull-White 1F, for prices of ZCBs, caps and swaptions.
- A swaption with one cash flow is a ZCB option or caplet. A swap's analytic value equals the tree value at par coupons (QuantLib `testSwaps` tolerance 1e-8 at par).
- CIR vs Vasicek: there is no exact reduction. A useful sanity check is that for small σ and short horizon both ZCB prices agree to O(σ²) with the deterministic price.

### Gaps
- The QuantLib values above come from the master branch as read on 2026-12-05. Some tests (60-digit references, a 2026 evaluation date) look recent. Pin the QuantLib commit when ingesting.

---

## 4. Two-factor, multi-currency and hybrid models (G2++, cross-currency HW, quanto, HHW, BS + HW)

### Takeaway
- Brigo-Mercurio 2006 is the core reference: G2++ ZCB, caps and swaptions (ch. 4); two-curve / cross-currency (ch. 14, "Pricing Derivatives on Two Interest-Rate Curves", pp. 607-640).
- Amin-Jarrow 1991 gives FX options under stochastic (HJM Gaussian) rates.
- Merton 1973 and Rabinovitch 1989 give equity options under Gaussian rates.
- Grzelak-Oosterlee 2011/2012 give semi-closed-form ChF approximations for Heston-Hull-White and FX-HHW. Free versions exist for both.

### Cited Findings
- **Brigo, D., Mercurio, F. (2006)**, *Interest Rate Models — Theory and Practice*, 2nd ed., Springer Finance, ISBN 978-3-540-22149-4.
  - Link: https://doi.org/10.1007/978-3-540-34604-3 (paid/book; DOI verified).
  - Chapter "Pricing Derivatives on Two Interest-Rate Curves", pp. 607-640: https://doi.org/10.1007/978-3-540-34604-3_14 (DOI verified).
  - The 1st edition (2001) is https://doi.org/10.1007/978-3-662-04553-4 (DOI verified).
  - Exact chapter and equation numbers for the G2++ swaption formula: UNVERIFIED here (the commonly cited G2++ material is in ch. 4).
- **Merton, R.C. (1973)**, "Theory of Rational Option Pricing", *Bell Journal of Economics and Management Science* 4(1):141-183.
  - Gives the European option with Gaussian stochastic rates: BS with the ZCB as numeraire and an integrated variance that includes the bond volatility.
  - Link: https://doi.org/10.2307/3003143 (paid, JSTOR; DOI verified).
  - Test: a BS + HW equity option equals Black on the forward with total variance ∫(σ_S² + 2ρσ_Sσ_P + σ_P²). It reduces to BS when σ_r = 0.
- **Rabinovitch, R. (1989)**, "Pricing Stock and Bond Options when the Default-Free Rate is Stochastic", *JFQA* 24(4):447-457.
  - Gives stock and bond options with a Vasicek short rate in closed form.
  - Link: https://doi.org/10.2307/2330978 (paid; DOI verified).
- **Amin, K.I., Jarrow, R.A. (1991)**, "Pricing foreign currency options under stochastic interest rates", *Journal of International Money and Finance* 10(3):310-329.
  - Gives FX options with HJM domestic and foreign curves. With deterministic volatilities this yields a Garman-Kohlhagen-type closed form with adjusted variance.
  - Link: https://doi.org/10.1016/0261-5606(91)90013-A (paid; DOI verified).
  - Test: two-currency HW FX option against the closed form; the FX forward X0·P_f(0,T)/P_d(0,T) is model-independent.
- **Grzelak, L.A., Oosterlee, C.W. (2011)**, "On the Heston Model with Stochastic Interest Rates", *SIAM Journal on Financial Mathematics* 2(1):255-286.
  - Gives Heston-HW and Heston-CIR hybrids with full correlation, an approximate affine ChF ("volatility compensator" for the CIR case), and COS pricing.
  - Free: [MPRA 20620 PDF](https://mpra.ub.uni-muenchen.de/20620/1/MPRA_paper_20620.pdf); CWI repository https://ir.cwi.nl/pub/18534.
  - Paid: https://doi.org/10.1137/090756119 (DOI verified).
  - Test: HHW with η_r → 0 gives Heston; with Heston vol-of-vol → 0 it gives BS + HW (Merton 1973).
- **Grzelak, L.A., Oosterlee, C.W. (2012)**, "On Cross-Currency Models with Stochastic Volatility and Correlated Interest Rates", *Applied Mathematical Finance* 19(1):1-35.
  - Gives FX-HHW (Heston FX, HW domestic/foreign) with semi-closed-form approximations, and an extension to an SV-DD Libor market model.
  - Free: [CWI PDF](https://ir.cwi.nl/pub/18789/18789D.pdf), [MPRA 23020](https://ideas.repec.org/p/pra/mprapa/23020.html).
  - Paid: https://doi.org/10.1080/1350486X.2011.570492 (DOI verified).
- **Geman, H., El Karoui, N., Rochet, J.-C. (1995)**, "Changes of numéraire, changes of probability measure and option pricing", *Journal of Applied Probability* 32(2):443-458.
  - The change-of-numeraire foundation for forward-measure caplet, swaption and quanto derivations.
  - Link: https://doi.org/10.2307/3215299 (paid; DOI verified).
- **QuantLib G2++ benchmarks.** Bermudan swaption on G2. Setup: a = 0.1, σ = 0.01, b = 0.2, η = 0.013, ρ = −0.5; flat 4.875825%; 1y into 5y; nominal 1000; tolerance 0.005.

  | Strike (× ATM) | FD (non-par coupons) | Tree (non-par coupons) |
  |---|---|---|
  | 1.0 | 20.0475 | 20.1656 |
  | 0.5 | 103.231 | 103.245 |

  Source: [QuantLib bermudanswaption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/bermudanswaption.cpp).

### Inferences
- **Quanto adjustment under HW.** The foreign short rate under the domestic measure gains drift −ρ_{xf} σ_f σ_X. Foreign ZCBs priced under the domestic measure are then still lognormal with an analytic drift correction. This is the classic Brigo-Mercurio two-curve result (chapter verified above, equation number UNVERIFIED).
- **Cross-currency swap valuation** (no optionality) is model-independent given the two discount curves and spot FX. Test: two-currency HW MC NPV equals the deterministic discounted value within MC error.

### Gaps
- No free copy of Brigo-Mercurio (book).
- Amin-Jarrow's exact closed-form equation number not checked.
- The Rabinovitch formula details were not read.
- Grzelak-Oosterlee numerical tables (parameters and reference prices) were not extracted; open the MPRA/CWI PDFs to transcribe them.

---

## 5. Convexity adjustments (futures vs FRA, timing / payment delay)

### Takeaway
- Under Hull-White the futures-FRA convexity adjustment is closed-form. QuantLib gives reference values tied to Kirikos-Novak (Risk, 1997).
- Flesaker 1993 gives the Gaussian-HJM futures result.
- OpenGamma's free notes cover futures convexity and payment-delay/in-arrears adjustments.

### Cited Findings
- **Kirikos, G., Novak, D. (1997)**, "Convexity Conundrums", *Risk* magazine, March 1997. No DOI (trade magazine; paywalled or archive only; URL UNVERIFIED).
  - QuantLib `testFuturesConvexityBias` reference values, all with futures quote 94.0, σ = 0.015, t = 5, tolerance 1e-7:

  | T | a | forward |
  |---|---|---|
  | 5.25 | 0.03 | 0.0573037 |
  | 5.25 | 1e-4 | 0.0568627 |
  | 5.25 | 0 | 0.0568611 |
  | 5.001 | 0.03 | 0.0575736 |
  | 5.0 | 0.03 | 0.0575747 |

  Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **Flesaker, B. (1993)**, "Arbitrage free pricing of interest rate futures and forward contracts", *Journal of Futures Markets* 13(1):77-91.
  - Link: https://doi.org/10.1002/fut.3990130108 (paid; DOI verified).
- **OpenGamma research notes** (free; content not read):
  - "My future is not convex" (May 2012): https://quant.opengamma.io/My-Future-Is-Not-Convex-SSRN.pdf
  - "Interest Rate Futures and their Options: Some Pricing Approaches" (Feb 2012): https://quant.opengamma.io/Interest-Rate-Futures-and-Options-OpenGamma.pdf
  - "Deliverable Interest Rate Swap Futures: Pricing in Gaussian HJM Model" (Sep 2012): https://quant.opengamma.io/Swap-Futures2.pdf
  - "Swap and Cap/Floors with Fixing in Arrears or Payment Delay": https://quant.opengamma.io/In-Arrears-and-Payment-Delay-Swaps-and-Caps-OpenGamma.pdf
  - Listing: [OpenGamma quant research](https://strata.opengamma.io/quant_research).

### Inferences
- Tests: the convexity adjustment is 0 when σ = 0 and increases with σ and with T. The a = 0 and a = 1e-4 rows check the Ho-Lee limit continuity (0.0568611 vs 0.0568627).

### Gaps
- Kirikos-Novak's original text was not accessed.
- Piterbarg-Renedo (stochastic-vol convexity) was not verified (the Crossref lookup failed); out of the core scope anyway.

---

## 6. Bond conventions and market-convention guides

### Takeaway
- OpenGamma's free "Interest Rate Instruments and Market Conventions Guide" and "Bond Pricing" note are the openly available convention references for day counts, accrual and settlement.
- AFMA publishes free AUD conventions.

### Cited Findings
- **OpenGamma, "Interest Rate Instruments and Market Conventions Guide"**: https://quant.opengamma.io/Interest-Rate-Instruments-and-Market-Conventions.pdf.
  - The listing shows no date or author.
  - Citations elsewhere mention a 1st edition (April 2012) and a December 2013 / "Edition 2.0" version. Authorship by Henrard is NOT confirmed.
  - Source: [OpenGamma quant research](https://strata.opengamma.io/quant_research).
- **OpenGamma "Bond Pricing"** (Dec 2011): https://quant.opengamma.io/Bond-Pricing-OpenGamma.pdf.
- **OpenGamma "Bill Pricing"** (Jan 2012): https://quant.opengamma.io/Bill-Pricing-OpenGamma.pdf.
- **OpenGamma "Bond Futures: Description and Pricing"**: https://quant.opengamma.io/Bond-Futures-OpenGamma.pdf.
- **AFMA "Interest Rate Derivative Conventions"** (free): https://afma.com.au/standards/market-conventions/Interest%20Rate%20Derivative%20Conventions.pdf.

### Inferences
- Tests: accrued interest under 30/360 vs ACT/ACT ICMA on known coupon periods; a clean + accrued = dirty identity; yield-price round trip; a par bond (coupon = yield) priced at 100 on coupon dates.

### Gaps
- The ISDA 2006 Definitions themselves are paid (ISDA bookstore); no free official copy.
- Specific worked numeric examples inside the OpenGamma guides were not extracted.

---

## 7. Published benchmark tables and calibration references

### Takeaway
- Gurrieri-Nakabayashi-Wong (SSRN 1514192) is the standard Hull-White calibration reference.
- QuantLib's test suite supplies the most directly usable golden values:
  - HW calibration to a 5-swaption diagonal: a ≈ 0.0464, σ ≈ 0.0058.
  - Bermudan swaption tree and FD values.
  - CIR, Vasicek and G2 high-precision ZCB and option values.
- Andersen-Piterbarg and Hull textbook examples are book-only.

### Cited Findings
- **Gurrieri, S., Nakabayashi, M., Wong, T. (2009)**, "Calibration Methods of Hull-White Model", SSRN working paper 1514192 (Mizuho Securities). It covers HW calibration with constant and time-dependent parameters to vanilla instruments, with a Lehman-2008 case study.
  - Free copy (course mirror): https://people.kth.se/~aaurell/Teaching/SF2975_HT17/calibration-hull-white.pdf.
  - SSRN: https://doi.org/10.2139/ssrn.1514192 (DOI verified, year 2009 per Crossref; one secondary source says 2010).
- **QuantLib `testCachedHullWhite`**. Setup: flat 0.04875825; calibration to (1y×5y, 11.48%), (2y×4y, 11.08%), (3y×3y, 10.70%), (4y×2y, 10.21%), (5y×1y, 10.00%) Black vols with the Jamshidian engine.
  - Result: a = 0.0463679, σ = 0.00579831 (non-par coupons), tolerance 1.3e-5.
  - With fixed a = 0.05: σ = 0.00585835.
  - Source: [QuantLib shortratemodels.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/shortratemodels.cpp).
- **QuantLib `bermudanswaption.cpp`**. Setup: HW a = 0.048696, σ = 0.0058904; flat 4.875825%; eval 15 Feb 2002; 1y into 5y payer; nominal 1000; tolerance 1e-4.

  | Strike | Tree, 50 steps (non-par) | FD (non-par) |
  |---|---|---|
  | ITM (0.8 × ATM) | 42.2402 | 42.2111 |
  | ATM | 12.9032 | 12.8879 |
  | OTM (1.2 × ATM) | 2.49758 | 2.44443 |

  - No literature is cited; these are regression values, not independent references.
  - Source: [bermudanswaption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/bermudanswaption.cpp).
- **QuantLib `gaussian1dmodels.cpp`**: the raw file URL on master returned 404 on 2026-12-05 (the file may have been renamed or moved). Contents NOT verified.
- **Andersen, L., Piterbarg, V. (2010)**, *Interest Rate Modeling*, vols 1-3, Atlantic Financial Press. Book-only; ISBN/publisher page UNVERIFIED (no Crossref DOI). Vol 2 covers Gaussian/affine short-rate models and swaption approximations.
- **Hull 11e** is already in the KB (exotics part). Its rates chapters (HW tree example a = 0.1, σ = 0.01) are covered by the same book entry, but the tree values are UNVERIFIED here.

### Inferences
- The QuantLib cached values are regression values from one implementation, not independent analytic references. Two exceptions carry independent high-precision references: the ones the code comments call "60-digit arithmetic" or "40-digit non-central χ²" evaluations.
- Use the regression values with their stated tolerances. Cross-check our own analytic engine before adopting a value as golden.

### Gaps
- Brigo-Mercurio's numerical examples (e.g. G2++ calibration tables) and Andersen-Piterbarg tables were not accessed (books).
- Henrard's 2003 working-paper PDF could not be text-extracted here, so its equation and theorem numbers are unverified.
