# WP 38: ISDA SIMM for every risk class, and its back-test per netting set

| | |
|---|---|
| **Status** | *In progress* (2026-12-22): lot 1 delivered (six risk classes at version 2.9+2606, parameters per version, comparison with an independent implementation). The site still shows version 2.8+2512: changing the default is the maintainer's decision, §7 says what it moves. Lot 2 (the back-test per netting set) is specified in §6 and not started. What remains: issue #817 |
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
| Python | `qm.simm_margin(records, calculation_currency, version)`, `qm.simm_versions()` |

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
  (`xva_record.FIRST_RECORDED_SIMM_VERSION`). The margins of 2.8+2512 are the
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

**Input.** Rows of ISDA's Common Risk Interchange Format: `ProductClass,
RiskType, Qualifier, Bucket, Label1, Label2, Amount, AmountCurrency, AmountUSD`.
An unknown product class, risk type, bucket, tenor, sub-curve or currency, a
label or a bucket the risk type does not have, a missing amount in USD, a
multiplier below 1, an add-on factor with no notional: each is refused, with
the row. Nothing is ignored except what §28 says to: the calculation
currency's own FX sensitivity.

## 5. What the text leaves open

The reading taken, so that the next version can be checked against it.

| # | Passage | Reading |
|---|---|---|
| A1 | §10a, §10b: is a vega row already multiplied by its volatility? The document defines the formula, not the file | Rates and credit rows hold $\sigma\,\partial V/\partial\sigma$ (only the firm knows that $\sigma$); equity, commodity and FX rows hold $\partial V/\partial\sigma$ per point, since $\sigma$ comes from the risk weight |
| A2 | §11a takes "the volatility and vega defined in 10(a-c)"; $HVR$ appears in 10(c) | $HVR$ multiplies $VR$, not $\sigma$: it is not in the curvature of equity, commodity and FX |
| A3 | §10a wants inflation volatility on the 12 expiries, §10c calls "the inflation vega" one sum per currency | One risk factor per currency; its expiries only set $SF$ in the curvature |
| A4 | §11a nets the expiries of "the same risk factor" | For rates and credit the expiry *is* the risk factor (§10a: "risk factor k", "expiry equal to the tenor k"): two expiries meet through $\rho^2$. For equity, commodity and FX they net after $SF$ |
| A5 | §8b sums "the same issuer and seniority"; a non-qualifying tranche has none | The tranche (`Qualifier`). The group name (§48, CMBX) is for the correlation only: `Label2`, or the tranche itself when empty |
| A6 | §19: is USDJPY the pair JPYUSD? | Yes, one risk factor; the tables of §69 and §86 are symmetric |
| A7 | §7d: does $S_b$ hold the cross-currency basis, which §7b keeps out of the concentration? | Yes: the sum is over every $WS_{k,i}$ |
| A8 | CNH is in no list | As written, "all other currencies": high volatility for rates (§33), category 3 for FX (§80), and a risk factor apart from CNY |
| A9 | Section L: "expressed as percentage of the notional (e.g. 5%)" | The row holds 5 |
| A10 | §6 sends to "Annex A" for the add-ons | There is none: section L is meant |

## 6. Lots

**Lot 1: the calculation** (delivered 2026-12-22). Sections 2 to 5 and 7.

Acceptance:

1. Every parameter with its paragraph, two readings of the PDF equal. *Done.*
2. A case worked by hand for each risk class and margin type; homogeneity below
   the thresholds, independence of the order and of how rows are split,
   opposite positions leaving nothing, the sign of a book moving its curvature
   only. *Done, `tests/testSimmPortfolio.cpp`.*
3. A book of one currency gives the per-path engine's figure under the same
   version. *Done, to 1e-13, both versions, four currency groups.*
4. **An independent implementation**, written from the public document by
   someone who has not seen this code, gives the same figures on thousands of
   random portfolios: `scripts/compare_simm_oracle.py`. ISDA's own test cases
   are for its members. *Done
   2026-12-22: its 4,000 portfolios (91,345 rows) and 7,000 drawn by the
   script (2,000 with seed 38, 5,000 with seed 2026; 706,141 rows), 1,397,000
   figures, all equal to 1e-9 in relative terms, but for four curvature margins
   under 13 cents left by terms that cancel, off by at most 6e-9 USD. No
   disagreement of reading had to be settled. What that does not show: a
   passage both sides read the same wrong way (section 5), nor the refusals,
   which are not compared.*
5. The per-path SIMM keeps its numbers on the CPU, and the card's stays the
   CPU's within the tolerances of WP 23. *@@GPU@@*

**Lot 2: the back-test per netting set** (to do). What Article 14(3) of
Delegated Regulation (EU) 2016/2251 requires and Article 24 of the EBA's final
draft RTS on the authorisation of initial margin models (EBA/RTS/2026/09,
14 December 2026) describes. The zones are in that RTS, not in the guidelines
published the same day (EBA/GL/2026/11), which cover the application file. It
is a final draft: not yet adopted, planned to apply from 1 January 2028 to the
largest counterparties.

- **An overshooting** is a date where the loss of the netting set over the
  margin period of risk exceeds the margin (Article 24(1)(f)(i)).
- **Zones** (Article 24(1)(f)(ii)), by the probability $p$ that the observed
  deviations are compatible with a model that meets the 99 % standard:

  | Zone | Probability |
  |---|---|
  | Green | $p \ge 5\,\%$ |
  | Yellow | $0.01\,\% \le p < 5\,\%$ |
  | Red | $p < 0.01\,\%$ |

  The text does not say which probability. With $X \sim B(T, 1\,\%)$, taking
  $p = P(X \ge n)$ puts 5 overshootings out of 250 in green and red at 11;
  Basel's traffic light, $P(X > n)$, starts yellow at 5 and red at 10. The lot
  computes both, shows the first, and says when they disagree.
- **The dates overlap.** Ten-day moves taken daily are not 250 independent
  draws, and the binomial then rejects a right model too often. The lot
  measures the size of the test by simulation (the exposure engine draws
  paths under a known law, whose true 99 % margin is known) and gives, beside
  the daily count, the count on disjoint windows.
- **Static and dynamic** (Article 24(2)): the margin of the end of the period
  against every past move, or the margin of each date against its own. With
  more than one test, a netting set takes the most severe zone (Article
  24(1)(h)).
- **Margin average shortfall** (Article 24(2)):
  $MAS = \frac{100}{T} \sum_t \max(0, PL_t - IM)$, used to choose the netting
  sets to look at (5 red, 3 yellow, 2 green), not to classify them.
- **Counts expected and observed** per zone over the netting sets (Article
  24(1)(f)(iii)).
- **P&L**: full revaluation, by the methods of the end-of-day valuation
  (Article 24(1)(d)); a Taylor approximation needs its second-order terms, and
  is computed to say what it hides on short options.
- Sensitivities: rates from the closed forms of WP 23, equity and FX options
  from the pricers' greeks, as rows for `portfolio_margin`.
- History: only the closes and curves already in the database; no new
  collection before the lot has shown what it lacks.

Acceptance of lot 2:

1. On paths drawn under a known law with the true 99 % margin, the share of
   netting sets in each zone is that of the zones' probabilities on disjoint
   windows, within the Monte Carlo error; the excess on overlapping windows is
   given.
2. A margin set at the 97 % quantile is found out, with the power of the test
   given against $T$.
3. MAS of a hand-made series equal to its definition.
4. At least one real netting set per product class that has data, with its zone
   under each reading and the dates of its overshootings.

## 7. What moving the default to 2.9+2606 changes on the site

**Nothing moves today: the default stays 2.8+2512 and the choice is the
maintainer's.** `POST /api/xva/netting-set` takes `simm_version`; the page does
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

## 8. Sources

- ISDA SIMM Methodology 2.9+2606 (header table), sha256
  `9c74a703059ea2e28bc7334dd9bc459578b5fbf5ef57e9fe541d80a9f9997f8b`.
- EBA, *Final report, draft RTS on the authorisation of initial margin models
  under Article 11(15) of EMIR*, EBA/RTS/2026/09, 14 December 2026, Article 24
  and recital on back-testing (§20 of its background).
- EBA, *Final report, guidelines on IMMA under Article 11(3) of EMIR*,
  EBA/GL/2026/11, 14 December 2026.
- ISDA SIMM Governance Framework (the "1+3" standard, the shortfall amount).
- Gregory, *The xVA Challenge*, §9.4.4 (WP 23's companion).
