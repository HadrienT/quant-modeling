# WP 37 — Market risk capital: the FRTB standardised approach

| | |
|---|---|
| **Status** | *Done* (2027-01-02; #816 closed). Lot 1 delivered: the sensitivities-based method (delta, vega, curvature) from given sensitivities, for interest rates, non-securitisation credit spreads, equities, commodities and foreign exchange, under Basel and the CRR, with its Python binding, a second implementation and the comparison with the EBA's 2025 exercise. Lot 2 delivered: sensitivities and curvature losses from the trades, by the adjoint, compared with the banks on 54 of the EBA's 105 instruments (§10). Lot 3 delivered: the default risk charge of non-securitisations and the residual risk add-on (§11). These three lots were reviewed independently. The UK and US rule sets of lot 5 delivered, for all of the above, read twice from the official texts (§12), then the route, the audit event with its replay, and the page, hidden from visitors (§13). Lot 4 delivered in the library and its binding, for the five texts: securitisations, with the banking book's weights they need, and the look-through of indices and funds (§14); read a second time from the texts by an agent that had not seen the checks of the first, with no published figure to compare. No route or page uses it. Lot 6 delivered: 40 more of the EBA's instruments, their combinations and the aggregated portfolios; 122 of 151 portfolios agree with the banks, each of the others has its cause, whole or in part, or is said to be unexplained (§15). The maintainer saw the page work on the production data on 2 January 2027; it now says what it computes, where its inputs come from and how far it was checked (§13). Left open, without an issue: the two gaps without a cause. |
| **Depends on** | nothing in this repository for lot 1; WP 17 (AAD) and the pricers for lot 2 |
| **Unlocks** | a capital figure for a portfolio of the site; the cost of capital of a hedge; the UK and US variants as data |

## 1. Why

A trading desk is charged capital on its sensitivities. The rule is public, long, and full of details that are easy to misread, so an implementation is only worth what it was checked against. Three checks are used here: hand calculations from the paragraphs, a second implementation written from the text without seeing the first, and the charges the banks themselves reported to the European Banking Authority on common portfolios.

## 2. Scope of lot 1

In: the sensitivities-based method (SBM) from **given** net sensitivities and curvature results; five risk classes; the three correlation scenarios; the rule sets `BASEL`, `EU` and `EU_RELIEF`, joined by `UK` and `US` (§12).

Out of lot 1: credit spread risk of securitisations (`CSR_SEC_NON_CTP`, `CSR_SEC_CTP`: lot 4, §14); and, refused by name (`risk_class_from_name`), the default risk charge (`DRC`, MAR22) and the residual risk add-on (`RRAO`, MAR23), which are separate calculations (lot 3, §11). The result is therefore a part of the standardised approach, never the whole of it.

Also out: computing the sensitivities and assigning them to the prescribed tenors (lot 2, §10; the aggregation refuses a tenor that is not prescribed); look-through of indices and funds (MAR21.31 to 21.38, Art. 325i and 325j: lot 4, §14); the multiplier of Art. 495v; any API route or page.

| Piece | Where |
|---|---|
| Parameters, one `RuleSet` per text | `include/quantModeling/risk/regulatory/frtb_sbm_rules.hpp`, `src/risk/regulatory/frtb_sbm_rules.cpp` |
| Aggregation | `include/quantModeling/risk/regulatory/frtb_sbm.hpp`, `src/risk/regulatory/frtb_sbm.cpp` |
| Binding `frtb_sbm_capital`, `frtb_curvature_risk_weight` | `bindings/python/bind_frtb.cpp` |
| Hand cases and properties | `tests/testFrtbSbm.cpp` |
| Second implementation and comparison | `api/tests/frtb_reference.py`, `api/tests/test_frtb_reference.py` |
| EBA portfolios and published results | `api/tests/data/frtb_eba_2025.json`, `api/tests/test_frtb_eba.py` |

**Sources.** Basel framework, MAR21, version in force from 2023-01-01. Regulation (EU) No 575/2013 (CRR) as consolidated on 2026-06-26, Art. 325c to 325ay. Delegated Regulation (EU) 2022/2058 (liquid currencies, Annex I; liquid pairs, Annex II). Delegated Regulation (EU) 2026/1221 (relief from 2027-01-01 to 2029-12-31). Every number in `frtb_sbm_rules.cpp` has its paragraph next to it.

## 3. The formulas

**Delta and vega**, per risk class (MAR21.4; Art. 325f). Net sensitivity $s_k$ to each prescribed factor, weighted:

$$WS_k = RW_k\, s_k, \qquad K_b = \sqrt{\max\Big(0, \sum_k WS_k^2 + \sum_k\sum_{l\ne k}\rho_{kl} WS_k WS_l\Big)}$$

$$\text{charge} = \sqrt{\sum_b K_b^2 + \sum_b\sum_{c\ne b}\gamma_{bc} S_b S_c}, \qquad S_b = \sum_k WS_k$$

When the sum under the last root is negative, $S_b = \max(\min(\sum_k WS_k, K_b), -K_b)$ in every bucket (MAR21.4(5)(b)).

**Curvature** (MAR21.5; Art. 325g). For each factor, with $s_k$ the delta and $RW$ the curvature weight, a loss counted positive:

$$CVR_k^\pm = -\sum_i \big(V_i(x_k^{\pm}) - V_i(x_k) \mp RW\, s_{ik}\big)$$

$$K_b^\pm = \sqrt{\max\Big(0, \sum_k \max(CVR_k^\pm,0)^2 + \sum_k\sum_{l\ne k}\rho_{kl}\, CVR_k^\pm CVR_l^\pm\, \psi(CVR_k^\pm, CVR_l^\pm)\Big)}$$

$K_b = \max(K_b^+, K_b^-)$, $S_b$ is the sum of the $CVR_k$ of the side chosen, and on a tie the side with the larger sum is chosen. $\psi$ is 0 when both arguments are negative and 1 otherwise; it also applies to $(S_b, S_c)$ across buckets, where the sum is floored at 0. $\rho$ and $\gamma$ are the squares of the delta ones (MAR21.100, 21.101; Art. 325ay(5)); the shock is the highest delta weight of the bucket (MAR21.98, 21.99).

**"Other sector" buckets** (MAR21.56, 21.79): the absolute values add up for delta and vega, the positive parts for curvature, and no diversification with the other buckets.

**Scenarios** (MAR21.6, 21.7; Art. 325h). Everything is computed with the prescribed correlations, with $\min(1.25\rho, 1)$ and with $\max(2\rho-1, 0.75\rho)$, squared first for curvature. The charges of the classes and of the three measures add up within a scenario and the requirement is the largest of the three totals, times 0.9 under Art. 495s(1).

### Factors and correlations

| Class | A factor is | Inside a bucket | Between buckets |
|---|---|---|---|
| Interest rates (MAR21.8, 21.39-21.50; Art. 325l, 325ae-325ag) | currency; curve × 10 tenors, inflation, cross-currency basis | $\max(e^{-0.03\lvert T_k-T_l\rvert/\min(T_k,T_l)}, 40\%)$, × 99.90 % between curves; inflation 40 %; basis 0 % | 50 %; 80 % between the euro and an ERM II currency with a narrow band |
| Credit spreads (MAR21.9, 21.51-21.57; Art. 325m, 325ah-325aj) | bucket; issuer × 5 tenors × bond or CDS curve | issuer 35 % (80 % for indices) × tenor 65 % × basis 99.90 % | sector table × 50 % between two credit qualities |
| Equities (MAR21.12, 21.71-21.80; Art. 325o, 325ap-325ar) | bucket; issuer × spot or repo | 15, 25, 7.5, 12.5 or 80 % × 99.90 % | 15 %, 45 % with an index, 75 % between indices |
| Commodities (MAR21.13, 21.81-21.85; Art. 325p, 325as-325au) | bucket; commodity × 11 tenors × location | by bucket × 99 % × 99.90 % | 20 %, 0 % with bucket 11 |
| Foreign exchange (MAR21.14, 21.86-21.89; Art. 325q, 325av, 325aw) | currency against the reporting one | one factor | 60 % |
| Vega (MAR21.90-21.95; Art. 325ax, 325ay) | the class's names × 5 option maturities (rates: × 5 residual maturities) | delta correlation of the names × $e^{-0.01\lvert T_k-T_l\rvert/\min}$ (rates: the two maturity terms only) | as delta |

## 4. Where Basel and the CRR differ

| | Basel | CRR |
|---|---|---|
| Tenor correlations of rates | Table 2, rounded to 0.1 % (MAR21.46) | the formula (Art. 325af(2)) |
| Several inflation curves of a currency | 99.90 % (MAR21.47 FAQ1) | one net factor (Art. 325l(5)) |
| Weights divided by √2 for liquid currencies | at the bank's discretion (MAR21.44, 21.88): taken | mandatory (Art. 325ae(3), 325av(4)), with twelve more pairs |
| ERM II | none | Art. 325av(2)-(3), 325ag(2), 325bd(5a) |
| Credit buckets | 18 | 20: Member States' sovereigns apart (bucket 2), covered bonds split (9 and 10) |
| Rating factor with an index bucket | none (MAR21.57(1)) | 50 % when the qualities differ (Art. 325aj(c), (d)) |
| Carbon | in bucket 3, 60 % | bucket 3a (EU ETS) 40 %, 3b 60 % |
| Relief, 2027-01-01 to 2029-12-31 | none | requirement × 0.9; EU ETS tenors at 99 % / 99.1 %. The engine takes no date: `EU_RELIEF` returns the two bounds and the caller chooses |

The UK and US texts are in §12.

## 5. Readings

Passages that can be read in more than one way, and what the code does. None was chosen to fit a published figure, except reading 3, which follows the banks by decision.

1. **A bond against a CDS of one issuer, CRR: settled.** Art. 325m(1) defines one factor per issuer and tenor, Art. 325ai(1) a 99.90 % correlation between two curves. EBA Q&A 2023_6746 (final, 16 June 2023) answers: two curves at 99.90 % for delta, one curve specific to the issuer for curvature. The code does both. The second implementation had read Art. 325m(1) alone and netted them; its default follows the Q&A since.
2. **Vega of inflation and of the basis, CRR.** Art. 325l(7) lists the implied volatilities of risk-free rates only; Art. 325l(1) counts inflation and basis among the class's factors and MAR21.8 FAQ4 charges them. Taken: charged in both rule sets. The EBA's portfolios 40, 41 and 45 contain such vegas and the banks charge them.
3. **Correlation of that vega with the vega of yields.** MAR21.93 gives rates the product of an option-maturity and a residual-maturity term, and no delta correlation; MAR21.94 brings the delta correlation in for the other classes only. These vegas have no residual maturity, so by the letter only the option term is left. Most banks apply the delta correlations as well, 40 % for inflation and 0 % for the basis (§7). **The maintainer decided on 2026-12-23 to follow the banks**, knowing that it moves the match with the EBA's medians from 374 to 378 of 393: this is a market practice, not an argument from the text. It follows that a basis over the dollar and one over the euro do not offset in vega either, as in delta (MAR21.49); no published row tests that. The letter stays as an option, `VegaRules::girr_delta_correlation = false` (`girr_vega_delta_correlation=False` in Python).
4. **The rating factor and the index buckets, CRR.** Taken as Art. 325aj(c) and (d) are written: bucket 19 counts as steps 1 to 3, bucket 20 as 4 to 6. The banks are split three ways (§7).
5. **CRR bucket 9** has no credit quality in Table 4. Read as steps 1 to 3, since bucket 13 takes the covered bonds of steps 4 to 6.
6. **CRR buckets 3a and 3b** have no row in Table 10 of Art. 325at(3), whose row 3 is still "electricity and carbon trading": 40 % within, 20 % between them.
7. **A zero commodity maturity, CRR.** Art. 325p(2) starts at 0.25 years, Annex X of the benchmarking standards uses 0: accepted.
8. **A negative sum after the alternative $S_b$.** The texts give no value. It happens because the prescribed $\gamma$ are not positive semi-definite: the smallest eigenvalue is -0.22 for Basel credit (prescribed scenario), -0.53, -0.13 and -0.23 in the high scenario for Basel credit, CRR credit and equity. Two index buckets long 2 each against the ten sector buckets short 1 each is enough. The charge is then taken as 0, and `floored` says so in the result, per class, measure and scenario. In the low scenario all the matrices are positive semi-definite, so it is not affected and still bounds the requirement from below.
9. **ERM II.** The CRR names neither the currencies nor their bands: they are an input (`erm2_bands`). Default: the Danish krone, ±2.25 % (ECB, Economic Bulletin 8/2020). Bulgaria joined the euro area on 2026-01-01.
10. **Repo against repo in an index bucket, CRR.** Art. 325aq(3) sends two repo sensitivities of one bucket to points (a) to (d) of paragraph 2, i.e. buckets 1 to 10, and says nothing of buckets 12 and 13. Taken: 80 %, as between two spots there and as Basel (MAR21.78).
11. **Several inflation curves of a currency, Basel.** MAR21.8(2)(a) aggregates "all inflation risks for a currency" to one number by simple sum; MAR21.47 FAQ1 gives 99.90 % between two inflation curves. Taken: the FAQ, the more specific, hence two factors. The CRR has one factor (Art. 325l(5)).

## 6. Independent check

`frtb_reference.py` was written by a separate agent given only the texts, before the C++ existed. On 12,000 random portfolios (4,000 per rule set) and 340,000 class charges, in all three scenarios, the two agree to $8\cdot10^{-16}$ of the gross size of the class; the alternative $S_b$ was taken in 877 of the charges. CI runs 1,200 of them.

They differed by reading, not by error, on three points of the CRR: reading 1, since settled by the EBA; reading 2, which the reference holds the other way by default (the comparison aligns them and a test records both answers); and the zero commodity maturity, which it maps to 0.25 years. Reading 3 was changed in both after the maintainer's decision, by the same hand, and both answers are compared. It also has no 1.5 % weight for the best covered bonds, which the C++ took from MAR21.53 (footnote 17) and Art. 325ah(1): those are excluded from the random portfolios and checked by hand and by the EBA's portfolio 9.

**Planted faults.** 41 single faults in the parameters and the aggregation (a weight, a correlation, a missing square, a wrong tie rule), each run against the C++ tests and against the two Python files, which CI runs too. The C++ tests alone let 12 pass, mostly single weights of the tables; the Python files catch 10 of these. Of the two others, one cannot change a result (the cap of the vega correlation at 1, never reached), and one was a real hole: a currency missing from the list of the liquid ones, now tested currency by currency. Four more, on the change of reading 3, are caught by the C++ tests.

An agreement does not exclude that both misread a passage in the same way; §7 is the check against that.

## 7. The EBA's portfolios

Annex X of the benchmarking standards (Implementing Regulation (EU) 2016/2070) defines 387 portfolios for the validation of the aggregation as **sensitivities and curvature results already computed**: nothing is priced, and every one can be compared exactly. The EBA's report on the 2025 exercise prints, for 386 of them (E117 is absent), 393 rows of statistics (minimum, quartiles, maximum) of the banks' charges, in the high correlation scenario, in whole units. Only 10 banks submitted these portfolios.

**378 of 393 medians are met to the unit, 374 by the letter of the text (reading 3); all 393 figures are within the banks' range.** Reporting currency EUR, ERM II bands DKK 2.25 % and BGN 15 % (the exercise predates the changeover); for FX curvature, where the annex has a bucket for the euro itself, USD, which plays no part in figures given as curvature results.

What that is worth: 158 of the 393 rows hold one instrument, so they check a weight and little else; of the 235 others, 220 match (93.6 %), 216 by the letter. 16 medians are zero. Each row has 8 to 10 banks, and only the high correlation scenario is published.

| Class | Delta | Vega | Curvature |
|---|---|---|---|
| Interest rates | 36 / 38 | 12 / 12 | 8 / 8 |
| Credit spreads | 44 / 46 | 21 / 22 | 36 / 42 |
| Equities | 50 / 50 | 37 / 37 | 29 / 29 |
| Commodities | 32 / 32 | 20 / 20 | 29 / 31 |
| Foreign exchange | 8 / 8 | 8 / 8 | 8 / 10 |

The 15 others (cause A below is that of four more, matched since reading 3 follows the banks):

| Portfolio | Ours | Median | Quartiles | Range | Cause |
|---|---|---|---|---|---|
| G054 rates delta | 1049.3 | 1783 | 1048 to 4573 | 1048 to 4925 | B gives 1048; the upper quartile is delta + vega (1048 + 3525 = 4573), reported by some banks in both rows; the median is an average whose upper half was not identified |
| G056 rates delta | 2.4 | 3 | 3 to 3 | 2 to 3 | B: 2.9 with the full weight |
| N040 credit delta | 2036.5 | 2040 | 2036 to 2111 | 2036 to 2697 | C: 2036, 2040, 2111 |
| N041 credit delta | 2585.5 | 2626 | 2586 to 2667 | 2227 to 2721 | C: average of 2586 and 2667 |
| N059 credit vega | 1301.7 | 1262 | 988 to 1302 | 0 to 1302 | C: average of 1302 and 1222 |
| N099 credit curvature | 25296.9 | 26000 | 25297 to 28522 | 25297 to 31016 | C: 25297, 26000 |
| N100 credit curvature | 18423.1 | 18794 | 18423 to 19327 | 0 to 27387 | C: average of 18423 and 19166 |
| N103, N104 credit curvature | 56189.7 | 58202, 58505 | 56190 to 59944 (69772) | 0 to 132246 | C in part; the median's own reading not identified |
| N087 credit curvature | 15321.2 | 15431 | 15321 to 15540 | 0 to 17831 | D |
| N088 credit curvature | 6741.3 | 7267 | 6741 to 7556 | 6741 to 7846 | D |
| C080, C081 commodity curvature | 45980.2 | 48188 | 45980 to 50396 (113970) | 0 to 187386 | E: average of 45980 and 50396 |
| F022, F023 FX curvature | 62891.5 | 63036 | 62892 to 63181 (67255) | 0 to 128243 (129425) | E: average of 62892 and 63181 |

**The text before CRR3.** Four passages the engine applies were written or changed by Regulation (EU) 2024/1623. Under the CRR as Regulation (EU) 2019/876 had left it:

| Passage | Before | Now |
|---|---|---|
| Art. 325ai(1), two names of a bucket | 35 % in every bucket | 80 % in the index buckets 19 and 20, which did not exist |
| Art. 325aj, rating factor | 50 % unless both buckets are of steps 1 to 3 or both of steps 4 to 6; the index buckets have no step | the quality in the name of buckets 19 and 20 counts, points (c) and (d) |
| Art. 325bd(5a), rates of an ERM II currency | absent: not liquid, full weights | liquid, divided by √2 |
| Art. 325ae(3), relief of the liquid currencies | on the weights of the risk-free rates | on those of inflation and of the basis too |

Many figures away from the median are what one of these passages gives, to the unit: the maxima of N029, N030, N031, N050, N051, N087 and N088 (35 %), of N035 and N056, the minimum of N038 and the lower quartile of N094 (rating factor), the maxima of G011, G012 and G055 and the minimum of G033 (relief on risk-free rates only), the minimum and lower quartile of G034 and G054 and the median of G056 (krone). `test_figures_that_the_text_before_crr3_gives` reproduces the first fifteen. This is consistent with some banks still using, passage by passage, the text before CRR3; no EBA text says so, and no bank uses all of it: the old text as a whole matches about 350 medians only, fewer than today's.

- **A. Vega of inflation and of the basis**: reading 3. The EBA notes "some dispersion in portfolio 40 and 41" (paragraph 94) without a cause. By the letter of the text ours are 250 in G040 (median 664, lower quartile 250), 0 in G041 (707; 354, the average of the two groups) and 3525 in G045 and G054 (3543; 3525), consistent with some banks following the letter. With the delta correlations, now the default, ours are the medians.
- **B. The Danish krone's interest rate weights**: consistent with full weights, the text before Art. 325bd(5a). The EBA names 54 and 56 as inconsistent (paragraph 93).
- **C. The rating factor and the index buckets**: reading 4. The figures are consistent with three readings of today's text (always; only between 19 and 20; never) and, in N035, N038, N056 and N094, with the old one. Where the literal reading is not the median it is the lower quartile, or the upper one in N059; it is the median in N035, N038, N056, N061, N062, N094 and N097.
- **D. Two names of an index bucket.** The maxima are what the old 35 % gives instead of 80 %; the figures 15540 and 7267 were not identified.
- **E. Not identified.** Ours is the lower quartile. Tried without success, one at a time: another tie rule, the clamped $S_b$, no $\psi$, unsquared correlations, the scenario applied before the square.

**Matches that prove less.** With an even number of banks the median is an average of two, and where neither quartile equals it a match can be the middle of two groups. In G034 delta, ours is 1049.3 and the median 1049, between groups at 1048 and 1050: 1048 is the krone at full weight, so this row, counted as a match, points to cause B and not to our weights; what gives 1050 was not identified. The same caution applies to N043 delta (2824, 2846, 2847), N104 delta (2821, 2846, 2938), N062 vega (1318, 1394, 1415), N064 vega (3228, 3279, 3283) and N104 vega (3200, 3279, 3381).

What this does not show: the medium and low scenarios (not published), any sensitivity computed from a trade, and more than the practice of ten banks. The annex used is the version of the 2026 standards, the results those of the 2025 exercise; the matches say that the portfolios did not change in between, at least for those.

**Rights.** The figures are © EBA, reproduced under its legal notice and reformatted; the annex is a legislative text under the EUR-Lex terms. `api/tests/data/frtb_eba_2025.NOTICE` has the sources; the repository's MIT licence does not cover that file.

## 8. Lots

1. **SBM from given sensitivities.** Delivered.
2. **Sensitivities from trades.** Delivered, §10.
3. **Default risk charge of non-securitisations** (MAR22; Art. 325v to 325y) and **residual risk add-on** (MAR23; Art. 325u). Delivered, §11.
4. **Securitisations**: the two sensitivity classes and their default risk, with the banking book's weights; look-through of indices and funds. Delivered, §14.
5. **UK and US rule sets**, as data: delivered, §12. **The route, the audit event and the page**: delivered, §13.

6. **The EBA's other instruments**: inflation, basis, commodities, callable bonds, notes and index options. Delivered, §15.

## 9. Acceptance criteria

| Lot 1 | |
|---|---|
| Every parameter has its paragraph; Table 2 is checked entry by entry against the printed table | met |
| Hand cases for each class and measure, the worked examples of the footnotes of MAR21 (13, 14, 18, 21) and MAR21.4(2), 21.101 | met; MAR21 has no worked portfolio |
| Properties: homogeneity, sign symmetry of delta and vega, perfect hedges, order and splits, bucket permutation, scenario ordering, no curvature for a linear trade | met |
| Second implementation within $10^{-12}$ of the gross size on thousands of portfolios | met |
| Each EBA row at the median or with a written cause; no parameter tuned | met, one reading being the banks' and not the text's (reading 3), and except that three pairs of rows (N087/N088, C080/C081, F022/F023) and N103/N104 have a cause located but not reproduced |
| Refusals name what is missing: a class, a tenor, a currency outside ISO 4217, a field without a meaning for the class, a charge that overflows, a call without a rule set or a reporting currency | met |

| Lot 2 | |
|---|---|
| The adjoint equals central differences on every kind of trade, through the calibration of a CDS curve included | met (`tests/testTradeRisks.cpp`) |
| The values are those of the library's own pricers | met |
| The capital code prices nothing; the pricing code knows no regulation | met: `frtb_sensitivities` receives derivatives and a revaluation function, `trade_risks` includes nothing of `risk/regulatory/` |
| Each comparable instrument in the banks' central half, 1 % beyond included, under one convention for all, or with a written cause | 63 portfolios of 77 (45 instruments of 54, 18 combinations of 23); of the 14 others, 3010 has a cause found in part |

| Lot 3 | |
|---|---|
| Every parameter has its paragraph; the weights are checked against the printed tables | met |
| Hand cases for each kind of instrument, the examples of MAR22, both texts and the relief | met (`tests/testFrtbDefaultRisk.cpp`) |
| Second implementation within $10^{-12}$ of the gross size | met, but both had misread the floor (reading 1), which a review found |
| Convention, inputs, our figures and the controls committed before the banks' charges are read | met: the commit "the protocol of the comparison" precedes the results |
| Each charge in the banks' central half, 1 % beyond included, or with a cause | 23 of 34 as committed in advance, 24 of 35 after two corrections made on Q&As of the EBA once the charges were read; of the 11 others, 1015 has no verified cause |
| What is not covered is refused by name | met: securitisations, which have charges of their own since lot 4 (§14) |

| Lot 4 | |
|---|---|
| Every parameter has its paragraph, for the five texts; the weights are checked against the printed tables | met (`frtb_sbm_rules.cpp`, `testFrtbSecuritisation.cpp`) |
| Hand cases for each class, approach and charge, the example of MAR22.45, each threshold of an index on both sides | met |
| Properties: a tranche cut in two weighs the same before the floor, monotonic in the attachment and in the pool, continuous at $K_A$; an index and its short constituents net to zero | met |
| Second implementation, bucket by bucket | met, **by the same reader**: it catches a slip of the code, not a misreading |
| Independent reading of the texts | met: an agent started again from the texts, then compared the code; what it found and what it did not verify are in §14 |
| The figures of the other classes do not change | met: their tests, the second implementations and the EBA's comparison pass unchanged |
| A published figure to compare with | none (§14) |

| Lot 6 | |
|---|---|
| Every instrument with enough banks is priced, or its absence has a reason | met: 94 of 105; the ten tranches and the call on the VIX are left out (§15) |
| Protocol and figures committed before the charges are read | met (the first commit of #1087), one reading corrected since and said so |
| Every portfolio in the banks' central half, 1 % beyond included, or the gap explained in writing | 122 of 151; the causes of 3009 and 5027 are not found, those of 3010 and 5030 in part |
| The adjoint equals central differences on every new trade | met (`tests/testTradeRisks.cpp`) |

| Lot 5, rule sets | |
|---|---|
| Every parameter has its paragraph, read in the official text | met (`frtb_sbm_rules.cpp`, §12) |
| Independent second reading of the same texts, by an agent that saw neither the C++ nor the first reading | met: the two agree on every figure; the differences are of reading and are listed (§12) |
| The figures of the other rule sets do not change | met: the tests of Basel and the CRR and the EBA's comparison pass unchanged |
| A published figure to compare with | none exists for these two texts |

| Lot 5, route and page | |
|---|---|
| The capital of a trial portfolio is shown under the five texts | met on a synthetic store (`frtb.integration.test.tsx`, and the page looked at in both themes at 1440 and 390 px), then on the production data by the maintainer on 2 January 2027: it works, which says nothing of whether the figures are right |
| It is replayed to the same figures, after newer data has arrived | met (`test_frtb_page.py`), on that store and an in-memory audit trail |
| The page is hidden from visitors until the admin panel shows it | met (`test_site_pages.py`); presentation only, the API routes stay open |

## 10. Lot 2: sensitivities from the trades

### Design

| Piece | Where |
|---|---|
| Derivatives of a value in its market inputs, shocks | `include/quantModeling/risk/market_factors.hpp` |
| Trades, market, value, adjoint risks, bumped risks | `risk/trade_risks.hpp`, `src/risk/trade_risks.cpp` |
| Formulas of the legs, shared by the pricers (`double`) and the tape (`aad::Number`) | `src/engines/analytic/linear_legs.hpp` |
| Regulatory definitions, tenors, curvature | `risk/regulatory/frtb_sensitivities.hpp` |
| Bindings `trade_risks`, `frtb_trade_sensitivities` | `bindings/python/bind_trade_risks.cpp` |
| EBA trades and comparison | `api/tests/frtb_eba_trades.py`, `api/tests/test_frtb_trades.py`, `api/tests/data/frtb_eba_trades_2025.json` |

One backward sweep gives every derivative of a trade. Two places need more than a tape:

- **CDS.** The hazards $h$ solve $F(h, s, r) = 0$ (each quote worth zero). With $\lambda$ from $F_h^\top \lambda = V_h$, the derivatives of $V$ in the quotes and the rates are those of $V - \lambda \cdot F$ at constant $h$: no bump of the calibration.
- **American options.** Price and delta come from the ALO representation; the derivatives in the rate, the carry and the volatility are central differences of that price (step $10^{-4}$), put on the tape as partials.

Not covered: Bermudans, callables, barriers, anything path-dependent. A trade outside the list is refused.

### Definitions

| Sensitivity | Prescribed | Computed |
|---|---|---|
| Rates, credit spreads, repo rates | $[V(x + 1\,bp) - V(x)] / 0.0001$ (Art. 325r) | $\partial V / \partial x$ |
| Equity spot, foreign exchange | $[V(1.01x) - V(x)] / 0.01$ | $x\, \partial V / \partial x$ |
| Vega | (Art. 325s) | $\sigma\, \partial V / \partial \sigma$ |
| Curvature | full revaluation at $\pm RW$ (Art. 325g) | the same |

MAR21.16 FAQ 1 accepts a formulation very close to the prescribed one; the two differ by the convexity over the shift (0.4 % on an at-the-money two-year swaption, less elsewhere). A maturity is shared linearly between the two tenors around it, or goes to the end tenor (Art. 325l). Curvature: one parallel shift per currency, per issuer, per equity, per foreign currency, none for repo; only for trades with optionality.

### Which of the 105 instruments

As of lot 2; lot 6 (§15) covers 94.

| | Instruments | What is missing |
|---|---|---|
| **Compared (54)** | shares, futures, American options 102 to 110, 112 to 114, 117; swaps and swaptions 201 to 204, 218, 219, 224; bonds 207, 212, 213, 215; foreign exchange 301 to 308, 310; CDS 501 to 516, 518, 524, 526, 528, 529 | |
| Priceable, not the data (18) | 101; 115, 116; 309; 311; 209, 210, 211, 214, 517, 519 to 523, 525, 527; 221 | index level; level and dividend of Aviva; Australian curve; real curve; coupons, and issuer curves to infer them; EURIBOR basis |
| Nothing to compare (1) | 111 | worth 0 to 32 USD on the day |
| A small addition (7) | 220; 401 to 405; 205 | resetting notional and a basis curve; a commodity forward and option, with gold and Brent prices; caps and floors on a note, with their volatilities |
| Out of scope (25) | 118 to 121; 206, 208, 222, 223; 216, 217, 531 to 534; 530; 601 to 610 | look-through of indices (lot 4) and their surfaces; inflation; callable bonds; option on a CDS index; tranches (lot 4) |

No data was added for this lot: the database of `data-ingest` and the EBA's documents, read only.

### Inputs

The trades are booked on 30 January 2025, the banks' charges are of 13 June 2025, their present values are averages over 2 to 13 June.

- **Observed, public**: ECB rates and AAA government curve, Treasury par yields, SOFR fixings, SONIA and gilts, TONA and Japanese government bonds.
- **Observed, kept out of git**: closing prices of the shares, whose source is for personal use, and SOFR swap rates, averages of the trades that DTCC's repository disseminates. The CFTC makes that dissemination "freely available and readily accessible to the public" (17 CFR 43.2) and says nothing of republishing; DTCC's terms of use forbid to "copy, distribute, reproduce, publish, republish, redistribute" the content of its site (11 March 2026). Whether that reaches an average is unclear, so it is treated like the prices. They are in `api/tests/data/local/frtb_market_2025.json`, ignored by git. **Without that file**, as in CI, the 13 instruments on shares are not compared (41 of 54 are, in 58 portfolios of 77) and Treasury yields replace the SOFR swaps. The tables below give no charge of ours on shares: weight times price, it would give the price back.
- **Solved from the banks' median present value**: implied volatilities, one spread per issuer, the level of dividend-adjusted share prices. The present value of these trades is thus not a result, and the comparison is of sensitivities and capital only. What it can and cannot see is measured below.
- **Assumed**: recovery of 40 %, 25 % for Mexico, Brazil and Turkey; the euro government curve in place of EURIBOR and of the krone curve; coupons 0, 5.5, 4.25 and 0.875 % (the first three are the eighth nearest to what the present values imply); no dividend on Bayer before December.
- **Terms of the trades.** Annex V of 2025 is Annex II of Implementing Regulation (EU) 2025/379 (also on the EBA's page of the 2024 package). A first version of this lot used the latter and is corrected here: the near equity expiry is June 2025, 201 and 203 mature in September 2029, 529 in June 2029. The day in September is not given: the third Wednesday is assumed, with a short first coupon.

Some inputs were corrected after a first comparison, each on evidence other than the charge, though two of them rest on a published sensitivity: Stellantis is a consumer goods issuer (bucket 5), as Volkswagen among the credit buckets; a CDS quote accrues ACT/360; spreads are quoted on eleven tenors, not on the five prescribed ones (it matters beyond ten years); the options in the money (109, 114, 305, 306) take the volatility of the same underlying's other option, because 13,000 EUR of difference on the forward 301 is worth 1.2 points of volatility on 306; the future on Barclays counts from its booked price, since the FX sensitivity the banks publish is that gain (2,817 EUR, ours to the unit), as its expiry follows from the published repo sensitivity.

### Results

As of lot 2. Since lot 6 the euro swaps read the curves of €STR and EURIBOR with the local data: §15 has what changed.

**One convention for every portfolio**: the charge in the portfolio's currency, without the foreign exchange risk of its value against the bank's own currency. It is the annex's (section 1, point jj: risk measures "calculated in the same currency of the portfolio currency, not including any FX Risk, also related to the reporting currency"). A charge agrees when it falls in the central half of the banks, 1 % beyond its ends included: a margin of ours, which nothing in the EBA's reports sets. The stricter counts are beside it.

| Convention | Portfolios | Agree | Central half, strict | Within 1 % of the median |
|---|---|---|---|---|
| **The annex's, everywhere** | 77 | **63** | 37 | 35 |
| of which single instruments | 54 | 45 | 28 | 28 |
| of which combinations of them | 23 | 18 | 9 | 7 |
| In euros with that risk, everywhere | 77 | 66 | 49 | 40 |
| of which single instruments | 54 | 45 | 35 | 32 |
| of which combinations of them | 23 | 21 | 14 | 8 |

The combinations are not independent evidence: they hold the same instruments. The two conventions differ for the 24 portfolios in another currency than the euro, where 16 agree under the first and 19 under the second. Some banks count that risk and some do not (paragraph 60 on 2013: 13 of 41 leave it out), and the two quartiles are usually these two figures: 5001 is published at 21,390 and 25,186, ours are 21,383 and 25,040. No bank by bank figure is published, so nothing says which convention a bank used.

**Before any correction.** The very first comparison gave 50 of 77 under the annex's convention (37 of 54 instruments) and 52 (36 of 54) in euros. The corrections listed above under "Inputs" came after it, so 63 is not a blind result: each has its own evidence, but the charges told where to look. These first counts come from the log of that session; the corrections preceded the first commit and git does not hold that version. An earlier version of this page announced 68, a portfolio counting as soon as either convention agreed.

**Distance to the median**, the same whatever the margin: half of the portfolios are within 1.2 % of it, three quarters within 4.7 %, nine in ten within 10.7 % (instruments alone: 1.0, 4.3 and 10.7 %).

**What the comparison can see.** The same portfolios with a calculation made wrong on purpose, annex's convention, local data:

| Calculation | Agree, of 77 | Strict | Within 1 % of the median | Distance: half, three quarters, nine tenths |
|---|---|---|---|---|
| Right | 63 | 37 | 35 | 1.2, 4.7, 10.7 % |
| **Every delta and vega with the wrong sign** | **63** | 37 | 35 | 1.2, 4.7, 10.7 % |
| **No repo sensitivity** | **63** | 35 | 35 | 1.2, 4.3, 10.7 % |
| **Rate and credit deltas one tenor too long** | **59** | 32 | 35 | 1.7, 4.7, 10.8 % |
| Deltas one tenor too short | 57 | 33 | 34 | 1.7, 6.6, 10.7 % |
| All deltas on 5 years | 48 | 32 | 28 | 2.8, 6.2, 11.9 % |
| Volatilities 20 % too high | 58 | 31 | 36 | 1.1, 6.7, 14.7 % |
| No curvature | 56 | 30 | 32 | 1.8, 10.4, 30.6 % |
| No vega | 53 | 26 | 31 | 1.9, 10.6, 29.7 % |
| Every CDS spread at 100 bp | 48 | 39 | 28 | 1.9, 5.8, 21.7 % |
| Curves 50 bp too high, inputs solved again | 45 | 32 | 29 | 1.7, 4.5, 13.2 % |
| Sensitivities and curvature 5 % too large | 25 | 21 | 3 | 4.8, 5.6, 7.2 % |
| 5 % too small | 5 | 3 | 1 | 5.6, 8.7, 15.1 % |

It is a sharp test of size and a poor one of structure: signs and repo are not tested at all, tenors hardly. Those rest on the tests of `tests/testTradeRisks.cpp`, and on the published sensitivities for the few instruments that have them.

**What follows from the inputs.** Published values were used to solve the inputs. In eleven portfolios the charge is the published value times a weight, and agreement is arithmetic: 1002 to 1008, 1017, 1101, 1107, 1110 (1003 on the value of 1002, the same share). All eleven agree. In five more (1009, 2007, 2012, 2013, 2015) the size is given and the duration, the weight and the tenor are tested. Options take their volatility from their value, directly or from another option's (1010, 1012 to 1014, 2002, 2024, 3004, 3006 to 3008). The charge of a CDS moves by 0 to 0.27 % when its published value moves by 1 %.

**Each correction undone alone** (annex's convention, local data):

| Undone | Agree, of 77 | Strict | Within 1 % of the median |
|---|---|---|---|
| None | 63 | 37 | 35 |
| **ACT/360 on the CDS quotes** | **44** | 35 | 26 |
| 201 and 203 to five years from booking | 59 | 36 | 35 |
| June expiries back to September | 60 | 30 | 32 |
| Stellantis in equity bucket 6 or 7 | 61 | 37 | 33 |
| Options in the money on their own volatility | 61 | 33 | 35 |
| Eleven spread tenors back to five | 62 | 47 | 33 |
| Volkswagen in credit bucket 5 | 63 | 37 | 36 |
| Barclays without its booked price | 63 | 36 | 34 |

ACT/360 alone carries 19 portfolios. It is the premium convention of the standard CDS contract. Eleven tenors instead of five cost ten strict agreements: kept, because a dealer quotes them, not for the score.

The 14 gaps under the annex's convention:

| Portfolio | Ours | Median | Cause |
|---|---|---|---|
| 5002, 5005, 5018, 5502, 5504, 5513 | 20,864, 77,601, 72,636, 91,966, 1,541, 293 | 23,354, 79,794, 79,337, 93,810, 4,299, 803 | CDS in dollars, under the lower quartile, in the central half with the exchange risk counted |
| 1012 | not published | 20,841 | Put one week from expiry and close to its strike. A strike rounded to the listed one takes most of the gap away |
| 1104 | not published | 42,496 | Difference of two positions, 2 % of either; both are in the central half |
| 2004 | 126,100 | 163,000 | The annex says pounds; the banks' present value and charge are ours in euros (164,031) |
| 2207 | 448,999 | 476,895 | The government curve gives the wrong forward: the two swaptions 202 and 224 share an expiry and an underlying, yet their solved volatilities are 66 and 83 bp. It agreed by accident with 201 maturing in January 2030 (477,392). One volatility for both asks for a June curve 11 bp higher: 2207 is then 475,022, but 2204 and 2205 leave the range (374,125 and 34,287), so the change is not made; the cure was expected from a Euribor curve (data-ingest#123); lot 6 tried it, and it is not (§15) |
| 3007 | 593,630 | 528,765 | A volatility 0.7 point lower gives the upper quartile; ours is solved over a window in which the pound was 0.6 % higher |
| 3008 | 1,201,614 | 1,232,562 | 1.2 % under the lower quartile; government yields for the yen, one volatility for an option 6 % in the money |
| 3010 | 238,374 | 250,069 | No krone curve. With the interest rate weights of the CRR before CRR3 for the krone (§7): 242,192, still short |
| 5029 | 563,826 | 611,700 | The annex says June 2029 and "on-the-run"; the series on the run in January 2025 matures in December 2029: 638,375, in the central half |

**On the public data alone**, as in CI: 58 portfolios, 39 agree under the annex's convention (28 instruments of 41) and 51 in euros. Treasury yields lie above the SOFR swaps and cost portfolios in dollars at the edge of the banks' range: 2003, 2209, 5004, 5024, 5026, 5028 and 5520.

In euros the gaps are 1012, 1104, 2004, 2207, 3007, 3008, 3010 and 5029 again, and 1017, 2003 and 2015.

**Sensitivities.** The EBA publishes them for few instruments. Of the 23 rows with ten banks or more, 20 agree; two of these (106, foreign exchange, and 107, repo) were used to read the terms of the trade, so the test is 18 of 21. The others: 505, credit spread 1.2 % under the median, and its foreign exchange risk, equal to the median if read in euros; 306, upward curvature 142,145 against 115,625, within the range, a flat volatility under a 10.6 % move (not explained further).

<details><summary>All the charges</summary>

| Portfolio | Currency | Ours (without / with FX of the value) | Lower quartile | Median | Upper quartile | |
|---|---|---|---|---|---|---|
| 1002 | EUR | not published | 82,405 | 82,440 | 82,476 |  |
| 1003 | EUR | not published | 82,455 | 82,528 | 82,540 |  |
| 1004 | EUR | not published | 25,464 | 25,527 | 25,563 |  |
| 1005 | EUR | not published | 1,709,095 | 1,709,484 | 1,711,998 |  |
| 1006 | GBP | not published | 15,976 | 16,080 | 16,371 |  |
| 1007 | EUR | not published | 119,101 | 119,484 | 119,508 |  |
| 1008 | EUR | not published | 79,167 | 79,283 | 79,304 |  |
| 1009 | EUR | not published | 82,057 | 82,367 | 82,460 |  |
| 1010 | EUR | not published | 99,919 | 101,323 | 101,604 |  |
| 1012 | USD | not published | 19,152 | 20,841 | 22,542 | gap |
| 1013 | EUR | not published | 83,922 | 84,869 | 85,407 |  |
| 1014 | EUR | not published | 124,883 | 125,963 | 128,574 |  |
| 1017 | JPY | not published | 3,042,828 | 113,713,027 | 139,379,249 |  |
| 1101 | EUR | not published | 1,731,922 | 1,732,427 | 1,735,764 |  |
| 1102 | EUR | not published | 10,088 | 10,418 | 10,916 |  |
| 1104 | EUR | not published | 39,774 | 42,496 | 43,649 | gap |
| 1106 | EUR | not published | 48,467 | 48,670 | 49,286 |  |
| 1107 | EUR | not published | 170,785 | 171,094 | 174,214 |  |
| 1110 | EUR | not published | 81,609 | 81,630 | 82,249 |  |
| 2001 | EUR | 313,890 | 308,761 | 312,369 | 316,423 |  |
| 2002 | EUR | 500,119 | 494,561 | 497,257 | 506,201 |  |
| 2003 | USD | 32,914 / 35,068 | 32,823 | 33,683 | 34,410 |  |
| 2004 | GBP | 126,100 / 139,509 | 157,369 | 163,000 | 173,124 | gap |
| 2007 | EUR | 59,214 | 58,019 | 59,115 | 59,316 |  |
| 2012 | EUR | 74,462 | 73,454 | 74,550 | 75,001 |  |
| 2013 | GBP | 76,570 / 182,650 | 76,109 | 79,989 | 181,646 |  |
| 2015 | USD | 56,965 / 146,850 | 57,018 | 59,299 | 144,449 |  |
| 2018 | EUR | 666,609 | 658,678 | 661,460 | 670,512 |  |
| 2019 | EUR | 345,337 | 339,306 | 341,131 | 347,491 |  |
| 2024 | EUR | 265,259 | 252,987 | 260,924 | 281,986 |  |
| 2204 | EUR | 379,430 | 382,433 | 384,751 | 387,007 |  |
| 2205 | EUR | 34,526 | 34,713 | 35,180 | 35,928 |  |
| 2206 | EUR | 1,010,931 | 994,047 | 999,539 | 1,017,278 |  |
| 2207 | EUR | 448,999 | 471,205 | 476,895 | 492,954 | gap |
| 2209 | USD | 26,061 / 113,792 | 26,212 | 28,695 | 112,808 |  |
| 3001 | EUR | 932,090 | 929,474 | 931,482 | 933,507 |  |
| 3002 | EUR | 1,258,433 | 1,260,185 | 1,262,985 | 1,265,883 |  |
| 3003 | EUR | 921,352 | 919,076 | 921,352 | 932,608 |  |
| 3004 | EUR | 911,914 | 903,530 | 929,401 | 947,912 |  |
| 3005 | EUR | 914,624 | 910,698 | 926,418 | 944,882 |  |
| 3006 | EUR | 1,161,374 | 1,129,407 | 1,139,193 | 1,169,376 |  |
| 3007 | EUR | 593,630 | 498,835 | 528,765 | 563,082 | gap |
| 3008 | EUR | 1,201,614 | 1,216,502 | 1,232,562 | 1,247,016 | gap |
| 3010 | EUR | 238,374 | 245,134 | 250,069 | 254,235 | gap |
| 3301 | EUR | 1,178,571 | 1,179,706 | 1,180,825 | 1,185,307 |  |
| 3302 | EUR | 581,487 | 542,125 | 570,331 | 598,391 |  |
| 3303 | EUR | 807,664 | 803,317 | 821,655 | 845,267 |  |
| 3304 | EUR | 1,565,976 | 1,563,610 | 1,584,289 | 1,612,520 |  |
| 5001 | USD | 21,383 / 25,040 | 21,390 | 23,865 | 25,186 |  |
| 5002 | USD | 20,864 / 23,510 | 21,079 | 23,354 | 23,713 | gap |
| 5003 | USD | 21,249 / 24,647 | 21,282 | 23,348 | 24,832 |  |
| 5004 | USD | 19,768 / 19,858 | 19,929 | 20,294 | 20,416 |  |
| 5005 | USD | 77,601 / 79,150 | 78,547 | 79,794 | 80,589 | gap |
| 5006 | USD | 21,542 / 25,508 | 21,565 | 24,703 | 25,662 |  |
| 5007 | EUR | 84,039 | 84,136 | 84,490 | 85,196 |  |
| 5008 | EUR | 48,742 | 48,624 | 48,791 | 49,112 |  |
| 5009 | EUR | 212,324 | 212,680 | 213,499 | 215,010 |  |
| 5010 | EUR | 122,102 | 121,915 | 122,303 | 123,146 |  |
| 5011 | EUR | 85,305 | 85,394 | 85,693 | 86,363 |  |
| 5012 | EUR | 127,071 | 127,311 | 127,858 | 128,760 |  |
| 5013 | USD | 62,366 / 65,607 | 62,502 | 63,021 | 65,730 |  |
| 5014 | EUR | 130,259 | 130,343 | 130,547 | 131,281 |  |
| 5015 | EUR | 129,700 | 129,584 | 130,105 | 130,918 |  |
| 5016 | EUR | 121,708 | 122,259 | 122,932 | 123,402 |  |
| 5018 | USD | 72,636 / 80,054 | 73,878 | 79,337 | 81,687 | gap |
| 5024 | USD | 63,800 / 72,210 | 64,136 | 71,388 | 74,076 |  |
| 5026 | USD | 81,832 / 93,132 | 82,358 | 92,560 | 97,844 |  |
| 5028 | USD | 87,963 / 94,184 | 88,755 | 94,267 | 96,472 |  |
| 5029 | EUR | 563,826 | 582,431 | 611,700 | 686,806 | gap |
| 5501 | USD | 30,876 / 33,782 | 30,953 | 32,758 | 33,911 |  |
| 5502 | USD | 91,966 / 93,425 | 93,073 | 93,810 | 96,428 | gap |
| 5503 | EUR | 57,452 | 55,207 | 57,139 | 57,224 |  |
| 5504 | USD | 1,541 / 4,849 | 2,324 | 4,299 | 4,864 | gap |
| 5505 | EUR | 144,946 | 139,177 | 144,056 | 144,807 |  |
| 5506 | EUR | 218,355 | 217,521 | 223,808 | 229,744 |  |
| 5513 | USD | 293 / 861 | 329 | 803 | 902 | gap |
| 5520 | USD | 188,376 / 214,307 | 188,995 | 210,521 | 222,403 |  |

</details>

**Planted faults.** 24 single faults in the pricing and the sensitivities, with the C++ tests alone. A first version of the tests let four pass both languages, and six more were seen by the comparison with the banks only; the tests now catch 23. The last (a swaption's deviation in $T$ instead of $\sqrt T$) sits in the formula shared with the library's pricer and is caught by the tests of that pricer.

### Cost

Median of 30 runs from Python, one thread, on a machine loaded by other builds: orders of magnitude. The conversion of the dictionaries is included and dominates the linear trades.

| Trade | Inputs | Adjoint | Bumps (two values per input) | Sensitivities, tenors and curvature |
|---|---|---|---|---|
| Swap (201) | 11 | 0.04 ms | 0.09 ms | 0.05 ms |
| Swaption (202) | 12 | 0.04 ms | 0.10 ms | 0.07 ms |
| Bond with spread (213) | 15 | 0.04 ms | 0.12 ms | 0.05 ms |
| FX option (306) | 28 | 0.04 ms | 0.25 ms | 0.11 ms |
| American option (110) | 14 | 1.3 ms | 1.3 ms | 1.3 ms |
| CDS (501) | 26 | 9.7 ms | 357 ms | 11.6 ms |

The adjoint is 2 to 6 times faster on the closed forms and 37 times on a CDS, whose curve every bump calibrates again; it gains nothing on an American option, whose rate, carry and volatility are differenced inside. The tape is the thread's and is kept between trades: allocating a new one took 0.17 ms, four times the rest.

### Open

- The two readings of a value in a foreign currency need a choice per bank; ours is the caller's, through `reporting_currency`.
- One spread per issuer and one volatility per option: no smile in the curvature.
- The look-through of indices and funds came with lot 4 (§14), from given constituents: no trade of this lot calls it.

## 11. Lot 3: default risk and residual risks

### Scope

In: the default risk charge (DRC) of non-securitisations (MAR22.9 to 22.26; Art. 325v to 325y with Delegated Regulation (EU) 2022/2257, and Art. 495q for the relief) from the values of the positions, and the residual risk add-on (RRAO; MAR23; Art. 325u with Delegated Regulation (EU) 2022/2328, and Art. 495p).

Out, and refused by name in this charge: the default risk of securitisations, inside the correlation trading portfolio or not (MAR22.27 to 22.45, Art. 325z to 325ad), which have two charges of their own since lot 4 (§14), and so has the look-through of indices and funds. Also out: the hedges of Art. 325u(4a), which need a supervisor's permission.

The caller's, written in `frtb_drc.hpp`: the obligor is the legal entity, not its group (EBA Q&A 2024_7230); whether a guarantee moves a bond to its guarantor (MAR22.19(2)); the net jump of zero when a derivative and its hedge can be closed out together at the first expiry (Art. 325x(5), MAR22.18 FAQ); a fund that is not looked through, unrated and charged apart (MAR22.8).

| Piece | Where |
|---|---|
| Default risk | `risk/regulatory/frtb_drc.hpp`, `src/risk/regulatory/frtb_drc.cpp` |
| Residual risks | `risk/regulatory/frtb_rrao.hpp`, `src/risk/regulatory/frtb_rrao.cpp` |
| Parameters | `DefaultRules`, `ResidualRules` of `frtb_sbm_rules.hpp` |
| Comparison with the banks | `api/tests/test_frtb_default_risk.py` |
| Bindings `frtb_default_risk_charge`, `frtb_residual_risk_add_on` | `bindings/python/bind_frtb.cpp` |
| Hand cases and properties | `tests/testFrtbDefaultRisk.cpp` |
| Second implementation and comparison | `api/tests/frtb_drc_reference.py`, `api/tests/test_frtb_drc_reference.py` |
| EBA's instruments and portfolios | `api/tests/frtb_eba_default_risk.py`, `api/tests/data/frtb_eba_default_risk_2025.json` |

### The formulas

For each exposure, a long one losing on default: $JTD = \max(LGD \cdot N + P\&L, 0)$, $P\&L = V - N$ for a bond and the mark-to-market for a CDS (MAR22.11 to 22.14; Art. 325w). A short exposure takes the minimum with 0. LGD: 100 % for shares and non-senior debt, 75 % senior, 25 % covered bonds. A derivative on a share jumps by $V - V(0)$. Below one year the jump is multiplied by the maturity (MAR22.15 to 22.18; Art. 325x). Within an obligor a short offsets a long of the same or a higher seniority (MAR22.19; Art. 325x(1)). In each of the three buckets (corporates, sovereigns, local governments):

$$HBR = \frac{\sum JTD^{long}}{\sum JTD^{long} + \sum |JTD^{short}|}, \qquad DRC_b = \max\Big(\sum RW\, JTD^{long} - HBR \sum RW\, |JTD^{short}|,\ 0\Big)$$

and the buckets add up (MAR22.23 to 22.26; Art. 325y).

The RRAO is 1 % of the gross notional of an instrument with an exotic underlying and 0.1 % of that of an instrument with another residual risk (MAR23.8; Art. 325u(3)).

### Where Basel and the CRR differ

| | Basel | CRR |
|---|---|---|
| Weights | seven ratings and defaulted: 0.5, 2, 3, 6, 15, 30, 50 %, unrated 15 %, defaulted 100 % (MAR22.24) | six credit quality steps, unrated and defaulted: 0.5, 3, 6, 15, 30, 50, 15, 100 % (Art. 325y(1)) |
| Floor of three months on the maturity | always (MAR22.15 and FAQ1) | always: Art. 325x(3) says "where no offsetting is possible", EBA Q&A 2024_7129 "regardless of whether offsetting is possible or not" |
| Weight of 0 % | at national discretion (MAR22.7) | the exposures that have it under the credit risk rules (Art. 325y(2) with 114) |
| Relief from 2027 to 2029 | none | shares at the maturity of the derivative they hedge, equity derivatives at three months (Art. 495q); no add-on for a future realised volatility, a Bermudan or a spread of one currency's swap rates that bears no residual risk outside these three (Art. 495p) |
| A listed or clearable instrument on an exotic underlying | 1 % (MAR23.7) | exempt (Art. 325u(4)(a), (b)) |

### Readings

1. **The three-month floor, CRR.** For every exposure: EBA Q&A 2024_7129, final, 13 September 2024. Before a reviewer found it, both implementations kept to the letter of Art. 325x(2) and (3), with no floor between exposures that offset. `DefaultRules::floor_when_offsetting` still holds that reading.
2. **Which short offsets which long.** The texts say what may, not in what order. Taken: the largest offset, the least senior longs first, each against the shorts of its own rank first; what is left of a rank is shared between its exposures in proportion.
3. **One obligor with two weights.** The weight stays with each exposure.
4. **Exposures at 0 %** count in the hedge benefit ratio, which "is not risk-weighted" (MAR22.23).
5. **An exotic underlying with another residual risk**: 1 % once, not 1.1 %.
6. **Two risks each relieved by Art. 495p** in one instrument: relieved. The article asks for no add-on "for other reasons"; recital 11 of Regulation 2026/1221 says "only for those reasons", in the plural. Both implementations first read the article alone and did not relieve it.

### Independent check

`frtb_drc_reference.py` was written from the texts by a separate agent that did not see the C++. On 96,000 random portfolios under the three rule sets the two agree to $4\cdot10^{-15}$ of the gross size; CI runs a part of them. On readings 1 and 2 the agreement proves nothing: the list of ambiguities of the second implementation was known before the C++ was written, and on reading 1 both were wrong together. An independent reviewer then compared 87 parameters with the texts and worked 90 cases by hand before opening the code: 84 agreed, the six others were readings 1 and 6. All 90 agree now; those that no test covered are tests.

### The protocol of the comparison

**Committed before any default risk or residual risk charge of the banks was read** (Tables 3 and 4 of the EBA's report on the 2025 exercise). What was known then, from the text of the report outside the tables and earlier work: 59 of 138 portfolios have a default risk charge; the relative dispersion is small for Italy, some banks giving it 0 %; residual risks were reported for 1018 mainly, and by a few banks for 5031 to 5034 and the tranches.

- **One convention**: the CRR's rules (`EU`), the portfolio's own currency, shares at one year (Art. 325x(4), the general case).
- **Agreement**: ours in the central half of the banks, 1 % beyond its ends included, as in §10. Beside it: the strict count, the distance to the median, and single instruments apart from combinations. Portfolios for which we expect zero are counted apart: zero against zero proves little.
- **Values**: the EBA's median present value of each instrument (average of 2 to 13 June 2025). Shares and their derivatives: the trades of §10 on 13 June; Aviva's option: the banks' value.
- **Credit quality**: long-term ratings of S&P, Moody's and Fitch on 13 June 2025 (`RATINGS`, collected before), mapped by Implementing Regulation (EU) 2016/1799, Annex III, and combined by Art. 138(d) to (f): the higher of the two lowest weights. Not found: S&P for Pfizer, Fitch for Eli Lilly; Fitch withdrew Pfizer and Unilever.
- **Weight of 0 %**: states of the euro area in euros (Art. 114(4)); states of step 1 in any currency (Art. 114(2)). Spain, Italy, Portugal in dollar CDS: their step.
- **Seniority**: all bonds and CDS senior; shares 100 %.
- **Residual risks**: 1018, an autocallable on a notional of 1m, 0.1 %; each tranche of the correlation trading portfolio (6601 to 6605), 0.1 % of 5m, its hedges left out. Callable bonds: none, being listed (Art. 325u(4)(a)).
- **Left out**: 101, 111, 116, 117, 119 to 121 (indices or worthless), 529 to 531 (index, option on an index), commodities (no obligor), securitisations.

**Agreement that is arithmetic, named in advance.** A bond at its published value jumps by $V - 25\,\%\,N$, and a weight follows from a rating: for one bond the test is of the weight and of the 75 % only. For a CDS the value is a few per cent of the notional, so the charge is nearly $75\,\% \times RW \times N$. For a share the charge is its value times the weight. Only the combinations test the offsetting, the maturities and the hedge ratio.

**Fragile by construction**, small differences of large amounts: 5501, 5504, 5505, 5509, 5516, 5517.

**Controls**, run with the comparison and published with it (`CONTROLS`): every direction reversed; amounts 5 % too large, 5 % too small; LGD of 100 % and of 60 % for senior debt; the value left out ($JTD = 75\,\%\,N$); the shorts ignored; a hedge benefit ratio of 1; no scaling by the maturity; euro-area states weighted by their step; one credit quality step worse for everyone.

**Our figures, in the portfolio's currency:**

| Portfolio | Instruments | | Ours |
|---|---|---|---|
| 1002 | 102 | EUR | not published |
| 1009 | 109 | EUR | not published |
| 1013 | 113 | EUR | not published |
| 1015 | 115 | GBP | 107 |
| 1106 | 102, 114 | EUR | not published |
| 1110 | 102, 104 | EUR | not published |
| 2005 | 205 | USD | 22,994 |
| 2016 | 216 | USD | 114,143 |
| 2017 | 217 | USD | 40,931 |
| 5003 | 503 | USD | 23,459 |
| 5007 | 507 | EUR | 46,017 |
| 5009 | 509 | EUR | 23,228 |
| 5011 | 511 | EUR | 46,496 |
| 5012 | 512 | EUR | 23,162 |
| 5013 | 513 | USD | 23,414 |
| 5014 | 514 | EUR | 23,582 |
| 5017 | 517 | USD | 119,331 |
| 5019 | 519 | EUR | 44,145 |
| 5020 | 520 | EUR | 41,744 |
| 5022 | 522 | EUR | 3,155 |
| 5032 | 532 | USD | 42,498 |
| 5033 | 533 | EUR | 40,397 |
| 5034 | 534 | EUR | 43,590 |
| 5501 | 501, 502, 503 | USD | 71 |
| 5504 | 503, 504 | USD | 479 |
| 5505 | 509, 510 | EUR | 133 |
| 5506 | 511, 512, 514, 515, 516 | EUR | 63,791 |
| 5507 | 517, 518 | USD | 17,371 |
| 5508 | 519, 520, 522 | EUR | 89,044 |
| 5509 | 520, 521 | EUR | 43 |
| 5513 | 506, 503 | USD | 23,459 |
| 5516 | 505, 216 | USD | 3,863 |
| 5517 | 504, 217, 505, 216 | USD | 2,740 |
| 15000 | 507, 508, 511, 512, 514, 515, 516, 519, 520, 522, 523, 524, 525, 526, 527, 528 | EUR | 133,733 |

Zero for the 58 others: 1003, 1004, 1005, 1006, 1007, 1008, 1010, 1012, 1014, 1101, 1102, 1104, 1107, 2006, 2007, 2008, 2009, 2010, 2011, 2012, 2013, 2014, 2015, 2022, 2201, 2202, 2203, 2209, 2210, 2211, 5001, 5002, 5004, 5005, 5006, 5008, 5010, 5015, 5016, 5018, 5021, 5023, 5024, 5025, 5026, 5027, 5028, 5502, 5503, 5510, 5511, 5512, 5514, 5515, 5518, 5519, 5520, 5521. "Not published": the charge on a share gives its price back (§10).

Residual risks: 1,000 for 1018 and 5,000 for each of 6601 to 6605; zero for every other instrument, callable bonds included.

If a figure disagrees, it stays, with its cause if one is found.

### Results

Between "The protocol of the comparison" and this line nothing was changed after the banks' charges were read. The figures below are those of the committed calculation; what the corrections change follows in "After the review". The EBA gives a figure only for the portfolios where at least five banks have a charge, and counts those banks alone.

**Our 34 charges**, against the banks' (convention chosen in advance, local data):

| | Portfolios | Agree | Strict | Within 1 % of the median | Distance to the median: half, three quarters, nine tenths |
|---|---|---|---|---|---|
| All | 34 | **23** | 10 | 20 | 0.4, 6.7, 58.9 % |
| Single instruments | 21 | 19 | 7 | 16 | 0.3, 0.6, 2.6 % |
| Combinations | 13 | 4 | 3 | 4 | 6.7, 9.7, over 300 % |
| Shares at three months instead (compared **afterwards**) | 34 | 25 | 12 | 22 | 0.4, 3.0, 9.7 % |

The strict count is low because the banks are nearly identical: the central half is often 0.1 % wide, and ours rests on the average value of ten days. On the public data alone, as in CI: 21 of 29.

The 11 gaps:

| Portfolio | Ours | Median | Cause |
|---|---|---|---|
| 1002, 1110 | not published | 4,122, 3,149 | The banks take three months for the maturity of a share, we took a year. Art. 325x(4) leaves it "at the institution's discretion". With three months both are in the central half |
| 1106 | not published | 3,600 | The same, and the short call that offsets the share expires in a week. The banks give it a maturity of three months, as Q&A 2024_7129 asks (reading 1); the committed calculation did not. With both, ours is in the central half |
| 5501, 5504, 5505, 5509, 5516, 5517 | 71, 479, 133, 43, 3,863, 2,740 | 69, 453, 125, 105, 4,169, 3,033 | The six named as fragile in advance: small differences of large jumps. The gap is 0.00 to 0.14 % of the two sides weighted. Our values are ten-day averages, the charge is of 13 June |
| 5507 | 17,371 | 18,797 | Also a small difference (0.64 % of the two sides), not foreseen as one; 2 % under the lower quartile. Explained afterwards by the value of 13 June (below). The upper quartile (35,069) is ours at 30 %, the weight of Turkey's lowest rating, B1, where Art. 138 takes 15 % |
| 1015 | 107 | 97 | A bought call: the charge is its value. The median is that of an option worth 10 % less than its ten-day average, a share about 8 pence lower. Likely, not verified: the database has no price of Aviva |

**Our 58 zeros.** For 47 of them fewer than five banks have a charge. That is weak evidence: the EBA does not say how many banks reported a zero and how many reported nothing. For the 11 others:

| Portfolio | Banks with a charge | Cause |
|---|---|---|
| 2008, 2009, 2010, 2014, 2022, 2202, 2203, 2210, 2211 | 6 to 8 | Euro-area states in euros. The EBA's report (paragraph 113): "exposures to "Italy" were not correctly assigned a 0% risk weight". With the weight of their step our figures are in the range of those banks |
| 2013 | 19 | The United Kingdom in pounds: 0.5 %. Rated AA, Aa3 and AA-, it is of step 1, hence 0 % by Art. 114(2) and 325y(2). Ours would be 3,785 against 3,774 |
| 5510 | 9 | **Our mistake**, not the banks': the bond and the CDS are of two legal entities, which do not offset. Corrected below |

**What the comparison can see**, controls chosen in advance:

| Calculation | Agree, of 34 | Single, of 21 | Combinations, of 13 | Zeros lost, of 58 |
|---|---|---|---|---|
| Right | 23 | 19 | 4 | |
| Every direction reversed | 0 | 0 | 0 | 29 |
| Amounts 5 % too large | 7 | 3 | 4 | 0 |
| Amounts 5 % too small | 6 | 1 | 5 | 0 |
| LGD of 100 % for senior debt | 3 | 3 | 0 | 0 |
| LGD of 60 % for senior debt | 3 | 2 | 1 | 0 |
| Value left out | 7 | 3 | 4 | 0 |
| One credit quality step worse | 3 | 1 | 2 | 0 |
| **Shorts ignored** | **21** | 19 | 2 | 7 |
| **Hedge benefit ratio of 1** | **22** | 19 | 3 | 0 |
| **No scaling by the maturity** | **21** | 17 | 4 | 0 |
| **Euro-area states at their step** | **23** | 19 | 4 | 19 |

So the banks confirm the jump, the LGD, the weights and the directions. They hardly test the offsetting, the hedge benefit ratio and the maturities: these rest on the hand cases and the second implementation.

**After the review.** An independent review found two mistakes. Both corrections were made **after the banks' charges were read**; each rests on an answer the EBA had published before its exercise.

1. *The floor of three months* holds between exposures that offset (Q&A 2024_7129). No portfolio changes side by this alone; 1106 does with shares at three months.
2. *The obligor is the legal entity* (Q&A 2024_7230, "should not be based on an alternative concept such as a "group of issuers/obligors""). By their ISIN (OpenFIGI), bond 519 is issued by Telefonica Emisiones SAU, as paragraph 101 of the EBA's report says, 520 and 521 by Volkswagen International Finance NV, 522 by TotalEnergies Capital International. The CDS name Telefonica SA, Volkswagen AG and Total SA. 5510 goes from 0 to 21,611, 0.1 % under the lower quartile (21,627), and agrees. 5511 goes from 0 to 1,407; four banks have a charge there and the EBA prints no figure. 15000 goes from 133,733 to 146,099, 0.1 % over the upper quartile (145,922): it still agrees, but it was at the median (133,596), so about half of the banks seem to offset within the group. 5509, two bonds of one issuer, still offsets.

| | Portfolios | Agree | Strict | Single instruments | Combinations | Public data (CI) |
|---|---|---|---|---|---|---|
| Committed in advance | 34 | **23** | 10 | 19 of 21 | 4 of 13 | 21 of 29 |
| Corrected by the two Q&As | 35 | 24 | 9 | 19 of 21 | 5 of 14 | 22 of 30 |
| Corrected, shares at three months | 35 | 27 | 12 | 20 of 21 | 7 of 14 | 22 of 30 |

The portfolio more is 5510. The expected zeros are 56, of which ten have a figure, the first two rows of the table above. The controls keep their place: of 35, the shorts ignored 21, a hedge benefit ratio of 1 and no scaling by the maturity 22, against 24 when right.

**Sources of the ratings**, collected before the comparison, most of them read through search summaries and not in the agencies' own releases: [Austria](https://www.oebfa.at/dam/jcr:94a0ac09-3d44-4095-a35d-e8d6779d90bd/Fitch_Republic%20of%20Austria_6Jun2025.pdf), [Belgium](https://www.debtagency.be/en/datafederalstaterating), [Brazil](https://www.gov.br/tesouronacional/en/news/ratings-agency-moody2019s-affirms-brazil2019s-sovereign-credit-rating-and-revises-outlook-to-stable), [France](https://applis.finances.gouv.fr/en/frances-credit-ratings), [Germany](https://www.deutsche-finanzagentur.de/en/federal-funding/government-as-issuer/ratings), [Italy](https://en.ilsole24ore.com/art/public-accounts-today-comes-fitch-rating-heres-how-they-went-before-AHeBfCiC), [Mexico](https://www.fxstreet.com/news/fitch-affirms-mexico-at-bbb-outlook-stable-202504161723), [Netherlands](https://nltimes.nl/2025/03/02/moodys-maintains-netherlands-aaa-rating-citing-economic-strength), [Portugal](https://portugaldecoded.substack.com/p/portugals-credit-rating-upgraded), [Spain](https://www.bloomberg.com/news/articles/2025-09-26/spain-wins-double-upgrade-at-moody-s-and-fitch-on-strong-economy), [Turkey](https://www.bloomberg.com/news/articles/2025-07-25/turkey-upgraded-by-moody-s-to-ba3-on-improved-policymaking), [United Kingdom](https://www.ajbell.co.uk/news/articles/moodys-affirms-uk-credit-rating-and-outlook-budget), [United States](https://www.pbs.org/newshour/economy/moodys-strips-u-s-government-of-top-credit-rating-over-failure-to-rein-in-debt), [other states](https://en.wikipedia.org/wiki/List_of_countries_by_credit_rating), [Allianz](https://www.allianz.com/en/investor_relations/bonds/rating.html), [AT&T](https://investors.att.com/financial-reports/debt), [Aviva](https://www.aviva.com/investors/credit-investors/), [Barclays](https://home.barclays/barclays-investor-relations/credit-ratings.html), [Bayer](https://www.bayer.com/de/investoren/anleihen), [Credit Agricole](https://www.credit-agricole.com/en/finance/debt-and-ratings), [Deutsche Bank](https://investor-relations.db.com/creditors/ratings), [Eli Lilly](https://investor.lilly.com/node/43486), [Eni](https://www.agi.it/economia/news/2025-11-25/eni-moody-s-alza-rating-ad-a3-34361102/), [Orange](https://www.orange.com/en/debt-and-rating), [Pfizer](https://ng.investing.com/news/stock-market-news/pfizer-subsidiary-receives-a2-rating-from-moodys-with-stable-outlook-93CH-1920284), [Stellantis](https://en.ilsole24ore.com/art/moody-s-cuts-stellantis-baa2-rating-AHe7uof), [Telefonica](https://www.telefonica.com/en/shareholders-investors/rating/credit-ratings/), [Total](https://totalenergies.com/node/21546), [UBS](https://www.ubs.com/ratings), [Unilever](https://www.unilever.com/investors/debt-investors), [Vodafone](https://www.vodafone.com/investors/debt-investors), [Volkswagen](https://annualreport2025.volkswagen-group.com/group-management-report/shares-and-bonds/ratings.html). Where a page is later than 13 June 2025 or has no date, the rating is taken as in force because no change in between was found. The sources disagree on Fitch's rating of UBS (A+ or AA; at AA the bond of 2005 would weigh 0.5 % and not 3 %).

**The values of 13 June**, an explanation found by the reviewer after the results, not a part of the count. The banks' charge on one bond or one CDS alone gives its value that day: the charge over the weight is the jump. With these values for the long positions, and the ten-day averages for the short ones, which have no charge alone:

| Portfolio | Ours | With the values of 13 June | Banks: lower quartile, median, upper | Hedge benefit ratio of 1 | No offsetting |
|---|---|---|---|---|---|
| 5504 | 479 | 444 | 444, 453, 453 | 0 | 444 |
| 5507 | 17,371 | 18,137 | 17,721, 18,797, 35,069 | 18,137 | 64,954 |
| 5516 | 3,863 | 4,173 | 4,105, 4,169, 4,593 | 4,173 | 58,289 |
| 5517 | 2,740 | 3,037 | 2,986, 3,033, 3,285 | 614 | 79,106 |

5517 is thus a test of the offsetting and of the hedge benefit ratio together. The same values take 5501, 5505 and 5509 further from the banks (49, 56 and 20): these three stay unexplained but for their fragility.

**Residual risks.** One comparison: 1018, the autocallable, 1,000 for us and for 18 of 19 banks. For the callable bonds (2016, 2017, 5031 to 5034 and the combinations that hold 2016's and 2017's) five to eight banks charge 0.1 %, we charge nothing, and the others are not counted. The tranches have no figure. Outside our list, 1021, a call on the VIX: five banks charge 18,399, consistent with the 1 % of an exotic underlying.

**Planted faults.** 34 single faults in the default risk, the residual risks and their parameters, with the C++ tests alone: 33 were caught. The last, which long a short offsets first when it could offset two, was caught by the second implementation only, and now by a hand case. The reviewer planted 19 others: two passed every test, an unlinked pay-off with the seniority of a share and non-senior debt whose value at the recovery differs from its value at zero. Both now have a hand case and are drawn at random against the second implementation. Twelve more faults, in what the review changed, are all caught by the C++ tests.

### Open

- Nothing of this lot's scope; securitisations and look-through are in §14.

## 12. Lot 5: the United Kingdom and the United States

### Texts

| | `UK` | `US` |
|---|---|---|
| Text | PRA Rulebook: CRR Firms: (CRR) Instrument 2026, PRA2026/1, [appendix 1 of PS1/26](https://www.bankofengland.co.uk/-/media/boe/files/prudential-regulation/policy-statement/2026/january/ps126app1.pdf), 14 January 2026: Market Risk: Advanced Standardised Approach (CRR) Part, Art. 325c to 325ay, and Internal Model Approach (CRR) Part, Art. 325bd(8) | [Final rule](https://www.occ.treas.gov/news-issuances/news-releases/2026/nr-ia-2026-112a.pdf) of the OCC, the Federal Reserve and the FDIC, 10 December 2026 (OCC Bulletin 2026-63): common rule, §§ .202 and .206 to .211, pages 1179 to 1246 |
| In force | 1 January 2027 | 1 January 2028; a bank may delay the revised market risk requirements by six months |
| Status of the text read | the instrument as made; its risk weights and correlations are those of the [consolidated Rulebook](https://www.prarulebook.co.uk/pra-rules/market-risk-advanced-standardised-approach-crr/01-01-2027) at 1 January 2027 | the agencies' release. **Not found in the Federal Register** when checked on 26 December 2026: to be compared with the published version when it appears |

The scope is that of the other rule sets: the sensitivities-based method, the default risk of non-securitisations and the residual risk add-on. In the US the measure for market risk has other components, which are not here.

### What differs from Basel

Everything not in this table is the same figure, read in the text.

| | `UK` | `US` |
|---|---|---|
| Tenor correlations of rates | the formula, not the rounded table (Art. 325af(2)) | the table (§ .209(b)(1)(v)(B)) |
| Rates divided by √2 | mandatory; the seven currencies and the domestic one (Art. 325ae(3)) | at the bank's discretion, taken; the seven only: **the reporting currency is not one of them by itself** (§ .209(b)(1)(iv)) |
| FX pairs divided by √2 | mandatory; the twenty (Art. 325av(4)) | at the bank's discretion, taken; the twenty **without the rouble** (§ .209(b)(7)(ii)) |
| Curvature of rates | one factor per currency (Art. 325l(8), (9)) | **one per curve**, 99.8 % between two (§§ .208(b)(3), .209(d)(3)(i)), or one per currency by election (§ .209(d)(1)): `name` present or absent |
| Credit buckets | Basel's 18; the UK government in bucket 1 whatever its rating (Art. 325ah(1)) | **20**: speculative grade sovereigns 3 % (9), sub-speculative 7 % (17); covered bonds 1.5 % (8), under investment grade 2.5 % (16); other 18, indices 19 and 20 (§ .209(b)(2)(ii)) |
| Rating factor | not limited to buckets 1 to 15 (Art. 325aj), reading 1 | buckets 1 to 17; speculative and sub-speculative grade are one category (§ .209(b)(2)(iv)(A)) |
| Commodities | bucket 3 split: 3a electricity, 3b carbon trading, 60 % and 40 % each, 20 % between them (Art. 325as, 325at(3)) | bucket 3 is carbon alone; **electricity in bucket 6 with gas**, 45 % and 65 %; bucket 12, indices, 30 % and 50 % (§ .209(b)(6)) |
| Default risk weights | Basel's (Art. 325y(1)) | **by bucket and quality**: investment grade 0.6 % (non-US sovereigns), 2.1 % (public sector entities and government-sponsored enterprises), 4.1 % (corporates); speculative 22 %; sub-speculative 50 %; defaulted 100 %, a bucket of its own (§ .210(b)(3)) |
| Loss given default | Basel's (Art. 325w(3), (4)) | also 50 % for senior debt of a US public sector entity, 25 % for debt of a GSE guaranteed by GSEs, 100 % once defaulted (§ .210(b)(1)(iv)) |
| Weight of 0 % | as the standardised approach to credit risk (Art. 325y(2)) | sovereigns only (§ .210(b)(3)(iv)) |
| Maturity choices | equity derivatives at three months (Art. 325x(4)) | a share, or a bond that can be delivered, at the maturity of the derivative it hedges (§ .210(a)(2)(iii)(A)) |
| Residual risks, exempt | as Basel (Art. 325u(4), (4a)) | also options without path-dependent pay-off **or** with two underlyings or fewer (§ .211(b)(1)(iii); the "or" is confirmed on page 542): `simple_option` |

Three things had to become data for this: whether the reporting currency is liquid, the correlation of two curves for curvature, and the default risk weights by bucket. The engine still branches on no jurisdiction.

### Readings

1. **The rating factor and the index buckets, UK.** Art. 325aj gives 50 % unless both buckets have "the same rating category (either investment grade, non-investment grade or unrated)", with no limit to buckets 1 to 15. Taken: bucket 17 is investment grade and 18 is not, as their definitions say, hence 37.5 % between them. As reading 4 of §5 for the CRR. It asks less than Basel of a book long both indices and more of one that hedges one with the other.
2. **Vega of inflation and of the basis, UK.** Art. 325l(7) lists the volatilities of risk-free rates only, as the CRR. Taken: charged, as reading 2 of §5. The second reader's default was no charge.
3. **Several inflation curves, US.** § .208(b)(1)(ii)(A) aggregates "all" of a currency by a sum; § .209(b)(1)(v)(D) gives 99.9 % between two curves. Taken: two factors, the second being void otherwise. As reading 11 of §5.
4. **Vega and curvature of the index buckets, US.** §§ .209(c)(3)(ii)(B) and (d)(3)(ii) take the correlation of two names from the paragraph of buckets 1 to 17, 35 %, and not from that of buckets 19 and 20, 80 %. Taken: 80 %, the delta correlation of the bucket. It is higher for a directional book and lower for a hedged one.
5. **Equity derivatives, US.** § .210(a)(2)(iii)(A)(2) lets a bank "consider any difference in maturity between long and short positions to be 3 months": a cap on the gap between two hedging derivatives (page 604), not a maturity of three months. It needs to know which hedges which. Not implemented; the option of the other texts is refused, which leaves the full gap.
6. **Future realised volatility, US.** § .202 defines an exotic exposure as one in no risk class of the sensitivities-based method "or not captured" by default risk, and names longevity, weather and natural disasters. The preamble (page 546) says that products depending on *implied* volatility are not exotic and is silent on realised volatility. Taken: exotic, 1 %, the more prudent. The second reader took 0.1 %.
7. **A bond's hedged maturity, US.** Accepted on the caller's word that the bond can be delivered into the derivative; the engine does not check it.
8. **An issuer class goes with senior debt, US.** § .210(b)(1)(iv)(D) and (E) name the issuer and not the rank; non-senior debt stays at the 100 % of (A). More prudent for a long; not for a short, which then offsets more. The class is accepted in the bucket `PSE_GSE`, or once defaulted.
9. **A GSE's shares and subordinated debt, US.** § .202 leaves them out of "GSE debt", so out of that bucket, and the rule names no other. Taken: corporates, the higher weight. They still offset the senior debt of the same obligor (§ .210(b)(2)), and what is left of each stays in its own bucket. The engine refuses equity in `PSE_GSE`; it cannot tell a GSE's subordinated debt from that of a public sector entity, which belongs there: the caller's.
10. **An obligor in default, US.** The bucket is of "defaulted positions". One obligor with a defaulted position and another that is not is refused.
11. **Vega in the "other sector" buckets, UK.** Art. 325ai(2) and 325aq(5) prescribe the sum of absolute values for delta; Art. 325ay says nothing of these buckets for vega. Taken: the same sum, the most prudent.

### The caller's, US

Leave out of the default risk charge the exposures to the United States, to the supranational entities and to the development banks named in § .210(a)(1)(i); give one name to the Uniform Mortgage-Backed Securities of two issuers, for default risk (§ .210(b)(2)) and for credit spreads (page 541); decide the exclusions of § .211(b)(2)(ii) to (vi); add to the residual risks the part of an investment fund that § .211(a)(3) sends there, and the options with no maturity or strike, or several, of (a)(2)(iii) and (iv), under the nearest risk of the list; set `zero_weight` only when the conditions of § .210(b)(3)(iv) hold, a weight between zero and the table's being out of reach. `frtb_trade_sensitivities` moves every curve of a currency together, which is the election of § .209(d)(1).

### Independent check

The parameters were read a second time by a separate agent, given the two texts, the earlier reference files and a list of field names, without the C++ or the first reading. It extended `frtb_reference.py` and `frtb_drc_reference.py`. What this list told it: the bucket names, that a covered bond may have a better weight, that rate curves may be separate curvature factors, and that the US has two more loss classes and an exclusion of simple options; not the figures.

The two implementations agreed at the first run. On 8,000 random portfolios (4,000 per text) and 226,272 class charges of the sensitivities-based method the worst difference is $1.4\cdot10^{-15}$ of the gross size; on 8,000 of default risk, $8.6\cdot10^{-15}$; on the residual risks, every pair of risks with every exemption. The comparison aligns the second reader on readings 2 and 6. Half of the portfolios report in Swiss francs, on neither list of liquid rates.

This proves that the figures are those of the texts, not that the readings are the supervisors': no bank's charge under either text is published.

**Planted faults.** 33 single faults in the parameters of the two rule sets, with the C++ tests alone: 30 were caught. The three others, a tenor correlation of the US commodity indices, the refusal of the vega option and a date, are covered by the Python tests, and the first by a C++ test since.

## 13. Lot 5: the route, the audit event and the page

| Piece | Where |
|---|---|
| `GET /api/frtb/portfolios`, `POST /api/frtb/capital` | `api/app/routers/frtb.py`, `frtb_schemas.py` |
| Trial portfolios: `desk`, `rates`, `credit`, `equity` | `api/app/frtb_book.py` |
| Market data, from the stored tables only | `api/app/frtb_market.py` |
| The capital under the five rule sets | `api/app/frtb_capital.py` |
| Event `frtb.capital` and its replay | `api/app/frtb_record.py`, `POST /api/admin/replay/{id}` |
| Page `/frtb` | `web/src/features/frtb/` |

**Trial portfolios, not a visitor's.** The books are written in the code: the request is a name and a day, which is enough to replay it, and no visitor's position enters the audit trail. Swaps, a swaption, a bond, credit default swaps, shares, American calls and a currency forward, all vanilla: the residual risk add-on is zero by construction.

**One answer holds the five texts**, so changing the text on the page runs nothing and leaves no second event.

### Choices

1. **US dollars are the reporting currency under every text**, so that the figures can be compared. A European bank reports in euros and would also carry currency risk on the dollar trades.
2. **The issuers are not companies.** "An industrial company rated BBB" has, at every maturity, the spread of the ICE BofA index of its rating, and a recovery of 40 %: the store has no curve per issuer.
3. **Microsoft is rated AAA**, S&P's and Moody's rating read in the press on 27 December 2026. A constant of `frtb_book.py`, to be revised there.
4. **Without an option chain within four days**, the realised volatility stands for the implied one; it is a warning, and the input is marked as a proxy. A chain that is there but cannot be read or calibrated is an error, not a reason to take the proxy.
5. **Age of the data**: an input older than 7 days is a warning, older than 10 days a refusal. No fallback to another source, and a stored value the library refuses is an error too.
6. **The EU relief is computed whatever the day**, and the page says when it applies. Its options on the maturities of the default risk charge (Art. 495q) are not taken.

### What the page says of itself

The maintainer could not follow the first version, which took the subject as known. Each table now opens with what it shows, each input names its publisher, and a panel says how far the figures can be trusted: five checks, each with its result and **what it leaves open**, then the texts. The panel comes with the list of portfolios (`frtb_text.py`), so it is there when a capital is not, and reading it runs nothing. Its counts (378 of 393, 122 of 151, 24 of 35) are those the comparison tests record, and `test_the_page_says_what_the_comparisons_found` compares the two: whoever updates a comparison must update the page. Two of them need the local file, which CI does not have, and the other figures of the panel are not tested. A review of the first wording found it too kind: it left out the corrections made once the banks' figures were known, and the two passages both implementations had misread.

### The event and its replay

The event holds the request with its day, the date and the hash of each input, and the charges under each text; no market value, no trade. The replay reads each input **at its recorded date**, so new days in the store change nothing, and says what differs: a revised input (`drifted_inputs`), another build (`drifted_code`), or a different result (`not_reproduced`).

The volatility of the share has three things to pin: the chain that was **calibrated**, which may be older than the last one stored; the Treasury rate its surface was built on, an input of its own; and whether it was the implied or the realised one, which are two inputs under two names. An independent review found that a first version pinned none of the three and could report a revision that had not happened.

Its topic, `qm.audit.frtb.v1`, belongs to quant-platform's contract: HadrienT/quant-platform#36, **to be deployed there first**. Until then the events wait in the spool.

### Hidden from visitors

`site_pages.py` hides `/frtb` as long as no administrator has saved the list of pages, or a list saved before the page existed says nothing of it. The panel sends the pages it lists, so that one opened before a page was delivered cannot show it by omission. The admin panel shows it. The accounts of `QM_ADMIN_USERS` always see it.

## 14. Lot 4: securitisations, indices and funds

### Scope

In, under the five rule sets: credit spread risk of securitisations outside the correlation trading portfolio (`CSR_SEC_NON_CTP`) and inside it (`CSR_SEC_CTP`), delta, vega and curvature; the default risk of both; the banking book's risk weight of a tranche by its three approaches; an index as one name or through its constituents; the treatments of a fund. From given sensitivities, values and constituents, as lots 1 and 3.

Out: which instruments belong to the correlation trading portfolio (MAR20.5; Art. 325(6) to (8)), the caller's; the prices and sensitivities of tranches; the internal assessment approach (CRE43, Art. 265); the look-through approach to a re-securitisation; non-performing exposures (CRE45, Art. 269a); SEC-IRBA for a mixed pool or for one of retail and wholesale exposures (CRE44.18, 44.19; Art. 259(2), (3)), and the UK's $p$ from the pool for the latter (Art. 261(1A)); single loan mortgage securitisations (UK Art. 260A, 262A); the US Standardized RWA of securitisations (§§ .42 to .44): the weight is that of the Expanded RWA calculation (§ .133). No route or page: the trial book of the page (§13) holds no securitisation.

| Piece | Where |
|---|---|
| Parameters | `csr_ctp`, `csr_non_ctp`, `SecuritisationRules`, `LookThroughRules` of `frtb_sbm_rules.hpp` |
| Weight of a tranche, the two default risk charges | `risk/regulatory/frtb_securitisation.hpp`, `src/risk/regulatory/frtb_securitisation.cpp` |
| Indices and funds | `risk/regulatory/frtb_look_through.hpp`, `src/risk/regulatory/frtb_look_through.cpp` |
| Bindings `frtb_tranche_risk_weight`, `frtb_securitisation_default_charge`, `frtb_correlation_trading_default_charge`, `frtb_nth_to_default_points`, `frtb_index_*`, `frtb_fund_*` | `bindings/python/bind_frtb.cpp` |
| Hand cases and properties | `tests/testFrtbSecuritisation.cpp`, `tests/testFrtbLookThrough.cpp` |
| Second writing and comparison | `api/tests/frtb_reference.py` (spreads), `api/tests/frtb_securitisation_reference.py`, `api/tests/test_frtb_securitisation_reference.py` |

**Sources.** Basel framework, MAR21 and MAR22, CRE40 to CRE42 and CRE44, versions in force from 2023-01-01. CRR as consolidated on 2026-06-26, Art. 254 to 270, 325i, 325j, 325z to 325ad, 325ak to 325ao, and Delegated Regulation (EU) 2026/1221 (Art. 495o, 495t). UK: PRA2026/1, Market Risk: Advanced Standardised Approach (CRR) Part, and the [Securitisation (CRR) Part](https://www.prarulebook.co.uk/pra-rules/securitisation-crr/01-01-2027) as of 1 January 2027. US: final rule of 10 December 2026, § .205(d), (e), § .209(b)(3), (4), § .210(c), (d), § .132(k), § .133.

### Credit spreads

| | Inside the correlation trading portfolio | Outside |
|---|---|---|
| A factor is | the underlying name × 5 tenors × bond or CDS curve | the tranche × 5 tenors × bond or CDS curve |
| Buckets | those of the non-securitisations, without the indices (MAR21.58, 21.59; Art. 325ak; § .209(b)(3)(ii)): 16, or 18 in the CRR | 25: 8 classes of assets × senior investment grade, non-senior investment grade, the rest; and the other sector (MAR21.62 to 21.67; Art. 325am; § .209(b)(4)(ii)) |
| Inside a bucket | 35 % × 65 % × **99.00 %** (MAR21.60; Art. 325al) | 40 % × 80 % × 99.90 % (MAR21.68; Art. 325an(1)) |
| Between buckets | as the non-securitisations (MAR21.61; Art. 325al) | 0 % (MAR21.70; Art. 325ao(1)) |
| Other sector | absolute values, 0 % with the others (MAR21.61) | absolute values, then **added** to the charge of the others (MAR21.69, 21.71; Art. 325an(2), 325ao(2)); in the US, under the root at 0 % (§ .209(b)(4)(iv)) |

The weights outside the portfolio are Table 8 times 1, 1.25 and 1.75 (MAR21.65, 21.66). The CRR and the UK print the products; the US rounds them to two decimals, so 1.125 % is 1.13 % there.

### The weight of a tranche

A tranche from $A$ to $D$ of a pool of capital $K_A$ weighs 1250 % under $K_A$ and, above it, 12.5 times the average over the slice of $e^{-(x-K_A)/(pK_A)}$ (CRE41.11 to 41.13, 44.23, 44.24; Art. 259(1), 261(1); § .133(a)).

| | Basel | CRR | UK | US |
|---|---|---|---|---|
| Approaches | SEC-IRBA, SEC-ERBA, SEC-SA | the same | the same | SEC-SA only |
| $p$, SEC-SA | 1; 0.5 if simple (CRE41.12, 41.21) | the same (Art. 261, 262) | the same, or at the bank's choice by the formula of SEC-IRBA with $K_A$, within 0.5 to 1, or 0.3 to 0.5 if simple (Art. 261(1), 262) | 0.5 |
| $p$, re-securitisation | 1.5 (CRE41.16) | 1.5 (Art. 269(1)) | 1.5 | 1.5 |
| $W$, re-securitisation | 0 (CRE41.16) | 0 (Art. 269(1)) | 0 | that of the assets that are not securitisations (§ .133(b)(1)) |
| Floor | 15 %; 10 % for a senior simple one; 100 % for a re-securitisation (CRE41.15, 41.18, 41.22) | the same (Art. 261 to 264, 269) | the same | 20 %; 100 % (§ .133(a)(4), (5)); no simple securitisation |
| Delinquency unknown | up to 5 % of the pool at 100 %, more: 1250 % (CRE41.9, 41.10) | the same (Art. 261(2)) | the same | no such rule: refused |
| Cap of a senior tranche | the average weight of the pool (CRE40.50) | the same (Art. 267) | the same | the same, at least 20 % (§ .132(k)) |

SEC-IRBA and SEC-ERBA use a maturity of one year whatever the tranche's (MAR22.34; Art. 325aa(2)): one-year columns only, and $M_T = 1$. The UK says it of Art. 259 and 263 and not of Art. 261, so $p$ from the pool takes the tranche's own maturity there, from one to five years (Art. 257).

### Default risk

**Outside the correlation trading portfolio** the jump is the market value, with no loss given default, which the weight already holds (MAR22.27). Only the same tranche of the same pool offsets, across maturities (MAR22.29, 22.30; Art. 325z(2), (5)); replicating a tranche by others is the caller's (MAR22.30; Art. 325z(3), (4)). A bucket is a class of assets and a region, corporates being one bucket (MAR22.31; Art. 325aa(4)). The weight is 8 % of the banking book's (MAR22.34), which caps a cash position at its value by itself. The buckets are floored at 0 and add up (MAR22.35).

**Inside it** a bucket is an index (MAR22.40, 22.41; Art. 325ad(2)). A tranche takes 8 % of its banking book weight and any other product the weight of its credit quality (MAR22.42, 22.43; Art. 325ad(1)), 0 % included where the non-securitisations have it (MAR22.7; Art. 325y(2); § .210(b)(3)(iv)). The hedge benefit ratio is that of the whole portfolio, and a bucket may be negative (MAR22.44; Art. 325ad(3)); half of what is negative counts:

$$DRC = \max\Big(\sum_b \max(DRC_b, 0) + \tfrac12 \sum_b \min(DRC_b, 0),\ 0\Big)$$

(MAR22.45, with its example of +100 and −100 that give 50; Art. 325ad(4)). The UK floors each bucket at 0 (Art. 325ad(3)), which leaves the second sum empty. In the US the weight of a product that is not a tranche is multiplied by its loss given default (reading 4).

An $N$-th to default on $M$ names is a tranche from $(N-1)/M$ to $N/M$ (MAR22.38; Art. 325ac(3)).

### Indices

`frtb_index_as_one_name` says whether an index may be one sensitivity for delta and curvature, and gives its bucket, which is also that of its vega (MAR21.38; Art. 325i). The choice between one name and the constituents is the bank's, and is to be kept over time (MAR21.32).

| | Basel (MAR21.31 to 21.34) | CRR (Art. 325i) | UK (Art. 325i) | US (§ .205(d)) |
|---|---|---|---|---|
| Listed, 20 names or more, none above 25 % | yes | yes | yes | no condition |
| Largest tenth of the names | less than 60 % | no more than 60 % | no more than 60 % | no condition |
| Capitalisation | USD 40 billion | EUR 40 billion | GBP 32 billion | no condition |
| A sector's bucket | above 75 % | above 75 % | above 75 % | from 75 % |
| Correlation trading portfolio | one factor (21.34(2)); a sector's bucket from 75 % (FAQ1) | one factor; may be looked through until the end of 2029 (Art. 495t) | one factor | a choice, as any index (the definition of the look-through approach, § .202, names these positions) |
| First of the two credit index buckets | 75 % investment grade or more (21.33) | a majority (Art. 325ah(1), Table 4) | a majority (Table 4) | 75 % or more |
| First of the two equity index buckets | 75 % large and advanced or more (21.33) | the same, the text giving no figure (reading 7) | the same (reading 7) | 75 % or more |

For default risk an index outside the correlation trading portfolio is looked through (MAR22.5 and FAQ1; Art. 325v(3)): each constituent defaults alone, with nothing recovered; in the US it loses its own loss given default (§ .205(d)(3)(i)). `frtb_index_default_exposures` takes the revaluation as a function and returns what `frtb_default_risk_charge` reads, so a share of an index offsets the name itself.

### Funds

`frtb_fund_treatments` lists what is open to a position, from what is known of the fund.

| | Basel (MAR21.35 to 21.37, 22.8) | CRR (Art. 104(8), 325j) | UK (Art. 325j) | US (§ .205(e)) |
|---|---|---|---|---|
| All constituents known | look-through | look-through | look-through | look-through |
| Some known | none | from half of the value, 2027 to 2029, as a choice (Art. 495o(1); one approach for all the positions in a fund, Art. 325j(3)) | from half of the value | any part |
| Follows an index | as the index, difference under 1 % | the same | the same | as the index, no figure, if it cannot be looked through (§ .205(e)(3)) |
| Mandate known, daily quotes | worst portfolio of the mandate, or a share of the other sector | the same | the same, or the weight a third party computes | either; the portfolio may be the latest quarterly disclosure |
| As one share: default weight | 15 %, or by the mandate (22.8) | 15 % | 15 % | 50 % |
| As one share: offsets | not in the default risk | each fund apart, everywhere | yes | yes |
| Otherwise | banking book | banking book | banking book | a share of the other sector |

`frtb_fund_as_equity` gives the delta (bucket 11, 70 %) and the default exposure, and says whether each must go in a call of its own.

### Readings

1. **"Added" for vega and curvature.** MAR21.71 and Art. 325ao(2) add the other sector to the charge of the class in the words of the delta. Taken for the three measures: vega and curvature use the delta's correlations between buckets, and a sum has none. The larger figure of the two. That the vegas of this bucket add up in absolute value is written in MAR21.69 and § .209(c)(3)(iii); Art. 325an(2) of the CRR and of the UK says it of the delta.
2. **The largest tenth** of the constituents is rounded up, as the CRR writes it. Basel does not say.
3. **The value of a tranche held through a derivative** is that of the tranche, not of the contract, which is about zero on its first day (MAR22.27, 22.36: the market value of the securitisation exposure). The caller gives it.
4. **US, loss given default inside the correlation trading portfolio.** § .210(d)(3)(iv)(D)(2) gives a product that is not a tranche "the same LGD rates and risk weights" as § .210(b), while its jump is a market value. Both are put in the weight. Basel's MAR22.43 has the weight alone.
5. **Shares of an index** are summed to within $10^{-9}$ before being compared to a threshold: 60 names at 1/80 are 75 %.
6. **"A majority of its individual constituents"**, for a credit index in the CRR and the UK, is more than 50 % by weight, as the other shares of Art. 325i(2). It could be read as a number of names.
7. **Equity indices in the CRR and the UK.** The buckets are named and no share is given. Basel's 75 % is taken.

### The caller's

Whether a tranche is senior, simple or a re-securitisation, and which of the approaches the bank may use (CRE40.41 to 40.47; Art. 254); $K_{SA}$, $K_{IRB}$ and the delinquencies of the pool; an unrated junior tranche not under the next more senior rated one (CRE41.15). The vega of a fund without look-through, 100 % during the relief (Art. 495o(2)), which is already the weight of bucket 11. Under Basel, a net short position in a fund that is not looked through, which MAR21.37 leaves out of the sensitivities and charges at 100 %. The part of a fund that goes to the residual risk add-on through its mandate (MAR21.36(3); § .211(a)(3)). In the US, the two other ways of § .205(d)(3)(ii) and (iii), an index as one default exposure.

### Checks

**No published figure exists to compare with.** The EBA's exercise of 2025 has no securitisation outside the correlation trading portfolio. Its iTraxx tranches are reported by four or five banks and need the capital of the pool, which is not published. The weights of an index's constituents are not in its instructions either.

**The second writing is by the author of the C++**, unlike those of lots 1, 3 and 5: an agreement says that the code does what its author understood, hence the reading below. It integrates the formula of the tranches numerically where the C++ has the closed form.

**The independent reading** was made by an agent told not to open the second writing, the C++ tests or this section before it had read the texts. It found no wrong weight, correlation or table. What follows was checked again in the texts and corrected. The first three were errors, the maturity and the funds and re-securitisations were points it called arguable:

- the 75 % of Basel applied to credit indices in the CRR and the UK, where the text has a majority: an index between 50 and 75 % investment grade weighed 5 % instead of 1.5 %;
- the look-through of a correlation trading index refused in the US;
- no 0 % weight for a sovereign in the correlation trading portfolio;
- a maturity of one year in the UK's $p$ from the pool, which could understate the weight (331 % instead of 535 % for a retail pool at five years);
- partial look-through imposed by the relief, which only allows it; a US fund treated as its index though it can be looked through; $W$ refused in a US re-securitisation;
- nine wrong citations, and the limits of SEC-IRBA, which were not written.

The corrections were then read against the texts by the same agent, which confirmed each of them. It had read this section by then, so that second pass was not blind.

**Verified on the text by the second reader**: the tables, correlations, floors and thresholds of this section, topic by topic, for the five rule sets, the figures being compared by eye, and the citations. The equity indices of the CRR and the UK have no figure to verify (reading 7). **Not verified by it**: what is out of scope; and the two texts of "What will change".

**Planted faults.** 47 single faults in the two new files, the parameters and the aggregation, with the C++ tests alone: 45 were caught. The two others, the hedge benefit ratio of a bucket whose charge is positive and the loss given default of a defaulted name in the US, now have a hand case. Ten more in what the independent reading changed: all caught.

### What will change

- **CRR.** A compromise text that amends the securitisation weights was [published in December 2026](https://blogs.pwc.de/en/regulatory/article/258499/final-eu-securitisation-text-published/). It is not in the consolidated version used here, and it was not read. Its figures will be a change of `SecuritisationRules` and perhaps of the floor's formula.
- **UK.** [PS21/26](https://www.bankofengland.co.uk/prudential-regulation/publication/2026/november/reforms-to-securitisation-requirements-policy-statement), in force on 25 May 2027 for the most part, lowers the floor of certain re-securitisations to 15 % (Art. 269(5)). Not implemented.

### Open

- The constituents of indices and the look-through of funds in the trial portfolios of the page, which need data the database does not have.

## 15. Lot 6: the EBA's other instruments

### The protocol

**Committed before any charge of the sensitivities-based method of these portfolios was read.** What was known: their present and initial values (inputs, as in §10), the number of banks behind each charge, the default risk charges of §11, and the 77 charges of §10.

**Scope.** 94 of the 105 instruments: the 54 of §10 and 40 more, in 40 single portfolios, 28 combinations and 6 aggregated portfolios (10000 to 15000). Left out:

| Instruments | Why |
|---|---|
| 601 to 610 (tranches) and their portfolios, 16000 included | three to five banks and no present value published: nothing to compare with |
| 121 (call on the VIX) | no price of the VIX futures: the underlying is the June future, the strike its level in January or the spot's, and the eight values published spread from 51,662 to 263,134 |

**Convention and agreement**: those of §10, unchanged. The portfolio's currency without the exchange risk of the value, apart from it the same in euros; agreement in the central half of the banks, 1 % beyond its ends included. The strict count and the distance to the median beside it.

**Readings**

1. **Linkers (206, 208, 222) and the inflation swap (223).** One flat breakeven rate per currency (Art. 325l(5)), solved on 223 and used for the three bonds, whose issuer spread is solved on their own value. Indices lag by three months, interpolated. Deflation floor ignored: the ratios are between 1.21 and 1.27. Fixed rate of 223: 1.9 %, assumed.
2. **Resetting currency swap (220).** Each leg at par at every reset but for the basis, one flat spread solved on the value. The risk factor is the dollar's basis over the euro. No exchange rate risk: the notional resets before any flow.
3. **EURIBOR against €STR (221).** Two swaps with two projection curves; the spread it pays is solved. The charge comes from the 99.90 % correlation of two curves of one currency.
4. **Bonds with a call.** 216, 217, 532, 533 and 534 are callable at a make-whole price: a call worth nothing, so a bullet. 531 steps up after May 2029: a bullet to that date. One spread per bond, solved.
5. **Option on the iTraxx (530).** "Short put": a receiver, sold, on 529's index, at the spread that 529's initial value implies. Black on the spread; no knock-out, a default before the expiry is settled at it. The curvature shock of 1.5 % exceeds the spread of 50 bp, and MAR21.8 FAQ7 allows no floor: spreads and hazard rates go below zero.
6. **Collared note (205).** Caplets and floorlets at one normal volatility of 100 bp, assumed; the spread of UBS solved. Each coupon has its own vega.
7. **Autocallable (118).** Black-Scholes with one volatility, solved on the value; 3 % of dividends, assumed; initial level of 28 February. Vega at the last date.
8. **Indices** are one name in bucket 12, without look-through, as the Nikkei in §10. No daily level of the STOXX 600 was found: 120 takes the volatility of 119.
9. **Gold** is carried at the dollar rate, without a lease rate. **Brent**: the July forward is the spot price times 0.977, the front future (74.23, as the press reported the settlement) over the spot on 13 June; the strike follows from the published call and put (72.11 dollars, the twelve-month forward in January being about 72). American options on the forward.
10. **Australian dollar and real**: flat curves at the policy rate. The forward 311 is struck at the spot rate, as 310: our value is then 560,856, the banks' median 552,060.
11. **Euro swaps and swaptions** read, with the local data, the curves of €STR and EURIBOR in place of the government curve, for every portfolio, those of §10 included: what §10 announced for 2207. It moves 77 figures already compared. Known when this was written: 2207 stays a gap (453,122) and 2205 becomes one (37,532), the cure is not one, and the change is kept because the annex asks for the overnight rate as discount curve.

**Where agreement proves little**: 1001, 1108 and 1109 (index level times weight), 4001 and 4002 (gold price times weight), 1011 (worth nothing a week before expiry). The combinations and the aggregates hold the same instruments.

**Values not used to solve anything, against the banks' median**: 101 and 401 are within 0.5 %, 402 within 1.5 % (the figures would give an index level and a gold price back); 311 above. The solved spreads are plausible (Austria 37 bp, the Netherlands 7, Belgium 82, Italy 24, Spain 30, France 39, AXA 121, AT&T 151, over the curve of each currency).

**An error of this protocol.** Its first version, in git, added to reading 5 that the published value excludes a payer. It does not: a payer needs a volatility of 24 %, a receiver 41 %. The results below come back to it.

**Our figures.** Without / with the exchange risk of the value when they differ. Those on shares, indices and gold would give a licensed price back: they are in `frtb_protocol_lot6.json`, beside the local data, whose SHA-256 is `25661bd2eac6f8019844f2d22ad1740ef5e3627d87dad3fe3fcf6ea65e4d84f1`.

| Portfolio | Public data | With the local data |
|---|---|---|
| 2005 | 410,656 / 518,626 | 401,011 / 508,984 |
| 2006 | 146,022 | 146,022 |
| 2008 | 141,357 | 141,357 |
| 2009 | 44,487 | 44,487 |
| 2010 | 61,382 | 61,382 |
| 2011 | 67,800 | 67,800 |
| 2014 | 49,634 | 49,634 |
| 2016 | 69,081 / 176,413 | 69,080 / 176,416 |
| 2017 | 77,477 / 176,569 | 77,575 / 176,681 |
| 2020 | 538,748 | 538,748 |
| 2022 | 96,979 | 96,979 |
| 2023 | 497,512 | 497,512 |
| 3009 | 1,293,845 | 1,293,845 |
| 3011 | 1,020,940 | 1,020,940 |
| 4003 | 579,036 / 593,051 | 579,244 / 593,263 |
| 4004 | 740,694 / 747,892 | 740,650 / 747,847 |
| 5017 | 96,939 / 207,990 | 97,273 / 208,386 |
| 5019 | 70,406 | 70,406 |
| 5020 | 114,482 | 114,482 |
| 5021 | 155,087 | 155,087 |
| 5022 | 240,147 | 240,147 |
| 5023 | 135,407 | 135,407 |
| 5025 | 127,060 | 127,060 |
| 5027 | 165,080 | 165,080 |
| 5030 | 594,716 | 594,716 |
| 5031 | 209,979 | 209,979 |
| 5032 | 237,643 / 339,557 | 238,696 / 340,777 |
| 5033 | 92,312 | 92,312 |
| 5034 | 75,433 | 75,433 |
| 2201 | 124,383 | 124,383 |
| 2202 | 249,348 | 249,348 |
| 2203 | 256,890 | 256,890 |
| 2208 | 95,061 / 211,649 | 95,140 / 211,696 |
| 2210 | 231,827 | 231,827 |
| 2211 | 333,066 | 330,782 |
| 2212 | 504,959 | 499,195 |
| 4402 | 779,991 / 786,807 | 779,959 / 786,782 |
| 5507 | 59,397 / 177,864 | 59,939 / 178,470 |
| 5508 | 351,632 | 351,632 |
| 5509 | 84,806 | 84,806 |
| 5510 | 24,527 | 24,527 |
| 5511 | 155,802 | 155,802 |
| 5512 | 183,255 | 183,255 |
| 5514 | 39,264 | 39,310 |
| 5515 | 61,965 / 160,967 | 62,028 / 161,044 |
| 5516 | 74,685 / 183,565 | 75,074 / 183,959 |
| 5517 | 120,336 / 328,218 | 120,854 / 328,755 |
| 5518 | 329,666 | 327,100 |
| 5519 | 392,461 | 392,461 |
| 5521 | 290,405 | 295,998 |
| 5522 | 1,158,541 | 1,158,541 |
| 12000 | 1,286,921 | 1,292,315 |
| 13000 | 1,723,602 | 1,729,218 |
| 15000 | 690,583 | 687,350 |

### The results

The protocol is the first commit of the pull request (#1087); the charges were read after it. That commit was rewritten once, to take three of our values out (101, 401, 402): they gave licensed prices back. Its charges are unchanged.

| | Portfolios | Agree | Central half, strict | Within 1 % of the median |
|---|---|---|---|---|
| **As committed in advance** | 74 | **59** | | |
| After the correction of 530 | 74 | 60 | 42 | 27 |
| of which single instruments | 40 | 29 | 20 | 17 |
| of which combinations | 28 | 25 | 18 | 9 |
| of which the aggregated portfolios | 6 | 6 | 4 | 1 |
| **With those of §10** | **151** | **122** | 79 | 64 |
| the same in euros, with the exchange risk of the value | 151 | 122 | 87 | 70 |
| On the public data alone, as in CI | 112 | 88 | 58 | 47 |

Half of the 151 are within 1.7 % of the median, three quarters within 6.7 %, nine in ten within 19.9 %. As in §10 the combinations and the aggregates are not independent evidence, and the comparison does not see signs: every delta and vega reversed, 122 agree again. 5 % too much leaves 50, 5 % too little 22, no vega 105.

**One correction after reading the charges, 530.** Alone the sold receiver was over the upper quartile, and with the index bought (5522) it gave 1,158,541, two and a half times the median: the banks' option offsets the index, ours added to it. A put on the index sells its credit risk, so it is a payer. 5522 becomes 578,709 and agrees; 5030 becomes 692,513 and stays a gap. The protection bought by the combination decides it, not the volatility solved.

**The swap curves** (reading 11): of the 77 portfolios of §10, 62 agree instead of 63. 2205 leaves the range (37,532), 2207 does not enter it (453,122) and the two swaptions still ask for two volatilities, 68 and 82 bp: EURIBOR was not the cause.

**Published sensitivities.** 16 more rows with ten banks or more (119, 216, 217, 401, 402): all agree, the delta, vega, repo and both curvature losses of the index option among them.

The gaps of this lot, in the portfolio's currency:

| Portfolio | Ours | Central half | Cause |
|---|---|---|---|
| 1011 | not published | 1 to 178 | An option 20 % out of the money a week before expiry: worth nothing |
| 1015 | not published | 24,422 to 25,189 | Aviva's interim dividend of September is left out. With it (13.1p) the charge falls under the lower quartile: the two treatments enclose the banks |
| 1018 | not published | 115,694 to 167,586 | **Over the whole range of the banks.** One volatility, quoted at the last date and solved on the value: no smile, no term structure. Its vega is two thirds of our charge. Dividends of 2 or 4 % change little. A model with a local volatility would be needed |
| 1019, 1020 | not published | 522,848 to 605,958; 688,569 to 895,158 | Look-through: the EBA's report (paragraph 55) says that some banks decompose the index into its shares. On the index alone (1001) the median is 19 % of the value, not the 15 % of bucket 12. The sensitivities of the banks that do not are ours |
| 1105 | not published | 19,152 to 22,869 | The put of 1012, a gap of §10 for the same reason |
| 2005 | 401,011 | 442,777 to 549,498 | Dollars: in the central half with the exchange risk counted (508,984) |
| 4002, 4005, 4403 | not published | | The same |
| 3009 | 1,293,845 | 1,403,430 to 1,483,629 | **Not explained.** No volatility from 8 to 12 % gives more than 1,308,000, an Australian rate 0.45 point lower 1,319,000 |
| 4402 | 779,959 | 737,952 to 765,449 | Proportional to the forward of Brent in July, which the database does not have: 766,400 with 0.96 of the spot price in place of 0.977 |
| 5027 | 165,080 | 157,961 to 162,613 | **Not explained**, 1.5 % over. The same method is within 0.4 % of the median on the bonds of 2037 and 2040 |
| 5030 | 692,513 | 357,390 to 575,647 | The downward shock of 1.5 % is three times the spread: the payer only loses its small value, so almost the whole delta counts as a loss beyond the delta. The upward loss alone gives 534,957, inside. **Explained in part**: a floor on the shocked spread alone changes nothing, the payer being worth nothing either way; only a bank that also cuts the shock of its delta term to the spread would use the upward loss, and nothing published says that some do |
| 2205 | 37,532 | 34,713 to 35,928 | Above |

In euros, 2016, 2208, 5032, 5507, 5515 and 5516 are 1 to 7 % over the upper quartile, itself among the banks that count the exchange risk; 1103 as 1015.

<details><summary>The charges of this lot</summary>

With the local data. Without / with the exchange risk of the value.

| Portfolio | Ours | Lower quartile | Median | Upper quartile | |
|---|---|---|---|---|---|
| 2005 | 401,011 / 508,984 | 442,777 | 525,778 | 549,498 | gap |
| 2006 | 146,022 | 143,798 | 144,908 | 146,064 |  |
| 2008 | 141,357 | 138,126 | 140,170 | 140,472 |  |
| 2009 | 44,487 | 43,759 | 44,373 | 44,679 |  |
| 2010 | 61,382 | 60,048 | 60,862 | 61,238 |  |
| 2011 | 67,800 | 66,015 | 67,399 | 67,752 |  |
| 2014 | 49,634 | 48,805 | 49,296 | 49,877 |  |
| 2016 | 69,080 / 176,416 | 68,521 | 72,206 | 172,927 |  |
| 2017 | 77,575 / 176,681 | 77,312 | 86,202 | 175,898 |  |
| 2020 | 538,748 | 537,863 | 547,073 | 547,505 |  |
| 2022 | 96,979 | 95,157 | 96,345 | 97,922 |  |
| 2023 | 497,512 | 479,413 | 494,754 | 502,531 |  |
| 3009 | 1,293,845 | 1,403,430 | 1,429,675 | 1,483,629 | gap |
| 3011 | 1,020,940 | 1,021,014 | 1,022,422 | 1,024,447 |  |
| 4003 | 579,244 / 593,263 | 519,918 | 570,371 | 607,014 |  |
| 4004 | 740,650 / 747,847 | 739,598 | 799,030 | 818,877 |  |
| 5017 | 97,273 / 208,386 | 96,555 | 121,933 | 207,967 |  |
| 5019 | 70,406 | 69,939 | 70,528 | 71,191 |  |
| 5020 | 114,482 | 113,135 | 114,449 | 115,109 |  |
| 5021 | 155,087 | 153,314 | 154,665 | 156,337 |  |
| 5022 | 240,147 | 220,359 | 239,370 | 241,830 |  |
| 5023 | 135,407 | 133,590 | 134,881 | 135,377 |  |
| 5025 | 127,060 | 125,484 | 126,717 | 127,481 |  |
| 5027 | 165,080 | 157,961 | 161,175 | 162,613 | gap |
| 5030 | 692,513 | 357,390 | 460,146 | 575,647 | gap |
| 5031 | 209,979 | 210,325 | 212,419 | 219,749 |  |
| 5032 | 238,696 / 340,777 | 232,240 | 245,373 | 333,788 |  |
| 5033 | 92,312 | 88,136 | 92,149 | 93,570 |  |
| 5034 | 75,433 | 68,943 | 74,795 | 75,617 |  |
| 2201 | 124,383 | 121,291 | 122,714 | 128,218 |  |
| 2202 | 249,348 | 242,615 | 246,479 | 248,355 |  |
| 2203 | 256,890 | 250,191 | 254,593 | 256,253 |  |
| 2208 | 95,140 / 211,696 | 95,428 | 105,895 | 206,858 |  |
| 2210 | 231,827 | 226,040 | 229,613 | 231,143 |  |
| 2211 | 330,782 | 327,366 | 329,477 | 335,171 |  |
| 2212 | 499,195 | 491,522 | 504,122 | 512,933 |  |
| 4402 | 779,959 / 786,782 | 737,952 | 760,156 | 765,449 | gap |
| 5507 | 59,939 / 178,470 | 56,736 | 60,042 | 167,560 |  |
| 5508 | 351,632 | 334,791 | 351,150 | 355,656 |  |
| 5509 | 84,806 | 84,204 | 87,759 | 90,233 |  |
| 5510 | 24,527 | 24,428 | 25,610 | 66,296 |  |
| 5511 | 155,802 | 154,006 | 216,987 | 237,424 |  |
| 5512 | 183,255 | 158,711 | 183,559 | 190,322 |  |
| 5514 | 39,310 | 37,703 | 39,459 | 39,993 |  |
| 5515 | 62,028 / 161,044 | 61,785 | 67,355 | 157,565 |  |
| 5516 | 75,074 / 183,959 | 74,536 | 77,589 | 181,409 |  |
| 5517 | 120,854 / 328,755 | 119,682 | 127,253 | 326,013 |  |
| 5518 | 327,100 | 323,858 | 328,673 | 333,727 |  |
| 5519 | 392,461 | 382,136 | 387,512 | 390,126 |  |
| 5521 | 295,998 | 272,969 | 290,596 | 297,107 |  |
| 5522 | 578,709 | 334,066 | 461,969 | 652,462 |  |
| 12000 | 1,292,315 | 1,266,491 | 1,274,602 | 1,299,649 |  |
| 13000 | 1,729,218 | 1,734,452 | 1,753,384 | 1,793,358 |  |
| 15000 | 687,350 | 661,665 | 708,663 | 739,614 |  |
| 1001 | not published | 794,934 | 1,003,702 | 1,069,272 |  |
| 1011 | not published | 1 | 40 | 178 | gap |
| 1015 | not published | 24,422 | 24,930 | 25,189 | gap |
| 1016 | not published | 2,526 | 2,843 | 3,270 |  |
| 1018 | not published | 115,694 | 137,350 | 167,586 | gap |
| 1019 | not published | 522,848 | 581,988 | 605,958 | gap |
| 1020 | not published | 688,569 | 775,287 | 895,158 | gap |
| 2021 | not published | 41,772 | 42,883 | 44,262 |  |
| 4001 | not published | 2,412,869 | 2,596,010 | 2,637,585 |  |
| 4002 | not published | 2,475,875 | 2,629,406 | 2,661,581 | gap |
| 4005 | not published | 4,039,404 | 4,090,381 | 4,182,981 | gap |
| 1103 | not published | 23,672 | 24,328 | 24,777 |  |
| 1105 | not published | 19,152 | 21,435 | 22,869 | gap |
| 1108 | not published | 770,902 | 1,023,667 | 1,036,253 |  |
| 1109 | not published | 762,848 | 1,013,116 | 1,025,849 |  |
| 4401 | not published | 367,556 | 403,418 | 425,471 |  |
| 4403 | not published | 3,044,886 | 3,130,961 | 3,161,846 | gap |
| 11000 | not published | 1,573,540 | 1,583,436 | 1,673,786 |  |
| 14000 | not published | 843,678 | 866,120 | 884,077 |  |
| 10000 | not published | 5,102,455 | 5,161,183 | 5,314,820 |  |

</details>

### What was added to the library

| Piece | Where |
|---|---|
| Factors: breakeven inflation, cross-currency basis, commodity forwards, volatilities of a commodity and of a CDS spread | `risk/market_factors.hpp` |
| European option, autocallable, commodity forward and American option on it, inflation-linked flows, note with a cap and a floor, resetting currency swap, option on a CDS | `risk/trade_risks.hpp`, `src/risk/trade_risks.cpp` |
| Their regulatory classes | `risk/regulatory/frtb_sensitivities.hpp` |
| The instruments and the comparison | `api/tests/frtb_eba_trades.py`, `api/tests/test_frtb_trades.py` |

The adjoint of each is checked against central differences, the autocallable against a Monte Carlo and its one-date formula, the options by parity, the note without its collar against par, the resetting swap by its value of zero without a basis (`tests/testTradeRisks.cpp`). No route nor page uses the new trades.

**Sources of the terms** not in the annex: coupons of the bonds from public listings and the SEC's filing for Mexico 2033; they are consistent with the published values, through solved spreads that are plausible, and that is the only check made on them. Consumer prices: Eurostat's HICP excluding tobacco (2025 = 100). Brent: U.S. Energy Information Administration. Exchange rates of the real and the Australian dollar: European Central Bank.
