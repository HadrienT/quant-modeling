# Multi-asset, quanto and volatility-derivative products: closed forms, approximations, bounds and benchmark tables

Conventions used in these notes:
- **Verification levels.** "DOI verified" means the DOI was returned by the Crossref API for the matching title, authors, journal, volume and pages on 2026-12-05. "URL checked" means the link answered HTTP 200 with the expected document on that date. Anything marked **unverified** comes from memory or from a secondary source and must be checked before it is used as a test oracle.
- **Links.** Each reference lists the free copy first, when one exists, then the paid link (DOI or publisher page).
- **Already in the knowledge base, not proposed again.** These are relevant here but already present: "Prices and Asymptotics for Discrete Variance Swaps" (Bernard & Cui, Applied Mathematical Finance 21(2), 140-173, 2014, arXiv:1305.7092); "Pricing Spread Options under Stochastic Correlation and Jump-Diffusion Models"; Lux-Papapantoleon "Improved Fréchet bounds and model-free pricing of multi-asset options"; "Smoothing the payoff for efficient computation of Basket option prices"; "Fast Correlation Greeks by AAD"; "Operator splitting schemes for the two-asset Merton jump-diffusion model"; Hull 11e exotics; Haug-type examples (partly).
- **QuantLib test suite.** The files were downloaded from `lballabio/QuantLib` master on 2026-12-05. The provenance of each value set is quoted from the comments in those files. There is no `spreadoption.cpp`: the spread tests live in `basketoption.cpp`.

## Exchange and spread options (Margrabe, Kirk, Bjerksund-Stensland, Carmona-Durrleman, Li-Deng-Zhou, benchmarks)

### Takeaway
Margrabe (1978) is the exact closed form for K = 0. Kirk (1995) and Bjerksund-Stensland (2006/2014) are closed-form approximations for K ≠ 0; Bjerksund-Stensland is a lower bound and more accurate than Kirk. Carmona-Durrleman (2003) is the reference review: it proves that their lower-bound approximation is exact when K = 0 (Margrabe), when either spot is 0 (Black-Scholes) and when ρ = -1. Li-Deng-Zhou (2008) is the most accurate closed form. The best golden numbers are the full-precision benchmark set in QuantLib's `testSpreadAndBasketBenchmarks`, derived from Choi (2018), with Haug's (1998) Kirk and exchange tables as secondary checks.

### Cited findings
- **Margrabe, W. (1978).** "The Value of an Option to Exchange One Asset for Another." *Journal of Finance* 33(1), 177-186. DOI 10.1111/j.1540-6261.1978.tb03397.x (verified) — [doi.org](https://doi.org/10.1111/j.1540-6261.1978.tb03397.x). No free copy was found (Wiley paywall).
  - *Gives:* the exact BS price of max(S1 − S2, 0), with σ² = σ1² + σ2² − 2ρσ1σ2. This is BS with S2 as numéraire.
  - *Test it enables:* (a) an exact oracle for MC, PDE and 2D-tree exchange prices. (b) The identity Exchange = BS call with spot S1·e^{-q1T}, strike S2·e^{-q2T}, r = 0 and vol σ. (c) σ1 = σ2 with ρ = 1 gives σ = 0, so the price is the discounted forward intrinsic value.
  - *Reference values:* Haug's Margrabe table. QuantLib `margrabeoption.cpp` uses S1 = 22, S2 = 20, q1 = 0.06, q2 = 0.04, r = 0.10, T = 0.10, σ1 = 0.20, σ2 ∈ {0.15, 0.20, 0.25}, ρ ∈ {−0.5, 0, 0.5}. The prices are 2.125, 2.199, 2.283 / 2.045, 2.091, 2.152 / 1.974, 1.989, 2.019, with deltas, gammas and thetas, at tolerance 1e-3. The source comment says only "data from given article p.52"; the American versions are attributed to Haug. Source: [QuantLib margrabeoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/margrabeoption.cpp). The page number p.52 is not verified against Haug.
- **Kirk, E. (1995).** "Correlation in the Energy Markets." In *Managing Energy Price Risk*, Risk Publications/Enron, pp. 71-78 (**pages unverified**). Book-only; no free copy and no DOI were found (Crossref returned no match).
  - *Gives:* the Kirk approximation, which treats S2 + K as lognormal.
  - *Test it enables:* Kirk equals Margrabe exactly when K = 0.
  - *Reference values:* Haug 1998 pp. 59-60, "Kirk approx. for a european spread option on two futures", as copied in QuantLib `basketoption.cpp`: F1 = 122, F2 = 120, K = 3, r = 0.10, T = 0.1, σ1 = σ2 = 0.20. The prices are ρ = −0.5 → 4.7530, ρ = 0 → 3.7970, ρ = 0.5 → 2.5537, at tolerance 1e-3. Source: [QuantLib basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
  - *Known bias:* Kirk tends to underprice when the strike is close to zero and to overprice when it is further from zero, whereas Bjerksund-Stensland is more precise. Source: [MathWorks, Pricing European and American spread options](https://uk.mathworks.com/help/fininst/pricing-european-and-american-spread-options.html).
- **Bjerksund, P. & Stensland, G. (2014; working paper 2006).** "Closed Form Spread Option Valuation." *Quantitative Finance* 14(10), 1785-1794. DOI 10.1080/14697688.2011.617775 (verified).
  - *Links:* free working paper NHH FOR 2006/20 at [swoba.hhs.se](https://swoba.hhs.se/nhhfms/abs/nhhfms2006_020.htm) (URL checked); SSRN DOI 10.2139/ssrn.1145206 (verified); paid version at [doi.org](https://doi.org/10.1080/14697688.2011.617775).
  - *Gives:* a closed-form **lower bound**, built from a feasible but non-optimal exercise strategy. It is "extremely accurate", well above Kirk, and optimizing the strategy parameters (the Carmona-Durrleman procedure) gives only a marginal improvement. Source: [IDEAS/RePEc abstract](https://ideas.repec.org/a/taf/quantf/v14y2014i10p1785-1794.html).
  - *Test it enables:* (a) BjS ≤ the exact price (from 2D quadrature or PDE). (b) BjS = Margrabe at K = 0. (c) BjS ≥ Kirk-error band.
  - *Related:* QuantLib `testBjerksundStenslandSpreadEngine` uses a reference value computed with PyFENG 0.2.6 (QuantLib comment).
- **Abudurexiti, Hu, Sayit and others (arXiv:2109.05431).** "A note on closed-form spread option valuation under log-normal models." Free: [arXiv:2109.05431](https://arxiv.org/abs/2109.05431) (URL checked). It generalizes the BjS formula and is more accurate for some parameter ranges ([search summary of the arXiv abstract](https://arxiv.org/pdf/2109.05431)). The exact author list and journal publication are **unverified**.
- **Carmona, R. & Durrleman, V. (2003).** "Pricing and Hedging Spread Options." *SIAM Review* 45(4), 627-685. DOI 10.1137/S0036144503424798 (verified).
  - *Links:* free author copy at [carmona.princeton.edu/document/306](https://carmona.princeton.edu/document/306) (URL checked; 51-page PDF with the matching title and abstract); paid version at [doi.org](https://doi.org/10.1137/S0036144503424798).
  - *Gives (verified in the PDF):*
    - Prop. 2: the Bachelier (Gaussian spread) closed form.
    - Prop. 3: Margrabe, K = 0.
    - Prop. 4: the lower bound p̂, the supremum of lower bounds, from Carmona-Durrleman's companion "log-normal model" paper (ref. [5]).
    - **Prop. 5: p̂ equals the true price when K = 0, x1 = 0, x2 = 0 or ρ = −1.** In particular p̂ reduces to Margrabe at K = 0 and to classical Black-Scholes when one leg vanishes.
    - Props. 6-7: a sub-replicating hedge and Greeks.
    - Figures 7-8: surfaces of exact/Bachelier price ratios on a 21×41 (K, ρ) grid.
    - A review of the PDE, Fourier and Kirk methods.
  - *Test it enables:* the four exactness limits of Prop. 5, and Bachelier ≤ exact. The paper says numerical experiments show that Bachelier's price is always smaller.
- **Carmona, R. & Durrleman, V.** "Pricing and Hedging Spread Options in a Log-Normal Model" (companion paper with the bounds). An author-page copy probably exists among the carmona.princeton.edu documents, but **neither the URL nor the venue is verified**.
- **Li, M., Deng, S.-J. & Zhou, J. (2008).** "Closed-Form Approximations for Spread Option Prices and Greeks." *Journal of Derivatives* 15(3), 58-80. DOI 10.3905/jod.2008.702506 (verified).
  - *Links:* free MPRA paper 6994 at [mpra.ub.uni-muenchen.de/6994](https://mpra.ub.uni-muenchen.de/6994/1/MPRA_paper_6994.pdf) (URL checked); SSRN DOI 10.2139/ssrn.952747 (verified); paid version at [doi.org](https://doi.org/10.3905/jod.2008.702506).
  - *Gives:* a closed-form spread price that is more accurate than earlier analytic approximations and more than 100× faster than 1D quadrature, closed-form Greeks, and lower and upper bounds for digital spread options. Source: [MPRA listing](https://mpra.ub.uni-muenchen.de/6994/).
- **Li, M., Zhou, J. & Deng, S.-J. (2010).** "Multi-asset Spread Option Pricing and Hedging." *Quantitative Finance* 10(3), 305-324. DOI 10.1080/14697680802626323 (verified).
  - *Links:* free MPRA paper 8259 at [mpra.ub.uni-muenchen.de/8259](https://mpra.ub.uni-muenchen.de/8259/1/MPRA_paper_8259.pdf) (URL checked, title matches); SSRN DOI 10.2139/ssrn.1025436.
  - *Gives:* the N-asset extension.
  - *Reference values:* the benchmark sets with spots (150, 60, 50) and 11 assets in QuantLib (below), labelled "Deng, Li and Zhou [2008]".
- **Dempster, M.A.H. & Hong, S.S.G. (2002).** "Spread Option Valuation and the Fast Fourier Transform." In *Mathematical Finance — Bachelier Congress 2000*, Springer Finance, pp. 203-220. DOI 10.1007/978-3-662-12429-1_10 (verified) — [doi.org](https://doi.org/10.1007/978-3-662-12429-1_10). No free copy was found.
  - *Gives:* the FFT spread benchmark: S = (100, 96), σ = (0.2, 0.1), q = 0.05, r = 0.1, ρ = 0.5, T = 1, K = 0.4 to 4.0 (see the QuantLib table below).
- **Hurd, T.R. & Zhou, Z. (2010).** "A Fourier Transform Method for Spread Option Pricing." *SIAM Journal on Financial Mathematics* 1, 142-157. DOI 10.1137/090750421 (verified) — [doi.org](https://doi.org/10.1137/090750421). A free arXiv version probably exists, but its id is **unverified**. It reuses the Dempster-Hong benchmark.
- **Lo, C.-F. (2015).** "Pricing Spread Options by the Operator Splitting Method." *Wilmott* 2015, 64-67. DOI 10.1002/wilm.10449 (verified).
  - *Links:* free [SSRN 2429696](https://papers.ssrn.com/sol3/papers.cfm?abstract_id=2429696) (DOI 10.2139/ssrn.2429696 verified); paid version at [doi.org](https://doi.org/10.1002/wilm.10449).
  - *Reference values:* the (110, 90) benchmark sets in QuantLib.
- **QuantLib `testSpreadAndBasketBenchmarks`** (comment: "Benchmark set is derived from ... Jaehyuk Choi, 2018"). Its reference NPVs are given to about 15 significant digits. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
  - *Dempster-Hong / Hurd-Zhou set:* S = (100, 96), σ = (0.2, 0.1), q = (0.05, 0.05), r = 0.1, ρ = 0.5, weights (1, −1), T = 1, K ∈ {0.4, 0.8, …, 4.0}.
    - Puts: 4.86947800209291 … 6.46749708160965.
    - Calls: 8.312460732881519, 8.114993760660171, 7.920819775954081, 7.729932490363331, 7.542323895849758, 7.35798429885716, 7.176902356575362, 6.999065115204262, 6.824458050072985, 6.653065107468672.
  - *Choi [2018] set:* S = (200, 100), σ = (0.15, 0.3), r = q = 0, T = 1, K = 100 call, ρ ∈ {−0.9, −0.7, …, 0.9} → 23.1398673777858619, 21.9077989170003313, 20.5982705317786383, 19.1954201364940467, 17.6770248596142956, 16.0102190445729207, 14.1425869461427691, 11.9804918293938165, 9.32094392217566181, 5.47927202785675949.
  - *Lo [2016] set:* S = (110, 90), σ = (0.3, 0.2), r = 0.05, ρ = 0.6, T ∈ {1..5}, K ∈ {10, 20, 60} calls. First row: 16.1049476565509657, 10.9766115516406035, 1.83123363415313212. A second set uses q = (0.03, 0.02), K = 20 puts and ρ from 0.9 down to −0.9.
  - *Deng-Li-Zhou multi-asset sets:* S = (150, 60, 50), weights (1, −1, −1), r = 0.05, T = 0.25, correlations [[1, .2, .8], [.2, 1, .4], [.8, .4, 1]], K ∈ {30, 35, 40, 45, 50}.
    - σ = 0.3 → 13.5670355467464869, 10.3469714924350296, 7.65022045034505815, 5.48080150445291903, 3.80525160380840344.
    - σ = 0.6 → 20.187167856927644 … 10.9140154840369128.
    - An 11-asset set (one long leg of weight 11 against ten shorts) is also included.
  - *Caveat:* the comment says the set is "derived from" the papers, not copied. The QuantLib values look recomputed at high precision (Choi's quadrature or PDE) and may not reproduce the papers' printed digits.

### Inferences
- The strongest golden set for a spread engine is QuantLib's full-precision Choi/Dempster-Hong/Lo set. Use the printed tables in Haug (Kirk) and in Margrabe's own example only as tolerance-1e-3 checks.
- The Carmona-Durrleman Prop. 5 limits (K = 0, x1 = 0, x2 = 0, ρ = −1) are four cheap exactness tests for any approximate spread engine. The Margrabe limit must hold to machine precision for Kirk, BjS and Li-Deng-Zhou.

### Gaps
- No free copy of Kirk (1995) exists, and its page range is unverified.
- The printed benchmark tables of Li-Deng-Zhou (2008) were not read here. The table numbers in the MPRA PDF still need checking.
- Bjerksund-Stensland's own numerical table was not inspected.
- No exact authors or journal were confirmed for arXiv:2109.05431.

## Rainbow, best-of, worst-of, max/min of two or several assets

### Takeaway
Stulz (1982) gives the exact two-asset call and put on the max or min. Johnson (1987) extends it to n assets with multivariate normal CDFs. Boyle-Tse (1990) gives an algorithm and approximation for the n-asset case. Ouwehand-West (2006) is a change-of-numéraire review that includes best-of-3 and worst-of-3. Rubinstein's Risk article is a practitioner catalogue. The usable golden values are Haug's (1998) Stulz examples and the Oxford (Firth) spreadsheet values reproduced in QuantLib, plus Barraquand-Martineau (1995) Table 2/3 for three-asset max calls.

### Cited findings
- **Stulz, R. (1982).** "Options on the Minimum or the Maximum of Two Risky Assets: Analysis and Applications." *Journal of Financial Economics* 10(2), 161-185. DOI 10.1016/0304-405X(82)90011-3 (verified) — [doi.org](https://doi.org/10.1016/0304-405X(82)90011-3). No free copy was found.
  - *Gives:* closed forms with the bivariate normal CDF.
  - *Test it enables:* QuantLib `testStulzPerfectCorrelation` covers the ρ → 1 limit. With ρ = 1 the bivariate CDF degenerates, and QuantLib checks against one-dimensional integrals. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
- **Johnson, H. (1987).** "Options on the Maximum or the Minimum of Several Assets." *Journal of Financial and Quantitative Analysis* 22(3), 277-283 (start page 277 verified, end page unverified). DOI 10.2307/2330963 (verified) — [doi.org](https://doi.org/10.2307/2330963). JSTOR paywall.
  - *Gives:* n-asset max/min calls via n-variate normal CDFs.
- **Boyle, P. & Tse, Y.K. (1990).** "An Algorithm for Computing Values of Options on the Maximum or Minimum of Several Assets." *Journal of Financial and Quantitative Analysis* 25(2), 215-227 (start page 215 verified). DOI 10.2307/2330825 (verified) — [doi.org](https://doi.org/10.2307/2330825). JSTOR paywall.
- **Ouwehand, P. & West, G. (2006).** "Pricing Rainbow Options." *Wilmott Magazine* 2006(5), 74-80, as cited by Levendis & Maré. Free copy: none confirmed. Wilmott page (paywall): [wilmott.com/?p=1161](https://wilmott.com/?p=1161). The DOI is **unverified**: Crossref returned no match.
  - *Gives:* BS prices of several multi-asset rainbow styles by change of numéraire, including best-of-3 and worst-of-3 calls ([Wilmott abstract](https://wilmott.com/pricing-rainbow-options-wilmott-magazine-article-peter-ouwehand-graeme-west); [Levendis & Maré, SA Statistical Journal](https://www.journals.ac.za/sasj/article/download/5158/3554)).
- **Rubinstein, M. "Somewhere over the rainbow."** *Risk* magazine, Nov. 1991 (**year, volume and pages unverified**; the brief says 1991, some later citations say 1994). Book/magazine only; no DOI was found.
  - *Gives:* a catalogue of two-color rainbow payoffs and their decomposition into Margrabe and Stulz pieces.
- **Barraquand, J. & Martineau, D. (1995).** "Numerical Valuation of High Dimensional Multivariate American Securities." *JFQA* 30(3), 383-405. DOI 10.2307/2331347 (verified) — [doi.org](https://doi.org/10.2307/2331347).
  - *Reference values:* used in QuantLib `testBarraquandThreeValues`, with "Table 2" and "Table 3" quoted in the comments. Three-asset max call with S = 40, r = 0.05, σ = (0.2, 0.3, 0.5), ρ = 0, T = 1: K = 35 → European 8.59, American 8.59; K = 40 → 3.84, 3.84; more rows follow. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
- **Tavella, D. (2002).** *Quantitative Methods in Derivatives Pricing*, Wiley. Book-only.
  - *Reference values:* used in QuantLib `testTavellaValues`. Three-asset American max call with S = K = 100, r = 0.05, T = 3, σ = 0.2, ρ = 0 → 18.082 (QuantLib comment). The publisher/ISBN is **unverified**.
- **QuantLib two-asset Stulz table.** The comment cites "Excel spreadsheet www.maths.ox.ac.uk/~firth/computing/excel.shtml and Haug 1998 pp. 56-58". All rows use K = 100, r = 0.05, T = 1, q = 0 and tolerance 1e-3. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
  - Min-call with S = 100/100, σ = 0.3/0.3: ρ = 0.9, 0.7, 0.5, 0.3, 0.1 → 10.898, 8.483, 6.844, 5.531, 4.413.
  - Max-call with the same inputs → 17.565, 19.980, 21.619, 22.932, 24.049.
  - Min-put → 11.369, 12.856, 13.890, 14.741, 15.485.
  - Max-put → 7.339, 5.853, 4.818, 3.967, 3.223.
  - Haug 1998 p. 58: K = 98, S = (100, 105), q = (0.06, 0.09), r = 0.05, T = 0.5, σ = (0.11, 0.16), ρ = 0.63 → max-call 8.0701, max-put 1.2181.
  - From Haug's VB code with q = 0: min-call 4.8177, max-call 11.6323, min-put 2.0376, max-put 0.5731.

### Inferences
- These two-asset tables pass an exact parity check: call-on-max + call-on-min = call(S1) + call(S2). For example, at ρ = 0.9 with identical assets, 17.565 + 10.898 = 28.463 ≈ 2 × BS(100, 100, 0.05, 0.3, 1) = 2 × 14.231. This lets a test check the table and the engine at the same time.
- With identical assets and ρ = 1, both max and min collapse to the single-asset vanilla. This is the degenerate limit QuantLib tests separately.

### Gaps
- The citation details of Rubinstein's "Somewhere over the rainbow" (year, issue, pages) could not be verified.
- No free copy of Ouwehand-West was found. A UCT/Wits repository copy or the RiskWorx white paper may exist, but none was confirmed.
- Johnson (1987) gives no published numeric table that I could verify.

## Basket options (Gentle, Levy, Milevsky-Posner, Ju, Curran, Deelstra-Liinev-Vanmaele, Brigo et al., degenerate cases)

### Takeaway
Moment matching (Levy two-moment lognormal, Gentle's geometric proxy, Milevsky-Posner's reciprocal gamma, Ju's Taylor expansion, Brigo et al.'s three-moment/shifted approach) and conditioning (Curran; Deelstra-Liinev-Vanmaele with comonotonic bounds) all provide approximations with known accuracy. The golden values come from Krekel-de Kock-Korn-Man (2004), Milevsky-Posner (1998) and Choi (2018), reproduced at full precision in QuantLib's benchmark test.

### Cited findings
- **Gentle, D. (1993).** "Basket Weaving." *Risk* 6(6), 51-52 (**volume, issue and pages unverified**; Crossref has no record). Magazine-only; no DOI.
  - *Gives:* the geometric-average proxy with an adjusted strike.
- **Levy, E. (1992).** "Pricing European Average Rate Currency Options." *Journal of International Money and Finance* 11(5), 474-491. DOI 10.1016/0261-5606(92)90013-N (verified) — [doi.org](https://doi.org/10.1016/0261-5606(92)90013-N).
  - *Gives:* two-moment lognormal matching (written for Asians, used for baskets).
- **Milevsky, M. & Posner, S. (1998).** "A Closed-Form Approximation for Valuing Basket Options." *Journal of Derivatives* 5(4), 54-61. DOI 10.3905/jod.1998.408005 (verified) — [doi.org](https://doi.org/10.3905/jod.1998.408005). No free copy confirmed.
  - *Gives:* reciprocal-gamma and lognormal approximations, with the 7-asset benchmark.
  - *Reference values:* in QuantLib, labelled "Milevsky and Posner [1998], Zhou and Wang [2008]". Seven assets at S = 100, σ = (0.1155, 0.2068, 0.1453, 0.1799, 0.1559, 0.1462, 0.1568), q = (0.0169, 0.0239, 0.0136, 0.0192, 0.0081, 0.0362, 0.0166), r = 0.063, weights (0.10, 0.15, 0.15, 0.05, 0.20, 0.10, 0.25), with the full 7×7 correlation matrix in the file. T ∈ {0.5, 1, 2, 3} and K ∈ {80, 100, 120} calls. T = 0.5 row: 21.6065524428379092, 3.88986167789384707, 0.0238386363683683114; T = 3 row: 28.6992602369071967, 13.7425580125613358, 4.45783894060629216. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
- **Ju, N. (2002).** "Pricing Asian and Basket Options via Taylor Expansion." *Journal of Computational Finance* 5(3), 79-103. DOI 10.21314/JCF.2002.088 (verified) — [doi.org](https://doi.org/10.21314/JCF.2002.088) / [risk.net](https://www.risk.net/journal-of-computational-finance/2160548/pricing-asian-and-basket-options-via-taylor-expansion). No free copy.
  - *Gives:* a lognormal two-moment base plus a Taylor correction up to σ⁶. The author reports it as the most accurate overall among the leading analytic approximations, for short and long maturities. It also flags a mathematical error in a popular Asian method. Source: [Risk.net abstract](https://www.risk.net/journal-of-computational-finance/2160548/pricing-asian-and-basket-options-via-taylor-expansion).
- **Curran, M. (1994).** "Valuing Asian and Portfolio Options by Conditioning on the Geometric Mean Price." *Management Science* 40(12), 1705-1711. DOI 10.1287/mnsc.40.12.1705 (verified) — [doi.org](https://doi.org/10.1287/mnsc.40.12.1705).
- **Deelstra, G., Liinev, J. & Vanmaele, M. (2004).** "Pricing of Arithmetic Basket Options by Conditioning." *Insurance: Mathematics and Economics* 34(1), 55-77. DOI 10.1016/j.insmatheco.2003.11.002 (verified).
  - *Links:* free author copy at [griselda.deelstra.web.ulb.be/publications/DLV.pdf](https://griselda.deelstra.web.ulb.be/publications/DLV.pdf) (URL checked); paid version at [doi.org](https://doi.org/10.1016/j.insmatheco.2003.11.002).
  - *Gives:* the basket price as a stop-loss premium of a sum of dependent lognormals; comonotonic upper bound, conditional lower bound (Curran-type) and moment-matching improvements; extension to Asian baskets. Sources: [KU Leuven record](https://lirias.kuleuven.be/retrieve/563125); [ULB](https://difusion.ulb.ac.be/vufind/Record/ULB-DIPOT:oai:dipot.ulb.ac.be:2013/7600/TOC).
  - *Test it enables:* LB ≤ engine price ≤ comonotonic UB for every parameter set. The two bounds coincide when ρ = 1 and the vols are equal.
- **Brigo, D., Mercurio, F., Rapisarda, F. & Scotti, R. (2004).** "Approximated Moment-Matching Dynamics for Basket-Options Pricing." *Quantitative Finance* 4(1), 1-16 (**journal details unverified**; SSRN 268433).
  - *Links:* free author copy at [ma.imperial.ac.uk/~dbrigo/basketkli.pdf](https://www.ma.imperial.ac.uk/~dbrigo/basketkli.pdf) (URL checked); SSRN DOI 10.2139/ssrn.268433 (unverified).
  - *Gives:* two moment-matching procedures (lognormal and lognormal-mixture or higher-moment), with distances to the true basket distribution measured by Kullback-Leibler and Hellinger. Source: [search summary of the Brigo PDF](https://www.ma.imperial.ac.uk/~dbrigo/basketkli.pdf).
- **Krekel, M., de Kock, J., Korn, R. & Man, T.-K. (2004).** "An Analysis of Pricing Methods for Basket Options." *Wilmott Magazine* 2004(3), 82-89. DOI 10.1002/wilm.42820040318 (verified) — [doi.org](https://doi.org/10.1002/wilm.42820040318). It was reprinted in *The Best of Wilmott 2* (2006), pp. 181-188 ([City Univ. reference list](https://openaccess.city.ac.uk/id/eprint/15729/7/basket_option_qf.pdf)). No free copy.
  - *Gives:* a comparison of Gentle, Levy, Beisser, Ju and MC, with the standard 4-asset test case.
  - *Reference values (QuantLib "Krekel et al [2004], Caldana et al. [2016]"):* four assets, S = 100, w = 0.25, σ = 0.4, ρ = 0.5, r = q = 0, T = 5. Calls K = 50..150 → 54.3101760503818554, 47.4811264983728805, 41.5225192321721579, 36.3517843455707421, 31.8768031971830865, 28.0073695445039341, 24.6605295130931736, 21.7625788671709337, 19.2493294434234272, 17.0655419939919533, 15.1640102889333352. Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
  - ATM correlation sweep with ρ ∈ {−0.1, 0.1, 0.3, 0.5, 0.8, 0.95} → 17.756916333753729, 21.6920964834602223, 25.029299237118412, 28.0073695445038631, 32.0412264523680363, 33.9186874338078042.
  - Heterogeneous-vol cases: σ = (0.05, 0.05, 0.05, 1.0) → 19.4590949762084549; σ = (0.4, 0.4, 0.4, 1.0) → 36.048540687480191; σ = (0.8, 0.8, 0.8, 1.0) put → 56.7772198387342684.
- **Choi, J. (2018).** "Sum of All Black-Scholes-Merton Models: An Efficient Pricing Method for Spread, Basket, and Asian Options." *Journal of Futures Markets* 38(6), 627-644. DOI 10.1002/fut.21909 (verified).
  - *Links:* free [arXiv:1805.03172](https://arxiv.org/abs/1805.03172) (URL checked); SSRN DOI 10.2139/ssrn.2913048; R code at [github.com/PyFE/SumBSM-R](https://github.com/PyFE/SumBSM-R); paid version at [doi.org](https://doi.org/10.1002/fut.21909).
  - *Gives:* "exact" basket, spread and Asian prices as a quadrature of analytic multi-asset BSM prices under one Brownian factor, after rotating the state space. Source: [arXiv abstract via search](https://arxiv.org/abs/1805.03172v1).
  - *Use:* the de facto high-precision oracle that QuantLib's benchmark set is derived from.
- **Bae, Kang and Kim (2011).** Extend Ju's Taylor method to jump-diffusion. *Journal of Futures Markets* 31(9), 830-854 ([RePEc](https://econpapers.repec.org/RePEc:wly:jfutmk:v:31:y:2011:i:9:p:830-854)). The DOI is unverified. This is relevant if the basket is priced under Merton or Kou.

### Inferences
- Degenerate identities to unit-test (standard algebra; no single paper needed):
  - (a) n = 1: the basket equals BS.
  - (b) ρ = 1 and equal vols: the basket is exactly lognormal, so it equals BS with forward Σ wᵢFᵢ. Every moment-matching method (Levy, Ju, Brigo) must be exact here, and the Deelstra bounds collapse.
  - (c) A geometric basket is always exactly lognormal (Gentle's proxy is exact for it).
  - (d) Zero vol: the basket price equals the discounted intrinsic value on forwards.
- The 4-asset Krekel case is internally consistent in QuantLib: ρ = 0.5 at K = 100 gives 28.0073695445039 in both the strike sweep and the correlation sweep. It is a good regression anchor for MC, PDE and analytic engines.

### Gaps
- Ju's (2002) printed tables, the parameter sets that compare Levy, Curran and Ju, were not inspected.
- Gentle (1993) is magazine-only and its citation is unverified.
- The Brigo et al. journal (*Quantitative Finance* 4, 2004?) is unverified. The ID 268433 for the SSRN preprint is confirmed by a secondary indexer only.

## Mountain range products (Himalaya, Everest, Atlas, Annapurna)

### Takeaway
No published closed form or citation-grade benchmark table was found. Quessette's 2002 Risk article and Overhaus et al.'s *Equity Hybrid Derivatives* (2007) describe the products, but I could not confirm any reference values in them. QuantLib's Himalaya and Everest "stored values" are self-generated Sobol MC regression numbers, not literature values.

### Cited findings
- **Quessette, R. (2002).** "New products, new risks." *Risk* magazine. A Risk.net topic page lists an article with that title describing "structured equity products marketed in Europe" and the danger of naive model-based pricing and hedging, but the page shows no author or date ([risk.net topic listing](https://www.risk.net/topics/vega?page=3)). **The author, year, issue and pages are unverified**, and no free copy exists.
- **Overhaus, M., Bermúdez, A., Buehler, H., Ferraris, A., Jordinson, C. & Lamnouar, A. (2007).** *Equity Hybrid Derivatives*. Wiley. DOI 10.1002/9781119201816 (verified as a Wiley book DOI; Crossref lists the online date as 2012) — [doi.org](https://doi.org/10.1002/9781119201816). Book-only. I could not verify whether it publishes reference prices for mountain-range products.
- **QuantLib `himalayaoption.cpp`:** strike 101, Sobol MC with 1023 samples, `storedValue = 5.93632056` at tolerance 1e-8. **QuantLib `everestoption.cpp`:** `storedValue = 0.75784944` at tolerance 1e-8. Neither file cites a source; they are reproducibility values for QuantLib's own MC. Sources: [himalayaoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/himalayaoption.cpp), [everestoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/everestoption.cpp).
- **Jacquier & Slaoui** open their dispersion paper by noting that banks sold worst-of options, Everest and Himalayas, which left them short correlation ([PDF](https://www.ma.imperial.ac.uk/~ajacquie/index_files/Jacquier,%20Slaoui%20-%20Dispersion.pdf)). This motivates correlation trading but gives no prices.

### Inferences
- Mountain-range products should be tested through degenerate reductions, not golden prices:
  - Everest = min(Sᵢ(T)/Sᵢ(0)), so with one asset it is a forward-type payoff and, with a strike, a vanilla.
  - Everest with two assets is a worst-of, exact via Stulz or Margrabe.
  - Himalaya with one asset per period and all assets identical with ρ = 1 reduces to a sum of forward-start payoffs.
  - Atlas with no assets removed reduces to a basket.
- Through these limits the Stulz, Johnson and basket oracles above become mountain-range tests.

### Gaps
- No verified published numeric reference for Himalaya, Everest, Atlas or Annapurna.
- Quessette (2002) is unverified (author, year, pages, content).
- Whether Overhaus et al. contains a numeric table is unknown.

## Quanto options and quanto adjustment under BS

### Takeaway
Under BS the quanto drift adjustment −ρσ_Sσ_X gives closed forms (Reiner 1992; Derman-Karasinski-Wecker 1990), and Haug catalogues fixed-rate quanto, composite, equity-linked FX and quanto-forward variants. The golden values used by QuantLib come from Haug (1998) pp. 105-106: call 5.3280/1.5 = 3.5520 and put 8.1636 from Haug's VBA. The degenerate case ρ = 0 (or σ_X = 0) removes the drift adjustment.

### Cited findings
- **Reiner, E. (1992).** "Quanto Mechanics." *Risk* 5(3), 59-63 (**issue and pages unverified**; Crossref has no record). Magazine-only; no DOI.
- **Derman, E., Karasinski, P. & Wecker, J. (1990).** "Understanding Guaranteed Exchange-Rate Contracts in Foreign Stock Investments." Goldman Sachs Quantitative Strategies Research Notes, 1990 (**the original PDF was not found**). Derman's site has a 2012 blog post on the same topic, "Quantos: Understanding Guaranteed Exchange Rate Contracts": [emanuelderman.com](https://emanuelderman.com/quantos-understanding-guaranteed-exchange-rate-contracts/). Whether it hosts the 1990 note is unverified.
- **Haug, E.G. (1998 1st ed.; 2007 2nd ed.).** *The Complete Guide to Option Pricing Formulas*. McGraw-Hill. The ISBN of the 2nd edition is 978-0-07-138997-6 (**from memory, unverified**). Book-only; the publisher page is to be fetched by hand.
  - *Reference values (quanto):* quoted in QuantLib `quantooption.cpp` as "Option pricing formulas, pag 105-106". Call with K = 105, S = 100, q = 0.04, r = 0.08, T = 0.5, σ = 0.2, foreign rate 0.05, σ_FX = 0.10, ρ = 0.3 → 5.3280/1.5, tolerance 1e-4. The put with the same inputs → 8.1636 ("Haug VBA code"). Source: [quantooption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/quantooption.cpp).
  - The same file also tests forward-start quantos, quanto barriers, double barriers, American quantos and the FDM quanto helper. Those tests check engines against each other, with no cited literature values.

### Inferences
- Under BS, with the asset S in the foreign currency, the quanto forward is F_quanto = S₀·exp((r_f − q − ρσ_Sσ_X)T), where r_f is the foreign rate. The quanto price is the domestic-discounted (r_d) Black-76 price on F_quanto times the fixed FX rate.
  - At ρ = 0 or σ_X = 0 the drift correction vanishes: the price is Black-76 on the foreign forward S₀e^{(r_f − q)T}, discounted at r_d.
  - Test this limit to machine precision on the analytic, MC and PDE engines.
  - This restates the standard quanto adjustment catalogued in Haug's quanto chapter; the equation numbers were not checked.
- Composite option (strike in domestic currency, payoff S·X): it is a BS option on S·X with σ² = σ_S² + σ_X² + 2ρσ_Sσ_X. At σ_X = 0 it reduces to BS on S converted at the spot FX rate.
- Both are standard results catalogued in Haug's quanto chapter. The exact equation numbers are unverified here.

### Gaps
- The Reiner (1992) and DKW (1990) originals were not located online, and their citation details are unverified.
- No published quanto benchmark exists beyond Haug's single example.

## Variance swaps (log-contract replication, discrete monitoring, Heston, jumps)

### Takeaway
DDKZ (1999) is the core reference, verified in the free Goldman PDF. It gives log-contract replication (Eqs. 26-27), the worked replication example of Table 1 (total cost 419.8671 → K_var = (20.467)²), skew approximations (Eqs. 31 and 33) with exact-vs-approximate Tables 2-3, the strike-range truncation (Table 4) and the jump P&L (Table 5). QuantLib's replicating variance swap test reproduces it.
- *Discrete monitoring:* Broadie-Jain (2008) give discrete strikes for BS, Heston, Merton and Bates. Jarrow-Kchia-Larsson-Protter (2013) give conditions for discrete → continuous convergence. Bernard-Cui (2014) is already in the knowledge base.
- *Heston:* Swishchuk (2004) gives the closed form.
- *Jumps:* Carr-Wu (2009) and Carr-Lee (2009) give the jump correction to log-contract replication.

### Cited findings
- **Demeterfi, K., Derman, E., Kamal, M. & Zou, J. (1999).** "More Than You Ever Wanted to Know About Volatility Swaps." Goldman Sachs Quantitative Strategies Research Notes, March 1999, 56 pp. Published as "A Guide to Volatility and Variance Swaps", *Journal of Derivatives* 6(4), 9-32. DOI 10.3905/jod.1999.319129 (verified).
  - *Links:* free [emanuelderman.com/wp-content/uploads/1999/02/gs-volatility_swaps.pdf](https://emanuelderman.com/wp-content/uploads/1999/02/gs-volatility_swaps.pdf) (URL checked, 56-page PDF with the matching title); paid version at [doi.org](https://doi.org/10.3905/jod.1999.319129).
  - *Verified in the PDF:*
    - K_var = (2/T)·E[∫dS/S − ln(S_T/S₀)]. With S* as the boundary between puts and calls: K_var = (2/T)[rT − (S₀e^{rT}/S* − 1) − ln(S*/S₀)] + e^{rT}·Π_CP (the equations labelled near 26-27).
    - **Table 1:** strikes 50-150 at 5-point spacing, ATM vol 20%, vol rising one point per 5-point strike decrease. Total option cost Π_CP = 419.8671, so K_var = (20.467)².
    - **Figure 5:** as ΔK → 0 the flat-vol 20% fair variance → 400 (= 20²); with the skew → about 402.
    - **Eq. 31** (skew linear in strike): K_var ≈ Σ₀²(1 + 3Tb² + …).
    - **Table 2** (Σ₀ = 30%, S = 100, r = 5%, q = 0, strikes 10..200 at one-point spacing), exact vs approximate fair vol. b = 0: (30.01)², (30.00)² at 3M and (29.97)², (30.00)² at 1Y. b = 0.3: (30.65)², (30.99)² at 3M and (32.33)², (33.81)² at 1Y.
    - **Eq. 33** (skew linear in delta): K_var ≈ Σ₀²(1 + (1/√π)·b√T + (1/12)·(b²/Σ₀²) + …).
    - **Table 3:** for example b = 0.3 gives (32.64)², (32.93)² at 3M and (34.06)², (34.06)² at 1Y.
    - **Table 4:** narrow (75-125%) vs wide (50-200%) strike range at a flat 25% vol, r = 5%.
    - **Table 5:** P&L due to jumps.
  - These come from [DDKZ PDF](https://emanuelderman.com/wp-content/uploads/1999/02/gs-volatility_swaps.pdf). The extraction mangled some table layout; the cells were read as listed, so recheck them against the PDF before hard-coding.
  - *QuantLib `varianceswaps.cpp`* uses the DDKZ example with "maturity t corrected from 0.25 to 0.246575 (Jan 1 – Apr 1 1999)". Inputs: long, varStrike 0.04, nominal 50000, S = 100, q = 0, r = 0.05, σ_ATM = 0.20, puts 50..100 and calls 100..135+ with a vol of 0.30 − 0.01 per 5 points. Result 0.04189, tolerance 1e-4. The MC test expects exactly σ² = 0.04 for a term-structure vol curve. Source: [varianceswaps.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/varianceswaps.cpp).
- **Carr, P. & Madan, D. (1998).** "Towards a Theory of Volatility Trading." In Jarrow (ed.), *Volatility: New Estimation Techniques for Pricing Derivatives*, Risk Books, pp. 417-427 (**first venue and pages unverified**). Reprinted in *Option Pricing, Interest Rates and Risk Management* (Handbooks in Mathematical Finance), Cambridge UP, 2001, pp. 458-476. DOI 10.1017/CBO9780511569708.013 (verified).
  - *Links:* free copy (unofficial host) at [next-finance.net](https://www.next-finance.net/IMG/pdf/Towardsvoltrading.pdf); paid version at [doi.org](https://doi.org/10.1017/CBO9780511569708.013).
  - *Gives:* the spanning formula f(S_T) = f(F) + f′(F)(S_T − F) + ∫ f″(K)·(option payoffs) dK, and log-contract replication of variance.
- **Carr, P. & Lee, R. (2009).** "Volatility Derivatives." *Annual Review of Financial Economics* 1, 319-339. DOI 10.1146/annurev.financial.050808.114304 (verified).
  - *Links:* free SSRN 1599422 at [papers.ssrn.com](https://papers.ssrn.com/abstract=1599422) (SSRN blocks automated fetches; the listing was seen in search results); paid version at [doi.org](https://doi.org/10.1146/annurev.financial.050808.114304).
  - *Gives:* a market overview, a literature survey and proofs of the fundamental variance and volatility swap results ([SSRN abstract](https://papers.ssrn.com/abstract=1599422)).
- **Broadie, M. & Jain, A. (2008).** "The Effect of Jumps and Discrete Sampling on Volatility and Variance Swaps." *International Journal of Theoretical and Applied Finance* 11(8), 761-797. DOI 10.1142/S0219024908005032 (verified).
  - *Links:* free copy is the Columbia Business School research page ([business.columbia.edu](https://business.columbia.edu/faculty/research/effect-jumps-and-discrete-sampling-volatility-and-variance-swaps); full-text availability unverified); paid version at [doi.org](https://doi.org/10.1142/S0219024908005032).
  - *Gives:* fair **discrete** variance strikes and volatility strikes in BS, Heston, Merton JD and Bates-Scott. For realistic contracts the discrete-sampling effect is small and the jump effect significant; the convexity-correction formula can be poor with jumps. Source: [IDEAS abstract](https://ideas.repec.org/a/wsi/ijtafx/v11y2008i08ns0219024908005032.html).
  - The benchmark table numbers were not verified; the paper does contain numeric tables of strikes per model.
- **Jarrow, R., Kchia, Y., Larsson, M. & Protter, P. (2013).** "Discretely Sampled Variance and Volatility Swaps versus their Continuous Approximations." *Finance and Stochastics* 17(2), 305-324. DOI 10.1007/s00780-012-0183-2 (verified).
  - *Links:* free [arXiv:1103.1374](https://arxiv.org/abs/1103.1374) (URL checked); paid version at [doi.org](https://doi.org/10.1007/s00780-012-0183-2).
  - *Gives:* conditions for finiteness of discrete swap values, counter-examples where they do not exist, and sufficient conditions for discrete → continuous convergence. Their Thm 3.8 is extended to the 3/2 model in [arXiv:1310.0099](https://arxiv.org/abs/1310.0099).
- **Swishchuk, A. (2004).** "Modeling of Variance and Volatility Swaps for Financial Markets with Stochastic Volatilities." *Wilmott Magazine*, Sept. 2004, pp. 64-72 or 64-73 (the citation varies: [Springer chapter citing it](https://rd.springer.com/chapter/10.1007/978-3-319-32408-1_5)). The DOI is **unverified**. Free copy: none confirmed. A related book is *Modeling and Pricing of Swaps for Financial and Energy Markets with Stochastic Volatilities* (World Scientific, 2013), with chapter DOIs 10.1142/9789814440134_00xx (verified for chapters 13 and 17).
  - *Gives:* the Heston variance swap closed form with a probabilistic approach, an approximate volatility swap value, and an S&P/TSX 60 numerical example.
- **Carr, P. & Wu, L. (2009).** "Variance Risk Premiums." *Review of Financial Studies* 22(3), 1311-1341. DOI 10.1093/rfs/hhn038 (verified).
  - *Links:* free SSRN 577222 (DOI 10.2139/ssrn.577222 verified); paid version at [doi.org](https://doi.org/10.1093/rfs/hhn038).
  - *Gives:* a synthetic variance swap from options; with jumps, the log-contract value differs from expected quadratic variation by a jump term. They bound the approximation error.
- **Carr, P. & Wu, L. (2006).** "A Tale of Two Indices." *Journal of Derivatives* 13(3), 13-29. DOI 10.3905/jod.2006.616865 (verified); SSRN DOI 10.2139/ssrn.871729.
  - *Gives:* the VIX/VXO methodology and the link between the log contract and the variance swap rate.
- **Bernard & Cui (2014)** is already in the knowledge base. It gives explicit discrete variance swap strikes in Heston, Hull-White and Schöbel-Zhu, improving Broadie-Jain for Heston ([arXiv:1305.7092](https://arxiv.org/abs/1305.7092)).

### Inferences
- Unit tests:
  - BS flat vol: continuous K_var = σ² exactly. The QuantLib MC test checks K_var = v² for any vol term structure; DDKZ Fig. 5 shows 400 at ΔK → 0.
  - Replication-engine convergence: K_var(ΔK) decreases towards σ² as ΔK → 0, over-estimating at finite ΔK (DDKZ Appendix A claim).
  - DDKZ Table 1 reproduction: 419.8671 → 0.04189 (with the QuantLib maturity correction).
  - DDKZ Tables 2-3 at a two-decimal tolerance on vol.
  - Heston continuous strike: K_var = θ + (v₀ − θ)(1 − e^{−κT})/(κT). This is standard, given by Swishchuk (2004) and Broadie-Jain (2008); the exact equation number is unverified.
  - Merton JD continuous quadratic variation: σ² + λ(μ_J² + δ_J²). Broadie-Jain; unverified equation number.
  - Discrete → continuous convergence as the number of sampling dates N → ∞ (Jarrow et al.).

### Gaps
- No free full text of Broadie-Jain was confirmed (typeset.io returned 403), and their table numbers and values were not read.
- The pagination and DOI of Swishchuk (2004) are unverified.
- The first-publication venue of Carr-Madan (1998) is unverified.

## Volatility swaps (convexity adjustment, Carr-Lee bounds, Heston)

### Takeaway
Brockhaus-Long (2000) give the second-order convexity adjustment E[√V] ≈ √E[V] − Var[V]/(8·E[V]^{3/2}). Carr-Lee prove observable model-free bounds (verified Prop. 6.1): √(2π)/S₀ · E(S_T − S₀)⁺ ≤ IV₀ ≤ VOL₀ ≤ VAR₀ = √(−2E log(S_T/S₀)). Broadie-Jain (2008) give Heston, Merton and Bates volatility strikes and show the convexity formula fails with jumps.

### Cited findings
- **Brockhaus, O. & Long, D. (2000).** "Volatility Swaps Made Simple." *Risk* 13(1), 92-95 (**issue and pages unverified**; Crossref has no record). Magazine-only.
- **Carr, P. & Lee, R. (2009 version).** "Robust Replication of Volatility Derivatives." Working paper, version of May 31, 2009, 43 pp. SSRN DOI 10.2139/ssrn.1108429 (verified as SSRN 2008).
  - *Links:* free copy at [ma.imperial.ac.uk/~ajacquie/.../CarrLee.pdf](https://www.ma.imperial.ac.uk/~ajacquie/IC_AMDP/IC_AMDP_Docs/Literature/Projects/CarrLee.pdf) (URL checked; the title and version date were read from the PDF).
  - *Gives (verified in the PDF):*
    - **Prop. 6.1:** the bounds chain above. Inequalities (a) and (c) hold without the independence assumption (I). (a) uses the near-linearity and concavity of the ATM BS formula in σ; (c) holds because variance swaps model-independently super-replicate the volatility swap.
    - Prop. 4.1: a mixing formula under correlated SV.
    - Props. 5.1-5.11: pricing and replication of exponential variance payoffs, including correlation-immune versions.
  - A follow-up appeared later: Carr, Lee & Lorig (2021), "Robust replication of volatility and hybrid derivatives on jump diffusions", *Mathematical Finance* 31, 1394-1422. DOI 10.1111/mafi.12327 (verified).
- **Broadie & Jain (2008).** See the variance swap section: fair discrete volatility strikes in BS, Heston, Merton and Bates; the convexity correction may not approximate fair volatility strikes well with jumps ([IDEAS](https://ideas.repec.org/a/wsi/ijtafx/v11y2008i08ns0219024908005032.html)).
- **DDKZ (1999)** also show that a volatility swap is replicated by dynamically trading variance swaps, so its value depends on the volatility of volatility ([RealVol summary](https://www.realvol.com/volatilityblog/?p=516)).
- **Bossu, S. (2014).** *Advanced Equity Derivatives: Volatility and Correlation*. Wiley. DOI 10.1002/9781118835364 (verified); chapter 5, "Volatility Derivatives", pp. 59-72 (DOI 10.1002/9781118835364.ch5). Book-only.

### Inferences
- Tests:
  - BS: VOL₀ = σ exactly, and all of Carr-Lee's (a)-(c) collapse to σ up to the ATM-linearity error in (a).
  - In any SV model the engine's VOL₀ must lie in [ATM IV, √K_var]. This is a model-free bound test that needs no reference price.
  - Heston: VOL₀ ≤ √K_var^{Heston}, and the Brockhaus-Long second-order formula should approach the MC value as vol-of-vol → 0.

### Gaps
- Brockhaus-Long (2000) was not located; its formula is stated from standard literature and the citation is unverified.
- The published journal venue of Carr-Lee's "Robust Replication" (beyond SSRN) is unverified.

## Dispersion and correlation swaps (implied correlation, Bossu, Jacquier-Slaoui)

### Takeaway
The implied-correlation identity is ρ_imp = (σ_I² − Σwᵢ²σᵢ²) / (Σ_{i≠j} wᵢwⱼσᵢσⱼ), with Bossu's proxy ρ ≈ σ_I²/(Σwᵢσᵢ)² (verified in Jacquier-Slaoui §3.1). Bossu (2005) prices correlation swaps in a toy model: the fair strike is approximately an implied-correlation measure, hedged with variance dispersion. Jacquier-Slaoui attribute the gap between the correlation swap strike and dispersion-implied correlation to volga effects.

### Cited findings
- **Jacquier, A. & Slaoui, S. (2010; SSRN 2007).** "Variance Dispersion and Correlation Swaps." Free: [arXiv:1004.0125](https://arxiv.org/abs/1004.0125) (URL checked, title matches) and [Imperial PDF](https://www.ma.imperial.ac.uk/~ajacquie/index_files/Jacquier,%20Slaoui%20-%20Dispersion.pdf) (URL checked, 14 pp.). SSRN DOI 10.2139/ssrn.998924 (verified). A journal version is **unverified**.
  - *Gives (verified in the PDF):*
    - §3.1: index variance σ_I² = Σwᵢ²σᵢ² + Σ_{i≠j} wᵢwⱼσᵢσⱼρᵢⱼ, the implied-correlation definition, and Bossu's proxy (Σwᵢσᵢ)^{-2}·σ_I² when Σwᵢσᵢ² is negligible.
    - §3.2: correlation swap payoff and the realized-correlation approximation.
    - §4: the delta-hedged P&L of dispersion trades.
    - §5: an analytical formula for the spread between the correlation swap strike and dispersion-implied correlation, with gamma and total P&L.
- **Bossu, S. (2005).** "Arbitrage Pricing of Equity Correlation Swaps." JPMorgan Equity Derivatives report. Free (unofficial): [Scribd copy](https://www.scribd.com/doc/59221637/CorrelSwapPricing). No DOI.
  - *Gives:* a toy model for tradable variance; the fair correlation swap strike is approximately a particular implied-correlation measure; the hedge is dynamic trading of variance dispersions ([summary via TU Delft thesis and search](https://repository.tudelft.nl/record/uuid:a43d3aa4-e824-4145-aa18-3759be4f218a)).
- **Bossu, S. (2007).** "A New Approach for Modelling and Pricing Correlation Swaps." Dresdner Kleinwort working paper (**unverified**; no copy located).
- **Draijer, M. (TU Delft, MSc thesis).** "Valuation and Hedging of Correlation Swaps." Free at [repository.tudelft.nl](https://repository.tudelft.nl/record/uuid:a43d3aa4-e824-4145-aa18-3759be4f218a). It derives a PDE for the correlation swap from a hedged portfolio and confirms that Bossu's formula is the no-arbitrage price within the toy model.
- **Bossu (2014), *Advanced Equity Derivatives*** (Wiley, DOI 10.1002/9781118835364, verified) covers correlation and dispersion at book level.
- **arXiv:2510.20047,** "Pricing Generalized Dispersion Swap for Multi-Asset Stochastic Volatility Models" ([arXiv](https://arxiv.org/pdf/2510.20047)), is a recent candidate. Its authors and content were not verified.

### Inferences
- Identity tests (pure algebra, no model needed):
  - All ρᵢⱼ = ρ: ρ_imp = ρ.
  - ρ = 1: σ_I = Σwᵢσᵢ, so ρ_imp = Bossu proxy = 1.
  - n = 1: undefined, so guard it.
  - The proxy ≥ ρ_imp-type relation depends on Σwᵢσᵢ². Test that the proxy → ρ_imp as n grows with equal weights.
- Dispersion swap in multi-asset BS with constant correlation: the index variance strike equals σ_I² from the formula above, and the component variance strikes are σᵢ². The dispersion payoff value is then deterministic and can be tested against MC.

### Gaps
- The Bossu (2007) paper and an official host for the 2005 report were not found.
- No published numeric benchmark table for correlation swaps was found.

## Multi-asset BS degenerate identities (n assets with correlation 1, one asset, zero vol)

### Takeaway
No single paper is needed. These limits follow from the closed forms above and are partly encoded in QuantLib, which tests `testStulzPerfectCorrelation`, the Pearson and Gaussian-copula spread engines' "Exchange option (K = 0): should match Bjerksund-Stensland/Margrabe" and "VanillaLimit", and `testNdimPDEvs2dimPDE`. They give machine-precision tests with no oracle data.

### Cited findings
- QuantLib's tests include:
  - `testStulzPerfectCorrelation` (ρ = 1 limit against one-dimensional integrals).
  - `testPearsonSpreadEngineVanillaLimit`.
  - Pearson and Gaussian-copula cases where the exchange option (K = 0) "should match Bjerksund-Stensland" or "Margrabe".
  - `testNdimPDEvs2dimPDE` and `testNdimPDEinDifferentDims`.
  - Source: [basketoption.cpp](https://github.com/lballabio/QuantLib/blob/master/test-suite/basketoption.cpp).
- Carmona-Durrleman Prop. 5: the spread lower bound is exact at K = 0, at x₁ = 0 or x₂ = 0 (reducing to BS) and at ρ = −1 ([PDF](https://carmona.princeton.edu/document/306)).
- Carr-Lee Prop. 6.1: the volatility swap bounds collapse to σ in BS ([PDF](https://www.ma.imperial.ac.uk/~ajacquie/IC_AMDP/IC_AMDP_Docs/Literature/Projects/CarrLee.pdf)).
- DDKZ Fig. 5: replicated fair variance → σ² as ΔK → 0 at flat vol ([PDF](https://emanuelderman.com/wp-content/uploads/1999/02/gs-volatility_swaps.pdf)).

### Inferences
These are standard derivations, to be implemented as property tests:
1. **One asset:** basket, rainbow, Everest or Atlas = BS vanilla; spread with S₂ = 0 = BS call; exchange with S₂ = cash = BS.
2. **n assets, ρ = 1, equal σ:** basket = BS on Σwᵢfᵢ; max/min = vanilla on the asset with the largest/smallest forward; exchange vol σ = 0.
3. **n assets, ρ = 1, unequal σ:** the payoff is a function of one Brownian motion, so the price is a 1D Gaussian integral (QuantLib's Stulz ρ = 1 approach).
4. **Zero vol:** every product = discounted payoff on forwards; variance swap fair strike = 0; quanto adjustment vanishes.
5. **Parities:** max + min = S₁ + S₂; C_max + C_min = C₁ + C₂; P_max − C_max = Ke^{−rT} − (forward value of max), and similarly for min; exchange(S₁, S₂) − exchange(S₂, S₁) = S₁e^{−q₁T} − S₂e^{−q₂T}.
6. **Quanto ρ = 0 / σ_X = 0:** quanto = BS with domestic discounting and the yield adjusted by the rate differential only.
7. **ρ = −1 for two assets:** spread lower bound exact (Carmona-Durrleman Prop. 5).

### Gaps
- No single published paper collects these multi-asset BS limits as a test list. Each limit is a direct consequence of the closed forms cited above.
