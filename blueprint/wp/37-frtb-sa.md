# WP 37 — Market risk capital: the FRTB standardised approach

| | |
|---|---|
| **Status** | *In progress* (2026-12-22). Lot 1 delivered: the sensitivities-based method (delta, vega, curvature) from given sensitivities, for interest rates, non-securitisation credit spreads, equities, commodities and foreign exchange, under Basel and the CRR, with its Python binding, a second implementation and the comparison with the EBA's 2025 exercise. Lots 2 to 5 (§8) remain; the issue is #816. |
| **Depends on** | nothing in this repository for lot 1; WP 17 (AAD) and the pricers for lot 2 |
| **Unlocks** | a capital figure for a portfolio of the site; the cost of capital of a hedge; the UK and US variants as data |

## 1. Why

A trading desk is charged capital on its sensitivities. The rule is public, long, and full of details that are easy to misread, so an implementation is only worth what it was checked against. Three checks are used here: hand calculations from the paragraphs, a second implementation written from the text without seeing the first, and the charges the banks themselves reported to the European Banking Authority on common portfolios.

## 2. Scope of lot 1

In: the sensitivities-based method (SBM) from **given** net sensitivities and curvature results; five risk classes; the three correlation scenarios; the rule sets `BASEL`, `EU` and `EU_RELIEF`.

Out, and refused by name (`risk_class_from_name`): credit spread risk of securitisations (`CSR_SEC_NON_CTP`, `CSR_SEC_CTP`), the default risk charge (`DRC`, MAR22) and the residual risk add-on (`RRAO`, MAR23). The result is therefore a part of the standardised approach, never the whole of it.

Also out: computing the sensitivities and assigning them to the prescribed tenors (lot 2; a tenor that is not prescribed is refused); look-through of indices and funds (MAR21.31 to 21.36, Art. 325i and 325j); the multiplier of Art. 495v; any API route or page.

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

The UK and US texts are not implemented; each is a function returning a `RuleSet`.

## 5. Readings

Passages that can be read in more than one way, and what the code does. None was chosen to fit a published figure.

1. **A bond against a CDS of one issuer, CRR: settled.** Art. 325m(1) defines one factor per issuer and tenor, Art. 325ai(1) a 99.90 % correlation between two curves. EBA Q&A 2023_6746 (final, 16 June 2023) answers: two curves at 99.90 % for delta, one curve specific to the issuer for curvature. The code does both. The second implementation had read Art. 325m(1) alone and netted them; its default follows the Q&A since.
2. **Vega of inflation and of the basis, CRR.** Art. 325l(7) lists the implied volatilities of risk-free rates only; Art. 325l(1) counts inflation and basis among the class's factors and MAR21.8 FAQ4 charges them. Taken: charged in both rule sets. The EBA's portfolios 40, 41 and 45 contain such vegas and the banks charge them.
3. **Correlation of that vega with the vega of yields.** MAR21.93 gives rates the product of an option-maturity and a residual-maturity term, and no delta correlation; MAR21.94 brings the delta correlation in for the other classes only. These vegas have no residual maturity, so only the option term is left. Most banks apply 40 % and 0 % as well (§7). Both are in the code: `VegaRules::girr_delta_correlation`, false by default until the maintainer decides. The option was added knowing that it moves the match with the EBA's medians from 374 to 378 rows; that is a fact about the banks, not an argument about the text.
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

They differed by reading, not by error, on three points of the CRR: reading 1, since settled by the EBA; reading 2, which the reference holds the other way by default (the comparison aligns them and a test records both answers); and the zero commodity maturity, which it maps to 0.25 years. It also has no 1.5 % weight for the best covered bonds, which the C++ took from MAR21.53 (footnote 17) and Art. 325ah(1): those are excluded from the random portfolios and checked by hand and by the EBA's portfolio 9.

An agreement does not exclude that both misread a passage in the same way; §7 is the check against that.

## 7. The EBA's portfolios

Annex X of the benchmarking standards (Implementing Regulation (EU) 2016/2070) defines 387 portfolios for the validation of the aggregation as **sensitivities and curvature results already computed**: nothing is priced, and every one can be compared exactly. The EBA's report on the 2025 exercise prints, for 386 of them (E117 is absent), 393 rows of statistics (minimum, quartiles, maximum) of the banks' charges, in the high correlation scenario, in whole units. Only 10 banks submitted these portfolios.

**374 of 393 medians are met to the unit; all 393 figures are within the banks' range.** Reporting currency EUR, ERM II bands DKK 2.25 % and BGN 15 % (the exercise predates the changeover); for FX curvature, where the annex has a bucket for the euro itself, USD, which plays no part in figures given as curvature results.

What that is worth: 158 of the 393 rows hold one instrument, so they check a weight and little else; of the 235 others, 216 match (91.9 %). 16 medians are zero. Each row has 8 to 10 banks, and only the high correlation scenario is published.

| Class | Delta | Vega | Curvature |
|---|---|---|---|
| Interest rates | 36 / 38 | 8 / 12 | 8 / 8 |
| Credit spreads | 44 / 46 | 21 / 22 | 36 / 42 |
| Equities | 50 / 50 | 37 / 37 | 29 / 29 |
| Commodities | 32 / 32 | 20 / 20 | 29 / 31 |
| Foreign exchange | 8 / 8 | 8 / 8 | 8 / 10 |

The 19 others:

| Portfolio | Ours | Median | Quartiles | Range | Cause |
|---|---|---|---|---|---|
| G040 rates vega | 250.0 | 664 | 250 to 664 | 0 to 664 | A: with a 40 % factor we get 664 |
| G041 rates vega | 0.0 | 707 | 354 to 707 | 0 to 707 | A: with 0 %, 707; 354 is the average of the two groups |
| G045, G054 rates vega | 3524.7 | 3543 | 3525 to 3543 | 0 to 3543 (4573) | A: with the delta correlations, 3543 |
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

- **A. Vega of inflation and of the basis**: reading 3. The EBA notes "some dispersion in portfolio 40 and 41" (paragraph 94) without a cause. The four rows match with the other reading.
- **B. The Danish krone's interest rate weights**: consistent with full weights, the text before Art. 325bd(5a). The EBA names 54 and 56 as inconsistent (paragraph 93).
- **C. The rating factor and the index buckets**: reading 4. The figures are consistent with three readings of today's text (always; only between 19 and 20; never) and, in N035, N038, N056 and N094, with the old one. Where the literal reading is not the median it is the lower quartile, or the upper one in N059; it is the median in N035, N038, N056, N061, N062, N094 and N097.
- **D. Two names of an index bucket.** The maxima are what the old 35 % gives instead of 80 %; the figures 15540 and 7267 were not identified.
- **E. Not identified.** Ours is the lower quartile. Tried without success, one at a time: another tie rule, the clamped $S_b$, no $\psi$, unsquared correlations, the scenario applied before the square.

**Matches that prove less.** With an even number of banks the median is an average of two, and where neither quartile equals it a match can be the middle of two groups. In G034 delta, ours is 1049.3 and the median 1049, between groups at 1048 and 1050: 1048 is the krone at full weight, so this row, counted as a match, points to cause B and not to our weights; what gives 1050 was not identified. The same caution applies to N043 delta (2824, 2846, 2847), N104 delta (2821, 2846, 2938), N062 vega (1318, 1394, 1415), N064 vega (3228, 3279, 3283) and N104 vega (3200, 3279, 3381).

What this does not show: the medium and low scenarios (not published), any sensitivity computed from a trade, and more than the practice of ten banks. The annex used is the version of the 2026 standards, the results those of the 2025 exercise; the 374 matches say that the portfolios did not change in between, at least for those.

**Rights.** The figures are © EBA, reproduced under its legal notice and reformatted; the annex is a legislative text under the EUR-Lex terms. `api/tests/data/frtb_eba_2025.NOTICE` has the sources; the repository's MIT licence does not cover that file.

## 8. Lots

1. **SBM from given sensitivities.** Delivered.
2. **Sensitivities from trades**: the definitions of MAR21.15 to 21.26 and Art. 325r to 325t on the library's pricers, the assignment to the prescribed tenors, the curvature shocks (`curvature_loss` and `curvature_risk_weight` are there for it). Checked on the EBA's instruments, whose sensitivities are published.
3. **Default risk charge** (MAR22; Art. 325v to 325ad), non-securitisations first.
4. **Residual risk add-on** (MAR23; Art. 325u), the two securitisation classes, look-through of indices and funds.
5. **UK and US rule sets**, as data; then the route, the page and the audit event.

## 9. Acceptance criteria

| Lot 1 | |
|---|---|
| Every parameter has its paragraph; Table 2 is checked entry by entry against the printed table | met |
| Hand cases for each class and measure, the worked examples of the footnotes of MAR21 (13, 14, 18, 21) and MAR21.4(2), 21.101 | met; MAR21 has no worked portfolio |
| Properties: homogeneity, sign symmetry of delta and vega, perfect hedges, order and splits, bucket permutation, scenario ordering, no curvature for a linear trade | met |
| Second implementation within $10^{-12}$ of the gross size on thousands of portfolios | met |
| Each EBA row at the median or with a written cause; no parameter tuned | met, except that three pairs of rows (N087/N088, C080/C081, F022/F023) and N103/N104 have a cause located but not reproduced |
| Refusals name what is missing: a class, a tenor, a currency outside ISO 4217, a field without a meaning for the class, a charge that overflows, a call without a rule set or a reporting currency | met |
