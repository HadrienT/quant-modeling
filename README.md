# Quant Modeling

A derivatives pricing and counterparty-risk library written the way a desk
would build one — C++20 core, exposed all the way to a usable product — built
solo, end to end: pricing and xVA engines, API, and front end.

**[How it works: interactive map](https://hadrient.github.io/atlas-pages/quant-modeling/)**

[![CI](https://github.com/HadrienT/quant-modeling/actions/workflows/ci.yml/badge.svg)](https://github.com/HadrienT/quant-modeling/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![React 19](https://img.shields.io/badge/React-19-61DAFB?logo=react&logoColor=black)
![Python](https://img.shields.io/badge/Python-FastAPI-009688?logo=fastapi&logoColor=white)

**[quant.tramonihadrien.com](https://quant.tramonihadrien.com)** — live demo, self-hosted
(no cloud).

---

## What this is

`include/quantModeling` + `src` is a C++20 pricing library, split the way a
desk library is split: **instruments** (payoffs) know nothing about market
data; **models** know nothing about how they're solved; **engines**
(analytic, tree, PDE, Monte Carlo, exposure) know nothing about which product
they're pricing; a **pricer registry** wires the three together per product.
No engine branches on a product type; no instrument reads market data. A
**risk** layer on top turns simulated exposures into xVA and regulatory
capital.

That library is then carried all the way to something a non-engineer can use:

```
C++20 core  →  pybind11 bindings  →  FastAPI service  →  React front end
```

Every layer is real, tested, and in the same repo: ~105k lines of C++ (comments
excluded) behind about 3,000 GoogleTest cases (plus an AddressSanitizer/UBSan build), a corpus
of results from the published literature the engines must reproduce, a typed
Python API with its own pytest suite, and a React app whose types are
generated from the API's OpenAPI schema — with CI that fails the build on
drift.

## Screenshots

The site was redesigned as a desk terminal: dark by default (a light theme is
one click away), dense, monospace figures, one accent colour, and every
number shown next to the model, the market data and the method that produced
it.

**Home** — a European call priced live on the GPU against its closed form,
next to an SSVI implied-volatility surface.

![Home page](.github/readme/home.png)

**Pricing workbench** — about 55 products in one catalogue; pick PDE,
Analytic or Monte Carlo, and read the price, the greeks, the time split
between market data, calibration and engine, and *why* this model was chosen
for this product, on the market of the day.

![Pricing workbench](.github/readme/pricing-workbench.png)

**Scripting** — every product is a script in the project's own payoff
language, with term-sheet schedules (`schedule(start, end, 3M, US, F)`),
several underlyings, quanto and composite currencies. The model is read off
the script; the script is priced on the CPU or compiled for the GPU. An
assistant (Claude Haiku) drafts scripts from plain language, and the real
parser checks each draft before it reaches the screen.

![Scripting page](.github/readme/scripting.png)

**Products** — each product documented: payoff, risk profile measured by
bump-and-reprice with its standard errors, the model the Pricing page picks
and why, how it is implemented and how fast, and the paper or textbook it
comes from.

![Products page](.github/readme/products.png)

**Infrastructure** — the system behind the site, drawn: four repositories,
one self-hosted server, two GPUs, and a request's journey from the market
read to the audit trail.

![Infrastructure page](.github/readme/infrastructure.png)

## Highlights

- **A fixed catalogue, on purpose**: about 60 products across vanillas and
  digitals, barriers, Asians, lookbacks and ladders, choosers and compounds,
  cliquets, structured notes (autocalls, Phoenix, Athena, mountain/Himalaya),
  volatility and variance swaps, multi-asset, FX, commodity and fixed income.
  The roadmap is depth, not one more payoff.
- **Models and methods**: Black-Scholes, Heston, Bates, SABR, Dupire local
  vol, stochastic-local vol, rough Bergomi, Merton and Kou jumps, Hull-White
  / Vasicek / CIR, Garman-Kohlhagen — priced by closed forms, trees, PDE and
  Monte Carlo (Heston QE, rough Bergomi by exponential factors,
  Longstaff-Schwartz, multilevel quasi-Monte Carlo) with antithetic and
  control variates, Sobol sequences and a Brownian bridge.
- **A PDE stack**: Crank-Nicolson under local vol for early exercise,
  digitals and barriers (single and double, continuous and discrete), with
  proportional dividends as jumps on the market's ex-dates — the Pricing page's
  default where it applies, with its discretisation error estimated and
  shown. Forward (Fokker-Planck) solve as the exact adjoint, Heston in 2D by
  ADI, batched 2D ADI on the GPU, and an SLV leverage calibrated by PDE.
- **Calibrated on real, traded data**: an eSSVI surface and its Dupire local
  vol from stored option chains, the market's forward curve and dividend
  dates; Heston fitted to that surface, and a stochastic-local-vol leverage
  on top; multi-curve discounting from traded swaps, and Hull-White fitted to
  normal vols implied from the swaption trades the DTCC publishes.
- **A payoff scripting language** (lexer → parser → AST → SSA IR; it
  started from Andreasen and Savine's design): one generic Monte-Carlo engine prices *any*
  scripted payoff, early exercise included, instead of a dedicated code path
  per product. The catalogue itself is a library of scripts rendered from
  term sheets; a frozen library of 42 structures from Bouzoubaa & Osseiran is
  priced too.
- **Algorithmic differentiation, two ways**: an operator-overloading tape on
  the CPU (the oracle), and on the GPU tangent and adjoint code *generated by
  source transformation* from the scripts' IR and compiled at run time
  (NVRTC + nvJitLink), second order included. Carried through the
  calibration, this gives **the vega of any scripted product to each quoted
  option of the chain**.
- **Checked against the literature**: a corpus of published results (Hull,
  Longstaff-Schwartz, Andersen-Lake-Offengenden, Ju, and the papers behind
  each product family: Americans, barriers, Asians, Heston, jumps, local vol
  and SLV, SABR, rough Bergomi, multi-asset, rates, FX, credit, xVA) that the
  engines must reproduce, plus model-free identities (parity, Merton's
  bounds, strike convexity, Breeden-Litzenberger) checked on every engine. A
  test that passes only by a wide tolerance is treated as a gap, not a pass.
- **xVA, following Gregory's *The xVA Challenge***: Monte-Carlo exposure of a
  netting set (one currency, two currencies, or a rate and a share), netting
  and collateral, initial margin (SIMM), then CVA, DVA, FVA, MVA and KVA with
  their Monte-Carlo errors, regulatory capital (SA-CCR, the revised CVA
  framework), and the sensitivities of the CVA by adjoint differentiation. A
  portfolio's trades are booked against counterparties and netting sets,
  marked daily, and their xVA computed on stored market data.
- **Deep hedging, checked against an exact optimum**: networks that hedge a call
  and an up-and-out call under transaction costs, compared with the desk's rules
  (delta, Leland, Whalley-Wilmott, barrier shift) and with Hodges and
  Neuberger's dynamic programme, exact for exponential utility, under a protocol
  written before the results. On the call the network only equals that programme;
  on the barrier its CVaR 95 % is lower, with heavier extreme losses. A second
  study made the training reliable at its start and cut those losses by a fifth
  to a quarter; they stay above the programme's, and at a cost of 1 % the lead is
  not established
  ([results](blueprint/wp/25-ml.md), [figure](ml/studies/m10/pnl_distributions.png)).
- **Property-based tests over exact-number tests**: call-put parity,
  `in + out = vanilla`, monotonicity bounds, measured log-log convergence
  order — not just "this number equals that number."

## Monte-Carlo on two GPUs

Payoff scripts are lowered to an SSA intermediate representation, which runs
on the CPU and is compiled at run time to a CUDA kernel on two Tesla V100s,
with prices and model risks (tangent and adjoint generated from the same IR). Every
path is a pure function of (seed, path index) and every reduction follows the
path indices, so **one GPU, two GPUs and the CPU give the same number** — bit
for bit between GPU counts, to 1e-12 against the CPU. Wall time to a 1e-4
relative standard error (1e-3 on the delta for the superbucket), the CPU
columns running the kernels' own per-path code
(`build-cuda/qm_gpu_table_bench`; `*` = timed on a fraction and scaled):

| Pseudo-random | Paths | CPU 1 thread | CPU 8 threads | 1 V100 | 2 V100 |
|---|---|---|---|---|---|
| Vanilla Black-Scholes | 1.25e8 | 8.9 s | 1.3 s | 28 ms | 17 ms |
| Up-and-out, daily, local vol | 1.55e8 | 169 min * | 27 min * | 25.2 s | 12.7 s |
| Worst-of autocall, 3 assets | 3.8e6 | 10.3 s | 1.5 s | 41 ms | 34 ms |
| Superbucket (363 local-vol risks) | 8.5e5 | 51.5 s * | 7.5 s | 237 ms | 237 ms |

| Sobol RQMC + Brownian bridge | Paths | CPU 1 thread | CPU 8 threads | 1 V100 | 2 V100 |
|---|---|---|---|---|---|
| Vanilla Black-Scholes | 1.3e5 | 17 ms | 3 ms | 5 ms | 6 ms |
| Up-and-out, daily, local vol | 3.4e7 | 35 min * | 291 s * | 4.5 s | 2.3 s |
| Worst-of autocall, 3 assets | 1.0e6 | 2.8 s | 478 ms | 10 ms | 9 ms |
| Superbucket (363 local-vol risks) | 1.6e4 | 695 ms | 119 ms | 13 ms | 14 ms |

The exposure engine of the xVA runs there too: a netting set of 10 swaps and
swaptions under a CSA, netted, collateralised and reduced on the cards, to a
0.05 % relative standard error of its CVA (126 439 paths, 198 dates;
`build-cuda/qm_gpu_exposure_bench`):

| | CPU 1 thread | CPU 16 threads | 1 V100 | 2 V100 |
|---|---|---|---|---|
| CVA of a collateralised netting set | 71.5 s | 8.2 s | 206 ms | 141 ms |

A card joins a run only with enough work (128 logical blocks) to pay for its
start-up; small runs stay on one. These tables are the measurements of
[`blueprint/wp/19-gpu.md`](blueprint/wp/19-gpu.md); the compiled kernels and
generated adjoints that followed are measured in
[`blueprint/wp/26-performance.md`](blueprint/wp/26-performance.md) and
[`blueprint/wp/27-ir-ad.md`](blueprint/wp/27-ir-ad.md).

## Stack

| Layer | Tech |
|---|---|
| Pricing core | C++20, CUDA 12 (NVRTC, nvJitLink), CMake, vcpkg, Eigen, GoogleTest, Google Benchmark, ASan/UBSan |
| Bindings | pybind11 → a `quantmodeling` wheel |
| API | FastAPI, Pydantic, PostgreSQL, JWT + Google OAuth (PKCE), the Anthropic API (scripting assistant) |
| Front end | React 19, TypeScript, Vite, TanStack Query/Router/Table, Tailwind, react-three-fiber (WebGL vol surfaces), CodeMirror, Storybook, Vitest, Playwright |
| Ops | Docker Compose, GitHub Actions, OpenTelemetry, an audit trail on Kafka, self-hosted behind a Cloudflare Tunnel (no cloud provider) |

Three sibling repositories carry what is not pricing: `data-ingest` (market
data into Postgres),
[`quant-platform`](https://github.com/HadrienT/quant-platform) (audit
events, logs, metrics and traces) and
[`quant-backtest`](https://github.com/HadrienT/quant-backtest) (the C++
backtest engine behind the Backtest page).

## Quality bar

- **C++**: every new engine or instrument ships with a test — ideally a
  property test, not a single numeric equality — and passes an
  AddressSanitizer + UBSan build, not just the release one.
- **Contract-checked API**: the OpenAPI schema and the generated TypeScript
  client are committed; CI regenerates both and fails on any diff.
- **Front-end discipline enforced by lint, not convention**: features can't
  import each other, `shared/` can't import a feature, and no feature file
  exceeds 230 lines — checked by a dedicated test, not a code-review habit.
- **Every valuation can be replayed**: each pricing emits an audit event
  with its inputs, seed and model, and an endpoint re-runs it and compares.
- **An internal engineering log**: [`CLAUDE.md`](CLAUDE.md) documents the
  actual conventions this repo runs on (build commands, coding conventions,
  deployment model) — written for an AI pair-programming agent, but it's the
  same document a human contributor would need.

## Running it

The C++ core is fully self-contained and builds standalone:

```bash
git clone https://github.com/HadrienT/quant-modeling.git
cd quant-modeling
cmake --preset default && cmake --build build
ctest --test-dir build --output-on-failure
```

The API and front end are real too, but market data (prices, option chains,
FRED curves, traded swaps and swaptions, credit spreads) comes from a separate
`data-ingest` Postgres this public repo doesn't publish — `docker compose up --build` needs `PGPASSWORD` pointed at
one to fully come up. The live demo above is the fastest way to see the whole
stack running end to end; the full command reference (wheel build, sanitizer
preset, Python tests, OpenAPI regeneration) is in [`CLAUDE.md`](CLAUDE.md).

## License

The author's own code is under the [MIT licence](LICENSE). The licence covers that code only, and the
author claims no right over anything else found here:

- **Market data**, in this repository or on the site, and the figures computed from them, are not
  under the MIT licence. The data belong to their providers or owners, whose terms apply.
- **Papers, books and regulatory texts** cited or quoted belong to their authors and publishers.
- **Names and trademarks** belong to their owners.
- **Third-party code and tables** keep their own licences: see
  [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
