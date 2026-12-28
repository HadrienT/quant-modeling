# WP 38: ISDA SIMM for every risk class, and its back-test per netting set

| | |
|---|---|
| **Status** | *Done* (2026-12-28): lot 1 delivered (six risk classes at version 2.9+2606, parameters per version, comparison with an independent implementation). The site shows version 2.8+2512: the maintainer kept that default on 2026-12-26, section 7 says what a change would move. Lot 2 (the back-test per netting set): protocol approved and frozen, run once on 2026-12-27, report approved by the maintainer on 2026-12-28 (quant-research, `studies/simm-backtest/note.md`). Nothing remains; #817 is closed |
| **Depends on** | WP 23 (§5.3, §14.10: SIMM of the rates of one currency, on every path; §14.11: the same on the card) |
| **Unlocks** | an initial margin for netting sets with equity options, FX or two currencies, which the xVA page projects by regression today; the SIMM of a book against its own P&L (lot 2) |
| **Reference** | ISDA SIMM Methodology, version 2.9+2606 (based on v2.9+2606.4, 07 October 2026), in force since 5 December 2026: <https://www.isda.org/a/ZYxiE/ISDA-SIMM_v2.92606_PUBLIC.pdf>. "§n" in this file is a paragraph of that document, except §1 to §8 of this file, written "section n" |

ISDA's document is published for a market participant's own transactions; a
service provider needs a licence. This implementation is a study.

## 1. Why

`risk/simm.hpp` knew one risk class in one currency. A desk's netting set has
several, and what is hard in SIMM is not in that corner: buckets, residual
buckets, concentration, volatility groups that depend on the calculation
currency, product classes that do not offset. The regulator now asks each firm
to show that the margin covers its own netting sets (section 6): that needs the
whole calculation first.

## 2. Scope

| In lot 1 | Where |
|---|---|
| Interest rate: several currencies and sub-curves, inflation, cross-currency basis | `risk/simm_portfolio.hpp` |
| Credit qualifying (with base correlation) and non-qualifying, equity, commodity, FX | the same |
| Delta, vega, curvature, concentration, the four product classes, section L of the methodology (add-ons and multipliers) | the same |
| Parameters per version | `src/risk/simm_parameters/isda-simm-<version>.json`, `scripts/gen_simm_parameters.py`, `risk/simm_parameters.hpp` |
| SIMM on every path, CPU and card, under the version named | `risk/simm_math.hpp`, `ExposureSimulationSettings::simm_version` |
| Python | `qm.simm_margin(records, calculation_currency, version, side)`, `qm.simm_versions()`; a fifth argument, `parameters`, takes the figures of a version the library does not hold (lot 2) |

Out of lot 1: producing the sensitivities of equity, FX and credit trades (the
input is a list of sensitivities); SIMM of these classes on every path; a page.

## 3. Versions

| Version | Effective | Covers here | Used by |
|---|---|---|---|
| 2.8+2512 | 2026-07-11 | the rates of one currency and one sub-curve | the default: the site, and every xVA recorded before 2026-12-22 |
| 2.9+2606 | 2026-12-05 | everything | who names it |

- One data file per version; every table carries its paragraph; the generated
  `src/risk/simm_parameters.cpp` holds them all, and a pytest fails when it
  drifts from the files. The generator refuses a correlation matrix that is not
  symmetric, which is what a cell shifted by the extraction of a PDF looks like.
- **The tables of 2.9+2606 were read twice from the PDF**, by the order of the
  text and by the position of the words on the page, with equal results, then
  against the page images; a C++ test repeats a sample typed from the images.
- `simm::default_version` is the one place that says what is used when nothing
  is named. `XvaRequest.simm_version` names one; the response says which
  (`initial_margin.simm_today.version`).
- **Replay.** The audit record holds the request, so the version. A record
  older than the field is replayed under 2.8+2512 whatever the default is
  (`xva_record.FIRST_RECORDED_SIMM_VERSION`; the test replays one while the
  default is another). The methodology text of a response names the version of
  that response. The margins of 2.8+2512 are the
  same to the bit as before this lot (80,000 random ones compared, four
  currency groups), and one is pinned in `testSimm.cpp`.
- A version transcribed for rates only refuses anything else, by name.

## 4. The calculation

Within a product class (§6), for each risk class:

- **Net sensitivities** $s_k$ per risk factor (§14 to §19), then
  $WS_k = RW_k\, s_k\, CR_k$ with
  $CR = \max\!\big(1, \sqrt{|\sum s| / T}\big)$ (§7b, §8b). The sum is over
  the currency for rates (inflation in, basis out), over the issuer whatever
  the vertex and payment currency for credit, and is $s_k$ alone for equity,
  commodity and FX.
- **Within a bucket** (§7c, §8c)
  $K_b^2 = \sum_k WS_k^2 + \sum_{k \ne l} \rho_{kl} f_{kl} WS_k WS_l$,
  $f_{kl} = \min(CR_k, CR_l)/\max(CR_k, CR_l)$; for rates $f = 1$ and
  $\rho$ is the vertices' times $\phi$ between two sub-curves (§36).
- **Across buckets** (§7d, §8d)
  $\sqrt{\sum_b K_b^2 + \sum_{b \ne c} \gamma_{bc}\, g_{bc}\, S_b S_c} + K_{residual}$,
  $S_b = \max(\min(\sum_k WS_k, K_b), -K_b)$; $g$ is the ratio of the
  concentration factors for rates, 1 elsewhere.
- **Vega** (§10): $VR_k = \sum_j \sigma_{kj}\, \partial V/\partial\sigma$ for
  rates and credit; for equity, commodity and FX, times $HVR$, with
  $\sigma = RW \sqrt{365/14}\,/\,\Phi^{-1}(99\,\%)$. Then as the delta, with
  $VRW$ and the vega thresholds.
- **Curvature** (§11): $CVR_k = \sum_j SF(t_j)\, \sigma_{kj}\, \partial V/\partial\sigma$,
  $SF(t) = \tfrac12 \min(1, 14\text{ days}/t)$; aggregated with $\rho^2$ and
  $\gamma^2$, no concentration;
  $\max\!\big(\sum CVR + \lambda \sqrt{\cdot},\, 0\big)$,
  $\lambda = (\Phi^{-1}(99.5\,\%)^2 - 1)(1 + \theta) - \theta$,
  $\theta = \min(\sum CVR / \sum |CVR|,\, 0)$; the residual bucket apart; times
  $HVR^{-2}$ for rates only. Zero for the volatility indexes (§11b).
- **Base correlation** (§13): $\sqrt{\sum\sum \rho\, WS\, WS}$, no concentration.

$IM_X$ is their sum (§5);
$SIMM_{product} = \sqrt{\sum_{r,s} \psi_{rs} IM_r IM_s}$ (§6, §88); SIMM is the
sum over the product classes. Section L adds
$AddOnFixed + \sum_p AddOnFactor_p Notional_p + \sum (MS - 1)\, SIMM_{product}$,
$MS \ge 1$.

**Currency.** Figures are in USD, the thresholds' currency. The *calculation
currency* is not a unit here: it removes its own FX delta factor (§19, §28,
§69) and picks the FX risk weights (§69) and correlations (§72).

**Side.** The amounts are the changes of value to the firm that computes. As
they stand they give the margin it **collects**; the margin it **posts** is the
one its counterparty collects, on the same trades with every sensitivity
negated. Delta, vega and base correlation do not see the sign; the curvature
does. The holder of a one-month index option with a vega of 100,000 USD a point
collects 5.92 M and posts 0.56 M. The methodology never says whose margin it
computes, so `simm_margin` asks for the side and returns it. The terms of
section L have no sign.

**Input.** Rows of ISDA's Common Risk Interchange Format: `ProductClass,
RiskType, Qualifier, Bucket, Label1, Label2, Amount, AmountCurrency, AmountUSD`.
Refused, with the row:

- an unknown product class, risk type, bucket, tenor or sub-curve; a currency
  that is not an active code of ISO 4217 (CNH is accepted beside them, and ZWL,
  which §67 names): three other capitals would pass for a high-volatility
  currency;
- a label, a bucket or, on a parameter, a product class the risk type does not
  have;
- a missing amount in USD; `Amount` and `AmountUSD` of opposite signs, or
  different when the currency is USD or the row is a pure number;
- one name in two buckets, delta and vega together (§38 assigns an issuer to
  one; read the same way for tranches, equities and commodities): opposite
  positions would not net;
- a non-qualifying tranche without a group name, or with two (§48, B9);
- a multiplier below 1; an add-on factor without a notional, and a notional
  without a factor, which would add nothing.

One thing is ignored, because §28 says to: the calculation currency's own FX
sensitivity.

## 5. What the text leaves open

The first list of readings is in commit 85267a11 (A1 to A10 there), before the
other implementation's own list was opened. It is not a blind list: its author
had already seen that implementation's portfolio generator and part of its
script of alternative readings. The *calculation* was committed before any of
that (c0027b58) and its formulas have not changed since. A review of 22 December
2026 then wrote a third list from the PDF alone, before opening the code, this
file or the other implementation; what it found that both had missed is marked
"review" below.

**Vega amounts.** `simm_margin` takes $\sigma\,\partial V/\partial\sigma$ for
rates, inflation and credit, and $\partial V/\partial\sigma$ per volatility
point for equity, commodity and FX. §10a makes $\sigma$ a market quote only
the firm knows, §10b derives it from the risk weight, §30 sets the unit (20 %
is 20). ISDA's public description of the file says the same: "Vega times
Volatility for IR/Credit; Vega for Equity, Commodity, FX" ([CRIF], §2.8). So no
conversion is needed anywhere.

Two outside witnesses, besides the PDF: [CRIF], ISDA's *Risk Data Standards*
v1.36 (2017, marked "subject to substantive change"), and [ORE], the SIMM of
the Open Source Risk Engine (master, read 2026-12-22), a third implementation.
They are evidence of usage, not of the 2.9 text.

**Whose margin** (review; the whole text is silent). Section 4, "Side". Usage is
not in doubt: [ORE] multiplies the curvature exposures by -1 on the post side.
On the other implementation's portfolios the two sides differ for 1,351 of 2,984
small ones (median 21 %) and for all 1,000 mixed ones (median 0.7 %, −92 to
+341 %). SIMM on every path (`exposure_engine.cpp`) copies the margin collected
into the margin posted: section 7 says which figures that touches.

**Settled by the text or by [CRIF].**

| Passage | Reading | By |
|---|---|---|
| Vega amounts (§10a, §10b) | above | [CRIF] §2.8; [ORE] |
| $HVR$ in the curvature of equity, commodity, FX (§11a cites "10(a-c)") | No: §11a writes its formula without it, §10c writes it apart from $\sigma$ | §11a; [ORE] |
| Concentration by product class or for the portfolio | By product class | §6: "all those risks are kept separate" |
| Scaling function: formula or rounded table (§11a) | Formula | §11a: "example table" |
| Inflation in the vega concentration (§10d) | In: the sum is over every $k$ of the currency | §10d; [ORE] |
| Cross-currency basis in $S_b$ (§7d) | In: the sum is over every $WS_{k,i}$ | §7d; [ORE] |
| USDJPY and JPYUSD (§19) | One factor | [CRIF] §2.8: "can be in either order"; §69 is symmetric |
| Add-on factor (section L) | 5 is 5 % | [CRIF] §2.10; [ORE] |
| Total notional (section L) | Sum of the absolute rows, each row a trade | section L: "sum of the absolute trade notionals" |
| "Annex A" (§6) | Section L; there is no Annex A | the formulas are there |

**Not settled.** Both implementations took the same reading, so their
agreement proves nothing on these lines. The effect is that of the *other*
reading on the total: median and range over the portfolios it changes, among
3,000 small ones that isolate a feature and 1,000 mixed ones; the portfolios
are random, so it says where a reading matters, not what it costs a real
netting set.

| # | Passage | Reading taken | The other one, and its effect | Recommendation |
|---|---|---|---|---|
| B1 | §8b, §16, §48: concentration of non-qualifying credit, "same issuer and seniority" | By tranche (`Qualifier`) | By group (CMBX): small 7 changed, median 30 %, +14.5 to +30.9 %; mixed 186, −2.7 to +2.2 % | Keep: §16 makes the tranche the risk factor, and [ORE] does the same. **Ask ISDA**: the other reading usually asks for more |
| B2 | CNH, in no list (§33, §67, §80) | As written: high volatility for rates, regular for FX, category 3, apart from CNY | CNH as CNY: small 5 changed, median 42 %, −85.9 to +0.1 %; mixed 335, −66 to +7.9 %. **[ORE] maps CNH to CNY** in every risk type (`Crif::currencyOverrides`, whose comment asks whether it should), so a dealer may well too: +100,000 of 10y PV01 in CNY against −100,000 in CNH is 9.6 M here and nothing there | Keep, usually the higher margin. **Ask ISDA** before a real CNH book |
| B3 | §61, §64, §65: commodity bucket 16, zero correlation, not called residual | An ordinary bucket | Added outside the root: small 38 changed, median 8.5 %, −9.2 to +28.6 %; mixed 379, −0.03 to +25.7 % | Keep: only "Residual" is treated apart in §8d; [ORE] does the same |
| B4 | §10a, §10c: inflation volatility by expiry or by currency | One factor per currency; expiries only set $SF$ | One per expiry: small 4 changed, median 9.2 %, +2.4 to +37.2 %; mixed 152, under 0.12 % | Keep: §10c defines "the inflation vega" as one sum, and no correlation is given; [ORE] does the same in the curvature |
| B5 | §11a: netting across expiries for rates and credit | The expiry is the factor (§10a); two meet through $\rho^2$ | Netted per currency or issuer: small 116 changed, median 1 %, −93.4 to +12.7 %; mixed 590, −0.7 to +0.3 % | Keep; [ORE] does the same |
| B7 | §15, §11b: credit curvature across payment currencies | Factors apart, as for vega | Netted: small 3 changed, −1.0 to +0.1 %; mixed 16, under 0.003 % | Keep |
| B8 | §36: sub-curve correlation "(to one decimal place)" 97.2 % | 0.972 | 0.9715 or 0.9725: at most 0.8 % | Keep |
| B9 | §48: a tranche with no group name | Refused | A group of its own, 50 % with another such tranche, or, as [ORE] compares the labels, one group of all blanks, 85 %: 3.64 M against 4.04 M on two equal tranches (review) | Keep: whoever writes the row knows the group |
| B10 | `Label2` of credit rows: payment currency (§15), group (§48) | An agreement between the two implementations | [CRIF] of 2017 says "Sec" for a securitisation, blank for non-qualifying; [ORE] reads the group there since SIMM 2.2, as here. A row with "Sec" is refused here | Check against the current CRIF, which is for licensees |
| B11 | §17, §58: a delta to a volatility index (a VIX future) (review) | Both inputs are accepted: `Risk_EquityVol` in bucket 12, or `Risk_Equity` in bucket 12 at its risk weight of 16 | §17: the index risk "should be treated as equity volatility risk", so the vega. Not measured | Send it as `Risk_EquityVol`; the table has a delta weight for bucket 12, so the other row is not refused |
| B12 | §10a, §15: credit vega has five expiries, 1y to 10y; index options are mostly under six months (review) | A shorter tenor is refused; the caller maps to 1y | Its own expiry: $SF$ is 1.9 % at one year and 23 % at one month, twelve times the curvature | **Ask ISDA**: the text gives no vertex for the usual credit option |
| B13 | §11a: $SF$ at the standard tenor the vega is put on, or at the option's true expiry (review) | At the tenor: that is all a row carries | At the true expiry, then spread, as SIMM on every path did until #825: the same at a tenor, less between two, $SF$ being convex. −22 % of the curvature at 45 days, −12 % at 9 months, −11 % at 18 months, −6 % at 4 years | Keep. The per-path engine does the same since #825 (`AnOptionBetweenTwoTenorsHasTheCurvatureOfItsRows`) |
| B14 | §73, §11c: is 50 % for "vega and curvature" already the curvature's, or squared like the others (review) | Squared, 25 % | 50 %: small 15 changed, −12 to +2.5 %; mixed at most 0.6 % | Keep: §11c squares every $\rho$; [ORE] does the same |

B6 of the first version said that [ORE] nets an issuer's vertices before taking
$\lvert CVR\rvert$. It does not: its credit classes take the absolute value row
by row, as here; only equity, commodity and FX net by name. The review found the
misreading. One more difference with [ORE]: it accepts a product class multiplier
under 1.

The input also departs from the 2017 [CRIF] where the methodology has moved
since: equity has a bucket 12, commodity a bucket 17, USD a Municipal curve.

## 6. Lots

**Lot 1: the calculation** (delivered 2026-12-22). Sections 2 to 5 and 7.

Acceptance:

1. Every parameter with its paragraph, two readings of the PDF equal. *Done.*
2. A case worked by hand for each risk class and margin type; homogeneity below
   the thresholds, independence of the order and of how rows are split,
   opposite positions leaving nothing, the margin posted equal to the margin
   collected on the opposite book. *Done, `tests/testSimmPortfolio.cpp`. The
   review planted 14 faults of one line in the aggregation: 11 passed the first
   version of these tests. With the
   cases added since, and with the sample of acceptance 4, each on its own: none
   does.**
3. A book of one currency gives the per-path engine's figure under the same
   version. *Done: the aggregation to 1e-13, both versions, four currency
   groups; and, since #825, options at any expiry given to both, margin
   collected and posted, to 1e-12 of the gross vega (B13).*
4. **An independent implementation**, written from the public document by
   someone who has not seen this code, gives the same figures on thousands of
   random portfolios: `scripts/compare_simm_oracle.py`. ISDA's own test cases
   are for its members. *Done 2026-12-22, on the margin collected and on the
   margin posted (the other implementation has no side: it is run on the opposite
   amounts): its 4,000 portfolios, but for two with a notional and no factor,
   refused here since the review, and 5,000 drawn by the script (seed 38; 595,133
   rows in all). **491,302 figures that are not zero**, out of 2,285,492 compared,
   equal to 1e-9 in relative terms, but for seven curvature margins left by terms
   that cancel, off by at most 2e-6 USD. No disagreement: no bug on either side,
   no passage read two ways. Not shown by it: the passages both read alike without
   the text settling them (section 5), and the refusals, not compared.*
   **In the CI**: 127 of its portfolios with their margins on both sides
   (`tests/data/simm_oracle/`, synthetic, written by `--fixture`): the first of each
   of its features and its ten smallest mixed ones, chosen without looking at the
   figures. One feature is not there, the notional add-on alone: its two
   portfolios are the two refused. Its code is in the repository quant-research,
   `studies/simm-backtest/oracle/`.
5. The per-path SIMM keeps its numbers on the CPU, and the card's stays the
   CPU's within the tolerances of WP 23. *Done: the margins
   of the former engine and 80,000 random ones are the same bits on the CPU; the
   17 `GpuExposureTest` pass on the V100s, 2.9+2606 included.*

**Lot 2: the back-test per netting set** (second version of the protocol written
2026-12-22 after a referee's report, frozen by the tag `simm-backtest-protocol-v2`
and run once on 2026-12-27; report approved on 2026-12-28, quant-research
`studies/simm-backtest/note.md`). What Article 14(3)
of Delegated Regulation (EU) 2016/2251 requires and Article 24 of the EBA's final
draft RTS on the authorisation of initial margin models (EBA/RTS/2026/09, 14
December 2026) describes. It is a final draft: not yet adopted, planned to apply
from 1 January 2028 to the largest counterparties.

The study is in the repository quant-research, `studies/simm-backtest`: the
protocol (`protocol/protocol.md`, the one that binds), the books, the counting,
their tests. The margin stays here. What the protocol fixes, in short:

- **Netting sets.** Eleven, rebuilt every day: 2y and 10y swaps, a seasoned swap
  book, a 2s10s steepener, a 2s5s10s butterfly, a dollar and euro book, a EUR/USD
  forward, and on the S&P 500 a hedged straddle, a skew position, a calendar
  spread and a book of twenty-five options. The hedged ones are where SIMM should do
  badly: it nets equity vega across strikes and expiries (§10c), and the
  butterfly rests on three correlations.
- **Both sides of each.** The margin collected covers a rise in value to us, the
  margin posted a fall. For the option books the two margins differ by the
  curvature, so one side says nothing of the other: 22 back-tests.
- **Change in value.** The same trades priced again ten business days
  later, with the passage of time, no cash flow in the window.
  The reading at a constant clock is given beside it.
- **Zones** (Article 24(1)(f)(ii)), by the "probability that the observed
  deviations are compatible with a model that fulfils regulatory requirements":
  green from 5 %, red "lower than 0.01%". The text does not say which
  probability, nor what to do with overlapping windows.
- **The count is not binomial**: ten-day windows taken daily share nine days. The
  main reading takes the law of the count from simulation, overlap included. The
  binomial, which a supervisor may compute, and ten series of disjoint windows are
  given beside it. Size and power of the three: section 8 of the protocol.
- **The hypotheses have their own test**, on the means of blocks of 60 dates: the
  count assumes a law for the days, and calls a right margin wrong too often when
  volatility comes in clusters. The zones stay descriptive.
- **The skew and the calendar are demonstrations**: SIMM gives them nearly no margin by
  its formulas, so passing it proves nothing on the data.
- **Version.** Eleven versions of SIMM were in force from December 2019 to
  December 2026. The main reading takes the one of each date, whose calibration
  ended before it; today's version on every date is in sample, and second.
- **The older versions are not in this repository** (the maintainer's decision,
  2026-12-22): their figures are transcribed in the private quant-research. The
  calculation stays here: `simm_margin(..., parameters)` takes a version's figures
  from the caller, in the layout of `src/risk/simm_parameters/`, with the checks of
  `gen_simm_parameters.py`: the shape of every table and, since #871, every figure
  by its name (weights, thresholds and volatility ratios finite and > 0,
  correlations in [-1, 1]). A risk class left out of the file is refused if a row
  asks for it. Given 2.9+2606 this way, the margins are the library's to the bit on
  both sides (`api/tests/test_simm_margin.py`).
- **Data**: what the database holds, 1,668 to 1,752 dates per book. Dollar swaps are
  there since 2024-09-30 only: Treasury yields stand in for them, at the cost of
  4 to 5 bp of standard deviation over ten days against moves of 11 to 15.

Acceptance of lot 2:

1. The study's tests on series whose true margin is known, and on a market
   where SIMM is exactly right, from quotes to count. *Done (its `tests/`).*
2. The protocol approved by the maintainer and frozen by a tag. *Done 2026-12-27:
   `simm-backtest-protocol-v2`, on quant-research's `2dca4cd`.*
3. The rates, equity and FX parts of the eleven versions transcribed in the study, each
   read twice from the PDF and compared cell by cell. *Done (its `transcription/`).*
4. The eleven books, both sides, every reading, with the dates of the
   overshootings, and every specification tried in the study's list. *Run 2026-12-27;
   merged and approved 2026-12-28.*

## 7. What moving the default to 2.9+2606 changes on the site

**Nothing moves today: the default stays 2.8+2512, by the maintainer's decision
of 2026-12-26.** `POST /api/xva/netting-set` takes `simm_version`; the page does
not offer it yet. Changing the default is one constant on each side
(`default_version` in `simm_parameters.hpp`, `DEFAULT_SIMM_VERSION` in
`xva_schemas.py`; a test keeps them equal). A valuation recorded without a
version is replayed under 2.8+2512 whatever the default becomes
(`FIRST_RECORDED_SIMM_VERSION`).

What would move: every figure of a netting set under an agreement with initial
margin, on `/xva` and in the xVA of a portfolio's netting set, when the margin
is SIMM's (rates of one regular currency). A netting set without initial
margin, or whose margin comes from the regression, does not move.

Measured on the page's five built-in portfolios, in USD: the market of the
tests (quotes of 30 September 2026), 5,000 paths, CPU, zero thresholds, ten
days of margin period, 50 bp of funding spread. The live market gives other
levels.

| Portfolio | Initial margin today | MVA | KVA | CVA | DVA | EPE | EAD today |
|---|---|---|---|---|---|---|---|
| single swap | 487,708 → 399,213 (-18 %) | -9,596 → -7,861 (-18 %) | -2,674 → -3,584 (+34 %) | -3.3 → -14.7 (+349 %) | 2.3 → 11.9 (+420 %) | 48 → 193 (+301 %) | 26,106 → 34,738 (+33 %) |
| bought swaption | 359,854 → 299,895 (-17 %) | -5,858 → -4,813 (-18 %) | -1,664 → -2,207 (+33 %) | -1.9 → -7.9 (+323 %) | 1.0 → 5.2 (+410 %) | 27 → 100 (+267 %) | 10,049 → 13,250 (+32 %) |
| sold swaption | 287,910 → 238,338 (-17 %) | -5,511 → -4,517 (-18 %) | -1,728 → -2,285 (+32 %) | -1.5 → -7.6 (+412 %) | 2.1 → 7.2 (+250 %) | 18 → 91 (+403 %) | 14,091 → 18,541 (+32 %) |
| directional | 1,614,209 → 1,384,094 (-14 %) | -37,985 → -32,088 (-16 %) | -12,012 → -15,331 (+28 %) | -7.7 → -37.6 (+388 %) | 8.6 → 36.1 (+322 %) | 68 → 314 (+360 %) | 80,741 → 101,046 (+25 %) |
| balanced | 146,537 → 127,849 (-13 %) | -3,752 → -3,080 (-18 %) | -883 → -1,143 (+29 %) | -0.9 → -3.7 (+312 %) | 0.5 → 2.4 (+408 %) | 13 → 48 (+254 %) | 1,143 → 1,244 (+9 %) |

The margin falls by 13 to 18 %: MVA costs 16 to 18 % less, KVA 28 to 34 %
more. The residual CVA, DVA and EPE, which are what the margin fails to cover,
are multiplied by 3.5 to 5 but stay small in dollars, with a Monte Carlo
error of 3 to 12 % of their value. PFE and the incremental CVA of each trade move
with them. The delta, vega and curvature of the margin today are also shown,
and fall by 11 to 18 %, 15 % and 14 %.

**The two swaption rows carry a defect older than this lot** (#824, found by the
review, not fixed in it). The engine uses the margin collected for
the margin posted as well (section 4, "Side"). The sold swaption should post what
the bought one collects: about 359,854 today where MVA counts 287,910, 20 % too
little. The bought one should post about 287,910 and counts 359,854, 25 % too
much. The gap, 71,944, is the curvature, and falls by 14 % with $HVR^{-2}$. MVA
and DVA of these two rows, and of any netting set with swaptions, are off by an
amount not measured path by path; the change from one version to the other is
hardly touched. Netting sets of swaps are not affected.
Fixed since (#824, with #825 for the curvature): WP 23, last two sections. The
figures of this section are those of the engine before both.

## 8. Sources

- [CRIF] ISDA, *Risk Data Standards*, v1.36, 2017:
  <https://www.isda.org/a/owEDE/risk-data-standards-v1-36-public.pdf>.
- [ORE] Open Source Risk Engine, `OREAnalytics/orea/simm/simmcalculator.cpp`
  and `simmconfigurationbase.cpp`: <https://github.com/OpenSourceRisk/Engine>.
- ISDA SIMM Methodology 2.9+2606 (header table), sha256
  `9c74a703059ea2e28bc7334dd9bc459578b5fbf5ef57e9fe541d80a9f9997f8b`.
- EBA, *Final report, draft RTS on the authorisation of initial margin models
  under Article 11(15) of EMIR*, EBA/RTS/2026/09, 14 December 2026, Article 24
  and recital on back-testing (§20 of its background).
- EBA, *Final report, guidelines on IMMA under Article 11(3) of EMIR*,
  EBA/GL/2026/11, 14 December 2026.
- ISDA SIMM Governance Framework (the "1+3" standard, the shortfall amount).
- Gregory, *The xVA Challenge*, §9.4.4 (WP 23's companion).
