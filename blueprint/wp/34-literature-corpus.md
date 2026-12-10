# WP 34 — Literature reference corpus: published values and identities as tests

| | |
|---|---|
| **Status** | *In progress* (2026-12-09). Lot 0: corpus format, the C++ runner `testLiteratureCorpus` and the migration of the 64 literature cases of AgenticEnv (Hull 11e, Longstaff-Schwartz 2001) done; the 5 trinomial and PDE cases flagged for #410 and #411 pass since those fixes and lost the flag. qmharness reads the corpus from the repo (AgenticEnv PR #113). Lot 1 (model-free identities) done: `testModelFreeIdentities` checks Merton's bounds, parity, strike convexity and homogeneity on the analytic, CRR, trinomial, PDE and Monte Carlo engines, Reiss-Wystup, Breeden-Litzenberger, the Black-Scholes PDE residual of vanilla, digital and barrier prices, and the Black-76 and Bachelier implied-vol round trips. It found no discrepancy. The trinomial tree satisfies parity only to its discretisation error, because it matches the log-price moments rather than the forward. Lot 2 (Americans) done: an independent oracle written from Andersen-Lake-Offengenden 2016 (`tests/support/american_put_alo.hpp`) reproduces the paper's Tables 2 and 3 to their last digit, and holds the engines in `testAmericanOracle`. It found that Longstaff-Schwartz's "finite difference" column is low by up to 0.0087 (the 0.01 band of those corpus cases is the reference's, not the engines'), that Ju 1998's 40 TRUE values are good to 3e-4 (pinned in `ju_1998.yaml`), and measured the engines: PDE 3.6e-5 at 1000 x 1000 (order ~2), CRR 4.7e-4 and trinomial 9.7e-4 at 2000 steps (order one, oscillating), LSM 2 to 6 standard errors low (Bermudan and policy bias). Issues #486 (an ALO engine), #487 (Leisen-Reimer / BBSR trees), #488 (LSM upper bound) and #484 (trinomial) hold what the papers announce better. The corpus runner now prints and records how much of its tolerance each case uses. Not done in lot 2: the Broadie-Detemple grid, BENCHOP problem 1, Ju's deltas (Table 5) and the perpetual limit, left for a later pass with the Greeks. Lot 3 (barriers, digitals, lookbacks) done: two oracles written from the papers, `tests/support/discrete_barrier_oracle.hpp` (discrete single barriers by a density recursion, 1e-9 against Fusai-Abrahams-Sgarra 2006's ten digits) and `tests/support/lookback_oracle.hpp` (Goldman-Sosin-Gatto and Conze-Viswanathan closed forms, discrete lookbacks by the Lindley recursion, 5e-6 against Broadie-Glasserman-Kou 1999 Table 3), hold the engines in `testBarrierLookbackLiterature`. Findings in the papers, each confirmed by an independent recomputation: Fusai et al. Table III's footnote gives sigma = 0.1 where its source (Fusai-Recchioni 2007) and a Monte Carlo say 0.2; their continuity-correction column uses beta = 0.5826, the library the exact -zeta(1/2)/sqrt(2 pi); BGK 1997's "True" column is good to 1e-3; BGK 1999 Table 4 is good to 1.5e-4 with one row 5.9e-4 off, and its Table 2 "analytic" value 1.1e-6 low; Conze-Viswanathan Table II prints 18.92 for 18.926. Engines: Monte Carlo on dates within 2 standard errors of the exact discrete barrier and lookback prices; the PDE at second order in space but dominated by its time steps per monitoring interval (#489); the Analytic discrete barrier is the BGK shift, up to 16 % off near the spot (#490); the PDE digital beats Pooley-Vetzal-Forsyth (1.8e-6 at 400 cells against their 7e-6 at 641) with exact delta and gamma, while the Analytic digital returns no greeks (#491). The Hull lookback corpus cases now pin the exact discrete prices at 1095 dates with a 3.5-standard-error tolerance (was 0.02, about 20). Not done in lot 3: Carr-Lee put-call symmetry and BENCHOP's barrier problem, left for the pass with the Greeks; there is no double-barrier engine outside the PDE, whose Kunitomo-Ikeda and Fusai double knock-out tests pass. Lot 4 (Asians) done: an oracle written from Vecer 2001-2002, `tests/support/asian_vecer_oracle.hpp` (the one-dimensional PDE of the replicating strategy, continuous or on any fixing dates, with dividends, Richardson in space), reproduces Linetsky 2004's ten decimals to 2.2e-10 and all 15 cells of Cerny-Kyriakou 2011 Table 3 within their seven-decimal rounding, and holds the engines in `testAsianLiterature`. Finding in the papers: Cerny-Kyriakou's Table 3 states neither the rate nor whether S0 counts in the average; the oracle identifies r = 0.1 and 51 points, S0 included (other conventions miss by more than 0.1). Engines: the Monte Carlo (arithmetic with a geometric control, geometric, and local vol on a flat surface) within 1.4 standard errors of the exact discrete prices on its round(252 T) dates; the Analytic geometric price is the Kemna-Vorst closed form to 1e-12, but its five greeks are wrong (delta 0.547 for 0.528, rho 66.6 for 27.0; #492); the Analytic arithmetic engine is Turnbull-Wakeman, 0.12 % to 2.6 % too high on Linetsky's cases and the default of `POST /price/option/asian`, on the continuous average while the Monte Carlo fixes daily (#493). Hull Example 26.3 (5.62) is Turnbull-Wakeman itself; the exact price is 5.5616. Not done in lot 4: geometric Asians under Heston (Kim et al. 2016: no Heston Asian engine in the registry), Rogers-Shi and Curran bounds (the exact oracle makes them redundant as checks). Lot 5 (Heston) done: an oracle written from Lewis 2001 with the little-trap characteristic function (`tests/support/heston_lewis_oracle.hpp`, adaptive Gauss-Kronrod) reproduces Lewis's 18-digit reference prices to 3e-14 and holds the engines in `testHestonLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: Lewis's prices, known only through QuantLib's transcription, are right to 1.5e-17; Kahl-Jaeckel's 4.95212 % is 4.9521147 % (good to their 1e-6 integration tolerance); Fang-Oosterlee's T = 1 value 5.785155435 is good to 6e-10, their T = 10 value 22.318945791474590 is 3.2e-10 off (Carr-Madan noise), and the 5.785155450 later papers quote is 1.9e-8 off; BENCHOP prints problem 4's parameters but not its reference prices (recomputed). Identities: xi -> 0 is Black-Scholes on the integrated variance at the theoretical orders (O(rho xi), O(xi^2) at rho = 0); put-call symmetry holds at rho = 0 and zero carry, and fails otherwise. Engines: COS on a wide range (L = 30, N = 2048) equals the oracle to 1.2e-10 on all 12 cases, but its default (L = 10, N = 160) misses Fang-Oosterlee's own case by 3.0e-4 where the paper reports 6.2e-7, and Kahl-Jaeckel's by 2.1e-4 (#471, evidence added); the 2D PDE meets BENCHOP's 1e-4 target at 400 x 200 x 200 (1.4e-5); QE Monte Carlo and the site's scripted Monte Carlo (QE, 64 steps a year) within 2 standard errors, the scripted Euler of the adjoint runs too; the 16-batch RQMC standard error is noisy, its z tails heavier than Gaussian (#494). Not done in lot 5: Hull-White and Romano-Touzi mixing (conditional Monte Carlo), Carr-Madan (no such engine), Heston digitals (P2). Lot 6 (jumps) done: oracles written from the papers, `tests/support/jump_diffusion_oracle.hpp` (Merton's Poisson series with its delta and gamma, the digital, and Lewis's Fourier integral for Merton, Kou and Bates on `tests/support/lewis_fourier.hpp`, now shared with lot 5's Heston oracle), hold the three jump models in `testJumpLiterature`; a 40-digit mpmath recomputation backs every value. Findings in the papers: d'Halluin-Forsyth-Vetzal 2005's eleven Merton "exact" values (call, put, digital put) and three Kou calls are right to six decimals (their own PDE stops 3.4e-5 short on Kou); Patel-Mehra 2018 Table 2 is right except the gamma at S = 100, truncated (0.048825 for 0.0488257); Kou 2002's footnote value 9.14732 is right; BENCHOP problem 5 prints parameters only (recomputed), and its formula (A13) equals the lambda (1 + k) series to 1e-31. Identities: Merton series = Fourier to 1e-11; lambda = 0 is Black-Scholes; Kou with eta1, eta2 -> infinity tends to Black-Scholes at order 1/eta^2; Bates with xi -> 0 is Merton at O(rho xi), O(xi^2) at rho = 0. Engines: Merton Monte Carlo (exact steps) within 1.6 standard errors of all eight cases and its AAD delta matches Patel-Mehra's; Kou Monte Carlo within 1.5 standard errors of the published cases, and its AAD jump_prob_up risk is exact (the inverse CDF is continuous at the side boundary); Bates Monte Carlo (full-truncation Euler, 1/50) within 1 standard error of the oracle. Discrepancies: the AAD jump_intensity risk of the three jump models misses the jump count, 25.9 for 16.4 on BENCHOP problem 5 (#495); the Kou model applies at most 10 jumps per step and prices a European in one step, so at lambda T = 7 its spot is no longer a martingale (99.799 for 100, #496). Not done in lot 6: Kou-Wang 2004's American, lookback and up-and-in tables and the American puts of d'Halluin et al. and Patel-Mehra (no jump engine for early exercise or continuous monitoring), Petrella-Kou 2004 (not fetched), Haug's Merton grid (not in the kbase), Kou's Hh closed form (the 40-digit Fourier recomputation and Kou's own value stand in for it). Lots 7 to 14 to do, one domain per lot, each reviewed before the next starts (decision D2). |
| **Depends on** | the kbase `quant` collection, where the papers were ingested on 2026-12-09; no other work package |
| **Unlocks** | every engine checked by CI against a published value or an exact identity, with the source traced to a page or an equation; the discrepancies found become issues |
| **Tracking** | #481 |

## 1. Why

On 2026-12-05 a survey looked for every closed form, degenerate case and published reference value that bears on a product or model of the library. Its report sits in AgenticEnv (`documents/research/closed-form-oracles/report.md`). The papers it selected were then fetched and ingested in the kbase: 48 open copies on 2026-12-08, and 132 of the 191 paywalled ones on 2026-12-09. Their tables were read by a vision model and cross-checked against the text pipeline, and each paper's manifest entry says how many table values stayed unconfirmed.

Until now the library used this literature in three ways, none of them enough:

| Where | What | Limit |
|---|---|---|
| `~/AgenticEnv/benchmarks/golden/*.yaml` | about 160 qmharness cases (Hull 11e, Longstaff-Schwartz 2001, Heston after Cui et al. and Choi-Kwok) | outside this repository: **CI never runs them**; only the local Stop hook does |
| `tests/*.cpp` | a few values copied by hand, a paper named in a comment | no locator (table, page), no provenance status, nothing that says which values come from where |
| `tests/*.cpp` property tests | parity, monotonicity, convergence slopes | written case by case, not from the list of identities the literature gives |

The survey's conclusion is the plan of this work package: two layers, and **the second matters more than the first**.

1. **Published values (golden layer).** A value printed in a paper, pinned with its tolerance and its provenance. Worth it where the value is independent: Lewis's Heston prices, Andersen-Lake-Offengenden, Linetsky, Fusai-Abrahams-Sgarra, Broadie-Glasserman-Kou, Ju, Broadie-Jain, BENCHOP and BENCHOP-SLV, the Markit CDS examples.
2. **Identities (property layer).** Two outputs of our own code that a paper proves equal, or a bound or a convergence order. They scale to models with no closed form: McDonald-Schroder put-call symmetry for every American engine, Carr-Lee put-call symmetry for barriers under Heston, Gyöngy for local vol and SLV, Hull-White and Romano-Touzi mixing for Heston, Jamshidian and Henrard for rates, Brigo-Masetti for the CVA of a swap.

## 2. Decisions

| # | Decision | Taken |
|---|---|---|
| D1 | The corpus lives **in this repository**, in `tests/literature/`, and CI runs it. qmharness reads it from here instead of keeping its own copy. The production cases (those that run through `api/app` on a stored market) stay in AgenticEnv for now. | maintainer, 2026-12-09 |
| D2 | **One domain per lot**, each in its own PR, with a stop for review at each lot boundary. | maintainer, 2026-12-09 |
| D3 | A library value that misses a published one is **never** fixed by loosening the tolerance. The case gets `known_issue` pointing at a GitHub issue, as #467 and #471 already do. | this WP, following the qmharness rule |
| D4 | A closed form the library lacks (Stulz, Antonov-Spector at ρ = 0, Linetsky, Andersen-Lake-Offengenden) enters first as a **test oracle** in `tests/support/`. It moves into the library only when a product needs it, through its own issue. | this WP |
| D5 | No value read by the vision model is pinned without a second check: the PDF page read again, or the value recomputed by an independent route (a closed form, a parity, a converged engine). The case records which check was made. | this WP |

### 2.1 How a table value is checked (D5)

No one reads the tables by hand: the maintainer decided on 2026-12-09 that the agent writing a lot does the checks itself, as safely as it can. Every value goes through these steps before it is pinned:

1. **Read.** Take the value from the kbase text (`kb_get_section`). This is the vision model's transcription, the step that can be wrong.
2. **Re-read the page.** Open the page image of the PDF itself (`/srv/knowledge/documents/{oracles,classics}/<doc_key>.pdf`), rendered to PNG with PyMuPDF since poppler is not installed, or compare against the PDF's own text layer when it is born digital (an extraction independent of the vision model). Compare digit by digit: the value, its row and column headers (the inputs), and the paper's setup paragraph (rate, dividend, day count, number of steps). Any difference means the value is not pinned until step 3 settles it.
3. **Recompute** wherever an independent route exists: a closed form, an engine converged far below the printed digits, or the same value in a second paper. "Independent" excludes the engine the case tests: a case that checks the PDE is never confirmed by the PDE.
4. **Values the manifest flags as unconfirmed** (the vision model and the text layer disagreed) need step 3. Re-reading the page is not enough for them.
5. **Record** in `checked`: `pdf` (step 2), `recomputed` (step 3), `both`, or `text` for a value taken from the text layer of a born-digital PDF and re-read. A value that passed neither step 2 nor step 3 is not pinned. The lot report lists it.
6. **Say what the reference is worth.** A printed value carries its own error (rounding, and the method that produced it: Ju's "TRUE" is a 10,000-step tree, Longstaff-Schwartz's a finite difference grid). Measure it against an independent oracle when one exists, and write in the case file how much of the tolerance is the reference's and how much the engine's: a band the reference forces must not hide the engine, which is then held to the oracle in its own test.
7. **When our engine disagrees** with a checked value, repeat step 2 for that value before opening the issue. Then the case gets `known_issue` (D3).

## 3. Corpus format

One YAML file per source or per closely related group of sources, in `tests/literature/`. A case keeps the qmharness `CaseSpec` fields (so both readers share the files) and adds a mandatory `provenance` block:

```yaml
- id: ju1998_put_S100_q004
  family: golden
  instrument: EquityAmericanOption
  model: black_scholes
  method: pde
  engine: pde
  inputs: {option_type: put, spot: 100.0, strike: 100.0, rate: 0.08, dividend: 0.04, vol: 0.2, maturity_years: 3.0}
  expected: {price: 8.9438}   # the "TRUE" column, as published
  tolerance: {abs: 1.0e-4}    # the source's 4 decimals; tighter for a value printed with more digits
  provenance:
    doc_key: ju-1998-pricing-american-option-approximating
    locator: "Table 2, row (100, 0.04), column TRUE"
    status: IND        # IND | HAUG | ERRATUM | RECOMP | QL-HP | QL-REG | UNV (report §"ready values")
    checked: pdf       # pdf | recomputed | both
  known_issue: null
  tags: [american, literature]
```

Rules enforced by the runner:
- `provenance` is required, and `doc_key` must name a document of the kbase (checked against a list exported with the corpus).
- `status: QL-REG` or `UNV` is refused in `family: golden`: such a value is a cross-engine check at most (the report's rule).
- `checked` is required (D5).

## 4. Runners

| Reader | What it runs | Where |
|---|---|---|
| `tests/testLiteratureCorpus.cpp` (GoogleTest) | every case whose `(instrument, model, method)` has a C++ dispatch entry, i.e. every engine of the library, including those the Python bindings do not expose (Heston COS, SABR, short-rate models, credit, xVA) | `ctest`, so CI and `scripts/test_affected.py` |
| qmharness (`qm_run`) | the cases its Python API table can price | local, the Stop hook |

The C++ runner parses YAML with `yaml-cpp` (one line in `vcpkg.json`), creates one GoogleTest instance per case so that `gtest_discover_tests` gives each case its own ctest entry, and prices through `default_registry()` or through the engine's own entry point. A `known_issue` case that still fails is skipped with the issue in its message; one that now passes fails, asking for the `known_issue` to be dropped, so a fix never goes unnoticed.

Identities are ordinary GoogleTest property tests in the domain's test file, each with the source (`doc_key`, equation or section) in a comment, and, where an identity holds on every engine, a parameterised suite over the registry's pairs.

## 5. Lots

Each lot: extract the domain's tables from the kbase (`kb_get_section`), check each value (D5), write the cases and the identity tests, run them, open an issue per discrepancy, and update this table. The source list of each lot is the survey's table for its area; the main independent values are named here.

| Lot | Domain | Main published values | Main identities |
|---|---|---|---|
| 0 | Infrastructure | migration of the literature cases of AgenticEnv (Hull 11e, Longstaff-Schwartz 2001) | — |
| 1 | Model-free identities on every engine | — | Merton 1973 bounds, parity and strike convexity; homogeneity and Reiss-Wystup; Breeden-Litzenberger; BS-PDE residual on Greeks; implied-vol round trip (Jäckel) |
| 2 | Americans | Andersen-Lake-Offengenden 2016 (its Tables 1-2 give the early-exercise *premium*, American − European, not the price); Ju 1998 Tables 2 and 5 (prices and deltas); Broadie-Detemple 1996 grid; BENCHOP problem 1 | McDonald-Schroder symmetry on tree, PDE and LSM; call with q = 0 = European; perpetual limit; tree orders (CRR, Leisen-Reimer) |
| 3 | Barriers, digitals, lookbacks | Fusai-Abrahams-Sgarra 2006 (exact discrete barrier, 10 to 10⁶ dates); Broadie-Glasserman-Kou 1997 and 1999; Kunitomo-Ikeda double barriers; BENCHOP barrier | in + out = vanilla; digital identities; Carr-Lee put-call symmetry; BGK shift order; Rannacher and Pooley-Vetzal-Forsyth slopes on the PDE |
| 4 | Asians and single-asset exotics | Linetsky 2004 (the seven standard cases); Kim et al. 2016 (geometric under Heston) | one fixing = European; σ → 0; geometric ≤ arithmetic; Rogers-Shi and Curran bounds; discrete → continuous at O(1/N) |
| 5 | Heston and stochastic-vol mixing | Lewis 18-digit prices; Kahl-Jäckel; Fang-Oosterlee COS; BENCHOP problem 4 | ξ → 0 = BS with integrated variance; Hull-White and Romano-Touzi mixing; Lewis = COS = Carr-Madan; ρ = 0 symmetric smile; #471 |
| 6 | Jumps | BENCHOP problem 5; Patel-Mehra reference values (Merton European and American); Kou-Wang | λ = 0 gives the diffusion; Merton series = Fourier = MC |
| 7 | Local vol and SLV | BENCHOP-SLV (QLSV and Heston calls and double no-touch, Feller violated) | Dupire on a flat surface; Gyöngy round trip Heston → Dupire → reprice; SLV with L ≡ 1 = Heston |
| 8 | SABR, CEV, Bachelier, rough Bergomi | Antonov-Spector exact price at ρ = 0 (generated, D4) | β = 1 and β = 0 limits; ν → 0 = CEV; Schachermayer-Teichmann order 3; rough Bergomi E[V_t] = ξ₀(t) and H = ½ |
| 9 | Multi-asset and quanto | Stulz 1982; Margrabe; BENCHOP spread | max + min parities; one asset = BS; ρ = 1 limits; Deelstra and comonotonic bounds; quanto limits |
| 10 | Volatility derivatives | Broadie-Jain 2008 Tables 3 to 7; Demeterfi-Derman-Kamal-Zou Table 1 | strike replication; Heston K_var closed form; ATM IV ≤ vol strike ≤ √K_var |
| 11 | Rates and hybrids | Henrard 2009, Jamshidian; Fusai-Roncoroni CIR bond options; BENCHOP-SLV Heston-Hull-White | curve repricing; Ho-Lee limit; caplet = bond put; cap − floor = swap; BS + HW = Black on the forward |
| 12 | FX and commodity | Clark 2011 and Reiswich-Wystup conventions; Schwartz-Smith | Garman-Kohlhagen = BS with q = r_f; currency reversal; Schwartz-Smith → Black-76 |
| 13 | Credit | ISDA CDS Standard Model examples; O'Kane §7.8 | credit triangle; bootstrap round trip; Merton structural parities; Black-Cox |
| 14 | xVA and regulatory capital | Gregory 2020 §15.6 and Table 21.4 (as soft checks); BCBS SA-CCR worked examples (collection `regulation`) | normal exposure closed forms; option martingale CVA = LGD·V₀·PD; Brigo-Masetti swaption strip; Burgard-Kjaer and Piterbarg limits |

The survey also lists what has **no** published oracle (mountain ranges, autocalls, correlation and dispersion swaps, Heston barriers): those keep only degenerate reductions and cross-engine checks, never a golden value.

## 6. Acceptance

- Every case and every identity test cites a kbase `doc_key` with a locator.
- No value from a table read by the vision model is pinned without the check of D5.
- CI runs the corpus; a lot is done when its cases pass or carry a `known_issue` with an open issue.
- This work package's status row says which lots are done and which discrepancies they found.
