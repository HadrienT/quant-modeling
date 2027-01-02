# quant-modeling — notes for Claude Code

Derivatives pricing library in **C++20**, exposed all the way to a usable product:
`include/quantModeling` + `src` → **pybind11** bindings → **FastAPI** API →
**React/Vite** front end. ~105,000 LOC of C++ (`include/` + `src/`, without comments,
blank lines and the Sobol table), ~270 GoogleTest files (about 3,000 cases), GitHub Actions CI.

The C++ split is that of a desk library and must be preserved: **payoff**
(`instruments/`), **model** (`models/`), **numerical method** (`engines/`),
**orchestration** (`pricers/` with registry + adapters). No engine may branch on a
product type; no instrument may read market data.

## The chain, layer by layer

| Layer | Where | What it contains |
|---|---|---|
| C++ core | `include/quantModeling/`, `src/` | `core` (types, timegrid, results), `market`, `instruments`, `models`, `engines` (analytic / tree / pde / mc / xva: single-currency exposure engine, on CPU or on both V100s, and two-currency or rate-plus-equity on CPU), `pricers`, `risk` (xVA, WP 23: exposure metrics, netting and profiles per netting set, collateral, CVA / DVA / FVA / MVA / KVA integrals, regulatory capital in `risk/regulatory/`), `utils` (Sobol, Brownian bridge, control variates, greeks) |
| Bindings | `bindings/python/` | pybind11 → `quantmodeling` wheel |
| API | `api/app/` | FastAPI: `routers/` (pricing, market, credit, rates, xva, frtb, portfolio, backtest, auth, local-vol, assistant, admin, site), `credit.py` + `fundamentals.py` (spreads, hazard, Merton, 10-K / 10-Q statements), `xva/` (exposure, CVA / DVA of a netting set on market data, WP 23), `portfolio_counterparties.py` + `portfolio_rates.py` + `portfolio_xva.py` + `xva_equity.py` (counterparties and netting sets of a portfolio, daily marking of its swaps, swaptions, forwards and currency swaps, xVA of one of its netting sets, equity options included; WP 23 §14.16), `xva_fx.py` + `fx_option_market.py` (second currency of the netting set: EUR curve and Hull-White, EUR/USD vol from traded straddles, historical correlations), `swaption_market.py` (ATM normal vols from DTCC swaption trades, to fit Hull-White to the market), `local_vol/` (quote cleaning, IV surface, Dupire), `assistant/` (scripting LLM chat and, in `assistant/strategy/`, the backtest strategy assistant, see below), `audit/` (audit events to the `quant-platform` Kafka), `backtest/` (point-in-time reads, calls to the `quantbacktest` wheel, `backtest.run` event and its replay, the append-only trial ledger of research families in SQLite on the data volume: no computation, see WP 24 § #623), `valuation.py` + `replay.py` (recording and replay of valuations), `xva_record.py` (audit event of an xVA and its replay), `frtb_*.py` (market risk capital of trial portfolios under five rule sets, its audit event and replay; WP 37 §13), `market_making.py` (the paper market maker of `/market-making`, read from what `data-ingest` writes every minute; WP 42), `site_pages.py` (pages hidden from visitors from the `/admin` panel, open to the accounts in `QM_ADMIN_USERS`; presentation only, the API routes stay open), `desk.py` (the exotic desk's daily report, WP 40, written outside the API by `scripts/desk_report.py`), `telemetry.py` (OpenTelemetry), JWT auth, cache |
| Front end | `web/src/` | React 18 + Vite + TypeScript |
| CLI | `main.cpp` | demo binary |

## Neighboring repositories

This repository is not alone on the server; four sibling repositories, each with its own
`CLAUDE.md`, hold what is not pricing:

| Repository | Role for quant-modeling |
|---|---|
| `~/data-ingest` | **All market data ingestion** (Airflow → Postgres). quant-modeling only reads this database (`PGHOST=data-ingest-postgres` through the Docker network `dataplatform`). Missing data is fixed there, not here |
| `~/quant-platform` ([GitHub](https://github.com/HadrienT/quant-platform)) | **Destination of logs, audit events and telemetry** (Kafka, append-only audit Postgres, OpenTelemetry, Grafana). Contract: `~/quant-platform/docs/contract.md`; the producer here is `api/app/audit/` |
| `~/AgenticEnv` | the MCP servers Claude sessions use here (`codeintel`, `cppdev`, `kbase`, `qmharness`; see "C++ navigation and builds" below) |
| `~/quant-backtest` ([GitHub](https://github.com/HadrienT/quant-backtest)) | **Backtest engine** in C++, shipped as the `quantbacktest` wheel. It consumes the `quantModeling` library at a pinned commit; only the database reads, the router, the audit and the `/backtest` page remain here (`api/app/backtest/`, `web/src/features/backtest/`; strategy tab live, hedging and risk model to do, `blueprint/wp/24-backtest.md`). Boundary: `~/quant-backtest/docs/contract.md`. No backtest computation in this repository |

Any new log or business event goes through `api/app/audit/` (`emit()`, `record_fallback()`),
any new metric through `api/app/telemetry.py`, never with a ticker, a user or an IP as a
label. **In dev, never send a test event to the platform**: the `dataplatform` network leads
to production, whose audit database is append-only. Transport, replay of valuations and the
rest: the `audit-telemetry` skill.

## Market data

Market data comes only from **the Postgres database fed by `~/data-ingest`**. **No fallback
to Yahoo Finance**, live or otherwise: data that is absent or too old there is an explicit
error, and missing data is fixed in `data-ingest`. Yahoo IVs already stored in that
database (`QM_OPTION_DATA=legacy`) are not a fallback: they remain the code's default for
dev and tests, and production's rollback; the surface defaults to production's eSSVI (#762). The end-of-day
option history is the one exception to Postgres: `QM_OPTION_HISTORY=files` reads it from
`data-ingest`'s Parquet files, held against its registry (`api/app/option_history.py`). Sources, `market_snapshot.py`, the
`QM_OPTION_DATA` and `QM_VOL_SURFACE` switches and the forward curve: the `market-data`
skill. The `notebooks/` directory is a personal sandbox, out of scope.

## Scripting assistant

The chat of the `/scripting` page (`api/app/assistant/`) calls Claude Haiku through the
Anthropic API; configuration, quota and status route: the `scripting-assistant` skill. Its
prompt describes the scripting language: **when the language changes (new function, new
syntax), update `assistant/prompt.py`**. `pytest` validates its examples against the parser.

The **strategy assistant** of `/backtest` (`api/app/assistant/strategy/`, issue #622,
WP 24 § #622) shares that client, quota and status: it turns a sentence into a
quant-backtest strategy script, checked by `validate_strategy` and read back by
`describe_strategy`. Its catalogue is read from the pinned wheel's
`strategy_grammar()`; after a bump of `api/quantbacktest.pin`, `pytest` checks its
examples against the new engine.

## Commands

| | |
|---|---|
| `cmake --preset default && cmake --build build` | C++ build (Ninja, Release, tests ON). Links with `mold` when it is installed (it is on the server; `QM_USE_MOLD=OFF` forces GNU ld); the CI and the production image keep GNU ld. One ninja, the system's (`/usr/bin/ninja`, as in CI and Docker): two versions wipe each other's `.ninja_log` and the next build rebuilds everything (#439), so `dev_install.sh` removes pip's |
| `ctest --test-dir build --output-on-failure -j16` | C++ tests, or `scripts/make.sh`, which chains all three. Each `TEST()` runs in its own process (`gtest_discover_tests`), so `-j` parallelizes with no shared state; 16 measured at ~1.7 GB above what already runs on the machine (`NPROC=n scripts/make.sh` to change) |
| `cmake --preset asan` then `ctest --test-dir build-asan -j8` | sanitizers (address + UB, both fatal: a finding fails its test, #845), or `scripts/make_asan.sh`. ASan roughly triples memory per process; 8 measured at ~8.4 GB above the baseline, a more significant share of the margin than with the default preset (`NPROC=n scripts/make_asan.sh` to change) |
| `cmake --preset release` | `-march=native` + google-benchmark benchmarks |
| `cmake --preset cuda && cmake --build build-cuda` | CUDA backend (WP 19, both V100s) in `build-cuda/`; nvcc uses `g++-13` as host (CUDA 12.4 rejects gcc 14). `ctest --test-dir build-cuda -L gpu` for the GPU tests only (CI has no GPU and does not build them). The benchmarks (`qm_gpu_bench` and the others): the `hpc-finance` skill. `QM_SCRIPT_JIT=0` turns off the run-time compilation of scripts (NVRTC + nvJitLink). On the Python side: `QM_ENABLE_CUDA=1 scripts/run_api.sh` (or `scripts/dev_install.sh`, `scripts/build_wheel.sh`) for a module with GPU; the production image does so by default (`QM_CUDA=ON`) |
| `scripts/test_affected.py` | the tests a change can affect (level 1, below); `--pr` for level 2; `--dry-run` prints the selection; `--files f1 f2` or `--range A..B` to check what a change would run; `--verbose` streams every step's output. `scripts/test_watch.py` follows a run from another terminal |
| `scripts/page_budget.py` | the Pricing page's default requests on several underlyings (`api/app/page_requests.json`, model `auto`) timed by `qm_multi_asset_lv_bench` on two pinned cores, the production container's; exits 1 when one exceeds the route's engine budget (15 s). Run it before a PR that touches the multi-asset local vol, the AAD tape or the script engine (#615) |
| `scripts/build_wheel.sh` | pybind11 wheel in `dist/` |
| `scripts/install_quantbacktest.sh` | builds and installs the `quantbacktest` wheel (backtest engine, repository `~/quant-backtest`) at the commit pinned in `api/quantbacktest.pin`; no effect if that commit is already installed. Also read by both Docker images and by CI: **bumping the engine version means changing this one file**. `NPROC=n` bounds the compilations (16 by default) |
| `scripts/run_api.sh` | venv + wheel + pinned `quantbacktest` wheel + `uvicorn --reload` |
| `scripts/dev_install.sh` | editable install of `quantmodeling` into `.venv` (build tree `build/pypkg`): afterwards `import quantmodeling` recompiles the changed C++ first, bounded by the ninja pools and `nice` that `pyproject.toml` sets (#680; rerun this script once for an existing `build/pypkg` to pick them up). `SKBUILD_EDITABLE_SKIP=$PWD/build/pypkg` imports the last built module with no rebuild: use it to read results while someone else is editing the C++, or from a worktree whose sources are not the module's (needs scikit-build-core below 1.1.2, which the script pins, #842). The venv's dev tools come from `api/requirements-dev.txt`; `black` there is pinned to the pre-commit hook's version, bump both together. That file takes production's pins (`requirements.txt`) as a constraint (#841): recompile it after any change of `requirements.txt`, with the command in its header |
| `pytest` | Python tests of the API (`api/tests/`: scripting assistant with the real parser and a fake LLM, market snapshot, audit trail, Kafka producer on a fake broker, valuation replay), from the root (`pytest.ini`). Run by CI (`pytest` job, with the real wheel) |
| ML training side (WP 25) | separate `.venv-ml` environment, CI job `pytest-ml`; commands in `blueprint/wp/25-ml.md` (ADR-M3 section) |
| `scripts/clean_worktrees.py` | the agent worktrees under `.claude/worktrees/` whose branch is merged (#771): says what it would remove, `--apply` removes them with their build tree and stops the Vite servers left in them. It leaves alone anything unmerged, not committed, in use or younger than a day, and keeps the branches |
| `docker compose up --build` | full stack (API + front end with HMR) |
| `cd web && npm run dev` | front end only |
| `cd web && npx tsc --noEmit` | front-end typecheck |
| `cd web && npm run lint` | eslint |
| `cd web && npm run build` | Vite production build |
| `cd web && UPDATE_PAGE_REQUESTS=1 npx vitest run src/features/pricing/pageRequests.test.ts` | rewrites `api/app/page_requests.json`, the Pricing page's default requests the GPU kernel warm-up prices (issue #403), after a change of a product, a model or a page default; the test fails until it is regenerated |
| `python scripts/gen_openapi.py web/openapi.json && cd web && npm run api:types:local` | regenerates `web/openapi.json` and `schema.gen.ts` after an API route/schema change (ADR-005). `gen_openapi.py` stubs the pybind11 module, so no running API is needed. Both files are committed; the CI job `api-contract` fails if the diff is not empty |

The `docker compose` host ports are configurable, `QM_API_PORT` (default 8010) and
`QM_WEB_PORT` (default 5180), because several projects run on the same self-hosted server.
Copy `.env.placeholder` to `.env`.

## Tests: three levels

Running everything after every change is slow (the GPU suite alone takes about 9
minutes, pytest 2.5, and each run rebuilds), and the CI runs everything anyway.
The GPU suite takes 40 to 50 minutes once after any change to the embedded script
kernel (`src/gpu/script_jit_kernel.cu` and the headers it includes, listed in
`build-cuda/qm_script_jit_kernel_0.fatbin.d`, `core/types.hpp` and `utils/rng.hpp`
among them): every cached cubin is then stale and each script test compiles its
kernels again (#620). `test_affected.py` says so before the suite ("kernel cache:
cold"), and prunes the cache first (`build-cuda/qm_kernel_cache prune 7`: an older
build's kernels unused for a week).

1. **While developing**: `scripts/test_affected.py`: the C++, GPU, API and front-end
   tests the files changed against `origin/main` can affect (selection rules in the
   script's docstring). A build file change runs the whole CPU suite.
2. **Before opening a PR**: `scripts/test_affected.py --pr`: the whole CPU suite
   (with the `long` label: suites named `*Long`, full-resolution twins of tests the
   CI runs coarser, which levels 1 and 3 leave out),
   the whole GPU suite when the change reaches the GPU code -- **the CI has no
   GPU, nothing else will run those tests** --, the whole pytest when the API,
   the bindings or the library changed. ASan (`scripts/make_asan.sh`) when memory
   handling changed.
3. **The CI**: everything but the GPU and the `long` label.

**The output of `test_affected.py` is already compact: do not filter it** (no
`| tail`, `| grep`, nor a background run read from its end). It prints one line per
step and every failure in full; a filter can cut a failure's detail. The full log
(`<build dir>/test-runs/latest.log`) is for what the summary leaves out on purpose
(the tests that passed, the warnings).

One build tree on the server: `build-cuda/` holds the CPU tests too, and the
script uses it when it exists, so the library is not compiled twice; the
CPU-only build is the CI's.

## C++ navigation and builds: the `codeintel` and `cppdev` MCP tools

`.mcp.json` (per machine, not tracked) starts AgenticEnv's MCP servers. Their tools are
deferred: load them with `ToolSearch` (`select:mcp__codeintel__code_outline,...`) before
the first call. Pass `root` = the repository's absolute path, and leave out `build_dir`
and `preset` (both default to `build-cuda/`). Positions are the 1-based line and column of
the symbol's name.

**`codeintel`** answers C++ questions from clangd's index of `build-cuda/`. Use it instead
of reading a whole file or grepping for a C++ symbol: it costs a fraction of the tokens,
and it tells overloads apart and ignores comments.

- `code_outline`: a header's classes, methods and signatures, with line ranges. Read it
  before a large header, then read only the lines you need.
- `code_find_symbol` to find where something is; `code_definition` and `code_signature`
  for the exact declaration and its doc comment.
- `code_references` (exhaustive: see `total_found`), `code_implementations` (every class
  deriving an interface), `code_callers` / `code_callees`: run them before changing a
  signature or an interface, to know every site.
- `code_registry_matrix` with no arguments: the (instrument, model, engine) pricers that
  `src/pricers/registry.cpp` registers.
- `code_includes` with `direction: "included_by"`: the files a header change reaches.

Check `index.complete`. `false` means clangd was still loading or re-indexing when it
answered (after a branch switch, or a change to a widely included header), so the answer
may miss files: call again. Each call starts clangd, so it takes 3 to 4 s (8 s for
`code_implementations`). `grep` stays the tool for text: strings, comments, CMake, Python.

**`cppdev`**: `cpp_build` (a `target`) and `cpp_test` (`filter` and `label` are ctest
regexes) replace Bash `cmake --build` and `ctest` for one target or a test selection.
They run at `nice -n 15`, with `-j 24` for builds and `-j 16` for tests, and `gpu` tests run
alone at `-j1`. Their output is structured: every error, at most 20 warnings, and only the
failed tests; a filter that matches no test returns `ok: false` with a note. `cpp_targets`
lists `build-cuda/`'s targets. `cpp_affected` (`pr: true` before a PR) runs
`scripts/test_affected.py` and returns it as data: counts per step, every failed test
with its whole output, and the log path. Use it in place of running the script in Bash;
its output needs no `tail` or `grep` either. For GPU work, the `cuda_*` tools
(`cuda_build`, `cuda_test`, `cuda_sanitize`, `cuda_resources`, `cuda_profile`,
`cuda_kernel_metrics`, `cuda_bench`): the `hpc-finance` skill says when to use each.

## Tracking work: GitHub Issues, no handoff markdown

The project's "JIRA" is the repository's **GitHub Issues**. `gh` is authenticated (account
`HadrienT`).

- **At the start of a session**: `gh issue list --state open`.
- **Reading an issue**: `gh issue view <n> --json title,body,comments`. Outside a terminal,
  `gh issue view <n> --comments` prints the comments only, without the title or the body, so
  nothing at all for an issue with no comment (#680).
- **Issue handled** → `gh issue close <n> --comment "done in <sha>"`.
- **Waiting on a PR's CI**: hand it to the `ci-watcher` subagent (`.claude/agents/ci-watcher.md`, Haiku) with the PR number rather than polling `gh` in the main session; it reports "green" or the failing job with the useful lines of its log, and never pushes or merges.
- **Never** a markdown handoff file between sessions. A task that outlives the session is
  an issue.
- Large pieces of **design** live in `blueprint/wp/*.md`; the issue points to them, it does
  not replace them.
- **Every work package carries a status**, as the first row of its header table
  (`| **Status** | ... |`) or a `**Status:**` line under its title: *Done*, *In progress*
  or *Set aside*, then what was delivered, what was set aside or became obsolete and why,
  and the issue that holds what remains. Update it in the same PR as the lot that changes
  it, so that the work packages alone say what is done and what was dropped. A work package
  that no longer serves anything is deleted, not left stale.
- `blueprint/README.md` holds the dependency graph between work packages: consult it before
  starting a work package, to check that its prerequisites are done.

## Reference documents

| File | Role |
|---|---|
| `blueprint/` | Specification of the work packages: the front-end rewrite (WP 00–14, merged into `main`), then the C++ core projects (WP 16 scripting, WP 17 AAD, WP 26 performance, WP 27 IR and source-transformation AD). Dependencies, acceptance criteria. |
| `etc/roadmap.md` | Six-month quant strategy: calibrated stochastic vol, AAD, GPU Monte Carlo, xVA capstone. A strategy document, not a spec. |
| `etc/todo.md` | "Desk grade" checklist: what is missing to resemble a production library. |
| `etc/structure.md` | Layout of the C++ library: what goes in each directory. |
| `docs/validation/` | Model validation files: one per model and product, written so that a reader who has never seen the code can accept or refuse the model. Every number comes from `validation/<file>/run.py`; `docs/validation/README.md` gives the format. A change that moves a price covered by a file fails `api/tests/test_validation_files.py`: run the file again, then `python -m validation.render`. |
| `etc/bytecode-aad-gpu-ordre-2.md` | Detailed explanation of what goes beyond Savine's two books: script bytecode, AAD on GPU (duals, per-path adjoint without a tape), second-order AAD. Keep it up to date when this code changes. |

**Performance first, the books as references (decided by the maintainer on 2026-11-12).**
WP 16 and WP 17 were built close to Savine's two books (scripting, AAD) on purpose; that is
no longer a constraint. Depart from the books whenever it buys speed or exactness (WP 27
replaces the GPU's hand-written adjoints with an IR of our own and source transformation),
and keep the book's implementation where it serves as the oracle (the CPU tape checks every
new derivative). Say in the work package why a departure is made; no ADR is needed to keep
a book's name or layout away.

## Conventions

- **Language: English by default.** Everything you produce is in English: code, identifiers, comments, commit messages, PRs, issues, documentation and interface text. The only exception is the conversation: reply in the language the maintainer writes in, so in French when they write in French. `blueprint/` and `etc/` are historically in French: new content there is in English too.
- **Commits: go through a branch, never directly on `main`.** End messages with
  `Co-Authored-By: Claude <model> <noreply@anthropic.com>`, naming the model in use.
- **C++**: `clang-format --style=file`, **version 18** (the one used by CI, job
  `format-check`; pre-commit is pinned to the same). A badly formatted file fails CI; the
  pre-commit hook (below) prevents it. To reformat everything by hand:
  `pre-commit run --all-files`. **Python**: `black`.
- **The pre-commit hook is installed on the server** (`.git/hooks/pre-commit`, shared by
  both worktrees): on each `git commit`, clang-format 18 and black reformat the staged files.
  If it changed anything, the commit **stops** ("files were modified by this hook"): run
  `git add` on the same files again, then `git commit`, that is all. Never bypass it with
  `--no-verify`. On another clone: `uv tool install pre-commit && pre-commit install -t pre-commit`.
- The pre-push stage of `.pre-commit-config.yaml` (`cmake + ctest`) **is not installed**:
  nothing stops a push with red tests except CI. Run `scripts/make.sh` before pushing C++.
- Any new engine or instrument comes with its test in `tests/`, preferably a *property* test
  (call-put parity, `in + out = vanilla`, monotonicity bounds, convergence order measured in
  log-log) rather than a simple numeric equality.
- **Any visual change to the site** (component, page, form, table, chart, `theme.css`) follows the `web-design`
  skill (WP 35, direction A): tokens only, the workbench form and result patterns, and a screenshot check in
  both themes at 1440 and 390 px.
- The front end lives in `web/src/` (`app/`, `features/`, `shared/`). Rules checked by
  ESLint and `web/tests/discipline.test.ts`: a
  feature does not import another feature, `shared/` imports neither `features/` nor `app/`,
  a file in `features/` does not exceed 230 lines (extract a component rather than raising
  the cap).

## Deployment

Self-hosted (`docker-compose.prod.yml` behind a Cloudflare tunnel), not on Google Cloud.
`~/quant-modeling` is **development** (branches, commits, PRs: Claude sessions work here);
`~/quant-modeling-prod` is **the live site, always on `main`**, a worktree of the same
repository used only for `./scripts/deploy.sh`. **Never edit or commit from
`~/quant-modeling-prod`.** Flow: branch → PR → merge into `main` → deploy. Image, `VITE_*`
build variables and the rest: the `deploy` skill and `deploy/RUNBOOK.md`.
