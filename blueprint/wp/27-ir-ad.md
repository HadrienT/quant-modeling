# WP 27 — An IR of our own, and derivatives by source transformation

| | |
|---|---|
| **Status** | In progress: see §14 for what is done and measured (design decided by the maintainer on 2026-11-12, option B of #239) |
| **Depends on** | 16 (scripting), 17 (AAD: the CPU tape stays the oracle), 19 (GPU Monte-Carlo), 26 (scripts compiled with NVRTC, catalogue products as scripts) |
| **Issue** | #239 (and one issue per lot, below) |
| **Rule** | Performance first, the books as references (CLAUDE.md, 2026-11-12) |

## 1. Why

Today a derivative has three implementations:

- **CPU:** Savine's tape. General and exact, but every operation allocates a
  node, and a daily Asian of 100 000 paths takes about 5 s on one thread.
- **GPU, few parameters (Black-Scholes, Heston):** dual numbers. No code to
  write, but the cost grows with the number of parameters (8 at most).
- **GPU, many parameters (local vol):** a per-path adjoint **written by hand**
  for every bytecode instruction and for the model's step, run by the
  interpreter only (the compiled kernels price, they do not differentiate).

The hand-written part is the bottleneck. SLV, more than two assets and the
CVA's sensitivities are missing because each needs another adjoint written,
and checked, by hand. Second-order risks exist only on the CPU tape and are
not exposed.

WP 27 replaces the hand-written derivatives with **one mechanism**: the
script and the model's step become a small program in an intermediate
representation (IR) of our own, and the derivatives are **new programs built
from it by a transformation** (forward, reverse, and the two composed for the
second order). The GPU then compiles them like the prices (NVRTC, P1b).

## 2. Decisions (maintainer, 2026-11-12)

1. **Option B:** an IR of our own and source-transformation AD, not
   Enzyme or CppADCodeGen (§12 says why), not more hand-written adjoints.
2. **Regularity**, for derivatives that are exact on every path: the four
   rungs of §8, **in that order** — conditional expectations first, then C¹
   smoothing, then Vibrato, the bump on the adjoint last.
3. **Second order in the API and on the front end**, not only in the core.
4. The CPU tape (WP 17) stays, as the **oracle** every new derivative is
   checked against, path by path.

## 3. What an IR is, and why ours is small

A compiler does not go straight from text to machine code. It goes through
an **intermediate representation**: simpler than the language (no syntax
sugar, every operation explicit), more abstract than the machine (no
registers, no memory addresses). LLVM IR is the best-known one: C, C++, Rust
and CUDA all go through it. Every optimisation and every transformation is
written once, on the IR, and serves every language above and every machine
below.

Ours does the same for a much smaller world. A script and a model step only
ever do arithmetic on real numbers, call a few functions (`exp`, `log`,
`sqrt`, Φ⁻¹, a grid lookup), compare, branch, loop over dates, and read the
market state of the current date. There are no pointers, no allocation, no
aliasing, no recursion. That is what makes an IR of our own reasonable: the
hard parts of a general compiler (memory, aliasing, calls) do not exist here.

### 3.1 SSA: every value assigned once

The IR is in **static single assignment** form: every intermediate value has
a name and is assigned exactly once. The script

```
2027-01-04
    acc = acc + spot()
    pays max(acc / 252 - 100, 0)
```

becomes, for that date,

```
%1 = load_spot 0
%2 = add %acc.in, %1
%3 = div %2, 252.0
%4 = sub %3, 100.0
%5 = max %4, 0.0
%6 = load_numeraire
%7 = div %5, %6
%payoff.out = add %payoff.in, %7
%acc.out = %2
```

SSA is what makes derivatives mechanical: each line is one operation whose
local derivatives are known (`d%2/d%1 = 1`, `d%5/d%4 = [%4 > 0]`, …), and the
names say which value feeds which. The bytecode's stack machine hides that
(a value is "whatever is on top of the stack"); SSA states it.

### 3.2 Control flow stays structured

A script's `if` and a model's loop over its steps are kept as **structured
regions** (an `if` with its two blocks, a loop with its body), not as jumps.
That keeps the reverse pass simple: a region is reversed as a whole. A pure
`if` (no `pays`, no assignment to a variable read later) becomes a `select`
(both sides computed, one kept), which the GPU prefers and the derivative
handles like any operation; an `if` with side effects stays a region, and the
forward pass records which way it went (one bit) for the reverse pass.

The fuzzy `if` is a region whose two blocks both run and are blended — the
same structure, with the blend as ordinary arithmetic.

### 3.3 The model's step is in the IR too

The model describes its step with an **IR builder** in C++ (functions that
append operations), once. Black-Scholes's step is three operations; local
vol's adds a grid lookup (`grid_bilinear`, an IR operation whose derivative
with respect to the grid points is known); Heston's adds the variance update.
A script and its model become one program per date: model step(s), then the
script's statements.

This is where the hand-written adjoints disappear: a new model is written
once, as its price, and every derivative of it follows.

### 3.4 The operations

| Family | Operations |
|---|---|
| Arithmetic | `add sub mul div neg` |
| Functions | `exp log sqrt pow abs min max inv_normal` (Φ⁻¹: AS 241, as P1i) |
| Logic | `cmp_lt cmp_le cmp_eq …`, `select`, fuzzy `ramp` (§8) |
| Market state of the date | `load_spot i`, `load_df k`, `load_survival k`, `load_numeraire` |
| Model | `draw j` (the Gaussian of the step), `grid_bilinear`, `param p` (a differentiable input: spot, rate, a vol, a grid point) |
| State | variables in and out of a date, `pays` |
| Regions | `if`, fuzzy `if`, `loop` over steps |

Every operation carries the rules the transformations need (§5) — its local
derivatives, and what its reverse needs from its forward.

## 4. The pipeline

```
script text ──parser──> AST ──lowering──> IR ──passes──> IR ──transformations──> IR' ──backends──> code
model step  ─────────────IR builder──────────┘                (tangent, adjoint,          CUDA (NVRTC)
                                                                tangent∘adjoint)          CPU bytecode
```

- **Lowering:** the AST (after the existing passes: variable indexing, domain
  processing, df and barrier lookups) to IR. The parser and the language do
  not change.
- **Passes:** constant folding, common subexpressions, dead code (a value
  nothing reads, a variable never paid from). They follow the bits rule of
  P1: no reassociation, no contraction into FMA, the same operations in the
  same order as the interpreter, so that a price stays bit for bit.
- **Backends:** CUDA source compiled with NVRTC, as P1b does from the
  bytecode today; and the existing bytecode for the CPU (scalar and batched
  interpreters), so that the CPU keeps its current paths unchanged.

## 5. The transformations

### 5.1 Tangent (forward mode)

For k directions (the parameters one differentiates), every value `v`
carries `v̇₁ … v̇ₖ`, and every operation computes them from its operands'
(`mul a, b` → `ȧ·b + a·ḃ`). This is what the dual numbers do today, but as
generated code: the compiler sees the whole computation, keeps the tangents
in registers and drops the ones that are always zero.

Cost: about k + 1 prices. Right for few parameters and for the second order
(§5.3).

### 5.2 Adjoint (reverse mode)

One forward pass computes the values; one backward pass, through the
operations in reverse order, propagates `v̄ = ∂payoff/∂v` from the payoff to
the parameters (`mul a, b` sends `v̄·b` to `ā` and `v̄·a` to `b̄`).

Cost: about 3–4 prices, **whatever the number of parameters** — every
local-vol grid point at once.

The question is what the backward pass needs from the forward one. The tape
answers "everything, always". We answer at compile time:

- **Checkpoints at dates.** The forward pass keeps the state at the start of
  each date (the model state and the script's variables): a few numbers per
  date per path. The backward pass, date by date from the last, recomputes
  that date's forward operations from its checkpoint, then reverses them.
  Within a date, nothing is stored but what the recompute gives back.
- **Branches:** one bit per `if` (and per `min`/`max`) recorded forward, read
  backward.
- **Draws:** not stored; regenerated (Philox and Sobol are counters: draw j
  of path p is a pure function of `(seed, p, j)`), as the current per-path
  adjoint does.

The memory per path is therefore known before the kernel runs (checkpoints ×
dates + bits), small, and in registers or local memory, never allocated.

### 5.3 Second order: tangent over adjoint

Applying the tangent transformation to the adjoint program gives, in one
pass, `∂²payoff/∂θ ∂θ_d` for every parameter θ and one direction d — a row of
the Hessian. Gamma is the spot direction's row read at the spot; vanna, the
same row read at the vol; volga, the vol direction's row. One pass per
direction asked, each costing a few adjoints.

This is exact only where the payoff is smooth enough on each path (C¹ in the
parameters): §8 is what makes it so.

### 5.4 How we know it is right

- **The tape:** for every library script and every model, the adjoint's
  gradient equals the CPU tape's on the same path, to 1e-12 relative.
- **Finite differences:** the tangent and the adjoint agree with each other
  and with central differences of the price.
- **Symmetry:** `∂²/∂θᵢ∂θⱼ = ∂²/∂θⱼ∂θᵢ` from two directions.
- **The bits of the price:** the IR's CUDA backend prices to the same bits as
  today's compiled kernels.

## 6. GPU specifics

- The derivative kernels are compiled per request like the prices
  (specialised to the model and the script's constants, cached by hash).
- Gradients summed over paths through the logical blocks (no `atomicAdd`),
  the same bits on one or two V100s.
- Register pressure is the risk: an adjoint kernel holds more live values
  than a price. Measured per model, with the occupancy lever of #130 if
  needed.

### 6.1 What is code and what is data

A compiled kernel is specialised to what it is built from; everything else
is an argument. Today (P1b) the cache key is (GPU architecture, generated
source), and the source holds:

- the script's operations, **with the numbers written in the script as
  literals** (exact hexadecimal floats);
- the request's shape (`CudaKernelSpec`): the model kind, the number of
  assets, the sampling options.

The market inputs (spot, rate, dividend, vols, a local-vol grid, Heston's
parameters, correlations), the event times, the discount maturities, the
number of paths and the seed are arguments: changing them reuses the kernel.

Three things keep the catalogue from being compiled once and for all:

1. **Product terms are literals.** WP 26 P3's builders write the strike, the
   barriers, the coupons, the notional and, for the lookback, the autocall,
   the worst-of and the mountain, the initial spot into the script: every new
   set of terms is a new kernel (about 0.5 s on a V100).
2. **The number of dates is code.** The generated function dispatches on the
   event index; identical events share their code, but an Asian on 252
   fixings and one on 253, or an autocall on 8 dates and one on 12, are two
   kernels.
3. **The cache lives in the API process.** It is empty after every restart
   and every deployment: the first user of each product pays the compile.

Lot L1b removes the three:

1. **Terms as kernel parameters.** A term becomes an IR input (`param`, like
   a market input) rather than a constant: the builders mark the numbers that
   are terms, and the backend passes them as arguments. Scripts written by
   users keep their numbers as literals (they are the script).
2. **Dates as data.** The kernel reads the events' kinds and order from an
   array and runs each distinct event's code from it, instead of a `switch`
   over every index: one kernel per product *shape* ("autocall, memory
   coupon, terminal knock-in"), whatever its number of dates.
3. **A cache on disk.** The compiled binary (cubin) stored under the hash of
   its source, the GPU architecture and the library's version: it survives
   restarts, and deployments that leave the generated code unchanged.
4. **A warm-up at start.** The API compiles the catalogue's shapes when it
   starts (as `calibration_warmup.py` warms the calibrations), before the
   first request.

The bits do not move: a term read from an argument is the same double as the
literal it replaces, and the operations stay in the same order (checked
against the literal kernels).

Then a catalogue product never waits for a compile, whatever its terms and
its dates; a script written live on the scripting page compiles once, at its
first use, and is cached like the rest. The CPU interprets and compiles
nothing.

## 7. CPU specifics

The CPU keeps its tape for the oracle and for what the IR does not cover yet.
Once the adjoint IR runs through the batched interpreter (lot L7), the CPU's
risks come from it too, several times faster than the tape.

## 8. Regularity: making pathwise derivatives exact

A pathwise derivative is the derivative of the payoff on one path, averaged.
It is right only if the payoff is continuous in the parameters on each path
(first order) or continuously differentiable (second order). A hard barrier,
a digital or the kink of a call break that. In the order decided:

1. **Conditional expectations, computed by the model.** Integrate the
   discontinuity out analytically, where a formula exists. `survivalAbove /
   survivalBelow` (WP 26 P2) already does it for barriers. Extended to the
   last step of a path: a payoff `max(S_T − K, 0)` replaced by its expectation
   over the last model step given the state before it — Black-Scholes's
   formula on one step, smooth to every order. No bias.
2. **C¹ smoothing in the fuzzy logic.** The fuzzy ramp today is linear, with
   corners where it meets 0 and 1: its derivative jumps there, and the
   pathwise second derivative of a fuzzy call is twice the true gamma
   (`etc/bytecode-aad-gpu-ordre-2.md` §III.3). A ramp with smooth joins
   (C¹ or C², e.g. a smoothstep polynomial) makes the tangent-over-adjoint
   exact for the smoothed payoff. The smoothing's bias stays controlled by ε,
   and is said.
3. **Vibrato (Giles).** Pathwise everywhere but on the last step, a
   likelihood-ratio weight there. Unbiased even for a digital, noisier: for
   what 1 and 2 do not cover.
4. **The bump on the adjoint** (WP 17's method): an adjoint at the spot
   bumped up and down. Biased in h², robust; the fallback and an oracle.

The engine picks, per product, the first rung that applies, and the
diagnostics say which.

## 9. Second order in the API and on the front end

- **API:** the pricing responses gain second-order greeks with their errors:
  gamma (already reported, now by tangent over adjoint where exact), vanna,
  volga, and the cross-gammas for several underlyings; the method in the
  diagnostics. The OpenAPI document and `schema.gen.ts` are regenerated (ADR-005).
- **Front end:** the greeks table shows a second-order section, each number
  with its error and the method that gave it; nothing shown without its
  error (displayed metrics must be defensible).

## 10. Lots

| Lot | Content | Acceptance |
|---|---|---|
| **L1** IR and lowering | The IR's data structures, the lowering from the AST, the passes, a printer; the CUDA backend for prices | Every library script prices **to the same bits** as P1b's compiled kernels, on BS, local vol, Heston |
| **L1b** Compiled once | Terms as kernel parameters, dates as data, a cache on disk, a warm-up of the catalogue's shapes at start (§6.1) | Same bits as the literal kernels; one kernel per product shape; no catalogue request compiles after start (measured: the first request after a restart at the warm cache's latency) |
| **L2** Model steps in the IR | BS, local vol, Heston written with the IR builder; the price kernels generated from model + script together | Same bits as the current kernels; the hand-written GPU step code no longer used for scripts |
| **L3** Tangent | The forward transformation; replaces the GPU duals | Same risks as the duals to 1e-14; no direction limit of 8 |
| **L4** Adjoint | The reverse transformation, checkpoints at dates, branch bits | Gradient = CPU tape per path to 1e-12 on every library script and model; local vol faster than today's hand-written per-path adjoint; the hand-written instruction adjoints deleted |
| **L5** More models | SLV, several assets beyond two, jump models (where the pathwise derivative exists) in the IR | GPU risks for each, checked against the tape |
| **L6** Second order | Tangent over adjoint; the regularity rungs of §8 in order; API and front end | Gamma, vanna, volga against closed forms (BS vanilla, barrier); symmetry; the fuzzy call's factor 2 gone with the C¹ ramp |
| **L7** CPU | The adjoint IR through the batched interpreter | Same gradients as L4; faster than the tape |
| **L8** CVA (WP 23) | The exposure engine's sensitivities on the same machinery | Against the tape of lot X8 |

## 11. What does not change

The language, the parser, the scripts users write, the CPU bytecode
interpreters (still the CPU's path and the fallback), the CPU tape (the
oracle), the logical-block reduction and its bits.

## 12. Options not taken

- **More hand-written adjoints (option A):** a linear cost in models and in
  checks; what WP 27 exists to end.
- **Enzyme (AD on LLVM IR):** mature, but needs clang instead of NVRTC, so a
  full LLVM toolchain in the production image, and differentiates our C++ as
  written (templates, indirections) rather than the small programs above.
- **CppADCodeGen (tape once, generate code):** closer to the tape, but a tape
  recorded on one path does not hold for another when branches depend on the
  data, which every barrier and autocall does.

## 13. Risks

- **Compile time:** an adjoint kernel is several times a price's; NVRTC's
  cost per new script grows. Mitigation: lot L1b (terms and dates as data,
  one kernel per product shape, a cache on disk, a warm-up at start).
- **Registers:** see §6.
- **Bits:** the passes must not reorder floating-point operations (§4).
- **Scope:** L1–L4 replace what exists; L5–L8 extend it. The lots are
  ordered so that each one ends with something measured and merged.

## 14. Progress

### 14.1 L1 done: the IR, its lowering, and the CUDA backend for prices (2026-11-14)

What was built:

- `scripting/ir.hpp`, `src/scripting/ir.cpp`: the instructions (§3.4), a
  block per event, the builder, the lowering from the tree
  (`ir::lower_script`, a visitor that mirrors `scripting/compiler.hpp`
  statement for statement), dead-code removal, a printer
  (`ir::to_string`), and a reference evaluator on the CPU (`ir::run_block`).
  `ScriptedProduct::ir()` holds it next to the bytecode.
- `src/scripting/ir_cuda.cpp`: the CUDA backend. It replaces the
  bytecode-to-CUDA generator of WP 26 P1b, which is deleted; the kernel it
  links into (`src/gpu/script_jit_kernel.cu`) is unchanged.

How the design's choices came out:

- **SSA with structured regions**, as §3.1–§3.2. Every variable is renamed
  at each assignment; a hard `if` ends with one `phi` per variable its two
  blocks leave different. A fuzzy `if` needs no save and restore of the
  variables any more: both blocks read the values from before the `if`, and
  a `fuzzy_phi` picks the then-value, the else-value or their blend from the
  mode (the degree at or below 0, at or above 1, in between). The blend is
  one instruction with its own rule rather than three arithmetic ones, so
  that a block that did not run is never read.
- **Passes at construction.** The builder shares a value when the same
  operation on the same operands is visible from the current region (common
  subexpressions, scoped by region), and folds an operation on constants only
  through `+ − × ÷ √ min max abs neg`, which IEEE 754 rounds the same on
  every machine; `exp`, `log` and `pow` are left to run time (their last bit
  is the library's, and the GPU's is not the host's). Dead code is removed
  per event.
- **Not done in L1** (no measured need): turning a pure `if` into a `select`
  (the device compiler already does it where it pays), dead variables across
  events, and the `loop` region -- the loop over the model's steps stays in
  the kernel that calls the generated code, which is how the adjoint will
  walk it backwards too (§5.2's checkpoints are per date).

Acceptance (same bits as P1b's kernels):

- CPU, in the CI: `tests/testScriptIr.cpp` -- every library script, crisp and
  fuzzy, event by event on 400 random paths: every variable and the payoff
  equal the bytecode interpreter's bit for bit (and the fuzzy blend mode is
  hit more than 1 000 times).
- GPU: `tests/gpu/testGpuScriptJit.cpp`, unchanged -- the kernel compiled from
  the IR against the interpreter on the device, Black-Scholes (one and
  several assets), local vol, Heston and SLV, crisp and fuzzy, Philox and
  Sobol: same bits.

Measured (one V100, `qm_script_jit_bench`, Philox + antithetic, ms for the
paths of §11's cases; before = the bytecode generator on the same commit):

| Case | Before | From the IR |
|---|---|---|
| barrier_bs | 6.48 | 6.35 |
| barrier_lv | 8.81 | 8.77 |
| asian_bs | 16.47 | 15.69 |
| asian_lv | 20.62 | 20.08 |
| autocall_bs (3 assets) | 3.48 | 3.48 |

The same prices to the bit, 0 to 5 % faster (shared subexpressions).

### 14.2 L1b done: compiled once (2026-11-14)

The four items of §6.1, in the order built:

1. **Dates as data.** The generated function no longer has one `case` per
   event index but one per distinct block; which block a date runs is an
   array on the device (`ir::Script::event_block`). An Asian on 252 fixings
   and one on 253 are the same source.
2. **Terms as kernel parameters.** `ScriptSettings::terms_as_parameters`
   lowers every number of the script to a `param` read from an array of
   terms, one array slice per event (`ir::Script::event_terms`), instead of a
   constant. It is set for the scripts the library writes
   (`pricers/script_route.cpp`: the catalogue's routes); a script a user
   wrote keeps its numbers as constants. Two dates of an autocall with
   different coupons are then the same block, and two autocalls with other
   barriers the same kernel. Not done as "the builders mark the numbers that
   are terms": every number of a library script is a term, which needs no
   marking and no change to the language.
3. **A cache on disk** (`src/gpu/script_jit.cpp`). Each linked cubin is
   written under the hash of (the embedded kernel it was linked with, the
   architecture, the source), in `QM_KERNEL_CACHE_DIR` (default
   `~/.cache/quantmodeling/kernels`; `/app/data/kernels`, on the data volume,
   in the compose files; `QM_KERNEL_CACHE=0` turns it off). The file holds
   the source, compared on load, so a hash collision cannot hand out the
   wrong code. A kernel is 35 to 60 kB (130 kB median in the development
   cache, 2026-12-14). Every change to the embedded kernel makes the whole
   cache stale; `prune_script_kernels` (`build-cuda/qm_kernel_cache prune
   7`, run by `scripts/test_affected.py` before the GPU suite) removes an
   older build's kernels unused for a week, a read refreshing the file's
   date (issue #620: 58,763 files, 8.9 GB, removed on the first run).
   *Issue #626*: a pricing reports what it did with its kernels. A kernel
   log opened on the calling thread (`gpu/kernel_log.hpp`,
   `begin_kernel_log` / `end_kernel_log`, carried to the threads a run
   starts) records each kernel compiled, read from the cache or found
   loaded; the API puts it in `PricingResponse.kernels` and takes the
   compile out of `engine_ms` into `timings.compile_ms`. A compile-only log
   makes each GPU script run compile its kernel and throw
   `KernelCompiledForRequest` (a `GpuUnavailable`, so that Auto prices that
   run on the CPU on a few paths and the request reaches its next runs):
   `POST /price/scripted/compile`, the Scripting page's Compile, compiles
   exactly what Price will run without launching anything, per request
   where #560's `QM_KERNEL_COMPILE_ONLY` is per process.
4. **A warm-up at start** (`api/app/kernel_warmup.py`, `QM_KERNEL_WARMUP=1`,
   set in production). Two steps in a background thread: the kernels the
   cache holds from an *older build* are compiled again from the source
   stored with them (`rebuild_script_kernels`: after a deployment that
   changes the embedded kernel, every script priced before -- catalogue and
   users' -- is ready again); then 47 seed pricings of the catalogue's usual
   shapes (call / put, the four barrier kinds, the averages, the lookback
   styles, the multi-asset products) on 4 096 paths, which compile what the
   cache has never seen.
   *Since issue #560* the seeds are no longer priced: the forward curve's
   pillar count is data, so the library's kernels depend on nothing a
   market changes, and `python -m api.app.kernel_warmup --compile` builds
   them on the CPU in a compile-only process (`QM_KERNEL_COMPILE_ONLY=70`,
   nothing launched) while the production image builds; the image reads
   them from `QM_KERNEL_BAKED_DIR`. Before the swap, `--compile --page`
   sends the page's own requests through the pricing service on the real
   market, compile-only as well, for what synthetic inputs cannot reach
   (signed parts, smoothed price runs). The start-up warm-up only rebuilds
   the stale kernels, on the CPU (`deploy/RUNBOOK.md`).

Acceptance:

- **Same bits as the literal kernels.** `tests/testScriptIr.cpp` runs every
  library script with its numbers as terms through the IR evaluator against
  the bytecode (which holds them as constants): same bits.
  `tests/gpu/testGpuScriptJit.cpp` does the same on the device
  (Black-Scholes, and local vol fuzzy under Sobol).
- **One kernel per product shape.** `ScriptCudaCodegen.
  TermsAndDatesAreDataNotCode`: another strike and barrier, or 30 monthly
  dates instead of 12, give the identical source.
- **No catalogue request compiles after start.** Measured with
  `qm_script_jit_bench` (first call minus the median of the next five, per
  case): 405 to 571 ms in a process that compiles, 0 ms in a second process
  that reads the cache. The warm-up takes 31 s on an empty cache (45 kernels
  compiled, in the background) and 1.7 s when the cache is warm.
  `GpuScriptJitTest.KernelsAreReadBackFromTheDiskCache` checks the read-back,
  a corrupt file ignored, and a stale kernel rebuilt from its source.

What it costs, measured (one V100, ms, the script's numbers as constants
against as terms; `qm_script_jit_bench 1 0 "" philox|sobol terms`):

| Case | Philox, constants | Philox, terms | Sobol, constants | Sobol, terms |
|---|---|---|---|---|
| barrier_bs | 6.35 | 6.62 | 13.24 | 13.61 |
| barrier_lv | 8.77 | 9.27 | 14.9 | 17.7 |
| asian_bs | 15.69 | 15.96 | 36.24 | 36.77 |
| asian_lv | 20.08 | 20.43 | 44.03 | 44.47 |
| autocall_bs | 3.48 | 3.62 | 5.62 | 5.62 |

2 to 6 % a path (a term is a load, where a constant was folded into the
code), 18 % in one case (the local-vol barrier under Sobol, repeated three
times), against the 0.4 to 0.6 s every new set of terms cost before. The
same prices to the bit.

Found on the way: NVRTC and nvJitLink already keep a cache of their own
(`~/.nv/ComputeCache`): a second process compiled the same source in about
35 ms instead of 500. It is capped at 1 GiB, shared with every other CUDA
program of the user and lost with the container's file system, hence the
cache of our own on the data volume.

### 14.3 L2 to L5 done: the path in the IR, tangent and adjoint by transformation (2026-11-14)

**What was built.**

- `scripting/ir_path.*` (L2). A path is three kinds of block on one state
  array `[spots | variance | script variables | payoff]`: `init` (the state
  at t = 0 from the parameters), the model's `step`, and the script's events
  bound to the state. The steps of Black-Scholes (one and several assets),
  local vol, Heston and SLV are written once with the IR builder, operation
  for operation as `path_steps.hpp` and `mc::script_path` compute them. The
  grid lookups are IR operations (`grid_vol`, `grid_leverage`) that call the
  models' own functions; their slope and the share of each grid point are
  in `scripting/ir_grid.hpp`. Two variants, as the hand-written path has for
  `double` and `Dual`: the price (Black-Scholes on its tabulated
  coefficients, numeraire and discount factors read as data) and the one the
  derivatives are taken from (Black-Scholes on its parameters, `exp(r t)`
  from the rate).
- `scripting/ir_ad.*` (L3, L4). `tangent(block, directions)` and
  `adjoint(block)` return blocks. Neither knows a model or a product: only
  the IR's operations, with the tape's local derivatives and its choices at
  a kink. A derivative known to be zero when the block is built is not
  emitted. The adjoint recomputes the block's values, then walks it
  backwards; an `if` becomes an `if` on the same condition around the
  reverse of the side that ran, a fuzzy `if` two guarded regions (one per
  side) with the blend's weights, and the adjoints the two sides leave
  different are merged by phis.
- `scripting/ir_cuda.cpp`, `src/gpu/script_jit_kernel.cu`. The generator
  writes whole paths (`cuda_path_source`: price, tangent or adjoint), and
  the kernel file is compiled three times (one fatbin per kind). What stays
  hand-written is what is the same for every script: the loop over the
  steps, the draws, the antithetic pair, the logical blocks, and for the
  adjoint the checkpoints. The state's arrays are declared in the generated
  source, sized for the script.
- The adjoint's memory, as §5.2 planned: per path, the model's state before
  each step and the script's variables and payoff before each date (rolled
  back in place, last in first out); no record per operation, no branch
  bits (the recomputed values give the conditions), draws regenerated. The
  scalar parameters' adjoints stay in registers for the path; only the
  grid's go to the thread's row in global memory.

**Departures from the design.**

- No `loop` region in the IR: the loop over steps is the kernel's (and the
  host runner's), forwards and backwards.
- One state array rather than separate model state and variables: a spot
  read by the script *is* the model's slot, so no copy at a date.
- L5's "jump models" and "several assets beyond two": the second came free
  (the Black-Scholes step is written for n assets; the tangent has no limit
  of 8 directions); jumps are not done (the device has no jump model).
- "The hand-written instruction adjoints deleted" (L4): **not deleted.**
  `bytecode_adjoint.hpp`, `script_adjoint.hpp` and the dual path stay as the
  oracle the generated kernels are tested against (`QM_SCRIPT_JIT=0` runs
  them), and as the fallback when compilation is off. Deleting them is a
  decision for the maintainer once the generated kernels have been in
  production.
- L3's tolerance: the tangent equals the duals to 1e-12 relative, not
  1e-14 (the formulas are equivalent, not identical: one case of the
  library, a corridor variance swap under Heston, differs by 1.3e-13). The
  prices are the same bits.

**Acceptance.** On the host, in the CI (`tests/testScriptIrPath.cpp`,
`tests/testScriptIrAd.cpp`; every library script, crisp and fuzzy):

- a path run from the blocks is `mc::script_path`'s bit for bit -- price
  variant under Black-Scholes, local vol, Heston and SLV, with numbers as
  constants and as terms; risk variant against the dual path's value;
- tangent = dual path: same value bits, derivatives to 1e-12;
- adjoint = tangent to 1e-11 (two transformations sharing only the table of
  local derivatives), under Black-Scholes, Heston, local vol and SLV;
- adjoint = the CPU tape (`simulate_aad`, 256 paths), same four models;
- under local vol, adjoint = the adjoint written by hand, path by path,
  every grid point, to 1e-11, and the same price to the bit.

On the device (`tests/gpu/`):

- prices: compiled = interpreted, same bits, every model, Philox, Sobol and
  stratified, with spot control variates too (`SpotControlsSameBits`: #239's
  "compiled control variates");
- `TangentKernelIsTheDuals` (same price bits, risks to 1e-12),
  `AdjointKernelIsTheHandWrittenAdjoint` (same price bits, 1e-11);
- the earlier tests against the tape now run on the generated kernels;
- L5: `SlvRisksMatchTheTape` (8 parameters and the leverage grid) and
  `ThreeAssetRisksMatchTheTape` (10 directions) -- two cases that had no GPU
  risks before.

**Measured** (one V100, `qm_gpu_risk_bench <paths> gpu`, median of three
calls after the first, ms; before = `QM_SCRIPT_JIT=0`, the duals on the
interpreter and the hand-written adjoint):

| Script, model (risks) | 100k before | 100k now | 1M before | 1M now |
|---|---|---|---|---|
| phoenix-autocall, Black-Scholes (4, tangent) | 5.4 | 1.3 | 35.9 | 2.7 |
| phoenix-autocall, Heston (8, tangent) | 24–130 | 13.8 | 183 | 122 |
| up-and-out-call, Heston (8, tangent) | 35–41 | 11.1 | 271 | 96 |
| european-call, local vol (363, adjoint) | 61.5 | 75.5 | 460 | 448 |
| up-and-out-call, local vol (363, adjoint) | 128 | 98 | 753 | 744 |
| phoenix-autocall, local vol (363, adjoint) | 103 | 127 | 766 | 986 |
| variance-swap, local vol (363, adjoint) | 165 | 109 | 692 | 717 |

- **Tangent: the gain is there** -- 13 times under Black-Scholes at a
  million paths, 1.5 to 2.8 times under Heston.
- **Adjoint under local vol: on par, not faster.** L4's criterion ("local
  vol faster than today's hand-written per-path adjoint") is **not met**: two
  cases a little faster, one equal, one 29 % slower (the autocall, whose
  eight dates checkpoint every variable). Both adjoints share what #130
  measured as the bottleneck -- four read-modify-writes of the thread's
  gradient row in global memory per step -- and the generated one has not
  moved it yet. Next levers, not tried: checkpoint only the variables a
  date overwrites and a later date reads; keep the gradient of the current
  time slice (the two grid columns a step can touch) out of global memory.
- Prices with the model's step generated (`qm_script_jit_bench`, against
  §14.1's column): within 2 % either way, except asian_lv under Philox,
  20.1 → 21.7 ms. Same bits.
- The first call of a new script: 0.5 to 1.2 s to compile a price kernel
  (more code than the events alone), then the caches of §14.2.

**Not done in these lots:** the API's choice between tangent and adjoint is
by model (grid models take the adjoint) rather than by cost (**measured
2026-11-16: the model is the cost** -- forcing the generated adjoint on the
tangent's models, one V100, ms at 200k / 1M paths: phoenix-autocall
Black-Scholes 1.4 / 2.6 tangent against 1.7 / 3.2 adjoint; phoenix-autocall
Heston 25.7 / 122 against 65.2 / 191; up-and-out-call Heston 20.7 / 97
against 53.7 / 202 -- so the choice stays); multilevel
risks (`simulate_script_aad_mlqmc_gpu`) reach the generated adjoint through
the same entry point but were not re-measured. **Re-measured 2026-11-16**
(SPY snapshot of the day, local vol, 5003 risks, one V100, WP 26 §10.2's
three contracts; multilevel at its default target against the plain adjoint
at 65 536 points): call 100 % 55.174 ± 0.071 (bias ~0.078), delta −0.1362 ±
0.0097, 1.11 s, against 55.211 ± 0.040, −0.1390 ± 0.0025, 0.23 s; call 120 %
8.042 ± 0.011 (bias ~0.009), delta −0.0277 ± 0.0018, 1.63 s, against 7.999 ±
0.026, −0.0336 ± 0.0016, 0.19 s; Asian 34.730 ± 0.040 (bias ~0.021), delta
−0.1101 ± 0.0043, 0.39 s, against 34.758 ± 0.028, −0.1132 ± 0.0017, 0.19 s.
The deltas agree within their errors (the 120 % call's at 2.4 of them, the
size of what the fine limit removes); the times are not §10.2's to compare
with, the snapshot and so the number of levels differ.

### 14.4 L7 measured: the IR's adjoint on the CPU is correct, and slower than the tape (2026-11-14)

`simulate_script_aad_ir` (`engines/mc/script_engine.hpp`) runs the adjoint
blocks of §14.3 on the CPU with the IR's reference evaluator
(`ir::run_block`, one instruction at a time, one path at a time), with the
tape's paths, labels and batches of 64. `qm_script_ir_adjoint_bench`, 20 000
paths, one thread:

| Script, model (risks) | Tape ms | IR ms | Tape / IR | Largest gap |
|---|---|---|---|---|
| european-call, Black-Scholes (4) | 11 | 23 | 0.5 | 2e-16 |
| asian-call, Black-Scholes (4) | 61 | 113 | 0.5 | 2e-16 |
| phoenix-autocall, Black-Scholes (4) | 26 | 79 | 0.3 | 1e-16 |
| up-and-out-call, Heston (11) | 4 089 | 5 869 | 0.7 | 8e-16 |
| variance-swap, Heston (11) | 4 883 | 6 380 | 0.8 | 1e-16 |
| european-call, local vol (363) | 2 467 | 2 972 | 0.8 | 1e-16 |
| up-and-out-call, local vol (363) | 3 747 | 4 258 | 0.9 | 8e-18 |
| phoenix-autocall, local vol (363) | 3 812 | 5 066 | 0.8 | 9e-18 |

**Same gradients as the tape (to 1e-16), not faster: the lot's criterion is
not met, and no route uses it.** The CPU's risks stay on the tape.

Why, and what would change it: the reference evaluator dispatches on every
instruction for one path and clears its values at each block; the tape pays
a node per operation but its sweep is a tight loop. The lot's design was
"through the batched interpreter", which this is not. In SSA the batched
form is simple -- both sides of an `if` can be computed for every lane and
the phis select, so a block is a straight line of loops over 8 lanes with no
control flow (only `grid_accumulate` needs a mask) -- and P1a measured 5 to
13 times from that on prices. Not built: with risks on the GPU (§14.3) the
CPU's are the fallback, so second order (L6) comes first.

### 14.5 L6, first part: second order by tangent over adjoint, on the host (2026-11-14)

Built: `tangent(adjoint(block), directions)` needed nothing new -- the
tangent transformation already reads and writes any tag, so the adjoint's
state `ā` gets a tangent `ā̇` and the parameters' adjoints a tangent row.
`ir::run_path_second_order` runs a path forward through the tangent blocks
(state and tangents checkpointed), then backward through the tangent of the
adjoint blocks: the payoff, its gradient, and one row of its Hessian per
direction, in one pass.

Checked (`tests/testScriptIrAd.cpp`, `ScriptIrSecondOrder`), Black-Scholes
and Heston, on payoffs that are smooth along a path:

- each Hessian row equals the central difference of the adjoint's gradient,
  path by path (2e-6 relative under Black-Scholes; under Heston the
  difference converges to the exact row as the step shrinks, 3e-8 at 1e-7);
- symmetry, `∂²/∂θᵢ∂θⱼ = ∂²/∂θⱼ∂θᵢ`, from two rows of the same pass, to
  1e-10;
- a closed form: the power contract `S_T² / 100` under Black-Scholes --
  gamma, vanna and volga within their Monte-Carlo error.

**Not built, and what remains of L6:**

- the regularity rungs of §8. A hard call's pathwise gamma is exactly 0
  (`ACallsKinkIsInvisibleWithoutSmoothing` pins it), and the linear fuzzy
  ramp's is not the true gamma; the C¹ ramp (rung 2) is the next piece, then
  the conditional expectation on the last step (rung 1), Vibrato, and the
  bump on the adjoint;
- the second order through a grid (`grid_accumulate`'s tangent): local vol
  and SLV refuse it, with a message;
- the GPU kernel for it (the generator refuses second-order tags), the API
  fields and the front end's second-order section.

So second order is a tested mechanism in the core, not yet a number a user
can ask for.

### 14.6 L4's speed criterion met: one grid lookup per backward step (2026-11-14)

§14.3 left the generated local-vol adjoint on par with the hand-written
one. The cause was not the gradient row: a generated backward step asked
the grid three times for the same cell (the vol to recompute the step, its
slope, the corners' shares), each a bracket search in strikes and in times,
where the hand-written adjoint searched once. The backward sweep now looks
the cell up once, with the vol, and the two other operations reuse it
(`QmFrame::cell`, `script_jit_kernel.cu`); the forward sweep, hence the
price's bits, is untouched. One V100, 1M paths, 363 risks, ms:

| Script | Hand-written | Generated, §14.3 | Generated, now |
|---|---|---|---|
| european-call | 460 | 448 | 428 |
| up-and-out-call | 753 | 744 | 577 |
| phoenix-autocall | 766 | 986 | 732 |
| variance-swap | 692 | 717 | 638 |

Faster than the hand-written adjoint in the four cases, by 4 to 23 %. The
tests of §14.3 pass unchanged (the same price to the bit, the gradient to
1e-11). SLV's leverage does not use the cache yet (two lookups a step). **Done
2026-11-16**: the leverage's backward step looks its cell up once too
(`grid::LeverageCell` in the same slot as the vol's cell, the leverage the
cell's own `leverage_staircase` expression); `qm_gpu_risk_bench`'s new SLV
rows, 1M paths, 368 risks: european-call 271 → 221 ms, up-and-out-call 450 →
364 ms, the tape matched to 5e-10 as before.
The gradient row in global memory remains the lever for more.

### 14.7 L6, rung 2: the C¹ ramp (2026-11-15)

Rung 2 of §8 before rung 1, because it is the one the L6 acceptance names
("the fuzzy call's factor 2 gone with the C¹ ramp") and it needs no model
formula. `ScriptSettings::smooth_ramp` replaces the fuzzy comparisons' clamped
linear ramp u by u²(3 − 2u) (smoothstep), whose slope is 0 where it meets 0
and 1. Written once per route, the same operations in the same order: the
tree's `FuzzyEvaluator`, the bytecode (`FCmp*` with `b = 1`: CPU, batched and
GPU interpreters), the bytecode adjoint (slope × 6u(1 − u)) and the IR's
lowering (two `mul`s and a `sub` after `Up` / `Tent`, so the tangent, adjoint
and CUDA backends get it with no new operation). The kernel cache keys on the
generated source, so the two ramps never share a kernel. Off by default: it is
another smoothing, hence another price bias of the same order, and nothing
in the API asks for it yet.

Checked:

- every library script prices to the same bits from the tree and from the
  bytecode with the C¹ ramp, and from the IR (CPU and lowering modes), and the
  price moves against the linear ramp's (`SmoothRampPricesAreBitIdenticalToTheTree`,
  `testScriptIr`);
- path by path, with no noise: inside the band the Hessian row of a fuzzy
  digital and of a fuzzy call equals the central difference of the gradient
  (`TheSmoothRampsHessianIsTheGradientsDerivativeInsideTheBand`);
- the acceptance, a fuzzy call `if spot() > 100 then pays spot() - 100`,
  ε = 2, Black-Scholes, 40 000 paths, average pathwise gamma by tangent over
  adjoint against the closed form 0.01547 (`TheSmoothRampRemovesTheFuzzyCallsFactorTwo`):

  | Ramp | Pathwise gamma | / Black-Scholes |
  |---|---|---|
  | linear | 0.03118 ± 0.00060 | 2.02 |
  | C¹ | 0.01621 ± 0.00063 | 1.05 (1.2 standard errors) |

- the CPU tape's adjoint over tangent gives Black-Scholes's gamma too with
  the C¹ ramp (`WithTheSmoothRampTheTapesPathwiseGammaIsBlackScholesGamma`,
  100 000 paths); `etc/bytecode-aad-gpu-ordre-2.md` §III.3 is updated.

The unattended run's first test of this rung compared the average pathwise
gamma of a digital with a difference of deltas at ε = 0.05 (absolute, so a
band of ±0.05 on a spot of 100): a few dozen paths in the band, a
Monte-Carlo error of 8.6 on a gamma of 2.6, so it could not decide. It is
replaced by the two tests above.

Left in L6: rung 1 (the conditional expectation on the last step), Vibrato,
the bump on the adjoint as the fallback, second order through a grid (local
vol, SLV), the GPU second-order kernel, the API fields and the front end.

### 14.8 L6, rung 1: the last-step expectations, first part (2026-11-15)

Decided by the maintainer (2026-11-15): rung 1 is **script primitives**, not
the engine recognising payoffs by their shape nor a generic quadrature.
`lastStepCall(K)`, `lastStepPut(K)` and `lastStepDigital(K)` (optionally
`(K, i)` for asset i) return the expectation of max(S − K, 0),
max(K − S, 0) and 1{S > K} at the current event over the model's last step
into it, given the path before that step. Under a log-Euler step the end of
the step is lognormal, with forward F = S exp(m + v/2) and log-variance v, so
the expectation is Black's formula (`models/equity/last_step.hpp`). It is the
scheme's own law: the price has no bias against the payoff it replaces (the
tower property), and the result is smooth to every order along a path.

Built on the survivals' route (WP 26 P2) rather than beside it: a survival
and a last-step expectation are both "a number the model computes over its
steps for this event", so `BarrierMonitor` and `NodeSurvival` gained a
`StepQuantity` kind and everything that carries survivals carries these
(the slot resolver, `Sample::survivals`, the tree evaluator, the bytecode's
`Surv` and the batched interpreter, the tape). The models compute them:
Black-Scholes on its exact step between dates, local vol on the last fine
step (refused with the Milstein step, whose step is not lognormal). The
other models refuse them as they refuse survivals, the GPU and the IR's
paths leave them to the CPU with the reason, and the assistant's prompt
describes them (used only when exact second-order greeks are asked for).

Checked (`tests/testLastStep.cpp`):

- one event under Black-Scholes: the last step is the whole path, the script
  is the closed form on every path (error < 1e-10);
- with a mid-life event (Black-Scholes, T = 1, 100 000 Sobol points): call
  10.7609 ± 0.0007 against 10.7624, put 8.8027 ± 0.0003 against 8.8020,
  digital 0.467788 ± 0.000006 against 0.467807; at 2 million paths, no bias
  (−0.2 and −0.0 standard errors pseudo-random, 1.3 and 1.1 Sobol);
- the error on the same pseudo-random paths: 0.0354 against 0.0549 for the
  call, 0.00089 against 0.00153 for the digital (the last step carries half
  the variance here; on local vol's weekly last step there is little to
  remove);
- skewed local vol: the payoff's price (9.5301 ± 0.0006 against 9.5299 ±
  0.0006), and put-call parity against the scheme's forward;
- tree = bytecode = batched bytecode to the bit, mixed with a survival;
- **the acceptance** (§10 L6, "gamma, vanna, volga against closed forms"),
  adjoint over tangent on the tape, 20 000 paths: gamma 0.015547 ± 0.000045
  against 0.015470, vanna 0.0659 ± 0.0040 against 0.0696, volga −1.76 ± 0.41
  against −1.43; the payoff max(S − K, 0) on the same paths gives exactly 0.

Left for rung 1: bind the model-computed quantities into the IR's paths
(the survivals included, which the IR refuses today), so that the IR's
second order and the GPU compute them; Heston and SLV (their S step is
lognormal given the variance, so the same formula applies); and the
catalogue's vanillas and digitals switched to the primitives, which waits
for the GPU (today it would send them to the CPU).

### 14.9 L6, rung 1: the last-step expectations in the IR's paths and on the GPU (2026-11-15)

§14.8 left the expectations to the CPU models. They are now in the IR's
paths, hence in every kernel generated from them (price, tangent, adjoint)
and in the IR's second order on the host:

- **a step leaves its forward and variance.** Every model's step in the IR
  has the form S' = S exp(m + s z); when the script reads a last-step
  expectation (`Script::has_last_step`), the step also writes, per asset,
  F = S exp(m + s²/2) and v = s² to two state slots past the payoff
  (`PathLayout::last_step`, `last0()`). The primal's operations are not
  touched, and a script without the expectations gets neither the slots
  nor the operations: its prices keep their bits;
- **an event computes Black's formula from them.** Binding a block to a
  path replaces a `Surv` slot whose descriptor (`Block::quantities`, new,
  part of the block's identity so that two strikes are two blocks) is a
  last-step expectation by the formula, with sd = sqrt(max(v, 1e-200)): an
  event with no step before it gets the payoff of F as a limit, with no
  branch and no infinity for the derivatives to multiply by zero. A bridge
  survival is still refused there;
- **a new operation, `Ncdf`**, 0.5 erfc(−x/√2), the host's formula in the
  CUDA source too (not CUDA's `normcdf`). Its derivative is written with
  operations the transformations already know (exp of −x²/2 times
  1/√(2π)), so tangent over adjoint differentiates it again with nothing
  more;
- **the GPU takes them in its compiled kernels only.** `Program::has_bridge`
  (new) keeps bridge survivals on the CPU; a last-step expectation alone
  passes the gate unless compilation is off (`QM_SCRIPT_JIT=0`), and the
  interpreted kernels and hand-written adjoint and duals, which cannot read
  them, throw rather than read a slot nobody filled;
- **Heston and SLV on the CPU too**, so that the CPU and the IR cover the
  same models: their step is lognormal given the variance (forward
  S e^{(r−q)dt}, log-variance v⁺dt, times L² for SLV). Bates with jumps
  refuses (a mixture, not a lognormal).

Two bugs found on the way. `LocalVolSimModel`'s copy constructor left the
flag of §14.8 out, so a clone (one per thread, one per multilevel level)
stopped computing the expectations (fixed on #258 with a test that fails
without the fix). And the GPU adjoint's checkpoints were sized as
`n_vars + 1` slots per date where the kernel saves every slot past the
model's: with the two new slots per asset the threads wrote into each
other's trails and the local-vol and SLV gradients were garbage while the
prices were right; the size is now `n_state − n_model`.

Checked: the IR's engine on the CPU against the tape (price 1e-12, risks
1e-10) under Black-Scholes, local vol, Heston and SLV, on three scripts
(call; put, digital and a path variable; two strikes on the same slot of two
events); the Hessian against central differences of the gradient path by
path (Black-Scholes, Heston); gamma, vanna and volga from the IR's second
order against Black-Scholes's closed forms (`testScriptIrLastStep`). On the
V100: the GPU's prices equal the CPU's on the same draws (1e-9) under the
four models, the GPU's risks the tape's (tangent kernel under Black-Scholes
and Heston, adjoint under local vol and SLV, 1e-8), and with compilation
off the risks stay on the CPU and say why.

Left for rung 1: the bridge survivals in the paths (a product over the
steps, with its own adjoint), and the catalogue's vanillas and digitals
switched to the primitives, which would move displayed greeks (a decision
for the maintainer). Left for L6: the GPU second-order kernel, the API and
the front end.

**The catalogue's vanilla on lastStep\* (2026-11-16).**

Decided by the maintainer: `script_builders::european` -- the local-vol
vanilla of the API's `/local-vol/price` (`price_local_vol_mc`) -- now pays
`lastStepCall(K)` / `lastStepPut(K)`, the last step's expectation of the
payoff. Same price in law, less variance. Measured on the route's defaults
(50 000 paths, 252 steps a year, K = 95, one year, a skewed surface): call
12.4694 ± 0.0016 against ± 0.0017, delta's error 0.0001 → below 0.00005,
gamma 0.01777 ± 0.00003 against 0.01779 ± 0.00006; the put alike. The other
builders keep their payoffs: the Black-Scholes vanilla stays on its
reference engine, the digital is analytic, and in a barrier the survival and
the last step's expectation share that step (their product's expectation is
not the product of theirs).

### 14.10 L6: second order a user can ask for -- the bump on the adjoint (2026-11-15)

**Why not tangent over adjoint everywhere.** Exactness along a path needs the
payoff *and the model* to be C¹ in the parameters. The local-vol grid is
linear by pieces in the spot (bilinear lookup), so its slope jumps at every
strike node: a pathwise second derivative misses those kinks exactly as it
misses the corners of the linear fuzzy ramp (§14.7), and the gamma it gives
under local vol is biased. The test grids are linear in the strike and hide
it; a Dupire grid from SPY has a kink at every node. Second order through the
grid by transformation would compute a wrong number exactly. So, following
§8's ladder, the rung that applies to every model and payoff ships first:
**rung 4, the bump on the adjoint**. Tangent over adjoint on the GPU stays the
exact route for C¹ scripts under Black-Scholes and Heston, to add next.

**What it computes.** `simulate_script_second_order_gpu` runs the GPU's
first-order risks (tangent or adjoint kernel) at the spot bumped by ±1 % and,
when the model has one vol, at the vol bumped by ±25 bp (Black-Scholes's
`vol`; a parallel shift of every `lvol` node), each pair on the **same Sobol
RQMC tables**: replicate r of the run up and replicate r of the run down share
their points, so each replicate gives one central difference and the 16
replicates' spread is the error (`AADSimulResults::replicate_risks`, new). It
returns the spot's whole Hessian row (gamma, then d²/dS dθ for every risk),
gamma, vanna (d delta / d vol, or against the parallel shift) and volga (d
vega / d vol), each with its error, and the method in words. Four first-order
runs; Heston and SLV have no single vol and get gamma and the row only.

**API and front end.** `second_order=True` (with `greeks_method="aad"`) on the
scripting routes; `Greeks` gains `vanna`, `volga` and their errors, and
`PricingResponse` a `second_order_method`. Without a GPU the first-order
answer stands and the diagnostics say why. The scripting page has a "+ second
order (gamma, vanna, volga · GPU)" box under the greeks one, off by default,
and shows a "Second-order greeks" table with each value's error, its unit,
the method and the bump bias the error leaves out.

**Measured** (V100, Black-Scholes S = K = 100, r = 3 %, q = 1 %, vol = 25 %,
T = 1; closed forms gamma 0.015470, vanna 0.0696, volga −1.427):

| Script, points | Gamma | Vanna | Volga |
|---|---|---|---|
| hard call, 2^16 | 0.015475 ± 0.000015 | 0.0701 ± 0.0002 | −1.232 ± 0.045 |
| lastStepCall, 2^16 | 0.015468 ± 0.000000 | 0.0699 ± 0.0001 | −1.405 ± 0.021 |
| hard call, 2^20 | 0.015468 | | −1.4305 ± 0.0062 |

Two limits, measured. With a hard payoff the vega differences have heavy
tails (a path crossing the strike between the two vols), and 16 replicates of
a few thousand points can underestimate their error: at 2^16 points the volga
sat 4.3 errors off, then converged (2^18: −1.373 ± 0.034, 2^20: −1.4305 ±
0.0062, across bumps and seeds) -- noise, not bias; `lastStepCall` removes it.
And the bump's own bias, O(h²), shows once the error is tiny: gamma 0.015462
± 0.000002 at 2^18 against 0.015470, 0.05 %. The page says that the error
leaves the bump bias out.

Checked: GPU tests against the closed forms (hard call, lastStepCall, flat
local vol = Black-Scholes; Heston gives gamma only); API test (the closed
forms through the route when a GPU is there, the first-order answer and the
reason on the CPU); front-end test (the box sends `second_order`, the table
shows the three with their errors and the method).

**A payoff that jumps is refused.** The bump differentiates the pathwise
delta, and a payoff that jumps (a crisp comparison of the spot: a hard
digital, a barrier on dates, an autocall trigger) has a pathwise delta of 0
on every path. Its bump would read 0 ± 0 -- a wrong number shown as an exact
one. `ScriptAnalysis::spot_comparison` (new; unlike `spot_threshold_test`,
not set by survivals or `lastStepDigital`, whose values are smooth) makes the
engine refuse the second order of a hard script that compares the spot, and
say what to do: tick fuzzy, or write the digital with `lastStepDigital`.
Checked in CI (the refusal comes before any GPU work) and through the API.

**The exact route, reconsidered.** Tangent over adjoint on the GPU would
remove the bump's 0.05 % bias on smooth scripts under Black-Scholes and
Heston, but there the paired bump already has an error near zero
(lastStepCall's gamma ± 0.000000 at 2^16), and it does not apply to the
payoffs that jump either. A full second-order kernel (forward tangents,
checkpoints with their tangents, the tangent of the adjoint backward) for
that gain is set aside, not built: the host's `run_path_second_order` stays
the exact oracle in the tests.

Left for L6: rung 3 (Vibrato), the one that gives a payoff that jumps its
greeks without smoothing it;
and a C¹ interpolation of the local-vol grid, which would make the exact
route possible under local vol, changes the model (a maintainer decision;
kept bilinear on 2026-11-15).

### 14.11 L6, rung 3: Vibrato for a payoff that jumps at its final date (2026-11-15)

§14.10 refused the second order of a hard payoff that compares the spot: its
pathwise delta is 0 on every path. Vibrato (Giles 2009) gives it one without
smoothing it: pathwise up to the last step into the final date, a likelihood
ratio over that step. The step is lognormal given the path before it, X =
log S' = m + s Z, with m = log F − v/2 and s = √v from the forward F and
variance v the IR's step already leaves (§14.9; a program built with
`last_step` keeps them even when the script reads no `lastStep*`). The final
date's payoff B(y, X) is evaluated at Z, −Z (Z the path's own draw) and 0:

    dV/dθ = E[ dB/dθ at fixed X ] + E[ B Z / s ] dm/dθ + E[ B (Z² − 1) / s ] ds/dθ

(antithetic, B(0) subtracted from the second weight), the first term by the
tangent with the spot's tangent held at 0. `ir::run_path_vibrato` on the host,
`qm_drive_vibrato` in the tangent kernel (its blocks, `PathKernel::Vibrato`,
link with the tangent's fatbin and share its per-path output and reduction,
so no new kernel entry and no new fatbin). The second order is §14.10's paired
central differences of those first-order risks (`simulate_script_second_order_gpu`
with `vibrato`, Sobol replicates; on the CPU, Philox paths). A dispatcher
(`simulate_script_second_order`) picks Vibrato for a hard payoff that compares
the spot, the bump on the adjoint otherwise; the scripting API and page go
through it.

**What it covers, and why not more.** One underlying under Black-Scholes or
local vol, a jump at the final date. Refused with the reason:

- a jump at an earlier date (a barrier observed on dates): the pathwise part
  would miss it (a Vibrato at every date is not built);
- Heston and SLV: the weight is Z / s with s = √(v dt), and the variance comes
  near 0; with Feller's condition failing (our parameters: 2κθ = 0.15 < ξ² =
  0.36) the density of v near 0 goes like v^−0.58 and E[1/s] diverges -- the
  estimator has no finite variance. Measured before the refusal: a digital's
  delta 13 % off the price's central difference at 9 "standard errors", which
  mean nothing there;
- local vol gets gamma only: Vibrato differentiates the scalar risks, not the
  grid's points.

**Measured.** Black-Scholes hard digital (S = K = 100, vol 25 %, T = 1): delta
and vega equal the closed forms within their errors, on one and two steps;
gamma, vanna and volga within errors plus 1-2 % of bump bias, through the
dispatcher. Flat local vol is Black-Scholes; under a skewed one the delta
equals the central difference of the price on the same paths. On the V100 the
kernel's risks are the host's mean on the same Philox paths to 1e-8. Time of
the second order of a one-year digital under local vol, 252 steps a year,
200 000 points: 33 ms on the GPU with the kernel cached (0.9 s with its
compilation), against an estimated 45 s on one CPU thread -- the reason the
GPU kernel was built rather than shipping the host's alone.

L6 is done to the extent decided: rungs 1, 2, 4 and 3; second order in the
API and on the page. Not built, by decision: the exact route on the GPU
(§14.10), a C¹ local-vol grid (a model change), a Vibrato at every date.

### 14.12 Rung 1's last piece: the bridge survivals in the IR's paths (2026-11-16)

§14.9 left `survivalAbove()` / `survivalBelow()` out of the IR's paths, so a
barrier written with them ran on the CPU only (prices and risks), the one
script primitive the GPU did not take. Now:

- **Layout.** `PathLayout::n_surv` running products (the most survival slots
  a date reads), after the last step's forward and variance; the step row
  gains a level and an "above" flag per slot, those of the date the step
  leads to (`path_data`, a level of 1 where the date has fewer slots).
- **Step.** After the spot's own step, each product is multiplied by the
  bridge factor from the spot before to the spot after, with the step's
  log-variance: `mc::bridge_survival` operation for operation (`Select` for
  its two edge cases), so the price keeps the CPU model's bits. Under
  Black-Scholes the step is the whole interval (exact); under local vol a
  product over the steps, as `LocalVolSimModel` computes it.
- **Date.** A survival slot reads its product (0 if the date's own spot is on
  the wrong side: the CPU's answer for a date with no step before it, and the
  same bits after a step, which already required it); the date then sets the
  products back to 1.
- **Adjoint on the GPU.** A step now reads state it overwrites besides the
  model's: `qm_drive` checkpoints the survival products with the model's
  state before each step (`qm_surv0`, `qm_n_surv`), and the trail grows by
  `n_surv` per drawing step. Without it the local-vol risks were 5 % off the
  tape while the price was right -- the test that caught it is
  `GpuRisksTest.BridgeSurvivalRisksMatchTheTape`.
- **Scope.** One underlying, Black-Scholes or local vol: the CPU models'
  own scope (Heston, SLV and the multi-asset models refuse bridge survivals).
  Vibrato still refuses them: it re-evaluates the final date at X, Z and -Z,
  and the last step's bridge factor would not move with it.

Checked: the IR's engine on the CPU against the tape (price 1e-12, risks
1e-10; one survival, two on a date, two dates, with `lastStepCall`); the
compiled GPU price against the CPU on the same draws (1e-9) and the GPU
risks against the tape (1e-8), Black-Scholes (tangent) and local vol
(adjoint).

**Measured** (a one-year call knocked out above 130, local vol, 252 steps a
year, 200 000 Sobol points; CPU two threads, one V100 with the kernel
cached): price 3.6 s → 0.016 s (1.9 s the first call, compilation); price
and AAD risks 14.3 s → 0.05 s (1.1 s cold). Same price to 1e-15.

### 14.13 The hand-written GPU derivatives deleted (2026-11-16)

Decided by the maintainer once §14.3 and §14.6 had the generated tangent and
adjoint beat them: the interpreter's dual numbers on the GPU (`run_duals`,
`script_dual_inputs`), the local-vol per-path adjoint written by hand
(`script_lv_adjoint_path`, `local_vol_step_adjoint`, `bytecode_adjoint.hpp`'s
reverse sweep) and their tests against the generated kernels are gone. With
compilation off the GPU's risks fall back to the CPU tape and say why
(`GpuRisksTest.WithoutCompilationTheRisksStayOnTheCpu`); the tangent is still
checked against the adjoint and both against the tape. `qm_gpu_table`'s
superbucket CPU column now times the tape. The bytecode interpreter's
recording hooks (`Rec`, `NoRecord`), compiled out when nothing recorded and
left without a consumer, were removed on 2026-11-24 (#239): no change to the
generated code, so every price keeps its bits.

### 14.15 The local-vol grid made C¹ in the strike (2026-11-16)

Decided by the maintainer (§14.10 had kept it bilinear): the local vol is now
a cubic Hermite in the strike through the grid's nodes, with finite-difference
slopes (the weighted three-point one inside, exact for a quadratic; one-sided
at the two ends), still linear in time and flat outside the grid
(`mc::GridView::strike_hermite`). Its slope in the spot no longer jumps at the
strikes, which is what the exact route to second order needs; and it is a
linear function of the nodes, so a vega is still a share per node -- eight of
them (four strikes by two times) instead of four. A two-node grid, or one
linear in the strike, gives the linear interpolation exactly, which is why
most tests did not move.

One implementation everywhere the grid is read: the CPU models (and their
tape), `GridLocalVol` (the PDE and the calibrations), the IR's GridVol,
GridSlope and GridAccum (`ir_grid.hpp`'s GridCell, four strikes), hence the
generated GPU kernels; the SLV leverage keeps its own convention (linear in
the strike, a staircase in time, as calibrated).

Prices move within the grid's bias. On the day's SPY surface (local vol,
262 144 points, the same draws): call 100 % 55.166 → 55.142, call 120 %
8.041 → 8.032, put 80 % 9.172 → 9.164, Asian 34.733 → 34.717, up-and-out
37.577 → 37.568 -- 0.05 to 0.1 %. The coarse, steep test grid of
`Mlmc.TheScriptEngineRunsItWhenAsked` (five strikes from 0.80 to 0.22 vol)
moves its reference 14.20 → 14.02, the multilevel QMC and MC runs agreeing.

Second order through the grid by transformation: §14.16.

### 14.16 Exact second order through the C¹ grid, on the host (2026-11-17)

With the grid C¹ in the strike, tangent over adjoint goes through it (#283).
Two rules were missing in `tangent()`, both met only in an adjoint block:

- **`GridSlope`'s tangent is the curvature**: a new value `GridCurv`,
  `∂²σ/∂S²`, from the second derivatives of the Hermite weights
  (`GridView::strike_hermite_curvature`; `strike_hermite` itself is
  unchanged, its node-slope coefficients moved to `node_slope` so both use
  the same ones).
- **`GridAccum`'s tangent**: the statement adds `ā w_n(S)` to node n's
  adjoint, so in direction d it adds `ā̇ w_n + ā w_n′(S) Ṡ` to the node's
  entry of that direction's Hessian row -- two statements, `GridAccumDir`
  (the weights) and `GridSlopeAccumDir` (their slopes in the spot), the
  direction in the instruction's immediate.

So a path gives, in one pass, the scalar parameters' Hessian (gamma, the
rate's and the dividend's rows) and, for each scalar direction, the cross
derivative with **every grid node** (the spot's row is a vanna per node).
Directions stay the scalar parameters; a node as a direction is not built
(the nodes' own block, volga per pair of nodes, would be nodes² entries).

What stays a kink: the slope still jumps at the two end strikes (the
surface is flat outside the band) and where the 1e-6 floor starts to bind;
a path crossing them is missed, as rare as leaving the band. The SLV
leverage is linear by pieces in the strike (its calibration's convention):
second order through it is refused, with that reason.

Checked (`ScriptIrSecondOrder.LocalVolHessianThroughTheGridIsTheGradientsDerivative`),
on a smile curved in the strike (the fixture's own is linear, where the
curvature is 0), path by path:

- every scalar direction's row, the nodes included, is the central
  difference of the adjoint's gradient (2e-5 of the largest entry);
- symmetry on the scalars, to 1e-10;
- a node's entries are also the difference of the scalars' gradient when
  the node itself is bumped (the mixed derivative taken the other way);
- gamma is the second difference of the path's payoff in the spot -- no
  derivative code at all (1e-4);
- removing any one of the three terms (the curvature, the weights' slopes,
  the adjoint's tangent) fails the test (tried);
- the last-step expectations under local vol (`ScriptIrLastStep`), the same
  way.

And against the route the API uses, with nothing in common but the model
(`GpuRisksTest.SecondOrderBumpUnderACurvedLocalVolIsTheExactRoute`,
`lastStepCall`, the curved smile): gamma 0.018578 ± 0.000077 exact (100 000
host paths) against 0.018590 ± 0.000012 by the bump on the GPU's adjoint
(2^18 points); vanna against a parallel shift 0.0688 ± 0.0049 against
0.0706 ± 0.0020.

**What a user gets is unchanged.** The API's second order under local vol
stays the bump on the GPU's adjoint: there is no second-order kernel on the
device (§14.10 set it aside; the CUDA backend refuses the three new
operations), and the host route is one thread of an evaluator. The exact
route is the oracle the bump is now checked against under local vol, as it
was under Black-Scholes and Heston. A device kernel would be the next step
if the bump's O(h²) bias (0.05 % measured in §14.10) ever matters.

### 14.17 A strike the script computes (issue #363, 2026-11-24)

Rung 1 took the strike of `lastStepCall(K)` / `lastStepPut(K)` / `lastStepDigital(K)` as a literal, like a barrier level: the model computed the expectation during the simulation. The library's digitals are struck relative to a fixing (`strike * s0`, s0 the spot on the first date, a week ahead on the scripting page), so they could not use it. The maintainer chose to extend the language (2026-11-24).

**The language.** The strike is now any expression known at the date: `pays payout * lastStepDigital(strike * s0)`. A number keeps rung 1's route, every literal script keeps its bits, and a barrier level stays a literal.

**How it runs.** For a computed strike, the model writes the last step's forward F and log-variance v instead of an expectation (`StepQuantity::LastStepForward`, `LastStepVariance`, filled by `mc::fill_last_step`, so every model that computes the expectations computes these). The payoff applies Black's formula with its K:
- on the tree evaluator, the fuzzy evaluator and the tape: `mc::last_step_black`;
- on the bytecode: a new operation, `Op::LastStep`, in the scalar and the batched interpreters;
- in the IR: lowered into `Log`, `Sqrt`, `Max`, `Ncdf`, … on two `Surv` slots that `bind_event` binds to the path's state. That is §14.9's expression with K an operand, so the CPU engine, the CUDA backend, the tangent and the adjoint need nothing new, and they differentiate through the strike.

`Dual<N>` gained `normal_cdf`. The model's choice no longer treats a last step as a barrier (`ScriptAnalysis::last_step`): Heston and SLV have computed the expectations since §14.9, and only a bridge survival still forces local vol.

**Models without a closed form over their last step** (rough Bergomi, Hull-White equity) no longer refuse a last step. They write the payoff of the simulated spot, an unbiased estimate of its expectation, so the script prices as the hard payoff it replaces, to the bit (`LastStep.RoughBergomiReadsThePayoffItself` then). They still refuse bridge survivals. *Since #949 rough Bergomi has the expectation, Black's over its Euler step (WP 41 §6 (h)): only the Hull-White models read the payoff.*

**The library.** `digital-call` pays `payout * lastStepDigital(strike * s0)` and `digital-put` pays `payout * (1 − lastStepDigital(strike * s0))`. Their `# eps: 3` / `# greeks: separate` are gone: there is no threshold left to smooth. Measured (local vol on a skewed 30 × 12 surface, one year, daily steps, 100,000 pseudo-random paths, six seeds, AAD greeks):

| Estimator | Price, sd over seeds | Delta, mean ± sd |
|---|---|---|
| hard threshold | 0.131 | 0 (the pathwise derivative of a threshold) |
| hard threshold, fuzzy ε = 3 (the library before) | 0.116 | 1.8537 ± 0.0136, biased by O(ε²) |
| `lastStepDigital` | 0.135 | 1.8564 ± 0.0203, unbiased |

With daily steps, the last step smooths over about 1.3 of spot against the fuzzy's 3. So in plain Monte Carlo the delta is unbiased but 1.5 times noisier, and the price's error does not move. The gains are elsewhere:
- under Black-Scholes the one step is the whole path, so the price is the closed form with no error (`test_the_closed_form_is_the_scripts_flat_vol_price`, `LastStep.AForwardStartDigitalIsTheClosedFormWithNoError`);
- in multilevel, the corrections are 4.4 times less noisy once the coarse path is conditioned (WP 26 §26.1, #364).

Tests: parsing and writing back a computed strike; a computed constant equals the literal one; the forward-start digital's closed form; tree, bytecode and batch agree to the bit; the IR's CPU engine against the tape (BS, LV, Heston, SLV); the GPU kernels against the CPU (prices) and the tape (risks, tangent and adjoint).

### 14.18 Where lastStepDigital's greeks fail: Heston, SLV, rough Bergomi (issue #372, 2026-11-25)

**What production showed.** #365's digitals were checked on the live site (SPY, one year at the money, payout 100, 50,000 paths, AAD greeks, two seeds). The prices agree with the hard threshold within their error under every model, and the local-vol delta agrees with the fuzzy one, with a smaller error. The deltas under the other models do not:

| Model | `lastStepDigital` delta | Threshold, fuzzy ε = 3 |
|---|---|---|
| local vol (`auto`) | 0.257 ± 0.013, 0.230 ± 0.019 | 0.302 ± 0.029, 0.238 ± 0.030 |
| SLV | 0.137 ± 0.014, 0.142 ± 0.004 | 0.210 ± 0.008, 0.227 ± 0.009 |
| Heston | 0.389 ± 0.231, 0.180 ± 0.019 | 0.248 ± 0.006, 0.267 ± 0.006 |
| rough Bergomi | 0 ± 0 | 0.338 ± 0.008, 0.323 ± 0.008 |

**Why.**
- *Heston and SLV.* The probability over the last step is N(d₂) with d₂ ≈ log(F/K) / (σ√h), so its pathwise derivatives carry 1 / (σ√h), with σ = √v (times the leverage in SLV). SPY's fit breaks Feller (2κθ/ξ² = 0.18), so v spends time near zero and these derivatives have infinite variance. This is the same reason Vibrato refuses these models (§14.11). The sample means are then heavy-tailed: usually too low, sometimes far too high, and their error bars mean nothing. The rate risk is hit too (Heston: 218 ± 166).
- *Rough Bergomi.* There is no closed form over a step, so the slot holds the threshold itself (§14.17), and the delta reads zero. Before #365, the library's `# eps: 3` computed it in a smoothed run. *Since #949 the slot is Black's expectation and the delta is unbiased; the library keeps the smoothed run, which is less noisy.*

**What is done.**
- *A user script* (scripting page) on `lastStepDigital` under Heston or SLV below Feller gets no greeks: every risk is withheld, with the warning `last_step_digital_greeks_withheld` (`scripting::withhold_last_step_digital_greeks`, `ScriptAnalysis::last_step_digital`). The price is unaffected. Under rough Bergomi, the existing `greeks_hard_threshold` warning said the delta read zero (until #949, which gives it). That warning now reads `spot_comparison`, so it no longer flags `lastStepDigital` under the models that do compute it.
- *The library's digitals* carry `# eps: 3` and `# greeks: last-step`. Under Heston, SLV and rough Bergomi, the price comes from `lastStepDigital` and the greeks from a second run where each `lastStepDigital(K)` is written as `smooth(spot() − (K), 3)`: the fuzzy threshold the library used before #365 (`product_templates.smoothed_last_step`). Under the other models, nothing changes. *Since #975 the two Hull-White models, whose slot is the threshold itself, take the second run too.*

**What should replace it.** Numerical smoothing along the path's *global* Brownian direction (#374, lead 1; Bayer, Ben Hammouda & Tempone). The conditional variance there is the integrated variance over the whole horizon, which stays away from zero, so both the infinite variance and rough Bergomi's zero go away. Smoothing along the last step's increment, the direction #374 measures first, is `lastStepDigital` itself and fails the same way. Measured since (WP 26 "§ #374 lead 1"): along the spot's Brownian motion orthogonal to the variance's, ln S is affine in the smoothing coordinate, and under Heston below Feller the delta's variance falls 800 times (digital) and 90 times (up-and-out) against the conditioned writings, kurtosis 5 and 3 against thousands. The replacement is #747. Its first lot is in the library since 2026-12-21 (WP 26 § #747): CPU, Heston and Black-Scholes, opt-in. Since 2026-12-29 the site takes it instead of the smoothed run above for both digitals under Heston; under SLV and rough Bergomi they stay smoothed.

### 14.19 The generated adjoint's register pressure (issue #361, 2026-12-03)

The Pricing page's smoothed SLV greeks run on the market's forward curve
(WP 32), and there the generated adjoint took 223 registers a thread: each
date's discount factor, exp(theta dat + pillar shifts), is path-invariant
but was recomputed in each branch of each smoothed `if`, and its adjoint
walked back once per branch, keeping its values live through the whole
reverse sweep.

- **Lot 1, plain operators.** The CUDA backend writes `+ - *` instead of
  `__dadd_rn` / `__dmul_rn`, so that the device compiler may contract FMAs
  (the CPU/GPU tolerance, not the bits, since 2026-11-16).
- **Lot 2, path-invariant values out of the regions** (`hoist_invariants`,
  ir.hpp). Each bound event's computations on the market (they read `Data`,
  `Theta` or `CurveShift`) move ahead of its regions; the Builder's sharing
  merges the branches' copies. The adjoint needed no change for them: a
  value defined before a region already gets its adjoint through the
  region's phis, so the chain is walked back once. The adjoint also reads a
  pillar's slot and coefficient again where its `CurveAccum` uses them,
  rather than keeping the copies loaded at the top of the block live in 16
  registers (the device compiler cannot reload them itself: the data and the
  adjoints it writes are two pointers it cannot prove apart). Plain reads
  are not moved. Prices keep their bits; the adjoint adds the branches'
  adjoints before the chain, which moves the risks by rounding only.

Measured under ncu, one V100, the page's requests (Sobol, the forward curve):

| adjoint | before | after | without the curve |
|---|---|---|---|
| phoenix-autocall, SLV smoothed | 18.9 ms, 32.5 M local loads | **16.2 ms**, 12.6 M | 13.75 ms, 4.1 M |
| athena-autocall, SLV smoothed | 27.1 ms, 43.7 M | **24.6 ms**, 18.8 M | 20.3 ms, 6.2 M |

Both now fit 128 registers uncapped; no library script takes the capped
entry any more (`QM_SCRIPT_ADJOINT_CAPPED=1` forces it for its test). On
`qm_gpu_risk_bench` (Philox, flat rate) european-call under SLV went 17.9 ->
16.2 ms, the rest within noise, the gaps to the tape unchanged.

- **Lot 3, the pillars' adjoints apart.** What remained of the curve's cost
  was the risks per pillar: each step and each date adds coefficient times
  adjoint into `lth[pillar0 + slot]`, the slot being the row's data. Measured
  on phoenix: without those accumulations 13.67 ms; with them at a fixed
  index 13.83 ms and 1.0 M local loads; at the data's index 16.3 ms and
  12.6 M. An index known only at run time put the whole `lth` array in local
  memory, the model's parameters' adjoints with it, which every step updates.
  The pillars' adjoints now have their own array (`QmFrame::lpil`, declared
  only when the layout has pillars: an unused `lpil[1]` cost 10-25 % on the
  flat-rate bench cases), and `lth` keeps only constant indices, in registers.

| adjoint, the page's requests | lot 2 | lot 3 |
|---|---|---|
| phoenix-autocall, SLV smoothed | 16.3 ms, 12.6 M local loads | **14.95 ms**, 9.5 M |
| athena-autocall, SLV smoothed | 24.6 ms, 18.8 M | **21.8 ms**, 12.6 M |
| european-call (each launch) | 13.4 / 4.2 / 8.1 ms | 12.9 / 3.8 / 7.6 ms |

Responses unchanged to rounding (npv identical, risks within 5e-13 of the
risk, far less of the largest); the flat-rate bench cases unchanged.

- **Lot 4 set aside: nothing to take.** It was to blend, after a smoothed
  `if`, only the variables a branch changes. The lowering already blends
  only those either block writes (the interpreter's `affectedVars`, which
  the CPU's bits require), and none of phoenix's 18 blends has two equal
  sides. Issue #361 is closed with lots 1 to 3.
- **The remaining CPU/GPU gap under SLV is conditioning, not a bug.** Below
  Feller (2kθ < ξ²) the variance parameters' risks differ from the tape by
  up to 1.3e-8 of the largest risk; one ulp on θ moves the GPU's own risks
  by 2.1e-8, and with Feller held the gap is 3.9e-15 (issue #311).
  **On SPY's market the delta moves too (issue #894, 2026-12-27).** At
  2κθ/ξ² = 0.18 and 504 steps a year the CPU and the GPU gave deltas 3e-4
  (Athena, 3 y) and 1e-3 (phoenix, 2 y) apart, relative. The adjoint is not
  at fault: run on one machine, the generated adjoint and the tape give the
  same delta to 1e-10. The paths part. The full-truncation Euler step takes
  √max(v, 1e-10), whose slope there is 5e4, and a quarter of SPY's steps
  start on that floor: each return near 0 can multiply a rounding error
  again. Moving θ by one ulp, on the variance alone (4,000 paths, 3 years),
  the median gap stays at 7e-17 but the largest reaches 3e-2; with 2κθ/ξ²
  at 0.42 or above it stays under 1e-14. A few paths then end apart, by up to 4
  on a value near 1,000, and carry the whole gap of the mean. One ulp on θ
  moves the Athena's delta by 8e-5 to 2e-4 relative on one CPU (4,096 and
  2,048 paths), where its standard error is 7 to 13 %. So below Feller the
  CPU and the GPU are compared to a tenth of the risk's error, and to 1e-8
  on the same leverage at Feller's limit
  (`OneUlpMovesSlvsDeltaBelowFellerOnly`, `SlvRisksOnSpysMarketMatchTheTape`).
  On the card (8,192 paths) the Athena's delta is 0.33185 for the CPU's
  0.33151, with an error of 0.017; one ulp on θ moves the card's own by 4e-5
  relative. Prices do not show it: the price shown is another run, by QE.

### 14.20 Second order on several underlyings (issue #696, 2026-12-17)

The bump on the adjoint (§14.10) now takes a model whose spots are labelled
per asset (`spot[i]`): each spot bumped by ±1 % in turn and each asset's vol
(`vol[i]`) or local-vol grid (`lvol[i:...]`, a parallel shift) by ±25 bp,
4 n adjoint runs on the same Sobol replicates. They give the n × n gamma
matrix (a cross term the mean of its two estimates, bump i read on delta j
and bump j on delta i, replicate by replicate) and each asset's vanna and
volga against its own vol. The IR route (the tangent of `GridAccum` /
`GridSlope` for asset > 0, then forward over reverse) was not needed: the
bump costs 0.3-0.7 s on the page's three-asset requests under local vol
(everest 4.1 s, its three years of daily steps), within the route's 15 s.

- **Oracle:** the CPU tape at the same bumped spots, on the same Sobol
  points: the GPU's rows agree within 2.7e-15 of the largest risk over h,
  far inside `kCpuGpuRiskRel` (the second order needs no tolerance of its own).
- **Closed form:** Margrabe's exchange option (two correlated Black-Scholes
  assets), gamma matrix within 1.3 standard errors at 2^18 points.
- **Bump size**, measured on Margrabe (2^18 points, hard payoff): the
  relative error of Γ11 is 1.25 / 0.47 / 0.37 / 0.22 / 0.07 % at a bump of
  0.25 / 0.5 / 1 / 2 / 5 %, the bias below the error up to 2 % and 3-6
  errors at 5 % (−0.2 to +0.4 %). 1 % kept: the one-asset default, so the
  one-asset numbers do not move.
- A payoff that compares the spots (himalaya, altiplano, the worst-of
  autocall and reverse convertible) still needs its comparison smoothed:
  Vibrato covers one underlying; fuzzy on, the bump gives their matrix.

### § #725 The vol's slope differentiated: risks through Milstein before the dates (lot M2, 2026-12-17)

Decided by the maintainer (option A of #725): the GPU's risk kernels take
the Milstein step before the dates (#371, WP 26 §26.5), by rules per
operation, not a hand-written Milstein adjoint. The step adds
½ σ (S ∂σ/∂S) dt (z² − 1), so the primal reads `GridSlope`, which no
transformation differentiated: a pathwise derivative through a Milstein
step needs the derivatives of σ′ itself (Glasserman 2004 §7.2.3, the
pathwise recursion of a general diffusion; Gerstner, Harrach & Roth 2019,
arxiv-1906.11002 §2.2, the Milstein step's sensitivities through ∂σ′/∂Θ;
Burgos & Giles 2011, arxiv-1102.1348, the scheme the multilevel Greeks run
on before the last step).

- **Reverse rule of a primal `GridSlope`:** to the spot, `ā · GridCurv`
  (∂²σ/∂S², the Hermite's weight curvatures; it now has device code, from
  the backward cell's nodes, `qm_grid_curvature`); to the eight nodes,
  a new statement `GridSlopeAccum` (`ā` times each node's weight slope
  in the spot). On the GPU the backward cell holds the slope's adjoint and
  the vol's `GridAccum` on the same cell writes both
  (`qm_grid_and_slope_accumulate`, chosen by the generator only for a block
  that holds one, so every other kernel keeps its code and its bits): still
  eight trail pairs a step, as the SLV leverage's slope (#672). The
  generator checks that a held adjoint is followed by its vol's
  accumulation on the same (spot, time).
- **Second order (host):** `GridCurv`'s tangent is the Hermite's third
  derivative, `GridThird` (constant in a cell: 12, 6, −12, 6 over h³ on the
  basis); `GridSlopeAccum`'s tangent adds `ā̇ w_n′ + ā w_n″(S) Ṡ`
  (`GridSlopeAccumDir`, which existed, and a new `GridCurvAccumDir`).
- **Routes:** `path_layout` and `cuda_path_source` no longer refuse
  Milstein with risks (adjoint, tangent, Vibrato). Two CPU routes built a
  log-Euler program on a Milstein model, silently: the IR's CPU adjoint
  (`simulate_script_aad_ir`) and the CPU Vibrato; they now pass the model's
  flag, as the GPU's adjoint layout does.

Checked:

| Check | Result |
|---|---|
| host adjoint against the tape, 68 one-asset library cases (crisp, fuzzy), curved smile (`ScriptIrAdjoint.MilsteinBeforeTheDatesIsTheTapesGradient`) | worst 6.7e-15 of the largest risk; the tangent the same within 1e-11; 60 of 68 move off log-Euler (the 8 others are daily products: no step without a date) |
| FD check, path by path, spot / rate / dividend / every node reached (`ScriptIrAdjoint.MilsteinGradientIsThePayoffsDifference`) | within 1e-6 of the path's largest gradient entry |
| host Hessian, Milstein steps (`ScriptIrSecondOrder.MilsteinHessianThroughTheGridIsTheGradientsDerivative`) | every row, the nodes included, the central difference of the gradient (2e-5); symmetric to 1e-10; gamma the payoff's second difference (1e-4) |
| ablations (each rule removed in turn: `GridThird`, `GridCurvAccumDir`, the slope's rule to the spot, to the nodes) | each fails at least one of the three tests above |
| GPU adjoint against the tape, 80 one-asset library scripts (`GpuRisksTest.MilsteinBeforeTheDatesRisksMatchTheTape`) | price 1.7e-15 relative, risks 1.4e-14 of the largest: inside `cpu_gpu_tolerance.hpp` (1e-12, 1e-10) |
| page's grid, phoenix, 12 900 nodes (`PageGridMilsteinAdjointMatchesTheTape`) | within `risk_tolerance` |
| second order on the GPU (the bump on the adjoint) against the tape's bumps on the same Sobol points (`MilsteinSecondOrderRowIsTheTapesBump`) | spot row within 2.7e-16 × largest / h; gamma, vanna, volga given |
| Vibrato kernel against the host's Vibrato (`MilsteinVibratoKernelIsTheHostsVibrato`) | within `cpu_gpu_tolerance.hpp` |
| multilevel risks on the GPU, conditioned coarse path (`GpuMlqmcTest.MilsteinMultilevelRisksAreTheMultilevelPricesSlope`) | delta = the bumped multilevel prices' slope within error |

**Where the exact route stops.** The Hermite is C¹, not C²: its curvature
jumps at every strike node, and a Milstein step reads it. A path that
starts on a node (a spot equal to a grid strike) has no pathwise second
derivative there: measured, at a spot of 100 on the fixture's grid, the
T = 0.25 nodes' spot row is off by up to 0.6 against a difference that
straddles the node. The page's second order is the bump on the GPU's
adjoint, which does not need it; the host's exact route, a test oracle,
is checked off the nodes.

**Cost** (`QM_BENCH_SCHEME=before qm_gpu_risk_bench 262144 gpu <case>`
against the same binary without it, interleaved, one V100, 2026-12-17;
the other GPU and part of this one were busy with other benches, so the
ratios hold, not the absolute times):

| Case | log-Euler ms | Milstein before the dates ms | ratio |
|---|---|---|---|
| european-call / local_vol | 59.7 (quiet) / 143 (loaded) | 75.5 / 178 | 1.25 |
| up-and-out-call / local_vol | 154 | 180 | 1.17 |
| phoenix-autocall / local_vol | 121 | 177 | 1.46 |
| variance-swap / local_vol | 97 | 112 | 1.15 |
| european-call / lv_page | 81 | 95 | 1.17 |
| phoenix-autocall / lv_page | 142 | 200 | 1.41 |

The capping is unchanged: the same three kernels (up-and-out and phoenix
on `local_vol`, phoenix on `lv_page`) are capped at 128 registers under both
schemes. The extra cost is the slope's lookup forward and its curvature
and fused trail write backward: 15 to 46 % more per path. Per unit of
variance the multilevel's gain measured in WP 26 §26.5 (÷1.9 to ÷8.7)
dominates it.

**The page switched (#725, 2026-12-17, the maintainer's option A).** The
Pricing page's local-vol multilevel route now takes Milstein before the
dates and the jump steps, price, risks and second order on the GPU: what it
moved and what it costs, measured on SPY's and AAPL's page requests, is in
WP 26 §26.5 (§ #725). `page_budget.py` was rerun after the switch: all 12
products within budget.

### 14.21 A last step that something else of its date depends on (issue #959, 2026-12-28)

`lastStepCall(K)` replaces the payoff f(S) by E[f(S) | F], F the path before the
last step. The price is the same by the tower property when what multiplies it
is known given F, and another price otherwise. Nothing checked it:
`if spot() < 105 then pays lastStepCall(100) endIf`, one step of three months
under Black-Scholes, gave 2.89 where the payoff is worth 0.45 (the issue's
numbers).

`scripting/visitors/last_step_check.hpp` now follows each value of the script,
through variables and `if`s, as a sum: each `lastStep*()` it contains, with the
last date whose spot its factor depends on, and the rest. `ScriptedProduct`
refuses, under every model, with the date and the payoff to write instead:

- the payment of an expectation multiplied by, or under a condition on,
  the spot of its date or of a later one: a test, `vol()`, `fwd()`, a
  knock-out conditioned or as its threshold, a bridge survival, an exercise;
- the product of two expectations: E[f] E[g] is not E[f g];
- an expectation in a function that is not linear (`max`, `sqrt`, a
  comparison, a divisor), or a strike that reads the date's spot.

Sums, and products with amounts known before the date, are what the library
writes (the phoenix's last date); they are untouched. So is an expectation that
an `if` on the spot leaves alone, `if spot() > 110 then c = c + 5 endIf`. The
check reads the structure, not the numbers, and refuses some scripts whose
price is right: `max(lastStepCall(K), 0)`, `min(lastStepDigital(K), 1)`, the
same amount written out in both branches of an `if`. Two test scripts
multiplied a survival by a `lastStepCall` of the same date, to compare engines
with each other; they now add them.
